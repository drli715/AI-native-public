"""Recompute qualification from raw server traces, not only runner counters."""
import argparse
from collections import Counter
import json
from pathlib import Path


def main():
    p=argparse.ArgumentParser()
    p.add_argument('--evidence',type=Path,required=True)
    e=p.parse_args().evidence
    summary=json.loads((e/'summary.json').read_text('utf-8'))
    events=[json.loads(line) for line in (e/'trace.jsonl').read_text('utf-8').splitlines()]
    dispatch=[v for v in events if v['type']=='dispatch']
    done=[v for v in events if v['type']=='confirmed']
    assert len(dispatch)==len(done)==100
    assert len({v['id'] for v in dispatch})==100
    assert len({v['id'] for v in done})==100
    assert Counter(v['capability'] for v in done)=={'veloren.move':40,'veloren.stop':40,'veloren.primary':20}
    assert all(v['world']==1 and v['uid']==summary['uid'] for v in dispatch+done)
    by_id={}
    for v in events:
        if v['type']=='authority': by_id.setdefault(v['id'],[]).append(v)
    for d in done:
        samples=by_id[d['id']]
        ticks=[v['tick'] for v in samples]
        assert ticks==sorted(set(ticks)) and ticks[0]>d['start_tick']
        assert all(v['uid']==summary['uid'] and v['alive'] for v in samples)
        end=next(v for v in samples if v['tick']==d['end_tick'])
        if d['capability']=='veloren.move':
            i=(d['id']-1000)//2
            direction=1 if i%2==0 else -1
            assert (end['position'][1]-d['before'][1])*direction>=0.25
        elif d['capability']=='veloren.stop':
            selected=[v for v in samples if v['tick']<=d['end_tick']][-3:]
            assert len(selected)==3 and all(v['velocity'][0]**2+v['velocity'][1]**2<=0.01 for v in selected)
        else:
            assert any(v['attacking'] and v['tick']<end['tick'] for v in samples)
            assert not end['attacking']
            # A held/replayed input must not hide a second physical attack episode.
            previous=False
            episodes=0
            for sample in samples:
                if sample['attacking'] and not previous: episodes+=1
                previous=sample['attacking']
            assert episodes==1
        assert d['elapsed_ms']<10000
    required={'duplicate_observation','out_of_order_observation','stale_observation','observation_permission',
        'expired_wall_deadline','expired_tick','foreign_world','foreign_agent','duplicate_action','parameter_conflict',
        'out_of_order_action','released_action_replay','native_action_capacity','unknown_execute_retry','unknown_query_not_delivered',
        'adapter_active_capacity','foreign_uid','foreign_world_dispatch','dispatch_parameter_conflict','repeat_receipt','completed_dispatch_replay',
        'malformed_receipt_retained','foreign_uid_receipt','foreign_world_receipt','out_of_order_receipt'}
    boundaries=[v for v in events if v['type']=='boundary']
    assert required<={v['case'] for v in boundaries} and all(v['passed'] for v in boundaries)
    assert summary['controller_deliveries']==summary['confirmed']==summary['suppressed_repeat_dispatches']==100
    assert summary['duplicate_effects']==summary['cross_world_execution']==0 and summary['passed']
    result={'passed':True,'confirmed':100,'cases':len(required),'boundary_checks':len(boundaries),
        'raw_authority_samples':sum(len(v) for v in by_id.values()),'duplicate_confirmations':0,'cross_world_deliveries':0}
    # The original result remains immutable when a stronger offline audit is added.
    target=e/'independent-results.json'
    if target.exists(): target=e/'independent-audit.json'
    with target.open('x',encoding='utf-8') as f: json.dump(result,f,indent=2)
    print(json.dumps(result))


if __name__=='__main__': main()
