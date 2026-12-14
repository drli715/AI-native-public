"""Compare independently compiled Rust/MSVC layouts and report actual calls."""
import argparse
import json
from pathlib import Path
from generate_bridge import USED

ROOT = Path(__file__).resolve().parents[2]


def rows(path):
    result = {}
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        name, value = line.split("\t")
        if name in result:
            raise ValueError(f"Duplicate layout row: {name}")
        result[name] = int(value)
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--evidence", required=True, type=Path)
    args = parser.parse_args()
    evidence = args.evidence
    rust = rows(evidence / "rust-layout.tsv")
    msvc = rows(evidence / "msvc-layout.tsv")
    if not rust or rust != msvc:
        raise ValueError(f"Layout mismatch: {[(k, rust.get(k), msvc.get(k)) for k in rust.keys() | msvc.keys() if rust.get(k) != msvc.get(k)]}")
    lock = json.loads((ROOT / "native/abi/c-abi-v1.15.json").read_text())
    def frozen_name(name):
        stem = name.removeprefix("na_")
        if stem == "host_event_data":
            return "HostEvent"
        return "".join(part.capitalize() for part in stem.split("_"))
    sizes, offsets = 0, 0
    for name, value in rust.items():
        c_type, field = name.split(".")
        locked = frozen_name(c_type)
        if field == "size" and locked in lock["sizes"]:
            assert value == lock["sizes"][locked], name
            sizes += 1
        elif f"{locked}.{field}" in lock["offsets"]:
            assert value == lock["offsets"][f"{locked}.{field}"], name
            offsets += 1
    test_log = (evidence / "cargo-tests.log").read_text(encoding="utf-8-sig")
    called = sorted({line.split(" ", 1)[1] for line in test_log.splitlines() if line.startswith("CALLED_SYMBOL ")})
    assert set(called) == set(USED), "Every typed bridge operation must be exercised"
    assert set(called) <= set(lock["symbols"])
    assert "RESOLVED_SYMBOLS 133" in test_log
    assert "cycles=100 failures=0" in test_log
    assert "CASE shared_module_and_failed_create PASS" in test_log
    assert "2 passed; 0 failed" in test_log, "The Send/Sync compile-fail doctests must run"
    report = {"schema": "veloren-v01-boundary-results-v1", "passed": True,
              "layout_rows": len(rust), "pod_types": sum(k.endswith(".size") for k in rust),
              "frozen_size_checks": sizes, "frozen_offset_checks": offsets,
              "resolved_symbols": len(lock["symbols"]), "called_symbols": called,
              "resolved_only_symbols": sorted(set(lock["symbols"]) - set(called)),
              "lifecycle_unload_cycles": 100, "compile_fail_thread_checks": 2,
              "qualification": "Windows x64 Rust/MSVC C ABI boundary with real V00 DLL and explicitly labelled contract fixture; no Veloren gameplay qualification"}
    output = evidence / "boundary-results.json"
    with output.open("x", encoding="utf-8", newline="\n") as stream:
        json.dump(report, stream, ensure_ascii=False, indent=2)
        stream.write("\n")
    print(f"PASS {len(rust)} layout rows; {len(called)}/133 exports called; 100 unload cycles; 2 thread compile-fail checks")


if __name__ == "__main__":
    main()
