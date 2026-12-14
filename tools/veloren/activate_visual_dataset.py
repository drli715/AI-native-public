"""Activate an immutable prepared image plan only after a successful ledger reservation."""
import argparse
import hashlib
import json
from pathlib import Path
from visual_budget import reserve,claim_dataset


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--plan",type=Path,required=True)
    parser.add_argument("--output",type=Path,required=True)
    args=parser.parse_args();root=Path(__file__).resolve().parents[2]
    taskroot=(root/"runs/veloren/V07").resolve()
    assert args.plan.resolve().is_relative_to(taskroot) and args.output.resolve().is_relative_to(taskroot)
    assert not args.output.exists()
    plan=json.loads(args.plan.read_text("utf-8-sig"))
    assert plan["not_authorized_to_execute"] and plan["allocated_requests"]==plan["allocated_micro_cny"]==0
    rows=plan["samples"];assert len(rows)==plan["planned_requests"]
    assert len({r["id"] for r in rows})==len(rows)
    for row in rows:
        for key in ["image","state"]:
            path=Path(row[key]);assert path.resolve().is_relative_to(taskroot)
            assert hashlib.sha256(path.read_bytes()).hexdigest()==row[key+"_sha256"]
    ledger=taskroot/"model-budget.json";identity=plan["allocation_id"]
    reserve(ledger,identity,len(rows))
    allocation=claim_dataset(ledger,identity,len(rows),args.output)
    activated={**plan,"allocated_requests":allocation["requests"],"allocated_micro_cny":allocation["micro_cny"],
        "not_authorized_to_execute":False,"activation_plan_sha256":hashlib.sha256(args.plan.read_bytes()).hexdigest()}
    with args.output.open("x",encoding="utf-8") as output:
        output.write(json.dumps(activated,indent=2))
    print(json.dumps({"activated_samples":len(rows),"allocation":identity}))


if __name__=="__main__":main()
