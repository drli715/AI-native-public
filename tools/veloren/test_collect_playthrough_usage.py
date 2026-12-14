import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from collect_playthrough_usage import TOKEN_FIELDS, collect, utc_timestamp


def timestamp(seconds):
    return f"2026-11-24T04:00:{seconds:02d}Z"


def token_count(seconds, total):
    return {
        "timestamp": timestamp(seconds),
        "ordinal": seconds,
        "type": "event_msg",
        "payload": {
            "type": "token_count",
            "info": {"total_token_usage": dict.fromkeys(TOKEN_FIELDS, total)},
        },
    }


def rollout(folder, name, thread_id, parent, created, *events):
    metadata = {
        "timestamp": timestamp(created),
        "ordinal": 0,
        "type": "session_meta",
        "payload": {"id": thread_id, "parent_thread_id": parent, "timestamp": timestamp(created)},
    }
    data = "\n".join(json.dumps(record) for record in (metadata, *events))
    (folder / f"rollout-{name}.jsonl").write_text(data + "\n", encoding="utf-8")


class CollectPlaythroughUsageTests(unittest.TestCase):
    def test_aggregate_deltas_and_exclude_inactive_or_unrelated_sources(self):
        with TemporaryDirectory() as directory:
            folder = Path(directory)
            rollout(folder, "root", "root", None, 0, token_count(5, 10), token_count(15, 30), token_count(20, 30))
            rollout(folder, "reused", "agent", "root", 3, token_count(8, 4), token_count(17, 11))
            rollout(folder, "copy", "agent", "root", 3, token_count(8, 4), token_count(17, 11))
            rollout(folder, "grandchild", "grandchild", "agent", 12, token_count(16, 9), token_count(45, 99))
            rollout(folder, "inactive", "inactive", "root", 3, token_count(8, 4))
            rollout(folder, "unrelated", "private-other-thread", None, 13, token_count(16, 1000))
            report = collect(folder, "root", utc_timestamp(timestamp(10)), utc_timestamp(timestamp(30)))
        self.assertTrue(report["complete"])
        self.assertEqual(report["totals"], dict.fromkeys(TOKEN_FIELDS, 36))
        self.assertEqual(report["coverage"]["counted_sources"], 3)
        self.assertEqual(report["coverage"]["inactive_descendants"], 1)
        self.assertNotIn("private-other-thread", json.dumps(report))

    def test_report_incomplete_for_unbounded_missing_or_reset_counters(self):
        with TemporaryDirectory() as directory:
            folder = Path(directory)
            rollout(folder, "root", "root", None, 0, token_count(10, 20))
            rollout(folder, "no-sample", "no-sample", "root", 14)
            rollout(folder, "reset", "reset", "root", 1, token_count(9, 30), token_count(15, 25))
            report = collect(folder, "root", utc_timestamp(timestamp(10)), utc_timestamp(timestamp(30)))
        self.assertFalse(report["complete"])
        self.assertEqual(report["totals"], dict.fromkeys(TOKEN_FIELDS, 0))
        self.assertEqual(report["coverage"]["missing_prior_sample"], 1)
        self.assertEqual(report["coverage"]["missing_current_sample"], 1)
        self.assertEqual(report["coverage"]["counter_resets_or_conflicts"], 1)
