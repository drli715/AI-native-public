"""Local Minecraft control client. Publish immutable requests and read their independent receipts."""
import argparse
import json
import os
import tempfile
import time
import uuid
from pathlib import Path


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8"))


class Client:
    def __init__(self, game_dir, session):
        session = str(uuid.UUID(session))
        root = Path(game_dir) / "native-agent"
        self.session = session
        self.directory = root / "control" / session
        self.events = root / "observations" / (session + ".jsonl")
        self._offset = 0
        self._state = {}
        self._progress = None

    def context(self):
        """Return the last complete client baseline and current target/UI from that generation."""
        state = self._state
        with self.events.open("rb") as stream:
            stream.seek(self._offset)
            for raw in stream:
                if not raw.endswith(b"\n"):
                    break
                e = json.loads(raw)
                if e["session"] != self.session or e["v"] != 1:
                    raise ValueError("unexpected observation envelope")
                self._offset += len(raw)
                kind, payload = e["type"], e["data"]
                if e["source"] == "server":
                    if kind in ("gap","baseline") or (kind == "unavailable" and "target_ref" not in payload):
                        self._progress = None
                    if kind == "progress":
                        self._progress = payload
                    continue
                if kind in ("baseline", "gap", "unavailable"):
                    state.clear()
                if kind == "baseline":
                    state.update(binding=payload.get("binding"), dim=e["dim"], control=payload.get("control",False))
                elif kind in ("target", "screen") and "binding" in state:
                    state[kind + "_ref"] = e["seq"]
                    state[kind] = payload
        return {**state, "progress": self._progress}

    def next_seq(self):
        # Files are contiguous and never removed inside a live session.
        lo, hi = 0, 1
        while (self.directory / f"{hi}.request.json").exists():
            lo, hi = hi, hi * 2
        while hi > lo + 1:
            mid = (hi + lo) // 2
            if (self.directory / f"{mid}.request.json").exists():
                lo = mid
            else:
                hi = mid
        if lo and not (self.directory / f"{lo}.receipt.json").exists():
            raise RuntimeError(f"request {lo} still outstanding")
        return hi

    def submit(self, op, args=None, *, binding, expect=None, timeout=5, seq=None):
        if not 0 < timeout <= 30:
            raise ValueError("timeout must be in (0, 30] seconds")
        if (self.directory / "closed.json").exists() or not (self.directory / "ready.json").exists():
            raise RuntimeError("session is not active")
        next_seq = self.next_seq()
        if seq is not None and seq != next_seq:
            raise ValueError(f"next sequence is {next_seq}, use receipt to resolve an existing command")
        seq = next_seq
        request = dict(v=1, session=self.session, seq=seq, binding=binding,
                       expires_ms=int((time.time()+timeout)*1000), op=op, args=args or {})
        if expect is not None:
            request["expect"] = expect
        payload = json.dumps(request, allow_nan=False, separators=(",", ":")).encode()
        if len(payload)>8192:
            raise ValueError("request exceeds 8192 bytes")
        name = None
        try:
            with tempfile.NamedTemporaryFile(dir=self.directory, prefix=".request-", delete=False) as tmp:
                name = tmp.name
                tmp.write(payload)
            # Atomic create-only publication on NTFS/POSIX. Concurrent callers cannot replace each other.
            os.link(name, self.directory / f"{seq}.request.json")
        finally:
            if name is not None:
                Path(name).unlink(missing_ok=True)
        return seq

    def receipt(self, seq, timeout=10):
        if seq < 1:
            raise ValueError("invalid sequence")
        path = self.directory / f"{seq}.receipt.json"
        until = time.monotonic()+timeout
        while not path.is_file():
            if (self.directory / "closed.json").exists() or time.monotonic() >= until:
                if path.is_file():
                    break
                raise TimeoutError(f"no receipt for {self.session}/{seq}; outcome unknown")
            time.sleep(.02)
        result = read_json(path)
        if (result["v"], result["session"], result["seq"]) != (1,self.session,seq):
            raise ValueError("receipt identity mismatch")
        return result

    def cancel(self, seq):
        if seq < 1 or not (self.directory / f"{seq}.request.json").exists():
            raise ValueError("request not found")
        (self.directory / f"{seq}.cancel").touch()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game_dir", type=Path)
    parser.add_argument("session")
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("context")
    send = sub.add_parser("send")
    send.add_argument("op")
    send.add_argument("--args", type=json.loads, default={})
    send.add_argument("--expect", type=json.loads)
    send.add_argument("--binding", type=int)
    send.add_argument("--timeout", type=float, default=5)
    for cmd in ("receipt","cancel"):
        sub.add_parser(cmd).add_argument("seq",type=int)
    a = parser.parse_args()
    client = Client(a.game_dir, a.session)
    if a.command == "context":
        result = client.context()
    elif a.command == "send":
        state = client.context()
        if a.op in ("attack","interact","mine","use"):
            a.args.setdefault("target_ref",state["target_ref"])
        if a.op == "click":
            a.args.setdefault("screen_ref",state["screen_ref"])
            a.args.setdefault("sync_id",state["screen"]["sync_id"])
        seq = client.submit(a.op,a.args,expect=a.expect,binding=a.binding if a.binding is not None else state["binding"],timeout=a.timeout)
        print(f"submitted {client.session}/{seq}",flush=True)
        result = client.receipt(seq,a.timeout+2)
    elif a.command == "cancel":
        client.cancel(a.seq)
        result = client.receipt(a.seq)
    else:
        result = client.receipt(a.seq)
    print(json.dumps(result,ensure_ascii=False,indent=2))
