"""Compile the author-facing JSON adapter package into bounded ABI data."""
import ctypes as C
import json
import math
import re
from . import Capability
from .adapter import AdapterManifest

DIRECTIONS={"qa":1,"gamer":2,"teammate":4,"npc":8}
PERMISSIONS={"player":1,"team":2,"qa":4,"environment_admin":8}
FEATURES={"observe":1,"results":2,"query":4,"cancel":8,"reset":16,"idempotent":32,"lifecycle":64}
KINDS={"bool":1,"int":2,"real":3,"text":4,"vector3":5,"entity":6}

def _bits(values,table):
    if not isinstance(values,list): raise ValueError("expected a list of declared flags")
    if len(values)!=len(set(values)): raise ValueError("duplicate declared flag")
    result=0
    for value in values:
        if value not in table: raise ValueError("unknown declared flag")
        result|=table[value]
    return result

def _name(value,required=True):
    if not isinstance(value,str) or (required and not value) or (value and re.fullmatch(r"[A-Za-z0-9_.-]{1,63}",value) is None): raise ValueError("invalid adapter identifier")
    return value.encode("ascii")

def _integer(value,minimum=0,maximum=2**64-1):
    if isinstance(value,bool) or not isinstance(value,int) or not minimum<=value<=maximum: raise ValueError("integer outside declared ABI range")
    return value

def _boolean(value):
    if not isinstance(value,bool): raise ValueError("expected a boolean")
    return int(value)

def _real(value):
    if isinstance(value,bool) or not isinstance(value,(int,float)) or not math.isfinite(value): raise ValueError("expected a finite number")
    return float(value)

def _fields(value,required,optional=()):
    if not isinstance(value,dict) or not set(required)<=set(value) or set(value)-set(required)-set(optional): raise ValueError("missing or unknown manifest fields")

def _array(value,maximum):
    if not isinstance(value,list) or len(value)>maximum: raise ValueError("manifest array exceeds bounded capacity")
    return value

def from_config(data):
    _fields(data,("schema_version","adapter_id","host","coordinates","observe","directions","mappings","requirements"))
    if data["schema_version"]!="1.0.0": raise ValueError("unsupported manifest schema_version")
    m=AdapterManifest(); m.struct_size=C.sizeof(m); m.schema_major=1; m.adapter_id=_name(data["adapter_id"])
    host=data["host"]
    _fields(host,("build","host_id","instance_id","world_generation","protocol","transport","features","granted_permissions"))
    if not isinstance(host["build"],str): raise ValueError("Build identifier must be a string")
    build=host["build"].encode("utf-8")
    if not build or len(build)>63 or b"\0" in build: raise ValueError("Build identifier must fit 63 UTF-8 bytes")
    m.game_build=build; m.host_protocol=_name(host["protocol"])
    if host["transport"] not in ("function","message"): raise ValueError("unsupported transport kind")
    m.transport_kind=1 if host["transport"]=="function" else 2
    for field in ("host_id","instance_id","world_generation"): setattr(m,field,_integer(host[field]))
    m.features=_bits(host["features"],FEATURES); m.granted_permissions=_bits(host["granted_permissions"],PERMISSIONS)
    m.directions=_bits(data["directions"],DIRECTIONS)
    coordinates=data["coordinates"]; _fields(coordinates,("frame","meters_per_host_unit"))
    m.coordinate_frame=_name(coordinates["frame"]); m.coordinate_scale=_real(coordinates["meters_per_host_unit"])
    if not math.isfinite(m.coordinate_scale) or m.coordinate_scale<=0: raise ValueError("coordinate scale must be finite and positive")
    observe=data["observe"]; _fields(observe,("command","thread","max_age_ns","fields"))
    m.observe_command=_name(observe["command"],False)
    if observe["thread"] not in ("any","host_main"): raise ValueError("unsupported observation thread")
    m.observation_thread=int(observe["thread"]=="host_main"); m.max_observation_age_ns=_integer(observe["max_age_ns"],1)
    fields=_array(observe["fields"],8); m.observation_count=len(fields)
    for i,field in enumerate(fields):
        _fields(field,("source","target","kind","permissions","required"))
        o=m.observations[i]; o.source=_name(field["source"]); o.target=_name(field["target"])
        if field["kind"] not in KINDS: raise ValueError("unknown observation kind")
        o.kind=KINDS[field["kind"]]; o.permissions=_bits(field["permissions"],PERMISSIONS); o.required=_boolean(field["required"])
    mappings=_array(data["mappings"],8); m.mapping_count=len(mappings)
    for i,entry in enumerate(mappings):
        _fields(entry,("capability","command","permissions","directions","thread","idempotent","parameters"),("query","cancel"))
        mapping=m.mappings[i]; capability=mapping.capability; capability.struct_size=C.sizeof(Capability)
        capability.name=_name(entry["capability"]); mapping.execute_command=_name(entry["command"])
        mapping.query_command=_name(entry.get("query", ""),False); mapping.cancel_command=_name(entry.get("cancel", ""),False)
        capability.supports_query=bool(mapping.query_command); capability.idempotency=_boolean(entry["idempotent"])
        capability.required_permissions=_bits(entry["permissions"],PERMISSIONS); mapping.directions=_bits(entry["directions"],DIRECTIONS)
        if entry["thread"] not in ("any","host_main"): raise ValueError("unsupported command execution thread")
        capability.execution_thread=int(entry["thread"]=="host_main")
        parameters=_array(entry["parameters"],8); capability.parameter_count=len(parameters)
        for j,parameter in enumerate(parameters):
            _fields(parameter,("name","argument","kind","required"),("min","max"))
            spec=capability.parameters[j]; spec.name=_name(parameter["name"]); mapping.argument_names[j].value=_name(parameter["argument"])
            if parameter["kind"] not in KINDS: raise ValueError("unknown parameter kind")
            spec.kind=KINDS[parameter["kind"]]; spec.required=_boolean(parameter["required"])
            if spec.kind==2:
                spec.integer_min=_integer(parameter.get("min",-(2**63)),-(2**63),2**63-1)
                spec.integer_max=_integer(parameter.get("max",2**63-1),-(2**63),2**63-1)
            elif spec.kind in (3,5):
                spec.real_min=_real(parameter.get("min",-1e100)); spec.real_max=_real(parameter.get("max",1e100))
    requirements=_array(data["requirements"],16); m.requirement_count=len(requirements)
    for i,entry in enumerate(requirements):
        _fields(entry,("capability","directions")); m.requirements[i].capability=_name(entry["capability"]); m.requirements[i].directions=_bits(entry["directions"],DIRECTIONS)
    return m

def load_config(path):
    def unique(pairs):
        output={}
        for key,value in pairs:
            if key in output: raise ValueError("duplicate manifest key")
            output[key]=value
        return output
    with open(path,encoding="utf-8") as stream:
        return from_config(json.load(stream,object_pairs_hook=unique))
