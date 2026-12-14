import ctypes as C
import json
from pathlib import Path
import sys
from concurrent.futures import ThreadPoolExecutor
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "bindings/python"))
import native_agent as na


def main():
    library = na.NativeLibrary(sys.argv[1])
    current = json.loads((ROOT / "native/abi/current.json").read_text())
    lock = json.loads((ROOT / "native/abi" / current["lock"]).read_text())
    for name, size in lock["sizes"].items():
        assert C.sizeof(getattr(na, name)) == size, name
    for name,offset in lock["offsets"].items():
        kind,field=name.split('.')
        assert getattr(getattr(na,kind),field).offset==offset,name
    for name in lock["symbols"]:
        assert getattr(library.api, name).restype is na.U32
    assert library.version() == current["candidate_version"]
    with na.Runtime(library, 8) as runtime:
        assert runtime.info().capacity == 8
        def roundtrip(_):
            agent = runtime.reserve()
            assert runtime.active(agent)
            runtime.release(agent)
            assert not runtime.active(agent)
        with ThreadPoolExecutor(max_workers=4) as workers:
            list(workers.map(roundtrip, range(400)))
    try:
        runtime.reserve()
        raise AssertionError("closed runtime accepted")
    except na.StatusError as error:
        assert error.status == 3
    assert library.api.na_validate_protocol(C.byref(na.ProtocolVersion(2, 0, 0, 0))) == 2
    ctx = na.ValidationContext()
    ctx.struct_size = C.sizeof(ctx); ctx.identity = na.Identity(1,2,3,4,5)
    ctx.agent_alive = 1; ctx.granted_permissions = 1
    ctx.now_monotonic_ns = 10; ctx.observation_sequence = 1
    cap = na.Capability()
    cap.struct_size = C.sizeof(cap); cap.name = b"act"; cap.required_permissions = 1
    action = na.Action()
    action.struct_size = C.sizeof(action); action.protocol = na.ProtocolVersion(1,0,0,0)
    action.identity = ctx.identity; action.action_id = 1; action.observation_sequence = 1
    action.capability = b"act"; action.deadline_monotonic_ns = 11
    assert library.api.na_validate_action(C.byref(action), C.byref(cap), C.byref(ctx)) == 0
    ctx.granted_permissions = 2
    assert library.api.na_validate_action(C.byref(action), C.byref(cap), C.byref(ctx)) == 7
    print("Python ctypes: all locked layouts/symbols, 400 threaded roundtrips, real action validation and disposal passed")


if __name__ == "__main__":
    main()
