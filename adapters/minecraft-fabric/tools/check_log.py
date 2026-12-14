"""Read complete JSONL records and summarize one controlled log-gathering trial."""

import argparse
import json
from pathlib import Path


def verified_events(lines):
    session = None
    last_seq = {}
    for raw in lines:
        if not raw.endswith(b"\n"):
            break  # A live writer may still be appending the last record.
        event = json.loads(raw.decode("utf-8"))
        source, seq, dim = event["source"], event["seq"], event["dim"]
        kind, data = event["type"], event["data"]
        if session is None:
            session = event["session"]
        if event["v"] != 1 or event["session"] != session or source not in ("client", "server"):
            raise ValueError("unexpected protocol, session or source")
        expected = last_seq.get(source, 0) + 1
        if kind == "gap":
            if data["from"] != expected or data["to"] != seq - 1 or seq <= expected:
                raise ValueError("invalid loss interval")
        elif seq != expected:
            raise ValueError(f"unreported sequence gap at {source} {seq}")
        last_seq[source] = seq
        yield event


def examine(lines, item="minecraft:oak_log"):
    session = None
    targets, blocks, pending = {}, {}, {}
    removals, increases = [], []
    total = None
    gaps = 0
    for event in verified_events(lines):
        session = event["session"]
        source, seq, dim = event["source"], event["seq"], event["dim"]
        kind, data = event["type"], event["data"]
        gaps += kind == "gap"
        if kind in ("gap", "baseline") or (kind == "unavailable" and "target_ref" not in data):
            blocks.clear()
            pending.clear()
            total = None if source == "server" or kind == "gap" else total
            if source == "client":
                targets.clear()
        elif source == "client" and kind == "target" and data.get("id") == item and data["kind"] == "block":
            targets[seq] = (dim, tuple(data["pos"]))
        elif source == "server" and kind in ("block", "unavailable"):
            ref = data["target_ref"]
            key = (dim, tuple(data["pos"]))
            if targets.get(ref) != key:
                continue
            tick = event["server_tick"]
            if blocks.get(ref) == item and data.get("id") == "minecraft:air":
                # Several aim samples can refer to different faces of the same block.
                change = (key, tick)
                if change not in pending:
                    observation = dict(dim=dim, pos=list(key[1]), target_ref=ref, server_tick=tick)
                    removals.append(observation)
                    pending[change] = observation
            blocks[ref] = data.get("id")
        elif source == "server" and kind == "inventory":
            new_total = sum(s["count"] for s in data["slots"] if s["id"] == item)
            tick = event["server_tick"]
            if total is not None and new_total > total and pending:
                refs = [change["target_ref"] for change in pending.values() if change["server_tick"] < tick]
                if refs:
                    increases.append(dict(server_tick=tick, before=total, after=new_total, preceding_targets=refs))
                pending.clear()
            total = new_total
    return dict(session=session, item=item, gaps=gaps, removals=removals, later_increases=increases)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file", type=Path)
    parser.add_argument("--item", default="minecraft:oak_log")
    args = parser.parse_args()
    with args.file.open("rb") as stream:
        result = examine(stream, args.item)
    print(json.dumps(result, ensure_ascii=False, indent=2))
