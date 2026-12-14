"""Compare Windows metadata-lock primitives, no product/performance qualification."""
import argparse,json,os,subprocess
from pathlib import Path
from datetime import datetime,timezone,timedelta
ROOT=Path(__file__).resolve().parents[2]; TZ=timezone(timedelta(hours=8))
def main():
    parser=argparse.ArgumentParser(); parser.add_argument('--evidence',type=Path,required=True); a=parser.parse_args(); out=a.evidence.resolve(); out.mkdir(parents=True,exist_ok=True)
    if (out/'commands.json').exists(): raise SystemExit('immutable evidence')
    temp=out/'temp'; temp.mkdir(); env=dict(os.environ); env['PATH']='D:/msys64/ucrt64/bin'+os.pathsep+env.get('PATH',''); env['TEMP']=env['TMP']=str(temp)
    runtime=dict(env); runtime['PATH']=os.pathsep.join([str(Path(os.environ['SystemRoot'])/'System32'),os.environ['SystemRoot']]); records=[]
    source=out/'mutex.cpp'; source.write_text(r'''#define NOMINMAX 1
#include <windows.h>
#include <atomic>
#include <chrono>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>
struct Native { SRWLOCK value=SRWLOCK_INIT; void lock() { AcquireSRWLockExclusive(&value); } void unlock() { ReleaseSRWLockExclusive(&value); } };
template<class Mutex> void bench(const char* name,unsigned count) {
 Mutex mutex; std::uint64_t value=0; std::atomic<unsigned> ready{0}; std::atomic<bool> go{false}; std::vector<std::thread> threads;
 constexpr unsigned n=50000;
 for(unsigned i=0;i<count;++i) threads.emplace_back([&] { ++ready; while(!go.load()) std::this_thread::yield(); for(unsigned j=0;j<n;++j) { std::lock_guard<Mutex> lock(mutex); ++value; } });
 while(ready.load()!=count) { std::this_thread::yield(); }
 const auto start=std::chrono::steady_clock::now(); go=true;
 for(auto& t:threads) { t.join(); }
 const auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-start).count();
 if(value!=std::uint64_t(count)*n) throw std::runtime_error("exclusion failure");
 std::cout<<"{\"primitive\":\""<<name<<"\",\"threads\":"<<count<<",\"operations\":"<<value<<",\"ns_per_operation\":"<<double(ns)/double(value)<<"}\n";
}
int main() { for(unsigned n:{1u,2u,5u}) for(unsigned repeat=0;repeat<3;++repeat) { bench<std::mutex>("std_mutex",n); bench<Native>("SRWLOCK",n); } }
''',encoding='utf-8')
    def run(name,argv,e):
        start=datetime.now(TZ).isoformat(); r=subprocess.run([str(v) for v in argv],cwd=out,env=e,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=60); (out/(name+'.log')).write_bytes(r.stdout)
        records.append({'name':name,'argv':[str(v) for v in argv],'cwd':str(out),'started_at':start,'ended_at':datetime.now(TZ).isoformat(),'exit_code':r.returncode}); (out/'commands.json').write_text(json.dumps(records,indent=2,ensure_ascii=False)+'\n',encoding='utf-8'); print(name,r.returncode,flush=True)
        if r.returncode: raise RuntimeError(r.stdout.decode(errors='replace')[-2000:])
        return r.stdout.decode(errors='replace')
    error=None; status='failed'; rows=[]
    try:
        exe=out/'mutex.exe'; run('compile',['D:/msys64/ucrt64/bin/g++.exe','-std=c++17','-O2','-Wall','-Wextra','-Wpedantic','-Werror','-static','-static-libgcc','-static-libstdc++',source,'-o',exe],env)
        rows=[json.loads(line) for line in run('benchmark',[exe],runtime).splitlines()]; status='passed'
    except Exception as exc: error=str(exc); print(error)
    (out/'report.json').write_text(json.dumps({'status':status,'diagnostic_only':True,'qualified':False,'error':error,'results':rows},indent=2)+'\n',encoding='utf-8')
    print(json.dumps(rows)); return 0 if status=='passed' else 1
if __name__=='__main__': raise SystemExit(main())
