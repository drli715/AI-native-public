"""Reproduce a narrow V02 build overlay without changing the V00 checkout/lock."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tomllib


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def write_if_changed(path, text):
    data = text.encode("utf-8")
    if not path.exists() or path.read_bytes() != data:
        path.write_bytes(data)


def copy_source(source, target):
    data = source.read_bytes()
    if not target.exists() or target.read_bytes() != data:
        target.write_bytes(data)


def git(root, *args):
    return subprocess.check_output(["git", "-C", str(root), *args])


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--evidence", type=Path, required=True)
    p.add_argument("--task", choices=["V02", "V03", "V04", "V05", "V06", "V07"], default="V02")
    args = p.parse_args()
    root = Path(__file__).resolve().parents[2]
    source = root / "build/veloren/upstream"
    tag = args.task.lower()
    overlay = root / f"build/veloren/{tag}-upstream"
    agent = root / f"build/veloren/{tag}-agent"
    evidence = args.evidence.resolve()
    lock_name = {"V02":"SEMANTIC_V02", "V03":"LIFECYCLE_V03", "V04":"GAMER_V04", "V05":"TEAMMATE_V05", "V06":"NPC_V06", "V07":"VISION_V07"}[args.task]
    lock = json.loads((root / f"docs/veloren/{lock_name}.lock.json").read_text("utf-8"))
    version = tomllib.loads((root / "adapters/veloren/Cargo.toml").read_text("utf-8"))["package"]["version"]
    vision_version = tomllib.loads((root / "adapters/veloren/vision/Cargo.toml").read_text("utf-8"))["package"]["version"] if args.task == "V07" else None
    assert git(source, "rev-parse", "HEAD").decode().strip() == lock["upstream_commit"]
    assert not git(source, "status", "--porcelain", "--untracked-files=no").strip(), "V00 source is dirty"
    assert digest(source / "Cargo.lock") == json.loads((root / "docs/veloren/BUILD_V00.lock.json").read_text("utf-8"))["cargo_lock_sha256"]
    receipt = evidence / "overlay-receipt.json"
    assert not receipt.exists(), "Never overwrite cycle evidence"
    files = git(source, "ls-files", "-z").decode().split("\0")
    runner_name = f"server-cli/src/bin/native_agent_{tag}.rs"
    modified = {"Cargo.lock", "server-cli/Cargo.toml", runner_name}
    if args.task == "V07":
        modified.add("voxygen/src/lib.rs")
        modified.add("voxygen/src/scene/figure/mod.rs")
    if args.task in ("V04", "V05", "V07"):
        modified.update({"server/src/lib.rs", "server/src/events/entity_manipulation.rs"})
    # Copy ordinary source files; the asset root stays the verified V00 asset tree.
    for name in filter(None, files):
        if name.startswith("assets/"):
            continue
        src, dst = source / name, overlay / name
        if dst.exists() and name in modified:
            continue  # Deterministically regenerate these below, without touching unchanged files.
        if dst.exists() and name not in modified:
            assert digest(src) == digest(dst), f"Unexpected overlay edit: {name}"
        elif src.is_file():
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, dst)
    for src in (root / "adapters/veloren").rglob("*"):
        if src.is_file() and "target" not in src.parts:
            dst = agent / src.relative_to(root / "adapters/veloren")
            dst.parent.mkdir(parents=True, exist_ok=True)
            copy_source(src, dst)
    manifest = (source / "server-cli/Cargo.toml").read_text("utf-8")
    additions = f'\nveloren-client = {{ path = "../client" }}\nveloren-native-agent = {{ path = "../../{tag}-agent" }}\nserde_json = {{ workspace = true }}\n'
    if args.task in ("V04", "V05", "V06", "V07"):
        additions += 'vek = { workspace = true }\n'
    if args.task == "V07":
        additions += 'veloren-voxygen = { path = "../voxygen" }\nveloren-vision = { path = "../../v07-agent/vision" }\nimage = { workspace = true }\nwinit = "0.30.12"\n'
    manifest = manifest.replace("[dependencies]\n", "[dependencies]\n" + additions, 1)
    manifest += f'\n[[bin]]\nname = "veloren-agent-{tag}"\npath = "src/bin/native_agent_{tag}.rs"\n'
    write_if_changed(overlay / "server-cli/Cargo.toml",manifest)
    runner = overlay / runner_name
    runner.parent.mkdir(parents=True, exist_ok=True)
    # Preserve bytes, not old modification times: a source edited while an
    # earlier Cargo build was running can otherwise look older than its output.
    if args.task == "V07":
        from prepare_visual_host import adapt_runner
        write_if_changed(runner,adapt_runner((root/"adapters/veloren/game/v04_main.rs").read_text("utf-8")))
        helper=runner.parent/"visual/renderer.rs"
        helper.parent.mkdir(parents=True,exist_ok=True)
        copy_source(root/"adapters/veloren/game/visual/renderer.rs",helper)
        exports=(root/"adapters/veloren/game/visual/voxygen_exports.rs").read_text("utf-8")
        write_if_changed(overlay/"voxygen/src/lib.rs",(source/"voxygen/src/lib.rs").read_text("utf-8")+"\n"+exports)
        bounds=(root/"adapters/veloren/game/visual/figure_bounds.rs").read_text("utf-8")
        write_if_changed(overlay/"voxygen/src/scene/figure/mod.rs",(source/"voxygen/src/scene/figure/mod.rs").read_text("utf-8")+"\n"+bounds)
    else:
        shutil.copyfile(root / f"adapters/veloren/game/{tag}_main.rs", runner)
    judge_changes = []
    if args.task in ("V04", "V05", "V07"):
        judge_changes = ["server/src/lib.rs", "server/src/native_agent_judge.rs", "server/src/events/entity_manipulation.rs"]
        lib = (source / judge_changes[0]).read_text("utf-8")
        modules="\npub mod native_agent_judge;\n"+("pub mod native_agent_life;\n" if args.task=="V07" else "")
        write_if_changed(overlay / judge_changes[0],lib+modules)
        copy_source(root / "adapters/veloren/game/gamer/judge.rs", overlay / judge_changes[1])
        events = (source / judge_changes[2]).read_text("utf-8")
        health = "let changed = health.change_by(ev.change);"
        death = "health.is_dead = true;"
        assert events.count(health) == 1 and events.count(death) == 1
        events = events.replace(health, health + '''
                if changed { if let (Some(uid), Some(pos)) = (uid, pos) {
                    crate::native_agent_judge::record("health", uid.0.get(), ev.change.by.map(|b|b.uid().0.get()).unwrap_or(0), ev.change.amount, health.current(), [pos.0.x,pos.0.y,pos.0.z]);
                }}''')
        events = events.replace(death, death + '''
                    if let (Some(uid),Some(pos)) = (data.uids.get(ev.entity),data.positions.get(ev.entity)) {
                        crate::native_agent_judge::record("death",uid.0.get(),ev.cause.by.map(|b|b.uid().0.get()).unwrap_or(0),ev.cause.amount,health.current(),[pos.0.x,pos.0.y,pos.0.z]);
                    }''')
        if args.task == "V07":
            life="server/src/native_agent_life.rs"
            judge_changes.append(life)
            copy_source(root/"adapters/veloren/game/visual/native_life.rs",overlay/life)
            events=events.replace(death,death+'''
                    if let Some(uid)=data.uids.get(ev.entity) {
                        crate::native_agent_life::record_dead(uid.0.get(),health.current() as f64);
                    }''',1)
        write_if_changed(overlay / judge_changes[2],events)
    if args.task == "V03":
        helper_source = root / "adapters/veloren/game/recovery/mod.rs"
        legacy_helper = runner.with_name("recovery.rs")
        if legacy_helper.exists():
            assert digest(legacy_helper) == digest(helper_source), "Unexpected legacy helper edit"
            legacy_helper.unlink()
        helper = runner.parent / "recovery/mod.rs"
        helper.parent.mkdir(parents=True, exist_ok=True)
        copy_source(helper_source, helper)
    cargo = (source / "Cargo.lock").read_text("utf-8")
    before = tomllib.loads(cargo)
    start = cargo.index('[[package]]\nname = "veloren-server-cli"')
    end = cargo.index("\n[[package]]", start + 1)
    block = cargo[start:end].replace(' "serde",', ' "serde",\n "serde_json",').replace(' "veloren-common",', ' "veloren-client",\n "veloren-native-agent",\n "veloren-common",')
    if args.task in ("V04", "V05", "V06", "V07"):
        vek_edge = next(d for v in before["package"] if v["name"] == "veloren-common"
                        for d in v["dependencies"] if d.startswith("vek "))
        block = block.replace(' "veloren-client",',f' "{vek_edge}",\n "veloren-client",',1)
    if args.task == "V07":
        voxygen=next(v for v in before["package"] if v["name"]=="veloren-voxygen")
        extra=["veloren-voxygen","veloren-vision"]+[next(d for d in voxygen["dependencies"] if d=="image" or d.startswith("image "))]+[next(d for d in voxygen["dependencies"] if d=="winit" or d.startswith("winit "))]
        end_dependencies=block.rfind("]")
        block=block[:end_dependencies]+"".join(f' "{edge}",\n' for edge in extra)+block[end_dependencies:]
    cargo = cargo[:start] + block + cargo[end:]
    cargo += f'\n[[package]]\nname = "veloren-native-agent"\nversion = "{version}"\n'
    if args.task == "V07":
        vision_dependencies=sorted(tomllib.loads((root/"adapters/veloren/vision/Cargo.toml").read_text("utf-8"))["dependencies"])
        cargo += f'\n[[package]]\nname = "veloren-vision"\nversion = "{vision_version}"\ndependencies = [\n'+"".join(f' "{name}",\n' for name in vision_dependencies)+']\n'
    after = tomllib.loads(cargo)
    old = { (v["name"],v["version"]):v for v in before["package"] }
    new = { (v["name"],v["version"]):v for v in after["package"] }
    expected_new={("veloren-native-agent",version)}
    if args.task == "V07":
        expected_new.add(("veloren-vision",vision_version))
    assert set(new)-set(old) == expected_new
    assert all(new[k] == v for k,v in old.items() if k[0] != "veloren-server-cli"), "Dependency drift"
    write_if_changed(overlay / "Cargo.lock",cargo)
    snapshot = evidence / "source"
    folders = ["adapters/veloren", "tools/veloren"] + (["sdk/veloren", "taskpacks/veloren"] if args.task in ("V04", "V05", "V06", "V07") else [])
    for folder in folders:
        shutil.copytree(root / folder, snapshot / folder, ignore=shutil.ignore_patterns("__pycache__","target"))
    hashes = [{"file":str(f.relative_to(root)).replace("\\","/"),"sha256":digest(f)}
              for folder in folders for f in (root / folder).rglob("*")
              if f.is_file() and "__pycache__" not in f.parts]
    receipt.write_text(json.dumps({"upstream_commit":lock["upstream_commit"],"upstream_lock_sha256":digest(source / "Cargo.lock"),
        "overlay":str(overlay),"overlay_lock_sha256":digest(overlay / "Cargo.lock"),"dependency_change":"only local bridge package and server-cli dependency edges; all registry/git package records unchanged",
        "game_changes":["server-cli/Cargo.toml","Cargo.lock",runner_name] + (["server-cli/src/bin/recovery/mod.rs"] if args.task == "V03" else []) + judge_changes,"source_hashes":hashes},indent=2),"utf-8")
    print(f"{args.task} overlay ready; V00 source and lock unchanged")


if __name__ == "__main__":
    main()
