"""Run isolated real-game processes and actual OS kills; retain every command/result."""
import argparse
from contextlib import closing
import hashlib
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import time


def write(path, value):
    with path.open("x", encoding="utf-8") as f:
        json.dump(value, f, ensure_ascii=False, indent=2)


def database(world):
    path = world / "saves/db.sqlite"
    with closing(sqlite3.connect(f"{path.as_uri()}?mode=ro", uri=True)) as c:
        assert c.execute("pragma integrity_check").fetchone() == ("ok",)
        tables = ["character", "body", "item", "skill_group", "ability_set", "pet"]
        def cell(value):
            return {"sqlite_blob_hex": value.hex()} if isinstance(value, bytes) else value
        return {t: [[cell(v) for v in row] for row in sorted(c.execute(f'SELECT * FROM "{t}"').fetchall(), key=repr)] for t in tables}


def copy_world(source, target, world_id=None):
    shutil.copytree(source, target)
    # Source is closed; normalize its native SQLite database through SQLite backup.
    db = target / "saves/db.sqlite"
    for suffix in ["", "-wal", "-shm"]:
        path = Path(str(db) + suffix)
        if path.exists():
            path.unlink()
    with closing(sqlite3.connect(f"{(source / 'saves/db.sqlite').as_uri()}?mode=ro", uri=True)) as src:
        with closing(sqlite3.connect(db)) as dst:
            src.backup(dst)
            character = dst.execute("select character_id from character order by character_id").fetchone()[0]
    if world_id is not None:
        (target / "agent-world-id").write_text(world_id, encoding="utf-8")
    (target / "agent-character-id").write_text(str(character), encoding="utf-8")
    return character


def fnv(data):
    value = 0xcbf29ce484222325
    for b in data:
        value = ((value ^ b) * 0x100000001b3) & ((1 << 64) - 1)
    return value


