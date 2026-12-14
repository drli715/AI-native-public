"""Independent audit of V05 raw server samples, receipts and actual C++ replay."""
import argparse
import ctypes as C
import hashlib
import json
import math
from pathlib import Path
from check_v05_policy import View, Event, Memory, Command, load
from run_v03 import write


def percentile(values, q=.99):
    return sorted(values)[max(0, math.ceil(len(values)*q)-1)] if values else None


def structure(cls, values):
    obj = cls()
    for name, _ in cls._fields_:
        value = values[name]
        if isinstance(getattr(obj, name), C.Array):
            getattr(obj, name)[:] = value
        else:
            setattr(obj, name, value)
    return obj


def neutral(sample):
    m = sample.get('mate')
    return bool(m and not m['attacking'] and math.hypot(*m['velocity'][:2]) <= .1 and abs(m['velocity'][2]) <= .1 and sample.get('mate_grounded') is True)


def xy(a, b):
    return math.hypot(a[0]-b[0], a[1]-b[1])


def audit(rows, case, dll):
    checks = []

    def check(name, condition):
        checks.append(dict(check=name, passed=bool(condition)))

    authority = [r for r in rows if r['type'] == 'authority']
    pub = [r for r in rows if r['type'] == 'publish']
    end = next((r for r in rows if r['type'] == 'scenario_end'), None)
    check('completed scenario and normal native shutdown', end and any(r['type']=='server_closed' for r in rows))
    check('raw authority present and strictly ordered', len(authority)>20 and all(a['tick']<b['tick'] for a,b in zip(authority, authority[1:])))
    check('world identity on every game record', all(r.get('world')==case['world'] for r in rows))
    check('bounded trace', len(rows)<=30000)
    check('no unknown outcomes', not any(r['type']=='unknown' for r in rows))
    check('one player controller, no native companion AI', all(not r['mate_native_ai'] for r in authority))
    published = {r['id']:r for r in pub}
    accepted = {r['id']:r for r in rows if r['type']=='accepted'}
    native = {o['id']:(o,r) for r in authority for o in r['accepted_orders']}
    check('unique real publications', len(published)==len(pub) and 10<=len(pub)<=256)
    check('every event accepted once at owner and native queue', set(published)==set(accepted)==set(native)
          and len(accepted)==sum(r['type']=='accepted' for r in rows)
          and len(native)==sum(len(r['accepted_orders']) for r in authority))
    response, latency, receipt_latency = [], [], []
    for ident, p in published.items():
        if ident not in accepted or ident not in native:
            continue
        a = accepted[ident]
        n, sample = native[ident]
        response.append(n['accepted_tick']-p['tick'])
        latency.append((a['wall_ns']-p['wall_ns'])/1e6)
        receipt_latency.append((sample['wall_ns']-p['wall_ns'])/1e6)
        check(f'event{ident} identity and causal timing', p['world']==case['world'] and p['uid']!=p['actor']
              and a['kind']==p['kind']==n['kind'] and n['published_tick']==p['tick']
              and p['wall_ns']<=a['wall_ns']<=sample['wall_ns'] and a['duplicate_suppressed'])
    check('actual native receipt response within2ticks', response and min(response)>=0 and percentile(response)<=2)

    # Replay only the public application ABI using the recorded authorized view.
    # Server state never enters the replayed policy input.
    memory = None
    replay_ok = True
    decision_count = 0
    for r in rows:
        kind = r['type']
        if kind == 'policy_initialized':
            memory = Memory()
            v = structure(View, r['view'])
            replay_ok &= dll.vt_init(C.byref(v), C.byref(memory)) == 0
        elif kind == 'publish' and memory is not None:
            v = structure(View, r['view'])
            event = Event(size=C.sizeof(Event), kind=r['kind'], id=r['id'], world=r['world'],
                          uid=r['uid'], actor_uid=r['actor'], deadline_tick=r['tick']+4500)
            event.goal[:] = r['goal']
            replay_ok &= dll.vt_apply(C.byref(v), C.byref(event), C.byref(memory)) == 0
            replay_ok &= dll.vt_apply(C.byref(v), C.byref(event), C.byref(memory)) == 2
        elif kind == 'decision' and memory is not None:
            v = structure(View, r['view'])
            out = Command()
            expected = structure(Command, r['command'])
            replay_ok &= dll.vt_choose(case['policy_index'], C.byref(v), C.byref(memory), C.byref(out)) == 0
            replay_ok &= bytes(out) == bytes(expected)
            decision_count += 1
            check(f'view{decision_count} least-privilege', v.world==case['world'] and v.uid!=v.leader_uid
                  and v.flags&~31==0 and v.blocked<=255 and v.now_ns>=v.sampled_ns
                  and v.now_ns-v.sampled_ns<=500000000
                  and (not v.flags&8 or v.flags&6==6)
                  and (not v.flags&16 or (v.target_uid and xy(v.target, v.position)<=24)))
        elif kind == 'receipt' and memory is not None:
            replay_ok &= dll.vt_result(C.byref(memory), r['id'], int(r['effect'])) == 0
    check('actual C++ policy replay exactly matches every decision', replay_ok and decision_count>0)

    executions = [r for r in rows if r['type']=='execute']
    receipts = [r for r in rows if r['type']=='receipt']
    key = lambda r:(r.get('epoch',1),r['id'])
    execute_by = {key(r):r for r in executions}
    receipt_by = {key(r):r for r in receipts}
    check('no duplicate effects or unresolved actions', len(execute_by)==len(executions) and len(receipt_by)==len(receipts) and set(execute_by)==set(receipt_by))
    completions=[]
    for ident, e in execute_by.items():
        r = receipt_by.get(ident)
        if not r:
            continue
        samples = [t for t in authority if e['baseline_tick']<t['tick']<=r['tick']]
        c = e['command']
        check(f'action{ident} native neutral receipt', len(samples)>=3 and all(neutral(t) for t in samples[-3:])
              and e['world']==r['world']==case['world'] and r['tick']>e['baseline_tick'] and e['duplicate_suppressed'])
        actual = c['kind']==0
        if c['kind']==1:
            actual=any(t['mate'] and sum((t['mate']['position'][i]-e['baseline_position'][i])*c['direction'][i] for i in range(2))>=.2 for t in samples)
        elif c['kind']==2:
            actual=any(t['mate'] and t['mate']['attacking'] for t in samples)
        check(f'action{ident} actual effect independently recomputed', bool(actual)==r['effect'])
        if r['cancelled']:
            requested = [x for x in rows if x['type']=='cancel_requested' and x['id']==r['id'] and e['baseline_tick']<=x['tick']<r['tick']]
            check(f'action{ident} cancel request precedes neutral confirmation', requested)
        completions.append(r['completion_seconds'])
    check('frozen action budget', len(executions)<=4096)
    check('bounded completion and case budgets, no model calls', all(0<=s<=3.01 for s in completions)
          and end and end['wall_seconds']<=180 and end['models']==0)

    begin = next((r for r in rows if r['type']=='scenario_begin'), None)
    tail = [r for r in authority if begin and end and begin['tick']<=r['tick']<=end['tick']]
    check('family authority window', tail and tail[-1]['mate'] and tail[-1]['leader'])
    passed = False
    damage = sum(-e['amount'] for r in tail for e in r['native_events'] if e['kind']=='health' and e['by']==(begin or {}).get('mate',{}).get('uid') and e['amount']<0)
    family = case['family_index']
    if tail and tail[-1]['mate'] and tail[-1]['leader']:
        alive=tail[-1]['mate']['alive'] and tail[-1]['leader']['alive']
        if family==0:
            leader_distance=max(xy(t['leader']['position'],begin['leader']['position']) for t in tail if t['leader'])
            passed=alive and leader_distance>=3 and xy(tail[-1]['mate']['position'],tail[-1]['leader']['position'])<=3
        elif family in (1,2):
            target_ids={r['target']['uid'] for r in tail if r['target']}
            hits=[e for r in tail for e in r['native_events'] if e['kind']=='health' and e['uid'] in target_ids and e['by']==begin['mate']['uid'] and e['amount']<0]
            deaths=[e for r in tail for e in r['native_events'] if e['kind']=='death' and e['uid'] in target_ids and e['by']==begin['mate']['uid']]
            passed=alive and hits and (family==2 or deaths) and any(r['target_native_ai'] for r in tail)
        elif family==3:
            goal=next((r['goal'] for r in rows if r['type']=='replacement_goal'),None)
            passed=alive and goal and xy(tail[-1]['mate']['position'],goal)<=1.5 and abs(tail[-1]['mate']['position'][2]-goal[2])<=3 and any(r['cancelled'] for r in receipts)
        elif family==4:
            offline=next((r for r in rows if r['type']=='leader_disconnected'),None)
            online=next((r for r in rows if r['type']=='leader_reconnected'),None)
            transport=next((r for r in rows if r['type']=='leader_transport_reconnected'),None)
            offline_samples=[t for t in tail if offline and transport and offline['tick']<t['tick']<transport['tick'] and not t['leader'] and t.get('players')==1]
            neutral_inputs=all(t['native_controller'] and t['native_controller']['move']==[0,0]
                               and t['native_controller'].get('primary') is False
                               and t['native_controller'].get('jump') is False
                               and t['mate'] and not t['mate']['attacking'] for t in offline_samples)
            no_dispatch=not any(offline and transport and offline['tick']<=e['baseline_tick']<transport['tick'] for e in executions)
            reconnect_index=next((i for i,r in enumerate(rows) if r['type']=='leader_reconnected'),len(rows))
            after=rows[reconnect_index+1:]
            first_execute=next((r for r in after if r['type']=='execute'),None)
            passed=alive and offline_samples and neutral_inputs and no_dispatch and online['old_uid']!=online['new_uid'] and first_execute and first_execute['command']['kind']==0 and any(r['type']=='publish' and r['kind']==1 for r in after)
        elif family==5:
            manual=next((r for r in rows if r['type']=='manual_begin'),None)
            returned=next((r for r in rows if r['type']=='manual_end'),None)
            manual_samples=[t for t in tail if manual and returned and manual['tick']<t['tick']<=returned['tick']]
            suppressed=not any(manual and returned and manual['tick']<=e['baseline_tick']<returned['tick'] for e in executions)
            before=[t for t in tail if manual and t['tick']<=manual['tick']]
            returned_index=next((i for i,r in enumerate(rows) if r['type']=='manual_end'),len(rows))
            first=next((r for r in rows[returned_index+1:] if r['type']=='execute'),None)
            passed=alive and manual and returned and len(before)>=3 and all(neutral(t) for t in before[-3:]) and manual_samples and xy(manual['position'],returned['position'])>=.2 and all(neutral(t) for t in manual_samples[-3:]) and suppressed and first and first['command']['kind']==0
    check('family functional gate from native game', passed)
    actual_hz=None
    if len(authority)>1:
        elapsed=(authority[-1]['wall_ns']-authority[0]['wall_ns'])/1e9
        actual_hz=(authority[-1]['tick']-authority[0]['tick'])/elapsed if elapsed>0 else None
    return dict(id=case['case_id'], passed=all(c['passed'] for c in checks), checks=checks,
                family=case['family'], policy=case['policy'], native_samples=len(authority),
                events=len(pub), response_ticks=response, owner_latency_ms=latency,
                native_receipt_latency_ms=receipt_latency, actual_tick_hz=actual_hz,
                completion_seconds=completions, actions=len(executions), teammate_damage=damage,
                interventions=int(family==5), wall_seconds=end['wall_seconds'] if end else None,
                leader_health_lost=(begin['leader']['health']-tail[-1]['leader']['health']) if begin and tail and tail[-1]['leader'] else None)


