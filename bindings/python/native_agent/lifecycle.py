"""Owned host lifecycle and synchronous dispatch leases over C ABI 1.2."""
import ctypes as C
from . import U32,U64,Identity,Observation,ValidationContext,check
from .adapter import AdapterManifest,AdapterRequest,CommandPacket,CommandReply,AdapterResponse,initialized
class HostEntity(C.Structure): _fields_=[('entity_id',U64),('entity_generation',U64)]
class HostConfig(C.Structure):
    _fields_=[('struct_size',U32),('entity_count',U32),('paused',U32),('reserved',U32),('manifest',AdapterManifest),('host_tick',U64),('simulation_ns',U64),('entities',HostEntity*64)]
class HostInfo(C.Structure):
    _fields_=[(name,U32) for name in ('struct_size','paused','connected','owner_thread','session_count','agent_count','active_dispatches','entity_count')]+[(name,U64) for name in ('host_id','instance_id','world_generation','host_tick','simulation_ns','last_event_sequence')]
class HostEvent(C.Structure):
    _fields_=[(name,U32) for name in ('struct_size','type','reserved0','reserved1')]+[(name,U64) for name in ('sequence','world_generation','host_tick','simulation_ns','entity_id','entity_generation')]
class SessionConfig(C.Structure): _fields_=[('struct_size',U32),('direction',U32),('permissions',U32),('reserved',U32),('team_id',U64)]
class AgentBinding(C.Structure): _fields_=[('struct_size',U32),('permissions',U32),('entity_id',U64),('entity_generation',U64)]
class AgentInfo(C.Structure):
    _fields_=[(name,U32) for name in ('struct_size','permissions','paused','owner_thread')]+[(name,U64) for name in ('host','session','agent','entity_id','entity_generation')]+[('identity',Identity),('observation_sequence',U64),('last_sampled_monotonic_ns',U64)]
class Dispatch(C.Structure):
    _fields_=[('struct_size',U32),('reserved',U32)]+[(name,U64) for name in ('lease','host','session','agent','entity_id','entity_generation')]+[('packet',CommandPacket)]
def bind_lifecycle(api):
    p=C.POINTER
    signatures={
        'na_host_attach':[U64,p(HostConfig),p(U64)],'na_host_detach':[U64,U64],
        'na_host_get_info':[U64,U64,p(HostInfo)],'na_host_event':[U64,U64,p(HostEvent)],
        'na_session_create':[U64,U64,p(SessionConfig),p(U64)],'na_session_destroy':[U64,U64],
        'na_agent_bind':[U64,U64,p(AgentBinding),p(U64)],'na_agent_unbind':[U64,U64],
        'na_agent_get_info':[U64,U64,p(AgentInfo)],'na_agent_observe':[U64,U64,p(Observation)],
        'na_dispatch_begin':[U64,U64,p(AdapterRequest),p(Dispatch)],'na_dispatch_check':[U64,U64],
        'na_dispatch_end':[U64,U64,p(CommandReply),p(AdapterResponse)]}
    for name,arguments in signatures.items():
        method=getattr(api,name); method.argtypes=arguments; method.restype=U32
class Lifecycle:
    def __init__(self,runtime): self.runtime=runtime; self.api=runtime.library.api
    def attach(self,config):
        result=U64(); check(self.api.na_host_attach(self.runtime.handle,C.byref(config),C.byref(result))); return result.value
    def detach(self,host): check(self.api.na_host_detach(self.runtime.handle,host))
    def host_info(self,host):
        out=initialized(HostInfo); check(self.api.na_host_get_info(self.runtime.handle,host,C.byref(out))); return out
    def event(self,host,event): check(self.api.na_host_event(self.runtime.handle,host,C.byref(event)))
    def session(self,host,config):
        result=U64(); check(self.api.na_session_create(self.runtime.handle,host,C.byref(config),C.byref(result))); return result.value
    def close_session(self,session): check(self.api.na_session_destroy(self.runtime.handle,session))
    def bind(self,session,binding):
        result=U64(); check(self.api.na_agent_bind(self.runtime.handle,session,C.byref(binding),C.byref(result))); return result.value
    def unbind(self,agent): check(self.api.na_agent_unbind(self.runtime.handle,agent))
    def agent_info(self,agent):
        result=initialized(AgentInfo); check(self.api.na_agent_get_info(self.runtime.handle,agent,C.byref(result))); return result
    def observe(self,agent,observation): check(self.api.na_agent_observe(self.runtime.handle,agent,C.byref(observation)))
    def dispatch(self,agent,request,exchange):
        data=initialized(Dispatch); out=initialized(AdapterResponse); out.state=7
        runtime_id=self.runtime.handle.value
        status=self.api.na_dispatch_begin(runtime_id,agent,C.byref(request),C.byref(data))
        if status: return status,out
        lease=data.lease
        status=self.api.na_dispatch_check(runtime_id,lease)
        if status:
            self.api.na_dispatch_end(runtime_id,lease,None,C.byref(out)); return status,out
        try:
            reply=exchange(data)
            if not isinstance(reply,CommandReply): raise TypeError('expected CommandReply')
        except Exception:
            reply=initialized(CommandReply); reply.transport_status=11
        return self.api.na_dispatch_end(runtime_id,lease,C.byref(reply),C.byref(out)),out
