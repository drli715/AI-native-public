"""Drive only the public filesystem API in the isolated interface fixture."""
import argparse
import json
import os
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from control import Client


def wait_for(check, timeout=10):
    until = time.monotonic()+timeout
    while time.monotonic()<until:
        value = check()
        if value:
            return value
        time.sleep(.03)
    raise AssertionError(f"condition timed out: {check}")


def main(game):
    if not (game / ".observation-test-instance").is_file():
        raise ValueError("expected a disposable interface fixture")
    wait_for(lambda: "INTERFACE fixture_ready" in (game/"stdout.txt").read_text("utf-8",errors="replace"), 120)
    ready, = list((game/"native-agent/control").glob("*/ready.json"))
    client = Client(game, ready.parent.name)
    checks = []

    def send(op, args=None, expect=None, status=None, binding=None, timeout=4):
        ctx = client.context()
        args = dict(args or {})
        if op in ("mine","use","interact","attack"):
            args.setdefault("target_ref",ctx["target_ref"])
        if op == "click":
            args.setdefault("screen_ref",ctx["screen_ref"])
            args.setdefault("sync_id",ctx["screen"].get("sync_id",0))
        seq = client.submit(op,args,binding=binding or ctx["binding"],expect=expect,timeout=timeout)
        receipt = client.receipt(seq,timeout+3)["result"]
        print(seq,op,receipt,flush=True)
        wanted = status or ("confirmed" if expect else "applied")
        assert receipt["status"]==wanted, (op,receipt,wanted)
        if wanted == "confirmed":
            evidence=receipt["evidence"]
            assert evidence["before"]["server_tick"] < evidence["after"]["server_tick"]
        checks.append([seq,op,receipt["status"]])
        return receipt

    def target(name):
        return wait_for(lambda: client.context().get("target",{}).get("id")==f"minecraft:{name}")

    def select(slot):
        send("select",{"slot":slot},{"kind":"selected","slot":slot})

    try:
        target("oak_log")
        def raw_request(data, cancel=False):
            seq=client.next_seq()
            envelope=dict(v=1,session=client.session,seq=seq,binding=client.context()["binding"],
                          expires_ms=int(time.time()*1000)+4000,op="select",args={"slot":3})
            envelope.update(data)
            tmp=client.directory/".test-publish"
            tmp.write_text(json.dumps(envelope),encoding="utf-8")
            if cancel: (client.directory/f"{seq}.cancel").touch()
            os.link(tmp,client.directory/f"{seq}.request.json")
            tmp.unlink()
            return client.receipt(seq)["result"]
        assert raw_request({"session":"wrong"})["reason"]=="invalid_envelope"
        assert raw_request({"expires_ms":1})["reason"]=="deadline"
        assert raw_request({},cancel=True)["reason"]=="cancelled"
        progress=send("progress",status="observed")["evidence"]["value"]
        assert progress["available"] and not progress["victory"] and not progress["credits_returned_this_session"]
        assert send("look",{"yaw":0,"pitch":0},binding=999,status="rejected")["reason"]=="stale_binding"
        assert send("attack",{"target_ref":999999},status="rejected")["reason"]=="stale_target"
        assert send("unrecognized",status="rejected")["reason"]=="unknown_op"
        send("look",{"yaw":0,"pitch":0})
        send("mine",{"ticks":50},{"kind":"block_change","at":"hit"})
        target("stone")
        select(1)
        send("interact",expect={"kind":"block_change","at":"adjacent"})
        target("oak_planks")
        select(2)
        send("look",{"yaw":0,"pitch":-70})
        wait_for(lambda: client.context().get("target",{}).get("kind")=="miss")
        send("use",{"ticks":45},{"kind":"inventory_delta","item":"minecraft:cooked_beef","delta":-1})
        select(3)
        send("look",{"yaw":-90,"pitch":9})
        target("cow")
        send("attack",expect={"kind":"target_damage"})
        send("inventory")
        ctx=wait_for(lambda: (s:=client.context())["screen"].get("kind")=="inventory" and s)
        armor=next(s for s in ctx["screen"]["slots"] if s.get("item",{}).get("id")=="minecraft:iron_chestplate")
        args={"slot":armor["slot"],"button":0,"mode":"quick_move"}
        assert send("click",{**args,"screen_ref":999999},status="rejected")["reason"]=="stale_screen"
        send("click",args)
        wait_for(lambda: any(s["slot"]==6 and s.get("item",{}).get("id")=="minecraft:iron_chestplate"
                             for s in client.context()["screen"]["slots"]))
        send("close_screen")
        send("look",{"yaw":0,"pitch":0})
        send("move",{"keys":["left"],"ticks":8},{"kind":"moved","distance":.2})
        seq=client.submit("move",{"keys":["forward"],"ticks":180},binding=client.context()["binding"])
        time.sleep(.35)
        client.cancel(seq)
        cancelled=client.receipt(seq)["result"]
        assert cancelled["status"]=="unconfirmed" and cancelled["reason"]=="cancelled",cancelled
        assert client.receipt(seq)["result"]==cancelled
        def location():
            with client.events.open("rb") as stream:
                events=[json.loads(raw) for raw in stream if raw.endswith(b"\n")]
            return [e["data"] for e in events if e["type"]=="position"][-1]
        time.sleep(.7)
        pos=location()
        time.sleep(.5)
        assert abs(location()["z"]-pos["z"])<.02, "move continued after cancellation"
        try:
            client.submit("inventory",binding=client.context()["binding"],seq=seq)
        except ValueError:
            pass
        else:
            raise AssertionError("duplicate sequence published")
        missing=send("select",{"slot":0},{"kind":"inventory_delta","item":"minecraft:diamond","delta":1},
                     status="unconfirmed",timeout=1)
        assert missing["reason"]=="deadline" and missing["dispatched"]
        old=client.context()["binding"]
        kill=game/".probe-kill"
        kill.touch()
        def dead():
            with client.events.open("rb") as f:
                rows=[json.loads(raw) for raw in f if raw.endswith(b"\n")]
            return any(e["type"]=="player" and not e["data"]["alive"] for e in rows)
        wait_for(dead)
        kill.unlink()
        send("respawn")
        wait_for(lambda: client.context().get("binding",old)>old)
        assert send("select",{"slot":0},binding=old,status="rejected")["reason"]=="stale_binding"
        print("PUBLIC API VERIFIED",len(checks),"checked receipts, plus cancellation and replay",flush=True)
    finally:
        (game/".probe-finish").touch()


if __name__ == "__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game_dir",type=Path)
    main(parser.parse_args().game_dir)
