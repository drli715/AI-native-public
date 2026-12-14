"""Fetch the pinned Windows Cargo dependency cache, then verify it offline.

Optional existing GitHub authentication is scoped to github.com and lives only
in the child environment. Credential values are never printed or persisted.
"""
import argparse
import base64
from datetime import datetime
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tomllib


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--evidence",type=Path,required=True)
    p.add_argument("--checkout",type=Path,default=Path("build/veloren/upstream"))
    p.add_argument("--native-auth",action="store_true")
    p.add_argument("--libgit2",action="store_true")
    args=p.parse_args()
    root=Path(__file__).resolve().parents[2]
    evidence=args.evidence.resolve()
    checkout=args.checkout.resolve()
    assert (evidence/"PLAN.md").exists(), "Freeze PLAN.md first"
    assert not (evidence/"commands.jsonl").exists(), "Use a fresh evidence cycle"
    expected="c7d0e70da5fd64d068a0ecbc85558825228c0d1cb44f79dec1f6acde9fa8e388"
    assert sha256(checkout/"Cargo.lock")==expected
    commit=subprocess.check_output(["git","-C",str(checkout),"rev-parse","HEAD"],text=True).strip()
    assert commit=="cd75076cf157d47c97bdf21c5bd7012cc4959dfc"
    home=root/"build/veloren/cargo"
    env=dict(os.environ,RUSTUP_HOME=str(root/"build/veloren/rustup"),CARGO_HOME=str(home),
        RUSTUP_TOOLCHAIN="nightly-2026-06-13",CARGO_NET_GIT_FETCH_WITH_CLI="true",
        CARGO_HTTP_MULTIPLEXING="false",CARGO_HTTP_TIMEOUT="90",CARGO_NET_RETRY="1",
        GIT_TERMINAL_PROMPT="0",GCM_INTERACTIVE="never")
    n=int(env.get("GIT_CONFIG_COUNT","0"))
    env[f"GIT_CONFIG_KEY_{n}"]="http.version"
    env[f"GIT_CONFIG_VALUE_{n}"]="HTTP/1.1"
    n+=1
    auth_available=False
    if args.native_auth:
        credential=subprocess.run(["git","-c","credential.interactive=false","credential","fill"],
            input=b"protocol=https\nhost=github.com\n\n",stdout=subprocess.PIPE,stderr=subprocess.PIPE,env=env,timeout=25)
        fields=dict(x.split(b"=",1) for x in credential.stdout.splitlines() if b"=" in x)
        auth_available=credential.returncode==0 and bool(fields.get(b"password"))
        if auth_available:
            env[f"GIT_CONFIG_KEY_{n}"]="http.https://github.com/.extraHeader"
            env[f"GIT_CONFIG_VALUE_{n}"]="Authorization: Basic "+base64.b64encode(fields.get(b"username",b"git")+b":"+fields[b"password"]).decode()
            n+=1
        fields.clear()
        credential=None
    env["GIT_CONFIG_COUNT"]=str(n)
    if args.libgit2:
        env["CARGO_NET_GIT_FETCH_WITH_CLI"]="false"
    cargo=home/"bin/cargo.exe"
    base=[str(cargo),"fetch","--manifest-path",str(checkout/"Cargo.toml"),"--locked","--target","x86_64-pc-windows-msvc"]

    def run(name,offline=False):
        command=base+(["--offline"] if offline else [])
        started=datetime.now().astimezone().isoformat()
        print(f"Starting {name}",flush=True)
        with (evidence/f"{name}.log").open("xb") as log:
            code=subprocess.run(command,stdout=log,stderr=subprocess.STDOUT,env=env).returncode
        row={"name":name,"command":command,"started_at":started,"finished_at":datetime.now().astimezone().isoformat(),"exit_code":code}
        with (evidence/"commands.jsonl").open("a",encoding="utf-8") as out:
            out.write(json.dumps(row)+"\n")
        print(f"{name} exit={code}",flush=True)
        assert sha256(checkout/"Cargo.lock")==expected, "Pinned lock changed"
        return code

    initial=run("offline-before",True)
    online_skipped=initial==0
    online=None if online_skipped else run("online-fetch")
    offline=run("offline-after",True) if online_skipped or online==0 else None
    source=tomllib.loads((checkout/"Cargo.lock").read_text("utf-8"))["package"]
    registry=[x for x in source if x.get("source","").startswith("registry+")]
    git_sources=sorted({x["source"] for x in source if x.get("source","").startswith("git+")})
    cached=sum(bool(list((home/"registry/cache").glob("*/"+x["name"]+"-"+x["version"]+".crate"))) for x in registry)
    status=subprocess.check_output(["git","-C",str(checkout),"status","--porcelain","--untracked-files=no"],text=True)
    assert not status, status
    result={"status":"passed" if offline==0 and (online_skipped or online==0) else "blocked","commit":commit,"target":"x86_64-pc-windows-msvc",
        "cargo_lock_sha256":expected,"source_git_status":status,"offline_before":initial,"online_fetch":online,"online_fetch_skipped":online_skipped,"offline_after":offline,
        "full_lock_registry_packages":len(registry),"registry_archives_cached":cached,"git_sources":git_sources,
        "git_backend":"libgit2" if args.libgit2 else "git-cli","native_github_auth_available":auth_available,"credentials_persisted":False,"qualification":"Pinned Cargo cache only; no game build/runtime qualification"}
    (evidence/"dependency-results.json").write_text(json.dumps(result,ensure_ascii=False,indent=2)+"\n",encoding="utf-8")
    print(json.dumps(result,ensure_ascii=False),flush=True)
    if result["status"]!="passed":
        raise SystemExit(1)


if __name__=="__main__":
    main()
