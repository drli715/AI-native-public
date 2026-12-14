"""Keep the shutdown supervisor waiting through development and publication."""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import time

from playthrough_shutdown import TASK
from v09_shutdown import write_json


ARCHITECTURE_CHECKS = (
    "fresh_world", "native_progression", "player_boss_kill", "returned_alive",
    "normal_save", "shared_core", "shared_tag",
)


def read_record(path):
    record = json.loads(path.read_text(encoding="utf-8-sig"))
    if not isinstance(record, dict):
        raise ValueError(f"Expected a record in {path.name}")
    return record


def git(repo, *args):
    result = subprocess.run(["git", "-C", str(repo), *args], stdout=subprocess.PIPE,
                            stderr=subprocess.DEVNULL, text=True, timeout=30)
    if result.returncode:
        raise ValueError(f"Git {args[0]} returned {result.returncode}")
    return result.stdout.strip()


def verify_completion(run_dir, run_id, repo, branch):
    publication = read_record(run_dir / "publication.json")
    audit = read_record(run_dir / "architecture-audit.json")
    usage = read_record(run_dir / "token-usage.json")
    if any(record.get("run_id") != run_id for record in (publication, audit)):
        raise ValueError("The publication or architecture audit belongs to another run")

    checks = audit.get("checks")
    if (audit.get("task") != TASK or audit.get("stage") != "final" or
            audit.get("passed") is not True or not isinstance(checks, dict) or
            any(checks.get(check) is not True for check in ARCHITECTURE_CHECKS)):
        raise ValueError("The independent architecture audit has not passed all checks")
    if usage.get("complete") is not True or not isinstance(usage.get("totals"), dict):
        raise ValueError("Token usage coverage is incomplete")

    commit = publication.get("commit", "")
    if not isinstance(commit, str) or not re.fullmatch("[a-f0-9]{40}", commit):
        raise ValueError("The publication must identify a full Git commit")
    report = "docs/veloren/FOUR_LAYER_PLAYTHROUGH.md"
    git(repo, "cat-file", "-e", f"{commit}:{report}")
    ref = f"refs/heads/{branch}"
    if git(repo, "ls-remote", "--exit-code", "--refs", "origin", ref) != f"{commit}\t{ref}":
        raise ValueError("The independent remote branch does not point at the audited publication")
    return commit


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--branch", required=True)
    args = parser.parse_args()
    repo = Path.cwd()
    run_id = os.environ[f"{TASK}_RUN_ID"]
    receipt = Path(os.environ[f"{TASK}_FINAL_AUDIT"])
    run_dir = receipt.parent
    if not args.branch.startswith("work/"):
        parser.error("Use an independent work/ branch")
    git(repo, "check-ref-format", f"refs/heads/{args.branch}")

    workflow = run_dir / "workflow.json"
    write_json(workflow, {"run_id": run_id, "branch": args.branch, "phase": "developing"})
    previous_error = None
    while True:
        if (run_dir / "publication.json").is_file():
            try:
                commit = verify_completion(run_dir, run_id, repo, args.branch)
            except (ValueError, OSError, subprocess.SubprocessError) as error:
                reason = str(error)
                if reason != previous_error:
                    write_json(workflow, {"run_id": run_id, "phase": "waiting_for_completion", "reason": reason})
                    previous_error = reason
            else:
                write_json(workflow, {"run_id": run_id, "phase": "complete", "commit": commit})
                write_json(receipt, {"task": TASK, "stage": "final", "run_id": run_id, "passed": True})
                return
        time.sleep(5)


if __name__ == "__main__":
    main()
