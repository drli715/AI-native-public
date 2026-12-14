"""Recompute V06 evidence from raw server samples and actual C++ DLL replay."""
import argparse
import ctypes as C
import hashlib
import json
from pathlib import Path
from check_v06_policy import View,Event,Memory,Command,load,decode
from run_v03 import fnv

def read(path):return json.loads(path.read_text('utf-8-sig'))
def digest(path):return hashlib.sha256(path.read_bytes()).hexdigest()

def audit(evidence,policy):
    e=Path(evidence);manifest=read(e/'case-manifest.json');lock=read(e/'acceptance-lock.json');commands=[json.loads(s)for s in(e/'process-commands.jsonl').read_text('utf-8').splitlines()];d=load(policy)
    assert digest(Path(policy))==manifest['policy_sha256'],'policy hash'
    assert digest(e/'acceptance-lock.json')==manifest['lock_sha256'],'acceptance changed'
    assert digest(e/'taskpack.json')==manifest['taskpack_sha256'],'taskpack changed'
    assert not manifest['prepare'],'preparation is not evaluation'
    world_token=(e/'world/agent-world-id').read_text('utf-8').strip();map_path=e/'world/map.bin';map_hash=fnv(map_path.read_bytes())
    assert world_token==manifest['world_token'] and world_token.startswith('v06-native-world-'),'native world token'
    assert digest(map_path)==manifest['initial_map_sha256'],'native map fingerprint'
    assert len(commands)==4 and len({c['pid']for c in commands})==4,'four distinct processes'
    assert all(c['exit_code']==0 for c in commands),'process failure'
    if not manifest['development']:assert manifest['processes']==[dict(epoch=i,seconds=1800 if i==0 else 4,mode='evaluate')for i in range(4)],'formal process plan'
    for i,c in enumerate(commands):
        assert all(c[k]==manifest['processes'][i][k]for k in ['epoch','seconds','mode']),'process plan mismatch'
        assert c['argv'][-2:]==[c['mode'],str(i)]and c['argv'][-3]==str(c['seconds']),'actual process arguments'
    total_events=duplicate=out_of_order=isolation=interruptions=executions=authorities=0;barters=[];durations=[];tick_rates=[];simulation_seconds=[];last_saved=None;prior_db=None;prior_inventory=None
    per_role=[0]*4;all_actions=set();native_uses=0;max_trace=0;max_memory=0;known_failures=[0]*4;successes=[0]*4
    for epoch,command in enumerate(commands):
        assert command['epoch']==epoch
        folder=e/f'epoch-{epoch}';rows=[json.loads(s)for s in(folder/'trace.jsonl').read_text('utf-8').splitlines()];max_trace=max(max_trace,len(rows));assert len(rows)<=lock['limits']['trace_records_per_process']
        initials=[r for r in rows if r['type']=='initial'];restored=[r for r in rows if r['type']=='restored'];ends=[r for r in rows if r['type']=='run_end'];checkpoints=[r for r in rows if r['type']=='checkpoint'];assert len(initials)==len(restored)==len(ends)==len(checkpoints)==1
        initial=initials[0];assert len(set(initial['roster']))==4 and len(set(initial['uids']))==4
        # Native UID counters can restart in a new Server. A fresh process and
        # host instance (epoch*4+role) retire all old core handles; CharacterId
        # and the world marker, rather than numeric UID inequality, persist.
        assert restored[0]['from_checkpoint']==(epoch>0)
        assert restored[0]['world_token']==world_token and restored[0]['map_hash']==map_hash,'restored native world identity'
        if last_saved is not None:assert restored[0]['memories']==last_saved['memories'] and initial['roster']==last_saved['roster'],'checkpoint recovery'
        before=read(folder/'native-save-before.json');after=read(folder/'native-save-after.json')
        for role,character in enumerate(initial['roster']):
            assert any(row[0]==character and ['V06-Guard','V06-Merchant','V06-Medic','V06-Visitor'][role] in row for row in after['character']),'native CharacterId role mapping'
        if prior_db is not None:assert before==prior_db,'native database handoff'
        if epoch>0:assert before==after,'native inventory/body/skills/waypoint changed during restore-only patrol'
        prior_db=after
        memory=[Memory()for _ in range(4)];active={};pending_decision={};authority={};last_tick=0;last_sim=0;last_event=[0]*4;cancel_requests=set();role_seen=[False]*4
        for i,w in enumerate(restored[0]['memories']):assert len(w)==160;memory[i].w[:]=w
        last_inventory=[None]*4;first_inventory=None
        for r in rows:
            kind=r['type']
            if kind=='authority':
                authorities+=1;t=r['tick'];assert (not last_tick or t==last_tick+1) and r['simulation_ns']>=last_sim,'authority order/gap';last_tick=t;last_sim=r['simulation_ns'];authority[t]=r
                if first_inventory is None and all(x['snapshot']for x in r['actors']):
                    first_inventory=[(x['food'],x['potions'])for x in r['actors']]
                    if prior_inventory is not None:assert first_inventory==prior_inventory,'native inventory did not restore'
                for i,a in enumerate(r['actors']):
                    s=a['snapshot']
                    if s is not None:
                        role_seen[i]=True;assert not a['native_ai'],'two controller owners';assert s['uid']==initial['uids'][i] and s['alive'],'identity/alive'
                        last_inventory[i]=(a['food'],a['potions'])
                        inputs=a['controller'];assert inputs is not None and not inputs['jump'],'unexpected native input'
                        if inputs['primary']:assert i in active and active[i]['kind']==2,'unowned primary'
                        if inputs['roll']:assert i in active and active[i]['kind']==7,'unowned roll'
                        if sum(x*x for x in inputs['move'])>1e-8:
                            assert i in active and active[i]['kind']in[1,7],'unowned native movement'
                            assert sum(inputs['move'][j]*active[i]['command']['direction'][j]for j in range(2))>=0.99,'wrong movement parameters'
                continue
            if kind=='event':
                i=r['role']-1;v=decode(View,r['view']);ev=decode(Event,r['event']);old=bytes(memory[i]);code=d.vn_apply(v,ev,memory[i]);assert code==r['code'],'event replay'
                if code==0:
                    total_events+=1;per_role[i]+=1
                    if ev.id<last_event[i]:out_of_order+=1
                    last_event[i]=max(last_event[i],ev.id)
                elif code==2:duplicate+=1;assert bytes(memory[i])==old,'duplicate mutation'
                else:assert bytes(memory[i])==old,'rejected mutation'
                continue
            if kind=='decision':
                i=r['role']-1;v=decode(View,r['view']);c=Command();assert d.vn_choose(v,memory[i],c)==0,'choose replay';actual=r['command'];assert(c.size,c.kind,c.id,c.peer)==tuple(actual[n]for n in['size','kind','id','peer']);assert all(abs(c.direction[j]-actual['direction'][j])<1e-12 for j in range(3));pending_decision[i]=r;continue
            if kind=='execute':
                i=r['role']-1;key=(r['role'],r['id']);assert key not in all_actions,'duplicate execute';all_actions.add(key);assert i not in active and i in pending_decision,'one active owner';assert r['world']==6001 and r['uid']==initial['uids'][i],'cross world/actor';dec=pending_decision.pop(i);assert dec['command']==r['command'];active[i]=r;executions+=1;continue
            if kind=='cancel_requested':
                i=r['role']-1;assert i in active and active[i]['id']==r['id'] and active[i]['kind']==1;cancel_requests.add((i,r['id']));continue
            if kind=='native_trade':barters.append(dict(epoch=epoch,**r));continue
            if kind=='receipt':
                i=r['role']-1;start=active.pop(i);assert r['id']==start['id'] and r['tick']>start['tick'];samples=[a for t,a in authority.items()if start['tick']<t<=r['tick']];assert len(samples)>=3
                for a in samples[-3:]:
                    assert a['actors'][i]['snapshot'] is not None,'missing action actor'
                    x=a['actors'][i];assert x['grounded'] and x['ready'] and not x['rolling'] and not x['snapshot']['attacking'] and all(abs(v)<=0.1 for v in x['snapshot']['velocity']),'false neutral'
                    assert x['controller']['move']==[0,0] and not x['controller']['primary'] and not x['controller']['jump'] and not x['controller']['roll'],'inputs not released'
                actual_effect=start['kind']==0
                if start['kind']==1:
                    direction=start['command']['direction'];actual_effect=any(sum((a['actors'][i]['snapshot']['position'][j]-start['position'][j])*direction[j]for j in range(2))>=0.15 for a in samples)
                    assert any(sum(a['actors'][i]['controller']['move'][j]*direction[j]for j in range(2))>=0.99 for a in samples),'no actual movement input'
                if start['kind'] in [3,4]:
                    item='common.items.food.cheese' if start['kind']==3 else 'common.items.consumable.potion_minor';field='food'if start['kind']==3 else'potions';trades=[x for x in barters if x['epoch']==epoch and x['from']==i+1 and start['tick']<x['tick']<=r['tick'] and x['item']==item];assert len(trades)==1,'trade receipt'
                    b=trades[0]['before'];last=samples[-1]['actors'];actual_effect=last[i][field]==b[0]-1 and last[3][field]==b[1]+1
                if start['kind']==2:
                    actual_effect=any(a['actors'][i]['snapshot']['attacking']for a in samples)
                    assert any(a['actors'][i]['controller']['primary']for a in samples),'no primary input'
                if start['kind']==7:
                    actual_effect=any(a['actors'][i]['rolling']for a in samples)
                    assert any(a['actors'][i]['controller']['roll']for a in samples),'no roll input'
                if start['kind']==5:
                    field='potions'if start['command']['peer']==0 else'food';base=authority[start['tick']]['actors'][i][field];actual_effect=any(a['actors'][i][field]==base-1 for a in samples);native_uses+=int(actual_effect and field=='potions')
                if start['kind']==6:
                    actual_effect=any(x['epoch']==epoch and x['to']==i+1 and start['tick']<x['tick']<=r['tick'] for x in barters)
                assert r['effect']==actual_effect,'false effect'
                if r['result']==3:assert(i,r['id'])in cancel_requests and actual_effect,'no actual interruption';interruptions+=1
                else:
                    assert r['result']==(1 if actual_effect else 0)
                    if actual_effect:successes[i]+=1
                    else:known_failures[i]+=1
                assert d.vn_result(memory[i],r['id'],r['result'])==0,'receipt replay';continue
            if kind=='isolation':
                isolation+=1;i=r['role']-1;role=r['requester'];v=decode(View,r['view']);out=C.c_uint64(2**64-1);code=d.vn_read(v,memory[i],role,r['requester_character'],r['scope'],r['subject'],C.byref(out));expected=0 if r['requester_character']==initial['roster'][role-1] and (r['scope']==0 or role==i+1) else 5;assert code==r['code']==expected==r['expected'] and out.value==r['value'],'isolation replay';assert expected==0 or r['value']==2**64-1,'leaked private value'
        assert all(role_seen) and not active and not pending_decision,'missing role or pending action'
        assert rows[-1]['type']=='checkpoint' and sum(r['type']=='server_closed'and r['players']==0 for r in rows)==1
        duration=ends[0];assert duration['wall_seconds']>=command['seconds'] and duration['final_simulation_ns']-duration['initial_simulation_ns']>=command['seconds']*1e9
        # Every authoritative sample within the timed interval has all four roles.
        for t,a in authority.items():
            if duration['initial_tick']<=t<=duration['final_tick']:assert a['players']==4 and all(x['snapshot'] and x['snapshot']['alive']for x in a['actors']),'incomplete four-role duration'
        durations.append(duration['wall_seconds']);tick_rates.append((duration['final_tick']-duration['initial_tick'])/duration['wall_seconds']);simulation_seconds.append((duration['final_simulation_ns']-duration['initial_simulation_ns'])/1e9);state=read(e/f'state-{epoch}.json');assert state['memories']==checkpoints[0]['memories']==[list(m.w)for m in memory],'saved memory mismatch';assert state['roster']==initial['roster'];assert digest(e/f'state-{epoch}.json')==read(folder/'checkpoint-receipt.json')['sha256']
        assert state['schema']=='veloren-v06-state-v2'and state['world_token']==world_token and state['map_hash']==map_hash,'saved native world identity'
        assert state['native_save_hash']==fnv((folder/'native-db.sqlite').read_bytes()),'saved native generation'
        max_memory=max(max_memory,max(C.sizeof(m)for m in memory));last_saved=state;prior_inventory=last_inventory
    formal=not manifest['development'];assert total_events>0 and duplicate>0 and out_of_order>0,'event coverage';assert interruptions>=1 and isolation>=48
    assert sum(x['item'].endswith('cheese')for x in barters)>=1 and sum(x['item'].endswith('potion_minor')for x in barters)>=1 and native_uses>=1,'role services'
    if formal:assert durations[0]>=lock['acceptance']['continuous_wall_seconds_min'] and total_events>=lock['acceptance']['events_min']
    return dict(status='passed'if formal else'development_passed',qualified=formal,continuous_wall_seconds=durations[0],actual_tick_hz=tick_rates[0],tick_hz_per_process=tick_rates,simulation_seconds_per_process=simulation_seconds,processes=4,recovery_transitions=3,events=total_events,events_per_role=per_role,duplicates_suppressed=duplicate,out_of_order_accepted=out_of_order,isolation_checks=isolation,isolation_violations=0,actual_interruptions=interruptions,native_trades=len(barters),native_potion_uses=native_uses,authority_samples=authorities,executions=executions,known_action_failures_per_role=known_failures,successful_actions_per_role=successes,duplicate_executions=0,cross_world_executions=0,max_memory_bytes_per_role=max_memory,max_trace_records=max_trace,models=0,scope=lock['qualification'])

def main():
    p=argparse.ArgumentParser();p.add_argument('--evidence',type=Path,required=True);p.add_argument('--policy',type=Path,required=True);p.add_argument('--output',type=Path,help='Fresh directory for results; keep source evidence immutable');a=p.parse_args()
    output=a.output.resolve() if a.output else a.evidence
    if a.output:output.mkdir(parents=True,exist_ok=False)
    result=audit(a.evidence,a.policy);path=output/'independent-results.json';assert not path.exists();path.write_text(json.dumps(result,indent=2),'utf-8');print(json.dumps(result,ensure_ascii=False))
if __name__=='__main__':main()
