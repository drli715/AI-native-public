"""Actual DLL tests and reusable ctypes ABI for independent real-game replay."""
import argparse
import ctypes as C
import json
from pathlib import Path

U = C.c_uint64
class View(C.Structure):
    _fields_ = [(n,U) for n in 'size version role flags world character uid tick now_ns sampled_ns peer_uid food potions'.split()] + [(n,C.c_double*3) for n in ['position','home','peer']] + [('health',C.c_double),('roster',U*4)]
class Event(C.Structure):
    _fields_ = [(n,U) for n in 'size kind id world character source_role source_character recipient_role value deadline'.split()]
class Memory(C.Structure):
    _fields_ = [('w',U*160)]
class Command(C.Structure):
    _fields_ = [(n,U) for n in 'size kind id peer'.split()] + [('direction',C.c_double*3)]

def load(path):
    dll = C.CDLL(str(Path(path).resolve()))
    for name, args in [('init',[C.POINTER(View),C.POINTER(Memory)]),('validate',[C.POINTER(View),C.POINTER(Memory)]),('apply',[C.POINTER(View),C.POINTER(Event),C.POINTER(Memory)]),('choose',[C.POINTER(View),C.POINTER(Memory),C.POINTER(Command)]),('result',[C.POINTER(Memory),U,C.c_uint32]),('read',[C.POINTER(View),C.POINTER(Memory),U,U,U,U,C.POINTER(U)])]:
        fn=getattr(dll,'vn_'+name);fn.argtypes=args;fn.restype=C.c_uint32
    dll.vn_abi.restype=U
    assert [C.sizeof(t) for t in [View,Event,Memory,Command]] == [216,80,1280,56]
    assert dll.vn_abi()==(1<<48)|(216<<32)|(1280<<16)|56
    return dll

def decode(cls,data):
    x=cls()
    for n,t in cls._fields_:
        if issubclass(t,C.Array):getattr(x,n)[:]=data[n]
        else:setattr(x,n,data[n])
    return x

def main():
    p=argparse.ArgumentParser();p.add_argument('--policy',required=True,type=Path);p.add_argument('--out',required=True,type=Path);a=p.parse_args();d=load(a.policy);checks=[]
    def check(name,condition):
        assert condition,name
        checks.append(name)
    for role in range(1,5):
        v=View(size=216,version=1,role=role,flags=3,world=6001,character=100+role,uid=200+role,tick=30,now_ns=100,sampled_ns=100,peer_uid=204,food=1,potions=2,health=100,roster=(U*4)(101,102,103,104))
        m=Memory();check(f'init-{role}',d.vn_init(v,m)==0)
        for requester in range(1,5):
            for scope in range(3):
                out=U(999);code=d.vn_read(v,m,requester,100+requester,scope,1,C.byref(out));ok=scope==0 or requester==role
                check(f'access-{role}-{requester}-{scope}',code==(0 if ok else 5) and (ok or out.value==999))
            out=U(999);check(f'spoof-{role}-{requester}',d.vn_read(v,m,requester,99999,1,1,C.byref(out))==5 and out.value==999)
        e=Event(80,6,2,6001,100+role,role,100+role,role,42,300)
        check(f'new-{role}',d.vn_apply(v,e,m)==0)
        old=bytes(m);check(f'duplicate-{role}',d.vn_apply(v,e,m)==2 and bytes(m)==old)
        e.value=43;check(f'conflict-{role}',d.vn_apply(v,e,m)==3 and bytes(m)==old)
        e.id=1;check(f'out-of-order-{role}',d.vn_apply(v,e,m)==0)
        e.id=3;e.world=999;old=bytes(m);check(f'world-{role}',d.vn_apply(v,e,m)==5 and bytes(m)==old)
        e.world=6001;e.source_character=999;check(f'source-{role}',d.vn_apply(v,e,m)==5 and bytes(m)==old)
        e.source_character=100+role;e.deadline=29;check(f'expired-{role}',d.vn_apply(v,e,m)==4 and bytes(m)==old)
        e.deadline=300;e.kind=2 if role!=2 else 3;check(f'role-{role}',d.vn_apply(v,e,m)==5 and bytes(m)==old)
        e.kind=5;check(f'stop-event-{role}',d.vn_apply(v,e,m)==0);c=Command();check(f'choose-{role}',d.vn_choose(v,m,c)==0 and c.kind==0)
        check(f'busy-{role}',d.vn_choose(v,m,Command())==7)
        check(f'pending-restore-{role}',d.vn_validate(v,m)==5)
        check(f'unknown-{role}',d.vn_result(m,c.id,2)==0 and d.vn_choose(v,m,Command())==7 and d.vn_validate(v,m)==5)
        check(f'wrong-receipt-{role}',d.vn_result(m,c.id+1,1)==1)
        check(f'unknown-stays-blocked-{role}',d.vn_result(m,c.id,1)==7 and d.vn_validate(v,m)==5)
        d.vn_init(v,m)
        m.w[4]=10000;m.w[5]=10000;e.kind=5;e.id=10
        check(f'budget-event-{role}',d.vn_apply(v,e,m)==0)
        old=bytes(m);check(f'action-cap-{role}',d.vn_choose(v,m,Command())==6 and bytes(m)==old)
        d.vn_init(v,m)
        e.kind=6;e.id=100;check(f'highwater-{role}',d.vn_apply(v,e,m)==0);e.id=4;old=bytes(m);check(f'old-window-{role}',d.vn_apply(v,e,m)==4 and bytes(m)==old)
        d.vn_init(v,m);v.health=60;c=Command();check(f'auto-potion-{role}',d.vn_choose(v,m,c)==0 and c.kind==5 and c.peer==0);d.vn_result(m,c.id,1)
        v.potions=0;d.vn_init(v,m);check(f'auto-food-{role}',d.vn_choose(v,m,c)==0 and c.kind==5 and c.peer==1);d.vn_result(m,c.id,1)
        v.health=100;v.flags=7;v.peer[:]=[2,0,0];d.vn_init(v,m);check(f'auto-defense-{role}',d.vn_choose(v,m,c)==0 and c.kind==(2 if role==1 else 7));d.vn_result(m,c.id,1)
        e.kind=5;e.id=120;check(f'stop-overrides-danger-{role}',d.vn_apply(v,e,m)==0 and d.vn_choose(v,m,c)==0 and c.kind==0)
        d.vn_result(m,c.id,1)
        v.sampled_ns=0;v.now_ns=500000001;check(f'stale-view-{role}',d.vn_validate(v,m)==5)
    a.out.write_text(json.dumps(dict(status='passed',checks=checks,game_cases=0),indent=2),'utf-8');print(f'V06 actual DLL checks: {len(checks)} passed')

if __name__=='__main__':main()
