"""Recompute task outcomes, native effects and C++ decisions; never trust success labels."""
import argparse
import csv
import ctypes as C
import hashlib
import json
import math
from pathlib import Path
import statistics


class View(C.Structure):
    _fields_ = [(n,t) for n,t in [
        ("size",C.c_uint32),("version",C.c_uint32),("family",C.c_uint32),("flags",C.c_uint32),
        ("sequence",C.c_uint64),("uid",C.c_uint64),("target_uid",C.c_uint64),("slot",C.c_int64),
        ("item_count",C.c_uint32),("reserved",C.c_uint32),
        *[(n,C.c_double*3) for n in ["position","home","goal","target"]],
        ("health",C.c_double),("target_health",C.c_double)]]


class Memory(C.Structure):
    _fields_ = [("phase",C.c_uint32),("seen",C.c_uint32),("decisions",C.c_uint64),
                ("last_position",C.c_double*3),("stalls",C.c_uint32),("turns",C.c_uint32),("reserved",C.c_double*4)]


class Command(C.Structure):
    _fields_ = [("size",C.c_uint32),("kind",C.c_uint32),("direction",C.c_double*3),
                ("argument",C.c_uint64),("finish_proposal",C.c_uint32),("phase",C.c_uint32)]


def pod(cls, data):
    assert set(data) == {n for n,_ in cls._fields_}, "Unexpected policy field; possible truth leak"
    value = cls()
    for name, typ in cls._fields_:
        setattr(value, name, typ(*data[name]) if issubclass(typ, C.Array) else data[name])
    return value


def unpack(value):
    return {n:list(getattr(value,n)) if isinstance(getattr(value,n),C.Array) else getattr(value,n)
            for n,_ in value._fields_}


def load(path):
    return json.loads(path.read_text("utf-8-sig"))


def lines(path):
    return [json.loads(line) for line in path.read_text("utf-8-sig").splitlines() if line]


def xy(a,b):
    return math.hypot(a[0]-b[0],a[1]-b[1])


def near(a,b,radius):
    return xy(a,b) <= radius and abs(a[2]-b[2]) <= 3


