"""Exercise the real C++ application DLL; this is NOT Veloren game acceptance."""
import argparse
import ctypes as C
import hashlib
import json
import math
from pathlib import Path


class View(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("size", "version", "flags", "blocked")] + [
        (n, C.c_uint64) for n in ("world", "uid", "leader_uid", "target_uid", "tick", "now_ns", "sampled_ns")
    ] + [(n, C.c_double * 3) for n in ("position", "leader", "target")] + [("health", C.c_double), ("target_health", C.c_double)]


class Event(C.Structure):
    _fields_ = [("size", C.c_uint32), ("kind", C.c_uint32)] + [
        (n, C.c_uint64) for n in ("id", "world", "uid", "actor_uid", "deadline_tick")
    ] + [("goal", C.c_double * 3)]


class Memory(C.Structure):
    _fields_ = [(n, C.c_uint64) for n in ("world", "uid", "leader_uid", "event_id", "action_id", "pending")] + [
        ("last_event", Event), ("last_position", C.c_double * 3)
    ] + [(n, C.c_uint32) for n in ("mode", "owner", "online", "unknown", "actions", "stalls", "turns", "initialized")]


class Command(C.Structure):
    _fields_ = [("size", C.c_uint32), ("kind", C.c_uint32)] + [
        (n, C.c_uint64) for n in ("id", "order_id", "target_uid")
    ] + [("direction", C.c_double * 3), ("jump", C.c_uint32), ("owner", C.c_uint32)]


def clone(x):
    return type(x).from_buffer_copy(bytes(x))


