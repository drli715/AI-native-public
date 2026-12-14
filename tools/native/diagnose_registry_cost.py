"""Private instrumented DLL: split registry wait/body costs. Never qualification."""
import argparse,hashlib,json,os,shutil,subprocess
from datetime import datetime,timezone,timedelta
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]; TZ=timezone(timedelta(hours=8))
def main():
    p=argparse.ArgumentParser(); p.add_argument('--evidence',type=Path,required=True); a=p.parse_args(); out=a.evidence.resolve(); out.mkdir(parents=True,exist_ok=True)
    if (out/'commands.json').exists(): raise SystemExit('immutable evidence')
    package=ROOT/'runs/native-plugin/N08/cycle-006/delivery-runtime-candidate'; temp=out/'temp'; temp.mkdir(); raw=out/'raw'; raw.mkdir()
    env=dict(os.environ); env['PATH']='D:/msys64/ucrt64/bin'+os.pathsep+env.get('PATH',''); env['TEMP']=env['TMP']=str(temp)
    runtime=dict(env); runtime['PATH']=os.pathsep.join([str(Path(os.environ['SystemRoot'])/'System32'),os.environ['SystemRoot']]); records=[]
    original=(ROOT/'native/src/c_api.cpp').read_text(encoding='utf-8')
    prelude=r'''#include <atomic>
#include <cstdio>
namespace registry_probe {
struct Data { const char* name=""; std::atomic<unsigned long long> calls{0},wait{0},body{0}; } data[128];
std::atomic<unsigned> next{0};
unsigned key(const char* name) { auto i=next.fetch_add(1); if(i>=128) return 127; data[i].name=name; return i; }
struct Scope { unsigned key; unsigned long long began; ~Scope() { auto& d=data[key]; d.body.fetch_add(native_agent::monotonic_time_ns()-began); ++d.calls; } };
}
'''
    mark='using namespace native_agent;'; assert original.count(mark)==1
    instrumented=original.replace(mark,mark+'\n'+prelude)
    old='''        std::lock_guard<std::mutex> guard(registry_mutex);
        for (auto& entry : registry) if (entry.id == handle && entry.runtime) return operation(entry);'''
    new='''        static const auto profile_key=registry_probe::key(__PRETTY_FUNCTION__);
        const auto profile_begin=monotonic_time_ns();
        std::lock_guard<std::mutex> guard(registry_mutex);
        const auto profile_locked=monotonic_time_ns();
        registry_probe::data[profile_key].wait.fetch_add(profile_locked-profile_begin);
        registry_probe::Scope profile_scope{profile_key,profile_locked};
        for (auto& entry : registry) if (entry.id == handle && entry.runtime) return operation(entry);'''
    assert instrumented.count(old)==1; instrumented=instrumented.replace(old,new)
    instrumented+=r'''
extern "C" __declspec(dllexport) void na_debug_registry_dump() noexcept {
 std::printf("{\"registry\":["); auto count=registry_probe::next.load(); if(count>128) count=128;
 for(unsigned i=0;i<count;++i) { const auto& d=registry_probe::data[i]; if(i) std::printf(","); std::printf("{\"signature\":\"%s\",\"calls\":%llu,\"wait_ns\":%llu,\"body_ns\":%llu}",d.name,d.calls.load(),d.wait.load(),d.body.load()); }
 std::printf("]}\n");
}
'''
    clone=out/'c_api.cpp'; clone.write_text(instrumented,encoding='utf-8')
    host=out/'host.cpp'; host.write_text('#define wmain instrumented_host_main\n#include "'+str(ROOT/'native/tests/scheduler_host_test.cpp').replace('\\','/')+'"\n#undef wmain\nint wmain(int argc,wchar_t** argv) { int status=instrumented_host_main(argc,argv); auto m=GetModuleHandleW(L"libnative_agent.dll"); auto fn=reinterpret_cast<void(*)()>(GetProcAddress(m,"na_debug_registry_dump")); if(!fn) return 3; fn(); return status; }\n',encoding='utf-8')
    def run(name,argv,e):
        start=datetime.now(TZ).isoformat(); r=subprocess.run([str(v) for v in argv],cwd=out,env=e,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=90); (out/(name+'.log')).write_bytes(r.stdout)
        records.append({'name':name,'argv':[str(v) for v in argv],'cwd':str(out),'started_at':start,'ended_at':datetime.now(TZ).isoformat(),'exit_code':r.returncode}); (out/'commands.json').write_text(json.dumps(records,indent=2,ensure_ascii=False)+'\n',encoding='utf-8'); print(name,r.returncode,flush=True)
        if r.returncode: raise RuntimeError(r.stdout.decode(errors='replace')[-3000:])
        return r.stdout.decode(errors='replace')
    status,error='failed',None; rows=[]
    try:
        gcc='D:/msys64/ucrt64/bin/g++.exe'; flags=['-std=c++17','-O3','-Wall','-Wextra','-Wpedantic','-Werror','-static','-static-libgcc','-static-libstdc++']
        sources=[ROOT/'native/src'/n for n in ['runtime.cpp','contracts.cpp','adapter.cpp','handles.cpp','lifecycle.cpp','scheduler.cpp']]
        run('compile-instrumented-core',[gcc,*flags,'-shared','-DNA_CORE_BUILD','-DNA_WITH_PERSISTENCE','-I'+str(ROOT/'native/include'),'-I'+str(ROOT/'native/src'),clone,*sources,ROOT/'runs/native-plugin/N08/cycle-006/build-attempt-001/work/off/libnative_agent_storage.a','-o',out/'libnative_agent.dll'],env)
        exe=out/'host.exe'; run('compile-host',[gcc,*flags,'-Wno-cast-function-type','-municode','-I'+str(package/'include'),'-I'+str(package/'include/native_agent'),'-I'+str(ROOT/'adapters/oss-2048'),host,package/'lib/libnative_agent.dll.a','-o',exe],env)
        text=run('profile',[exe,raw,2,10],runtime); rows=json.loads(text.splitlines()[-1])['registry']
        for row in rows: row.update(mean_wait_ns=row['wait_ns']/row['calls'] if row['calls'] else None,mean_body_ns=row['body_ns']/row['calls'] if row['calls'] else None)
        rows.sort(key=lambda r:r['wait_ns']+r['body_ns'],reverse=True); status='passed'
    except Exception as exc: error=str(exc); print(error,flush=True)
    result={'status':status,'diagnostic_only':True,'qualified':False,'error':error,'base_core_sha256':hashlib.sha256((package/'bin/libnative_agent.dll').read_bytes()).hexdigest(),'private_instrumented_core_sha256':hashlib.sha256((out/'libnative_agent.dll').read_bytes()).hexdigest() if (out/'libnative_agent.dll').exists() else None,'registry':rows}
    (out/'report.json').write_text(json.dumps(result,indent=2)+'\n',encoding='utf-8')
    print(json.dumps(rows[:8],indent=2)); return 0 if status=='passed' else 1
if __name__=='__main__': raise SystemExit(main())
