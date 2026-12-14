import ctypes as C
from . import U32, U64, check

class MemoryConfig(C.Structure):
    _fields_=[('struct_size',U32),('flags',U32),('max_entries',U32),('reserved',U32),('directory',C.c_char*512)]
class MemoryIdentity(C.Structure):
    _fields_=[('struct_size',U32),('reserved',U32),('session_key',U64),('actor_key',U64)]
class MemoryQuery(C.Structure):
    _fields_=[('struct_size',U32),('scope',U32),('key',C.c_char*64)]
class MemoryUpdate(C.Structure):
    _fields_=[('struct_size',U32),('scope',U32),('tier',U32),('value_size',U32),('expected_version',U64),('key',C.c_char*64),('data',C.c_ubyte*1024)]
class MemoryReceipt(C.Structure):
    _fields_=[('struct_size',U32),('reserved',U32),('version',U64),('sequence',U64),('lock_wait_ns',U64)]
class MemoryValue(C.Structure):
    _fields_=[('struct_size',U32),('tier',U32),('value_size',U32),('durable',U32),('version',U64),('sequence',U64),('data',C.c_ubyte*1024)]
class MemoryStats(C.Structure):
    _fields_=[('struct_size',U32),('health',U32)]+[(name,U64) for name in ('accepted','durable_sequence','last_sequence','ordinary_pending','critical_pending','ordinary_peak','critical_peak','rejected','journal_bytes','checkpoint_bytes','entries','oldest_pending_ns','max_persist_ns','flushes')]

def signatures():
    p=C.POINTER
    return {'na_memory_open':[U64,U64,p(MemoryConfig)],'na_memory_close':[U64,U64],
            'na_memory_bind':[U64,U64,p(MemoryIdentity)],'na_memory_put':[U64,U64,p(MemoryUpdate),p(MemoryReceipt)],
            'na_memory_get':[U64,U64,p(MemoryQuery),p(MemoryValue)],'na_memory_stats':[U64,U64,p(MemoryStats)],
            'na_memory_flush':[U64,U64],'na_memory_checkpoint':[U64,U64]}

class Memory:
    def __init__(self,runtime): self.runtime=runtime
    @property
    def api(self): return self.runtime.library.api
    def open(self,host,config): check(self.api.na_memory_open(self.runtime.handle,host,C.byref(config)))
    def close(self,host): check(self.api.na_memory_close(self.runtime.handle,host))
    def bind(self,agent,identity): check(self.api.na_memory_bind(self.runtime.handle,agent,C.byref(identity)))
    def put(self,agent,update):
        result=MemoryReceipt(); result.struct_size=C.sizeof(result)
        check(self.api.na_memory_put(self.runtime.handle,agent,C.byref(update),C.byref(result))); return result
    def get(self,agent,query):
        result=MemoryValue(); result.struct_size=C.sizeof(result)
        check(self.api.na_memory_get(self.runtime.handle,agent,C.byref(query),C.byref(result))); return result
    def stats(self,host):
        result=MemoryStats(); result.struct_size=C.sizeof(result)
        check(self.api.na_memory_stats(self.runtime.handle,host,C.byref(result))); return result
    def flush(self,host): check(self.api.na_memory_flush(self.runtime.handle,host))
    def checkpoint(self,host): check(self.api.na_memory_checkpoint(self.runtime.handle,host))
