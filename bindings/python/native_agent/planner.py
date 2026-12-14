"""Bounded asynchronous planning; proposals never execute or write memory."""
import ctypes as C
from . import U32,U64,check
from .model import ModelConfig,ModelResult,ModelInfo,model_defaults
class PlannerConfig(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','allow_remote','reserved0','reserved1')]+[('backend',ModelConfig)]
class PlanGoal(C.Structure):
    _fields_=[('id',U32),('reserved',U32),('target',C.c_double)]
class PlanOption(C.Structure):
    _fields_=[('id',U32),('reserved',U32),('features',C.c_double*8)]
class PlanMemoryRule(C.Structure):
    _fields_=[('key_id',U32),('reserved',U32),('expected_version',U64),('minimum',C.c_double),('maximum',C.c_double)]
class PlanMemory(C.Structure):
    _fields_=[('key_id',U32),('reserved',U32),('expected_version',U64),('value',C.c_double)]
class PlannerRequest(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','goal_count','option_count','memory_count','feature_count','reserved')]+[(n,U64) for n in ('observation_sequence','plan_revision','deadline_monotonic_ns')]+[('observation',C.c_double*8),('goals',PlanGoal*4),('options',PlanOption*8),('memories',PlanMemoryRule*4)]
class PlannerProposal(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','provider','goal_id','step_count','memory_count','reserved')]+[(n,U64) for n in ('world_generation','observation_sequence','plan_revision')]+[('steps',U32*4),('memories',PlanMemory*4),('transport',ModelResult)]
def signatures():
    p=C.POINTER
    return {'na_planner_open':[p(PlannerConfig),p(U64)],'na_planner_submit':[U64,U64,U64,p(PlannerRequest),p(U64)],'na_planner_get':[U64,U64,p(PlannerProposal)],'na_planner_review':[U64,U64,U64,U64,p(PlannerProposal)],'na_planner_cancel':[U64,U64],'na_planner_release':[U64,U64],'na_planner_get_info':[U64,p(ModelInfo)],'na_planner_close':[U64]}
def planner_defaults(provider,credential_file=''):
    c=PlannerConfig();c.struct_size=C.sizeof(c);c.allow_remote=1;c.backend=model_defaults(provider,credential_file);c.backend.max_requests=8;c.backend.max_output_tokens=256;c.backend.max_cost_micro_cny=250000;return c
class Planner:
    def __init__(self,library):self.api=library.api
    def open(self,config):
        h=U64();check(self.api.na_planner_open(C.byref(config),C.byref(h)));return h.value
    def submit(self,h,runtime,agent,request):
        t=U64();check(self.api.na_planner_submit(h,runtime,agent,C.byref(request),C.byref(t)));return t.value
    def get(self,h,t):
        r=PlannerProposal();r.struct_size=C.sizeof(r);check(self.api.na_planner_get(h,t,C.byref(r)));return r
    def review(self,h,t,runtime,agent):
        r=PlannerProposal();r.struct_size=C.sizeof(r);check(self.api.na_planner_review(h,t,runtime,agent,C.byref(r)));return r
    def info(self,h):
        r=ModelInfo();r.struct_size=C.sizeof(r);check(self.api.na_planner_get_info(h,C.byref(r)));return r
    def cancel(self,h,t):check(self.api.na_planner_cancel(h,t))
    def release(self,h,t):check(self.api.na_planner_release(h,t))
    def close(self,h):check(self.api.na_planner_close(h))
