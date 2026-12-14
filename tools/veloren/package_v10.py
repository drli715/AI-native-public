"""Assemble the V10 offline demonstration from the qualified source and verified inputs."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
from zipfile import ZipFile, ZIP_DEFLATED

from package_v09 import Bundle, ROOT, TOOLS


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    game = args.build / "target/x86_64-pc-windows-msvc/release/veloren-agent-v09.exe"
    core = ROOT / "build/veloren/core-install/bin/libnative_agent.dll"
    carrier = ROOT / "artifacts/V09-Windows-x64-GPU-r2.zip"
    if digest(carrier) != "d3beb42fbfb9c1f4a802edc8f415e70f35be9d4cf5c3fe4363f81b47740d490f":
        raise ValueError("Runtime and asset archive mismatch")
    if args.output.exists():
        raise FileExistsError(args.output)
    with TemporaryDirectory(dir=args.output.parent) as temp:
        partial = Path(temp) / "release.zip"
        with ZipFile(partial, "x", ZIP_DEFLATED, compresslevel=3) as archive, ZipFile(carrier) as old:
            writer = Bundle(archive)
            old_hashes = json.loads(old.read("bin/binaries.json"))
            if digest(core) != old_hashes["core"].lower():
                raise ValueError("Core differs from the frozen core")
            for name in old.namelist():
                if name.startswith(("assets/", "licenses/", "runtime/", "seed/")) or name in (
                    "bin/msvcp140.dll", "bin/vcruntime140.dll", "bin/vcruntime140_1.dll"
                ):
                    writer.add(name, old.read(name))
            writer.file("bin/veloren-agent-v09.exe", game)
            writer.file("bin/libnative_agent.dll", core)
            writer.add("bin/binaries.json", json.dumps({"core": digest(core), "game": digest(game)}).encode())
            files = subprocess.check_output(["git", "ls-files", "-z", "adapters/veloren"], cwd=ROOT)
            for name in files.decode().strip("\0").split("\0"):
                writer.file("source/" + name, args.build / "candidate/source" / name)
            supporting = subprocess.check_output([
                "git", "ls-files", "-z", "sdk/veloren", "taskpacks/veloren", "docs/veloren/*.lock.json"
            ], cwd=ROOT)
            for name in supporting.decode().strip("\0").split("\0"):
                writer.file(name, ROOT / name)
            writer.file("source/upstream-Cargo.lock", args.build / "upstream/Cargo.lock")
            for name in ("run_v03.py", "run_v09.py", "check_v09.py", "release_v10.py"):
                writer.file("tools/veloren/" + name, TOOLS / name)
            writer.file("tools/veloren/cloud_v09.py", TOOLS / "cloud/cloud_v09.py")
            writer.file("source/v09-host.patch", TOOLS / "v09-host.patch")
            writer.file("docs/veloren/RELEASE_V10.md", ROOT / "docs/veloren/RELEASE_V10.md")
            writer.add("start-v10.cmd", b'@echo off\r\n"%~dp0runtime\\python.exe" -B "%~dp0tools\\veloren\\release_v10.py" %*\r\nexit /b %errorlevel%\r\n')
            archive.writestr("manifest.json", json.dumps({
                "profile": "0.1-semantic", "revision": 6, "release": "V10",
                "platform": "windows-x64-d3d12", "acceptance_lock_revision": 2,
                "upstream": "cd75076cf157d47c97bdf21c5bd7012cc4959dfc",
                "host_tree": "707659f7025c4213e41abc57e252300bae7fa429",
                "core_version": "0.17.0", "core_abi": "1.15", "files": writer.files,
            }, separators=(",", ":")))
        os.rename(partial, args.output)
    print(digest(args.output), args.output)


if __name__ == "__main__":
    main()
