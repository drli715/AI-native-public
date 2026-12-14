import json
import unittest

from check_log import examine


class GatheringTrial(unittest.TestCase):
    def setUp(self):
        self.lines = []
        self.seq = {"client": 0, "server": 0}
        self.pos = [12, 65, 9]
        self.oak = "minecraft:oak_log"
        self.emit("client", "target", {"kind": "block", "pos": self.pos, "id": self.oak})
        self.inventory(1)
        self.block(self.oak)

    def emit(self, source, kind, data, dim="minecraft:overworld"):
        self.seq[source] += 1
        seq = self.seq[source]
        event = {"v": 1, "session": "trial", "source": source, "seq": seq, "dim": dim,
                 f"{source}_tick": seq, "type": kind, "data": data}
        self.lines.append(json.dumps(event).encode() + b"\n")

    def inventory(self, count, index=0):
        self.emit("server", "inventory", {"slots": [{"area": "main", "index": index, "id": self.oak, "count": count}]})

    def block(self, item, ref=1, dim="minecraft:overworld"):
        self.emit("server", "block", {"target_ref": ref, "pos": self.pos, "id": item}, dim)

    def test_pickup_after_break(self):
        self.block("minecraft:air")
        self.inventory(2)
        report = examine(self.lines + [b'{"uncommitted":'])
        self.assertEqual([1], report["later_increases"][0]["preceding_targets"])
        self.assertGreater(report["later_increases"][0]["server_tick"], report["removals"][0]["server_tick"])

    def test_same_tick_does_not_prove_later_pickup(self):
        self.block("minecraft:air")
        self.inventory(2)
        event = json.loads(self.lines[-1])
        event["server_tick"] -= 1
        self.lines[-1] = json.dumps(event).encode() + b"\n"
        self.assertEqual([], examine(self.lines)["later_increases"])

    def test_slot_move_does_not_count(self):
        self.block("minecraft:air")
        self.inventory(1, index=9)
        self.assertEqual([], examine(self.lines)["later_increases"])

    def test_other_dimension_or_ref_does_not_match(self):
        self.block("minecraft:air", dim="minecraft:the_nether")
        self.block("minecraft:air", ref=2)
        self.inventory(2)
        self.assertEqual([], examine(self.lines)["removals"])

    def test_unavailable_block_breaks_continuity(self):
        self.emit("server", "unavailable", {"target_ref": 1, "pos": self.pos, "reason": "chunk_unloaded"})
        self.block("minecraft:air")
        self.assertEqual([], examine(self.lines)["removals"])

    def test_gap_breaks_chain(self):
        self.block("minecraft:air")
        self.seq["server"] += 2
        self.emit("server", "gap", {"from": 4, "to": 5})
        self.emit("server", "baseline", {"reason": "gap"})
        self.inventory(3)
        report = examine(self.lines)
        self.assertEqual(1, report["gaps"])
        self.assertEqual([], report["later_increases"])

    def test_silent_record_loss_is_rejected(self):
        self.seq["server"] += 1
        self.inventory(2)
        with self.assertRaisesRegex(ValueError, "unreported sequence gap"):
            examine(self.lines)


if __name__ == "__main__":
    unittest.main()
