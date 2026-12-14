"""Run a foreground V09 pipeline, then power off after its verified final audit."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import time
import uuid


def write_json(path, value):
    pending = path.with_suffix(".tmp")
    pending.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8")
    pending.replace(path)


def decide(folder, action):
    # Both cancellation and dispatch compete for the same exclusive file.
    try:
        with (folder / "decision").open("x", encoding="ascii") as stream:
            stream.write(action)
    except FileExistsError:
        return False
    return True


def poweroff():
    # An absolute system path avoids PATH lookup. /t 0 avoids implicit force-close.
    import ctypes
    path = ctypes.create_unicode_buffer(32768)
    length = ctypes.windll.kernel32.GetSystemDirectoryW(path, len(path))
    if not 0 < length < len(path):
        raise OSError("Cannot locate Windows system directory")
    subprocess.run([str(Path(path.value) / "shutdown.exe"), "/s", "/t", "0"], check=True)


def supervise(folder, command, armed, grace, dispatch=poweroff, *, task="V09"):
    if not command:
        raise ValueError(f"A foreground {task} entry point is required after --")
    if armed and os.name != "nt":
        raise ValueError("Power-off mode requires Windows")
    folder = folder.resolve()
    folder.mkdir(parents=True, exist_ok=False)
    run_id = uuid.uuid4().hex
    receipt = folder / "final-audit.json"
    state = {"task": task, "run_id": run_id, "armed": armed}

    def status(phase, **extra):
        state.update(phase=phase, **extra)
        write_json(folder / "status.json", state)
        print(f"{task} {run_id} {phase}", flush=True)

    try:
        status("running")
        env = os.environ.copy()
        env[f"{task}_RUN_ID"] = run_id
        env[f"{task}_FINAL_AUDIT"] = str(receipt)
        result = subprocess.run(command, env=env)
        if result.returncode:
            status("runner_failed", returncode=result.returncode)
            return 1
        audit = json.loads(receipt.read_text(encoding="utf-8-sig"))
        if not isinstance(audit, dict) or any(
            audit.get(key) != value for key, value in
            {"task": task, "run_id": run_id, "stage": "final"}.items()
        ) or audit.get("passed") is not True:
            raise ValueError(f"{task} final audit missing, failed or for a different run")

        status("countdown", grace_seconds=grace)
        deadline = time.monotonic() + grace
        while not (folder / "decision").exists():
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            time.sleep(min(1, remaining))
        if not decide(folder, "dispatch" if armed else "dry-run"):
            status("cancelled")
            return 0
        if armed:
            status("requesting_shutdown")
            dispatch()
            status("shutdown_requested")
        else:
            status("dry_run_complete")
        return 0
    except KeyboardInterrupt:
        status("interrupted")
        return 130
    except (ValueError, OSError, subprocess.SubprocessError) as exc:
        status("failed", reason=str(exc))
        return 1


def main(*, task="V09", grace=60, adjustable_grace=True, description=__doc__):
    parser = argparse.ArgumentParser(description=description)
    actions = parser.add_subparsers(dest="action", required=True)
    start = actions.add_parser("run")
    start.add_argument("--run-dir", type=Path, required=True)
    start.add_argument("--shutdown", action="store_true",
                       help="Request Windows shutdown after the countdown (default: simulate).")
    if adjustable_grace:
        start.add_argument("--grace-seconds", type=int, default=grace)
    else:
        start.set_defaults(grace_seconds=grace)
    start.add_argument("command", nargs=argparse.REMAINDER)
    cancel = actions.add_parser("cancel")
    cancel.add_argument("--run-dir", type=Path, required=True)
    args = parser.parse_args()
    if args.action == "cancel":
        state = json.loads((args.run_dir / "status.json").read_text(encoding="utf-8"))
        if state.get("task") != task:
            parser.exit(1, f"Run belongs to a different task than {task}.\n")
        if state.get("phase") not in {"running", "countdown"}:
            parser.exit(1, "Run is no longer cancellable.\n")
        if not decide(args.run_dir, "cancel"):
            parser.exit(1, "Cancellation or dispatch already claimed.\n")
        print("Power-off cancelled for this run; the runner can finish.")
        return 0
    if args.grace_seconds < 1:
        parser.error("--grace-seconds must be positive")
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    return supervise(args.run_dir, command, args.shutdown, args.grace_seconds, task=task)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, OSError) as error:
        sys.exit(str(error))
