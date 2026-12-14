"""Read authoritative progress independently of the agent, its commands and their receipts."""
import argparse
import json
from pathlib import Path
from check_log import verified_events


def verdict(lines):
    session = None
    last = None
    known_incomplete = False
    victory_tick = None
    return_tick = None
    for e in verified_events(lines):
        session = e["session"]
        if e["source"] != "server":
            continue
        kind, data = e["type"], e["data"]
        if kind == "gap" or (kind == "unavailable" and "target_ref" not in data):
            last = None
            known_incomplete = False
        if kind == "baseline":
            last = None  # A baseline must re-emit the authoritative facts.
        if kind != "progress":
            continue
        required = ("available","player_killed_dragon","world_dragon_defeated","victory","credits_returned_this_session")
        if any(type(data.get(k)) is not bool for k in required):
            raise ValueError("invalid progress fields")
        won = data["available"] and data["player_killed_dragon"] and data["world_dragon_defeated"]
        if won != data["victory"]:
            raise ValueError("inconsistent victory evidence")
        if not data["available"]:
            last = None
            known_incomplete = False
            continue
        if won and known_incomplete and victory_tick is None:
            victory_tick = e["server_tick"]
        known_incomplete = not won
        if won and data["credits_returned_this_session"] and return_tick is None:
            return_tick = e["server_tick"]
        last = won
    state = "unknown" if last is None else "victory" if last else "incomplete"
    return dict(session=session, state=state, victory_transition_tick=victory_tick, credits_return_tick=return_tick)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("file", type=Path)
    p.add_argument("--require-return", action="store_true")
    p.add_argument("--require-new-victory", action="store_true")
    a = p.parse_args()
    with a.file.open("rb") as f:
        result = verdict(f)
    print(json.dumps(result, indent=2))
    raise SystemExit(0 if result["state"] == "victory" and (not a.require_new_victory or result["victory_transition_tick"] is not None) and
                     (not a.require_return or result["credits_return_tick"] is not None) else 1)
