"""Persistent conservative V07 allocations across every process and evidence cycle."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re

MAX_REQUESTS=1024
MAX_MICRO_CNY=25_000_000
PER_REQUEST=24_000


def authorized_limits(ledger,data):
    """Keep defaults unless this cohort binds an explicit local user authorization."""
    if data["max_requests"] is not None or data["max_micro_cny"] is not None:
        assert data["max_requests"]==MAX_REQUESTS and data["max_micro_cny"]==MAX_MICRO_CNY
        return MAX_REQUESTS,MAX_MICRO_CNY
    name=data["authorization_file"]
    assert isinstance(name,str) and Path(name).name==name
    path=Path(ledger).parent/name
    raw=path.read_bytes()
    assert hashlib.sha256(raw).hexdigest()==data["authorization_sha256"]
    authorization=json.loads(raw)
    assert authorization["schema"]=="veloren-v07-user-authorization-v1"
    assert authorization["task"]=="V07" and authorization["destination"]=="maas.qianwenaiapi.com"
    assert authorization["unlimited"] is True
    assert authorization["max_requests"] is None and authorization["max_micro_cny"] is None
    return None,None


def claim_dataset(ledger,allocation,requests,manifest):
    """Bind an advance field reservation to exactly one immutable manifest."""
    ledger=Path(ledger).resolve();manifest=Path(manifest).resolve()
    assert not manifest.exists()
    lock=ledger.with_suffix(".allocation-lock")
    handle=os.open(lock,os.O_CREAT|os.O_EXCL|os.O_WRONLY)
    try:
        os.close(handle)
        data=json.loads(ledger.read_text(encoding="utf-8"))
        entry=data["allocations"][allocation]
        assert entry["requests"]==requests and entry["micro_cny"]==requests*PER_REQUEST
        assert "dataset_manifest" not in entry and "unsubmitted_reconciliation" not in entry
        entry["dataset_manifest"]=str(manifest)
        pending=ledger.with_suffix(".pending.json");assert not pending.exists()
        pending.write_text(json.dumps(data,indent=2),encoding="utf-8");pending.replace(ledger)
        return entry
    finally:
        lock.unlink()


def settle_completed(ledger,allocation,case_folder,exit_code):
    """After wait() proves child exit, release only its final unused request slots."""
    if exit_code!=0:
        return None
    case_folder=Path(case_folder).resolve()
    log=case_folder/"visual/model.jsonl"
    if not log.is_file():
        return None
    rows=[json.loads(s) for s in log.read_text(encoding="utf-8").splitlines()]
    final=[r["final_budget"] for r in rows if "final_budget" in r]
    if len(final)!=1:
        return None
    requests=final[0]["requests"]
    assert isinstance(requests,int) and not isinstance(requests,bool) and requests>=0
    retained_cost=max(requests*PER_REQUEST,final[0]["reserved_micro_cny"])
    ledger=Path(ledger).resolve()
    lock=ledger.with_suffix(".allocation-lock")
    handle=os.open(lock,os.O_CREAT|os.O_EXCL|os.O_WRONLY)
    try:
        os.close(handle)
        data=json.loads(ledger.read_text(encoding="utf-8"))
        assert data["requests_allocated"]==sum(a["requests"] for a in data["allocations"].values())
        assert data["micro_cny_allocated"]==sum(a["micro_cny"] for a in data["allocations"].values())
        entry=data["allocations"][allocation]
        assert "unsubmitted_reconciliation" not in entry,"Never settle the same allocation twice"
        original=entry["requests"];original_cost=entry["micro_cny"]
        assert requests<=original and retained_cost<=original_cost
        proof={"file":str(log),"sha256":hashlib.sha256(log.read_bytes()).hexdigest(),
            "child_exit_code":exit_code,"final_budget_count":1}
        change={"original_upper_bound":original,"released_never_submitted":original-requests,
            "failed_or_unknown_attempt_refund":False,"proof":proof}
        entry.update({"requests":requests,"micro_cny":retained_cost,"unsubmitted_reconciliation":change})
        data["requests_allocated"]-=original-requests
        data["micro_cny_allocated"]-=original_cost-retained_cost
        data["unsubmitted_released_total"]=data.get("unsubmitted_released_total",0)+original-requests
        pending=ledger.with_suffix(".pending.json")
        assert not pending.exists(),"Interrupted allocation requires review"
        pending.write_text(json.dumps(data,indent=2),encoding="utf-8")
        pending.replace(ledger)
        return change
    finally:
        lock.unlink()


def reserve(ledger,allocation,requests):
    ledger=Path(ledger).resolve()
    if not re.fullmatch(r"[a-zA-Z0-9_-]{1,100}",allocation):
        raise ValueError("Invalid allocation identity")
    if isinstance(requests,bool) or not isinstance(requests,int) or not 1<=requests<=MAX_REQUESTS:
        raise ValueError("Invalid request allocation")
    ledger.parent.mkdir(parents=True,exist_ok=True)
    lock=ledger.with_suffix(".allocation-lock")
    handle=os.open(lock,os.O_CREAT|os.O_EXCL|os.O_WRONLY)
    try:
        os.close(handle)
        if ledger.exists():
            data=json.loads(ledger.read_text(encoding="utf-8"))
            request_limit,cost_limit=authorized_limits(ledger,data)
        else:
            data={"schema":"veloren-v07-conservative-budget-v1","max_requests":MAX_REQUESTS,
                "max_micro_cny":MAX_MICRO_CNY,"per_request_micro_cny":PER_REQUEST,
                "requests_allocated":0,"micro_cny_allocated":0,"allocations":{}}
            request_limit,cost_limit=MAX_REQUESTS,MAX_MICRO_CNY
        if allocation in data["allocations"]:
            raise ValueError("Allocation already exists; never reset/reuse an allocation")
        assert data["requests_allocated"]==sum(a["requests"] for a in data["allocations"].values())
        assert data["micro_cny_allocated"]==sum(a["micro_cny"] for a in data["allocations"].values())
        cost=requests*PER_REQUEST
        if ((request_limit is not None and data["requests_allocated"]+requests>request_limit)
            or (cost_limit is not None and data["micro_cny_allocated"]+cost>cost_limit)):
            raise ValueError("V07 total conservative model budget exhausted")
        data["allocations"][allocation]={"requests":requests,"micro_cny":cost,
            "release_unused_or_failed":False}
        data["requests_allocated"]+=requests
        data["micro_cny_allocated"]+=cost
        pending=ledger.with_suffix(".pending.json")
        if pending.exists():
            raise ValueError("Interrupted allocation requires review; do not overwrite")
        pending.write_text(json.dumps(data,indent=2),encoding="utf-8")
        assert pending.resolve().parent==ledger.parent
        pending.replace(ledger)
        return data["allocations"][allocation]
    finally:
        lock.unlink()


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--allocation",required=True)
    parser.add_argument("--requests",type=int,required=True)
    args=parser.parse_args()
    root=Path(__file__).resolve().parents[2]
    taskroot=(root/"runs/veloren/V07").resolve()
    allocation=reserve(taskroot/"model-budget.json",args.allocation,args.requests)
    print(json.dumps(allocation))


if __name__=="__main__":
    main()
