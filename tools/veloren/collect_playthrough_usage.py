"""Summarize Codex token counters for one Veloren playthrough development round."""

import argparse
from collections import Counter, defaultdict
from datetime import datetime, timedelta, timezone
import json
import os
from pathlib import Path
import re
from tempfile import NamedTemporaryFile


TOKEN_FIELDS = (
    "input_tokens",
    "cached_input_tokens",
    "cache_write_input_tokens",
    "output_tokens",
    "reasoning_output_tokens",
    "total_tokens",
)
ENVELOPE = re.compile(
    rb'^\s*\{\s*"timestamp"\s*:\s*"[^"\\]+"\s*,\s*'
    rb'(?:"ordinal"\s*:\s*\d+\s*,\s*)?'
    rb'"type"\s*:\s*"(session_meta|event_msg)"\s*,\s*"payload"\s*:\s*\{\s*'
)
TOKEN_EVENT = re.compile(rb'"type"\s*:\s*"token_count"\s*,')


def utc_timestamp(value):
    parsed = datetime.fromisoformat(value.replace("Z", "+00:00"))
    if parsed.utcoffset() != timedelta(0):
        raise ValueError("Timestamp must specify UTC")
    return parsed


def iso_utc(value):
    return value.isoformat().replace("+00:00", "Z")


def discover(sessions_root):
    sessions = defaultdict(list)
    unrecognized = 0
    for path in sessions_root.rglob("rollout-*.jsonl"):
        try:
            with path.open("rb") as stream:
                header = stream.readline()
            envelope = ENVELOPE.match(header)
            if not envelope or envelope[1] != b"session_meta":
                raise ValueError("Expected session metadata")
            record = json.loads(header)
            metadata = record["payload"]
            thread_id = metadata["id"]
            if not isinstance(thread_id, str) or not thread_id:
                raise ValueError("Thread ID missing")
            parent = metadata.get("parent_thread_id")
            source = metadata.get("source")
            if parent is None and isinstance(source, dict):
                parent = source.get("subagent", {}).get("thread_spawn", {}).get("parent_thread_id")
            if parent is not None and not isinstance(parent, str):
                raise ValueError("Invalid parent thread ID")
            created = utc_timestamp(metadata.get("timestamp") or record["timestamp"])
        except (OSError, ValueError, TypeError, KeyError, AttributeError):
            unrecognized += 1
            continue
        sessions[thread_id].append((parent, created, path))
    return sessions, unrecognized


def token_snapshots(paths, start, as_of):
    baseline = None
    current = set()
    invalid = 0
    for path in paths:
        try:
            with path.open("rb") as stream:
                for line_number, line in enumerate(stream):
                    envelope = ENVELOPE.match(line)
                    if not envelope or envelope[1] != b"event_msg" or not TOKEN_EVENT.match(line, envelope.end()):
                        continue
                    timestamp = None
                    try:
                        record = json.loads(line)
                        timestamp = utc_timestamp(record["timestamp"])
                        if timestamp > as_of:
                            continue
                        info = record["payload"].get("info")
                        if info is None:
                            # Rate-limit updates can carry no token counters.
                            continue
                        usage = info["total_token_usage"]
                        values = tuple(usage[field] for field in TOKEN_FIELDS)
                        if any(type(value) is not int or value < 0 for value in values):
                            raise ValueError("Invalid cumulative token counts")
                        snapshot = (timestamp, record.get("ordinal", line_number), values)
                    except (ValueError, TypeError, KeyError, AttributeError):
                        if timestamp is None or timestamp >= start:
                            invalid += 1
                        continue
                    if timestamp < start:
                        if baseline is None or baseline < snapshot:
                            baseline = snapshot
                    else:
                        current.add(snapshot)
        except OSError:
            invalid += 1
    return baseline, sorted(current), invalid


