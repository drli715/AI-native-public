"""Recompute V09 gates from native frames, independent server ticks and OS samples."""
import argparse
from array import array
from collections import Counter, defaultdict
import csv
import hashlib
import json
import math
import os
from pathlib import Path
from statistics import median
import struct


def load(path):
    return json.loads(path.read_text("utf-8-sig"))


def file_hash(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def check(ok, message):
    if not ok:
        raise ValueError(message)


def write(path, data):
    with path.open("x", encoding="utf-8") as stream:
        json.dump(data, stream, ensure_ascii=False, indent=2, allow_nan=False)


def stats(values):
    ordered = sorted(values)
    check(ordered, "Missing performance samples")
    return {"count": len(ordered), "p50": median(ordered),
            "p99": ordered[math.ceil(.99*len(ordered))-1], "max": ordered[-1]}


def frames(folder, start, end, lock):
    series = {key: array("Q") for key in ("frame", "agent", "query", "render")}
    previous = None
    rendered = skipped = late = peak = 0
    first = last = None
    with (folder/"frames.csv").open() as stream:
        for index, row in enumerate(csv.DictReader(stream), 1):
            a, b, tick = (int(row[key]) for key in ("start_ns", "end_ns", "tick"))
            check(int(row["sequence"]) == index and 0 < a < b and tick > 0, "Invalid frame sequence")
            if previous:
                check(0 <= a-previous < 10e9, "Frame gap/deadlock")
            previous = b
            if a < start:
                continue
            duration = b-a
            check(duration <= 10e9 and b <= end, "Frozen frame deadline or end boundary")
            first = a if first is None else first
            last = b
            peak = max(peak, int(row["pending"]))
            if not int(row["rendered"]):
                skipped += 1
                continue
            rendered += 1
            late += duration > 33_333_333
            series["frame"].append(duration)
            for key in ("agent", "query", "render"):
                series[key].append(int(row[key+"_ns"]))
    check(first is not None and first-start < 10e9 and end-last < 10e9, "Incomplete measured frame interval")
    check(rendered/(rendered+skipped) >= lock["minimum_rendered_fraction"], "Too few acquired surface frames")
    check(peak <= lock["max_pending"], "Queue exceeded frozen capacity")
    return {"rendered": rendered, "skipped": skipped, "over_33ms": late, "peak_pending":peak,
            "ns": {key: stats(values) for key,values in series.items()}}


def actions(folder, start, duration, header, lock):
    ids = header["ids"]
    records = {}
    required_ticks = set()
    counts = Counter()
    faults = Counter()
    measured = Counter()
    stage = folder.name
    with (folder/"actions.csv").open() as stream:
        for row in csv.DictReader(stream):
            role, uid, key, tick, world, wall = (int(row[k]) for k in ("role","uid","id","tick","world","wall_ns"))
            check(0 <= role < len(ids) and ids[role] == uid and world == header["world"], "Foreign role/world")
            pair = (role,key)
            dx,dy = float(row["dx"]),float(row["dy"])
            move = bool(key%2)
            check(math.isclose(math.hypot(dx,dy), float(move), abs_tol=1e-6), "Invalid controller input")
            event = row["event"]
            if event == "send":
                check(pair not in records and key == counts[role]+1, "Duplicate/out-of-order delivery")
                counts[role] += 1
                records[pair] = [tick,wall,dx,dy,None,None,None]
                required_ticks.add(tick)
            elif event == "result":
                r = records[pair]
                check(r[4] is None and tick>r[0] and wall>r[1] and (dx,dy)==tuple(r[2:4]), "Invalid/duplicate confirmation")
                success = int(row["result"])
                check(success in (0,1), "Unknown result")
                r[4:] = [tick,wall,success]
                required_ticks.add(tick)
                if r[1]>=start:
                    measured[role,move,"all"] += 1
                    measured[role,move,"success"] += success
            else:
                check(stage=="faults" and pair in records and event in
                      ("duplicate_rejected","world_rejected","session_rejected"), "Unexpected fault event")
                check(event=="duplicate_rejected" or role==0, "Unexpected injection target")
                faults[role,key,event] += 1
    check(len(counts)==6 and len(set(counts.values()))==1, "Incomplete six-way batch")
    for pair,r in records.items():
        check(r[4] is not None, "Missing confirmation")
        if stage=="faults":
            for name in (["duplicate_rejected","world_rejected","session_rejected"] if pair[0]==0 else ["duplicate_rejected"]):
                check(faults[*pair,name]==1, "Missing/duplicate fault rejection")
    for i in range(6):
        for move in (False,True):
            n=measured[i,move,"all"]
            check(n and measured[i,move,"success"]/n>=lock["minimum_success_fraction_per_role_and_kind"],
                  f"Insufficient real {'move' if move else 'stop'} effects for {header['roles'][i]}")
        check(sum(measured[i,m,"all"] for m in (True,False)) >= math.floor(duration/2*lock["minimum_batch_fraction"]),
              "Insufficient sustained action workload")
    return records, required_ticks, {"dispatched":len(records),"confirmed_success":sum(r[6] for r in records.values()),
        "known_failures":sum(1-r[6] for r in records.values()),"injected_rejections":sum(faults.values()),
        "per_role":[{label:[measured[i,m,"success"],measured[i,m,"all"]] for label,m in (("move",True),("stop",False))}
                    for i in range(6)]}


def authority(folder, wanted, records, header, start, end):
    snapshots = {}
    deltas = array("Q")
    prev_tick = prev_wall = previous_sim = None
    late = 0
    first = last = None
    with (folder/"authority.csv").open() as stream:
        rows=csv.reader(stream)
        next(rows)
        for row in rows:
            tick,wall,sim,players=map(int,row[:4])
            check(prev_tick is None or (tick==prev_tick+1 and wall>prev_wall and sim>=previous_sim),
                  "Missing/reordered raw server tick")
            if header["begin_ns"] <= wall <= end:
                check(players==6 and len(row)==34, "Incomplete native roster")
                for i,uid in enumerate(header["ids"]):
                    check(int(row[4+5*i])==uid and row[8+5*i]=="1", "Actor identity/death on server")
                if wall>=start and prev_wall is not None:
                    delta=wall-prev_wall
                    deltas.append(delta)
                    late+=delta>33_333_333
                    first=wall if first is None else first
                    last=wall
            if tick in wanted:
                snapshots[tick]=[(int(row[4+5*i]),float(row[5+5*i]),float(row[6+5*i]),int(row[7+5*i]))
                                 for i in range(6)]
            prev_tick,prev_wall,previous_sim=tick,wall,sim
    check(set(snapshots)==wanted and first is not None and first-start<10e9 and end-last<10e9,
          "Incomplete server evidence")
    for (role,_),r in records.items():
        source=snapshots[r[0]][role]
        actual=snapshots[r[4]][role]
        check(source[0]==actual[0]==header["ids"][role], "Cross-session effect")
        displacement=(actual[1]-source[1])*r[2]+(actual[2]-source[2])*r[3]
        effect=displacement>=.15 if (r[2] or r[3]) else bool(actual[3])
        check(bool(r[6])==(r[4]>=r[0]+3 and effect), "Server effect disagrees with terminal receipt")
    summary=stats(deltas)
    check(summary["max"]<=10e9, "Server tick deadlock")
    return {"tick_ns":summary,"over_33ms":late}


def resources(folder, start, end, lock):
    values=defaultdict(list)
    buckets=defaultdict(lambda: defaultdict(list))
    previous=None
    with (folder/"resources.csv").open() as stream:
        for row in csv.DictReader(stream):
            t=float(row["monotonic_s"])
            check(previous is None or 0 < t-previous < 30, "Missing OS resource samples")
            previous=t
            if start/1e9<=t<=end/1e9:
                hour=int((t-start/1e9)//3600)
                for key in ("private_bytes","working_set","handles"):
                    v=int(row[key])
                    check(v>0, "Invalid OS sample")
                    values[key].append(v)
                    buckets[key][hour].append(v)
    summary={key:stats(data) for key,data in values.items()}
    check(len(summary)==3, "Missing OS resource types")
    if folder.name=="soak":
        for key,data in buckets.items():
            y=[median(data[h]) for h in range(lock["settling_hours"],8)]
            xbar=(len(y)-1)/2
            slope=sum((i-xbar)*v for i,v in enumerate(y))/sum((i-xbar)**2 for i in range(len(y)))
            unit=1 if key=="handles" else 1024**2
            slope_limit=lock["maximum_handle_growth_per_hour" if key=="handles" else "maximum_linear_growth_MiB_per_hour"]
            growth_limit=lock["maximum_post_settling_handle_growth" if key=="handles" else "maximum_post_settling_growth_MiB"]
            check(slope/unit<=slope_limit and (y[-1]-y[0])/unit<=growth_limit, f"Unbounded {key} trend")
            summary[key].update(hourly_medians=y, slope_per_hour=slope)
    return summary


def verify_admission(folder, start):
    events = [json.loads(line) for line in (folder/"admission.jsonl").read_text("utf-8").splitlines()]
    check(events and events[-1]["event"] == "released", "Setup control did not release")
    release = events[-1]
    check(release["uids"] == start["ids"] and len(release["health"]) == 6 and
          all(h is not None and h > 0 for h in release["health"]) and
          6 <= release["elapsed_seconds"] < 61, "Invalid startup handoff")
    sources = set()
    pressed = set()
    targeted = False
    target_tick = 0
    fresh = "observed_tick" in release or "last_combat_tick" in release
    if fresh:
        observed, combat = release.get("observed_tick"), release.get("last_combat_tick")
        check(type(observed) is int and type(combat) is int and type(release["tick"]) is int and
              0 <= combat < observed < release["tick"], "Invalid fresh server confirmation")
    for item in events[:-1]:
        if item["event"] == "incoming_damage":
            check(item["role"] in start["roles"] and item["native_change"]["amount"] < 0, "Invalid native hit")
            if item["source"] is not None:
                check(item["source"] not in start["ids"], "Foreign party damage authorization")
                sources.add(item["source"])
        elif item["event"] == "party_targeted":
            active, tick = item.get("active"), item.get("tick")
            check(fresh and type(active) is bool and active != targeted and type(tick) is int and
                  target_tick < tick <= observed and (not active or tick <= combat),
                  "Invalid native targeting transition")
            targeted, target_tick = active, tick
        else:
            role = item["role"]
            check(item["event"] == "primary" and role in ("Gamer", "Guard"), "Invalid setup input")
            if item["down"]:
                check(role not in pressed and item["source"] in sources, "Unattributed/repeated startup attack")
                pressed.add(role)
            else:
                check(role in pressed, "Unpaired startup release")
                pressed.remove(role)
    check(not targeted, "Native targeting still active at handoff")
    check(not pressed, "Setup input still active at handoff")
    # Bind closure to the independent server roster before the performance clock.
    with (folder/"authority.csv").open() as stream:
        rows=csv.reader(stream)
        next(rows)
        for row in rows:
            if int(row[0])==release["tick"]:
                check(int(row[1])<=start["begin_ns"] and int(row[3])==6 and all(
                    int(row[4+i*5])==uid and row[7+i*5:9+i*5]==["1","1"]
                    for i,uid in enumerate(start["ids"])), "Startup roster/control handoff mismatch")
                break
        else:
            raise ValueError("Missing startup authority tick")
    return {"native_hits":sum(x["event"]=="incoming_damage" for x in events),
            "defensive_press_count":sum(x["event"]=="primary" and x["down"] for x in events),
            "elapsed_s":release["elapsed_seconds"]}


def audit(folder, config):
    stage=folder.name
    start=load(folder/"start.json")
    finish=load(folder/"finished.json")
    exit_record=load(folder/"exit.json")
    warm,seconds=config["duration_seconds"][stage]
    check(exit_record["exit_code"]==0 and exit_record["supervisor_error"] is None and
          start["pid"]==finish["pid"]==exit_record["pid"] and start["world"]==finish["world"] and
          start["stage"]==finish["stage"]==stage and finish["native_closed"] and finish["pending"]==0,
          "Process identity or closure mismatch")
    check(start["roles"]==config["roles"] and len(set(start["ids"]))==6 and start["model_requests"]==0 and
          start["agent"]==(stage!="baseline"),"Incorrect workload")
    check([start["warm_seconds"],start["measure_seconds"]]==[warm,seconds] and
          exit_record["elapsed_s"]>=warm+seconds, "Duration mismatch")
    begin=start["begin_ns"]+warm*10**9
    end=finish["end_ns"]
    check(end-begin>=seconds*10**9, "Short native wall clock interval")
    shots=list((folder/"visual/frames").glob("*.png"))
    check(shots,"Missing native scene PNG")
    readbacks=[]
    for shot in shots:
        metadata=load(shot.with_suffix(".json"))
        check(struct.unpack(">II",shot.read_bytes()[16:24])==(1280,720) and
              metadata["native_resolution"]==[1280,720] and metadata["source"]=="native_voxygen_scene_gpu" and
              metadata["frame"]["world"]==start["world"] and metadata["frame"]["actor"]==start["ids"][0],
              "Mismatched native render evidence")
        readbacks.append(int(metadata["gpu_readback_ns"]))
    budgets=[json.loads(line) for line in (folder/"visual/model.jsonl").read_text("utf-8").splitlines()]
    check(len(budgets)==1 and budgets[0]["final_budget"]["requests"]==0,"Unexpected inference")
    frame=frames(folder,begin,end,config["reliability"])
    records,ticks,action=actions(folder,begin,seconds,start,config["reliability"])
    server=authority(folder,ticks,records,start,begin,end)
    os_metrics=resources(folder,begin,end,config["resource_gate"])
    result={"stage":stage,"measured_s":(end-begin)/1e9,"frames":frame,"server":server,
            "actions":action,"resources":os_metrics,"startup_gpu_readback_ns":stats(readbacks),
            "save_and_shutdown_s":exit_record["elapsed_s"]-end/1e9}
    if config["revision"] >= 2:
        result["admission"] = verify_admission(folder, start)
    passed=(stage=="baseline" or 0 < frame["ns"]["agent"]["p99"] <= config["performance"]["combined_core_and_adapter_p99_ns"])
    result["passed"]=passed
    return result


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("folder",type=Path)
    parser.add_argument("--lock",type=Path,required=True)
    parser.add_argument("--final",action="store_true")
    args=parser.parse_args()
    config=load(args.lock)
    if not args.final:
        report=audit(args.folder,config)
        write(args.folder/"audit.json",report)
        check(report["passed"],"Combined main-thread core/adapter p99 exceeds 0.5 ms")
        return
    plan=load(args.folder/"plan.json")
    check(file_hash(args.lock)==plan["lock_sha256"] and plan["stages"]==config["stages"],"Plan changed")
    check(load(args.folder/"prepare/exit.json")["exit_code"]==0 and
          load(args.folder/"prepare/finished.json")["native_closed"],"Initial native save failed")
    for stage in config["stages"]:
        check(file_hash(args.folder/stage/"world/map.bin")==plan["map_sha256"],"Stage map differs from frozen map")
    reports=[audit(args.folder/s,config) for s in config["stages"] if s!="prepare"]
    check(all(r["passed"] for r in reports),"Stage did not pass recomputation")
    baseline=next(r for r in reports if r["stage"]=="baseline")
    active=next(r for r in reports if r["stage"]=="performance")
    delta={k:active["resources"][k]["p50"]-baseline["resources"][k]["p50"] for k in baseline["resources"]}
    write(args.folder/"final-results.json",{"passed":True,"profile":config["profile"],"stages":reports,
                                           "active_minus_baseline_resource_medians":delta})
    path=args.folder/"REPORT.md"
    path.write_text("# V09 压测通过\n\n"+"\n".join(
        f"- {r['stage']} 实测 {r['measured_s']:.1f} 秒，渲染 {r['frames']['rendered']} 帧，主线程 Agent p99 {r['frames']['ns']['agent']['p99']/1e6:.4f} ms，动作 {r['actions']['dispatched']} 次。"
        for r in reports)+"\n",encoding="utf-8")
    receipt=os.environ.get("V09_FINAL_AUDIT")
    if receipt:
        from run_v09 import atomic
        atomic(Path(receipt),{"task":"V09","stage":"final","run_id":os.environ["V09_RUN_ID"],"passed":True})


if __name__=="__main__":
    main()
