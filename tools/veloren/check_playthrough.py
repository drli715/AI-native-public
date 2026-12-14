"""Verify a fresh Veloren playthrough or a native checkpoint finish."""

import argparse
from collections import defaultdict
from contextlib import closing
from dataclasses import dataclass
import hashlib
import json
import math
from pathlib import Path
import re
import shutil
import sqlite3
import tempfile

from playthrough_shutdown import TASK
from playthrough_workflow import ARCHITECTURE_CHECKS
from run_playthrough import digest, world_digests
from v09_shutdown import write_json


TAG = "route-recovery"
STARTER = "common.items.weapons.bow.starter"
UPSTREAM = "cd75076cf157d47c97bdf21c5bd7012cc4959dfc"
MODULE_CLASS_SHA = "route_recovery_class_sha256"
COMBAT_PREPARATION = "native_boss_test_prepared"
TEAMMATE_PREPARATION = "native_boss_teammate_prepared"
STANDOFF_PREPARATION = "native_boss_standoff_prepared"
OPPOSITE_PLACEMENT = "native_boss_standoff_unverified"
BOSS_TEST_POTION = "common.items.consumable.potion_big"
BOSS_TEST_RESERVE_STAFF = "common.items.weapons.staff.laevateinn"
BOSS_TEST_RESERVE_SLOT = "InactiveMainhand"
BOSS_TEST_EQUIPMENT = {
    "ActiveMainhand": "common.items.weapons.bow.sagitta",
    "Glider": "common.items.glider.basic_white",
    **{f"Armor({slot})": f"common.items.armor.mail.orichalcum.{asset}" for slot, asset in (
        ("Head", "head"), ("Shoulders", "shoulder"), ("Chest", "chest"), ("Hands", "hand"),
        ("Back", "back"), ("Belt", "belt"), ("Legs", "pants"), ("Feet", "foot"),
    )},
}
BOSS_TEST_JEWELRY = {
    "Armor(Neck)": "common.items.armor.misc.neck.abyssal_gorget",
    "Armor(Ring1)": "common.items.armor.misc.ring.abyssal_ring",
    "Armor(Ring2)": "common.items.armor.misc.ring.abyssal_ring",
}
BOSS_TEST_CARDINAL_ARMOR = {
    f"Armor({slot})": f"common.items.armor.cardinal.{asset}" for slot, asset in (
        ("Head", "mitre"), ("Shoulders", "shoulder"), ("Chest", "chest"), ("Hands", "hand"),
        ("Belt", "belt"), ("Legs", "pants"), ("Feet", "foot"),
    )
}
BOSS_TEST_JEWELRY_PROFILE = BOSS_TEST_EQUIPMENT | BOSS_TEST_JEWELRY
BOSS_TEST_CARDINAL_PROFILE = BOSS_TEST_JEWELRY_PROFILE | BOSS_TEST_CARDINAL_ARMOR
EMPTY_FILE_SHA = hashlib.sha256(b"").hexdigest()
REPO = Path(__file__).resolve().parents[2]
DATA_ERRORS = (OSError, ValueError, KeyError, TypeError, IndexError, OverflowError, sqlite3.Error)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def load(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def load_native_rows(native):
    with (native / "native-events.jsonl").open(encoding="utf-8-sig") as stream:
        rows = [json.loads(line) for line in stream]
    require(rows and all(isinstance(row, dict) and isinstance(row.get("type"), str) for row in rows),
            "Missing or malformed native trace rows")
    return rows


def integer(value, minimum=1):
    require(type(value) is int and value >= minimum, "Invalid integer in native evidence")
    return value


def number(value):
    require(type(value) in {int, float} and math.isfinite(value), "Invalid number in native evidence")
    return value


def position(value):
    require(isinstance(value, list) and len(value) == 3, "Missing three-dimensional native position")
    return tuple(number(item) for item in value)


def sha256(value):
    return isinstance(value, str) and re.fullmatch(r"[a-f0-9]{64}", value) is not None


@dataclass(frozen=True)
class Session:
    launch: dict
    exit: dict
    summary: dict
    rows: list
    wal_checkpoint: dict | None = None

    def events(self, kind):
        return (row for row in self.rows if row["type"] == kind)

    def one(self, kind):
        rows = list(self.events(kind))
        require(len(rows) == 1, f"Expected one {kind} record per native session")
        return rows[0]

    def time(self, row):
        return integer(self.launch["iteration"]), integer(row["server_tick"])

    @property
    def completed(self):
        code = self.exit.get("returncode")
        return type(code) is int and code == 0

    @property
    def uid(self):
        return integer(self.one("native_start")["authority_uid"])


def read_sessions(evidence):
    folders = sorted(evidence.glob("iteration-*"))
    require(folders, "No foreground native iterations found")
    sessions = []
    for index, folder in enumerate(folders, 1):
        require(folder.name == f"iteration-{index:03}", "Native iteration series has a gap")
        launch = load(folder / "launch.json")
        require(launch["iteration"] == index, "Native iteration metadata has a gap")
        native = folder / "session"
        exit_path = folder / "exit.json"
        summary_path = native / "session.json"
        exit_record = load(exit_path) if exit_path.is_file() else {}
        checkpoint_path = folder / "wal-checkpoint.json"
        checkpoint = (load(checkpoint_path) if index == 1 and "wal_sha256_after" not in exit_record
                      and checkpoint_path.is_file() else None)
        sessions.append(Session(launch, exit_record, load(summary_path) if summary_path.is_file() else {},
                                load_native_rows(native), checkpoint))
    return sessions


def logical_wal(value):
    require(value is None or sha256(value), "Invalid native SQLite WAL digest")
    return None if value == EMPTY_FILE_SHA else value


def recorded_wal(session):
    if "wal_sha256_after" in session.exit:
        return logical_wal(session.exit["wal_sha256_after"])
    checkpoint = session.wal_checkpoint
    require(session.launch["iteration"] == 1 and isinstance(checkpoint, dict)
            and checkpoint.get("run_id") == session.exit["run_id"] == session.launch["run_id"]
            and checkpoint.get("database_sha256") == session.exit["database_sha256_after"]
            and logical_wal(checkpoint.get("wal_sha256")) is not None,
            "Legacy native save has no matching WAL checkpoint")
    integer(checkpoint.get("wal_bytes"))
    return checkpoint["wal_sha256"]


def verify_fresh(sessions, world, run_id, seed_record, taskpack_sha):
    require(seed_record["run_id"] == run_id, "Seed receipt belongs to another run")
    seed = integer(seed_record["seed"], 0)
    require(seed < 2 ** 32, "Invalid native world seed")
    previous_map = previous_database = previous_wal = None
    first = sessions[0].one("session_started")
    first_start = sessions[0].one("native_start")
    identity = integer(first["world_id"]), integer(first_start["character_id"]), position(first_start["home"])
    require(position(first_start["character_position"]) == identity[2], "Home differs from the native spawn")
    for generation, session in enumerate(sessions, 1):
        begin = session.one("session_started")
        player = session.one("native_start")
        characters = session.one("native_character_list")
        create = tuple(session.events("create_native_character"))
        fresh = generation == 1
        require(session.rows[0] is begin and begin["schema"] == 1 and begin["upstream"] == UPSTREAM,
                "Missing startup against the pinned game build")
        saved_identity = session.summary.get("identity", {})
        require(begin.get("boss_test_start", False) is False and begin.get("boss_test_teammate", False) is False
                and all(not any(session.events(kind)) for kind in
                        (COMBAT_PREPARATION, TEAMMATE_PREPARATION, STANDOFF_PREPARATION, OPPOSITE_PLACEMENT))
                and saved_identity.get("boss_test", False) is False and saved_identity.get("boss_test_teammate", False) is False,
                "A combat test fork cannot qualify as fresh-world progression")
        require(begin["run_id"] == session.launch["run_id"] == session.exit["run_id"] == run_id
                and begin["seed"] == session.launch["seed"] == seed
                and begin["generation"] == generation and session.launch["resume"] is (not fresh)
                and begin["native_world_created"] is fresh, "World generation or run identity changed")
        require(session.launch["taskpack_sha256"] == taskpack_sha, "Taskpack changed across native iterations")
        require((begin["world_id"], player["character_id"], position(player["home"])) == identity,
                "World, native character or spawn changed between sessions")
        require(player["client_uid"] == session.uid and isinstance(player["inventory"]["carried"], list)
                and isinstance(player["inventory"]["equipped"], list), "Missing native player identity or inventory")
        require(characters["count"] == int(not fresh) and
                characters["expected_character_id"] == (None if fresh else identity[1]),
                "The fresh game did not start with an empty character list or the save changed characters")
        require(len(create) == int(fresh) and (not fresh or
                (create[0]["starter"] == STARTER and create[0]["site_selection"] == "first native menu option")),
                "Initial character did not use the normal native menu")
        before_wal = (session.exit.get("wal_sha256_before") if fresh and "wal_sha256_after" not in session.exit
                      else session.exit["wal_sha256_before"])
        require((session.exit["map_sha256_before"], session.exit["database_sha256_before"], logical_wal(before_wal))
                == (previous_map, previous_database, previous_wal), "There is a gap in native save provenance")
        current_map = session.exit["map_sha256_after"]
        current_database = session.exit["database_sha256_after"]
        require(sha256(current_map) and sha256(current_database) and (fresh or current_map == previous_map),
                "Native save files are missing or the persistent map was replaced")
        previous_map, previous_database, previous_wal = current_map, current_database, recorded_wal(session)
    actual = world_digests(world, "after")
    require((actual["map_sha256_after"], actual["database_sha256_after"], logical_wal(actual["wal_sha256_after"]))
            == (previous_map, previous_database, previous_wal),
            "The recorded native map, database or WAL does not match the final world")


def sqlite_digests(database):
    wal = database.with_name(database.name + "-wal")
    return digest(database), logical_wal(digest(wal)) if wal.is_file() else None


def verify_saved_session(session):
    closed = session.one("native_server_closed")
    identity = session.summary["identity"]
    start = session.one("session_started")
    player = session.one("native_start")
    require(closed["players"] == 0 and session.rows[-1] is closed
            and session.summary["closed"] is True, "Native server or client did not save and close normally")
    saved_character = closed.get("character_id")
    require(closed.get("save_flushed") is True and type(saved_character) is int
            and saved_character == integer(player["character_id"]),
            "Native server did not confirm the saved character's final database flush")
    require(all(identity[key] == start[key] for key in ("schema", "world_id", "generation", "seed", "upstream"))
            and (identity["character_id"], identity["home"]) == (player["character_id"], player["home"]),
            "Saved session identity does not match the native player")
    return identity


def verify_saved_database(database, character_id, expected, wal_bytes=None, *, alternate=False, teammate_id=None):
    wal = database.with_name(database.name + "-wal")
    before = sqlite_digests(database)
    require(before == expected, "Native SQLite files do not match the completed save")
    if wal_bytes is not None:
        require(wal.stat().st_size == wal_bytes, "Legacy SQLite WAL size differs from its checkpoint")
    # SQLite can create WAL and shared-memory sidecars even when opened read-only.
    with tempfile.TemporaryDirectory(prefix="veloren-save-audit-") as folder:
        snapshot = Path(folder) / database.name
        shutil.copyfile(database, snapshot)
        if before[1] is not None:
            shutil.copyfile(wal, snapshot.with_name(wal.name))
        require(sqlite_digests(snapshot) == before, "Temporary SQLite snapshot differs from the completed save")
        with closing(sqlite3.connect(f"{snapshot.resolve().as_uri()}?mode=ro", uri=True)) as connection:
            require(connection.execute("PRAGMA integrity_check").fetchall() == [("ok",)], "Native database is corrupt")
            characters = [row[0] for row in connection.execute("SELECT character_id FROM character")]
            expected_ids = {integer(character_id)}
            if teammate_id is not None:
                expected_ids.add(integer(teammate_id))
            matches = expected_ids.issubset(characters) if alternate else sorted(characters) == sorted(expected_ids)
            require(matches, "Native SQLite character identity differs")
    require(sqlite_digests(database) == before, "Native SQLite files changed during the read-only integrity check")


def verify_save(sessions, world):
    last = sessions[-1]
    require(last.completed, "The terminal native session must exit normally")
    for session in sessions:
        final = verify_saved_session(session)
        if not session.completed:
            progress = session.summary.get("progress")
            error = progress.get("error") if isinstance(progress, dict) else None
            require(type(session.exit.get("returncode")) is int and isinstance(error, str) and error.strip()
                    and progress.get("passed") is False, "Earlier failed native session has no saved strategy error")
    require(load(world / "playthrough-identity.json") == final, "World save identity differs from final session")
    verify_saved_database(world / "saves/db.sqlite", final["character_id"],
                          (last.exit["database_sha256_after"], recorded_wal(last)),
                          last.wal_checkpoint["wal_bytes"] if last.wal_checkpoint is not None else None)


def progression(sessions):
    supplies, dungeons = [], []
    for session in sessions:
        actions = defaultdict(list)
        for row in session.events("native_collect_requested"):
            if row["uid"] == session.uid:
                position(row["position"])
                actions[row["definition"]].append(session.time(row))
        for row in session.events("server_supply"):
            when = session.time(row)
            if (row["uid"] == session.uid and row["source"] == "pickup"
                    and integer(row["after"], 0) > integer(row["before"], 0)
                    and any(tick < when for tick in actions[row["definition"]])):
                supplies.append(when)
        for row in session.events("server_dungeon_site"):
            if row["uid"] == session.uid and row["kind"] == "Cultist":
                position(row["position"])
                dungeons.append(session.time(row))
    require(supplies, "Missing native collection followed by an authoritative inventory gain")
    reached = [tick for tick in dungeons if min(supplies) < tick]
    require(reached, "Missing a Cultist Dungeon entry after native supply acquisition")
    return min(reached)


def boss_kill(sessions, dungeon=None, *, target_uid=None):
    kills = []
    for session in sessions:
        live = {}
        for row in session.events("server_mindflayer_seen"):
            if row["body"] == "Mindflayer" and number(row["health"]) > 0:
                position(row["position"])
                live.setdefault(integer(row["uid"]), session.time(row))
        attacks = [(start, result) for start, result in core_receipts(session).values()
                   if result["action"] == "primary" and result["confirmed"] is True]
        for row in session.events("server_death"):
            tick = session.time(row)
            if (row["mindflayer"] is True and row["attacker"] == session.uid
                    and row["uid"] != session.uid and row["uid"] in live
                    and (target_uid is None or row["uid"] == target_uid)
                    and (dungeon is None or dungeon < tick) and live[row["uid"]] < tick
                    and number(row["health"]) <= 0
                    and any(start["target_uid"] == row["uid"] and session.time(start) < tick for start, _ in attacks)):
                position(row["position"])
                kills.append(tick)
    require(kills, "Missing a native server Mindflayer death attributed to the controlled player")
    return kills


def verify_return(sessions, kills, taskpack):
    radius = number(taskpack["return_radius"])
    require(radius > 0, "Invalid frozen return radius")
    for session in sessions:
        session_kills = [kill for kill in kills if kill[0] == session.launch["iteration"]]
        if not session_kills:
            continue
        player = session.uid
        deaths = [session.time(row) for row in session.events("server_death") if row["uid"] == player]
        inner_portals, outer_portals = [], []
        for row in session.events("native_portal_transition"):
            if row["uid"] == player:
                origin, destination, observed = map(position, (row["from"], row["to"], row["outcome"]))
                rise = destination[2] - origin[2]
                if rise > 100 and math.dist(destination, observed) <= 5:
                    outer_portals.append((session.time(row), origin, destination))
                elif 0 < rise <= 100 and math.dist(destination, observed) <= 5:
                    inner_portals.append(session.time(row))
        for row in session.events("server_return"):
            if (row["uid"] != player or row["alive"] is not True or row.get("grounded") is not True
                    or number(row["health"]) <= 0):
                continue
            returned = session.time(row)
            landing = position(row["position"])
            for outer, origin, destination in outer_portals:
                if (outer >= returned or landing[2] < origin[2] + 80
                        or math.dist(landing[:2], destination[:2]) > radius):
                    continue
                for kill in session_kills:
                    inner = next((tick for tick in inner_portals if kill < tick < outer), None)
                    if inner is not None and not any(kill < death <= returned for death in deaths):
                        return {"boss_death_tick": kill[1], "inner_portal_tick": inner[1],
                                "outer_portal_tick": outer[1], "return_tick": returned[1],
                                "return_health": row["health"], "return_position": row["position"]}
    raise ValueError("Missing both native exit portals and a live surface landing in the same session as the kill")


def core_receipts(session):
    inflight, results, requests = {}, {}, set()
    last_sequence = 0
    for row in session.rows:
        if row["type"] not in {"native_action_started", "native_action_receipt"}:
            continue
        action = integer(row["action_id"])
        request = integer(row["core_request_id"])
        if row["type"] == "native_action_started":
            sequence = integer(row["core_observation_sequence"])
            require(action not in inflight and request not in requests and last_sequence < sequence,
                    "Duplicate action, duplicate request or stale shared C ABI observation")
            inflight[action] = row
            requests.add(request)
            last_sequence = sequence
            continue
        start = inflight[action]
        require(action not in results and request == start["core_request_id"]
                and session.time(start) < session.time(row) and row["action"] == start["action"]
                and type(row["confirmed"]) is bool, "Mismatched or duplicate shared C ABI receipt")
        direction = position(start["direction"])
        require(math.isclose(math.hypot(*direction), 1, abs_tol=1e-5), "Native action is not a unit direction")
        if row["action"] == "move":
            initial, final = position(start["authoritative_position"]), position(row["authoritative_position"])
            forward = sum((final[i] - initial[i]) * direction[i] for i in range(2))
            require(math.isclose(forward, number(row["forward_distance"]), abs_tol=2e-4)
                    and row["confirmed"] is (forward >= 0.08), "Core receipt disagrees with native movement")
        else:
            require(row["action"] == "primary" and integer(row["target_uid"]) == start["target_uid"],
                    "Unexpected native action or mismatched primary target")
        results[action] = (start, row)
    require(set(inflight) == set(results), "One or more shared C ABI actions have no terminal receipt")
    return results


def verify_core(sessions, core_dll, core_receipt):
    actual = digest(core_dll)
    accepted = [row["sha256"] for row in load(core_receipt) if row["file"] == "libnative_agent.dll"]
    require(accepted == [actual], "Loaded C ABI DLL does not match the existing shared core receipt")
    confirmed = 0
    for session in sessions:
        require(session.launch["core_sha256"] == session.exit["core_sha256"] == actual,
                "Native iteration used an unverified shared core")
        player = session.one("native_start")
        require(player["core_abi"] == "1.15" and player["core_version"] == "0.17.0", "Unexpected core version")
        confirmed += sum(row["confirmed"] for _, row in core_receipts(session).values() if row["action"] == "move")
    require(confirmed > 0, "No shared C ABI action with an independently measured native effect")
    return confirmed


class RouteReplay:
    def __init__(self, config):
        self.stalls = integer(config["stall_ticks"])
        self.retry = integer(config["retry_ticks"])
        self.gap = integer(config["max_sample_gap"])
        self.minimum = number(config["minimum_progress"])
        require(self.minimum > 0, "Invalid minimum route progress")
        self.target = None
        self.last_tick = self.stalled = self.best = 0
        self.cooldown = {}

    def sample(self, candidate, tick, distance):
        if self.cooldown.get(candidate, 0) > tick:
            return "cooling-down"
        if candidate != self.target or tick - self.last_tick > self.gap or distance + self.minimum < self.best:
            self.target, self.stalled, self.best = candidate, 0, distance
        elif tick > self.last_tick:
            self.stalled += 1
            if self.stalled >= self.stalls:
                self.cooldown[candidate] = tick + self.retry
                self.target = None
                return "stalled"
        self.last_tick = tick
        return "continue"


def verify_tag(sessions, taskpack, run_id, route_class):
    require(taskpack["strategy_tags"] == [TAG], "Frozen taskpack did not select the reusable route tag")
    module_shas = {session.launch[MODULE_CLASS_SHA] for session in sessions}
    require(module_shas == {digest(route_class)}, "Native iterations did not use the built shared Java module")
    changed = 0
    for session in sessions:
        decisions = list(session.events("strategy_decision"))
        if not decisions:
            continue
        begin = session.one("strategy_module_opened")
        end = session.one("strategy_module_closed")
        config = taskpack["route_recovery"]
        require(begin["tag"] == end["tag"] == TAG and begin["run_id"] == run_id and begin["route_recovery"] == config,
                "Java module handshake or selected module configuration does not match")
        replay = RouteReplay(config)
        rejections = {}
        pending = None
        moves = {action: pair for action, pair in core_receipts(session).items() if pair[0]["action"] == "move"}
        previous_tick = 0
        opened = False
        for row in session.rows:
            kind = row["type"]
            if row is begin or row is end:
                opened = row is begin
            elif kind == "strategy_module_cleared":
                require(opened and row["tag"] == TAG, "Route target reset outside the tagged module")
                replay.target = None
            elif kind == "strategy_decision":
                tick = integer(row["server_tick"])
                candidate, action = integer(row["candidate_id"], 0), integer(row["action_id"])
                remaining = number(row["remaining_distance"])
                require(opened and row["tag"] == TAG and previous_tick < tick and remaining >= 0,
                        "Route decision has a stale clock or is outside the tagged module")
                previous_tick = tick
                result = replay.sample(candidate, tick, remaining)
                require(row["result"] == result, "Route decision differs from independent replay")
                if result != "continue":
                    rejections[(tick, action)] = (candidate, result)
                elif pending is not None and pending[0] == candidate and action in moves:
                    start, effect = moves[action]
                    if start["server_tick"] == tick and tick > pending[1] and effect["confirmed"] is True:
                        changed += 1
                        pending = None
            elif kind == "route_candidate_rejected":
                tick, action = integer(row["server_tick"]), integer(row["action_id"])
                expected = rejections.pop((tick, action), None)
                require(opened and row["tag"] == TAG and expected == (row["rejected_candidate_id"], row["reason"])
                        and row["next_candidate_id"] != row["rejected_candidate_id"],
                        "Rejected route does not follow the shared strategy decision")
                require(action not in moves or moves[action][0]["server_tick"] > tick,
                        "Rejected candidate was dispatched as a native move")
                pending = integer(row["next_candidate_id"], 0), tick
        require(not rejections, "One or more non-continuing strategy decisions did not change the native route")
    require(changed > 0, "No tagged route rejection led to a different, confirmed native movement")
    return changed


def checkpoint_fingerprint(path):
    # Match the native host's FNV-1a save fingerprint.
    result = 0xCBF29CE484222325
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(65536), b""):
            for byte in block:
                result = ((result ^ byte) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return f"{result:016x}"


def verify_checkpoint_start(session):
    begin = session.one("session_started")
    player = session.one("native_start")
    characters = session.one("native_character_list")
    require(session.rows[0] is begin and begin["schema"] == 1 and begin["upstream"] == UPSTREAM
            and begin["native_world_created"] is False, "Missing native resume on the pinned game build")
    integer(begin["generation"], 2)
    integer(begin["world_id"])
    require(integer(begin["seed"], 0) < 2 ** 32, "Invalid native world seed")
    alternate = begin.get("alternate_profile", False)
    require(type(alternate) is bool and player.get("alternate_profile", False) is alternate
            and begin.get("fresh_character_requested", False) is False, "Expected a resumed native character profile")
    boss_test = begin.get("boss_test_start", False)
    require(type(boss_test) is bool and player.get("boss_test_start", False) is boss_test,
            "Native start differs from the combat test launch mode")
    require(boss_test or not any(session.events(COMBAT_PREPARATION)), "Unmarked combat test preparation")
    teammate = begin.get("boss_test_teammate", False)
    require(type(teammate) is bool and player.get("boss_test_teammate", False) is teammate
            and (not teammate or (boss_test and not alternate)), "Native teammate requires a marked original-profile combat test")
    require(teammate or not any(session.events(TEAMMATE_PREPARATION)), "Unmarked native teammate preparation")
    placements = [row["type"] for row in session.rows if row["type"] in (STANDOFF_PREPARATION, OPPOSITE_PLACEMENT)]
    require(len(placements) <= 1, "Expected at most one native arena placement receipt")
    standoff = placements[0] if placements else None
    require(teammate or standoff is None, "Arena placement requires the native teammate combat test")
    require(characters["count"] == 1 and characters["expected_character_id"] == integer(player["character_id"])
            and player["client_uid"] == session.uid and not any(session.events("create_native_character")),
            "The native session did not resume its saved character")
    position(player["character_position"])
    position(player["home"])
    require(player["core_abi"] == "1.15" and player["core_version"] == "0.17.0", "Unexpected core version")
    return alternate, boss_test, teammate, standoff


def verify_reserve_staff(preparation):
    asset, slot = preparation.get("reserve_staff"), preparation.get("reserve_staff_slot")
    require((asset, slot) in ((None, None), (BOSS_TEST_RESERVE_STAFF, BOSS_TEST_RESERVE_SLOT)),
            "Prepared reserve staff differs from the stock Laevateinn and inactive slot")
    return asset


def fixture_equipment_profile(preparation):
    equipped = preparation["equipped"]
    require(isinstance(equipped, list), "Missing stock combat test equipment")
    assets = sorted(equipped)
    for profile in (BOSS_TEST_EQUIPMENT, BOSS_TEST_JEWELRY_PROFILE, BOSS_TEST_CARDINAL_PROFILE):
        if assets == sorted(profile.values()):
            return profile
    raise ValueError("Prepared loadout differs from the authorized stock combat test profiles")


def verify_native_equipment(equipped, expected):
    require(isinstance(equipped, list), "Missing recorded native equipment slots for this combat test profile")
    by_slot = defaultdict(list)
    for row in equipped:
        by_slot[row["slot"]].append(row)
    for slot, asset in expected.items():
        observed = by_slot[slot]
        require(len(observed) == 1 and observed[0]["definition"] == f'Simple("{asset}")'
                and integer(observed[0]["amount"]) == 1,
                f"Stock combat test equipment in native {slot} differs from its prepared asset")


def verify_boss_test_preparation(session, world, standoff):
    begin = session.one("session_started")
    player = session.one("native_start")
    preparation = session.one(COMBAT_PREPARATION)
    preparation_index = session.rows.index(preparation)
    require(0 < preparation_index < session.rows.index(player), "Native combat test was not prepared before control")
    before_combat = session.time(preparation)
    preset = position(preparation["preset_position"])
    actual = position(preparation["position"])
    require(preparation["uid"] == session.uid and preparation["character_id"] == player["character_id"]
            and preparation["kind"] == "Cultist" and preparation["alive"] is True and preparation["grounded"] is True
            and math.dist(actual, preset) <= 4,
            "The native server did not confirm living, grounded placement at the preset Cultist position")
    if not standoff:
        require(math.dist(position(player["character_position"]), preset) <= 4,
                "Native control did not start within four meters of the stock gate preset")
    inventory = player["inventory"]
    equipment = fixture_equipment_profile(preparation)
    verify_native_equipment(inventory["equipped"], equipment)
    reserve = verify_reserve_staff(preparation)
    if reserve is not None:
        native_reserves = [row for row in inventory["equipped"] if row["slot"] == BOSS_TEST_RESERVE_SLOT]
        require(begin.get("boss_test_teammate") is True and len(native_reserves) == 1
                and native_reserves[0]["definition"] == f'Simple("{reserve}")'
                and integer(native_reserves[0]["amount"]) == 1,
                "Native lead did not corroborate the prepared stock reserve in its co-op inventory")
    potion = preparation["potion"]
    carried_potions = sum(integer(row["amount"]) for row in inventory["carried"]
                          if row["definition"] == f'Simple("{BOSS_TEST_POTION}")')
    require(potion["definition"] == BOSS_TEST_POTION and integer(potion["amount"], 8) == carried_potions,
            "The native inventory did not confirm the prepared stock healing potions")
    bow = preparation["native_active_bow"]
    observed_bow = player["native_active_bow"]
    for field in ("power", "speed", "range", "durability_multiplier"):
        require(number(bow[field]) > 0 and bow[field] == number(observed_bow[field]),
                "The native bow differed between preparation and combat start")
    for index, row in enumerate(session.rows):
        kind = row["type"]
        if (kind == "server_mindflayer_seen" or (kind == "server_death" and row.get("mindflayer") is True)
                or (kind == "native_action_started" and row["action"] == "primary")):
            require(index > preparation_index and session.time(row) >= before_combat,
                    "Native boss observation or combat preceded test preparation")
    fork = load(world / ".boss-test-fork.json")
    identity = session.summary["identity"]
    require(integer(fork["generation"]) + 1 == begin["generation"] and fork.get("boss_test", False) is False
            and all(fork[key] == identity[key] for key in
                    ("schema", "world_id", "seed", "upstream", "character_id", "map_fingerprint")),
            "Combat test fork identity does not match its native session")
    evidence = {"preparation_tick": before_combat[1], "preset_position": preparation["preset_position"],
                "prepared_position": preparation["position"], "prepared_item_assets": preparation["equipped"],
                "prepared_healing_potions": carried_potions}
    if equipment != BOSS_TEST_EQUIPMENT:
        evidence["lead_prepared_jewelry"] = BOSS_TEST_JEWELRY
    if equipment == BOSS_TEST_CARDINAL_PROFILE:
        evidence["lead_prepared_cardinal_armor"] = BOSS_TEST_CARDINAL_ARMOR
    if reserve is not None:
        evidence.update(lead_reserve_staff=reserve, lead_reserve_staff_slot=BOSS_TEST_RESERVE_SLOT)
    boss = preparation.get("native_mindflayer")
    if boss is not None:
        require(boss["alive"] is True and number(boss["health"]) > 0 and integer(boss["uid"]) != session.uid,
                "Native boss test began without a living observed Mindflayer")
        position(boss["position"])
        evidence["mindflayer_at_preparation"] = boss
    return evidence


def verify_teammate_preparation(session):
    player = session.one("native_start")
    teammate = session.one(TEAMMATE_PREPARATION)
    leader = session.one(COMBAT_PREPARATION)
    lead_uid, teammate_uid = session.uid, integer(teammate["uid"])
    lead_character, teammate_character = integer(player["character_id"]), integer(teammate["character_id"])
    require(teammate_uid != lead_uid and teammate_character != lead_character
            and teammate["leader_uid"] == lead_uid and teammate["leader_character_id"] == lead_character,
            "Native teammate and lead identities are not distinct and bound to the same session")
    members = teammate["group_member_uids"]
    require(teammate["group_verified"] is True and isinstance(members, list)
            and sorted(integer(uid) for uid in members) == sorted((lead_uid, teammate_uid)),
            "Expected a verified native group with exactly the lead and one teammate")
    tick = session.time(teammate)
    require(0 < session.rows.index(teammate) < session.rows.index(player),
            "Native teammate preparation must precede player control")
    for row in session.events("native_action_started"):
        require(tick <= session.time(row), "Native action clock precedes native teammate preparation")
    actual, preset = position(teammate["position"]), position(teammate["preset_position"])
    require(teammate["kind"] == "Cultist" and teammate["alive"] is True and teammate["grounded"] is True
            and math.dist(actual, preset) <= 4,
            "Native teammate did not arrive alive and grounded in the Cultist combat fixture")
    equipment = fixture_equipment_profile(teammate)
    require(equipment == fixture_equipment_profile(leader), "Native lead and teammate did not receive the same stock profile")
    native_equipped = teammate.get("native_equipped")
    has_jewelry = equipment != BOSS_TEST_EQUIPMENT
    if native_equipped is not None or has_jewelry:
        verify_native_equipment(native_equipped, equipment)
    for field in ("power", "speed", "range", "durability_multiplier"):
        require(number(teammate["native_active_bow"][field]) == number(leader["native_active_bow"][field]) > 0,
                "Native teammate's observed bow differs from the stock combat bow")
    evidence = {"teammate_character_id": teammate_character, "teammate_uid": teammate_uid,
                "teammate_preparation_tick": tick[1], "teammate_prepared_position": teammate["position"],
                "native_group_member_uids": members}
    if has_jewelry:
        evidence["teammate_prepared_jewelry"] = BOSS_TEST_JEWELRY
    if equipment == BOSS_TEST_CARDINAL_PROFILE:
        evidence["teammate_prepared_cardinal_armor"] = BOSS_TEST_CARDINAL_ARMOR
    reserve = verify_reserve_staff(teammate)
    if reserve is not None:
        evidence.update(teammate_reserve_staff=reserve, teammate_reserve_staff_slot=BOSS_TEST_RESERVE_SLOT)
    return evidence


def verify_standoff_preparation(session, placement_kind):
    player = session.one("native_start")
    lead = session.one(COMBAT_PREPARATION)
    mate = session.one(TEAMMATE_PREPARATION)
    placement = session.one(placement_kind)
    placement_index = session.rows.index(placement)
    when = session.time(placement)
    require(max(session.rows.index(lead), session.rows.index(mate)) < placement_index < session.rows.index(player)
            and when >= max(session.time(lead), session.time(mate)),
            "Arena standoff must follow both native preparations and precede control")
    for index, row in enumerate(session.rows):
        if row["type"] in ("native_action_started", "native_boss_teammate_action_started", "server_mindflayer_seen"):
            require(index > placement_index and session.time(row) >= when, "Arena standoff occurred after gameplay started")
    original_boss = lead["native_mindflayer"]
    require(isinstance(original_boss, dict) and original_boss["alive"] is True and number(original_boss["health"]) == 2000
            and integer(placement["boss_uid"]) == integer(original_boss["uid"]),
            "Arena standoff did not identify the same stock 2000-health Mindflayer seen at the gate")
    leader_pos, teammate_pos, boss_pos = map(position, (placement["leader_position"], placement["teammate_position"],
                                                       placement["boss_position"]))
    require(math.dist(leader_pos, position(player["character_position"])) <= 4,
            "Native arena placement disagrees with the final player start")
    lead_gap, mate_gap, group_gap = (math.dist(leader_pos[:2], boss_pos[:2]), math.dist(teammate_pos[:2], boss_pos[:2]),
                                    math.dist(leader_pos[:2], teammate_pos[:2]))
    require(group_gap >= 40, "Observed arena placement requires at least 40 meters between the two roles")
    if placement_kind == STANDOFF_PREPARATION:
        require(placement["leader_uid"] == session.uid and placement["leader_character_id"] == player["character_id"]
                and placement["teammate_uid"] == mate["uid"] and placement["teammate_character_id"] == mate["character_id"]
                and placement["kind"] == "Cultist" and placement["group_verified"] is True
                and all(placement[field] is True for field in
                        ("leader_alive", "leader_grounded", "teammate_alive", "teammate_grounded")),
                "Arena standoff did not retain the two living, grounded native group members")
        require(math.dist(leader_pos, position(placement["leader_preset_position"])) <= 4
                and math.dist(teammate_pos, position(placement["teammate_preset_position"])) <= 4,
                "Native standoff positions disagree with the certified footholds")
        require(min(lead_gap, mate_gap) >= 26, "Certified arena standoff requires both roles at least 26 meters from Mindflayer")
    else:
        require(placement["reason"] == "boss_shifted_before_position_confirmation"
                and when == session.time(mate) and teammate_pos == position(mate["position"])
                and player["alive"] is True and player["current_site"] == "Dungeon(Cultist)",
                "Opposite arena placement lacks the same-sample native teammate and live Cultist lead")
        direction_dot = sum((leader_pos[axis] - boss_pos[axis]) * (teammate_pos[axis] - boss_pos[axis]) for axis in range(2))
        require(direction_dot < 0 and boss_pos[:2] != position(original_boss["position"])[:2],
                "The native boss did not shift between the two opposite arena positions")
        boss_health = placement.get("boss_health")
        if boss_health is None:
            seen = next((row for row in session.events("server_mindflayer_seen")
                         if row["uid"] == placement["boss_uid"] and row["body"] == "Mindflayer"), None)
            boss_health = seen["health"] if seen is not None else None
        require(boss_health is not None and number(boss_health) == 2000,
                "Opposite arena placement did not confirm the same full-health native Mindflayer")
    return {"standoff_preparation_tick": when[1], "standoff_boss_uid": placement["boss_uid"],
            "standoff_leader_distance": lead_gap, "standoff_teammate_distance": mate_gap,
            "standoff_pair_distance": group_gap}


def verify_checkpoint_save(session, world, alternate, boss_test, teammate_id):
    lock = world / "playthrough-active.lock"
    require(not lock.exists(), "Wait for the native world to close before auditing it")
    identity = verify_saved_session(session)
    require(identity.get("alternate_profile", False) is alternate, "Saved native character profile differs")
    require(identity.get("boss_test", False) is boss_test, "Saved world differs from the combat test launch mode")
    closed = session.one("native_server_closed")
    require(identity.get("boss_test_teammate", False) is (teammate_id is not None)
            and identity.get("teammate_character_id") == closed.get("teammate_character_id") == teammate_id,
            "Native teammate did not match the persisted identity and final database flush")
    if alternate:
        target = identity["alternate_target"]
        require(isinstance(target, list) and len(target) == 2, "Missing alternate character's native Cultist marker")
        for coordinate in target:
            number(coordinate)
    progress = session.summary["progress"]
    require(session.summary["last_alive"] is True and isinstance(progress, dict) and "error" not in progress,
            "The session did not finish with a live character and a normal save")
    position(session.summary["last_position"])
    identity_path = world / "playthrough-identity.json"
    require(load(identity_path) == identity, "World save identity differs from the checkpoint session")
    database = world / "saves/db.sqlite"
    wal = database.with_name(database.name + "-wal")
    before = sqlite_digests(database)
    actual_wal = checkpoint_fingerprint(wal) if before[1] is not None else None
    require(identity["map_fingerprint"] == checkpoint_fingerprint(world / "map.bin")
            and identity["save_fingerprint"] == checkpoint_fingerprint(database)
            and identity["wal_fingerprint"] == actual_wal, "Native checkpoint map or SQLite files changed after save")
    verify_saved_database(database, identity["character_id"], before, alternate=alternate, teammate_id=teammate_id)
    require(not lock.exists() and load(identity_path) == identity, "The native world changed during the audit")
    keys = ("world_id", "generation", "character_id", "alternate_profile") if alternate else (
        "world_id", "generation", "character_id")
    return {key: identity[key] for key in keys}


def record_check(outcome, name, operation):
    try:
        result = operation()
    except DATA_ERRORS as error:
        outcome["missing"][name] = str(error)
        return None
    outcome["checks"][name] = True
    return result


def audit_checkpoint(native, world, taskpack_path):
    outcome = {"task": TASK, "stage": "checkpoint-final", "session": str(native), "passed": False,
               "checks": dict.fromkeys(("checkpoint_loaded", "player_boss_kill", "returned_alive", "normal_save"), False),
               "missing": {}, "measurements": {}}
    try:
        taskpack = load(taskpack_path)
        require(taskpack["task"] == TASK and taskpack["final_boss"] == "Mindflayer", "Unexpected frozen taskpack")
        rows = load_native_rows(native)
        summary = load(native / "session.json")
        session = Session({"iteration": 1}, {}, summary, rows)
    except DATA_ERRORS as error:
        outcome["missing"]["input"] = str(error)
        return outcome

    modes = record_check(outcome, "checkpoint_loaded", lambda: verify_checkpoint_start(session))
    if modes is not None:
        alternate, boss_test, teammate, standoff = modes
        outcome["run_id"] = session.one("session_started").get("run_id")
        prepared = True
        teammate_id = None
        standoff_boss = None
        if boss_test:
            outcome["mode"] = "combat-test"
            outcome["checks"]["combat_test_prepared"] = False
            preparation = record_check(outcome, "combat_test_prepared",
                                       lambda: verify_boss_test_preparation(session, world, standoff))
            prepared = preparation is not None
            if prepared:
                outcome["measurements"].update(preparation)
                if "lead_reserve_staff" in preparation:
                    outcome["lead_weapon_mode"] = "stock-firebomb-reserve"
        if teammate:
            outcome["auxiliary_mode"] = "native-teammate"
            outcome["checks"]["native_teammate_prepared"] = False
            assistance = record_check(outcome, "native_teammate_prepared", lambda: verify_teammate_preparation(session))
            prepared = prepared and assistance is not None
            if assistance is not None:
                teammate_id = assistance["teammate_character_id"]
                outcome["measurements"].update(assistance)
                if "teammate_reserve_staff" in assistance:
                    outcome["support_mode"] = "stock-firebomb-support"
        measured = outcome["measurements"]
        if "lead_prepared_cardinal_armor" in measured and (not teammate or "teammate_prepared_cardinal_armor" in measured):
            outcome["armor_mode"] = "native-cardinal-armor"
        if standoff:
            certified = standoff == STANDOFF_PREPARATION
            outcome["placement_mode"] = "arena-standoff" if certified else "opposite-arena-placement"
            check_name = "arena_standoff_prepared" if certified else "opposite_arena_placement_prepared"
            outcome["checks"][check_name] = False
            placement = record_check(outcome, check_name, lambda: verify_standoff_preparation(session, standoff))
            prepared = prepared and placement is not None
            if placement is not None:
                standoff_boss = placement["standoff_boss_uid"]
                outcome["measurements"].update(placement)
        if not prepared:
            outcome["missing"]["player_boss_kill"] = "Requires the verified combat test preparation"
        kills = (record_check(outcome, "player_boss_kill", lambda: boss_kill([session], target_uid=standoff_boss))
                 if prepared else None)
        if kills is None:
            outcome["missing"]["returned_alive"] = "Requires an attributed native boss death"
        else:
            returned = record_check(outcome, "returned_alive", lambda: verify_return([session], kills, taskpack))
            if returned is not None:
                outcome["measurements"].update(returned)
        if teammate and teammate_id is None:
            outcome["missing"]["normal_save"] = "Requires the verified native teammate identity"
        else:
            saved = record_check(outcome, "normal_save",
                                 lambda: verify_checkpoint_save(session, world, alternate, boss_test, teammate_id))
            if saved is not None:
                outcome["measurements"].update(saved)
    outcome["passed"] = all(outcome["checks"].values())
    return outcome


def audit(run_dir, world, taskpack_path, core_dll, core_receipt, route_class, run_id):
    outcome = {"task": TASK, "stage": "final", "run_id": run_id, "passed": False,
               "checks": dict.fromkeys(ARCHITECTURE_CHECKS, False), "missing": {}, "measurements": {}}
    def check(name, operation):
        return record_check(outcome, name, operation)

    try:
        taskpack = load(taskpack_path)
        require(taskpack["task"] == TASK and taskpack["final_boss"] == "Mindflayer", "Unexpected frozen taskpack")
        sessions = read_sessions(run_dir / "evidence")
    except DATA_ERRORS as error:
        outcome["missing"]["input"] = str(error)
        return outcome

    check("fresh_world", lambda: verify_fresh(sessions, world, run_id, load(run_dir / "seed.json"), digest(taskpack_path)))
    qualified = [session for session in sessions if session.completed]
    last = sessions[-1]
    dungeon = check("native_progression", lambda: progression(qualified))
    if not last.completed:
        outcome["missing"]["player_boss_kill"] = "Requires a successful terminal native session"
        kills = None
    elif dungeon is None:
        outcome["missing"]["player_boss_kill"] = "Requires the verified native dungeon progression"
        kills = None
    else:
        kills = check("player_boss_kill", lambda: boss_kill([last], dungeon))
    if kills is None:
        outcome["missing"]["returned_alive"] = "Requires an attributed native boss death"
    else:
        check("returned_alive", lambda: verify_return(qualified, kills, taskpack))
    check("normal_save", lambda: verify_save(sessions, world))
    effects = check("shared_core", lambda: verify_core(qualified, core_dll, core_receipt))
    changes = check("shared_tag", lambda: verify_tag(qualified, taskpack, run_id, route_class))
    outcome["measurements"] = {"sessions": len(sessions), "confirmed_core_moves": effects or 0,
                               "tag_driven_confirmed_reroutes": changes or 0}
    outcome["passed"] = all(outcome["checks"].values())
    return outcome


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--run-dir", type=Path, help="One fresh world's foreground workflow directory")
    mode.add_argument("--checkpoint-session", type=Path, help="One completed checkpoint session with native evidence")
    parser.add_argument("--run-id")
    parser.add_argument("--world", type=Path)
    parser.add_argument("--taskpack", type=Path, default=REPO / "taskpacks/veloren/gamer-playthrough.json")
    parser.add_argument("--core-dll", type=Path, default=REPO / "build/veloren/core-install/bin/libnative_agent.dll")
    parser.add_argument("--core-receipt", type=Path, default=REPO / "runs/veloren/local-baseline/core-002/core-artifacts.json")
    parser.add_argument("--route-class", type=Path,
                        default=REPO / "build/v11/route-recovery/org/ainative/strategy/modules/RouteRecovery.class")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if args.checkpoint_session is not None:
        if args.world is None:
            parser.error("--checkpoint-session requires --world pointing to that session's closed world")
        result = audit_checkpoint(args.checkpoint_session, args.world, args.taskpack)
        output = args.output or args.checkpoint_session / "checkpoint-audit.json"
    else:
        run_id = args.run_id or load(args.run_dir / "workflow.json")["run_id"]
        if not isinstance(run_id, str) or not re.fullmatch(r"[a-f0-9]{32}", run_id):
            parser.error("The audit requires a valid playthrough supervisor run ID")
        result = audit(args.run_dir, args.world or args.run_dir / "world", args.taskpack,
                       args.core_dll, args.core_receipt, args.route_class, run_id)
        output = args.output or args.run_dir / "architecture-audit.json"
    write_json(output, result)
    print(json.dumps(result, ensure_ascii=False))
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
