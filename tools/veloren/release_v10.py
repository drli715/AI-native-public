"""Run one bounded six-role session from the unpacked semantic release."""
import argparse
from contextlib import contextmanager
import json
import secrets
import shutil
from pathlib import Path

from cloud_v09 import ROOT, check_desktop, single_run, verify_package
from run_v03 import database
from run_v09 import atomic, digest, run_stage


def save_hashes(world):
    return {name: digest(world / name) for name in ("map.bin", "saves/db.sqlite")}


@contextmanager
def session_status(out):
    try:
        yield
    except BaseException as error:
        if (out / "status.json").exists():
            atomic(out / "status.json", {"phase": "stopped", "reason": str(error)})
        raise
    atomic(out / "status.json", {"phase": "closed"})


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("command", choices=("check", "start", "resume"))
    parser.add_argument("session", nargs="?", type=Path)
    parser.add_argument("--from-session", type=Path)
    args = parser.parse_args()
    if (args.command == "resume") != bool(args.from_session):
        parser.error("resume requires --from-session, start takes only a new session directory")
    if (args.command == "check") != (args.session is None):
        parser.error("check takes no directory, start and resume require a new session directory")
    verify_package()
    check_desktop()
    if args.command == "check":
        return
    out = args.session.resolve()
    frozen = json.loads((ROOT / "bin/binaries.json").read_text("utf-8-sig"))
    with single_run():
        previous = args.from_session.resolve() if args.from_session else None
        if previous:
            state = json.loads((previous / "session.json").read_text("utf-8"))
            if state["state"] != "closed":
                raise ValueError("Previous session must be closed")
            source = previous / "faults/world"
            if save_hashes(source) != state["save_sha256"]:
                raise ValueError("Closed native save differs from its receipt")
            if out.is_relative_to(previous):
                raise ValueError("Choose a sibling directory for the new session")
        out.mkdir(parents=True)
        orchestration = out / "orchestration"
        orchestration.mkdir()
        shutil.copyfile(Path(__file__).with_name("check_v09.py"), orchestration / "check_v09.py")
        shutil.copyfile(ROOT / "docs/veloren/STRESS_V09.lock.json", out / "acceptance-lock.json")
        binaries = (frozen, ROOT / "bin/veloren-agent-v09.exe",
                    ROOT / "bin/libnative_agent.dll", ROOT / "assets")
        generation = secrets.randbits(62) + 2
        with session_status(out):
            if not previous:
                run_stage(out, "prepare", ROOT / "seed/map.bin", generation - 1, *binaries)
                source = out / "prepare/world"
            roster = database(source)["character"]
            run_stage(out, "faults", source, generation, *binaries)
            after = database(out / "faults/world")["character"]
            if len(roster) != 6 or sorted(row[0] for row in roster) != sorted(row[0] for row in after):
                raise RuntimeError("Native character identities changed")
            atomic(out / "session.json", {"state": "closed", "generation": generation,
                                          "save_sha256": save_hashes(out / "faults/world")})


if __name__ == "__main__":
    main()