def main():
    p = argparse.ArgumentParser()
    for name in ["exe", "dll", "evidence", "baseline"]:
        p.add_argument("--" + name, required=True, type=Path)
    args = p.parse_args()
    evidence = args.evidence.resolve()
    commands = evidence / "process-commands.jsonl"
    assert not commands.exists(), "Use a fresh execution directory"
    exe, dll = args.exe.resolve(), args.dll.resolve()
    baseline = args.baseline.resolve()

    def run(name, mode, world, state, fault="none", kill=False):
        folder = evidence / name
        folder.mkdir(exist_ok=False)
        if mode == "lifecycle":
            copy_world(baseline, folder / "world-b", "v03-world-b")
        argv = [str(exe), mode, fault, str(folder), str(dll), str(world), str(state), "v03-1"]
        start = time.time()
        with (folder / "process.log").open("xb") as log:
            process = subprocess.Popen(argv, stdout=log, stderr=subprocess.STDOUT,
                                       creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
            reached = None
            if kill:
                marker = folder / "kill-ready.json"
                deadline = time.monotonic() + 600
                while not marker.exists() and process.poll() is None and time.monotonic() < deadline:
                    time.sleep(0.02)
                if marker.exists():
                    # Marker is fully flushed before its writer parks.
                    for _ in range(50):
                        try:
                            reached = json.loads(marker.read_text("utf-8"))
                            break
                        except json.JSONDecodeError:
                            time.sleep(0.01)
                    assert reached and reached["pid"] == process.pid and reached["stage"] == fault
                    process.kill()
                elif process.poll() is None:
                    process.kill()
            try:
                code = process.wait(timeout=600)
            except subprocess.TimeoutExpired:
                process.kill()
                code = process.wait()
                reached = None
        result = {"name": name, "argv": argv, "pid": process.pid, "exit_code": code,
                  "started_unix": start, "elapsed_seconds": time.time() - start,
                  "intentional_kill": kill, "reached": reached}
        with commands.open("a", encoding="utf-8") as f:
            f.write(json.dumps(result, ensure_ascii=False) + "\n")
        if kill:
            assert reached and code != 0, result
        else:
            assert code == 0, f"{name} exited {code}; inspect {folder / 'process.log'}"
        print(f"V03 {name}: {'OS kill reached' if kill else 'exit 0'}", flush=True)
        return folder

    lifecycle_dir = evidence / "lifecycle"
    # The lifecycle runner creates its evidence file after the worlds are staged.
    lifecycle_dir.mkdir()
    copy_world(baseline, lifecycle_dir / "world-a", "v03-world-a")
    # run() owns fresh directories; stage the game worlds outside its output directory.
    run("lifecycle-process", "lifecycle", lifecycle_dir / "world-a", evidence / "unused")
    normal = evidence / "normal-world"
    copy_world(baseline, normal, "v03-normal-world")
    state = evidence / "normal-state"
    saved = run("normal-save", "save", normal, state)
    write(evidence / "native-save-before-restore.json", database(normal))
    restored = run("normal-restore", "restore", normal, state)
    write(evidence / "native-save-after-restore.json", database(normal))
    s = json.loads((saved / "summary.json").read_text("utf-8"))
    r = json.loads((restored / "summary.json").read_text("utf-8"))
    assert s["pid"] != r["pid"] and s["memory"] == r["memory"]
    faults = ["before_submit", "after_submit", "executing", "effect_confirmed", "memory_commit", "checkpoint_update"]
    fault_results = []
    for fault in faults:
        base = evidence / ("fault-" + fault)
        base.mkdir()
        world, local_state = base / "world", base / "state"
        copy_world(normal, world)
        shutil.copytree(state, local_state)
        run("kill-" + fault, "crash", world, local_state, fault, kill=True)
        probe = run("inspect-" + fault, "inspect", world, local_state)
        inspected = json.loads((probe / "summary.json").read_text("utf-8"))
        rejected = fault in ["memory_commit", "checkpoint_update"]
        assert inspected["accepted"] != rejected, (fault, inspected)
        if not rejected:
            recovery = run("recover-" + fault, "restore", world, local_state)
            recovered = json.loads((recovery / "summary.json").read_text("utf-8"))
            assert recovered["memory"] == inspected["memory"]
            assert recovered["memory"]["pending"] == (fault != "before_submit")
            assert recovered["memory"]["used"] == s["memory"]["used"] + (fault != "before_submit")
            assert recovered["new_executions"] == 0
        fault_results.append({"fault": fault, "inspection": inspected})
    write(evidence / "fault-results.json", fault_results)

    cases = ["corrupt journal", "truncated journal", "incompatible version", "foreign build",
             "changed world ID", "changed map", "foreign persistent character", "journal capacity", "interrupted checkpoint"]
    rejects = []
    for case in cases:
        base = evidence / ("reject-data-" + case.replace(" ", "-"))
        base.mkdir()
        world, local_state = base / "world", base / "state"
        copy_world(normal, world)
        shutil.copytree(state, local_state)
        path = local_state / "journal.jsonl"
        raw = path.read_bytes()
        if case == "corrupt journal":
            path.write_bytes(raw.replace(b'"checksum":', b'"checksum":1', 1))
        elif case == "truncated journal":
            path.write_bytes(raw[:-10])
        elif case in ["incompatible version", "foreign build"]:
            lines = raw.splitlines()
            envelope = json.loads(lines[0])
            payload = json.loads(envelope["payload"])
            payload["version" if case == "incompatible version" else "build"] = 99 if case == "incompatible version" else "foreign"
            envelope["payload"] = json.dumps(payload, separators=(",", ":"))
            envelope["checksum"] = fnv(envelope["payload"].encode())
            lines[0] = json.dumps(envelope, separators=(",", ":")).encode()
            path.write_bytes(b"\n".join(lines) + b"\n")
        elif case == "changed world ID":
            (world / "agent-world-id").write_text("foreign-world", encoding="utf-8")
        elif case == "changed map":
            with (world / "map.bin").open("r+b") as f:
                b = f.read(1)
                f.seek(0)
                f.write(bytes([b[0] ^ 1]))
        elif case == "foreign persistent character":
            (world / "agent-character-id").write_text(str(s["character"] + 1))
        elif case == "journal capacity":
            path.write_bytes(b"x" * 65537)
        elif case == "interrupted checkpoint":
            (local_state / "checkpoint.pending").write_bytes(b"incomplete")
        output = run("reject-" + case.replace(" ", "-"), "inspect", world, local_state)
        result = json.loads((output / "summary.json").read_text("utf-8"))
        assert result["accepted"] is False, (case, result)
        rejects.append({"case": case, **result})
    write(evidence / "rejection-results.json", rejects)
    write(evidence / "summary.json", {"passed": True, "lifecycle_cases": 5, "normal_restores": 1,
          "kill_points": len(faults), "rejection_fixtures": len(rejects), "new_process_memory_equal": True,
          "native_save_equal": database(normal) == json.loads((evidence / "native-save-before-restore.json").read_text("utf-8"))})


if __name__ == "__main__":
    main()
