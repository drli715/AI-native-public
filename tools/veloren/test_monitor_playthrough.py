import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from monitor_playthrough import snapshot, utc


NOW = 1_795_500_000
RUN_ID = "a" * 32


def record(path, data, modified=NOW):
    path.write_text(json.dumps(data), encoding="utf-8")
    os.utime(path, (modified, modified))


class MonitorPlaythroughTests(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.run = Path(directory.name)
        self.supervisor = self.run / "status.json"

    def status(self, phase, **extra):
        record(self.supervisor, {
            "task": "VELOREN_PLAYTHROUGH", "run_id": RUN_ID, "armed": True,
            "phase": phase, **extra,
        })

    def test_completion_requires_armed_countdown(self):
        record(self.run / "workflow.json", {"run_id": RUN_ID, "phase": "complete"})
        self.status("running")
        report = snapshot(self.run, None, 1800, None, 900, NOW)
        self.assertFalse(report["completed"])
        self.assertEqual(report["run_id"], RUN_ID)
        for phase in ("countdown", "requesting_shutdown", "shutdown_requested", "cancelled"):
            with self.subTest(phase=phase):
                self.status(phase, grace_seconds=600)
                self.assertTrue(snapshot(self.run, None, 1800, None, 900, NOW)["completed"])
        self.status("countdown", grace_seconds=599)
        self.assertFalse(snapshot(self.run, None, 1800, None, 900, NOW)["completed"])
        self.status("countdown", grace_seconds=600)
        record(self.run / "workflow.json", {"run_id": "b" * 32, "phase": "complete"})
        report = snapshot(self.run, None, 1800, None, 900, NOW)
        self.assertIsNone(report["run_id"])
        self.assertFalse(report["completed"])
        self.assertIn("workflow_identity_mismatch", {item["code"] for item in report["anomalies"]})

    def test_sanitizes_status_and_reports_failure_timeout_and_quota(self):
        self.status("running", reason="private-raw-log")
        quota = self.run / "quota.json"
        record(quota, {"state": "exhausted", "as_of": utc(NOW), "identity": "private-account"})
        record(self.run / "development-worker.json", {"stage": "build", "pid": 11})
        evidence = self.run / "evidence" / "iteration-001"
        evidence.mkdir(parents=True)
        record(evidence / "exit.json", {"run_id": RUN_ID, "returncode": 2})

        report = snapshot(self.run, 10, 10, quota, 60, NOW + 20, probe=lambda _pid: "exited")

        self.assertEqual(report["stage"], "build")
        self.assertEqual(report["native_iteration"], {"number": 1, "state": "failed", "exit_code": 2})
        self.assertFalse(report["completed"])
        self.assertEqual({item["code"] for item in report["anomalies"]}, {
            "supervisor_process_exited", "development_worker_exited", "native_iteration_failed",
            "progress_timeout", "quota_exhausted",
        })
        self.assertNotIn("private-", json.dumps(report))
