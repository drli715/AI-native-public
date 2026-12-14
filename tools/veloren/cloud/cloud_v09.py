"""Offline entry point for the Windows x64 V09 distribution."""
import argparse
from contextlib import contextmanager
import ctypes
from ctypes import wintypes
import datetime
import hashlib
import json
import msvcrt
import os
from pathlib import Path
import platform
import subprocess
import sys
import uuid

ROOT = Path(__file__).resolve().parents[2]
RUNS = ROOT / "runs/veloren/V09"


def verify_package():
    manifest = json.loads((ROOT / "manifest.json").read_text("utf-8"))
    for name, expected in manifest["files"].items():
        path = ROOT / name
        if path.stat().st_size != expected["bytes"]:
            raise ValueError(f"File size mismatch: {name}")
        with path.open("rb") as stream:
            if hashlib.file_digest(stream, "sha256").hexdigest() != expected["sha256"]:
                raise ValueError(f"File hash mismatch: {name}")
    release = manifest.get("release", "V09")
    print(f'Verified {len(manifest["files"])} files for {release} (revision {manifest["revision"]}).', flush=True)


class AdapterDesc(ctypes.Structure):
    _fields_ = [("description", ctypes.c_wchar * 128), ("ids", wintypes.UINT * 4),
                ("memory", ctypes.c_size_t * 3), ("luid", wintypes.DWORD * 2), ("flags", wintypes.UINT)]


def method(interface, index, result, *arguments):
    vtable = ctypes.cast(interface, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
    return ctypes.WINFUNCTYPE(result, ctypes.c_void_p, *arguments)(vtable[index])


def guid(value):
    return (ctypes.c_ubyte * 16).from_buffer_copy(uuid.UUID(value).bytes_le)


def check_desktop():
    if sys.platform != "win32" or ctypes.sizeof(ctypes.c_void_p) != 8 or platform.machine().upper() not in ("AMD64", "X86_64"):
        raise OSError("V09 needs Windows x64.")
    session = wintypes.DWORD()
    if not ctypes.windll.kernel32.ProcessIdToSessionId(os.getpid(), ctypes.byref(session)) or not session.value:
        raise OSError("Launch from the signed-in Windows GPU desktop, outside service session 0.")
    factory = ctypes.c_void_p()
    create = ctypes.windll.dxgi.CreateDXGIFactory1
    create.argtypes = (ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p))
    create.restype = ctypes.c_long
    if create(guid("770aae78-f26f-4dba-a829-253c83d1b387"), ctypes.byref(factory)) < 0:
        raise OSError("DXGI factory creation failed.")
    device = ctypes.windll.d3d12.D3D12CreateDevice
    device.argtypes = (ctypes.c_void_p, wintypes.UINT, ctypes.c_void_p, ctypes.c_void_p)
    device.restype = ctypes.c_long
    try:
        enum = method(factory, 12, ctypes.c_long, wintypes.UINT, ctypes.POINTER(ctypes.c_void_p))
        i = 0
        while True:
            adapter = ctypes.c_void_p()
            if enum(factory, i, ctypes.byref(adapter)) < 0:
                break
            i += 1
            try:
                desc = AdapterDesc()
                read = method(adapter, 10, ctypes.c_long, ctypes.POINTER(AdapterDesc))
                if read(adapter, ctypes.byref(desc)) < 0 or desc.flags & 2:
                    continue
                # A nonnegative result with ppDevice=NULL verifies feature level 11_0 support.
                if device(adapter, 0xb000, guid("189819f1-1db6-4b57-be54-1821339b85f7"), None) >= 0:
                    print(f"D3D12 hardware available: {desc.description}", flush=True)
                    return
            finally:
                method(adapter, 2, wintypes.ULONG)(adapter)
    finally:
        method(factory, 2, wintypes.ULONG)(factory)
    raise OSError("No hardware Direct3D 12 adapter is available in this desktop session.")


@contextmanager
def single_run():
    RUNS.mkdir(parents=True, exist_ok=True)
    with (RUNS / ".active-run.lock").open("a+b") as lock:
        if lock.tell() == 0:
            lock.write(b"0")
            lock.flush()
        lock.seek(0)
        try:
            msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
        except OSError as exc:
            raise RuntimeError("Another V09 launch owns this deployment directory.") from exc
        yield


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("mode", nargs="?", choices=("run", "check", "smoke", "status"), default="run")
    mode = parser.parse_args().mode
    if mode == "status":
        latest = max(RUNS.glob("*/status.json"), key=lambda p: p.stat().st_mtime, default=None)
        print(f"{latest}\n{latest.read_text('utf-8')}" if latest else "No recorded stage status.")
        return 0
    verify_package()
    check_desktop()
    if mode == "check":
        return 0
    with single_run():
        stamp = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
        out = RUNS / f"{mode}-{stamp}-{uuid.uuid4().hex[:8]}"
        print(f"Evidence: {out}", flush=True)
        args = [sys.executable, "-B", str(Path(__file__).with_name("run_v09.py")),
                "--attempt", str(out), "--build", str(ROOT / "bin"), "--map", str(ROOT / "seed/map.bin"),
                "--game", str(ROOT / "bin/veloren-agent-v09.exe"), "--core", str(ROOT / "bin/libnative_agent.dll"),
                "--assets", str(ROOT / "assets")]
        if mode == "smoke":
            args.append("--prepare-only")
        return subprocess.run(args, cwd=ROOT).returncode


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, RuntimeError) as exc:
        print(f"V09 deployment: {exc}", file=sys.stderr)
        sys.exit(2)
