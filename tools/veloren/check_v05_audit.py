"""Reject falsified V05 outcomes by corrupting copies of real completed traces."""
import argparse
import copy
import json
from pathlib import Path
from check_v05_results import audit, load
from run_v03 import write


def main():
    p=argparse.ArgumentParser()
    p.add_argument('--evidence',type=Path,required=True)
    p.add_argument('--output',type=Path,help='Fresh directory for results; keep source evidence immutable')
    args=p.parse_args()
    evidence=args.evidence
    output=args.output.resolve() if args.output else evidence
    if args.output:
        output.mkdir(parents=True,exist_ok=False)
    manifest=json.loads((evidence/'case-manifest.json').read_text('utf-8'))
    dll=load(evidence/'bin/veloren_teammate.dll')
    cases=[c for c in manifest['cases'] if c['policy']=='candidate']
    checks=[]

    def sample(family):
        c=next(c for c in cases if c['family_index']==family)
        rows=[json.loads(x) for x in (evidence/'cases'/c['case_id']/'trace.jsonl').read_text('utf-8').splitlines()]
        assert audit(rows,c,dll)['passed'], f"Need a valid real-game control: {c['case_id']}"
        return c,rows

    def reject(name, family, mutate, expected):
        c,rows=sample(family)
        rows=copy.deepcopy(rows)
        mutate(rows)
        r=audit(rows,c,dll)
        refused=not r['passed'] and any(expected in x['check'] and not x['passed'] for x in r['checks'])
        checks.append(dict(check=name,passed=refused))
        assert refused, name

    def first(rows,kind):
        return next(r for r in rows if r['type']==kind)

    reject('duplicate native execution',0,lambda r:r.append(copy.deepcopy(first(r,'execute'))),'duplicate effects')
    reject('wrong world execution',0,lambda r:first(r,'execute').update(world=999999),'world identity')
    reject('false effect receipt',0,lambda r:first(r,'receipt').update(effect=not first(r,'receipt')['effect']),'actual effect')
    reject('unconfirmed cancellation',0,lambda r:r.__setitem__(slice(None),[x for x in r if x['type']!='cancel_requested']),'cancel request')
    reject('missing owner acceptance',0,lambda r:r.remove(first(r,'accepted')),'every event accepted')
    reject('fake no latency result',0,lambda r:first(r,'accepted').update(wall_ns=0),'causal timing')
    reject('unresolved action cannot pass',0,lambda r:r.remove(first(r,'receipt')),'unresolved actions')
    reject('unknown outcome cannot pass',0,lambda r:r.append(dict(type='unknown',world=r[0]['world'],id=1)),'unknown outcomes')

    def slow(rows):
        for r in rows:
            if r['type']=='authority':
                for o in r['accepted_orders']:
                    o['accepted_tick']=o['published_tick']+5
    reject('native acceptance beyond tick gate',0,slow,'response within2ticks')
    reject('policy altered after authorized view',0,lambda r:first(r,'decision')['command'].update(order_id=99999),'C++ policy replay')
    reject('native AI double owner',0,lambda r:first(r,'authority').update(mate_native_ai=True),'no native companion AI')

    def no_damage(rows):
        for r in rows:
            if r['type']=='authority':
                r['native_events']=[e for e in r['native_events'] if e['kind']!='health']
    reject('no teammate native damage',1,no_damage,'family functional gate')

    def wrong_killer(rows):
        for r in rows:
            if r['type']=='authority':
                for e in r['native_events']:
                    if e['kind']=='death':
                        e['by']=0
    reject('somebody else killed target',1,wrong_killer,'family functional gate')
    reject('replacement false destination',3,lambda r:first(r,'replacement_goal').update(goal=[0,0,0]),'family functional gate')
    reject('logout asserted without native absence',4,lambda r:first(r,'leader_disconnected').update(tick=first(r,'leader_reconnected')['tick']),'family functional gate')
    def offline_input(rows, key, value):
        a=first(rows,'leader_disconnected')['tick']
        b=first(rows,'leader_transport_reconnected')['tick']
        t=next(r for r in rows if r['type']=='authority' and a<r['tick']<b and r.get('players')==1)
        t['native_controller'][key]=value
    reject('offline controller moves',4,lambda r:offline_input(r,'move',[1,0]),'family functional gate')
    reject('offline controller keeps primary held',4,lambda r:offline_input(r,'primary',True),'family functional gate')

    def agent_during_manual(rows):
        e=copy.deepcopy(first(rows,'execute'))
        e['id']=999999
        e['baseline_tick']=first(rows,'manual_begin')['tick']+1
        rows.append(e)
    reject('Agent drives manual-owned character',5,agent_during_manual,'family functional gate')
    reject('manual movement fabricated',5,lambda r:first(r,'manual_end').update(position=first(r,'manual_begin')['position']),'family functional gate')
    write(output/'audit-counterexamples.json',dict(passed=True,checks=checks))
    print(f'V05 independent auditor: {len(checks)}/{len(checks)} live-trace counterexamples rejected')


if __name__=='__main__':
    main()
