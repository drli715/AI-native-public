"""Build a self-contained local Modrinth modpack. The launcher supplies Minecraft and Fabric Loader."""
import argparse
import hashlib
import io
import json
import os
from pathlib import Path
from tempfile import NamedTemporaryFile
from zipfile import ZipFile, ZipInfo, ZIP_STORED, ZIP_DEFLATED

HERE = Path(__file__).resolve().parent
VERSION = "1.1.37"
ENGINE = "altoclef-1.20.1-0.19.jar"
SOURCES = {
    "altoclef": ("MiranCZ/altoclef", "3dfa61ce49459b618b62ad3656b5657066464146",
                 "22dfe50cc51ca0efea0323ffa9dacaa9c24f361252c4e2d21ba9f93ac3e9a756"),
    "baritone": ("MiranCZ/baritone_altoclef", "2094511b3edb641526bf77e4862336b4076c1c4c",
                 "dcdb89611666567b2182bd25d5ea006b88e2b83e3a24b344f8eb60f63a310a7e"),
    "baritone-base": ("cabaletta/baritone", "eace2ad1618ea2191ee7a40d0d83e64384e97631",
                      "52e4ea213248eee1d87325ba3222bd8dc69211d32d9b5bb4c40bd201292f3ee2"),
    "nether-pathfinder": ("babbaj/nether-pathfinder", "b3fcce3e9fcadc0ae00a2a87494746606e68c95b",
                         "734772e6bfae4980df3bd1d0a3430c61b84d6f87d6e87374c7fa72c9381200e2"),
    "jvmdowngrader": ("unimined/JvmDowngrader", "42dbe6d63d297af709a3b255897a699fe7936fa6",
                      "980bff9875508258ba29de76ca2381f40dd62ae34392d934354aab32ca0bd39b"),
}


def verified(path, digest, algorithm="sha256"):
    data = path.read_bytes()
    if hashlib.new(algorithm, data).hexdigest() != digest:
        raise ValueError(f"Unexpected bytes in {path.name}")
    return data


def metadata(data):
    with ZipFile(io.BytesIO(data)) as archive:
        return json.loads(archive.read("fabric.mod.json"))


def build(output, fabric, observer, sources, engine):
    output.parent.mkdir(parents=True, exist_ok=True)
    entries = {}
    manifest = dict(formatVersion=1, game="minecraft", versionId=VERSION, name="MC AI Gamer",
                    summary="Single-player survival challenge with autonomous tasks and verified End return",
                    files=[], dependencies={"minecraft": "1.20.1", "fabric-loader": "0.15.11"})
    entries["modrinth.index.json"] = json.dumps(manifest, indent=2).encode()
    entries["overrides/altoclef/configs/beat_minecraft.json"] = (HERE/"beat_minecraft.json").read_bytes()
    entries["overrides/altoclef/altoclef_settings.json"] = (HERE/"altoclef_settings.json").read_bytes()
    mods = (
        (HERE/"build/libs"/f"mc-ai-gamer-{VERSION}.jar", "mc_ai_gamer", VERSION, None),
        (observer, "native_observation", "0.2.0", None),
        (fabric, "fabric-api", "0.92.2+1.20.1", "625ee015ee426d9b677382a7bb661383d89c0807"),
        (engine, "altoclef", "1.20.1-0.19", "bab14e05b3a67012507181795a9f48d3eef641db9dcfa6d859fc3f4aa0abe076"),
    )
    hashes = {}
    for path, mod, version, digest in mods:
        data = verified(path, digest, "sha1" if mod == "fabric-api" else "sha256") if digest else path.read_bytes()
        info = metadata(data)
        if (info["id"], info["version"]) != (mod, version):
            raise ValueError(f"Incorrect mod identity in {path}")
        name = "mods/" + path.name
        entries["overrides/" + name] = data
        hashes[name] = hashlib.sha256(data).hexdigest()
    notices = ["AltoClef 0.19 (MIT), with its upstream nested Baritone (LGPL-3.0), Nether Pathfinder, "
               "JvmDowngrader and MixinExtras. Original JARs and their notices are preserved.",
               "Fabric API 0.92.2+1.20.1 is Apache-2.0: https://github.com/FabricMC/fabric",
               "The Baritone source is the publisher's 1.20.1 patch set plus its pinned upstream submodule."]
    for name, (repo, rev, digest) in SOURCES.items():
        data = verified(sources/(name+".zip"), digest)
        entries[f"overrides/mc-ai-gamer/sources/{name}.zip"] = data
        notices.append(f"{name}: https://github.com/{repo}/tree/{rev}")
        with ZipFile(io.BytesIO(data)) as src:
            for filename in src.namelist():
                if filename.count("/") == 1 and Path(filename).stem.lower() in {"license", "copying", "copying.lesser"}:
                    entries[f"overrides/mc-ai-gamer/licenses/{name}-{Path(filename).name}"] = src.read(filename)
    entries["overrides/mc-ai-gamer/NOTICE.txt"] = ("\n".join(notices)+"\n").encode()
    entries["overrides/mc-ai-gamer/mods.sha256.json"] = json.dumps(hashes, indent=2).encode()
    entries["overrides/mc-ai-gamer/README.md"] = (HERE/"README.md").read_bytes()
    entries["overrides/mc-ai-gamer/check_victory.py"] = (HERE.parent/"tools/check_victory.py").read_bytes()
    entries["overrides/mc-ai-gamer/check_log.py"] = (HERE.parent/"tools/check_log.py").read_bytes()
    with NamedTemporaryFile(dir=output.parent, delete=False) as tmp:
        partial = Path(tmp.name)
    try:
        with ZipFile(partial, "w") as archive:
            for name, data in sorted(entries.items()):
                info = ZipInfo(name)
                info.compress_type = ZIP_STORED if name.endswith((".jar", ".zip")) else ZIP_DEFLATED
                archive.writestr(info, data)
        with ZipFile(partial) as archive:
            assert archive.testzip() is None
            for name, digest in hashes.items():
                assert hashlib.sha256(archive.read("overrides/" + name)).hexdigest() == digest
        os.replace(partial, output)
    finally:
        partial.unlink(missing_ok=True)
    print(output, hashlib.sha256(output.read_bytes()).hexdigest())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fabric-api", type=Path, required=True)
    parser.add_argument("--observer", type=Path, required=True)
    parser.add_argument("--sources", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--engine", type=Path, default=HERE/".gradle/gamer"/ENGINE)
    args = parser.parse_args()
    build(args.output, args.fabric_api, args.observer, args.sources, args.engine)
