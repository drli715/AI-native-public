"""Application ABI and fail-closed input/unknown-target checks using the actual DLL."""
import argparse
import ctypes as C
import json
import math
from pathlib import Path
from check_v04_results import View, Memory, Command, unpack


def main():
    p=argparse.ArgumentParser()
    p.add_argument("--policy",type=Path,required=True)
    p.add_argument("--out",type=Path,required=True)
    args=p.parse_args()
    dll=C.CDLL(str(args.policy.resolve()))
    dll.vg_abi.restype=C.c_uint64
    assert dll.vg_abi()==(3<<48)|(168<<32)|(80<<16)|48
    choose=dll.vg_choose
    choose.argtypes=[C.c_uint32,C.POINTER(View),C.POINTER(Memory),C.POINTER(Command)]
    choose.restype=C.c_uint32
    checks=[]
    def rejected(name,view,mem=None,policy=0):
        m=Memory() if mem is None else mem
        out=Command(); old=bytes(m)
        assert choose(policy,C.byref(view) if view is not None else None,C.byref(m),C.byref(out))!=0
        assert bytes(m)==old
        checks.append(name)
    def view():
        v=View();v.size=C.sizeof(View);v.version=1;v.flags=1;v.health=100;v.slot=-1
        v.goal[1]=8
        return v
    rejected("null view",None)
    v=view();v.size-=1;rejected("short view",v)
    v=view();v.version=2;rejected("foreign application protocol",v)
    v=view();v.position[0]=math.nan;rejected("nonfinite self",v)
    v=view();v.flags|=8;v.target_health=math.nan;rejected("nonfinite visible target",v)
    v=view();v.reserved=1;rejected("reserved bits",v)
    rejected("unknown policy",view(),policy=2)
    v=view();v.flags|=1<<7;rejected("unknown status bit",v)
    m=Memory();m.decisions=128;rejected("decision budget",view(),m)
    v=view();v.flags|=255<<8;m=Memory();out=Command()
    assert choose(0,C.byref(v),C.byref(m),C.byref(out))==0 and out.kind==0
    checks.append("missing/all-blocked terrain cannot cause blind movement")
    v=view();v.flags|=1<<8;m=Memory();out=Command()
    assert choose(0,C.byref(v),C.byref(m),C.byref(out))==0 and out.kind==1 and out.argument==1
    checks.append("visible forward obstacle requests native jump")
    aim=dll.vg_aim;aim.argtypes=[C.POINTER(View),C.c_uint64,C.POINTER(C.c_double)];aim.restype=C.c_uint32
    v=view();v.family=2;out_aim=(C.c_double*3)(123,123,123)
    assert aim(C.byref(v),202,out_aim)==2 and list(out_aim)==[123,123,123]
    checks.append("tracking missing target releases without fabricated aim")
    v.flags|=8;v.target_uid=202;v.target_health=10;v.target[:]=[1,2,-1]
    assert aim(C.byref(v),203,out_aim)==2
    old=bytes(v);assert aim(C.byref(v),202,out_aim)==0 and bytes(v)==old
    assert abs(sum(x*x for x in out_aim)-1)<1e-12 and out_aim[2]<0
    checks.append("tracking fixed UID and three-dimensional aim")
    for policy in [0,1]:
        # A formerly seen target disappearing before any public damage feedback
        # must not cause a return/finish proposal or fabricate a dead target.
        v=view();v.family=2;m=Memory();m.seen=1;m.reserved[1]=7
        old=bytes(v);out=Command()
        assert choose(policy,C.byref(v),C.byref(m),C.byref(out))==0
        assert out.finish_proposal==0 and m.phase==0 and bytes(v)==old
        checks.append(f"policy{policy}: unknown target preserves search")
        # Hidden/nonexistent target storage is ignored when visibility is absent.
        v2=View.from_buffer_copy(v);v2.target[0]=123456;v2.target_health=-123
        before=Memory();before.seen=1;before.reserved[1]=7
        out2=Command()
        assert choose(policy,C.byref(v2),C.byref(before),C.byref(out2))==0
        assert unpack(out)==unpack(out2) and unpack(m)==unpack(before)
        checks.append(f"policy{policy}: absent fields cannot affect decisions")
    args.out.parent.mkdir(parents=True,exist_ok=True)
    with args.out.open("x",encoding="utf-8") as f:
        json.dump({"passed":True,"checks":checks,"application_pod_sizes":[168,80,48]},f,indent=2)
    print(f"PASS {len(checks)} application boundary checks")


if __name__=="__main__":
    main()
