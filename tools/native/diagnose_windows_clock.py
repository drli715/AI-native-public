"""Measure timing-source overhead without changing any OS settings."""
import argparse,json,os,subprocess
from datetime import datetime,timezone,timedelta
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]; TZ=timezone(timedelta(hours=8))
def main():
    p=argparse.ArgumentParser(); p.add_argument('--evidence',type=Path,required=True); a=p.parse_args(); out=a.evidence.resolve(); out.mkdir(parents=True,exist_ok=True)
    if (out/'commands.json').exists(): raise SystemExit('immutable evidence')
    temp=out/'temp'; temp.mkdir(); env=dict(os.environ); env['PATH']='D:/msys64/ucrt64/bin'+os.pathsep+env.get('PATH',''); env['TEMP']=env['TMP']=str(temp)
    runtime=dict(env); runtime['PATH']=os.pathsep.join([str(Path(os.environ['SystemRoot'])/'System32'),os.environ['SystemRoot']]); records=[]
    source=out/'clock.cpp'; source.write_text(r'''#define NOMINMAX 1
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <chrono>
#include <cstdint>
#include <iostream>
std::uint64_t qpc() { LARGE_INTEGER t{}; QueryPerformanceCounter(&t); return static_cast<std::uint64_t>(t.QuadPart); }
std::uint64_t steady() { return static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()); }
std::uint64_t tick() { return GetTickCount64(); }
using TimeFunction=void (WINAPI*)(PULONGLONG);
TimeFunction resolve(const char* name) { auto module=GetModuleHandleW(L"kernelbase.dll"); return module?reinterpret_cast<TimeFunction>(GetProcAddress(module,name)):nullptr; }
const auto precise_function=resolve("QueryInterruptTimePrecise"),unbiased_function=resolve("QueryUnbiasedInterruptTimePrecise");
std::uint64_t precise() { ULONGLONG t=0; precise_function(&t); return t; }
std::uint64_t unbiased() { ULONGLONG t=0; unbiased_function(&t); return t; }
int main() {
 LARGE_INTEGER frequency{}; QueryPerformanceFrequency(&frequency); const char* names[]={"QPC","std_steady","GetTickCount64","InterruptTimePrecise","UnbiasedInterruptTimePrecise"};
 std::uint64_t(*functions[])()={qpc,steady,tick,precise_function?precise:nullptr,unbiased_function?unbiased:nullptr};
 for(unsigned round=0;round<3;++round) for(unsigned i=0;i<5;++i) { if(!functions[i]) continue; const auto start=qpc(); std::uint64_t sum=0; for(unsigned j=0;j<50000;++j) sum+=functions[i](); const auto end=qpc();
 std::cout<<"{\"clock\":\""<<names[i]<<"\",\"ns_per_call\":"<<double(end-start)*1000000000.0/double(frequency.QuadPart)/50000.0<<",\"sum\":"<<sum<<"}\n"; }
}
''',encoding='utf-8')
    def run(name,argv,e):
        started=datetime.now(TZ).isoformat(); r=subprocess.run([str(v) for v in argv],cwd=out,env=e,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=60); (out/(name+'.log')).write_bytes(r.stdout)
        records.append({'name':name,'argv':[str(v) for v in argv],'cwd':str(out),'started_at':started,'ended_at':datetime.now(TZ).isoformat(),'exit_code':r.returncode}); (out/'commands.json').write_text(json.dumps(records,indent=2,ensure_ascii=False)+'\n',encoding='utf-8'); print(name,r.returncode,flush=True)
        if r.returncode: raise RuntimeError(r.stdout.decode(errors='replace')[-1500:])
        return r.stdout.decode(errors='replace')
    status,error='failed',None; rows=[]
    try:
        exe=out/'clock.exe'; run('compile',['D:/msys64/ucrt64/bin/g++.exe','-std=c++17','-O2','-Wall','-Wextra','-Wpedantic','-Werror','-Wno-cast-function-type','-static',source,'-o',exe],env); rows=[json.loads(line) for line in run('benchmark',[exe],runtime).splitlines()]; status='passed'
    except Exception as exc: error=str(exc); print(error)
    (out/'report.json').write_text(json.dumps({'status':status,'diagnostic_only':True,'qualified':False,'error':error,'results':rows},indent=2)+'\n',encoding='utf-8'); print(json.dumps(rows)); return 0 if status=='passed' else 1
if __name__=='__main__': raise SystemExit(main())
