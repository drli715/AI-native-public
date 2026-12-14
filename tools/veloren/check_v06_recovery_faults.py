"""Actual native-process rejection of corrupt/incompatible NPC checkpoints."""
import argparse
import copy
import json
import os
from pathlib import Path
import subprocess
import time
import shutil
from run_v03 import copy_world,database,write

def seal(state):
    state.pop('checksum',None)
    data=json.dumps(state,sort_keys=True,separators=(',',':'),ensure_ascii=False).encode('utf-8')
    h=14695981039346656037
    for b in data:h=((h^b)*1099511628211)&(2**64-1)
    state['checksum']=h
    return state

def main():
    p=argparse.ArgumentParser()
    for n in['evidence','exe','dll','policy','baseline','state']:p.add_argument('--'+n,type=Path,required=True)
    p.add_argument('--previous-save',type=Path,required=True)
    a=p.parse_args();e=a.evidence.resolve();assert(e/'PLAN.md').exists()and not(e/'fault-results.json').exists()
    original=json.loads(a.state.read_text('utf-8'));assert seal(copy.deepcopy(original))==original,'checksum agreement with actual Rust writer'
    variants=[]
    def case(name,change,expected):
        s=copy.deepcopy(original);change(s);variants.append((name,json.dumps(seal(s)).encode(),expected))
    case('schema',lambda s:s.update(schema='unknown-v9'),'incompatible state')
    case('adapter',lambda s:s.update(adapter='9.0.0'),'incompatible state')
    case('policy',lambda s:s.update(policy='9.0.0'),'incompatible state')
    case('world',lambda s:s.update(world=9999),'incompatible state')
    case('roster',lambda s:s['roster'].__setitem__(0,999999),'incompatible state')
    case('epoch',lambda s:s.update(epoch=12),'incompatible state')
    case('pending',lambda s:s['memories'][0].__setitem__(6,s['memories'][0][5]),'Native Agent status 19')
    def unknown(s):s['memories'][0][6]=s['memories'][0][5];s['memories'][0][7]=1
    case('unknown',unknown,'Native Agent status 19')
    case('memory-size',lambda s:s['memories'][0].pop(),'memory size')
    case('memory-role',lambda s:s['memories'][0].__setitem__(2,99),'Native Agent status 19')
    corrupt=copy.deepcopy(original);corrupt['memories'][0][11]+=1
    variants.extend([('checksum',json.dumps(corrupt).encode(),'corrupt state checksum'),('half-write',b'{"schema":','EOF while parsing')])
    variants.extend([('native-world-marker',json.dumps(original).encode(),'native world fingerprint mismatch'),('native-map',json.dumps(original).encode(),'native world fingerprint mismatch'),('native-save-generation',json.dumps(original).encode(),'native save generation mismatch')])
    base=a.baseline.resolve();before=database(base);root=Path(__file__).resolve().parents[2];results=[]
    for name,data,expected in variants:
        folder=e/name;folder.mkdir();world=folder/'world';copy_world(base,world,(base/'agent-world-id').read_text('utf-8').strip());state=folder/'state.json';state.write_bytes(data)
        shutil.copyfile(base/'saves/db.sqlite',world/'saves/db.sqlite')
        if name=='native-world-marker':(world/'agent-world-id').write_text('v06-native-world-different','utf-8')
        if name=='native-map':
            path=world/'map.bin';data=bytearray(path.read_bytes());data[-1]^=1;path.write_bytes(data)
        if name=='native-save-generation':
            # Swap an actually saved older database; never edit role rows.
            shutil.copyfile(a.previous_save,world/'saves/db.sqlite')
        output=folder/'output';output.mkdir();argv=[str(a.exe.resolve()),str(output),str(a.dll.resolve()),str(a.policy.resolve()),str(world),str(state),str(folder/'never-checkpoint.json'),'0','evaluate',str(original['epoch']+1)];start=time.time()
        with(folder/'process.log').open('xb')as log:
            child=subprocess.Popen(argv,stdout=log,stderr=subprocess.STDOUT,env={**os.environ,'VELOREN_ASSETS':str(root/'build/veloren/upstream/assets'),'VELOREN_USERDATA':str(folder/'userdata')},creationflags=subprocess.CREATE_NO_WINDOW if os.name=='nt'else 0)
            try:code=child.wait(timeout=180)
            except BaseException:child.kill();child.wait();raise
        log=(folder/'process.log').read_text('utf-8',errors='replace');assert code!=0 and expected in log,(name,code,log[-500:])
        trace=(output/'trace.jsonl').read_text('utf-8');assert '"type":"execute"'not in trace and not(folder/'never-checkpoint.json').exists(),'rejected state executed'
        result=dict(name=name,argv=argv,pid=child.pid,exit_code=code,elapsed_seconds=time.time()-start,expected=expected,executions=0);results.append(result)
        with(e/'commands.jsonl').open('a',encoding='utf-8')as f:f.write(json.dumps(result,ensure_ascii=False)+'\n')
        print(f'V06 recovery rejection {name}: passed',flush=True)
    assert database(base)==before
    write(e/'fault-results.json',dict(status='passed',rejection_cases=len(results),results=results,original_save_unchanged=True))
if __name__=='__main__':main()
