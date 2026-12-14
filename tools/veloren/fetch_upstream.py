"""Resume the pinned official source download using verified Git objects.

Never changes a source ref or accepts an object whose Git blob hash differs.
Recovery can import complete files from a truncated official ZIP; a partial ZIP
itself is never reported as a complete archive. Execution evidence stays local.
"""
import argparse
import base64
from concurrent.futures import ThreadPoolExecutor, as_completed
from datetime import datetime
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import struct
import subprocess
import tempfile
import threading
import time
import urllib.error
import urllib.request
import zlib


def blob_id(data):
    return hashlib.sha1(b"blob " + str(len(data)).encode() + b"\0" + data).hexdigest()


def save(path, value):
    data = json.dumps(value, ensure_ascii=False, indent=2).encode("utf-8") + b"\n"
    tmp = path.with_suffix(path.suffix + ".tmp")
    tmp.write_bytes(data)
    tmp.replace(path)


class Download:
    def __init__(self, checkout, manifest, evidence):
        self.checkout = checkout.resolve()
        self.evidence = evidence.resolve()
        self.evidence.mkdir(parents=True, exist_ok=True)
        self.manifest = json.loads(manifest.read_text("utf-8"))
        self.commit = self.manifest["commit"]
        assert self.commit == "cd75076cf157d47c97bdf21c5bd7012cc4959dfc"
        assert self.manifest["repository"] == "veloren/veloren" and not self.manifest["truncated"]
        self.env = dict(os.environ, GIT_NO_LAZY_FETCH="1", GIT_TERMINAL_PROMPT="0")
        raw = self.git("ls-tree", "-rz", self.commit)
        actual = {}
        for row in raw.split(b"\0"):
            if row:
                info, name = row.split(b"\t", 1)
                mode, kind, sha = info.decode().split()
                assert kind == "blob"
                actual[name.decode()] = (mode, sha)
        self.files = self.manifest["files"]
        assert len(actual) == len(self.files)
        for f in self.files:
            assert not PurePosixPath(f["path"]).is_absolute() and ".." not in PurePosixPath(f["path"]).parts
            assert actual[f["path"]] == (f["mode"], f["sha"])
        self.by_path = {f["path"]: f for f in self.files}
        self.by_sha = {f["sha"]: f for f in self.files}

    def git(self, *args, data=None):
        return subprocess.check_output(["git", "-C", str(self.checkout), *args], input=data, env=self.env)

    def cached(self):
        shas = sorted(self.by_sha)
        result = self.git("cat-file", "--batch-check=%(objectname) %(objecttype) %(objectsize)", data=("\n".join(shas)+"\n").encode()).decode().splitlines()
        found = set()
        for line in result:
            pieces = line.split()
            if len(pieces) == 3 and pieces[1] == "blob":
                sha, _, size = pieces
                assert int(size) == self.by_sha[sha]["size"]
                found.add(sha)
            else:
                assert len(pieces) == 2 and pieces[1] == "missing", line
        return found

    def import_blob(self, data, expected):
        assert len(data) == expected["size"] and blob_id(data) == expected["sha"], expected["path"]
        sha = expected["sha"]
        target = self.checkout / ".git/objects" / sha[:2] / sha[2:]
        if not target.exists():
            target.parent.mkdir(parents=True, exist_ok=True)
            obj = b"blob " + str(len(data)).encode() + b"\0" + data
            with tempfile.NamedTemporaryFile(dir=target.parent, delete=False) as tmp:
                tmp.write(zlib.compress(obj))
                name = tmp.name
            Path(name).replace(target)

    def recover_zip(self, archive):
        data = archive.read_bytes()
        pos = 0
        recovered = 0
        reason = "end_of_received_prefix"
        while pos + 30 <= len(data) and data[pos:pos+4] == b"PK\x03\x04":
            _, _, flags, method, _, _, crc, compressed, size, names, extras = struct.unpack_from("<4s5H3I2H", data, pos)
            name = data[pos+30:pos+30+names].decode("utf-8")
            start = pos+30+names+extras
            if start > len(data):
                break
            if method == 8:
                dec = zlib.decompressobj(-15)
                payload = dec.decompress(data[start:], 20_000_000)
                if not dec.eof:
                    reason = "last_file_incomplete"
                    break
                length = len(data)-start-len(dec.unused_data)
            elif method == 0 and not (flags & 8):
                payload = data[start:start+compressed]
                if len(payload) != compressed:
                    break
                length = compressed
            else:
                reason = f"unsupported_prefix_method_{method}"
                break
            pos = start+length
            if flags & 8:
                if data[pos:pos+4] == b"PK\x07\x08":
                    pos += 4
                pos += 20 if compressed == 0xffffffff or size == 0xffffffff else 12
            prefix = f"veloren-{self.commit}/"
            if name.startswith(prefix) and name[len(prefix):] in self.by_path:
                f = self.by_path[name[len(prefix):]]
                self.import_blob(payload, f)
                recovered += 1
        return {"archive": str(archive), "received_bytes": len(data), "verified_complete_entries": recovered, "stop_reason": reason, "archive_complete": False}

    def summary(self):
        cached = self.cached()
        missing = [f for f in self.files if f["sha"] not in cached]
        result = {"commit": self.commit, "files_total": len(self.files), "unique_blobs": len(self.by_sha),
                  "cached_blobs": len(cached), "files_available": len(self.files)-len(missing),
                  "missing_files": len(missing), "missing_bytes": sum(self.by_sha[s]["size"] for s in {f["sha"] for f in missing}),
                  "asset_files_total": sum(f["path"].startswith("assets/") for f in self.files),
                  "missing_asset_files": sum(f["path"].startswith("assets/") for f in missing),
                  "largest_missing": sorted(missing, key=lambda f:-f["size"])[:10]}
        save(self.evidence/"download-state.json", result)
        save(self.evidence/"missing-files.json", missing)
        return result

    def fetch_missing(self, workers=16):
        """Fetch immutable blob wants without refs/FETCH_HEAD/maintenance races."""
        assert 1 <= workers <= 24
        found = self.cached()
        missing = [f for sha, f in self.by_sha.items() if sha not in found]
        # Keep large independent transfers moving while aggregating small assets
        # into compressed packs. Git verifies the pack and every object itself.
        large = [[f] for f in sorted(missing, key=lambda f:-f["size"]) if f["size"] >= 1048576]
        small = []
        batch = []
        size = 0
        for f in sorted((f for f in missing if f["size"] < 1048576), key=lambda f:-f["size"]):
            if batch and (len(batch) >= 200 or size+f["size"] > 2_000_000):
                small.append(batch)
                batch=[]
                size=0
            batch.append(f)
            size+=f["size"]
        if batch:
            small.append(batch)
        stamp = datetime.now().strftime("%Y%m%dT%H%M%S")
        folder=self.evidence/"network-batches"/stamp
        folder.mkdir(parents=True, exist_ok=False)
        save(folder/"batches.json", {"large":large,"small":small,"parallel_mutation":"immutable Git object store only; no refs/FETCH_HEAD updates or maintenance"})

        def fetch(batch):
            key=hashlib.sha256("\n".join(f["sha"] for f in batch).encode()).hexdigest()[:16]
            attempts=[]
            for n in range(3):
                log=folder/f"{key}-{n+1}.log"
                started=time.monotonic()
                args=["git","-C",str(self.checkout),"-c","http.version=HTTP/1.1","-c","protocol.version=2",
                      "-c","http.lowSpeedLimit=1024","-c","http.lowSpeedTime=30","fetch",
                      "--no-write-fetch-head","--no-auto-maintenance","--no-tags","--stdin",
                      "https://github.com/veloren/veloren.git"]
                with log.open("wb") as output:
                    proc=subprocess.Popen(args,stdin=subprocess.PIPE,stdout=output,stderr=subprocess.STDOUT,env=self.env,
                                          creationflags=getattr(subprocess,"CREATE_NEW_PROCESS_GROUP",0))
                    try:
                        proc.communicate(("\n".join(f["sha"] for f in batch)+"\n").encode(),timeout=900)
                        code=proc.returncode
                    except subprocess.TimeoutExpired:
                        subprocess.run(["taskkill.exe","/PID",str(proc.pid),"/T","/F"],capture_output=True)
                        proc.wait()
                        code=124
                attempts.append({"exit_code":code,"seconds":time.monotonic()-started,"log":str(log)})
                if code==0:
                    break
                time.sleep(2*(n+1))
            result={"objects":len(batch),"bytes_uncompressed":sum(f["size"] for f in batch),"attempts":attempts,"passed":code==0}
            save(folder/f"{key}.json",result)
            return result

        results=[]
        large_workers=min(12,max(1,workers-4))
        small_workers=max(1,workers-large_workers)
        with ThreadPoolExecutor(max_workers=large_workers) as lp, ThreadPoolExecutor(max_workers=small_workers) as sp:
            futures=[lp.submit(fetch,b) for b in large]+[sp.submit(fetch,b) for b in small]
            for f in as_completed(futures):
                result=f.result()
                results.append(result)
                progress={"batches_done":len(results),"batches_total":len(futures),"successful_batches":sum(r["passed"] for r in results),
                          "objects_completed":sum(r["objects"] for r in results if r["passed"]),
                          "bytes_uncompressed_completed":sum(r["bytes_uncompressed"] for r in results if r["passed"])}
                save(self.evidence/"transfer-progress.json",progress)
                print(json.dumps(progress),flush=True)
        save(folder/"results.json",results)
        return all(r["passed"] for r in results)

    def materialize(self):
        found=self.cached()
        assert len(found)==len(self.by_sha), "Missing objects; do not materialize an incomplete checkout"
        # This is a dedicated download checkout. Preserve any unexpected local
        # file instead of allowing read-tree to replace it.
        for p in self.checkout.rglob("*"):
            relative=p.relative_to(self.checkout)
            if ".git" in relative.parts or not p.is_file():
                continue
            name=relative.as_posix()
            assert name in self.by_path, f"Unexpected local file: {name}"
            data=p.read_bytes()
            if name=="Cargo.lock":
                data=data.replace(b"\r\n",b"\n")
            assert blob_id(data)==self.by_path[name]["sha"], f"Unexpected local edit: {name}"
        self.git("config","--local","core.autocrlf","false")
        self.git("config","--local","core.eol","lf")
        self.git("config","--worktree","core.sparseCheckout","false")
        self.git("config","--worktree","core.sparseCheckoutCone","false")
        self.git("read-tree","--reset","-u",self.commit)
        self.git("update-ref","--no-deref","HEAD",self.commit)
        self.git("config","--local","remote.origin.url","https://github.com/veloren/veloren.git")
        # Preserve the original Windows lock's exact bytes using Git's normal
        # text checkout; first prove the canonical source object is unchanged.
        original=self.git("cat-file","blob",self.by_path["Cargo.lock"]["sha"])
        assert hashlib.sha256(original).hexdigest()=="9722a9255fa01c4131c92d3750b53f9517528008626632b9fc3d1b72d4ea1837"
        assert hashlib.sha256(original.replace(b"\n",b"\r\n")).hexdigest()=="c7d0e70da5fd64d068a0ecbc85558825228c0d1cb44f79dec1f6acde9fa8e388"
        self.git("config","--local","core.autocrlf","true")
        filtered=self.git("cat-file","--filters","--path=Cargo.lock","HEAD:Cargo.lock")
        assert hashlib.sha256(filtered).hexdigest()=="c7d0e70da5fd64d068a0ecbc85558825228c0d1cb44f79dec1f6acde9fa8e388"
        (self.checkout/"Cargo.lock").write_bytes(filtered)
        self.git("add","--renormalize","--","Cargo.lock")
        assert self.git("rev-parse",":Cargo.lock").decode().strip()==self.by_path["Cargo.lock"]["sha"]
        assert self.git("write-tree").strip()==self.git("rev-parse","HEAD^{tree}").strip()
        rows=[]
        for f in self.files:
            p=self.checkout/f["path"]
            data=p.read_bytes()
            clean=data.replace(b"\r\n",b"\n") if f["path"]=="Cargo.lock" else data
            assert len(clean)==f["size"] and blob_id(clean)==f["sha"], f["path"]
            row={"path":f["path"],"bytes":len(data),"git_blob":f["sha"],"sha256":hashlib.sha256(data).hexdigest()}
            if f["path"]=="Cargo.lock":
                row["working_tree_representation"]="native Git CRLF; clean blob strictly matches pinned LF source"
            rows.append(row)
        assert self.git("rev-parse","HEAD").decode().strip()==self.commit
        status=self.git("status","--porcelain","--untracked-files=no").decode()
        assert not status, status
        cargo=hashlib.sha256((self.checkout/"Cargo.lock").read_bytes()).hexdigest()
        assert cargo=="c7d0e70da5fd64d068a0ecbc85558825228c0d1cb44f79dec1f6acde9fa8e388"
        save(self.evidence/"all-files.sha256.json",rows)
        result={"status":"passed","commit":self.commit,"files":len(rows),"bytes":sum(f["bytes"] for f in rows),
                "source_bytes":sum(f["size"] for f in self.files),"assets":sum(f["path"].startswith("assets/") for f in rows),"git_status":status,"cargo_lock_sha256":cargo,
                "transport":"official GitHub pinned tree; recovered earlier complete objects/ZIP entries; missing immutable blobs fetched with Git and authenticated GitHub API",
                "qualification":"Source/resources download only; no game runtime or V05 business qualification"}
        save(self.evidence/"materialization.json",result)
        print(json.dumps(result),flush=True)

    def materialize_sources(self):
        """Stage verified source while large assets continue in the object store."""
        found=self.cached()
        files=[f for f in self.files if not f["path"].startswith("assets/")]
        assert all(f["sha"] in found for f in files), "Source blobs are still missing"
        wanted={f["sha"]:f for f in files}
        stream=self.git("cat-file","--batch",data=("\n".join(wanted)+"\n").encode())
        bodies={}
        pos=0
        for sha in wanted:
            end=stream.index(b"\n",pos)
            actual,kind,size=stream[pos:end].decode().split()
            assert actual==sha and kind=="blob"
            pos=end+1
            body=stream[pos:pos+int(size)]
            assert len(body)==wanted[sha]["size"] and blob_id(body)==sha
            bodies[sha]=body
            pos+=int(size)
            assert stream[pos:pos+1]==b"\n"
            pos+=1
        assert pos==len(stream)
        for f in files:
            path=self.checkout/f["path"]
            if path.exists():
                assert path.is_file() and blob_id(path.read_bytes())==f["sha"], f["path"]
            else:
                path.parent.mkdir(parents=True,exist_ok=True)
                path.write_bytes(bodies[f["sha"]])
        save(self.evidence/"source-staging.json",{"verified_source_files":len(files),"complete_resources":False,
             "note":"Only source is staged to prepare pinned dependency downloads. Full checkout receipt follows only after all assets verify."})
        print(f"Staged {len(files)} verified source files; assets still downloading",flush=True)

    def fetch_api(self, workers=20):
        """Official API transport using the native Git credential helper.

        Authentication remains in process memory. No credential value or request
        header is written to source, command arguments, progress or error logs.
        """
        assert 1<=workers<=24
        env=dict(self.env,GCM_INTERACTIVE="never")
        credential=subprocess.run(["git","-c","credential.interactive=false","credential","fill"],
            input=b"protocol=https\nhost=github.com\n\n",stdout=subprocess.PIPE,stderr=subprocess.PIPE,env=env,timeout=25)
        fields=dict(x.split(b"=",1) for x in credential.stdout.splitlines() if b"=" in x)
        if credential.returncode or not fields.get(b"password"):
            raise RuntimeError("Existing noninteractive GitHub authentication unavailable")
        auth="Basic "+base64.b64encode(fields.get(b"username",b"git")+b":"+fields[b"password"]).decode()
        fields.clear()
        credential=None
        found=self.cached()
        files=sorted((f for sha,f in self.by_sha.items() if sha not in found),key=lambda f:-f["size"])
        parts=self.checkout.parent/"api-parts"
        parts.mkdir(exist_ok=True)
        # Authenticated GitHub blob responses may ignore Range and return200.
        # One object per request also keeps API use low. Existing partial data
        # is reused only when the server explicitly returns a valid206.
        jobs=[]
        chunks={}
        for f in files:
            chunks[f["sha"]]=[]
            start,end=0,f["size"]-1
            path=parts/f["sha"]/f"{start:012d}-{end:012d}.part"
            jobs.append((f,start,end,path))
            chunks[f["sha"]].append(path)
        stamp=datetime.now().strftime("%Y%m%dT%H%M%S")
        evidence=self.evidence/f"api-transfer-{stamp}"
        evidence.mkdir(exist_ok=False)
        save(evidence/"plan.json",{"objects":len(files),"object_requests":len(jobs),"workers":workers,
             "source":"api.github.com/repos/veloren/veloren/git/blobs","existing_native_auth":True,"credentials_logged":False})
        stop=threading.Event()

        def transfer(job):
            f,start,end,path=job
            path.parent.mkdir(parents=True,exist_ok=True)
            length=end-start+1
            errors=[]
            for retry in range(4):
                if stop.is_set():
                    return {"sha":f["sha"],"start":start,"bytes":0,"passed":False,"stopped_on_auth_or_rate_limit":True}
                done=path.stat().st_size if path.exists() else 0
                assert done<=length
                if done==length:
                    return {"sha":f["sha"],"start":start,"bytes":length,"passed":True,"errors":errors}
                request=urllib.request.Request("https://api.github.com/repos/veloren/veloren/git/blobs/"+f["sha"],
                    headers={"Accept":"application/vnd.github.raw+json","Authorization":auth,"User-Agent":"Veloren-pinned-source-download/1",
                             "Range":f"bytes={start+done}-{end}"})
                try:
                    with urllib.request.urlopen(request,timeout=30) as response:
                        if response.status==206:
                            assert response.headers.get("Content-Range")==f"bytes {start+done}-{end}/{f['size']}", "Range response mismatch"
                            mode="ab"
                        else:
                            assert response.status==200 and int(response.headers.get("Content-Length","0"))==f["size"], "Full object response mismatch"
                            done=0
                            mode="wb"
                        with path.open(mode) as stream:
                            remaining=length-done
                            while remaining:
                                block=response.read(min(65536,remaining))
                                if not block:break
                                stream.write(block)
                                stream.flush()
                                remaining-=len(block)
                            if remaining:raise OSError("incomplete range")
                except urllib.error.HTTPError as error:
                    errors.append({"http_status":error.code,"attempt":retry+1})
                    if error.code in (401,403,429):
                        # Respect primary/secondary limits; no host/IP/identity
                        # rotation or anonymous fallback on an auth/rate error.
                        stop.set()
                        return {"sha":f["sha"],"start":start,"bytes":path.stat().st_size if path.exists() else 0,"passed":False,"errors":errors,"stopped_on_auth_or_rate_limit":True}
                except (OSError,AssertionError) as error:
                    errors.append({"kind":type(error).__name__,"attempt":retry+1})
                else:
                    assert path.stat().st_size==length
                    return {"sha":f["sha"],"start":start,"bytes":length,"passed":True,"errors":errors}
                time.sleep(min(8,2**retry))
            return {"sha":f["sha"],"start":start,"bytes":path.stat().st_size if path.exists() else 0,"passed":False,"errors":errors}

        results=[]
        completed={f["sha"]:0 for f in files}
        imported=[]
        with ThreadPoolExecutor(max_workers=workers) as pool:
            futures=[pool.submit(transfer,j) for j in jobs]
            for future in as_completed(futures):
                r=future.result()
                results.append(r)
                save(evidence/f"{r['sha']}-{r['start']}.json",r)
                if r["passed"]:
                    completed[r["sha"]]+=1
                    if completed[r["sha"]]==len(chunks[r["sha"]]):
                        f=self.by_sha[r["sha"]]
                        data=b"".join(path.read_bytes() for path in chunks[r["sha"]])
                        self.import_blob(data,f)
                        imported.append({"path":f["path"],"sha":f["sha"],"bytes":len(data)})
                        save(evidence/"verified-objects.json",imported)
                progress={"chunks_completed":len(results),"chunks_total":len(jobs),"chunks_successful":sum(x["passed"] for x in results),
                          "received_bytes":sum(x["bytes"] for x in results),"verified_objects":len(imported),"objects_total":len(files)}
                save(self.evidence/"api-transfer-progress.json",progress)
                print(json.dumps(progress),flush=True)
        auth=None
        save(evidence/"results.json",results)
        return all(r["passed"] for r in results)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--checkout", type=Path, required=True)
    p.add_argument("--manifest", type=Path, required=True)
    p.add_argument("--evidence", type=Path, required=True)
    p.add_argument("--recover-zip", type=Path)
    p.add_argument("--fetch", action="store_true")
    p.add_argument("--workers", type=int, default=16)
    p.add_argument("--materialize", action="store_true")
    p.add_argument("--source-only", action="store_true")
    p.add_argument("--api", action="store_true")
    args = p.parse_args()
    d = Download(args.checkout, args.manifest, args.evidence)
    if args.recover_zip:
        recovery = d.recover_zip(args.recover_zip)
        save(d.evidence/"zip-prefix-recovery.json", recovery)
        print(json.dumps(recovery), flush=True)
    assert not(args.fetch and args.api)
    status = d.fetch_api(args.workers) if args.api else d.fetch_missing(args.workers) if args.fetch else True
    summary=d.summary()
    print(json.dumps(summary), flush=True)
    if (args.fetch or args.api) and (not status or summary["missing_files"]):
        raise SystemExit(1)
    if args.materialize:
        d.materialize()
    if args.source_only:
        d.materialize_sources()


if __name__ == "__main__":
    main()
