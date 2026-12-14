"""Summarize native observations from one MC AI Gamer session, independently of the task engine."""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import sys
from zipfile import ZipFile

sys.path.append(str(Path(__file__).resolve().parents[1]/"tools"))
from check_log import verified_events
from check_victory import verdict


def audit(directory, observation, pack):
    with ZipFile(pack) as archive:
        index = json.loads(archive.read("modrinth.index.json"))
        hashes = json.loads(archive.read("overrides/mc-ai-gamer/mods.sha256.json"))
    installed = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in (directory/"mods").glob("*.jar")}
    expected = {Path(name).name: digest for name, digest in hashes.items()}
    initial_inventory = None
    initial_progress = None
    dimensions = []
    milestones = {}
    last_inventory = Counter()
    records = gaps = deaths = 0
    dead = False
    with observation.open("rb") as f:
        for event in verified_events(f):
            records += 1
            gaps += event["type"] == "gap"
            if event["source"] != "server":
                continue
            data, kind, tick = event["data"], event["type"], event["server_tick"]
            if kind == "baseline" and event["dim"] not in dimensions:
                dimensions.append(event["dim"])
            elif kind == "progress" and initial_progress is None:
                initial_progress = data
            elif kind == "player":
                # The End credits remove the old player entity while its health is still positive.
                is_dead = not data["alive"] and data["health"] <= 0
                if is_dead and not dead:
                    deaths += 1
                dead = is_dead
            elif kind == "inventory":
                if initial_inventory is None:
                    initial_inventory = data["slots"]
                last_inventory.clear()
                for slot in data["slots"]:
                    item = slot["id"]
                    last_inventory[item] += slot["count"]
                    if item in {"minecraft:stone_pickaxe","minecraft:iron_pickaxe","minecraft:diamond_pickaxe",
                                "minecraft:blaze_rod","minecraft:ender_pearl","minecraft:ender_eye"}:
                        milestones.setdefault(item,tick)
    with observation.open("rb") as f:
        win = verdict(f)
    result = {"version":index["versionId"], "session":win["session"], "release_mods_match":installed==expected,
              "empty_first_inventory":initial_inventory==[], "initially_incomplete":bool(initial_progress and
                  initial_progress["available"] and not initial_progress["victory"]),
              "dimensions":dimensions,"first_item_ticks":milestones,"deaths":deaths,"records":records,"gaps":gaps,
              "latest_inventory":dict(last_inventory),"victory":win}
    result["observed_complete_route"] = bool(result["release_mods_match"] and result["empty_first_inventory"]
        and result["initially_incomplete"] and set(dimensions)=={"minecraft:overworld","minecraft:the_nether","minecraft:the_end"} and win["state"]=="victory"
        and win["victory_transition_tick"] is not None and win["credits_return_tick"] is not None)
    return result


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("instance",type=Path)
    p.add_argument("observation",type=Path)
    p.add_argument("pack",type=Path)
    p.add_argument("--require-complete",action="store_true")
    args=p.parse_args()
    out=audit(args.instance,args.observation,args.pack)
    print(json.dumps(out,indent=2))
    sys.exit(0 if not args.require_complete or out["observed_complete_route"] else 1)