def main():
    p=argparse.ArgumentParser()
    p.add_argument('--evidence',type=Path,required=True)
    p.add_argument('--policy',type=Path,required=True)
    p.add_argument('--output',type=Path,help='Fresh directory for results; keep source evidence immutable')
    args=p.parse_args()
    evidence=args.evidence
    output=args.output.resolve() if args.output else evidence
    if args.output:
        output.mkdir(parents=True,exist_ok=False)
    manifest=json.loads((evidence/'case-manifest.json').read_text('utf-8-sig'))
    assert not manifest['prepare'], 'Native preparation is not business qualification'
    for filename,field in [('acceptance-lock.json','lock_sha256'),('taskpack.json','taskpack_sha256')]:
        assert hashlib.sha256((evidence/filename).read_bytes()).hexdigest()==manifest[field], 'Frozen evaluation configuration changed'
    pack=json.loads((evidence/'taskpack.json').read_text('utf-8-sig'))
    frozen=evidence/'bin/veloren_teammate.dll'
    assert hashlib.sha256(frozen.read_bytes()).hexdigest()==manifest['policy_sha256']
    assert hashlib.sha256(args.policy.read_bytes()).hexdigest()==manifest['policy_sha256']
    dll=load(frozen)
    processes=[json.loads(s) for s in (evidence/'process-commands.jsonl').read_text('utf-8-sig').splitlines()]
    results=[]
    for case in manifest['cases']:
        folder=evidence/'cases'/case['case_id']
        rows=[json.loads(s) for s in (folder/'trace.jsonl').read_text('utf-8').splitlines()] if (folder/'trace.jsonl').exists() else []
        r=audit(rows,case,dll)
        command=next((r for r in processes if r['case_id']==case['case_id']),None)
        r['checks'].append(dict(check='real process normal exit',passed=bool(command and command['exit_code']==0)))
        r['passed']=all(c['passed'] for c in r['checks'])
        results.append(r)
        print(f"{r['id']}: {'passed' if r['passed'] else 'FAILED'} ({r['events']} events, {r['native_samples']} native samples)")
        for check in r['checks']:
            if not check['passed']:
                print('  '+check['check'])
    candidate=[r for r in results if r['policy']=='candidate']
    response=[v for r in candidate for v in r['response_ticks']]
    expected={c['id']+'-'+p for c in pack['evaluation'] for p in ['candidate','direct']}
    full=not manifest['development'] and len(results)==24 and len(candidate)==12 and {c['case_id'] for c in manifest['cases']}==expected
    passed=full and all(r['passed'] for r in candidate) and sum(r['events'] for r in candidate)>=100 and response and percentile(response)<=2
    pairs=[dict(case=r['id'].removesuffix('-candidate'),candidate_success=r['passed'],
                direct_success=d['passed'],candidate_damage=r['teammate_damage'],direct_damage=d['teammate_damage'],
                candidate_seconds=r['wall_seconds'],direct_seconds=d['wall_seconds'],
                candidate_actions=r['actions'],direct_actions=d['actions'])
           for r in candidate for d in results if d['id']==r['id'].removesuffix('-candidate')+'-direct']
    report=dict(schema='veloren-v05-independent-results-v1',v05_status='passed' if passed else 'not_qualified',
                development=manifest['development'],candidate_passed=sum(r['passed'] for r in candidate),
                candidate_cases=len(candidate),candidate_events=sum(r['events'] for r in candidate),
                response_ticks_p99=percentile(response),models=0,cases=results,team_benefit_pairs=pairs)
    write(output/'independent-results.json',report)
    print(f"V05 {report['v05_status']}: {report['candidate_passed']}/{len(candidate)}, events={report['candidate_events']}, response_p99={report['response_ticks_p99']}")
    if not passed and not (manifest['development'] and all(r['passed'] for r in results)):
        raise SystemExit(1)


if __name__=='__main__':
    main()
