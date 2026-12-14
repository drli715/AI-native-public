"""Counterexamples against the full independent V06 auditor, using copied evidence."""
import argparse
import json
from pathlib import Path
import shutil
from check_v06_results import audit
from run_v03 import write

def main():
    p=argparse.ArgumentParser();p.add_argument('--evidence',required=True,type=Path);p.add_argument('--policy',required=True,type=Path);p.add_argument('--output',type=Path,help='Fresh directory for copies/results; keep source evidence immutable');a=p.parse_args()
    base=a.evidence.resolve();original=audit(base,a.policy)
    output=a.output.resolve() if a.output else base
    if a.output:output.mkdir(parents=True,exist_ok=False)
    out=output/'audit-counterexamples';out.mkdir();results=[]
    files=['case-manifest.json','acceptance-lock.json','taskpack.json','process-commands.jsonl','world/agent-world-id','world/map.bin']+[f'state-{i}.json'for i in range(4)]+[f'epoch-{i}/{f}'for i in range(4)for f in['trace.jsonl','native-save-before.json','native-save-after.json','native-db.sqlite','checkpoint-receipt.json']]
    def variant(name,mutate):
        target=out/name;target.mkdir()
        for file in files:
            dest=target/file;dest.parent.mkdir(exist_ok=True);shutil.copyfile(base/file,dest)
        mutate(target)
        try:audit(target,a.policy)
        except (AssertionError,ValueError,KeyError,IndexError)as error:results.append(dict(name=name,rejected=True,reason=str(error)));print(f'V06 audit counterexample {name}: rejected',flush=True)
        else:raise AssertionError(f'Auditor accepted {name}')
    def trace_mutator(select,change):
        def mutate(target):
            path=target/'epoch-0/trace.jsonl';rows=[json.loads(s)for s in path.read_text('utf-8').splitlines()];index=next(i for i,r in enumerate(rows)if select(r));change(rows,index)
            path.write_text(''.join(json.dumps(r,separators=(',',':'))+'\n'for r in rows),'utf-8')
        return mutate
    variant('duplicate-execute',trace_mutator(lambda r:r['type']=='execute',lambda rows,i:rows.insert(i+1,rows[i].copy())))
    variant('foreign-world',trace_mutator(lambda r:r['type']=='execute',lambda rows,i:rows[i].update(world=9999)))
    variant('foreign-actor',trace_mutator(lambda r:r['type']=='execute',lambda rows,i:rows[i].update(uid=9999)))
    variant('false-effect',trace_mutator(lambda r:r['type']=='receipt',lambda rows,i:rows[i].update(effect=not rows[i]['effect'])))
    variant('leaked-private',trace_mutator(lambda r:r['type']=='isolation'and r['code']==5,lambda rows,i:rows[i].update(code=0,value=7001)))
    def timed_mutation(target,mode):
        path=target/'epoch-0/trace.jsonl';rows=[json.loads(s)for s in path.read_text('utf-8').splitlines()];end=next(r for r in rows if r['type']=='run_end');index=next(i for i,r in enumerate(rows)if r['type']=='authority'and r['tick']>end['initial_tick']+2)
        if mode=='gap':rows.pop(index)
        else:rows[index]['actors'][2]['snapshot']=None
        path.write_text(''.join(json.dumps(r)+'\n'for r in rows),'utf-8')
    variant('missing-authority',lambda target:timed_mutation(target,'gap'))
    variant('missing-role',lambda target:timed_mutation(target,'role'))
    # Delete a whole role for every timed sample, rather than only one startup sample.
    def missing_role(target):
        path=target/'epoch-0/trace.jsonl';rows=[json.loads(s)for s in path.read_text('utf-8').splitlines()]
        for r in rows:
            if r['type']=='authority':r['actors'][2]['snapshot']=None
        path.write_text(''.join(json.dumps(r)+'\n'for r in rows),'utf-8')
    variant('absent-role-throughout',missing_role)
    def unreleased(target):
        path=target/'epoch-0/trace.jsonl';rows=[json.loads(s)for s in path.read_text('utf-8').splitlines()];receipt=next(r for r in rows if r['type']=='receipt');sample=next(r for r in rows if r['type']=='authority'and r['tick']==receipt['tick']);sample['actors'][receipt['role']-1]['controller']['primary']=True;path.write_text(''.join(json.dumps(r)+'\n'for r in rows),'utf-8')
    variant('unreleased-input',unreleased)
    def commands(target):
        path=target/'process-commands.jsonl';data=[json.loads(s)for s in path.read_text('utf-8').splitlines()];data[2]['exit_code']=1;path.write_text(''.join(json.dumps(r)+'\n'for r in data),'utf-8')
    variant('failed-restore-process',commands)
    def memory(target):
        path=target/'state-1.json';data=json.loads(path.read_text('utf-8'));data['memories'][0][11]+=1;path.write_text(json.dumps(data),'utf-8')
    variant('changed-private-checkpoint',memory)
    def native(target):
        path=target/'epoch-1/native-save-before.json';data=json.loads(path.read_text('utf-8'));data['character'][0][0]+=1;path.write_text(json.dumps(data),'utf-8')
    variant('changed-native-character',native)
    if original['qualified']:
        variant('short-wall-duration',trace_mutator(lambda r:r['type']=='run_end',lambda rows,i:rows[i].update(wall_seconds=1)))
        variant('short-simulation-duration',trace_mutator(lambda r:r['type']=='run_end',lambda rows,i:rows[i].update(final_simulation_ns=rows[i]['initial_simulation_ns']+1)))
    write(output/'audit-results.json',dict(status='passed',counterexamples=len(results),results=results,source_evidence_unchanged=True))
if __name__=='__main__':main()
