"""Independent native effects/C++ replay and image-origin/age/picking audit."""
import argparse
from collections import Counter
import ctypes as C
import hashlib
import json
import math
from functools import partial
from pathlib import Path
import struct
from check_v04_results import View,Memory,Command,audit_case,load,lines
from self_context import filter_scene


def picking(scene,state):
    selected=set()
    for obj in scene["objects"]:
        assert set(obj)<={"class","bbox","score","state","health_ratio","visibility"}
        assert obj["class"] in ["rat","apple_drop"] and 0<=obj["score"]<=1
        b=obj["bbox"]
        assert len(b)==4 and all(math.isfinite(v) and 0<=v<=1000 for v in b)
        assert b[0]<b[2] and b[1]<b[3]
        if obj["score"]<0.65:
            continue
        votes=Counter()
        for fx in [0.25,0.5,0.75]:
            for fy in [0.25,0.5,0.75]:
                x=b[0]+fx*(b[2]-b[0]);y=b[1]+fy*(b[3]-b[1])
                hits=[r for r in state["objects"] if r["bbox"][0]<=x<=r["bbox"][2] and r["bbox"][1]<=y<=r["bbox"][3]]
                if hits:
                    votes[min(hits,key=lambda r:r["depth"])["uid"]]+=1
        if votes:
            winner=max(votes,key=lambda uid:(votes[uid],-uid))
            if any(r["uid"]==winner and r["class"]==obj["class"] for r in state["objects"]):
                selected.add(winner)
    return selected


