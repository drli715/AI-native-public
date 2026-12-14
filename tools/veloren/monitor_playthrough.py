"""Publish a sanitized local heartbeat for the armed Veloren playthrough."""

import argparse
import json
import os
from pathlib import Path
import re
import tempfile
import time
from datetime import datetime, timedelta, timezone


PHASES = {
    "running", "countdown", "requesting_shutdown", "shutdown_requested", "cancelled",
    "failed", "runner_failed", "interrupted", "dry_run_complete",
}
ACTIVE_PHASES = {"running", "countdown", "requesting_shutdown"}
COUNTDOWN_PHASES = {
    "countdown", "requesting_shutdown", "shutdown_requested", "cancelled", "failed", "interrupted",
}
WORKER_STAGES = {"build", "verification", "native_verification", "publication", "development"}
QUOTA_STATES = {"ok", "low", "exhausted", "unavailable"}
ITERATION = re.compile(r"iteration-(\d+)")
RUN_ID = re.compile(r"[a-f0-9]{32}")


def utc(value):
    return datetime.fromtimestamp(value, timezone.utc).isoformat(timespec="seconds").replace("+00:00", "Z")


def timestamp(value):
    try:
        parsed = datetime.fromisoformat(value.replace("Z", "+00:00"))
        if parsed.utcoffset() == timedelta(0):
            return parsed.timestamp()
    except (AttributeError, OverflowError, ValueError):
        pass
    return None


def read_text(path, maximum):
    try:
        with path.open("r", encoding="utf-8-sig") as source:
            value = source.read(maximum + 1)
        return value if len(value) <= maximum else ""
    except (OSError, UnicodeError):
        return ""


def read_record(path):
    try:
        record = json.loads(read_text(path, 65536))
    except ValueError:
        return {}
    return record if isinstance(record, dict) else {}


def modified(path):
    try:
        return path.stat().st_mtime
    except OSError:
        return 0.0


def pid_state(pid):
    if type(pid) is not int or not 0 < pid <= 0xFFFFFFFF:
        return "unknown"
    if os.name != "nt":
        try:
            os.kill(pid, 0)
        except (OverflowError, PermissionError):
            return "unknown"
        except ProcessLookupError:
            return "exited"
        return "running"

    import ctypes
    from ctypes import wintypes

    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel.OpenProcess.restype = wintypes.HANDLE
    kernel.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    kernel.WaitForSingleObject.restype = wintypes.DWORD
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel.CloseHandle.restype = wintypes.BOOL
    process = kernel.OpenProcess(0x00100000, False, pid)  # SYNCHRONIZE only
    if not process:
        return "exited" if ctypes.get_last_error() == 87 else "unknown"
    try:
        return {0: "exited", 258: "running"}.get(kernel.WaitForSingleObject(process, 0), "unknown")
    finally:
        kernel.CloseHandle(process)


def latest_iteration(evidence):
    candidates = []
    for path in evidence.glob("iteration-*"):
        match = ITERATION.fullmatch(path.name)
        if match and path.is_dir():
            candidates.append((int(match[1]), path))
    return max(candidates, key=lambda entry: entry[0], default=(None, None))


def quota_status(path, now, maximum_age):
    if path is None:
        return {"state": "unavailable", "as_of": None}
    record = read_record(path)
    recorded_at = timestamp(record.get("as_of"))
    state = record.get("state")
    if (not isinstance(state, str) or state not in QUOTA_STATES or recorded_at is None
            or recorded_at > now + 60 or now - recorded_at > maximum_age):
        return {"state": "stale", "as_of": utc(recorded_at) if recorded_at is not None else None}
    return {"state": state, "as_of": utc(recorded_at)}


