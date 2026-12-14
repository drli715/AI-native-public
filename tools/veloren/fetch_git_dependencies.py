"""Restore exact locked Git objects via each repository's official read API.

This is an alternate download transport, not a source/version override. Every
blob, tree and original commit must reproduce its original Git object ID before
the commit is published into Cargo's ordinary cache. Authentication stays in
memory and is sent only to api.github.com; GitLab public calls are anonymous.
"""
import argparse
import base64
from concurrent.futures import ThreadPoolExecutor, as_completed
from datetime import datetime
import hashlib
import itertools
import json
import os
from pathlib import Path, PurePosixPath
import re
import subprocess
import tempfile
import time
import tomllib
from urllib.parse import urlsplit, quote
import urllib.request
import zlib


def object_id(kind,data):
    return hashlib.sha1(kind.encode()+b" "+str(len(data)).encode()+b"\0"+data).hexdigest()


def save(path,data):
    path.parent.mkdir(parents=True,exist_ok=True)
    path.write_text(json.dumps(data,ensure_ascii=True,indent=2)+"\n",encoding="utf-8")


def recover_commit(metadata,tree,sha):
    verification=metadata.get("verification",{})
    if verification.get("payload") and verification.get("signature"):
        head,body=verification["payload"].split("\n\n",1)
        signature=verification["signature"]
        for sig in (signature,signature.rstrip("\n"),signature.rstrip("\n")+"\n"):
            raw=(head+"\ngpgsig "+sig.replace("\n","\n ")+"\n\n"+body).encode("utf-8")
            if object_id("commit",raw)==sha:
                return raw
        raise ValueError("Original signed commit bytes do not match the locked object")
    if "parent_ids" in metadata: # GitLab
        parents=metadata["parent_ids"]
        author={"name":metadata["author_name"],"email":metadata["author_email"],"date":metadata["authored_date"]}
        committer={"name":metadata["committer_name"],"email":metadata["committer_email"],"date":metadata["committed_date"]}
    else:
        parents=[p["sha"] for p in metadata["parents"]]
        author,committer=metadata["author"],metadata["committer"]
    def stamp(s):return int(datetime.fromisoformat(s.replace("Z","+00:00")).timestamp())
    def zone(s):return datetime.fromisoformat(s.replace("Z","+00:00")).strftime("%z")
    # GitHub JSON dates normalize offsets to UTC. Recover the omitted textual
    # offsets, accepting a candidate ONLY if the full original SHA1 matches.
    offsets=[zone(author["date"]),zone(committer["date"]),"-0400","-0500"]
    offsets+= [("+" if m>=0 else "-")+f"{abs(m)//60:02d}{abs(m)%60:02d}" for m in range(-720,841,15)]
    offsets=list(dict.fromkeys(offsets))
    head="tree "+tree+"\n"+"".join("parent "+p+"\n" for p in parents)
    for az,cz in itertools.product(offsets,offsets):
        prefix=head+f"author {author['name']} <{author['email']}> {stamp(author['date'])} {az}\ncommitter {committer['name']} <{committer['email']}> {stamp(committer['date'])} {cz}\n\n"
        for end in ("","\n","\n\n"):
            raw=(prefix+metadata["message"]+end).encode("utf-8")
            if object_id("commit",raw)==sha:
                return raw
    raise ValueError("Original commit bytes cannot be recovered exactly; no substitute accepted")


