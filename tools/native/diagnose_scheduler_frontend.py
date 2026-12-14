"""Read-only-to-release frontend segment timing against exact 0.8.1 DLL; no qualification."""
import argparse,json,os,shutil,subprocess,hashlib
from pathlib import Path
from datetime import datetime,timezone,timedelta
ROOT=Path(__file__).resolve().parents[2]; TZ=timezone(timedelta(hours=8))
def main():
    p=argparse.ArgumentParser(); p.add_argument('--evidence',type=Path,required=True); p.add_argument('--package',type=Path,default=ROOT/'runs/native-plugin/N08/cycle-004/delivery-runtime-candidate'); a=p.parse_args(); out=a.evidence.resolve(); out.mkdir(parents=True,exist_ok=True)
    if (out/'commands.json').exists(): raise SystemExit('immutable evidence')
    package=a.package.resolve(); shutil.copy2(package/'bin/libnative_agent.dll',out/'libnative_agent.dll')
    temp=out/'temp'; temp.mkdir(); raw=out/'raw'; raw.mkdir(); env=dict(os.environ); env['PATH']='D:/msys64/ucrt64/bin'+os.pathsep+env.get('PATH',''); env['TEMP']=env['TMP']=str(temp)
    runtime=dict(env); runtime['PATH']=os.pathsep.join([str(Path(os.environ['SystemRoot'])/'System32'),os.environ['SystemRoot']]); commands=[]
    definitions=[
        ('na_host_event','na_handle r,na_handle h,const na_host_event_data* e','r,h,e'),
        ('na_dispatch_begin','na_handle r,na_handle a,const na_adapter_request* q,na_dispatch* o','r,a,q,o'),
        ('na_dispatch_check','na_handle r,na_handle l','r,l'),
        ('na_dispatch_end','na_handle r,na_handle l,const na_command_reply* p,na_adapter_response* o','r,l,p,o'),
        ('na_schedule_submit','na_handle r,na_handle a,const na_schedule_request* q,na_handle* o','r,a,q,o'),
        ('na_schedule_take','na_handle r,na_handle h,na_task_completion* o','r,h,o'),
        ('na_schedule_release','na_handle r,na_handle t','r,t'),
        ('na_schedule_get','na_handle r,na_handle t,na_task_info* o','r,t,o'),
        ('na_schedule_claim','na_handle r,uint32_t l,na_task_work* o','r,l,o'),
        ('na_schedule_check','na_handle r,na_handle l','r,l'),
        ('na_schedule_complete','na_handle r,na_handle l,const na_task_result* o','r,l,o')]
    code='''#include <native_agent/lifecycle.h>
#include <native_agent/scheduler.h>
#include <atomic>
#include <chrono>
#include <iostream>
namespace diagnostic {
struct Counter { std::atomic<unsigned long long> calls{0},total{0},maximum{0}; } counters[11];
template<class F> na_status call(unsigned i,F operation) { auto t=std::chrono::steady_clock::now(); auto code=operation(); auto ns=static_cast<unsigned long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-t).count()); auto& c=counters[i]; ++c.calls; c.total.fetch_add(ns); auto old=c.maximum.load(); while(ns>old&&!c.maximum.compare_exchange_weak(old,ns)) {} return code; }
}
'''
    for i,(name,signature,arguments) in enumerate(definitions): code+=f'na_status traced_{name}({signature}) {{ return diagnostic::call({i},[&] {{ return {name}({arguments}); }}); }}\n'
    for name,_,_ in definitions: code+=f'#define {name} traced_{name}\n'
    code+='#define wmain scheduler_profiled_main\n#include "'+str(ROOT/'native/tests/scheduler_host_test.cpp').replace('\\','/')+'"\n#undef wmain\n'
    for name,_,_ in definitions: code+=f'#undef {name}\n'
    code+='int wmain(int argc,wchar_t** argv) { int code=scheduler_profiled_main(argc,argv); std::cout<<"{\\\"segments\\\":[";\n'
    for i,(name,_,_) in enumerate(definitions):
        code+=f'{{ const auto& c=diagnostic::counters[{i}]; '+('std::cout<<",";' if i else '')+f' std::cout<<"{{\\\"operation\\\":\\\"{name}\\\",\\\"calls\\\":"<<c.calls<<",\\\"total_ns\\\":"<<c.total<<",\\\"max_ns\\\":"<<c.maximum<<"}}"; }}\n'
    code+='std::cout<<"]}\\n"; return code; }\n'
    source=out/'frontend.cpp'; source.write_text(code,encoding='utf-8')
    def run(name,argv,child_env):
        start=datetime.now(TZ).isoformat(); r=subprocess.run([str(v) for v in argv],cwd=out,env=child_env,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=45); (out/(name+'.log')).write_bytes(r.stdout)
        commands.append({'name':name,'argv':[str(v) for v in argv],'cwd':str(out),'started_at':start,'ended_at':datetime.now(TZ).isoformat(),'exit_code':r.returncode}); (out/'commands.json').write_text(json.dumps(commands,indent=2,ensure_ascii=False)+'\n',encoding='utf-8'); print(name,r.returncode,flush=True)
        if r.returncode: raise RuntimeError(r.stdout.decode(errors='replace')[-2500:])
        return r.stdout.decode(errors='replace')
    status,error='failed',None; stages=[]
    try:
        exe=out/'frontend.exe'; run('compile',['D:/msys64/ucrt64/bin/g++.exe','-std=c++17','-O2','-Wall','-Wextra','-Wpedantic','-Werror','-municode','-static','-static-libgcc','-static-libstdc++','-I'+str(package/'include'),'-I'+str(package/'include/native_agent'),'-I'+str(ROOT/'adapters/oss-2048'),source,package/'lib/libnative_agent.dll.a','-o',exe],env)
        text=run('profile',[exe,raw,2,10],runtime); stages=json.loads(text.splitlines()[-1])['segments']
        for row in stages: row['mean_ns']=row['total_ns']/row['calls'] if row['calls'] else None
        status='passed'
    except Exception as exc: error=str(exc); print(error,flush=True)
    (out/'report.json').write_text(json.dumps({'status':status,'diagnostic_only':True,'qualified':False,'segments':stages,'error':error,'core_sha256':hashlib.sha256((out/'libnative_agent.dll').read_bytes()).hexdigest()},indent=2)+'\n',encoding='utf-8')
    if stages: print(json.dumps(stages,indent=2))
    return 0 if status=='passed' else 1
if __name__=='__main__': raise SystemExit(main())
