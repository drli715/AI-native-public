"""Bounded adapter-v1 types and the same native preparation/reconciliation API."""
import ctypes as C
from pathlib import Path
import struct
from . import U32, U64, Capability, Identity, Parameter, Action, Observation, ValidationContext, check

class CommandMapping(C.Structure):
    _fields_=[("capability",Capability),("execute_command",C.c_char*64),("query_command",C.c_char*64),("cancel_command",C.c_char*64),("directions",U32),("reserved",U32),("argument_names",(C.c_char*64)*8)]
class ObservationMapping(C.Structure):
    _fields_=[("source",C.c_char*64),("target",C.c_char*64),("kind",U32),("permissions",U32),("required",U32),("reserved",U32)]
class DirectionRequirement(C.Structure):
    _fields_=[("capability",C.c_char*64),("directions",U32),("reserved",U32)]
class AdapterManifest(C.Structure):
    _fields_=[(name,U32) for name in ("struct_size","schema_major","schema_minor","mapping_count","observation_count","requirement_count","directions","features","granted_permissions","transport_kind","observation_thread","reserved")]+[(name,C.c_char*64) for name in ("adapter_id","game_build","host_protocol","observe_command","coordinate_frame")]+[(name,U64) for name in ("host_id","instance_id","world_generation","max_observation_age_ns")]+[("coordinate_scale",C.c_double),("mappings",CommandMapping*8),("observations",ObservationMapping*8),("requirements",DirectionRequirement*16)]
class AdapterGap(C.Structure):
    _fields_=[("code",U32),("directions",U32),("capability",C.c_char*64),("remediation",C.c_char*96)]
class AdapterReport(C.Structure):
    _fields_=[("struct_size",U32),("ready",U32),("gap_count",U32),("omitted_count",U32),("gaps",AdapterGap*32)]
class AdapterRequest(C.Structure):
    _fields_=[("struct_size",U32),("operation",U32),("direction",U32),("reserved",U32),("request_id",U64),("deadline_monotonic_ns",U64),("action",Action)]
class CommandPacket(C.Structure):
    _fields_=[("struct_size",U32),("operation",U32),("parameter_count",U32),("execution_thread",U32),("identity",Identity),("request_id",U64),("action_id",U64),("deadline_monotonic_ns",U64),("adapter_id",C.c_char*64),("capability",C.c_char*64),("command",C.c_char*64),("parameters",Parameter*8)]
class CommandReply(C.Structure):
    _fields_=[("struct_size",U32),("transport_status",U32),("state",U32),("value_count",U32),("identity",Identity),("request_id",U64),("action_id",U64),("confirmed",U32),("reserved",U32),("sequence",U64),("host_tick",U64),("simulation_ns",U64),("sampled_monotonic_ns",U64),("wall_utc_ms",U64),("values",Parameter*8)]
class AdapterResponse(C.Structure):
    _fields_=[("struct_size",U32),("state",U32),("outcome_known",U32),("reserved",U32),("action_id",U64),("observation",Observation)]

def initialized(kind):
    result=kind(); result.struct_size=C.sizeof(kind); return result

def bind_adapter(api):
    p=C.POINTER
    signatures={
        "na_adapter_preflight":[p(AdapterManifest),U32,p(AdapterReport)],
        "na_adapter_add_mapping":[p(AdapterManifest),p(CommandMapping)],
        "na_adapter_prepare":[p(AdapterManifest),p(AdapterRequest),p(ValidationContext),p(CommandPacket)],
        "na_adapter_complete":[p(AdapterManifest),p(CommandPacket),p(CommandReply),p(ValidationContext),p(AdapterResponse)],
    }
    for name,arguments in signatures.items():
        method=getattr(api,name); method.argtypes=arguments; method.restype=U32

def write_manifest(path,manifest):
    Path(path).write_bytes(struct.pack("<4sI",b"NAM1",C.sizeof(manifest))+bytes(manifest))

def read_manifest(path):
    data=Path(path).read_bytes()
    if len(data)!=8+C.sizeof(AdapterManifest) or data[:8]!=struct.pack("<4sI",b"NAM1",C.sizeof(AdapterManifest)):
        raise ValueError("incompatible or damaged NAM1 manifest")
    return AdapterManifest.from_buffer_copy(data[8:])

class CommandAdapter:
    def __init__(self,library,manifest):
        self.library=library; self.manifest=AdapterManifest.from_buffer_copy(manifest)
        status,report=self.preflight(0)
        check(status)
    def preflight(self,directions):
        report=initialized(AdapterReport)
        return self.library.api.na_adapter_preflight(C.byref(self.manifest),directions,C.byref(report)),report
    def add_mapping(self,mapping):
        check(self.library.api.na_adapter_add_mapping(C.byref(self.manifest),C.byref(mapping)))
    def prepare(self,request,context):
        packet=initialized(CommandPacket)
        status=self.library.api.na_adapter_prepare(C.byref(self.manifest),C.byref(request),C.byref(context),C.byref(packet))
        return status,packet
    def complete(self,packet,reply,context):
        response=initialized(AdapterResponse)
        return self.library.api.na_adapter_complete(C.byref(self.manifest),C.byref(packet),C.byref(reply),C.byref(context),C.byref(response)),response
    def transact(self,request,context,exchange):
        status,packet=self.prepare(request,context)
        if status:
            response=initialized(AdapterResponse); response.state=7
            return status,response
        try:
            reply=exchange(packet)
            if not isinstance(reply,CommandReply): raise TypeError("transport must return CommandReply")
        except Exception:
            reply=initialized(CommandReply); reply.transport_status=11
        latest=ValidationContext.from_buffer_copy(context)
        now=U64(); check(self.library.api.na_monotonic_ns(C.byref(now))); latest.now_monotonic_ns=now.value
        return self.complete(packet,reply,latest)
