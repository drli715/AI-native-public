"""Check server oracles and the separately produced v1 observation stream for one fixture run."""
import argparse
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from check_log import examine

CASES = {
    "craft_planks", "craft_eye", "equip", "throw_eye", "smelt_iron", "place", "eat",
    "melee", "bow", "light_nether", "enter_nether", "open_end", "enter_end",
    "crystal", "dragon_reach", "dragon_crosshair", "dragon_hit", "dragon_victory", "credits_return",
}


def read_log(directory):
    path = directory / "stdout.txt"
    if not path.exists():
        path = directory / "logs/latest.log"
    return path.read_text("utf-8", errors="replace")


def boundaries(directory, mode):
    log = read_log(directory)
    files = list((directory / "native-agent" / "observations").glob("*.jsonl"))
    if mode == "io":
        return {"checks": {
            "one_writer_error": log.count("Observation writer stopped") == 1,
            "one_local_hud_warning": log.count("[CHAT] Native Observation") == 1,
            "game_continued": "FUNCTIONAL server_after_io_error true" in log and "Stopping!" in log,
            "no_output": not files and (directory / "native-agent").is_file(),
        }}
    ids = re.findall(r"Observation ([0-9a-f-]+) closed\.", log)
    checks = {"two_closed_sessions": len(set(ids)) == len(files) == len(ids) == 2,
              "exercised_guard": all(f"FUNCTIONAL {name} true" in log for name in
                                     ("published_flag", "published_inventory", "private_again"))}
    if not checks["two_closed_sessions"]:
        return {"checks": checks}
    rows = []
    for session in ids:
        path = directory / "native-agent" / "observations" / (session + ".jsonl")
        with path.open("rb") as stream:
            if examine(stream)["gaps"]:
                raise ValueError("unexpected gap")
        block = path.read_bytes()
        if not block.endswith(b"\n"):
            raise ValueError("uncommitted final line")
        rows.append([json.loads(b.decode("utf-8")) for b in block.splitlines()])
    checks.update({
        "new_player_and_client_baselines": all(
            {e["source"] for e in session if e["type"] == "baseline"} == {"client", "server"} for session in rows),
        "chat_screen": any(e["type"] == "screen" and e["data"]["kind"] == "chat" for e in rows[0]),
        "apple_visible": any(e["type"] == "inventory" and any(s["id"] == "minecraft:apple" for s in e["data"]["slots"]) for e in rows[0]),
        "out_of_reach": any(e["type"] == "unavailable" and e["data"]["reason"] == "out_of_reach" for e in rows[0]),
        "no_sentinels": all(word not in json.dumps(rows) for word in
                            ("fixture-private-item-sentinel", "fixture-private-chat-sentinel", "minecraft:nether_star")),
    })
    return {"sessions": ids, "checks": checks}


def inspect(directory):
    output = read_log(directory)
    results = re.findall(r"FUNCTIONAL (\w+) (true|false)\b", output)
    if len(results) != len(set(name for name, _ in results)):
        raise ValueError("duplicate server oracle")
    native = {key: value == "true" for key, value in results}
    files = list((directory / "native-agent" / "observations").glob("*.jsonl"))
    if len(files) != 1:
        raise ValueError(f"expected one world session, found {len(files)}")
    path, = files
    if f"Observation {path.stem} closed." not in output:
        raise ValueError("missing writer close")
    with path.open("rb") as stream:
        result = examine(stream)
    if result["gaps"] or result["session"] != path.stem:
        raise ValueError("incomplete fixture stream")
    raw = path.read_bytes()
    if not raw.endswith(b"\n"):
        raise ValueError("incomplete final line")
    rows = [json.loads(line.decode("utf-8")) for line in raw.splitlines()]
    aims = {}
    for event in rows:
        data = event["data"]
        if event["source"] == "client" and event["type"] == "target":
            aims[event["seq"]] = (event["dim"], data)
        if "target_ref" in data:
            dim, aim = aims[data["target_ref"]]
            if dim != event["dim"] or aim["kind"] != "block" or aim["pos"] != data["pos"]:
                raise ValueError("dangling or mismatched target reference")
    def data(kind):
        return [e["data"] for e in rows if e["type"] == kind]
    inventories = [d["slots"] for d in data("inventory")]
    def count(slots, item, area=None):
        return sum(s["count"] for s in slots if s["id"] == "minecraft:" + item and
                   (area is None or s["area"] == area))
    furnaces = [d for d in data("screen") if d["kind"] == "minecraft:furnace"]
    def furnace_slot(snap, slot, item):
        return any(s["slot"] == slot and s["area"] == "container" and
                   s.get("item", {}).get("id") == "minecraft:" + item for s in snap["slots"])
    hunger = [d["hunger"] for d in data("player")]
    dimensions = [e["dim"] for e in rows if e["source"] == "server" and e["type"] == "baseline"]
    # Check only fields that the production mod actually exports. E.g. player health cannot prove mob damage.
    observations = {
        "four_planks": any(count(s, "oak_planks") == 4 and not count(s, "oak_log") for s in inventories),
        "crafted_eye_in_inventory": any(count(s, "ender_eye") == 1 for s in inventories),
        "armor_and_offhand": any(count(s, "iron_chestplate", "armor") and count(s, "shield", "offhand") for s in inventories),
        "furnace_input_and_fuel": any(furnace_slot(s, 0, "raw_iron") and furnace_slot(s, 1, "coal") for s in furnaces),
        "furnace_output": any(furnace_slot(s, 2, "iron_ingot") for s in furnaces),
        "iron_in_inventory": any(count(s, "iron_ingot") == 1 for s in inventories),
        "placed_dirt": any(s["pos"] == [0, 281, 2] and s["id"] == "minecraft:dirt" for s in data("block")),
        "hunger_increase": 8 in hunger and any(n >= 15 for n in hunger[hunger.index(8)+1:]),
        "cow_in_crosshair": any(d.get("kind") == "entity" and d.get("id") == "minecraft:cow" for d in data("target")),
        "nether_baseline": "minecraft:the_nether" in dimensions,
        "end_baseline": "minecraft:the_end" in dimensions,
        "overworld_after_end": "minecraft:the_end" in dimensions and "minecraft:overworld" in dimensions[dimensions.index("minecraft:the_end")+1:],
    }
    return {"session": path.stem, "records": len(rows), "gaps": result["gaps"],
            "native": native, "missing_oracles": sorted(CASES - native.keys()), "observations": observations}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--mode", choices=("game", "io", "filter"), default="game")
    args = parser.parse_args()
    if args.mode != "game":
        result = boundaries(args.directory, args.mode)
        print(json.dumps(result, indent=2))
        sys.exit(0 if all(result["checks"].values()) else 1)
    result = inspect(args.directory)
    print(json.dumps(result, indent=2))
    sys.exit(0 if not result["missing_oracles"] and all(result["native"].values()) and
             all(result["observations"].values()) else 1)
