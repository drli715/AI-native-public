"""Foreground V09 pipeline. Each invocation owns one new attempt and its child."""
import argparse
import csv
import ctypes
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time
from run_v03 import copy_world, database, write

ROOT = Path(__file__).resolve().parents[2]
GAME = ROOT / "build/veloren/target/x86_64-pc-windows-msvc/debug/veloren-agent-v09.exe"
CORE = ROOT / "build/veloren/core-install/bin/libnative_agent.dll"
LOCK = ROOT / "docs/veloren/STRESS_V09.lock.json"
ASSETS = ROOT / "build/veloren/upstream/assets"


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def atomic(path, value):
    temp = path.with_suffix(".tmp")
    temp.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8")
    os.replace(temp, path)


class Memory(ctypes.Structure):
    _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD)] + [
        (name, ctypes.c_size_t) for name in (
            "peak_ws", "working_set", "peak_paged", "paged", "peak_nonpaged",
            "nonpaged", "pagefile", "peak_pagefile", "private_bytes")]


def resource_sample(process):
    memory = Memory()
    memory.cb = ctypes.sizeof(memory)
    handles = wintypes.DWORD()
    handle = wintypes.HANDLE(int(process._handle))
    if not ctypes.windll.psapi.GetProcessMemoryInfo(handle, ctypes.byref(memory), memory.cb):
        raise ctypes.WinError()
    if not ctypes.windll.kernel32.GetProcessHandleCount(handle, ctypes.byref(handles)):
        raise ctypes.WinError()
    return memory.private_bytes, memory.working_set, handles.value


