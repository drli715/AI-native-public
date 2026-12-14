import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from playthrough_workflow import ARCHITECTURE_CHECKS, TASK, verify_completion


class WorkflowTests(unittest.TestCase):
    def test_uses_complete_run_and_exact_remote_commit(self):
        run_id = "this-round"
        branch = "work/veloren-playthrough"
        commit = "1" * 40
        audit = {"task": TASK, "stage": "final", "run_id": run_id, "passed": True,
                 "checks": dict.fromkeys(ARCHITECTURE_CHECKS, True)}
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            for name, record in (
                ("publication.json", {"run_id": run_id, "commit": commit}),
                ("architecture-audit.json", audit),
                ("token-usage.json", {"complete": True, "totals": {"total_tokens": 42}}),
            ):
                (folder / name).write_text(json.dumps(record), encoding="utf-8")

            ref = f"refs/heads/{branch}"
            with patch("playthrough_workflow.git", side_effect=["", f"{commit}\t{ref}"]):
                self.assertEqual(verify_completion(folder, run_id, folder, branch), commit)
            with patch("playthrough_workflow.git", side_effect=["", f"{'2' * 40}\t{ref}"]):
                with self.assertRaisesRegex(ValueError, "remote branch"):
                    verify_completion(folder, run_id, folder, branch)
            with self.assertRaisesRegex(ValueError, "another run"):
                verify_completion(folder, "different-run", folder, branch)

            audit["checks"]["player_boss_kill"] = False
            (folder / "architecture-audit.json").write_text(json.dumps(audit), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "independent architecture audit"):
                verify_completion(folder, run_id, folder, branch)
