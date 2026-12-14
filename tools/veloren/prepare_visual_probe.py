"""Build a native renderer diagnostic against the original, unchanged pinned source."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tomllib


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--evidence",type=Path,required=True)
    args=parser.parse_args()
    root=Path(__file__).resolve().parents[2]
    evidence=args.evidence.resolve()
    assert (evidence/"PLAN.md").is_file()
    source=root/"build/veloren/upstream"
    build=root/"build/veloren/visual-probe"
    build.mkdir(parents=True,exist_ok=True)
    original=tomllib.loads((source/"Cargo.lock").read_text())
    tokio=next(p["version"] for p in original["package"] if p["name"]=="tokio")
    manifest=(
        '[package]\nname="veloren-visual-probe"\nversion="0.1.0"\nedition="2024"\npublish=false\n'
        '[dependencies]\nveloren-voxygen={path='+json.dumps((source/"voxygen").as_posix())+'}\n'
        'tokio={version="='+tokio+'",features=["rt-multi-thread"]}\n'
    )
    workspace_text=(source/"Cargo.toml").read_text()
    sections=workspace_text.splitlines(keepends=True)
    copying=False
    for line in sections:
        if line.startswith("["):
            copying=line.startswith("[patch.crates-io]") or line.startswith("[profile.")
        if copying:
            manifest+=line
    (build/"Cargo.toml").write_text(manifest,encoding="utf-8")
    if not (build/"Cargo.lock").exists():
        shutil.copyfile(source/"Cargo.lock",build/"Cargo.lock")
    (build/"src").mkdir(exist_ok=True)
    shutil.copyfile(root/"adapters/veloren/game/visual/render_probe.rs",build/"src/main.rs")
    (evidence/"probe-preparation.json").write_text(json.dumps({
        "source_commit":subprocess.check_output(["git","-C",str(source),"rev-parse","HEAD"]).decode().strip(),
        "source_lock_sha256":hashlib.sha256((source/"Cargo.lock").read_bytes()).hexdigest(),
        "probe_source_sha256":hashlib.sha256((build/"src/main.rs").read_bytes()).hexdigest(),
        "source_unchanged":not subprocess.check_output(["git","-C",str(source),"status","--porcelain","--untracked-files=no"]).strip(),
        "graph_policy":"Copy original Cargo.lock as solver input; audit shared package versions after offline metadata before any build. This is a diagnostic, not V07 qualification.",
    },indent=2),encoding="utf-8")


if __name__=="__main__":
    main()