def run_stage(out, stage, world, generation, frozen, game, core, assets):
    folder = out / stage
    folder.mkdir()
    for path, label in ((game, "game"), (core, "core")):
        if digest(path) != frozen[label]:
            raise ValueError(f"{label} changed since build")
    target = folder / "world"
    if world.is_file() and stage == "prepare":
        target.mkdir()
        shutil.copyfile(world, target / "map.bin")
        source_map = world
    else:
        copy_world(world, target, f"v09-{generation}")
        if database(world) != database(target):
            raise ValueError("Native save copy mismatch")
        source_map = world / "map.bin"
    if digest(source_map) != digest(target / "map.bin"):
        raise ValueError("Native world copy mismatch")
    argv = [str(game), stage, str(folder), str(core), str(generation)]
    env = dict(os.environ, WGPU_BACKEND="dx12", VELOREN_ASSETS=str(assets),
               VELOREN_USERDATA=str(folder / "userdata"), RUST_BACKTRACE="1")
    for key in ("VV_PERCEPTION", "VV_CREDENTIAL_FILE", "VV_PREPARE_WORLD", "VELOREN_ASSETS_OVERRIDE"):
        env.pop(key, None)
    started = time.monotonic()
    reason = None
    with (folder / "process.log").open("xb") as log, (folder / "resources.csv").open("x", newline="") as metrics:
        writer = csv.writer(metrics)
        writer.writerow(["monotonic_s", "private_bytes", "working_set", "handles"])
        child = subprocess.Popen(argv, cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT,
                                 creationflags=subprocess.CREATE_NO_WINDOW)
        record = {"stage": stage, "pid": child.pid, "argv": argv, "started_unix": time.time()}
        try:
            write(folder / "process.json", record)
            atomic(out / "status.json", {"phase": "running", "stage": stage, "pid": child.pid})
            previous_size = 0
            last_progress = started
            while child.poll() is None:
                now = time.monotonic()
                elapsed = now - started
                writer.writerow([elapsed, *resource_sample(child)])
                metrics.flush()
                frames = folder / "frames.csv"
                if frames.exists():
                    size = frames.stat().st_size
                    if size != previous_size:
                        previous_size, last_progress = size, now
                    if now - last_progress > 90:
                        raise TimeoutError("No flushed native frame for 90 seconds")
                elif elapsed > 900:
                    raise TimeoutError("Native launch exceeded 900 seconds")
                try:
                    child.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    pass
        except BaseException as error:
            reason = repr(error)
            raise
        finally:
            if child.poll() is None:
                child.kill()
            code = child.wait()
            write(folder / "exit.json", dict(record, exit_code=code, elapsed_s=time.monotonic()-started, supervisor_error=reason))
    if code:
        raise RuntimeError(f"{stage} native process {child.pid} exited {code} (0x{code & 0xffffffff:08x})")
    if not (folder / "finished.json").is_file():
        raise ValueError(f"{stage} lacks normal native closure")
    if stage != "prepare":
        result = subprocess.run([sys.executable, "-B", str(out / "orchestration/check_v09.py"),
                                 str(folder), "--lock", str(out / "acceptance-lock.json")],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (folder / "audit.log").write_bytes(result.stdout)
        if result.returncode:
            raise ValueError(f"{stage} failed independent audit. See {folder / 'audit.log'}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--attempt", type=Path, required=True)
    parser.add_argument("--build", type=Path, required=True)
    initial = parser.add_mutually_exclusive_group(required=True)
    initial.add_argument("--baseline", type=Path, help="Existing closed local world")
    initial.add_argument("--map", type=Path, help="Terrain only; the native server initializes a fresh save")
    parser.add_argument("--game", type=Path, default=GAME)
    parser.add_argument("--core", type=Path, default=CORE)
    parser.add_argument("--assets", type=Path, default=ASSETS)
    parser.add_argument("--prepare-only", action="store_true", help="Deployment smoke test, no formal receipt")
    args = parser.parse_args()
    out = args.attempt.resolve()
    if out.parent != (ROOT / "runs/veloren/V09").resolve():
        raise ValueError("Expected a new V09 attempt directory")
    config = json.loads(LOCK.read_text("utf-8"))
    frozen = {k: v.lower() for k, v in json.loads((args.build / "binaries.json").read_text("utf-8-sig")).items()}
    baseline = (args.map or args.baseline).resolve()
    initial_map = baseline if args.map else baseline / "map.bin"
    if not initial_map.is_file():
        raise ValueError("Missing frozen map")
    out.mkdir()
    source = out / "orchestration"
    source.mkdir()
    for name in ("check_v09.py", "run_v09.py", "run_v03.py"):
        shutil.copy2(Path(__file__).with_name(name), source / name)
    shutil.copy2(LOCK, out / "acceptance-lock.json")
    shutil.copy2(args.build / "binaries.json", out / "binaries.json")
    stages = ["prepare"] if args.prepare_only else config["stages"]
    write(out / "plan.json", {"build": str(args.build), "map_sha256": digest(initial_map),
                              "lock_sha256": digest(LOCK), "stages": stages,
                              "deployment_smoke": args.prepare_only,
                              "audit_sha256": digest(source/"check_v09.py"),
                              "run_id": os.environ.get("V09_RUN_ID", out.name)})
    machine = subprocess.run(["powershell.exe", "-NoProfile", "-Command",
        "[ordered]@{os=[Environment]::OSVersion.VersionString;cpu=(Get-CimInstance Win32_Processor).Name;"
        "gpu=@(Get-CimInstance Win32_VideoController | Select-Object Name,DriverVersion)} | ConvertTo-Json -Depth 4"],
        capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW)
    (out / "machine.json").write_bytes(machine.stdout)
    stage = "prepare"
    try:
        for i, stage in enumerate(stages):
            source = baseline if stage == "prepare" else out / "prepare/world"
            run_stage(out, stage, source, 90001+i, frozen, args.game.resolve(),
                      args.core.resolve(), args.assets.resolve())
        if args.prepare_only:
            save = database(out / "prepare/world")
            if len(save["character"]) < 6:
                raise ValueError("Incomplete native roster after deployment smoke")
            atomic(out / "status.json", {"phase":"smoke_complete","stage":"prepare"})
            return
        result = subprocess.run([sys.executable, "-B", str(out / "orchestration/check_v09.py"),
                                 str(out), "--final", "--lock", str(out / "acceptance-lock.json")])
        if result.returncode:
            raise ValueError("Final independent audit failed")
        atomic(out / "status.json", {"phase":"passed","stage":"final"})
    except BaseException as exc:
        atomic(out / "status.json", {"phase":"stopped","stage":stage,"reason":str(exc)})
        raise


if __name__ == "__main__":
    main()
