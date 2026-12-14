"""Counterexamples for the independent native receipt audit."""
import csv
import tempfile
import unittest
from pathlib import Path

import check_v09


class NativeReceipts(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.folder = Path(self.temp.name) / "faults"
        self.folder.mkdir()
        self.header = {"roles": list("abcdef"), "ids": list(range(1, 7)), "world": 100, "begin_ns": 1}
        self.limits = {"minimum_success_fraction_per_role_and_kind": .5, "minimum_batch_fraction": .9}
        self.rows = []
        for batch, dx, tick in [(1, 1, 10), (2, 0, 14)]:
            for i in range(6):
                values = [100, i, i+1, batch, tick, tick*100, dx, 0, ""]
                self.rows.append(["send", *values])
                self.rows.append(["duplicate_rejected", *values])
                if not i:
                    self.rows.extend([[k,*values] for k in ("world_rejected","session_rejected")])
                self.rows.append(["result", *values[:4], tick+3, (tick+3)*100, dx, 0, 1])

    def read_actions(self):
        with (self.folder / "actions.csv").open("w", newline="") as stream:
            writer = csv.writer(stream)
            writer.writerow("event world role uid id tick wall_ns dx dy result".split())
            writer.writerows(self.rows)
        return check_v09.actions(self.folder, 1, 4, self.header, self.limits)

    def test_complete_fault_inputs(self):
        records, ticks, report = self.read_actions()
        self.assertEqual((len(records), len(ticks), report["injected_rejections"]), (12, 4, 16))

    def test_duplicate_confirmation(self):
        self.rows.append(self.rows[-1])
        with self.assertRaisesRegex(ValueError, "duplicate confirmation"):
            self.read_actions()

    def test_foreign_uid(self):
        self.rows[0][3] = 2
        with self.assertRaisesRegex(ValueError, "Foreign role"):
            self.read_actions()

    def test_missing_fault(self):
        self.rows.pop(1)
        with self.assertRaisesRegex(ValueError, "fault rejection"):
            self.read_actions()

    def test_server_motion_required(self):
        records, ticks, _ = self.read_actions()
        for motion in (1, 0):
            with (self.folder / "authority.csv").open("w", newline="") as f:
                writer = csv.writer(f)
                writer.writerow(["test"])
                for tick in range(10, 18):
                    actors = [[uid, int(tick>=13)*motion, 0, 1, 1] for uid in self.header["ids"]]
                    writer.writerow([tick,tick*100,tick*100,6,*sum(actors, [])])
            if motion:
                check_v09.authority(self.folder, ticks, records, self.header, 1000, 1700)
            else:
                with self.assertRaisesRegex(ValueError, "effect disagrees"):
                    check_v09.authority(self.folder, ticks, records, self.header, 1000, 1700)


if __name__ == "__main__":
    unittest.main()
