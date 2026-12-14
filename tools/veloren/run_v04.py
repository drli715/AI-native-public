"""Run every frozen case/policy in an isolated real-game process; keep failures."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import time
from run_v03 import copy_world, database, write


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    p = argparse.ArgumentParser()
    for name in ["exe", "dll", "policy", "evidence", "baseline"]:
        p.add_argument("--" + name, type=Path, required=True)
    p.add_argument("--development", action="store_true")
    args = p.parse_args()
    root = Path(__file__).resolve().parents[2]
    evidence = args.evidence.resolve()
    assert not (evidence / "case-manifest.json").exists(), "Fresh execution directory required"
    pack = json.loads((evidence / "taskpack.json").read_text("utf-8-sig"))
    lock = json.loads((evidence / "acceptance-lock.json").read_text("utf-8-sig"))
    assert pack == json.loads((root / lock["taskpack"]).read_text("utf-8"))
    samples = pack["development" if args.development else "evaluation"]
    planned = [{"id":f"{family}-{sample['seed']}-{policy}", "family":family,
                "family_index":i, **sample, "policy":policy, "policy_index":j,
                "world":1 + i*100 + k*2+j,"ownership_required":bool(pack.get("delivery_ownership"))}
               for i, family in enumerate(pack["families"]) for k, sample in enumerate(samples)
               for j, policy in enumerate(["candidate", "direct"])]
    binary = evidence / "bin"
    binary.mkdir()
    shutil.copy2(args.policy, binary / "veloren_gamer.dll")
    policy = (binary / "veloren_gamer.dll").resolve()
    baseline = args.baseline.resolve()
    original_db = database(baseline)
    write(evidence / "baseline-native-save.json", original_db)
    write(evidence / "case-manifest.json", {"development":args.development, "cases":planned,
          "game_sha256":digest(args.exe), "core_sha256":digest(args.dll),
          "initial_map_sha256":digest(baseline / "map.bin"),
          "policy_sha256":digest(policy), "taskpack_sha256":digest(evidence / "taskpack.json"),
          "lock_sha256":digest(evidence / "acceptance-lock.json")})
    results = []
    for case in planned:
        folder = evidence / "cases" / case["id"]
        folder.mkdir(parents=True)
        world = folder / "world"
        started = time.time()
        code = None
        reason = ""
        pid = None
        argv = []
        try:
            copy_world(baseline, world, "v04-" + case["id"])
            assert database(world) == original_db
            assert digest(world / "map.bin") == digest(baseline / "map.bin")
            argv = [str(args.exe.resolve()), str(folder), str(args.dll.resolve()), str(policy),
                    str(world), str(case["family_index"]), str(case["seed"]),
                    *map(str, case["offset"]), str(case["policy_index"]), str(case["world"])]
            with (folder / "process.log").open("xb") as log:
                process = subprocess.Popen(argv, stdout=log, stderr=subprocess.STDOUT,
                    creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
                pid = process.pid
                try:
                    code = process.wait(timeout=lock["limits"]["startup_seconds"] + lock["limits"]["case_wall_seconds"] + 60)
                except subprocess.TimeoutExpired:
                    process.kill()
                    code = process.wait()
                    reason = "process deadline; killed only this test PID"
                except BaseException:
                    process.kill()
                    process.wait()
                    raise
        except Exception as exc:
            reason = str(exc)
        result = {**case, "argv":argv, "pid":pid, "exit_code":code,
                  "elapsed_seconds":time.time()-started, "started_unix":started,
                  "reason":reason, "initial_native_save_equal":bool(argv)}
        results.append(result)
        with (evidence / "process-commands.jsonl").open("a", encoding="utf-8") as f:
            f.write(json.dumps(result, ensure_ascii=False) + "\n")
        print(f"V04 {case['id']}: exit={code}, {result['elapsed_seconds']:.2f}s {reason}", flush=True)
        assert digest(policy) == json.loads((evidence / "case-manifest.json").read_text("utf-8"))["policy_sha256"], "Policy changed mid-batch"
    assert database(baseline) == original_db, "Original native save changed"
    write(evidence / "execution-summary.json", {"cases_planned":len(planned),
          "cases_attempted":len(results), "development":args.development,
          "zero_exit_cases":sum(r["exit_code"] == 0 for r in results),
          "original_save_unchanged":True})


if __name__ == "__main__":
    main()