def load(path):
    dll = C.CDLL(str(path.resolve()))
    dll.vt_abi.restype = C.c_uint64
    dll.vt_init.argtypes = [C.POINTER(View), C.POINTER(Memory)]
    dll.vt_apply.argtypes = [C.POINTER(View), C.POINTER(Event), C.POINTER(Memory)]
    dll.vt_choose.argtypes = [C.c_uint32, C.POINTER(View), C.POINTER(Memory), C.POINTER(Command)]
    dll.vt_result.argtypes = [C.POINTER(Memory), C.c_uint64, C.c_uint32]
    for name in ("vt_init", "vt_apply", "vt_choose", "vt_result"):
        getattr(dll, name).restype = C.c_uint32
    return dll


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--policy", type=Path, required=True)
    p.add_argument("--out", type=Path, required=True)
    args = p.parse_args()
    if args.out.exists():
        raise SystemExit("Never overwrite evidence")
    dll = load(args.policy)
    checks = []

    def check(name, condition):
        checks.append({"check": name, "passed": bool(condition)})
        if not condition:
            raise AssertionError(name)

    def view():
        v = View(size=C.sizeof(View), version=1, flags=15, world=42, uid=10,
                 leader_uid=20, tick=100, now_ns=1000000000, sampled_ns=999000000,
                 health=100)
        v.position[:] = [0, 0, 100]
        v.leader[:] = [5, 0, 100]
        return v

    def event(kind, ident=1):
        e = Event(size=C.sizeof(Event), kind=kind, id=ident, world=42, uid=10,
                  actor_uid=20, deadline_tick=200)
        e.goal[:] = [0, 5, 100]
        return e

    def init(v):
        m = Memory()
        check("initialize", dll.vt_init(C.byref(v), C.byref(m)) == 0)
        return m

    def apply(v, e, m):
        return dll.vt_apply(C.byref(v), C.byref(e), C.byref(m))

    def choose(v, m, policy=0):
        before = clone(m)
        replay = clone(m)
        a, b = Command(), Command()
        rc = dll.vt_choose(policy, C.byref(v), C.byref(m), C.byref(a))
        rc2 = dll.vt_choose(policy, C.byref(v), C.byref(replay), C.byref(b))
        check("deterministic-command-and-memory", rc == rc2 and bytes(a) == bytes(b) and bytes(m) == bytes(replay))
        if rc:
            check("rejected-choice-preserves-memory", bytes(before) == bytes(m))
        return rc, a

    def receipt(m, c, result=1):
        check("native-result-api", dll.vt_result(C.byref(m), c.id, result) == 0)

    def rejected(v, e, m, expected, name):
        before = bytes(m)
        check(name, apply(v, e, m) == expected and before == bytes(m))

    try:
        check("layouts", [C.sizeof(t) for t in (View, Event, Memory, Command)] == [160, 72, 176, 64])
        check("application-abi", dll.vt_abi() == (1 << 48 | 160 << 32 | 176 << 16 | 64))
        for policy in (0, 1):
            v = view()
            m = init(v)
            e = event(1)
            check("follow-order", apply(v, e, m) == 0)
            rejected(v, e, m, 2, "same-event-is-deduplicated")
            conflict = clone(e)
            conflict.goal[0] = 1
            rejected(v, conflict, m, 3, "same-id-parameter-conflict")
            rc, c = choose(v, m, policy)
            check("follow-direction", rc == 0 and c.kind == 1 and c.direction[0] == 1 and c.direction[1] == 0)
            check("bounded-unit-vector", math.isclose(sum(x*x for x in c.direction), 1))
            rejected(v, event(7, 2), m, 7, "takeover-refuses-active-action")
            rc, _ = choose(v, m, policy)
            check("pending-blocks-dispatch", rc == 7)
            receipt(m, c)
            v.leader[0] = 1
            rc, c = choose(v, m, policy)
            check("follow-near-leader-stops", rc == 0 and c.kind == 0)
            receipt(m, c)

            for kind in (2, 3):
                v.flags |= 16
                v.target_uid = 30
                v.target_health = 30
                v.target[:] = [1, 0, 100]
                check("assist-support-order", apply(v, event(kind, kind), m) == 0)
                rc, c = choose(v, m, policy)
                check("authorized-hostile-attack", rc == 0 and c.kind == 2 and c.target_uid == 30)
                receipt(m, c)
            v.flags &= ~16
            check("replacement-order", apply(v, event(4, 4), m) == 0)
            rc, c = choose(v, m, policy)
            check("replacement-goal-direction", rc == 0 and c.kind == 1 and c.direction[1] == 1)
            receipt(m, c)
            check("interrupt-order", apply(v, event(5, 5), m) == 0)
            rc, c = choose(v, m, policy)
            check("interrupt-stops", rc == 0 and c.kind == 0)
            receipt(m, c)

            check("fresh-move", apply(v, event(4, 6), m) == 0)
            v.flags = 1
            check("actual-disconnect-event", apply(v, event(6, 7), m) == 0)
            rc, c = choose(v, m, policy)
            check("disconnected-stops", rc == 0 and c.kind == 0)
            receipt(m, c)
            rejected(v, event(1, 8), m, 5, "offline-order-rejected")
            v.flags = 15
            rc, c = choose(v, m, policy)
            check("reconnect-does-not-resume-old-order", rc == 0 and c.kind == 0)
            receipt(m, c)
            check("new-order-after-reconnect", apply(v, event(1, 8), m) == 0)

            check("takeover", apply(v, event(7, 9), m) == 0)
            actions = m.actions
            rc, c = choose(v, m, policy)
            check("manual-has-no-agent-dispatch", rc == 0 and c.owner == 0 and c.id == 0 and m.actions == actions)
            rejected(v, event(4, 10), m, 5, "manual-rejects-agent-orders")
            check("return", apply(v, event(8, 10), m) == 0)
            rc, c = choose(v, m, policy)
            check("return-requires-fresh-task", rc == 0 and c.kind == 0 and c.owner == 1 and m.actions == actions+1)
            receipt(m, c)
            check("order-after-return", apply(v, event(4, 11), m) == 0)
            rc, c = choose(v, m, policy)
            receipt(m, c, 2)
            rejected(v, event(5, 12), m, 7, "unknown-blocks-even-new-orders")
            rc, _ = choose(v, m, policy)
            check("unknown-blocks-new-execution", rc == 7)
            before = bytes(m)
            check("foreign-result-rejected", dll.vt_result(C.byref(m), c.id+1, 1) == 3 and before == bytes(m))
            receipt(m, c, 0)
            check("explicit-native-reconciliation", m.pending == 0 and m.unknown == 0)

        v = view()
        m = init(v)
        for field, val, expected in (("world", 43, 5), ("uid", 11, 5), ("actor_uid", 99, 5),
                                     ("deadline_tick", 99, 4), ("id", 0, 1), ("kind", 9, 1)):
            e = event(1)
            setattr(e, field, val)
            rejected(v, e, m, expected, "bad-event-"+field)
        e = event(1)
        e.goal[0] = float("nan")
        rejected(v, e, m, 1, "nonfinite-event")
        check("valid-event", apply(v, event(1, 5), m) == 0)
        rejected(v, event(5, 4), m, 4, "reordered-event")
        for field, val in (("version", 2), ("flags", 32), ("blocked", 256), ("health", -1),
                           ("sampled_ns", 1000000001), ("sampled_ns", 1), ("uid", 20)):
            bad = clone(v)
            setattr(bad, field, val)
            rejected(bad, event(1, 6), m, 1, "bad-view-"+field)
        bad = clone(v)
        bad.world += 1
        rc, _ = choose(bad, m)
        check("cross-world-choice", rc == 5)
        v.blocked = 255
        rc, c = choose(v, m)
        check("all-blocked-stops", rc == 0 and c.kind == 0)
        receipt(m, c)
        v.blocked = 0
        v.flags = 0
        rc, c = choose(v, m)
        check("dead-stops", rc == 0 and c.kind == 0)
        receipt(m, c)
        v.flags = 15
        m.actions = 4096
        m.action_id = 4096
        rc, _ = choose(v, m)
        check("action-budget-is-hard", rc == 6)
        check("null-inputs", dll.vt_init(None, C.byref(m)) == 1 and dll.vt_choose(0, C.byref(v), C.byref(m), None) == 1)
        status = "passed"
    except Exception:
        status = "failed"
        raise
    finally:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps({"schema":"veloren-teammate-policy-checks-v1", "status":status,
            "qualification":"C++ application policy and protocol only; no game or response qualification",
            "policy_sha256":hashlib.sha256(args.policy.read_bytes()).hexdigest(), "checks":checks}, indent=2), "utf-8")
        print(f"V05 policy: {sum(c['passed'] for c in checks)}/{len(checks)} checks")


if __name__ == "__main__":
    main()
