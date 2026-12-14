"""Release only provably never-submitted allocation, retaining every failed/unknown attempt."""
import argparse
import hashlib
import json
import os
from pathlib import Path


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--evidence",type=Path,required=True)
    parser.add_argument("--stopped",action="store_true")
    args=parser.parse_args()
    root=Path(__file__).resolve().parents[2]
    folder=args.evidence.resolve()
    assert folder.is_relative_to((root/"runs/veloren/V07").resolve())
    manifest=json.loads((folder/"case-manifest.json").read_text())
    complete=(folder/"execution-summary.json").exists()
    assert complete or args.stopped,"Do not reconcile a live batch"
    ledger=root/"runs/veloren/V07/model-budget.json"
    lock=ledger.with_suffix(".allocation-lock")
    handle=os.open(lock,os.O_CREAT|os.O_EXCL|os.O_WRONLY);os.close(handle)
    try:
        data=json.loads(ledger.read_text());changes=[]
        processes=[]
        if (folder/"process-commands.jsonl").exists():
            processes=[json.loads(s) for s in (folder/"process-commands.jsonl").read_text().splitlines()]
        by_id={p["id"]:p for p in processes}
        for case in manifest["cases"]:
            if case["perception"]!="visual_selection":continue
            identity=folder.name+"-"+case["id"]
            if identity not in data["allocations"]:continue # JIT case never reserved/started.
            allocation=data["allocations"][identity]
            if "unsubmitted_reconciliation" in allocation:continue
            case_folder=folder/"cases"/case["id"]
            retained=None;proof=None;retained_cost=None
            if not case_folder.exists() and args.stopped:
                retained=0;retained_cost=0;proof="never started; stopped parent/children recorded"
            elif by_id.get(case["id"],{}).get("exit_code")==0:
                log=case_folder/"visual/model.jsonl"
                if log.exists():
                    rows=[json.loads(s) for s in log.read_text().splitlines()]
                    final=[r["final_budget"] for r in rows if "final_budget" in r]
                    if len(final)==1:
                        retained=final[0]["requests"]
                        retained_cost=max(retained*24000,final[0]["reserved_micro_cny"])
                        proof={"file":str(log.relative_to(root)),"sha256":hashlib.sha256(log.read_bytes()).hexdigest()}
            if retained is None:continue
            assert 0<=retained<=allocation["requests"]
            old=allocation["requests"];old_cost=allocation["micro_cny"]
            assert retained_cost<=old_cost
            allocation.update({"requests":retained,"micro_cny":retained_cost,
                "unsubmitted_reconciliation":{"original_upper_bound":old,"released_never_submitted":old-retained,
                    "failed_or_unknown_attempt_refund":False,"proof":proof}})
            changes.append({"allocation":identity,"released_never_submitted":old-retained})
        before=data["requests_allocated"]
        data["requests_allocated"]=sum(a["requests"] for a in data["allocations"].values())
        data["micro_cny_allocated"]=sum(a["micro_cny"] for a in data["allocations"].values())
        data["requests_ever_planned"]=data.get("requests_ever_planned",before)
        data["unsubmitted_released_total"]=data.get("unsubmitted_released_total",0)+before-data["requests_allocated"]
        pending=ledger.with_suffix(".pending.json");assert not pending.exists()
        pending.write_text(json.dumps(data,indent=2));pending.replace(ledger)
        output=folder/"unsubmitted-budget-reconciliation.json";assert not output.exists()
        output.write_text(json.dumps({"changes":changes,"failed_unknown_retained":True,
            "allocated_after":data["requests_allocated"]},indent=2))
        print(json.dumps({"released_unsubmitted":before-data["requests_allocated"],"retained_total":data["requests_allocated"]}))
    finally:
        lock.unlink()


if __name__=="__main__":main()
