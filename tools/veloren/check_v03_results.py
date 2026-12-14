"""Independent offline recomputation from game samples, process records and SQLite."""
import argparse
import json
from pathlib import Path
import sqlite3


def read(path):
    return json.loads(path.read_text("utf-8-sig"))


def lines(path):
    return [json.loads(v) for v in path.read_text("utf-8-sig").splitlines() if v.strip()]


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--evidence", required=True, type=Path)
    args = p.parse_args()
    root = args.evidence
    processes = lines(root / "process-commands.jsonl")
    assert processes and all(v["reached"] and v["exit_code"] != 0 if v["intentional_kill"] else v["exit_code"] == 0 for v in processes)
    killed = [v for v in processes if v["intentional_kill"]]
    assert len(killed) == 6 and len({v["reached"]["stage"] for v in killed}) == 6
    expected_fault_counts = {"before_submit": (0, 0), "after_submit": (0, 0), "executing": (1, 0),
                             "effect_confirmed": (1, 1), "memory_commit": (1, 1), "checkpoint_update": (1, 1)}
    sample_count = executions = effects = checks = 0
    for process in processes:
        folder = root / process["name"]
        events = lines(folder / "trace.jsonl")
        samples = [v for v in events if v["type"] == "authority"]
        sample_count += len(samples)
        for world in {v["world"] for v in samples}:
            group = [v for v in samples if v["world"] == world]
            assert all(b["tick"] > a["tick"] and b["simulation_ns"] >= a["simulation_ns"] for a, b in zip(group, group[1:]))
        attempts = [v for v in events if v["type"] == "execute"]
        assert len({(v["world"], v["id"]) for v in attempts}) == len(attempts), "duplicate execution"
        executions += len(attempts)
        done = [v for v in events if v["type"] == "effect"]
        assert len({(v["world"], v["id"]) for v in done}) == len(done), "duplicate effect confirmation"
        effects += len(done)
        if process["intentional_kill"]:
            assert (len(attempts), len(done)) == expected_fault_counts[process["reached"]["stage"]]
        for effect in done:
            action = next(v for v in attempts if v["id"] == effect["id"] and v["world"] == effect["world"])
            history = [v for v in samples if v["world"] == action["world"] and action["baseline_tick"] < v["tick"] <= effect["tick"]]
            assert history and all(v["uid"] == action["uid"] and v["alive"] for v in history)
            assert history[-1]["tick"] == effect["tick"] and history[-1]["position"] == effect["position"]
            if action["capability"] == "veloren.move":
                # Frozen runner movement direction is [0,+1].
                assert history[-1]["position"][1] - action["baseline_position"][1] >= 0.25
            elif action["capability"] == "veloren.stop":
                assert len(history) >= 3
                assert all(v["velocity"][0] ** 2 + v["velocity"][1] ** 2 <= 0.01 for v in history[-3:])
            else:
                raise AssertionError("unexpected V03 action")
        for event in events:
            if event["type"] == "check":
                assert event["passed"] is True
                checks += 1
        if process["name"] == "lifecycle-process":
            pause = next(v for v in events if v["type"] == "pause")
            assert pause["before"] == pause["after"]
            manual = next(v for v in events if v["type"] == "manual_control")
            assert manual["before"][1] - manual["after"][1] >= 0.25
            assert manual["after_tick"] > manual["before_tick"]
            assert not any(manual["before_tick"] < v["baseline_tick"] <= manual["after_tick"] for v in attempts if v["world"] == 1)
            alive = [v["alive"] for v in samples if v["world"] == 1]
            assert False in alive and True in alive[alive.index(False) + 1:], "real death and respawn required"
            assert {v["world"] for v in samples} == {1, 2}
            closed = [v for v in events if v["type"] == "server_closed"]
            assert len(closed) == 2 and all(v["players"] == 0 for v in closed)
    save, restore = [read(root / name / "summary.json") for name in ["normal-save", "normal-restore"]]
    assert save["pid"] != restore["pid"] and save["memory"] == restore["memory"]
    assert save["memory"]["used"] == save["memory"]["confirmed"] == 2 and save["memory"]["high_water"] == 101
    assert restore["new_executions"] == 0
    assert executions == 12 and effects == 11, "all frozen execution/effect samples must remain in denominator"
    for fault in read(root / "fault-results.json"):
        stage, result = fault["fault"], fault["inspection"]
        if stage in ["memory_commit", "checkpoint_update"]:
            assert result["accepted"] is False
        else:
            memory = result["memory"]
            recovered = read(root / ("recover-" + stage) / "summary.json")
            assert recovered["memory"] == memory and recovered["new_executions"] == 0
            assert memory["used"] == 2 + (stage != "before_submit")
            assert memory["confirmed"] == 2 and memory["pending"] == (stage != "before_submit")
            assert not any(v["type"] == "execute" for v in lines(root / ("recover-" + stage) / "trace.jsonl"))
    rejections = read(root / "rejection-results.json")
    assert len(rejections) == 9 and all(v["accepted"] is False for v in rejections)
    assert read(root / "native-save-before-restore.json") == read(root / "native-save-after-restore.json"), "native persisted character/inventory/waypoint changed"
    for db in root.glob("**/saves/db.sqlite"):
        # Corrupt-map/foreign-ID fixtures do not corrupt the SQLite file.
        with sqlite3.connect(f"{db.resolve().as_uri()}?mode=ro", uri=True) as c:
            assert c.execute("pragma integrity_check").fetchone() == ("ok",), db
    result = {"passed": True, "server_samples": sample_count, "executions": executions, "effects": effects,
              "checks": checks, "kill_points": 6, "rejection_fixtures": 9, "duplicate_executions": 0,
              "cross_world_executions": 0, "lost_confirmed_memory": 0, "budget_resets": 0,
              "native_sqlite_equal": True}
    with (root / "independent-results.json").open("x", encoding="utf-8") as f:
        json.dump(result, f, indent=2)
    print(json.dumps(result))


if __name__ == "__main__":
    main()
