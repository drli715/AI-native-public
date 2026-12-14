"""Fixed terminal fixture. Issue the final attack and close credits from an external process."""
import argparse
from pathlib import Path
from verify_control import Client, wait_for


def verify(game):
    if not (game/".observation-test-instance").is_file():
        raise ValueError("expected a disposable fixture")
    wait_for(lambda:"INTERFACE awaiting_public_attack" in (game/"stdout.txt").read_text("utf-8", errors="replace"),180)
    ready, = list((game/"native-agent/control").glob("*/ready.json"))
    client=Client(game,ready.parent.name)
    def snapshot():
        state=client.context()
        return state if state.get("target",{}).get("id")=="minecraft:ender_dragon" else None
    state=wait_for(snapshot)
    assert not state["progress"]["victory"]
    try:
        seq=client.submit("attack",{"target_ref":state["target_ref"]},binding=state["binding"],expect={"kind":"target_damage"})
        hit=client.receipt(seq)["result"]
        print("attack",hit,flush=True)
        assert hit["status"]=="confirmed" and hit["evidence"]["after"]["value"]==0
    finally:
        (game/".public-attack-done").touch()
    def credits():
        state=client.context()
        return state if state.get("screen",{}).get("kind")=="credits" else None
    state=wait_for(credits,35)
    assert state["progress"]["victory"] and not state["progress"]["credits_returned_this_session"]
    seq=client.submit("close_screen",binding=state["binding"])
    receipt=client.receipt(seq)["result"]
    print("close credits",receipt,flush=True)
    assert receipt["status"]=="applied"
    def returned():
        state=client.context()
        return state if (state.get("progress") or {}).get("credits_returned_this_session") else None
    state=wait_for(returned)
    seq=client.submit("progress",binding=state["binding"])
    result=client.receipt(seq)["result"]
    print("authoritative completion",result,flush=True)
    assert result["status"]=="observed" and result["evidence"]["dim"]=="minecraft:overworld"
    assert result["evidence"]["value"]["credits_returned_this_session"] and result["evidence"]["value"]["victory"]


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game_dir",type=Path)
    verify(parser.parse_args().game_dir)
