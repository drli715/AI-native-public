import ctypes as C
from . import U32, U64, Identity, check

class SchedulerConfig(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','cpu_workers','inference_workers','cpu_slots','inference_slots','agents','per_agent_limit','host_ready_limit')]+[('max_execution_ns',U64),('reserved0',U32),('reserved1',U32)]
class ScheduleRequest(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','lane','priority','input_size')]+[(n,U64) for n in ('observation_sequence','deadline_monotonic_ns','budget_ns')]+[('input',C.c_ubyte*1024)]
class TaskInfo(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','state','result_status','stop_requested','lane','priority','permissions','reserved')]+[('task',U64),('host',U64),('identity',Identity)]+[(n,U64) for n in ('entity_id','entity_generation','observation_sequence','submitted_monotonic_ns','started_monotonic_ns','finished_monotonic_ns','deadline_monotonic_ns','budget_ns')]
class TaskWork(C.Structure):
    _fields_=[('struct_size',U32),('input_size',U32),('lease',U64),('info',TaskInfo),('input',C.c_ubyte*1024)]
class TaskResult(C.Structure):
    _fields_=[('struct_size',U32),('result_status',U32),('output_size',U32),('reserved',U32),('output',C.c_ubyte*1024)]
class TaskCompletion(C.Structure):
    _fields_=[('struct_size',U32),('output_size',U32),('info',TaskInfo),('output',C.c_ubyte*1024)]
class SchedulerStats(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','host_count','outstanding','queued','running','ready','outstanding_peak','running_peak','ready_peak','cpu_running','inference_running','reserved')]+[(n,U64) for n in ('admitted','released','rejected','reserved_bytes')]

class ScheduleBatchRequest(C.Structure):
    _fields_=[('struct_size',U32),('operation',U32),('count',U32),('reserved',U32),('targets',U64*8),('requests',ScheduleRequest*8)]
class ScheduleBatchItem(C.Structure):
    _fields_=[('status',U32),('reserved',U32),('task',U64),('completion',TaskCompletion)]
class ScheduleBatchResult(C.Structure):
    _fields_=[('struct_size',U32),('completed',U32),('reserved0',U32),('reserved1',U32),('items',ScheduleBatchItem*8)]

def signatures():
    p=C.POINTER
    return {'na_scheduler_open':[U64,U64,p(SchedulerConfig)],'na_scheduler_close':[U64,U64],
            'na_scheduler_stats':[U64,U64,p(SchedulerStats)],'na_schedule_submit':[U64,U64,p(ScheduleRequest),p(U64)],
            'na_schedule_claim':[U64,U32,p(TaskWork)],'na_schedule_check':[U64,U64],
            'na_schedule_complete':[U64,U64,p(TaskResult)],'na_schedule_cancel':[U64,U64],
            'na_schedule_get':[U64,U64,p(TaskInfo)],'na_schedule_take':[U64,U64,p(TaskCompletion)],'na_schedule_release':[U64,U64],'na_schedule_batch':[U64,p(ScheduleBatchRequest),p(ScheduleBatchResult)]}

def initialized(kind):
    value=kind(); value.struct_size=C.sizeof(value); return value

def scheduler_defaults(agents=64):
    c=initialized(SchedulerConfig)
    c.cpu_workers=2; c.inference_workers=1; c.cpu_slots=128; c.inference_slots=32
    c.agents=agents; c.per_agent_limit=8; c.host_ready_limit=32; c.max_execution_ns=500000000
    return c

class Scheduler:
    def __init__(self,runtime): self.runtime=runtime
    @property
    def api(self): return self.runtime.library.api
    def open(self,host,config): check(self.api.na_scheduler_open(self.runtime.handle,host,C.byref(config)))
    def close(self,host): check(self.api.na_scheduler_close(self.runtime.handle,host))
    def submit(self,agent,request):
        task=U64(); check(self.api.na_schedule_submit(self.runtime.handle,agent,C.byref(request),C.byref(task))); return task.value
    def claim(self,lane=0,wait=False):
        value=initialized(TaskWork); status=self.api.na_schedule_claim(self.runtime.handle,lane|(0x80000000 if wait else 0),C.byref(value))
        if status==17: return None
        check(status); return value
    def check_work(self,lease): return self.api.na_schedule_check(self.runtime.handle,lease)
    def complete(self,lease,result): check(self.api.na_schedule_complete(self.runtime.handle,lease,C.byref(result)))
    def cancel(self,task): check(self.api.na_schedule_cancel(self.runtime.handle,task))
    def get(self,task):
        value=initialized(TaskInfo); check(self.api.na_schedule_get(self.runtime.handle,task,C.byref(value))); return value
    def take(self,host):
        value=initialized(TaskCompletion); status=self.api.na_schedule_take(self.runtime.handle,host,C.byref(value))
        if status==17: return None
        check(status); return value
    def release(self,task): check(self.api.na_schedule_release(self.runtime.handle,task))
    def batch(self,request):
        out=initialized(ScheduleBatchResult); status=self.api.na_schedule_batch(self.runtime.handle,C.byref(request),C.byref(out)); return status,out
    def stats(self,host):
        value=initialized(SchedulerStats); check(self.api.na_scheduler_stats(self.runtime.handle,host,C.byref(value))); return value