class Transfer:
    def __init__(self,root,evidence,id_helper,workers):
        self.root,self.evidence,self.id_helper,self.workers=root,evidence,id_helper,workers
        self.cache=root/"build/veloren/cargo/git/db"
        env=dict(os.environ,GIT_TERMINAL_PROMPT="0",GCM_INTERACTIVE="never")
        c=subprocess.run(["git","-c","credential.interactive=false","credential","fill"],
            input=b"protocol=https\nhost=github.com\n\n",stdout=subprocess.PIPE,stderr=subprocess.PIPE,env=env,timeout=25)
        values=dict(x.split(b"=",1) for x in c.stdout.splitlines() if b"=" in x)
        assert c.returncode==0 and values.get(b"password"), "Existing GitHub authentication is required"
        self.auth="Basic "+base64.b64encode(values.get(b"username",b"git")+b":"+values[b"password"]).decode()
        values.clear()
        self.env=dict(os.environ,GIT_TERMINAL_PROMPT="0",GCM_INTERACTIVE="never",GIT_NO_LAZY_FETCH="1")

    def request(self,url,json_response=False):
        assert urlsplit(url).hostname in ("api.github.com","gitlab.com")
        headers={"User-Agent":"Veloren-locked-dependency-cache/1"}
        if urlsplit(url).hostname=="api.github.com":
            headers["Authorization"]=self.auth
            headers["Accept"]="application/vnd.github+json" if json_response else "application/vnd.github.raw+json"
        for attempt in range(3):
            try:
                with urllib.request.urlopen(urllib.request.Request(url,headers=headers),timeout=45) as response:
                    data=response.read()
                    return (json.loads(data) if json_response else data),dict(response.headers)
            except urllib.error.HTTPError as error:
                if error.code in (401,403,404,429):raise
                if attempt==2:raise
            except OSError:
                if attempt==2:raise
            time.sleep(2*(attempt+1))

    def put(self,db,kind,data,sha):
        assert re.fullmatch("[0-9a-f]{40}",sha) and object_id(kind,data)==sha
        target=db/"objects"/sha[:2]/sha[2:]
        if target.exists():
            return
        target.parent.mkdir(parents=True,exist_ok=True)
        body=kind.encode()+b" "+str(len(data)).encode()+b"\0"+data
        with tempfile.NamedTemporaryFile(dir=target.parent,delete=False) as f:
            f.write(zlib.compress(body));tmp=Path(f.name)
        tmp.replace(target)

    def repo(self,source):
        url,sha=source.removeprefix("git+").rsplit("#",1)
        u=urlsplit(url)
        assert u.hostname in ("github.com","gitlab.com") and re.fullmatch("[0-9a-f]{40}",sha)
        project=u.path.strip("/").removesuffix(".git")
        canonical="https://"+u.hostname+"/"+(project.lower() if u.hostname=="github.com" else project)
        text=subprocess.check_output([str(self.id_helper),canonical],text=True).strip().split()
        assert text[0]==canonical and re.fullmatch("[0-9a-f]{16}",text[1])
        if canonical=="https://github.com/amethyst/specs":
            assert text[1]=="bc5b8816ef6da80f", "Cache identifier differs from native Cargo"
        ident=project.split("/")[-1].lower() if u.hostname=="github.com" else project.split("/")[-1]
        ident+="-"+text[1]
        db=(self.cache/ident).resolve()
        assert db.is_relative_to(self.cache.resolve())
        folder=self.evidence/ident
        folder.mkdir(parents=True,exist_ok=True)
        print(f"Official API cache recovery: {project} @ {sha}",flush=True)
        if u.hostname=="github.com":
            base="https://api.github.com/repos/"+project
            metadata,_=self.request(base+"/git/commits/"+sha,True)
            tree,_=self.request(base+"/git/trees/"+metadata["tree"]["sha"]+"?recursive=1",True)
            assert not tree.get("truncated")
            entries=tree["tree"]
            expected_root=metadata["tree"]["sha"]
            blob_url=lambda oid:base+"/git/blobs/"+oid
        else:
            base="https://gitlab.com/api/v4/projects/"+quote(project,safe="")
            metadata,_=self.request(base+"/repository/commits/"+sha,True)
            entries=[];page="1"
            while page:
                data,headers=self.request(base+"/repository/tree?ref="+sha+"&recursive=true&per_page=100&page="+page,True)
                entries.extend({"path":f["path"],"type":f["type"],"mode":f["mode"],"sha":f["id"]} for f in data)
                page=next((v for k,v in headers.items() if k.lower()=="x-next-page"),"")
            expected_root=None
            blob_url=lambda oid:base+"/repository/blobs/"+oid+"/raw"
        assert metadata.get("sha",metadata.get("id"))==sha
        assert not any(f["type"]=="commit" for f in entries), "Submodule recovery requires a separate locked input"
        for f in entries:
            assert ".." not in PurePosixPath(f["path"]).parts and not PurePosixPath(f["path"]).is_absolute()
        save(folder/"metadata.json",metadata)
        save(folder/"tree-entries.json",entries)
        subprocess.run(["git","init","--bare",str(db)],check=True,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,env=self.env)
        children={}
        for f in entries:
            parent=str(PurePosixPath(f["path"]).parent)
            if parent==".":parent=""
            children.setdefault(parent,[]).append(f)
        tree_ids={};tree_data={}
        dirs=[f["path"] for f in entries if f["type"]=="tree"]+[""]
        for directory in sorted(dirs,key=lambda p:(p.count("/")+(1 if p else 0)),reverse=True):
            body=b""
            items=children.get(directory,[])
            items=sorted(items,key=lambda f:PurePosixPath(f["path"]).name.encode()+ (b"/" if f["type"]=="tree" else b""))
            for f in items:
                oid=tree_ids[f["path"]] if f["type"]=="tree" else f["sha"]
                mode="40000" if f["type"]=="tree" else f["mode"]
                body+=mode.encode()+b" "+PurePosixPath(f["path"]).name.encode()+b"\0"+bytes.fromhex(oid)
            oid=object_id("tree",body)
            if directory:
                assert oid==next(f["sha"] for f in entries if f["path"]==directory), directory
            elif expected_root:
                assert oid==expected_root
            tree_ids[directory]=oid;tree_data[oid]=body
        raw_commit=recover_commit(metadata,tree_ids[""],sha)
        assert object_id("commit",raw_commit)==sha
        for oid,body in tree_data.items():self.put(db,"tree",body,oid)
        blobs={f["sha"]:f for f in entries if f["type"]=="blob"}
        log=[]
        def fetch(item):
            oid,f=item
            target=db/"objects"/oid[:2]/oid[2:]
            if target.exists():
                body=zlib.decompress(target.read_bytes())
                assert hashlib.sha1(body).hexdigest()==oid and body.startswith(b"blob ")
                return {"sha":oid,"path":f["path"],"cached":True,"bytes":len(body.split(b"\0",1)[1])}
            data,_=self.request(blob_url(oid))
            self.put(db,"blob",data,oid)
            return {"sha":oid,"path":f["path"],"cached":False,"bytes":len(data)}
        with ThreadPoolExecutor(max_workers=self.workers) as pool:
            for future in as_completed([pool.submit(fetch,item) for item in blobs.items()]):
                log.append(future.result())
                if len(log)%50==0 or len(log)==len(blobs):
                    print(f"{project}: {len(log)}/{len(blobs)} exact blobs",flush=True)
                    save(folder/"blob-results.json",log)
        # Publish the original commit only after its complete tree is present.
        self.put(db,"commit",raw_commit,sha)
        (db/"shallow").write_text(sha+"\n",encoding="ascii",newline="\n")
        subprocess.run(["git","--git-dir",str(db),"update-ref","refs/commit/"+sha,sha],check=True,env=self.env)
        subprocess.run(["git","--git-dir",str(db),"update-ref","refs/heads/cargo-cache",sha],check=True,env=self.env)
        subprocess.run(["git","--git-dir",str(db),"symbolic-ref","HEAD","refs/heads/cargo-cache"],check=True,env=self.env)
        fsck=subprocess.run(["git","--git-dir",str(db),"fsck","--full","--no-dangling"],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,env=self.env)
        (folder/"git-fsck.log").write_bytes(fsck.stdout)
        assert fsck.returncode==0, "Recovered object graph failed Git fsck"
        result={"status":"passed","source_unchanged":source,"commit":sha,"root_tree":tree_ids[""],"original_commit_bytes_exact":True,
            "blob_count":len(blobs),"tree_count":len(tree_ids),"bytes":sum(f["bytes"] for f in log),"git_fsck_exit":fsck.returncode,
            "cargo_cache":str(db),"history_scope":"Exact locked commit/tree only; normal shallow cache, not full repository history","credential_values_persisted":False}
        save(folder/"result.json",result)
        print(f"Verified original commit and complete tree: {project}",flush=True)
        return result


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--evidence",type=Path,required=True)
    p.add_argument("--id-helper",type=Path,required=True)
    p.add_argument("--workers",type=int,default=8)
    args=p.parse_args()
    assert 1<=args.workers<=16
    root=Path(__file__).resolve().parents[2]
    lock=root/"build/veloren/upstream/Cargo.lock"
    expected="c7d0e70da5fd64d068a0ecbc85558825228c0d1cb44f79dec1f6acde9fa8e388"
    assert hashlib.sha256(lock.read_bytes()).hexdigest()==expected
    sources=sorted({f["source"] for f in tomllib.loads(lock.read_text("utf-8"))["package"] if f.get("source","").startswith("git+")})
    assert len(sources)==5
    transfer=Transfer(root,args.evidence.resolve(),args.id_helper.resolve(),args.workers)
    results=[]
    # Restore specs first so native Cargo immediately gets past its original blocker.
    sources.sort(key=lambda s:("/amethyst/specs" not in s,s))
    for source in sources:results.append(transfer.repo(source))
    assert hashlib.sha256(lock.read_bytes()).hexdigest()==expected
    save(args.evidence.resolve()/"git-dependency-results.json",{"status":"passed","sources":results,"lock_unchanged":True,"remote_writes":False})


if __name__=="__main__":
    main()