def snapshot(run_dir, supervisor_pid, stall_seconds, quota_path, quota_max_age, now, probe=pid_state):
    anomalies = []

    def issue(code, severity="warning"):
        anomalies.append({"code": code, "severity": severity})

    status_path = run_dir / "status.json"
    status = read_record(status_path)
    run_id = status.get("run_id") if status.get("task") == "VELOREN_PLAYTHROUGH" else None
    phase = status.get("phase")
    if not isinstance(run_id, str) or not RUN_ID.fullmatch(run_id) or not isinstance(phase, str) or phase not in PHASES:
        run_id, phase = None, "unknown"
        issue("supervisor_status_unavailable", "error")
    workflow_path = run_dir / "workflow.json"
    workflow = read_record(workflow_path)
    matched_run_id = run_id if run_id and workflow.get("run_id") == run_id else None
    workflow_phase = workflow.get("phase") if matched_run_id else None
    if run_id and workflow and not matched_run_id:
        issue("workflow_identity_mismatch", "error")

    armed = phase != "unknown" and status.get("armed") is True
    if not armed and phase != "unknown":
        issue("supervisor_unarmed", "error")
    countdown_started = (matched_run_id is not None and armed and phase in COUNTDOWN_PHASES
                         and status.get("grace_seconds") == 600)
    if phase == "countdown" and not countdown_started:
        issue("countdown_unverified", "error")
    if phase in {"failed", "runner_failed", "interrupted"}:
        issue("shutdown_failed" if countdown_started else "playthrough_exited", "error")
    elif phase == "cancelled":
        issue("shutdown_cancelled")
    supervisor = probe(supervisor_pid)
    if supervisor == "exited" and phase in ACTIVE_PHASES | {"unknown"}:
        issue("supervisor_process_exited", "error")

    worker_path = run_dir / "development-worker.json"
    worker = read_record(worker_path)
    worker_stage = worker.get("stage")
    worker = worker if isinstance(worker_stage, str) and worker_stage in WORKER_STAGES else {}
    worker_process = probe(worker.get("pid")) if worker else "unknown"
    if phase == "running" and worker_process == "exited":
        issue("development_worker_exited")

    evidence = run_dir / "evidence"
    lease = evidence / "native-active"
    lease_text = read_text(lease, 32).strip()
    native_worker = probe(int(lease_text)) if lease_text.isascii() and lease_text.isdecimal() else "unknown"
    number, iteration = latest_iteration(evidence)
    progress = [status_path, workflow_path, worker_path, lease, run_dir / "interim-audit.json",
                run_dir / "architecture-audit.json", run_dir / "publication.json"]
    progress.extend(run_dir.glob("build-*.log"))
    game_state = "waiting"
    exit_code = None
    if iteration is not None:
        launch = iteration / "launch.json"
        exit_record = iteration / "exit.json"
        progress.extend((launch, exit_record, iteration / "stdout.log", iteration / "stderr.log",
                         iteration / "session/native-events.jsonl", iteration / "session/session.json"))
        record = read_record(exit_record)
        returncode = record.get("returncode")
        if run_id and record.get("run_id") == run_id and type(returncode) is int:
            exit_code = returncode
            game_state = "finished" if returncode == 0 else "failed"
            if returncode != 0 and phase == "running":
                issue("native_iteration_failed")
        elif native_worker == "exited" or (
            not modified(lease) and now - max(modified(iteration), modified(launch)) > 60
        ):
            game_state = "exited"
            if phase == "running":
                issue("native_worker_exited", "error")
        else:
            game_state = "running"
    elif native_worker == "exited" and phase == "running":
        issue("native_worker_exited", "error")

    stage = phase
    if phase == "running":
        if workflow_phase == "waiting_for_completion":
            stage = "publication"
        elif game_state == "running":
            stage = "native_verification"
        elif worker:
            stage = worker_stage
        else:
            stage = "development"

    last_progress = max((modified(path) for path in progress), default=0)
    if phase == "running" and last_progress and now - last_progress > stall_seconds:
        issue("progress_timeout")
    quota = quota_status(quota_path, now, quota_max_age)
    if phase == "running":
        if quota["state"] == "exhausted":
            issue("quota_exhausted", "error")
        elif quota["state"] == "low":
            issue("quota_low")
        elif quota["state"] == "stale":
            issue("quota_telemetry_stale")

    return {
        "schema": 1,
        "run_id": matched_run_id,
        "observed_at": utc(now),
        "stage": stage,
        "supervisor_phase": phase,
        "supervisor_process": supervisor,
        "armed": armed,
        "completed": countdown_started,
        "countdown_seconds": 600 if countdown_started else None,
        "last_progress_at": utc(last_progress) if last_progress else None,
        "native_iteration": {"number": number, "state": game_state, "exit_code": exit_code},
        "quota": quota,
        "anomalies": anomalies,
    }


def publish(path, data):
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent, delete=False) as stream:
        temporary = Path(stream.name)
        json.dump(data, stream, indent=2)
        stream.write("\n")
    try:
        temporary.replace(path)
    except OSError:
        temporary.unlink()
        raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run-dir", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--supervisor-pid", type=int)
    parser.add_argument("--interval", type=int, default=20)
    parser.add_argument("--stall-seconds", type=int, default=1800)
    parser.add_argument("--quota-json", type=Path)
    parser.add_argument("--quota-max-age", type=int, default=900)
    parser.add_argument("--once", action="store_true")
    args = parser.parse_args()
    if min(args.interval, args.stall_seconds, args.quota_max_age) < 1:
        parser.error("Timing options must be positive")
    if not args.run_dir.is_dir():
        parser.error("--run-dir must be an existing playthrough directory")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    while True:
        report = snapshot(args.run_dir, args.supervisor_pid, args.stall_seconds, args.quota_json,
                          args.quota_max_age, time.time())
        publish(args.output, report)
        if args.once:
            return
        time.sleep(args.interval)


if __name__ == "__main__":
    main()
