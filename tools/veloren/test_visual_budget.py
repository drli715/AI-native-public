import json
import hashlib
from pathlib import Path
import tempfile
import unittest
from visual_budget import reserve,settle_completed,claim_dataset


class BudgetTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(__file__).resolve().parents[2] / "runs/veloren/V07"
        self.root.mkdir(parents=True, exist_ok=True)

    def test_unlimited_requires_bound_task_and_host_authorization(self):
        root = self.root
        with tempfile.TemporaryDirectory(prefix="budget-authorized-",dir=root) as folder:
            path=Path(folder)/"budget.json";reserve(path,"original",1024)
            data=json.loads(path.read_text());data.update({"max_requests":None,"max_micro_cny":None,
                "authorization_file":"authorization.json","authorization_sha256":"missing"})
            path.write_text(json.dumps(data))
            with self.assertRaises(FileNotFoundError):reserve(path,"unauthorized",1)
            authorization={"schema":"veloren-v07-user-authorization-v1","task":"V07",
                "destination":"maas.qianwenaiapi.com","unlimited":True,"max_requests":None,"max_micro_cny":None}
            auth=Path(folder)/"authorization.json";auth.write_text(json.dumps(authorization))
            data["authorization_sha256"]=hashlib.sha256(auth.read_bytes()).hexdigest();path.write_text(json.dumps(data))
            reserve(path,"new",200)
            self.assertEqual(json.loads(path.read_text())["requests_allocated"],1224)
            authorization["destination"]="unapproved.invalid";auth.write_text(json.dumps(authorization))
            with self.assertRaises(AssertionError):reserve(path,"tampered",1)

    def test_advance_dataset_reservation_cannot_be_reused(self):
        root = self.root
        with tempfile.TemporaryDirectory(prefix="budget-dataset-",dir=root) as folder:
            path=Path(folder)/"budget.json";manifest=Path(folder)/"samples.json"
            reserve(path,"heldout",200)
            claim_dataset(path,"heldout",200,manifest)
            self.assertEqual(json.loads(path.read_text())["requests_allocated"],200)
            with self.assertRaises(AssertionError):
                claim_dataset(path,"heldout",200,Path(folder)/"other.json")

    def test_settlement_retains_attempts_and_unknown_processes(self):
        root = self.root
        with tempfile.TemporaryDirectory(prefix="budget-settle-",dir=root) as folder:
            path=Path(folder)/"budget.json"
            case=Path(folder)/"case";log=case/"visual/model.jsonl"
            log.parent.mkdir(parents=True)
            log.write_text(json.dumps({"final_budget":{"requests":3,"reserved_micro_cny":72000}}))
            reserve(path,"completed",16)
            reserve(path,"unknown",16)
            self.assertIsNone(settle_completed(path,"unknown",case,2))
            change=settle_completed(path,"completed",case,0)
            self.assertEqual(change["released_never_submitted"],13)
            self.assertEqual(json.loads(path.read_text())["requests_allocated"],19)
            self.assertEqual(json.loads(path.read_text())["allocations"]["unknown"]["requests"],16)
            with self.assertRaises(AssertionError):
                settle_completed(path,"completed",case,0)

    def test_aggregate_limit_and_duplicate_identity_survive_reopen(self):
        root = self.root

        with tempfile.TemporaryDirectory(prefix="budget-contract-",dir=root) as folder:
            path=Path(folder)/"budget.json"
            reserve(path,"development",40)
            reserve(path,"evaluation",200)
            for case in range(24):
                reserve(path,f"visual-case-{case}",16)
            self.assertEqual(json.loads(path.read_text())["requests_allocated"],624)
            with self.assertRaises(ValueError):
                reserve(path,"evaluation",1)
            reserve(path,"remaining",400)
            with self.assertRaises(ValueError):
                reserve(path,"over-budget",1)
            self.assertEqual(json.loads(path.read_text())["requests_allocated"],1024)

    def test_interrupted_or_concurrent_lock_is_not_bypassed(self):
        root = self.root
        with tempfile.TemporaryDirectory(prefix="budget-lock-",dir=root) as folder:
            path=Path(folder)/"budget.json"
            path.with_suffix(".allocation-lock").write_bytes(b"")
            with self.assertRaises(FileExistsError):
                reserve(path,"one",1)
            self.assertFalse(path.exists())
            self.assertTrue(path.with_suffix(".allocation-lock").exists())


if __name__=="__main__":
    unittest.main()
