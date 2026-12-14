"""Compare every application POD field across C++, Rust and independent ctypes."""
import argparse
import ctypes as C
import json
from pathlib import Path
from check_v06_policy import View,Event,Memory,Command

def rows(path):
    result={}
    for line in path.read_text('utf-8-sig').splitlines():
        if not line.startswith('VN_'):continue
        parts=line.split(',');parts[1]=parts[1].split('::')[-1].removeprefix('Vn')
        if parts[0]=='VN_LAYOUT':result[(parts[1],'size')]=int(parts[2]);result[(parts[1],'align')]=int(parts[3])
        elif parts[0]=='VN_FIELD':result[(parts[1],'field',parts[2])]=int(parts[3])
    return result

def main():
    p=argparse.ArgumentParser();p.add_argument('--evidence',required=True,type=Path);a=p.parse_args();expected={}
    for cls in[View,Event,Memory,Command]:
        n=cls.__name__;expected[(n,'size')]=C.sizeof(cls);expected[(n,'align')]=C.alignment(cls)
        for f,_ in cls._fields_:expected[(n,'field',f)]=getattr(cls,f).offset
    cpp=rows(a.evidence/'cpp-layout.log');rust=rows(a.evidence/'npc-contract.log');assert cpp==rust==expected
    checks=[int(x.split(',')[1])for x in(a.evidence/'npc-contract.log').read_text('utf-8-sig').splitlines()if x.startswith('VN_CONTRACT_CHECKS,')];assert checks==[56]
    result=dict(status='passed',application_layout_values=len(expected),actual_core_application_checks=checks[0],game_cases=0)
    (a.evidence/'npc-contract-results.json').write_text(json.dumps(result,indent=2),'utf-8');print(json.dumps(result))
if __name__=='__main__':main()