def audit_case(folder, case, process, choose, model_audit=None):
    base = {"id":case["id"],"seed":case["seed"],"family":case["family"],"policy":case["policy"],
            "success":False,"outcome":"not_run","actions":0,"wall_seconds":process.get("elapsed_seconds",0),
            "simulation_seconds":0,"decision_ns":0,"model_requests":0,"model_cost":0,"samples":0}
    if not (folder / "summary.json").exists() or process["exit_code"] != 0:
        base["outcome"] = "error" if process["pid"] else "not_run"
        base["reason"] = process.get("reason", "missing summary")
        if (folder / "trace.jsonl").exists():
            partial=lines(folder / "trace.jsonl")
            base["actions"]=sum(r["type"]=="execute" for r in partial)
            base["decision_ns"]=sum(r["decision_ns"] for r in partial if r["type"]=="decision")
            base["samples"]=sum(r["type"]=="authority" for r in partial)
            if base["actions"] and not process["exit_code"]:
                base["outcome"]="outcome_unknown"
        return base
    summary = load(folder / "summary.json")
    rows = lines(folder / "trace.jsonl")
    starts = [r for r in rows if r["type"] == "case"]
    assert len(starts)==1
    start = starts[0]
    if case["family"]=="deliver" and case.get("ownership_required",False):
        assert start.get("delivery_owned",False), "Required native ownership profile missing"
    if raw_fixture := next((r.get("fixture") for r in rows if r["type"]=="authority" and r.get("fixture")),None):
        assert raw_fixture["clear"] and raw_fixture["same_xy"]
        assert raw_fixture["position"][:2]==start["goal"][:2]
        assert abs(raw_fixture["native_ground"]-start["goal"][2])<=3
        assert abs(raw_fixture["position"][2]-raw_fixture["native_ground"]-0.1)<1e-4
    if start.get("application_abi",1)>=2 and case["family_index"]!=0:
        assert raw_fixture, "Missing native placement preflight"
    for name,key in [("seed","seed"),("family","family_index"),("policy","policy_index"),("world","world")]:
        assert start[name]==case[key] and summary[name]==case[key], (case["id"],name)
    assert start["initial_count"]==0 and process["initial_native_save_equal"]
    raw = [r for r in rows if r["type"]=="authority"]
    if case["family"]=="deliver" and start.get("delivery_owned",False):
        owned=[d for r in raw for d in r["drops"] if d["uid"]==start["target_uid"]]
        assert owned and owned[0]["owner_uid"]==start["uid"] and owned[0]["owner_soft"] is False
        assert raw_fixture["loot_owner_uid"]==start["uid"] and raw_fixture["ownership_seconds"]==180
    assert len(raw)>=3 and all(r["world"]==case["world"] and r["uid"]==start["uid"] for r in raw)
    assert all(b["tick"]>a["tick"] and b["simulation_ns"]>a["simulation_ns"] for a,b in zip(raw,raw[1:])), "Authority chronology"
    decisions = [r for r in rows if r["type"]=="decision"]
    executes = [r for r in rows if r["type"]=="execute"]
    receipts = [r for r in rows if r["type"]=="receipt"]
    assert len(executes)<=128 and len({r["id"] for r in executes})==len(executes), "Duplicate execution"
    assert len({r["id"] for r in receipts})==len(receipts), "Duplicate confirmation"
    previous = unpack(Memory())
    client_feedback = False
    feedback_before = {}
    for row in rows:
        if row["type"]=="client_damage_feedback":
            assert row["target_uid"]==start["target_uid"] and row["by"]==start["uid"] and row["amount"]<0
            client_feedback=True
        if row["type"]=="decision":
            feedback_before[row["id"]]=client_feedback
    for d in decisions:
        assert d["memory_before"]==previous
        v=pod(View,d["view"]); m=pod(Memory,d["memory_before"]); out=Command()
        assert v.family==case["family_index"] and v.uid==start["uid"] and v.home[:]==start["home"] and v.goal[:]==start["goal"]
        if v.flags&8:
            assert v.target_uid==start["target_uid"] and math.dist(v.position,v.target)<=24.6
        else:
            assert v.target_uid==0 and list(v.target)==[0,0,0]
        assert bool(v.flags&16)==feedback_before[d["id"]], "Damage feedback was not received by client"
        assert choose(case["policy_index"],C.byref(v),C.byref(m),C.byref(out))==0
        assert unpack(out)==d["command"] and unpack(m)==d["memory_after"] and d["replay_equal"], "Policy replay differs"
        previous=unpack(m)
    assert summary["actions"]==len(executes)<=len(decisions)
    assert summary.get("decision_count",summary["actions"])==len(decisions)
    missing_exec={d["id"] for d in decisions}-{e["id"] for e in executes}
    if missing_exec:
        assert missing_exec=={decisions[-1]["id"]} and summary["status"]=="outcome_unknown"
    if model_audit is None:
        assert summary["model_requests"]==0 and summary["model_cost"]==0
    else:
        base.update(model_audit(folder,case,summary,rows))
    assert summary["decision_ns"]==sum(d["decision_ns"] for d in decisions)
    by_receipt={r["id"]:r for r in receipts}
    by_decision={d["id"]:d for d in decisions}
    jump_releases=[r for r in rows if r["type"]=="jump_release"]
    jump_requests=0;jump_vertical_effects=0
    by_execute={e["id"]:e for e in executes}
    tracking=[r for r in rows if r["type"]=="controller_aim"]
    assert summary.get("tracking_calls",0)==len(tracking)
    assert summary.get("tracking_ns",0)==sum(r["tracking_ns"] for r in tracking)
    for track in tracking:
        e=by_execute[track["id"]]
        assert e["command"]["kind"]==2 and track["target_uid"]==e["command"]["argument"]==start["target_uid"]
        assert track["world"]==case["world"] and track["uid"]==start["uid"]
        v=pod(View,track["view"]);out=(C.c_double*3)()
        assert v.uid==start["uid"]
        result=choose.aim(C.byref(v),track["target_uid"],out)
        if track["direction"] is None:assert result==2
        else:assert result==0 and list(out)==track["direction"] and v.flags&8 and v.target_uid==start["target_uid"]
    for e in executes:
        assert e["world"]==case["world"] and e["uid"]==start["uid"] and e["duplicate_suppressed"]
        assert e["command"]==by_decision[e["id"]]["command"]
        if e["id"] not in by_receipt:
            assert summary["status"]=="outcome_unknown" and e is executes[-1]
            continue
        r=by_receipt[e["id"]]
        assert r["world"]==case["world"] and r["uid"]==start["uid"] and r["tick"]>e["baseline_tick"]
        segment=[t for t in raw if e["baseline_tick"]<t["tick"]<=r["tick"]]
        assert len(segment)>=3
        stable=segment[-3:]
        assert all(not t["attacking"] and math.hypot(*t["velocity"][:2])<=0.1 for t in stable), "Stop not confirmed"
        if e["command"]["kind"]==1 and e["command"]["argument"]==1:
            jump_requests+=1
            releases=[j for j in jump_releases if j["id"]==e["id"]]
            assert len(releases)==1 and releases[0]["world"]==case["world"]
            jump_vertical_effects+=any(t["position"][2]>e["baseline_position"][2]+0.1 and t["velocity"][2]>3.0 for t in segment)
        if r["success"]:
            c=e["command"]; kind=c["kind"]
            if kind==1:
                assert max(sum((t["position"][i]-e["baseline_position"][i])*c["direction"][i] for i in range(2)) for t in segment)>=0.6-1e-6
            elif kind==2:
                assert any(t["attacking"] for t in segment) and not segment[-1]["attacking"], "Swing is not a hit or kill"
            elif kind==3:
                assert segment[-1]["item_count"]==e["baseline_count"]+1
                assert all(drop["uid"]!=start["target_uid"] for drop in segment[-1]["drops"])
            elif kind==4:
                assert segment[-1]["item_count"]+1==e["baseline_count"]
                assert any(drop["uid"]!=start["target_uid"] for drop in segment[-1]["drops"])
    end = raw[-1]
    proposed=summary["status"]=="finish_proposed" and receipts and receipts[-1]["success"] and executes[-1]["command"]["finish_proposal"]==1
    alive=end["alive"] and end["health"]>0
    native_events=[(t["tick"],e) for t in raw for e in t["native_events"]]
    damage=[e for _,e in native_events if e["kind"]=="health" and e["uid"]==start["target_uid"] and e["by"]==start["uid"] and e["amount"]<0]
    deaths=[e for _,e in native_events if e["kind"]=="death" and e["uid"]==start["target_uid"] and e["by"]==start["uid"] and e["health"]<=0]
    if case["family"]=="navigate":
        success=proposed and alive and near(end["position"],start["goal"],1.5)
    elif case["family"]=="deliver":
        pickups=[e for e in executes if e["command"]["kind"]==3 and by_receipt.get(e["id"],{}).get("success")]
        drops=[e for e in executes if e["command"]["kind"]==4 and by_receipt.get(e["id"],{}).get("success")]
        assert all(t["item_count"] in [0,1] for t in raw)
        success=proposed and alive and len(pickups)==1 and len(drops)==1 and end["item_count"]==0 and any(d["amount"]==1 and d["uid"]!=start["target_uid"] and near(d["position"],start["home"],3.0) for d in end["drops"])
    else:
        initial_targets=[t["target"] for t in raw if t["target"]]
        assert initial_targets and initial_targets[0]["health"]==10 and initial_targets[0]["native_ai"]
        assert "Rat" in initial_targets[0]["body"] and "Male" in initial_targets[0]["body"]
        success=proposed and alive and bool(damage) and len(deaths)==1 and near(end["position"],start["home"],1.5)
    base.update({"success":bool(success),"outcome":"succeeded" if success else ("failed" if proposed else summary["status"]),
        "actions":len(executes),"wall_seconds":summary["wall_seconds"],"simulation_seconds":summary["simulation_seconds"],
        "decision_ns":summary["decision_ns"],"samples":len(raw),"native_player_damage_events":len(damage),"native_player_deaths":len(deaths),"reason":summary["reason"]})
    base.update({"tracking_calls":len(tracking),"tracking_ns":summary.get("tracking_ns",0)})
    base.update({"jump_requests":jump_requests,"jump_vertical_effects":jump_vertical_effects})
    return base