def audit_model(folder,case,summary,rows,*,centre_guard=False):
    logs=lines(folder/"visual/model.jsonl")
    states={}
    for path in sorted((folder/"visual/frames").glob("*.json")):
        state=load(path);png=path.with_suffix(".png").read_bytes()
        assert png[:8]==b"\x89PNG\r\n\x1a\n"
        assert struct.unpack(">II",png[16:24])==(1280,720)
        assert state["native_resolution"]==[1280,720]
        assert state["source"]=="native_voxygen_scene_gpu" and state["permission"]=="NA_PLAYER"
        assert state["frame"]["world"]==case["world"]
        assert state["gpu_readback_ns"]<=15_000_000_000
        states[state["frame"]["sequence"]]=state
    assert states and len(states)<=512,"Actual native rendering required in both arms"
    received={};ages=[];latencies=[];errors=Counter();usage_cost=0
    for row in logs:
        if "result" not in row:
            continue
        f=row["frame"];state=states[f["sequence"]]
        assert f==state["frame"] and f["world"]==case["world"]
        ages.append(row["frame_age_ns"]);latencies.append(row["inference_ns"])
        if "scene" in row["result"]:
            assert row["frame_age_ns"]<=5_000_000_000
            if "raw_scene" in row["result"]:
                own=next((o["bbox"] for o in state["objects"] if o["uid"]==f["actor"]),None)
                filtered,count=filter_scene(row["result"]["raw_scene"],own,centre_guard=centre_guard)
                assert filtered==row["result"]["scene"] and count==row["result"]["self_filter_count"]
            expected=picking(row["result"]["scene"],state)
            assert set(row["result"]["selected_uids"])==expected
            for uid in expected:
                received[(f["captured_ns"],uid)]=f["captured_ns"]+row["frame_age_ns"]
            usage_cost+=row["result"]["usage"]["estimated_micro_cny"]
        else:
            errors[row["result"]["error"]]+=1
    native_deaths={}
    for row in rows:
        if row["type"]=="authority":
            for event in row.get("native_events",[]):
                if event["kind"]=="death":
                    native_deaths[event["uid"]]=event
        if row["type"] not in ["decision","controller_aim"]:
            continue
        v=row["view"];gate=row["perception"]
        expected_mode="visual" if case["perception"]=="visual_selection" else "structured"
        assert gate["mode"]==expected_mode and gate["world"]==case["world"]
        if v["flags"]&32:
            life=gate["native_life"]
            assert case["family"]=="combat" and life["dead"] is True
            assert life["source"]=="authorized_native_death_subscription"
            assert life["uid"]==summary["target_uid"] and life["receipt_sequence"]>0
            assert life["uid"] in native_deaths,"Life receipt before independently recorded native death"
            assert life["health"]==native_deaths[life["uid"]]["health"]
            if expected_mode=="visual":
                key=(life["grounded_captured_ns"],life["uid"])
                assert key in received and received[key]<=life["checked_ns"],"Native life before image grounding"
            if not (v["flags"]&8):
                assert v["target_uid"]==0 and v["target"]==[0,0,0],"Life channel exposed hidden pose"
        if expected_mode=="visual" and v["flags"]&8:
            assert gate["allowed"] and gate["target_uid"]==v["target_uid"]
            assert 0<=gate["checked_ns"]-gate["source_captured_ns"]<=5_000_000_000
            key=(gate["source_captured_ns"],v["target_uid"])
            assert key in received and received[key]<=gate["checked_ns"],"Admission before inference receipt"
    requests=summary["model_requests"];reserved=summary["model_reserved_micro_cny"]
    assert isinstance(requests,int) and 0<=requests<=16
    assert reserved>=requests*24000 and usage_cost<=reserved
    if case["perception"]=="structured_selection":
        assert requests==0 and reserved==0 and not received
    final=[r["final_budget"] for r in logs if "final_budget" in r]
    assert len(final)==1 and final[0]["requests"]==requests
    return {"model_requests":requests,"model_reserved_micro_cny":reserved,
        "task_wall_seconds":summary["task_wall_seconds"],"perception_wait_frames":sum(r["type"]=="perception_wait" for r in rows),
        "model_estimated_usage_micro_cny":usage_cost,"rendered_samples":len(states),
        "model_errors":dict(errors),"inference_ns":latencies,"frame_age_ns":ages,
        "gpu_readback_ns":[s["gpu_readback_ns"] for s in states.values()],
        "stale_or_foreign_image_acceptances":0}


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--evidence",type=Path,required=True)
    parser.add_argument("--policy",type=Path,required=True)
    parser.add_argument("--output",type=Path)
    args=parser.parse_args();evidence=args.evidence.resolve()
    manifest=load(evidence/"case-manifest.json");pack=load(evidence/"taskpack.json")
    lock=load(evidence/"acceptance-lock.json");policy=evidence/"bin/veloren_gamer.dll"
    assert hashlib.sha256(policy.read_bytes()).hexdigest()==manifest["policy_sha256"]
    assert hashlib.sha256(args.policy.read_bytes()).hexdigest()==manifest["policy_sha256"]
    for file,key in [("taskpack.json","taskpack_sha256"),("acceptance-lock.json","lock_sha256")]:
        assert hashlib.sha256((evidence/file).read_bytes()).hexdigest()==manifest[key]
    dll=C.CDLL(str(policy));dll.vg_abi.restype=C.c_uint64
    assert dll.vg_abi()==(3<<48)|(168<<32)|(80<<16)|48
    choose=dll.vg_choose
    choose.argtypes=[C.c_uint32,C.POINTER(View),C.POINTER(Memory),C.POINTER(Command)]
    choose.restype=C.c_uint32
    choose.aim=dll.vg_aim;choose.aim.argtypes=[C.POINTER(View),C.c_uint64,C.POINTER(C.c_double)]
    choose.aim.restype=C.c_uint32
    planned=manifest["cases"];samples=pack["development" if manifest["development"] else "evaluation"]
    arms=["structured_selection"] if manifest.get("local_capture_only") else ["visual_selection","structured_selection"]
    expected={(f,s["seed"],arm) for f in pack["families"] for s in samples for arm in arms}
    assert {(c["family"],c["seed"],c["perception"]) for c in planned}==expected
    assert len(planned)==len(expected) and all(c["policy_index"]==0 for c in planned)
    processes=lines(evidence/"process-commands.jsonl");by_id={p["id"]:p for p in processes}
    assert len(by_id)==len(processes)
    results=[]
    for case in planned:
        process=by_id.get(case["id"],{"pid":None,"exit_code":None,"reason":"not_run"})
        folder=evidence/"cases"/case["id"]
        try:
            model_audit=partial(audit_model,centre_guard=lock.get("self_context_guard",{}).get("rat_centre_inside_own_is_unknown",False))
            result=audit_case(folder,case,process,choose,model_audit=model_audit)
        except (AssertionError,KeyError,ValueError) as error:
            result={"id":case["id"],"family":case["family"],"seed":case["seed"],
                "success":False,"outcome":"integrity_error","reason":str(error)}
        result["perception"]=case["perception"];results.append(result)
    aggregate={}
    for arm in ["visual_selection","structured_selection"]:
        rows=[r for r in results if r["perception"]==arm]
        aggregate[arm]={"successes":sum(r["success"] for r in rows),"denominator":len(rows),
            "families":{f:sum(r["success"] for r in rows if r["family"]==f) for f in pack["families"]}}
    passed=not manifest["development"] and all(a["denominator"]==24 and a["successes"]>=20
        and min(a["families"].values())>=6 for a in aggregate.values())
    pairs=[]
    for family in pack["families"]:
        for sample in samples:
            group=[r for r in results if r["family"]==family and r["seed"]==sample["seed"]]
            if len(group)!=2:continue
            a=next(r for r in group if r["perception"]=="structured_selection")
            b=next(r for r in group if r["perception"]=="visual_selection")
            pairs.append({"family":family,"seed":sample["seed"],"structured_success":a["success"],"visual_success":b["success"],
                "success_delta":int(b["success"])-int(a["success"]),
                "action_delta":b.get("actions",0)-a.get("actions",0),
                "task_wall_delta_seconds":b.get("task_wall_seconds",0)-a.get("task_wall_seconds",0),
                "simulation_delta_seconds":b.get("simulation_seconds",0)-a.get("simulation_seconds",0),
                "visual_model_requests":b.get("model_requests"),"visual_reserved_micro_cny":b.get("model_reserved_micro_cny")})
    report={"schema":"veloren-v07-independent-task-audit-v1","paired_task_threshold_passed":passed,
        "development":manifest["development"],"aggregate":aggregate,"cases":results,"pairs":pairs,
        "field_evaluation_required_separately":True,"regressions_required_separately":True,
        "model_budget_ledger_required_separately":True,"lock_scope":lock["scope"]}
    path=args.output or evidence/"independent-task-results.json";assert not path.exists()
    path.write_text(json.dumps(report,ensure_ascii=False,indent=2),encoding="utf-8")
    print(json.dumps({"paired_task_threshold_passed":passed,"aggregate":aggregate},indent=2))
    if not manifest["development"] and not passed:
        raise SystemExit(2)


if __name__=="__main__":
    main()
