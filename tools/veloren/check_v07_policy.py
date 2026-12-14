"""Replay the actual still-living-target counterexample against the V07 C++ policy."""
import argparse
import ctypes as C
import json
from pathlib import Path
from check_v04_results import View,Memory,Command,pod,unpack


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--policy",type=Path,required=True)
    parser.add_argument("--trace",type=Path,required=True)
    parser.add_argument("--output",type=Path,required=True)
    parser.add_argument("--lost-trace",type=Path)
    args=parser.parse_args()
    rows=[json.loads(x) for x in args.trace.read_text().splitlines()]
    examples=[r for r in rows if r["type"]=="decision" and r["memory_before"]["phase"]==1
        and r["view"]["family"]==2 and r["view"]["flags"]&8 and r["view"]["target_health"]>0]
    assert examples,"No actual living-target counterexample"
    dll=C.CDLL(str(args.policy.resolve()))
    choose=dll.vg_choose
    choose.argtypes=[C.c_uint32,C.POINTER(View),C.POINTER(Memory),C.POINTER(Command)]
    choose.restype=C.c_uint32
    results=[]
    for row in examples:
        view=pod(View,row["view"]);memory=pod(Memory,row["memory_before"]);command=Command()
        assert choose(0,C.byref(view),C.byref(memory),C.byref(command))==0
        assert command.finish_proposal==0 and memory.phase==0
        results.append({"source_decision":row["id"],"old_command":row["command"],
            "new_command":unpack(command),"new_memory":unpack(memory)})
    lost_results=[]
    if args.lost_trace:
        lost=[json.loads(x) for x in args.lost_trace.read_text().splitlines()]
        for row in lost:
            if row["type"]!="decision" or row["view"]["family"]!=2 or not (row["view"]["flags"]&16) or row["view"]["flags"]&8:
                continue
            view=pod(View,row["view"]);memory=pod(Memory,row["memory_before"]);command=Command()
            assert choose(0,C.byref(view),C.byref(memory),C.byref(command))==0
            assert command.finish_proposal==0 and memory.phase==0
            corrected=unpack(command)
            view.flags|=32
            memory=pod(Memory,row["memory_before"])
            assert choose(0,C.byref(view),C.byref(memory),C.byref(command))==0
            assert memory.phase==1
            lost_results.append({"source_decision":row["id"],"unknown_command":corrected,
                "explicit_native_death_command":unpack(command)})
        assert lost_results,"No actual hit-plus-lost-sight decisions"
    assert not args.output.exists()
    args.output.write_text(json.dumps({"passed":True,"actual_counterexamples":results,
        "lost_sight_counterexamples":lost_results},indent=2),encoding="utf-8")
    print("Actual living-target counterexample corrected:",len(results))


if __name__=="__main__":
    main()
