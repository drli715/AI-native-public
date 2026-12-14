"""Temporary source clone with private fault-hook timing; not a release build."""
import argparse,json,os,subprocess,shutil,hashlib
from datetime import datetime,timezone,timedelta
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]; TZ=timezone(timedelta(hours=8))
def main():
    p=argparse.ArgumentParser(); p.add_argument('--evidence',required=True,type=Path); p.add_argument('--runs',type=int,default=5); p.add_argument('--storage-root',type=Path); a=p.parse_args()
    out=a.evidence.resolve()/'window-diagnostic'; out.mkdir(); work=out/'work'; work.mkdir(); temp=work/'temp'; temp.mkdir(); records=[]
    env=dict(os.environ); env['PATH']='D:/msys64/ucrt64/bin'+os.pathsep+env.get('PATH',''); env['TEMP']=env['TMP']=str(temp)
    def run(name,argv,timeout=120):
        start=datetime.now(TZ).isoformat(); r=subprocess.run([str(x) for x in argv],cwd=work,env=env,capture_output=True,timeout=timeout)
        (out/(name+'.stdout')).write_bytes(r.stdout); (out/(name+'.stderr')).write_bytes(r.stderr); records.append({'name':name,'argv':[str(x) for x in argv],'cwd':str(work),'started_at':start,'ended_at':datetime.now(TZ).isoformat(),'exit_code':r.returncode}); (out/'commands.json').write_text(json.dumps(records,indent=2)+'\n'); print(name,r.returncode,flush=True); return r
    original=(ROOT/'native/src/c_api.cpp').read_text(encoding='utf-8')
    injection='''storage::Config c;
        c.fault=[](const char* stage) {
            using C=std::chrono::steady_clock; static C::time_point begin=C::now(),flush=C::now();
            const auto now=C::now();
            if(std::strcmp(stage,"write")==0) begin=now;
            if(std::strcmp(stage,"flush")==0) flush=now;
            if(std::strcmp(stage,"flushed")==0) std::fprintf(stderr,"IO_DIAG write_ns=%lld flush_ns=%lld thread=%lu\\n",static_cast<long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(flush-begin).count()),static_cast<long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(now-flush).count()),static_cast<unsigned long>(GetCurrentThreadId()));
            return true;
        }; c.directory=std::filesystem::u8path(config->directory);'''
    needle='storage::Config c; c.directory=std::filesystem::u8path(config->directory);'; assert original.count(needle)==1
    modified='#include <chrono>\n#include <cstdio>\n#include <windows.h>\n'+original.replace(needle,injection)
    for name in ['lifecycle.hpp','handles.hpp','memory_store.hpp']:
        modified=modified.replace('#include "'+name+'"','#include "'+(ROOT/'native/src'/name).as_posix()+'"')
    cloned=work/'c_api_diagnostic.cpp'; cloned.write_text(modified,encoding='utf-8')
    (out/'source-transform.json').write_text(json.dumps({'release_source_sha256':hashlib.sha256(original.encode()).hexdigest(),'clone_sha256':hashlib.sha256(modified.encode()).hexdigest(),'release_source_unchanged':True,'injection':injection,'role':'private callback logs successful OS write/flush duration; not release qualification'},indent=2)+'\n')
    sources=[ROOT/'native/src'/name for name in ['runtime.cpp','contracts.cpp','adapter.cpp','handles.cpp','lifecycle.cpp','memory_store.cpp']]
    cmd=['D:/msys64/ucrt64/bin/g++.exe','-std=c++17','-municode','-O3','-DNDEBUG','-Wall','-Wextra','-Wpedantic','-Werror','-static','-DNA_CORE_BUILD','-DNA_WITH_PERSISTENCE',
         *('-I'+str(ROOT/path) for path in ['native/include','bindings/cpp','native/src','native/tests','native/examples/command_host','adapters/oss-2048']),
         ROOT/'native/tests/memory_host_test.cpp',cloned,*sources,'-o',work/'diagnostic.exe']
    result=run('compile',cmd); assert result.returncode==0,result.stderr.decode(errors='replace')
    summaries=[]
    for i in range(a.runs):
        storage=a.storage_root/('diagnostic-'+str(i)) if a.storage_root else work/('store-'+str(i))
        r=run('run-'+str(i),[work/'diagnostic.exe','fixture','durable',storage],40)
        value=json.loads(r.stdout); io=[]
        for line in r.stderr.decode(errors='replace').splitlines():
            if line.startswith('IO_DIAG '): io.append({k:int(v) for k,v in (part.split('=') for part in line.split()[1:])})
        summaries.append({'run':i,'exit_code':r.returncode,'status':value['status'],'errors':value['errors'],'writes':len(io),'max_write_ns':max((x['write_ns'] for x in io),default=0),'max_flush_ns':max((x['flush_ns'] for x in io),default=0),'max_persist_ns':value['max_persist_ns']})
        (out/'report.json').write_text(json.dumps({'classification':'diagnostic only','runs':summaries},indent=2)+'\n')
        if r.returncode: break
    print(json.dumps(summaries))
if __name__=='__main__': main()
