import io
import json
import tempfile
import unittest
import uuid
from pathlib import Path
from check_victory import verdict
from control import Client


def record(seq, kind, data):
    return (json.dumps(dict(v=1,session="demo",source="server",seq=seq,server_tick=seq,
                            dim="minecraft:overworld",type=kind,data=data))+"\n").encode()


def progress(seq, killed, world, returned=False):
    return record(seq,"progress",dict(available=True,player_killed_dragon=killed,
                  world_dragon_defeated=world,victory=killed and world,credits_returned_this_session=returned))


class VictoryTest(unittest.TestCase):
    def test_shared_world_or_player_alone(self):
        for snapshot in (progress(1,False,True),progress(1,True,False)):
            self.assertEqual(verdict(io.BytesIO(snapshot))["state"],"incomplete")

    def test_inherited_world(self):
        r=verdict(io.BytesIO(progress(1,True,True)))
        self.assertEqual(r["state"],"victory")
        self.assertIsNone(r["victory_transition_tick"])
        self.assertIsNone(r["credits_return_tick"])

    def test_new_victory_then_return(self):
        r=verdict(io.BytesIO(progress(1,False,False)+progress(2,True,True)+progress(3,True,True,True)))
        self.assertEqual((r["victory_transition_tick"],r["credits_return_tick"]),(2,3))

    def test_loss_invalidates_continuity(self):
        raw=progress(1,False,False)+record(4,"gap",{"from":2,"to":3})
        self.assertEqual(verdict(io.BytesIO(raw))["state"],"unknown")
        self.assertIsNone(verdict(io.BytesIO(raw+progress(5,True,True)))["victory_transition_tick"])

    def test_legacy_stream(self):
        self.assertEqual(verdict(io.BytesIO(record(1,"baseline",{})))["state"],"unknown")


class ControlClientTest(unittest.TestCase):
    def setUp(self):
        tmp=tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.client=Client(tmp.name,str(uuid.uuid4()))
        self.client.directory.mkdir(parents=True)
        (self.client.directory/"ready.json").write_text("{}")

    def test_restart_resolves_receipt_without_replay(self):
        c=self.client
        seq=c.submit("look",{"yaw":0,"pitch":0},binding=1)
        other=Client(c.directory.parents[2],c.session)
        with self.assertRaises(RuntimeError):
            other.submit("look",binding=1)
        receipt=dict(v=1,session=c.session,seq=seq,result={"status":"applied"})
        (c.directory/f"{seq}.receipt.json").write_text(json.dumps(receipt))
        self.assertEqual(other.receipt(seq),receipt)
        with self.assertRaises(ValueError):
            other.submit("look",binding=1,seq=seq)

    def test_closed_session(self):
        (self.client.directory/"closed.json").write_text("{}")
        with self.assertRaises(RuntimeError):
            self.client.submit("progress",binding=1)
        with self.assertRaises(TimeoutError):
            self.client.receipt(1,0)

    def test_incremental_context_ignores_partial_lines(self):
        c=self.client
        c.events.parent.mkdir()
        line=json.dumps(dict(v=1,session=c.session,source="client",dim="test",seq=1,type="baseline",
                             data={"binding":1,"control":True})).encode()
        c.events.write_bytes(line)
        self.assertNotIn("binding",c.context())
        with c.events.open("ab") as f: f.write(b"\n")
        self.assertEqual(c.context()["binding"],1)


if __name__=="__main__":
    unittest.main()
