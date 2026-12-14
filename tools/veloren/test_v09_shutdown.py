import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import Mock

from v09_shutdown import supervise


CHILD = """
import json, os, sys
from pathlib import Path
mode = sys.argv[1]
if mode != "missing":
    audit = dict(task="V09", stage="final", run_id=os.environ["V09_RUN_ID"], passed=True)
    if mode == "stale": audit["run_id"] = "old"
    if mode == "partial": audit["stage"] = "performance"
    if mode == "failed": audit["passed"] = False
    if mode == "string": audit["passed"] = "true"
    data = "{" if mode == "broken" else json.dumps(audit)
    Path(os.environ["V09_FINAL_AUDIT"]).write_text(data)
sys.exit(2 if mode == "crash" else 0)
"""


class ShutdownTests(unittest.TestCase):
    def test_audit_gate(self):
        with tempfile.TemporaryDirectory() as tmp:
            for mode in ("missing", "stale", "partial", "failed", "string", "broken", "crash", "ok"):
                with self.subTest(mode=mode):
                    dispatch = Mock()
                    folder = Path(tmp) / mode
                    rc = supervise(folder, [sys.executable, "-c", CHILD, mode], True, 0, dispatch)
                    self.assertEqual(rc == 0, mode == "ok")
                    self.assertEqual(dispatch.call_count, int(mode == "ok"))
                    with self.assertRaises(FileExistsError):
                        supervise(folder, ["unused"], True, 0, dispatch)

    def test_cli_dry_run_and_cancel(self):
        script = Path(__file__).with_name("v09_shutdown.py")
        with tempfile.TemporaryDirectory() as tmp:
            for cancel in (False, True):
                folder = Path(tmp) / str(cancel)
                args = [sys.executable, str(script), "run", "--run-dir", str(folder),
                        "--grace-seconds", "30" if cancel else "1",
                        "--", sys.executable, "-c", CHILD, "ok"]
                with subprocess.Popen(args) as proc:
                    try:
                        if cancel:
                            end = time.monotonic() + 10
                            while time.monotonic() < end and proc.poll() is None:
                                state = folder / "status.json"
                                if state.exists() and json.loads(state.read_text())["phase"] == "countdown":
                                    break
                                time.sleep(0.05)
                            subprocess.run([sys.executable, str(script), "cancel", "--run-dir", str(folder)], check=True)
                        self.assertEqual(proc.wait(timeout=10), 0)
                    finally:
                        if proc.poll() is None:
                            proc.kill()
                phase = json.loads((folder / "status.json").read_text())["phase"]
                self.assertEqual(phase, "cancelled" if cancel else "dry_run_complete")
