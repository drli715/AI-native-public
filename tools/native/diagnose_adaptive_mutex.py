"""Isolated bounded-spin SRW experiment; never product qualification."""
import argparse
from datetime import datetime, timezone, timedelta
import json
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
SOURCE = r'''#define NOMINMAX 1
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <thread>
#include <vector>
template<unsigned Spin> struct Mutex {
 SRWLOCK value=SRWLOCK_INIT;
 void lock() { if constexpr(Spin>0) { if(TryAcquireSRWLockExclusive(&value)) return; for(unsigned i=0;i<Spin;++i) { YieldProcessor(); if(TryAcquireSRWLockExclusive(&value)) return; } } AcquireSRWLockExclusive(&value); }
 void unlock() { ReleaseSRWLockExclusive(&value); }
};
template<unsigned Spin> void run(unsigned threads,unsigned body) {
 Mutex<Spin> mutex; std::uint64_t value=1; constexpr unsigned count=2000;
 std::vector<std::vector<std::uint64_t>> samples(threads,std::vector<std::uint64_t>(count));
 std::vector<std::thread> workers; std::atomic<unsigned> ready{0}; std::atomic<bool> go{false};
 for(unsigned t=0;t<threads;++t) workers.emplace_back([&,t] { ++ready; while(!go.load()) std::this_thread::yield();
  for(unsigned i=0;i<count;++i) { const auto start=std::chrono::steady_clock::now(); mutex.lock();
   const auto locked=std::chrono::steady_clock::now(); for(unsigned k=0;k<body;++k) value=value*6364136223846793005ULL+1;
   mutex.unlock(); samples[t][i]=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(locked-start).count()); }
 });
 while(ready.load()!=threads) { std::this_thread::yield(); }
 const auto begin=std::chrono::steady_clock::now(); go=true;
 for(auto& worker:workers) { worker.join(); }
 const auto elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-begin).count();
 std::vector<std::uint64_t> all; for(const auto& row:samples) all.insert(all.end(),row.begin(),row.end()); std::sort(all.begin(),all.end());
 std::cout<<"{\"spin\":"<<Spin<<",\"threads\":"<<threads<<",\"body_iterations\":"<<body<<",\"wait_p99_ns\":"<<all[(all.size()*99+99)/100-1]<<",\"wait_max_ns\":"<<all.back()<<",\"ns_per_operation\":"<<double(elapsed)/double(all.size())<<",\"final_hash\":"<<value<<"}\n";
}
int main() { for(unsigned body:{0u,1024u,4096u}) for(unsigned t:{1u,2u,5u}) { run<0>(t,body); run<64>(t,body); run<256>(t,body); } }
'''


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--evidence', type=Path, required=True)
    out = p.parse_args().evidence.resolve()
    out.mkdir(exist_ok=False)
    temp = out / 'temp'
    temp.mkdir()
    source = out / 'mutex.cpp'
    source.write_text(SOURCE, encoding='utf-8')
    env = dict(os.environ)
    env['TEMP'] = env['TMP'] = str(temp)
    env['PATH'] = 'D:/msys64/ucrt64/bin' + os.pathsep + env.get('PATH', '')
    runtime = dict(env)
    runtime['PATH'] = os.pathsep.join([os.environ['SystemRoot'] + '/System32', os.environ['SystemRoot']])
    records = []
    for name, argv, e in [('compile', ['D:/msys64/ucrt64/bin/g++.exe', '-std=c++17', '-O2', '-Wall', '-Wextra', '-Wpedantic', '-Werror', '-static', '-static-libgcc', '-static-libstdc++', source, '-o', out/'mutex.exe'], env), ('benchmark', [out/'mutex.exe'], runtime)]:
        started = datetime.now(timezone(timedelta(hours=8))).isoformat()
        result = subprocess.run([str(x) for x in argv], env=e, cwd=out, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
        (out/(name+'.log')).write_bytes(result.stdout)
        records.append({'name': name, 'argv': [str(x) for x in argv], 'started_at': started, 'ended_at': datetime.now(timezone(timedelta(hours=8))).isoformat(), 'exit_code': result.returncode})
        (out/'commands.json').write_text(json.dumps(records, indent=2)+'\n')
        if result.returncode:
            print(result.stdout.decode(errors='replace'))
            return result.returncode
    rows = [json.loads(line) for line in result.stdout.decode().splitlines()]
    (out/'report.json').write_text(json.dumps({'status': 'passed', 'diagnostic_only': True, 'qualified': False, 'results': rows}, indent=2)+'\n')
    print(json.dumps(rows, indent=2))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
