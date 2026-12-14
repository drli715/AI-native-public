"""Run the complete predeclared visual/structured pairs in isolated native worlds."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import time
from run_v03 import copy_world,database,write
from visual_budget import reserve,settle_completed


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser=argparse.ArgumentParser()
    for name in ["exe","dll","policy","evidence","baseline"]:
        parser.add_argument("--"+name,type=Path,required=True)
    parser.add_argument("--development",action="store_true")
    parser.add_argument("--local-capture",action="store_true")
    parser.add_argument("--field-reference-capture",action="store_true")
    parser.add_argument("--capture-family",action="append",choices=["navigate","deliver","combat"])
    parser.add_argument("--world-base",type=int,default=14000)
    parser.add_argument("--inference-ready-file",type=Path)
    parser.add_argument("--build-receipt",type=Path,required=True)
    args=parser.parse_args()
    root=Path(__file__).resolve().parents[2]
    evidence=args.evidence.resolve()
    receipt=json.loads(args.build_receipt.read_text("utf-8-sig"))
    assert receipt["game"]==digest(args.exe),"Candidate build is incomplete or game hash differs"
    assert receipt["core"]==digest(args.dll) and receipt["policy"]==digest(args.policy),"Frozen core/policy receipt mismatch"
    native_http=receipt["native_http"]
    native_curl=Path(native_http["executable"])
    assert digest(native_curl)==native_http["sha256"],"Native HTTP runtime changed"
    assert evidence.is_relative_to((root/"runs/veloren/V07").resolve())
    assert (evidence/"PLAN.md").is_file()
    if args.inference_ready_file:
        assert args.inference_ready_file.resolve().is_relative_to((root/"runs/veloren/V07").resolve())
    assert not (evidence/"case-manifest.json").exists()
    lock=json.loads((evidence/"acceptance-lock.json").read_text("utf-8-sig"))
    pack=json.loads((evidence/"taskpack.json").read_text("utf-8-sig"))
    assert pack==json.loads((root/lock["taskpack"]).read_text("utf-8"))
    samples=pack["development" if args.development else "evaluation"]
    assert not args.local_capture or args.development,"Local capture is development only"
    assert not args.field_reference_capture or (not args.development and not args.local_capture)
    assert not args.capture_family or args.field_reference_capture,"A task evaluation cannot select families"
    assert args.world_base==14000 or args.field_reference_capture
    assert 1<=args.world_base<=1_000_000
    arms=["structured_selection"] if args.local_capture or args.field_reference_capture else ["structured_selection","visual_selection"]
    families=[(i,family) for i,family in enumerate(pack["families"]) if not args.capture_family or family in args.capture_family]
    planned=[{"id":f"{family}-{sample['seed']}-{arm}","family":family,
        "family_index":i,**sample,"policy":"candidate","policy_index":0,
        "perception":arm,"world":args.world_base+i*100+k*2+j,
        "ownership_required":bool(pack.get("delivery_ownership"))}
        for i,family in families for k,sample in enumerate(samples)
        for j,arm in enumerate(arms)]
    binary=evidence/"bin"
    binary.mkdir()
    shutil.copy2(args.policy,binary/"veloren_gamer.dll")
    policy=(binary/"veloren_gamer.dll").resolve()
    baseline=args.baseline.resolve()
    original=database(baseline)
    write(evidence/"baseline-native-save.json",original)
    write(evidence/"case-manifest.json",{"development":args.development,"local_capture_only":args.local_capture or args.field_reference_capture,
        "field_capture_only":args.field_reference_capture,"task_qualification_eligible":not args.field_reference_capture,"cases":planned,
        "game_sha256":digest(args.exe),"core_sha256":digest(args.dll),"policy_sha256":digest(policy),
        "initial_map_sha256":digest(baseline/"map.bin"),
        "taskpack_sha256":digest(evidence/"taskpack.json"),
        "lock_sha256":digest(evidence/"acceptance-lock.json")})
    ledger=root/"runs/veloren/V07/model-budget.json"
    for case in planned:
        assert digest(args.exe)==receipt["game"] and digest(args.dll)==receipt["core"],"Frozen game/core changed during batch"
        assert digest(native_curl)==native_http["sha256"]
        if case["perception"]=="visual_selection" and case["family_index"]!=0:
            if args.inference_ready_file:
                # Schedule before creating the game/world: no actor or120s case
                # clock exists while the shared offline-inference lane is busy.
                wait_start=time.monotonic()
                while not args.inference_ready_file.exists():
                    if time.monotonic()-wait_start>3600:raise TimeoutError("Inference lane was not released")
                    time.sleep(.25)
            allocation=reserve(ledger,evidence.name+"-"+case["id"],16)
            write(evidence/(case["id"]+"-allocation.json"),allocation)
        folder=evidence/"cases"/case["id"]
        folder.mkdir(parents=True)
        world=folder/"world"
        assert world.resolve().is_relative_to(evidence)
        started=time.time()
        pid=None;code=None;reason="";argv=[]
        try:
            copy_world(baseline,world,"v07-"+case["id"])
            assert database(world)==original
            assert digest(world/"map.bin")==digest(baseline/"map.bin")
            argv=[str(args.exe.resolve()),str(folder),str(args.dll.resolve()),str(policy),
                str(world),str(case["family_index"]),str(case["seed"]),
                *map(str,case["offset"]),"0",str(case["world"])]
            env=os.environ.copy()
            env.pop("VV_PREPARE_WORLD",None)
            env["VV_PERCEPTION"]="visual" if case["perception"]=="visual_selection" else "structured"
            env["VV_CREDENTIAL_FILE"]=str(root/".env")
            env.pop("VV_VISION_HTTP_PYTHON",None)
            env["WGPU_BACKEND"]="dx12"
            env["VELOREN_ASSETS"]=str(root/"build/veloren/upstream/assets")
            env["VELOREN_USERDATA"]=str(folder/"userdata")
            with (folder/"process.log").open("xb") as log:
                process=subprocess.Popen(argv,env=env,stdout=log,stderr=subprocess.STDOUT,
                    creationflags=subprocess.CREATE_NO_WINDOW if os.name=="nt" else 0)
                pid=process.pid
                try:
                    code=process.wait(timeout=600+120+60)
                except subprocess.TimeoutExpired:
                    process.kill();code=process.wait()
                    reason="native process deadline; only the test child PID was killed"
                except BaseException:
                    process.kill();process.wait();raise
        except Exception as error:
            reason=str(error)
        result={**case,"argv":argv,"pid":pid,"exit_code":code,
            "started_unix":started,"elapsed_seconds":time.time()-started,"reason":reason,
            "initial_native_save_equal":bool(argv),"model_requests_upper_allocation":16 if case["perception"]=="visual_selection" and case["family_index"]!=0 else 0}
        with (evidence/"process-commands.jsonl").open("a",encoding="utf-8") as output:
            output.write(json.dumps(result,ensure_ascii=False)+"\n")
        if case["perception"]=="visual_selection" and case["family_index"]!=0:
            change=settle_completed(ledger,evidence.name+"-"+case["id"],folder,code)
            if change is not None:
                write(folder/"unsubmitted-budget-reconciliation.json",change)
        print(f"V07 {case['id']}: exit={code} {result['elapsed_seconds']:.2f}s {reason}",flush=True)
        assert digest(policy)==json.loads((evidence/"case-manifest.json").read_text())["policy_sha256"]
    assert database(baseline)==original,"Original native baseline changed"
    assert digest(args.exe)==receipt["game"] and digest(args.dll)==receipt["core"]
    assert digest(native_curl)==native_http["sha256"]
    write(evidence/"execution-summary.json",{"cases_planned":len(planned),
        "cases_attempted":len(planned),"development":args.development,"original_baseline_unchanged":True})


if __name__=="__main__":
    main()
