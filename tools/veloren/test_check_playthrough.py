import json
from pathlib import Path
import sqlite3
import tempfile
import unittest

from check_playthrough import (
    BOSS_TEST_CARDINAL_ARMOR, BOSS_TEST_CARDINAL_PROFILE, BOSS_TEST_EQUIPMENT, BOSS_TEST_JEWELRY, BOSS_TEST_POTION,
    BOSS_TEST_RESERVE_STAFF, COMBAT_PREPARATION, OPPOSITE_PLACEMENT, STANDOFF_PREPARATION, STARTER, TAG,
    TEAMMATE_PREPARATION, UPSTREAM, Session, audit, audit_checkpoint, checkpoint_fingerprint,
    progression, verify_return,
)
from playthrough_shutdown import TASK
from run_playthrough import digest, world_digests


def event(event_type, **values):
    return {"type": event_type, **values}


def write(path, value):
    path.write_text(json.dumps(value), encoding="utf-8")


class CheckPlaythroughTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.run_dir = Path(directory.name)
        self.run_id = "a" * 32
        self.world = self.run_dir / "world"
        (self.world / "saves").mkdir(parents=True)
        self.core = self.run_dir / "core.dll"
        self.core.write_bytes(b"unit-test core stub")
        self.core_receipt = self.run_dir / "core.json"
        write(self.core_receipt, [{"file": "libnative_agent.dll", "sha256": digest(self.core)}])
        self.route_class = self.run_dir / "RouteRecovery.class"
        self.route_class.write_bytes(b"unit-test route class stub")
        self.taskpack = self.run_dir / "taskpack.json"
        route = {"stall_ticks": 1, "retry_ticks": 4, "max_sample_gap": 2, "minimum_progress": .4}
        write(self.taskpack, {"task": TASK, "final_boss": "Mindflayer", "return_radius": 24,
                              "strategy_tags": [TAG], "route_recovery": route})
        (self.world / "map.bin").write_bytes(b"temporary fixture map")
        database = sqlite3.connect(self.world / "saves/db.sqlite")
        database.execute("CREATE TABLE character (character_id INTEGER PRIMARY KEY)")
        database.execute("INSERT INTO character VALUES (7)")
        database.commit()
        database.close()
        role = {"seed": 123, "run_id": self.run_id}
        home = [10, 10, 110]
        begin = {"schema": 1, "seed": role["seed"], "upstream": UPSTREAM, "world_id": 50, "generation": 1}
        identity = {**begin, "character_id": 7, "home": home}
        write(self.run_dir / "seed.json", role)
        write(self.world / "playthrough-identity.json", identity)
        iteration = self.run_dir / "evidence/iteration-001"
        (iteration / "session").mkdir(parents=True)
        write(iteration / "launch.json", {**role, "iteration": 1, "resume": False,
                                          "core_sha256": digest(self.core), "taskpack_sha256": digest(self.taskpack),
                                          "route_recovery_class_sha256": digest(self.route_class)})
        self.exit_path = iteration / "exit.json"
        write(self.exit_path, {"run_id": self.run_id, "returncode": 0, "core_sha256": digest(self.core),
                               "map_sha256_before": None, "database_sha256_before": None, "wal_sha256_before": None,
                               **world_digests(self.world, "after")})
        write(iteration / "session/session.json", {"identity": identity, "closed": True, "progress": {"passed": True}})
        self.trace_path = iteration / "session/native-events.jsonl"
        self.rows = [
            event("session_started", run_id=self.run_id, native_world_created=True, **begin),
            event("native_character_list", count=0, expected_character_id=None),
            event("create_native_character", starter=STARTER, site_selection="first native menu option"),
            event("native_start", character_id=7, character_position=home, home=home, client_uid=21,
                  authority_uid=21, inventory={"carried": [], "equipped": []}, core_abi="1.15", core_version="0.17.0"),
            event("strategy_module_opened", tag=TAG, run_id=self.run_id, route_recovery=route),
            event("native_collect_requested", server_tick=1, uid=21, position=home, definition="food"),
            event("server_supply", server_tick=2, uid=21, definition="food", before=0, after=1, source="pickup"),
            event("strategy_decision", tag=TAG, server_tick=3, candidate_id=1, action_id=1, remaining_distance=10,
                  result="continue"),
            event("strategy_decision", tag=TAG, server_tick=4, candidate_id=1, action_id=1, remaining_distance=10,
                  result="stalled"),
            event("route_candidate_rejected", tag=TAG, server_tick=4, action_id=1, rejected_candidate_id=1,
                  next_candidate_id=2, reason="stalled"),
            event("strategy_decision", tag=TAG, server_tick=5, candidate_id=2, action_id=1, remaining_distance=10,
                  result="continue"),
            event("native_action_started", server_tick=5, action="move", action_id=1, core_request_id=11,
                  core_observation_sequence=1, direction=[1, 0, 0], authoritative_position=home),
            event("native_action_receipt", server_tick=6, action="move", action_id=1, core_request_id=11,
                  confirmed=True, forward_distance=1, authoritative_position=[11, 10, 110]),
            event("server_dungeon_site", server_tick=7, uid=21, kind="Cultist", position=[30, 50, 110]),
            event("strategy_module_cleared", tag=TAG, server_tick=7),
            event("server_mindflayer_seen", server_tick=8, uid=40, health=80, body="Mindflayer", position=[30, 50, 0]),
            event("native_action_started", server_tick=9, action="primary", action_id=2, core_request_id=12,
                  core_observation_sequence=2, target_uid=40, direction=[1, 0, 0]),
            event("native_action_receipt", server_tick=10, action="primary", action_id=2, core_request_id=12,
                  target_uid=40, confirmed=True),
            event("server_death", server_tick=11, attacker=21, uid=40, health=0, mindflayer=True, position=[30, 50, 0]),
            event("native_portal_transition", server_tick=12, uid=21, portal_uid=45, outcome=[43, 55, 30],
                  **{"from": [34, 50, 0], "to": [43, 55, 30]}),
            event("native_portal_transition", server_tick=13, uid=21, portal_uid=46, outcome=[55, 80, 335],
                  **{"from": [33, 50, 30], "to": [55, 80, 335]}),
            event("server_return", server_tick=14, uid=21, health=8, alive=True, grounded=True, position=[58, 82, 170]),
            event("strategy_module_closed", tag=TAG),
            event("native_server_closed", players=0, character_id=7, save_flushed=True),
        ]

    def run_audit(self):
        self.trace_path.write_text("\n".join(map(json.dumps, self.rows)) + "\n", encoding="utf-8")
        return audit(self.run_dir, self.world, self.taskpack, self.core, self.core_receipt, self.route_class, self.run_id)

    def record_saved_strategy_error(self):
        record = json.loads(self.exit_path.read_text(encoding="utf-8"))
        write(self.exit_path, {**record, "returncode": 2})
        first_summary = self.trace_path.with_name("session.json")
        summary = json.loads(first_summary.read_text(encoding="utf-8"))
        write(first_summary, {**summary, "progress": {"passed": False, "error": "strategy failed after startup"}})
        return first_summary

    def record_clean_resume(self, gameplay):
        first = self.trace_path.parent.parent
        next_iteration = first.with_name("iteration-002")
        session = next_iteration / "session"
        session.mkdir(parents=True)
        launch = json.loads((first / "launch.json").read_text(encoding="utf-8"))
        write(next_iteration / "launch.json", {**launch, "iteration": 2, "resume": True})
        write(next_iteration / "exit.json", {"run_id": self.run_id, "returncode": 0, "core_sha256": digest(self.core),
                                             **world_digests(self.world, "before"), **world_digests(self.world, "after")})
        identity_path = self.world / "playthrough-identity.json"
        identity = {**json.loads(identity_path.read_text(encoding="utf-8")), "generation": 2}
        write(identity_path, identity)
        write(session / "session.json", {"identity": identity, "closed": True, "progress": {"passed": False}})
        rows = [{**self.rows[0], "generation": 2, "native_world_created": False},
                event("native_character_list", count=1, expected_character_id=7),
                self.rows[3], *gameplay, self.rows[-1]]
        (session / "native-events.jsonl").write_text("\n".join(map(json.dumps, rows)) + "\n", encoding="utf-8")

    def test_complete_native_evidence(self):
        result = self.run_audit()
        self.assertTrue(result["passed"], result["missing"])
        self.assertEqual(result["measurements"]["tag_driven_confirmed_reroutes"], 1)

    def setup_checkpoint(self, alternate=False):
        identity_path = self.world / "playthrough-identity.json"
        identity = json.loads(identity_path.read_text(encoding="utf-8"))
        identity.update(generation=134, map_fingerprint=checkpoint_fingerprint(self.world / "map.bin"),
                        save_fingerprint=checkpoint_fingerprint(self.world / "saves/db.sqlite"), wal_fingerprint=None)
        if alternate:
            identity.update(alternate_profile=True, alternate_target=[50, 60])
            self.rows[0]["alternate_profile"] = True
            next(row for row in self.rows if row["type"] == "native_start")["alternate_profile"] = True
        write(identity_path, identity)
        native = self.trace_path.parent
        write(native / "session.json", {"identity": identity, "closed": True, "last_alive": True,
                                      "last_position": [58, 82, 170], "progress": {"passed": False}})
        self.rows[0].update(generation=134, native_world_created=False)
        self.rows[1].update(count=1, expected_character_id=7)
        self.rows = [row for row in self.rows if row["type"] not in {"create_native_character",
                     "native_collect_requested", "server_supply", "server_dungeon_site"}]

    def run_checkpoint_audit(self):
        self.trace_path.write_text("\n".join(map(json.dumps, self.rows)) + "\n", encoding="utf-8")
        return audit_checkpoint(self.trace_path.parent, self.world, self.taskpack)

    def setup_boss_test(self):
        self.setup_checkpoint()
        summary_path = self.trace_path.with_name("session.json")
        summary = json.loads(summary_path.read_text(encoding="utf-8"))
        identity = summary["identity"]
        write(self.world / ".boss-test-fork.json", {**identity, "generation": 133})
        identity["boss_test"] = True
        write(self.world / "playthrough-identity.json", identity)
        write(summary_path, summary)
        start = next(row for row in self.rows if row["type"] == "native_start")
        preset = [22694, 23398, 1870]
        bow = {"power": 2.25, "speed": .7, "range": 1, "durability_multiplier": 1}
        start.update(boss_test_start=True, character_position=preset, native_active_bow=bow,
                     inventory={"equipped": [{"slot": slot, "definition": f'Simple("{asset}")', "amount": 1}
                                              for slot, asset in BOSS_TEST_EQUIPMENT.items()],
                                "carried": [{"definition": f'Simple("{BOSS_TEST_POTION}")', "amount": 8}]})
        self.rows[0]["boss_test_start"] = True
        prep = event(COMBAT_PREPARATION, server_tick=1, uid=21, character_id=7, preset_position=preset,
                     position=preset, alive=True, grounded=True, kind="Cultist",
                     equipped=list(BOSS_TEST_EQUIPMENT.values()), native_active_bow=bow,
                     native_mindflayer={"uid": 40, "health": 2000, "alive": True, "position": [30, 50, 0]},
                     potion={"definition": BOSS_TEST_POTION, "amount": 8})
        self.rows.insert(self.rows.index(start), prep)
        return prep

    def add_boss_test_teammate(self):
        leader = self.setup_boss_test()
        start = next(row for row in self.rows if row["type"] == "native_start")
        teammate = {**leader, "type": TEAMMATE_PREPARATION, "server_tick": 2, "uid": 22, "character_id": 8,
                    "leader_uid": 21, "leader_character_id": 7, "group_verified": True, "group_member_uids": [21, 22]}
        self.rows.insert(self.rows.index(start), teammate)
        self.rows[0]["boss_test_teammate"] = True
        start["boss_test_teammate"] = True
        self.rows[-1]["teammate_character_id"] = 8
        self.add_character_to_checkpoint_database(8, boss_test_teammate=True, teammate_character_id=8)
        return teammate

    def add_arena_standoff(self):
        self.add_boss_test_teammate()
        start = next(row for row in self.rows if row["type"] == "native_start")
        lead_preset, mate_preset, boss_pos = [22674, 23408, 1870], [22734, 23408, 1870], [22704, 23408, 1870]
        start["character_position"] = lead_preset
        placement = event(STANDOFF_PREPARATION, server_tick=3, leader_uid=21, leader_character_id=7,
                          teammate_uid=22, teammate_character_id=8, boss_uid=40,
                          leader_preset_position=lead_preset, teammate_preset_position=mate_preset,
                          leader_position=lead_preset, teammate_position=mate_preset, boss_position=boss_pos,
                          leader_grounded=True, teammate_grounded=True, leader_alive=True, teammate_alive=True,
                          group_verified=True, kind="Cultist")
        self.rows.insert(self.rows.index(start), placement)
        return placement

    def add_opposite_arena_placement(self):
        certified = self.add_arena_standoff()
        lead = next(row for row in self.rows if row["type"] == COMBAT_PREPARATION)
        lead["native_mindflayer"]["position"] = certified["boss_position"]
        mate = next(row for row in self.rows if row["type"] == TEAMMATE_PREPARATION)
        mate.update(server_tick=certified["server_tick"], position=certified["teammate_position"],
                    preset_position=certified["teammate_preset_position"])
        start = next(row for row in self.rows if row["type"] == "native_start")
        start.update(alive=True, current_site="Dungeon(Cultist)")
        boss_seen = next(row for row in self.rows if row["type"] == "server_mindflayer_seen")
        boss_seen["health"] = 2000
        placement = event(OPPOSITE_PLACEMENT, reason="boss_shifted_before_position_confirmation",
                          server_tick=certified["server_tick"], boss_uid=certified["boss_uid"],
                          leader_position=certified["leader_position"], teammate_position=certified["teammate_position"],
                          boss_position=[22712, 23408, 1870])
        self.rows[self.rows.index(certified)] = placement
        return placement

    def add_character_to_checkpoint_database(self, character_id, **extra_identity):
        path = self.world / "saves/db.sqlite"
        database = sqlite3.connect(path)
        database.execute("INSERT INTO character VALUES (?)", (character_id,))
        database.commit()
        database.close()
        summary_path = self.trace_path.with_name("session.json")
        summary = json.loads(summary_path.read_text(encoding="utf-8"))
        summary["identity"].update(save_fingerprint=checkpoint_fingerprint(path), **extra_identity)
        write(self.world / "playthrough-identity.json", summary["identity"])
        write(summary_path, summary)

    def test_checkpoint_finish_requires_only_the_resumed_native_kill_and_exit(self):
        self.setup_checkpoint()
        result = self.run_checkpoint_audit()
        self.assertTrue(result["passed"], result["missing"])
        self.assertEqual(result["stage"], "checkpoint-final")
        self.assertEqual(result["measurements"], {"boss_death_tick": 11, "inner_portal_tick": 12,
                                                  "outer_portal_tick": 13, "return_tick": 14,
                                                  "return_health": 8, "return_position": [58, 82, 170],
                                                  "world_id": 50, "generation": 134, "character_id": 7})

    def test_boss_test_finish_uses_stock_preparation_and_both_native_exits(self):
        self.setup_boss_test()
        result = self.run_checkpoint_audit()
        self.assertTrue(result["passed"], result["missing"])
        self.assertEqual(result["mode"], "combat-test")
        self.assertEqual(result["measurements"]["prepared_healing_potions"], 8)
        self.assertEqual(result["measurements"]["mindflayer_at_preparation"]["health"], 2000)
        self.assertEqual(result["measurements"]["boss_death_tick"], 11)
        self.assertEqual(result["measurements"]["return_health"], 8)
        self.rows = [row for row in self.rows if row.get("portal_uid") != 45]
        result = self.run_checkpoint_audit()
        self.assertTrue(result["checks"]["combat_test_prepared"])
        self.assertTrue(result["checks"]["player_boss_kill"])
        self.assertFalse(result["checks"]["returned_alive"])

    def test_native_teammate_fixture_requires_lead_owned_kill_and_saved_pair(self):
        self.add_boss_test_teammate()
        result = self.run_checkpoint_audit()
        self.assertTrue(result["passed"], result["missing"])
        self.assertEqual(result["auxiliary_mode"], "native-teammate")
        self.assertEqual(result["measurements"]["teammate_character_id"], 8)
        self.assertEqual(result["measurements"]["native_group_member_uids"], [21, 22])

        death = next(row for row in self.rows if row["type"] == "server_death")
        death["attacker"] = 22
        result = self.run_checkpoint_audit()
        self.assertTrue(result["checks"]["native_teammate_prepared"])
        self.assertFalse(result["checks"]["player_boss_kill"])
        death["attacker"] = 21

        self.rows[-1]["teammate_character_id"] = 9
        self.assertFalse(self.run_checkpoint_audit()["checks"]["normal_save"])
        self.rows[-1]["teammate_character_id"] = 8
        self.add_character_to_checkpoint_database(9)
        result = self.run_checkpoint_audit()
        self.assertTrue(result["checks"]["returned_alive"])
        self.assertFalse(result["checks"]["normal_save"])

    def test_native_teammate_fixture_rejects_unverified_group_and_reused_identity(self):
        teammate = self.add_boss_test_teammate()
        index = self.rows.index(teammate)
        for changes in ({"group_verified": False}, {"group_member_uids": [21, 22, 23]}, {"uid": 21},
                        {"character_id": 7}, {"server_tick": 20}):
            with self.subTest(changes=changes):
                self.rows[index] = {**teammate, **changes}
                result = self.run_checkpoint_audit()
                self.assertFalse(result["checks"]["native_teammate_prepared"])
                self.assertFalse(result["checks"]["normal_save"])
        self.rows[index] = teammate
        self.rows.insert(index, teammate.copy())
        self.assertFalse(self.run_checkpoint_audit()["checks"]["native_teammate_prepared"])

    def test_teammate_firebomb_support_requires_stock_staff_in_inactive_slot(self):
        teammate = self.add_boss_test_teammate()
        result = self.run_checkpoint_audit()
        self.assertTrue(result["passed"], result["missing"])
        self.assertNotIn("support_mode", result)

        teammate.update(reserve_staff=BOSS_TEST_RESERVE_STAFF, reserve_staff_slot="InactiveMainhand")
        result = self.run_checkpoint_audit()
        self.assertTrue(result["passed"], result["missing"])
        self.assertEqual(result["support_mode"], "stock-firebomb-support")
        self.assertEqual(result["measurements"]["teammate_reserve_staff"], BOSS_TEST_RESERVE_STAFF)

        teammate["reserve_staff_slot"] = "ActiveMainhand"
        result = self.run_checkpoint_audit()
        self.assertFalse(result["checks"]["native_teammate_prepared"])
        self.assertNotIn("support_mode", result)
        teammate.update(reserve_staff="custom.staff", reserve_staff_slot="InactiveMainhand")
        self.assertFalse(self.run_checkpoint_audit()["checks"]["native_teammate_prepared"])

    def test_stock_jewelry_profile_requires_the_three_native_slots_on_both_roles(self):
        teammate = self.add_boss_test_teammate()
        baseline = self.run_checkpoint_audit()
        self.assertTrue(baseline["passed"], baseline["missing"])
        start = next(row for row in self.rows if row["type"] == "native_start")
        leader = next(row for row in self.rows if row["type"] == COMBAT_PREPARATION)
        stock_with_jewelry = [*BOSS_TEST_EQUIPMENT.values(), *BOSS_TEST_JEWELRY.values()]
        jewelry_rows = [{"slot": slot, "definition": f'Simple("{asset}")', "amount": 1}
                        for slot, asset in BOSS_TEST_JEWELRY.items()]
        leader["equipped"] = stock_with_jewelry
        start["inventory"]["equipped"].extend(jewelry_rows)
        result = self.run_checkpoint_audit()
        self.assertTrue(result["checks"]["combat_test_prepared"])
        self.assertFalse(result["checks"]["native_teammate_prepared"])

        teammate["equipped"] = stock_with_jewelry
        self.assertFalse(self.run_checkpoint_audit()["checks"]["native_teammate_prepared"])
        teammate["native_equipped"] = [row.copy() for row in start["inventory"]["equipped"]]
        result = self.run_checkpoint_audit()
        self.assertTrue(result["passed"], result["missing"])
        self.assertEqual(result["measurements"]["lead_prepared_jewelry"], BOSS_TEST_JEWELRY)
        self.assertEqual(result["measurements"]["teammate_prepared_jewelry"], BOSS_TEST_JEWELRY)

        teammate["native_equipped"][-1]["slot"] = "Armor(Ring1)"
        self.assertFalse(self.run_checkpoint_audit()["checks"]["native_teammate_prepared"])
        start["inventory"]["equipped"][-1]["definition"] = 'Simple("common.items.armor.misc.ring.gold")'
        self.assertFalse(self.run_checkpoint_audit()["checks"]["combat_test_prepared"])

    def test_cardinal_npc_profile_requires_exact_native_armor_on_both_roles(self):
        teammate = self.add_boss_test_teammate()
        legacy = self.run_checkpoint_audit()
        self.assertTrue(legacy["passed"], legacy["missing"])
        self.assertNotIn("armor_mode", legacy)

        start = next(row for row in self.rows if row["type"] == "native_start")
        leader = next(row for row in self.rows if row["type"] == COMBAT_PREPARATION)
        cardinal_assets = list(BOSS_TEST_CARDINAL_PROFILE.values())
        cardinal_items = [{"slot": slot, "definition": f'Simple("{asset}")', "amount": 1}
                          for slot, asset in BOSS_TEST_CARDINAL_PROFILE.items()]
        leader["equipped"] = cardinal_assets
        start["inventory"]["equipped"] = cardinal_items
        result = self.run_checkpoint_audit()
        self.assertTrue(result["checks"]["combat_test_prepared"])
        self.assertFalse(result["checks"]["native_teammate_prepared"])
        self.assertNotIn("armor_mode", result)

        teammate["equipped"] = cardinal_assets
        self.assertFalse(self.run_checkpoint_audit()["checks"]["native_teammate_prepared"])
        teammate["native_equipped"] = [row.copy() for row in cardinal_items]
        result = self.run_checkpoint_audit()
        self.assertTrue(result["passed"], result["missing"])
        self.assertEqual(result["armor_mode"], "native-cardinal-armor")
        self.assertEqual(result["measurements"]["lead_prepared_cardinal_armor"], BOSS_TEST_CARDINAL_ARMOR)
        self.assertEqual(result["measurements"]["teammate_prepared_cardinal_armor"], BOSS_TEST_CARDINAL_ARMOR)

        chest = next(row for row in teammate["native_equipped"] if row["slot"] == "Armor(Chest)")
        chest["definition"] = f'Simple("{BOSS_TEST_EQUIPMENT["Armor(Chest)"]}")'
        self.assertFalse(self.run_checkpoint_audit()["checks"]["native_teammate_prepared"])
        mixed_assets = [BOSS_TEST_EQUIPMENT["Armor(Chest)"] if asset == BOSS_TEST_CARDINAL_ARMOR["Armor(Chest)"]
                        else asset for asset in cardinal_assets]
        leader["equipped"] = mixed_assets
        self.assertFalse(self.run_checkpoint_audit()["checks"]["combat_test_prepared"])

    def test_arena_standoff_requires_same_native_boss_and_preserves_finish_checks(self):
        self.add_arena_standoff()
        result = self.run_checkpoint_audit()
        self.assertTrue(result["passed"], result["missing"])
        self.assertEqual(result["placement_mode"], "arena-standoff")
        self.assertEqual(result["measurements"]["standoff_pair_distance"], 60)
        for row in self.rows:
            if row.get("uid") == 40:
                row["uid"] = 41
            if row.get("target_uid") == 40:
                row["target_uid"] = 41
        original_prep = next(row for row in self.rows if row["type"] == COMBAT_PREPARATION)
        self.assertEqual(original_prep["native_mindflayer"]["uid"], 40)
        result = self.run_checkpoint_audit()
        self.assertTrue(result["checks"]["arena_standoff_prepared"])
        self.assertFalse(result["checks"]["player_boss_kill"])

    def test_arena_standoff_rejects_invalid_spread_or_gameplay_before_placement(self):
        placement = self.add_arena_standoff()
        index = self.rows.index(placement)
        for mate_position in ([22729, 23408, 1870], [22674, 23447, 1870]):
            with self.subTest(mate_position=mate_position):
                self.rows[index] = {**placement, "teammate_position": mate_position,
                                    "teammate_preset_position": mate_position}
                result = self.run_checkpoint_audit()
                self.assertFalse(result["checks"]["arena_standoff_prepared"])
                self.assertFalse(result["checks"]["player_boss_kill"])
        self.rows[index] = placement
        self.rows.insert(index, event("native_boss_teammate_action_started", server_tick=3, uid=22, action="primary"))
        result = self.run_checkpoint_audit()
        self.assertTrue(result["checks"]["native_teammate_prepared"])
        self.assertFalse(result["checks"]["arena_standoff_prepared"])

    def test_opposite_arena_placement_preserves_full_health_boss_proof(self):
        placement = self.add_opposite_arena_placement()
        result = self.run_checkpoint_audit()
        self.assertTrue(result["passed"], result["missing"])
        self.assertEqual(result["placement_mode"], "opposite-arena-placement")
        self.assertEqual(result["measurements"]["standoff_teammate_distance"], 22)
        self.assertNotIn("arena_standoff_prepared", result["checks"])

        seen = next(row for row in self.rows if row["type"] == "server_mindflayer_seen")
        seen["health"] = 1999
        result = self.run_checkpoint_audit()
        self.assertFalse(result["checks"]["opposite_arena_placement_prepared"])
        self.assertFalse(result["checks"]["player_boss_kill"])
        placement["boss_health"] = 2000
        self.assertTrue(self.run_checkpoint_audit()["passed"])

    def test_opposite_arena_placement_rejects_disagreement_with_native_group(self):
        placement = self.add_opposite_arena_placement()
        placement["teammate_position"] = [22733, 23408, 1870]
        result = self.run_checkpoint_audit()
        self.assertTrue(result["checks"]["native_teammate_prepared"])
        self.assertFalse(result["checks"]["opposite_arena_placement_prepared"])

    def test_boss_test_rejects_missing_or_unverified_native_preparation(self):
        prep = self.setup_boss_test()
        for changes in ({"grounded": False}, {"position": [10, 10, 10]},
                        {"potion": {"definition": BOSS_TEST_POTION, "amount": 9}}, {"server_tick": 12}):
            with self.subTest(changes=changes):
                index = self.rows.index(prep)
                self.rows[index] = {**prep, **changes}
                result = self.run_checkpoint_audit()
                self.assertFalse(result["checks"]["combat_test_prepared"], result)
                self.assertFalse(result["checks"]["player_boss_kill"])
                self.rows[index] = prep
        self.rows.remove(prep)
        self.assertFalse(self.run_checkpoint_audit()["checks"]["combat_test_prepared"])

    def test_boss_test_rejects_unmarked_preparation_and_unrelated_fork(self):
        self.setup_boss_test()
        marker = self.world / ".boss-test-fork.json"
        fork = json.loads(marker.read_text(encoding="utf-8"))
        write(marker, {**fork, "world_id": 99})
        self.assertFalse(self.run_checkpoint_audit()["checks"]["combat_test_prepared"])
        self.rows[0]["boss_test_start"] = False
        next(row for row in self.rows if row["type"] == "native_start")["boss_test_start"] = False
        self.assertFalse(self.run_checkpoint_audit()["checks"]["checkpoint_loaded"])

    def test_fresh_world_audit_rejects_combat_test_preparation(self):
        self.rows.insert(3, event(COMBAT_PREPARATION))
        result = self.run_audit()
        self.assertFalse(result["checks"]["fresh_world"])
        self.assertIn("combat test fork", result["missing"]["fresh_world"])

    def test_only_explicit_alternate_profile_can_coexist_with_other_native_characters(self):
        database = sqlite3.connect(self.world / "saves/db.sqlite")
        database.execute("INSERT INTO character VALUES (8)")
        database.commit()
        database.close()
        self.setup_checkpoint()
        result = self.run_checkpoint_audit()
        self.assertFalse(result["checks"]["normal_save"])

        self.setup_checkpoint(alternate=True)
        result = self.run_checkpoint_audit()
        self.assertTrue(result["passed"], result["missing"])
        self.assertIs(result["measurements"]["alternate_profile"], True)

        self.rows[0]["fresh_character_requested"] = True
        self.assertFalse(self.run_checkpoint_audit()["checks"]["checkpoint_loaded"])
        del self.rows[0]["fresh_character_requested"]

        database = sqlite3.connect(self.world / "saves/db.sqlite")
        database.execute("DELETE FROM character WHERE character_id = 7")
        database.commit()
        database.close()
        self.setup_checkpoint(alternate=True)
        result = self.run_checkpoint_audit()
        self.assertTrue(result["checks"]["checkpoint_loaded"])
        self.assertFalse(result["checks"]["normal_save"])

    def test_checkpoint_rejects_death_between_kill_and_escape(self):
        self.setup_checkpoint()
        exit_index = next(index for index, row in enumerate(self.rows) if row["type"] == "server_return")
        self.rows.insert(exit_index, event("server_death", server_tick=13, uid=21, attacker=41,
                                           mindflayer=False, health=0, position=[55, 80, 335]))
        result = self.run_checkpoint_audit()
        self.assertTrue(result["checks"]["player_boss_kill"])
        self.assertFalse(result["checks"]["returned_alive"])
        self.assertFalse(result["passed"])

    def test_checkpoint_rejects_mismatched_or_open_world_even_with_valid_combat(self):
        self.setup_checkpoint()
        lock = self.world / "playthrough-active.lock"
        lock.touch()
        result = self.run_checkpoint_audit()
        self.assertTrue(result["checks"]["returned_alive"])
        self.assertFalse(result["checks"]["normal_save"])
        self.assertFalse(result["passed"])
        lock.unlink()
        (self.world / "map.bin").write_bytes(b"different fixture map")
        result = self.run_checkpoint_audit()
        self.assertFalse(result["checks"]["normal_save"])
        self.assertFalse(result["passed"])

    def test_saved_strategy_error_preserves_custody_without_qualifying_its_events(self):
        self.record_saved_strategy_error()
        self.record_clean_resume([])
        result = self.run_audit()
        self.assertTrue(result["checks"]["fresh_world"], result["missing"])
        self.assertTrue(result["checks"]["normal_save"], result["missing"])
        for check in ("native_progression", "player_boss_kill", "returned_alive", "shared_core", "shared_tag"):
            self.assertFalse(result["checks"][check], check)
        self.assertEqual(result["measurements"]["confirmed_core_moves"], 0)

    def test_clean_resume_can_qualify_after_saved_strategy_error(self):
        first_summary = self.record_saved_strategy_error()
        self.record_clean_resume(self.rows[4:-1])
        result = self.run_audit()
        self.assertTrue(result["passed"], result["missing"])
        self.assertEqual(result["measurements"]["confirmed_core_moves"], 1)
        summary = json.loads(first_summary.read_text(encoding="utf-8"))
        write(first_summary, {**summary, "progress": {"passed": False}})
        self.assertFalse(self.run_audit()["checks"]["normal_save"])

    def test_terminal_native_session_must_exit_normally_and_prove_finish(self):
        self.record_clean_resume([])
        result = self.run_audit()
        self.assertTrue(result["checks"]["normal_save"], result["missing"])
        self.assertFalse(result["checks"]["player_boss_kill"])
        self.assertFalse(result["checks"]["returned_alive"])
        following = self.exit_path.parent.with_name("iteration-002") / "exit.json"
        record = json.loads(following.read_text(encoding="utf-8"))
        write(following, {**record, "returncode": 2})
        summary_path = following.parent / "session/session.json"
        summary = json.loads(summary_path.read_text(encoding="utf-8"))
        write(summary_path, {**summary, "progress": {"passed": False, "error": "terminal strategy error"}})
        result = self.run_audit()
        self.assertFalse(result["checks"]["normal_save"])
        self.assertFalse(result["passed"])

    def test_progress_summary_does_not_substitute_for_kill_or_return(self):
        self.rows = [row for row in self.rows if row["type"] not in {"server_death", "server_return"}]
        result = self.run_audit()
        self.assertFalse(result["passed"])
        self.assertFalse(result["checks"]["player_boss_kill"])
        self.assertFalse(result["checks"]["returned_alive"])

    def test_review_rejects_other_killer_and_mismatched_reroute(self):
        next(row for row in self.rows if row["type"] == "server_death")["attacker"] = 42
        next(row for row in self.rows if row["type"] == "route_candidate_rejected")["next_candidate_id"] = 3
        result = self.run_audit()
        self.assertFalse(result["passed"])
        self.assertFalse(result["checks"]["player_boss_kill"])
        self.assertFalse(result["checks"]["shared_tag"])

    def test_review_rejects_world_swap_and_return_without_native_portal(self):
        (self.world / "map.bin").write_bytes(b"different fixture map")
        self.rows = [row for row in self.rows if row["type"] != "native_portal_transition"]
        result = self.run_audit()
        self.assertFalse(result["passed"])
        self.assertFalse(result["checks"]["fresh_world"])
        self.assertFalse(result["checks"]["returned_alive"])

    def test_save_requires_final_native_flush_for_the_same_character(self):
        closed = self.rows[-1]
        for changes in ({"save_flushed": False}, {"character_id": 8}):
            with self.subTest(changes=changes):
                self.rows[-1] = {**closed, **changes}
                result = self.run_audit()
                self.assertFalse(result["passed"])
                self.assertFalse(result["checks"]["normal_save"])

    def test_escape_portal_and_return_cannot_follow_a_restart(self):
        start = next(row for row in self.rows if row["type"] == "native_start")
        portals = [row for row in self.rows if row["type"] == "native_portal_transition"]
        returned = next(row for row in self.rows if row["type"] == "server_return")
        for before, after in (([], [*portals, returned]), (portals, [returned])):
            with self.subTest(before=before):
                sessions = [Session({"iteration": 1}, {}, {}, [start, *before]),
                            Session({"iteration": 2}, {}, {}, [start, *after])]
                with self.assertRaisesRegex(ValueError, "same session"):
                    verify_return(sessions, [(1, 11)], {"return_radius": 24})
        sessions = [Session({"iteration": 1}, {}, {}, [start]),
                    Session({"iteration": 2}, {}, {}, [start, *portals, returned])]
        verify_return(sessions, [(1, 11), (2, 11)], {"return_radius": 24})

    def test_surface_return_requires_grounding_and_outer_portal_landing_area(self):
        index = next(index for index, row in enumerate(self.rows) if row["type"] == "server_return")
        returned = self.rows[index]
        airborne = {key: value for key, value in returned.items() if key != "grounded"}
        for invalid in (airborne, {**returned, "position": [10, 10, 170]},
                        {**returned, "position": [58, 82, 109]}):
            with self.subTest(invalid=invalid):
                self.rows[index] = invalid
                result = self.run_audit()
                self.assertTrue(result["checks"]["player_boss_kill"], result["missing"])
                self.assertFalse(result["checks"]["returned_alive"])

    def test_surface_return_requires_both_native_exit_portals(self):
        self.rows = [row for row in self.rows if row.get("portal_uid") != 45]
        result = self.run_audit()
        self.assertTrue(result["checks"]["player_boss_kill"], result["missing"])
        self.assertFalse(result["checks"]["returned_alive"])

    def test_supplies_can_precede_dungeon_entry_in_a_later_session(self):
        start = next(row for row in self.rows if row["type"] == "native_start")
        supplies = [row for row in self.rows if row["type"] in {"native_collect_requested", "server_supply"}]
        dungeon = next(row for row in self.rows if row["type"] == "server_dungeon_site")
        sessions = [Session({"iteration": 1}, {}, {}, [start, *supplies]),
                    Session({"iteration": 2}, {}, {}, [start, dungeon])]
        self.assertEqual(progression(sessions), (2, dungeon["server_tick"]))

    def retain_committed_wal(self):
        database = self.world / "saves/db.sqlite"
        wal = database.with_name(database.name + "-wal")
        connection = sqlite3.connect(database)
        try:
            connection.execute("UPDATE character SET character_id = 8")
            connection.commit()
            connection.execute("PRAGMA journal_mode=WAL")
            connection.execute("PRAGMA wal_autocheckpoint=0")
            connection.execute("UPDATE character SET character_id = 7")
            connection.commit()
            original_database, original_wal = database.read_bytes(), wal.read_bytes()
        finally:
            connection.close()
        # Keep the committed pre-checkpoint bytes as a closed fixture, with ID 7 only in the WAL.
        database.write_bytes(original_database)
        wal.write_bytes(original_wal)
        custody = world_digests(self.world, "after")
        record = json.loads(self.exit_path.read_text(encoding="utf-8"))
        write(self.exit_path, {**record, **custody})
        return wal, custody

    def test_save_reads_committed_wal_without_changing_native_files(self):
        wal, custody = self.retain_committed_wal()
        result = self.run_audit()
        self.assertTrue(result["passed"], result["missing"])
        self.assertEqual(world_digests(self.world, "after"), custody)
        self.assertFalse(wal.with_name("db.sqlite-shm").exists())

    def test_save_leaves_absent_or_empty_native_wal_and_shm_untouched(self):
        database = self.world / "saves/db.sqlite"
        connection = sqlite3.connect(database)
        try:
            self.assertEqual(connection.execute("PRAGMA journal_mode=WAL").fetchone(), ("wal",))
        finally:
            connection.close()
        record = json.loads(self.exit_path.read_text(encoding="utf-8"))
        write(self.exit_path, {**record, **world_digests(self.world, "after")})
        original = digest(database)
        wal = database.with_name(database.name + "-wal")
        shm = database.with_name(database.name + "-shm")
        for empty in (False, True):
            with self.subTest(empty=empty):
                if empty:
                    wal.write_bytes(b"")
                result = self.run_audit()
                self.assertTrue(result["passed"], result["missing"])
                self.assertEqual(digest(database), original)
                self.assertEqual(wal.is_file(), empty)
                if empty:
                    self.assertEqual(wal.read_bytes(), b"")
                self.assertFalse(shm.exists())

    def test_legacy_save_requires_wal_checkpoint_bound_to_same_database(self):
        wal, custody = self.retain_committed_wal()
        record = json.loads(self.exit_path.read_text(encoding="utf-8"))
        del record["wal_sha256_before"], record["wal_sha256_after"]
        write(self.exit_path, record)
        checkpoint = self.exit_path.with_name("wal-checkpoint.json")
        metadata = {"run_id": self.run_id, "database_sha256": custody["database_sha256_after"],
                    "wal_sha256": custody["wal_sha256_after"], "wal_bytes": wal.stat().st_size}
        write(checkpoint, metadata)
        result = self.run_audit()
        self.assertTrue(result["passed"], result["missing"])
        for changes in ({"database_sha256": "1" * 64}, {"wal_sha256": "2" * 64}):
            with self.subTest(changes=changes):
                write(checkpoint, {**metadata, **changes})
                result = self.run_audit()
                self.assertFalse(result["checks"]["fresh_world"])
                self.assertFalse(result["checks"]["normal_save"])
        self.assertEqual(world_digests(self.world, "after"), custody)