def main():
    p=argparse.ArgumentParser()
    p.add_argument("--evidence",type=Path,required=True)
    p.add_argument("--policy",type=Path,required=True)
    args=p.parse_args(); evidence=args.evidence.resolve()
    assert C.sizeof(View)==168 and C.sizeof(Memory)==80 and C.sizeof(Command)==48
    manifest=load(evidence / "case-manifest.json"); lock=load(evidence / "acceptance-lock.json"); pack=load(evidence / "taskpack.json")
    policy=evidence / "bin/veloren_gamer.dll"
    assert hashlib.sha256(policy.read_bytes()).hexdigest()==manifest["policy_sha256"]
    assert hashlib.sha256(args.policy.read_bytes()).hexdigest()==manifest["policy_sha256"]
    for file,key in [("taskpack.json","taskpack_sha256"),("acceptance-lock.json","lock_sha256")]:
        assert hashlib.sha256((evidence/file).read_bytes()).hexdigest()==manifest[key]
    dll=C.CDLL(str(policy)); choose=dll.vg_choose
    dll.vg_abi.argtypes=[]; dll.vg_abi.restype=C.c_uint64
    assert dll.vg_abi()==(lock.get("policy_application_abi",1)<<48)|(168<<32)|(80<<16)|48
    choose.argtypes=[C.c_uint32,C.POINTER(View),C.POINTER(Memory),C.POINTER(Command)];choose.restype=C.c_uint32
    if lock.get("policy_application_abi",1)>=2:
        choose.aim=dll.vg_aim;choose.aim.argtypes=[C.POINTER(View),C.c_uint64,C.POINTER(C.c_double)];choose.aim.restype=C.c_uint32
    planned=manifest["cases"]
    assert all(c.get("ownership_required",False)==bool(pack.get("delivery_ownership")) for c in planned)
    samples=pack["development" if manifest["development"] else "evaluation"]
    expected={(f,s["seed"],p) for f in pack["families"] for s in samples for p in ["candidate","direct"]}
    assert {(c["family"],c["seed"],c["policy"]) for c in planned}==expected and len(planned)==len(expected)
    processes=lines(evidence / "process-commands.jsonl"); by_id={r["id"]:r for r in processes}
    assert len(by_id)==len(processes) and set(by_id)<={c["id"] for c in planned}
    results=[audit_case(evidence / "cases" / c["id"],c,
        by_id.get(c["id"],{"pid":None,"exit_code":None,"reason":"not executed or interrupted before command receipt"}),choose) for c in planned]
    aggregate={}
    for policy_name in ["candidate","direct"]:
        rows=[r for r in results if r["policy"]==policy_name]
        aggregate[policy_name]={"successes":sum(r["success"] for r in rows),"denominator":len(rows),
            "families":{f:sum(r["success"] for r in rows if r["family"]==f) for f in pack["families"]},
            "total_actions":sum(r["actions"] for r in rows),"total_wall_seconds":sum(r["wall_seconds"] for r in rows),
            "total_simulation_seconds":sum(r["simulation_seconds"] for r in rows),"total_decision_ns":sum(r["decision_ns"] for r in rows),
            "total_tracking_calls":sum(r.get("tracking_calls",0) for r in rows),"total_tracking_ns":sum(r.get("tracking_ns",0) for r in rows),
            "model_requests":0,"model_cost":0}
    pairs=[]
    for family in pack["families"]:
        for sample in samples:
            a,b=[next(r for r in results if r["family"]==family and r["seed"]==sample["seed"] and r["policy"]==pol) for pol in ["candidate","direct"]]
            pairs.append({"family":family,"seed":sample["seed"],"candidate_success":a["success"],"direct_success":b["success"],"success_delta":int(a["success"])-int(b["success"]),"action_delta":a["actions"]-b["actions"],"wall_seconds_delta":a["wall_seconds"]-b["wall_seconds"]})
    candidate=aggregate["candidate"]
    jump_effects=sum(r.get("jump_vertical_effects",0) for r in results if r["policy"]=="candidate")
    qualified=not manifest["development"] and candidate["denominator"]==24 and candidate["successes"]>=20 and min(candidate["families"].values())>=6 and jump_effects>=lock["acceptance"].get("native_jump_evidence_min",0)
    report={"schema":"veloren-gamer-independent-v1","gamer_threshold_passed":qualified,"development":manifest["development"],
        "aggregate":aggregate,"cases":results,"pairs":pairs,"authority_samples":sum(r["samples"] for r in results),
        "duplicate_executions":0,"cross_world_executions":0,"policy_decisions_replayed":sum(r["actions"] for r in results),
        "controller_aim_calls_replayed":sum(r.get("tracking_calls",0) for r in results),
        "candidate_native_jump_effects":jump_effects,
        "scope":lock["scope"],"regressions_required_separately":True}
    out=evidence / "independent-results.json"
    assert not out.exists(), "Do not overwrite audit evidence"
    out.write_text(json.dumps(report,indent=2,ensure_ascii=False),"utf-8")
    with (evidence / "cases.csv").open("x",newline="",encoding="utf-8-sig") as f:
        writer=csv.DictWriter(f,fieldnames=sorted(set().union(*(r.keys() for r in results))));writer.writeheader();writer.writerows(results)
    print(json.dumps({"gamer_threshold_passed":qualified,"aggregate":aggregate,"authority_samples":report["authority_samples"]},indent=2))
    if not manifest["development"] and not qualified:
        raise SystemExit(2)


if __name__=="__main__":
    main()
