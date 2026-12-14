"""Bounded tree interpreter; external code runs in the host, never core tick."""
import ctypes as C
from . import U32,U64,Parameter,Observation,check
class PolicyNode(C.Structure):
    _fields_=[(n,U32) for n in ('kind','child_count','parameter_count','comparison')]+[('children',U32*8),('key',C.c_char*64),('expected_kind',U32),('reserved',U32),('expected',C.c_int64),('timeout_ns',U64),('parameters',Parameter*2)]
class PolicyGraph(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','version','node_count','root')]+[('nodes',PolicyNode*32)]
class PolicyTickInput(C.Structure):
    _fields_=[('struct_size',U32),('max_visits',U32),('budget_ns',U64),('observation',Observation)]
class PolicyState(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','state','visits','node','request_kind','cancel_requested','result_status','parameter_count')]+[(n,U64) for n in ('token','revision','observation_sequence','deadline_monotonic_ns')]+[('key',C.c_char*64),('parameters',Parameter*2),('tick_ns',U64),('ticks',U64)]
def signatures():
    p=C.POINTER
    return {'na_policy_load':[U64,U64,p(PolicyGraph)],'na_policy_tick':[U64,U64,p(PolicyTickInput),p(PolicyState)],'na_policy_get':[U64,U64,p(PolicyState)],'na_policy_resolve':[U64,U64,U64,U32],**{n:[U64,U64] for n in ('na_policy_interrupt','na_policy_restart','na_policy_clear')}}
class Policy:
    def __init__(self,runtime): self.runtime=runtime
    def load(self,agent,graph): check(self.runtime.library.api.na_policy_load(self.runtime.handle,agent,C.byref(graph)))
    def tick(self,agent,observation,max_visits=64,budget_ns=1000000):
        v=PolicyTickInput(C.sizeof(PolicyTickInput),max_visits,budget_ns,observation); s=PolicyState(); s.struct_size=C.sizeof(s)
        check(self.runtime.library.api.na_policy_tick(self.runtime.handle,agent,C.byref(v),C.byref(s))); return s
    def get(self,agent):
        s=PolicyState(); s.struct_size=C.sizeof(s); check(self.runtime.library.api.na_policy_get(self.runtime.handle,agent,C.byref(s))); return s
    def resolve(self,agent,token,result): check(self.runtime.library.api.na_policy_resolve(self.runtime.handle,agent,token,result))
    def interrupt(self,agent): check(self.runtime.library.api.na_policy_interrupt(self.runtime.handle,agent))
    def restart(self,agent): check(self.runtime.library.api.na_policy_restart(self.runtime.handle,agent))
    def clear(self,agent): check(self.runtime.library.api.na_policy_clear(self.runtime.handle,agent))
