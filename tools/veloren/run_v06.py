"""One continuous real-time four-role run and three distinct native restore processes."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import time
import uuid
from run_v03 import copy_world, database, write

def digest(path):return hashlib.sha256(path.read_bytes()).hexdigest()

def main():
    p=argparse.ArgumentParser()
    for n in ['exe','dll','policy','evidence','baseline']:p.add_argument('--'+n,type=Path,required=True)
    p.add_argument('--prepare',action='store_true');p.add_argument('--development',action='store_true');p.add_argument('--threat-development',action='store_true');a=p.parse_args()
    assert not a.threat_development or a.development
    assert not(a.prepare and a.development)
    e=a.evidence.resolve();root=Path(__file__).resolve().parents[2]
    assert not(e/'process-commands.jsonl').exists() and (e/'PLAN.md').exists()
    lock=json.loads((e/'acceptance-lock.json').read_text('utf-8-sig'));pack=json.loads((e/'taskpack.json').read_text('utf-8-sig'))
    assert lock==json.loads((root/'docs/veloren/NPC_V06.lock.json').read_text('utf-8-sig'))
    assert pack==json.loads((root/lock['taskpack']).read_text('utf-8-sig'))
    baseline=a.baseline.resolve();before=database(baseline)
    world_token='v06-native-world-'+str(uuid.uuid4()) if a.prepare else (baseline/'agent-world-id').read_text('utf-8').strip()
    assert world_token.startswith('v06-native-world-'),'Prepare a uniquely identified native baseline'
    world=e/'world';copy_world(baseline,world,world_token);assert database(world)==before
    binary=e/'bin';binary.mkdir()
    for src,name in [(a.dll,'libnative_agent.dll'),(a.policy,'veloren_npc.dll')]:shutil.copy2(src,binary/name)
    dll=(binary/'libnative_agent.dll').resolve();policy=(binary/'veloren_npc.dll').resolve();exe=a.exe.resolve()
    planned=[dict(epoch=0,seconds=0,mode='prepare')] if a.prepare else [dict(epoch=i,seconds=(32 if a.development else pack['long_run_seconds']) if i==0 else pack['restored_run_seconds'],mode='threat-development'if a.threat_development and i==0 else'evaluate') for i in range(4)]
    write(e/'case-manifest.json',dict(schema='veloren-v06-process-plan-v1',prepare=a.prepare,development=a.development,processes=planned,world_token=world_token,game_sha256=digest(exe),core_sha256=digest(dll),policy_sha256=digest(policy),lock_sha256=digest(e/'acceptance-lock.json'),taskpack_sha256=digest(e/'taskpack.json'),initial_map_sha256=digest(baseline/'map.bin'),baseline_native_save=before))
    state='none';results=[]
    for case in planned:
        i=case['epoch'];folder=e/f'epoch-{i}';folder.mkdir();state_out=e/f'state-{i}.json'
        write(folder/'native-save-before.json',database(world))
        argv=[str(exe),str(folder),str(dll),str(policy),str(world),str(state),str(state_out),str(case['seconds']),case['mode'],str(i)]
        start=time.time();reason=''
        with(folder/'process.log').open('xb')as log:
            process=subprocess.Popen(argv,stdout=log,stderr=subprocess.STDOUT,env={**os.environ,'VELOREN_ASSETS':str(root/'build/veloren/upstream/assets'),'VELOREN_USERDATA':str(folder/'userdata')},creationflags=subprocess.CREATE_NO_WINDOW if os.name=='nt' else 0)
            try:code=process.wait(timeout=lock['limits']['startup_seconds']+case['seconds']+lock['limits']['process_wall_slack_seconds'])
            except subprocess.TimeoutExpired:process.kill();code=process.wait();reason='deadline; killed only this child PID'
            except BaseException:process.kill();process.wait();raise
        result=dict(**case,argv=argv,pid=process.pid,started_unix=start,elapsed_seconds=time.time()-start,exit_code=code,reason=reason)
        results.append(result)
        with(e/'process-commands.jsonl').open('a',encoding='utf-8')as f:f.write(json.dumps(result,ensure_ascii=False)+'\n')
        write(folder/'native-save-after.json',database(world))
        shutil.copyfile(world/'saves/db.sqlite',folder/'native-db.sqlite')
        print(f"V06 epoch {i}: exit={code}, {result['elapsed_seconds']:.2f}s",flush=True)
        if code!=0:break
        if not a.prepare:
            saved=json.loads(state_out.read_text('utf-8'));assert saved['epoch']==i and len(saved['memories'])==4
            write(folder/'checkpoint-receipt.json',dict(sha256=digest(state_out),file=state_out.name,epoch=i))
            state=state_out
        assert digest(exe)==json.loads((e/'case-manifest.json').read_text('utf-8'))['game_sha256']
    assert database(baseline)==before,'Original save changed'
    write(e/'execution-summary.json',dict(planned=len(planned),attempted=len(results),zero_exit=sum(r['exit_code']==0 for r in results),original_save_unchanged=True))
    if len(results)!=len(planned) or any(r['exit_code']!=0 for r in results):raise SystemExit('V06 failed; preserve denominator and this cycle')

if __name__=='__main__':main()
