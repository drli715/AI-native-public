"""Bounded numeric debug snapshots. Export/replay never executes game commands."""
import ctypes as C
from . import U32,U64,Identity,check
class DebugConfig(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','capacity','stage_mask','reserved')]
class TraceEvent(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','operation','stage','status','state','flags','node','reserved')]+[(n,U64) for n in ('sequence','monotonic_ns','duration_ns','runtime','host','session','agent')]+[('identity',Identity)]+[(n,U64) for n in ('observation_sequence','host_tick','simulation_ns','object','related','action_id')]
class TraceQuery(C.Structure):
    _fields_=[('struct_size',U32),('reserved',U32),('after_sequence',U64),('agent',U64)]
class TracePage(C.Structure):
    _fields_=[('struct_size',U32),('count',U32)]+[(n,U64) for n in ('oldest_sequence','newest_sequence','next_sequence','lost_events')]+[('events',TraceEvent*32)]
class TraceMetric(C.Structure):
    _fields_=[(n,U64) for n in ('count','errors','total_ns','max_ns')]+[('buckets',U64*16)]
class TraceStats(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','capacity','stage_mask','reserved')]+[(n,U64) for n in ('recorded','overwritten','reserved_bytes','correlation_misses')]+[('stages',TraceMetric*7)]
class DebugAgentState(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','available','wait_flags','policy_state','policy_node','action_state','task_state','failure_status','failure_operation','failure_node','active_actions','queued_tasks','running_tasks','model_state','reserved0','reserved1')]+[(n,U64) for n in ('agent','host','session','action','task','model','model_task')]+[('identity',Identity)]+[(n,U64) for n in ('observation_sequence','goal_id','policy_revision','policy_token','action_id','action_used','action_limit','model_requests_used','model_request_limit','cost_used_micro_cny','cost_limit_micro_cny','failure_sequence','host_tick','simulation_ns')]
TYPES=(DebugConfig,TraceEvent,TraceQuery,TracePage,TraceMetric,TraceStats,DebugAgentState)
def signatures():
    p=C.POINTER
    return {'na_debug_open':[U64,p(DebugConfig)],'na_debug_close':[U64],'na_trace_read':[U64,p(TraceQuery),p(TracePage)],'na_trace_get_stats':[U64,p(TraceStats)],'na_debug_agent':[U64,U64,p(DebugAgentState)],'na_debug_list':[U64,U64,U32,p(U64)],'na_debug_goal':[U64,U64,U64],'na_trace_model_sample':[U64,U64,U64,U64]}
def numeric(value):
    if isinstance(value,C.Structure):return {n:numeric(getattr(value,n)) for n,_ in value._fields_}
    if isinstance(value,C.Array):return [numeric(x) for x in value]
    return int(value)
class Debug:
    def __init__(self,runtime,capacity=4096,stage_mask=127):
        self.rt=runtime.handle;self.api=runtime.library.api if hasattr(runtime,'library') else runtime.lib.api
        check(self.api.na_debug_open(self.rt,C.byref(DebugConfig(16,capacity,stage_mask,0))));self.opened=True
    def close(self):
        if self.opened:check(self.api.na_debug_close(self.rt));self.opened=False
    def __enter__(self):return self
    def __exit__(self,*_):self.close()
    def stats(self):
        o=TraceStats();o.struct_size=C.sizeof(o);check(self.api.na_trace_get_stats(self.rt,C.byref(o)));return o
    def agent(self,agent):
        o=DebugAgentState();o.struct_size=C.sizeof(o);check(self.api.na_debug_agent(self.rt,agent,C.byref(o)));return o
    def agents(self,host):
        i=0
        while True:
            o=U64();rc=self.api.na_debug_list(self.rt,host,i,C.byref(o))
            if rc==20:return
            check(rc);yield o.value;i+=1
    def goal(self,agent,id):check(self.api.na_debug_goal(self.rt,agent,id))
    def model_sample(self,agent,model,task):check(self.api.na_trace_model_sample(self.rt,agent,model,task))
    def read(self,after=0,agent=0):
        q=TraceQuery(24,0,after,agent);o=TracePage();o.struct_size=C.sizeof(o);check(self.api.na_trace_read(self.rt,C.byref(q),C.byref(o)));return o
    def export(self,path,agents=()):
        from .trace_tools import write_bundle
        rows=[];cursor=0;lost=0;limit=self.stats().recorded
        while cursor<limit:
            page=self.read(cursor);lost+=page.lost_events;rows.extend(numeric(page.events[i]) for i in range(page.count) if page.events[i].sequence<=limit);cursor=page.next_sequence
            if cursor>=limit:break
        return write_bundle(path,rows,[numeric(self.agent(a)) for a in agents],numeric(self.stats()),lost)
