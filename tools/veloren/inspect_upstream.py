"""Inspect the pinned V00 checkout; write local receipts without changing upstream."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tomllib


def git(root, *args, data=None):
    return subprocess.check_output(["git", "-C", str(root), *args], input=data)


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--checkout", type=Path, required=True)
    parser.add_argument("--lock", type=Path, required=True)
    parser.add_argument("--evidence", type=Path, required=True)
    args = parser.parse_args()
    root = args.checkout.resolve()
    expected = json.loads(args.lock.read_text(encoding="utf-8"))["source"]["commit"]
    actual = git(root, "rev-parse", "HEAD").decode().strip()
    if actual != expected:
        raise SystemExit(f"Wrong checkout: expected {expected}, got {actual}")
    args.evidence.mkdir(parents=True, exist_ok=True)
    for filename in ("assets.sha256.json", "source-receipt.json"):
        if (args.evidence / filename).exists():
            raise SystemExit(f"Existing evidence {filename}; choose a new evidence directory")
    paths = git(root, "ls-files", "-z", "--", "assets").split(b"\0")
    paths = [p for p in paths if p]
    attrs = git(root, "check-attr", "-z", "--stdin", "filter", data=b"\0".join(paths) + b"\0").split(b"\0")
    filters = {attrs[i].decode(): attrs[i + 2].decode() for i in range(0, len(attrs) - 1, 3)}
    entries = []
    missing = []
    pointers = []
    for raw in paths:
        name = raw.decode("utf-8")
        file = root / name
        if not file.is_file():
            missing.append(name)
            continue
        with file.open("rb") as stream:
            prefix = stream.read(1024)
        pointer = prefix.startswith(b"version https://git-lfs.github.com/spec/v1\n")
        if pointer:
            pointers.append({"path": name, "pointer": prefix.decode("utf-8")})
        entries.append({"path": name, "bytes": file.stat().st_size,
                        "sha256": sha256(file), "filter": filters.get(name),
                        "lfs_pointer": pointer})
    cargo = tomllib.loads((root / "Cargo.lock").read_text(encoding="utf-8"))
    workspace = tomllib.loads((root / "Cargo.toml").read_text(encoding="utf-8"))
    packages = {}
    for package in ("voxygen", "server-cli"):
        manifest = tomllib.loads((root / package / "Cargo.toml").read_text(encoding="utf-8"))
        packages[manifest["package"]["name"]] = manifest.get("features", {})
    receipt = {
        "schema": "veloren-v00-source-receipt-v1", "commit": actual,
        "git_status": git(root, "status", "--porcelain", "--untracked-files=no").decode(),
        "rust_toolchain": (root / "rust-toolchain").read_text().strip(),
        "workspace_package": workspace["workspace"]["package"],
        "cargo_lock_sha256": sha256(root / "Cargo.lock"),
        "cargo_config_sha256": sha256(root / ".cargo/config.toml"),
        "git_dependencies": sorted({p["source"] for p in cargo["package"] if p.get("source", "").startswith("git+")}),
        "package_features": packages,
        "asset_count": len(entries), "asset_bytes": sum(p["bytes"] for p in entries),
        "missing_assets": missing, "unresolved_lfs_pointers": pointers,
        "active_lfs_filter_count": sum(p["filter"] == "lfs" for p in entries),
        "asset_manifest": "assets.sha256.json", "runtime_verified": False,
    }
    (args.evidence / "assets.sha256.json").write_text(json.dumps(entries, indent=2) + "\n", encoding="utf-8")
    (args.evidence / "source-receipt.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({k: v for k, v in receipt.items() if k not in ("package_features", "git_dependencies")}, indent=2))
    return 1 if missing or pointers or receipt["git_status"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
