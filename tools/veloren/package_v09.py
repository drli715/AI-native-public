"""Build an offline Windows x64 V09 runtime ZIP using verified local inputs."""
import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[2]
TOOLS = ROOT / "tools/veloren"
UPSTREAM = ROOT / "build/veloren/upstream"
MAP_SHA = "ece7929e3fa0b09959d97f57ef32d08734656dbe4b8445ac07149bb43cbf6d15"


def read_json(path):
    return json.loads(path.read_text("utf-8-sig"))


def check(condition, message):
    if not condition:
        raise ValueError(message)


def python_files(writer):
    check(sys.platform == "win32" and sys.version_info[:2] == (3, 12) and sys.maxsize > 2**32,
          "Build this distribution with Windows x64 CPython 3.12")
    runtime = Path(sys.base_prefix)
    for name in ("python.exe", "python312.dll", "vcruntime140.dll", "vcruntime140_1.dll"):
        writer.file("runtime/"+name, runtime/name)
    writer.file("licenses/CPython.txt", runtime/"LICENSE.txt")
    for name in ("_ctypes.pyd", "libffi-8.dll", "_sqlite3.pyd", "sqlite3.dll", "_hashlib.pyd",
                 "libcrypto-3-x64.dll", "_decimal.pyd", "unicodedata.pyd", "_wmi.pyd", "_bz2.pyd", "_lzma.pyd"):
        writer.file("runtime/DLLs/"+name, runtime/"DLLs"/name)
    lib = runtime/"Lib"
    # Only standard-library code. The development interpreter may have private
    # site packages, startup hooks, cached bytecode and unrelated applications.
    modules = [p for p in lib.glob("*.py") if p.stem in sys.stdlib_module_names]
    for package in ("collections", "ctypes", "encodings", "importlib", "json", "re", "sqlite3",
                    "urllib", "zipfile", "email", "logging"):
        modules.extend((lib/package).rglob("*.py"))
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as pyzip:
        for path in sorted(modules):
            pyzip.writestr(path.relative_to(lib).as_posix(), path.read_bytes())
    writer.add("runtime/python312.zip", buf.getvalue())
    writer.add("runtime/python312._pth", b"python312.zip\r\nDLLs\r\n.\r\n../tools/veloren\r\n")


class Bundle:
    def __init__(self, archive):
        self.archive = archive
        self.files = {}

    def add(self, name, data):
        check(name not in self.files, f"Duplicate file: {name}")
        self.archive.writestr(name, data)
        self.files[name] = {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}

    def file(self, name, path):
        self.add(name, path.read_bytes())


def assets(writer, commit):
    git = ["git", "-C", str(UPSTREAM)]
    tree = subprocess.check_output([*git, "ls-tree", "-r", "-z", commit, "--", "assets"])
    entries = [item.split(b"\t", 1) for item in tree.rstrip(b"\0").split(b"\0")]
    check(entries and entries[0][1].startswith(b"assets/"), "Missing upstream assets")
    for meta, path_bytes in entries:
        mode, kind, oid = meta.split()
        name = path_bytes.decode("utf-8")
        check(kind == b"blob" and mode in (b"100644", b"100755"), "Unexpected asset type: "+name)
        data = (UPSTREAM/name).read_bytes()
        actual = hashlib.sha1(b"blob "+str(len(data)).encode()+b"\0"+data).hexdigest().encode()
        # This pinned upstream tracks the actual asset bytes.
        check(actual == oid and not data.startswith(b"version https://git-lfs.github.com/spec/v1"),
              "Unverified asset: "+name)
        writer.add(name, data)


def populate(writer, args):
    lock_path = ROOT/"docs/veloren/STRESS_V09.lock.json"
    lock = read_json(lock_path)
    receipt = read_json(args.build/"binaries.json")
    overlay = read_json(args.build/"overlay-receipt.json")
    check(overlay["upstream_commit"] == lock["upstream_commit"], "Upstream commit mismatch")
    source_hashes = {f["file"]: f["sha256"] for f in overlay["source_hashes"]}
    for label, name in (("game", "veloren-agent-v09.exe"), ("core", "libnative_agent.dll")):
        data = (args.bin_dir/name).read_bytes()
        check(hashlib.sha256(data).hexdigest() == receipt[label].lower(), f"Build receipt mismatch: {name}")
        writer.add("bin/"+name, data)
    writer.add("bin/binaries.json", json.dumps({k:receipt[k] for k in ("game","core")}).encode())
    for name in ("msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll"):
        writer.file("bin/"+name, args.vc_redist/name)
    map_bytes = args.map.read_bytes()
    check(hashlib.sha256(map_bytes).hexdigest() == MAP_SHA, "Expected the frozen V09 terrain")
    writer.add("seed/map.bin", map_bytes)
    writer.file("docs/veloren/STRESS_V09.lock.json", lock_path)
    writer.file("AGENTS.md", TOOLS/"cloud/CLOUD_RUN.md")
    command = (TOOLS/"cloud/start-v09.cmd").read_text("ascii")
    writer.add("start-v09.cmd", command.replace("\n","\r\n").encode("ascii"))
    for name in ("run_v09.py", "run_v03.py", "check_v09.py"):
        writer.file("tools/veloren/"+name, TOOLS/name)
    writer.file("tools/veloren/cloud_v09.py", TOOLS/"cloud/cloud_v09.py")
    for name, expected in sorted(source_hashes.items()):
        if name.startswith("adapters/veloren/") and Path(name).suffix in (".rs", ".toml", ".lock"):
            data = (args.build/"source"/name).read_bytes()
            check(hashlib.sha256(data).hexdigest() == expected.lower(), "Source receipt mismatch: "+name)
            writer.add("source/"+name, data)
    check("source/adapters/veloren/game/v09_main.rs" in writer.files, "Missing build-matched game sources")
    python_files(writer)
    writer.file("licenses/Veloren-GPL-3.0.txt", UPSTREAM/"LICENSE")
    writer.file("licenses/NativeAgent-THIRD_PARTY.md", ROOT/"native/THIRD_PARTY.md")
    for component in ("gcc-libs", "crt", "winpthreads"):
        notices = sorted((args.mingw_licenses/component).glob("COPYING*"))
        check(notices, "Missing native runtime license: "+component)
        for notice in notices:
            writer.file(f"licenses/MinGW/{component}/{notice.name}", notice)
    assets(writer, lock["upstream_commit"])
    return {"format": 1, "platform":"windows-x64-d3d12", "revision":lock["revision"],
            "upstream_commit":lock["upstream_commit"], "python":sys.version.split()[0], "files":writer.files}


def main():
    parser = argparse.ArgumentParser()
    for name in ("output", "build", "bin-dir", "map", "vc-redist", "mingw-licenses"):
        parser.add_argument("--"+name, type=Path, required=True)
    args = parser.parse_args()
    output = args.output.resolve()
    if output.exists():
        raise FileExistsError(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        partial = Path(tmp)/"bundle.zip"
        with zipfile.ZipFile(partial, "x", zipfile.ZIP_DEFLATED, compresslevel=5) as archive:
            manifest = populate(Bundle(archive), args)
            archive.writestr("manifest.json", json.dumps(manifest, ensure_ascii=False, separators=(",",":")).encode())
        # Windows rename refuses to replace an existing archive.
        os.rename(partial, output)
    print(f"{output} ({output.stat().st_size:,} bytes)")


if __name__ == "__main__":
    main()
