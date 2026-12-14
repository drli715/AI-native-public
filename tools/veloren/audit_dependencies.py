"""Independent checksum and offline-resolution audit of the pinned Cargo cache."""
import argparse
from datetime import datetime
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tomllib
from urllib.parse import urlsplit,parse_qsl


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream,"sha256").hexdigest()


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--evidence",type=Path,required=True)
    p.add_argument("--checkout",type=Path)
    p.add_argument("--cargo-home",type=Path)
    p.add_argument("--rustup-home",type=Path)
    args=p.parse_args()
    root=Path(__file__).resolve().parents[2]
    evidence=args.evidence.resolve()
    assert (evidence/"PLAN.md").exists()
    assert not (evidence/"independent-audit.json").exists(), "Never overwrite final audit"
    checkout=(args.checkout or root/"build/veloren/upstream").resolve()
    home=(args.cargo_home or root/"build/veloren/cargo").resolve()
    rustup=(args.rustup_home or root/"build/veloren/rustup").resolve()
    lock=checkout/"Cargo.lock"
    expected="c7d0e70da5fd64d068a0ecbc85558825228c0d1cb44f79dec1f6acde9fa8e388"
    assert digest(lock)==expected
    packages=tomllib.loads(lock.read_text("utf-8"))["package"]
    records=[]
    absent=[]
    for pkg in packages:
        if not pkg.get("source","").startswith("registry+"):continue
        paths=list((home/"registry/cache").glob("*/"+pkg["name"]+"-"+pkg["version"]+".crate"))
        if not paths:
            absent.append({"name":pkg["name"],"version":pkg["version"]})
        for path in paths:
            actual=digest(path)
            assert actual==pkg["checksum"], f"Archive checksum mismatch: {pkg['name']} {pkg['version']}"
            records.append({"name":pkg["name"],"version":pkg["version"],"bytes":path.stat().st_size,"sha256":actual,"path":str(path)})
    env=dict(os.environ,RUSTUP_HOME=str(rustup),CARGO_HOME=str(home),
        RUSTUP_TOOLCHAIN="nightly-2026-06-13",CARGO_NET_OFFLINE="true",GIT_TERMINAL_PROMPT="0",GCM_INTERACTIVE="never")
    command=[str(home/"bin/cargo.exe"),"metadata","--manifest-path",str(checkout/"Cargo.toml"),
        "--locked","--offline","--format-version","1","--filter-platform","x86_64-pc-windows-msvc"]
    started=datetime.now().astimezone().isoformat()
    with (evidence/"metadata-offline.json").open("xb") as out, (evidence/"metadata-offline.log").open("xb") as err:
        code=subprocess.run(command,stdout=out,stderr=err,env=env).returncode
    (evidence/"metadata-command.json").write_text(json.dumps({"command":command,"started_at":started,
        "finished_at":datetime.now().astimezone().isoformat(),"exit_code":code},indent=2)+"\n",encoding="utf-8")
    assert code==0, "Offline dependency graph failed; see metadata-offline.log"
    metadata=json.loads((evidence/"metadata-offline.json").read_text("utf-8"))
    git=[]
    def identity(source):
        u=urlsplit(source.removeprefix("git+"))
        path=u.path.removesuffix(".git").rstrip("/")
        if u.hostname=="github.com":path=path.lower()
        return u.hostname,path,tuple(sorted(parse_qsl(u.query))),u.fragment
    sources=sorted({p["source"] for p in packages if p.get("source","").startswith("git+")})
    checkouts=(home/"git/checkouts").resolve()
    for source in sources:
        expected_commit=source.rsplit("#",1)[1]
        matching=set()
        # Discover actual cache paths from Cargo's fresh offline metadata rather
        # than requiring an API recovery report from another device/old cycle.
        for pkg in metadata["packages"]:
            if not (pkg.get("source") or "").startswith("git+"):continue
            if identity(pkg["source"])!=identity(source):continue
            manifest=Path(pkg["manifest_path"]).resolve()
            assert manifest.is_relative_to(checkouts), "Unexpected external Git source checkout"
            parts=manifest.relative_to(checkouts).parts
            assert len(parts)>=3
            matching.add(checkouts/parts[0]/parts[1])
        assert matching, "Native Cargo did not resolve the expected locked source"
        database_paths=set()
        for d in sorted(matching):
            sha=subprocess.check_output(["git","-C",str(d),"rev-parse","HEAD"],text=True).strip()
            assert sha==expected_commit
            database_paths.add(home/"git/db"/d.parent.name)
        for db in sorted(database_paths):
            actual=subprocess.check_output(["git","--git-dir",str(db),"rev-parse",expected_commit+"^{commit}"],text=True).strip()
            assert actual==expected_commit
            checked=subprocess.run(["git","--git-dir",str(db),"fsck","--full","--no-dangling"],stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
            (evidence/(db.name+"-fsck.log")).write_bytes(checked.stdout)
            assert checked.returncode==0, "Cached source object graph failed Git fsck"
        git.append({"source":source,"commit":expected_commit,"native_cargo_checkouts":[str(d) for d in sorted(matching)],
            "original_commit_and_tree_verified":True,"git_fsck_exit":0})
    assert len(git)==5 and digest(lock)==expected
    status=subprocess.check_output(["git","-C",str(checkout),"status","--porcelain","--untracked-files=no"],text=True)
    assert not status,status
    (evidence/"registry-checksums.json").write_text(json.dumps(records,indent=2)+"\n",encoding="utf-8")
    (evidence/"full-lock-not-cached.json").write_text(json.dumps(absent,indent=2)+"\n",encoding="utf-8")
    result={"status":"passed","target":"x86_64-pc-windows-msvc","cargo_lock_sha256":expected,"git_sources":git,
        "registry_archives_checked":len(records),"registry_archive_bytes":sum(r["bytes"] for r in records),
        "registry_checksum_mismatches":0,"full_lock_registry_packages":len(records)+len(absent),
        "full_lock_not_cached_count":len(absent),"scope_note":"Full lock includes other platforms/options. Windows target offline fetch and offline metadata are the qualification gates; absence outside that resolved scope is not treated as a Windows cache failure.",
        "offline_metadata_exit":code,"metadata_package_count":len(metadata["packages"]),
        "resolved_nodes":len(metadata.get("resolve",{}).get("nodes",[])),"upstream_git_status":status,
        "qualification":"Dependency download and Windows offline resolution only; no native compilation or game/business qualification"}
    (evidence/"independent-audit.json").write_text(json.dumps(result,ensure_ascii=False,indent=2)+"\n",encoding="utf-8")
    print(json.dumps(result,ensure_ascii=False))


if __name__=="__main__":
    main()
