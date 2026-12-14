import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import Mock, patch

from playthrough_shutdown import GRACE_SECONDS, TASK
from v09_shutdown import supervise


RUNNER = """
import json, os, sys
from pathlib import Path

mode = sys.argv[1]
if mode != "missing":
    receipt = Path(os.environ["VELOREN_PLAYTHROUGH_FINAL_AUDIT"])
    audit = dict(
        task="V09" if mode == "other_task" else "VELOREN_PLAYTHROUGH",
        run_id=os.environ["VELOREN_PLAYTHROUGH_RUN_ID"],
        stage="play" if mode == "partial" else "final",
        passed=True,
    )
    pending = receipt.with_suffix(".tmp")
    pending.write_text(json.dumps(audit), encoding="utf-8")
    pending.replace(receipt)
sys.exit(2 if mode == "crash" else 0)
"""


class PlaythroughShutdownTests(unittest.TestCase):
    def test_requires_playthrough_audit_and_successful_exit(self):
        with tempfile.TemporaryDirectory() as tmp:
            for mode in ("missing", "other_task", "partial", "crash"):
                with self.subTest(mode=mode):
                    dispatch = Mock()
                    folder = Path(tmp) / mode
                    result = supervise(folder, [sys.executable, "-c", RUNNER, mode], True,
                                       GRACE_SECONDS, dispatch, task=TASK)
                    self.assertEqual(result, 1)
                    dispatch.assert_not_called()

    def test_dispatch_waits_for_600_monotonic_seconds(self):
        elapsed = 0

        def sleep(seconds):
            nonlocal elapsed
            elapsed += seconds

        def dispatch():
            self.assertEqual(elapsed, 600)

        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp) / "run"
            request = Mock(side_effect=dispatch)
            with patch("v09_shutdown.time.monotonic", side_effect=lambda: elapsed), \
                    patch("v09_shutdown.time.sleep", side_effect=sleep):
                result = supervise(folder, [sys.executable, "-c", RUNNER, "passed"], True,
                                   GRACE_SECONDS, request, task=TASK)
            self.assertEqual(result, 0)
            request.assert_called_once_with()

    def test_cli_uses_600_seconds_and_supports_cancellation(self):
        script = Path(__file__).with_name("playthrough_shutdown.py")
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp) / "run"
            status = folder / "status.json"
            command = [sys.executable, "-B", str(script), "run", "--run-dir", str(folder),
                       "--", sys.executable, "-c", RUNNER, "passed"]
            with subprocess.Popen(command) as proc:
                try:
                    deadline = time.monotonic() + 10
                    while time.monotonic() < deadline and proc.poll() is None:
                        if status.exists() and json.loads(status.read_text(encoding="utf-8"))["phase"] == "countdown":
                            break
                        time.sleep(0.05)
                    state = json.loads(status.read_text(encoding="utf-8"))
                    self.assertEqual(state["phase"], "countdown")
                    self.assertEqual(state["grace_seconds"], 600)
                    self.assertIs(state["armed"], False)
                    subprocess.run([sys.executable, "-B", str(script), "cancel", "--run-dir", str(folder)],
                                   check=True, timeout=10)
                    self.assertEqual(proc.wait(timeout=10), 0)
                finally:
                    if proc.poll() is None:
                        proc.kill()
            self.assertEqual(json.loads(status.read_text(encoding="utf-8"))["phase"], "cancelled")