def collect(sessions_root, root_thread_id, start, as_of):
    sessions, unrecognized = discover(sessions_root)
    children = defaultdict(set)
    for thread_id, records in sessions.items():
        for parent, _, _ in records:
            children[parent].add(thread_id)
    pending = [root_thread_id]
    seen = set()
    coverage = Counter()
    totals = Counter(dict.fromkeys(TOKEN_FIELDS, 0))
    latest_sample = None
    while pending:
        thread_id = pending.pop()
        if thread_id in seen:
            continue
        seen.add(thread_id)
        pending.extend(children[thread_id])
        records = sessions.get(thread_id)
        if not records:
            coverage["missing_root_session"] += 1
            continue
        created = min(created for _, created, _ in records)
        if created > as_of:
            if thread_id == root_thread_id:
                coverage["missing_current_sample"] += 1
            continue
        baseline, window, invalid = token_snapshots((path for _, _, path in records), start, as_of)
        if invalid:
            coverage["invalid_or_unreadable_samples"] += invalid
        if not window:
            if thread_id == root_thread_id or created >= start:
                coverage["missing_current_sample"] += 1
            else:
                coverage["inactive_descendants"] += 1
            continue
        if baseline is not None:
            first = baseline[2]
            coverage["prior_sample_baselines"] += 1
        elif created >= start:
            first = (0,) * len(TOKEN_FIELDS)
            coverage["new_session_baselines"] += 1
        else:
            coverage["missing_prior_sample"] += 1
            continue
        previous = first
        for _, _, values in window:
            if any(old > new for old, new in zip(previous, values)):
                coverage["counter_resets_or_conflicts"] += 1
                break
            previous = values
        else:
            totals.update({field: end - begin for field, begin, end in zip(TOKEN_FIELDS, first, previous)})
            coverage["counted_sources"] += 1
            sample_time = window[-1][0]
            if latest_sample is None or latest_sample < sample_time:
                latest_sample = sample_time

    issues = (
        "missing_root_session",
        "missing_current_sample",
        "missing_prior_sample",
        "invalid_or_unreadable_samples",
        "counter_resets_or_conflicts",
    )
    summary = {
        key: coverage[key]
        for key in (*issues, "counted_sources", "inactive_descendants", "prior_sample_baselines", "new_session_baselines")
    }
    summary["unrecognized_rollout_files"] = unrecognized
    return {
        "complete": not any(coverage[key] for key in issues),
        "started_at": iso_utc(start),
        "as_of": iso_utc(as_of),
        "latest_sample_at": iso_utc(latest_sample) if latest_sample is not None else None,
        "totals": dict(totals),
        "coverage": summary,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sessions-root", type=Path, required=True)
    parser.add_argument("--root-thread-id", default=os.environ.get("CODEX_THREAD_ID"))
    parser.add_argument("--start", required=True, help="UTC timestamp at the start of the round.")
    parser.add_argument("--as-of", help="UTC cutoff, defaulting to the current time.")
    parser.add_argument("--output", type=Path, help="Write the aggregate to a local JSON file.")
    args = parser.parse_args()
    if not args.root_thread_id:
        parser.error("Specify --root-thread-id or set CODEX_THREAD_ID")
    if not args.sessions_root.is_dir():
        parser.error("--sessions-root must be an existing directory")
    try:
        start = utc_timestamp(args.start)
        as_of = utc_timestamp(args.as_of) if args.as_of else datetime.now(timezone.utc)
    except ValueError as error:
        parser.error(str(error))
    if as_of < start:
        parser.error("--as-of must be at or after --start")
    report = collect(args.sessions_root, args.root_thread_id, start, as_of)
    if args.output:
        with NamedTemporaryFile(mode="w", encoding="utf-8", dir=args.output.parent, delete=False) as stream:
            temporary = Path(stream.name)
            json.dump(report, stream, indent=2)
            stream.write("\n")
        try:
            temporary.replace(args.output)
        except OSError:
            temporary.unlink()
            raise
    else:
        print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
