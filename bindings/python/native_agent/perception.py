"""Immutable perception frames and explicit asynchronous consumer leases."""
import ctypes as C
from . import U32, U64, Observation, Parameter, check

class PerceptionConfig(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','frames','leases','per_agent_frames','enable_images','max_image_bytes','total_image_bytes','reserved')]+[(n,U64) for n in ('max_age_ns','max_alignment_skew_ns')]
class PerceptionFrame(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','kind','permissions','event_count')]+[('observation',Observation)]+[(n,U64) for n in ('sequence','base_sequence','previous_event_sequence','sampled_monotonic_ns')]+[(n,U32) for n in ('pixel_format','width','height','row_stride','image_bytes','transfer','reserved0','reserved1')]+[('gpu_readback_ns',U64),('source',C.c_char*64),('events',Parameter*8)]
class PerceptionView(C.Structure):
    _fields_=[('struct_size',U32),('reserved',U32),('frame',U64),('lease',U64),('data',PerceptionFrame)]
class PerceptionOutput(C.Structure):
    _fields_=[('struct_size',U32),('state_count',U32),('state',Parameter*8)]
class PerceptionCompletion(C.Structure):
    _fields_=[('struct_size',U32),('result_status',U32),('frame',U64),('processing_ns',U64),('observation',Observation)]
class PerceptionStats(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','frames','leases','images_enabled')]+[(n,U64) for n in ('live_image_bytes','peak_image_bytes','published','rejected','copy_bytes','copy_ns','gpu_readback_count','gpu_readback_ns','completed','failed','perception_ns','max_perception_ns','reserved_bytes')]

def signatures():
    p=C.POINTER
    return {'na_perception_open':[U64,U64,p(PerceptionConfig)],'na_perception_close':[U64,U64],
            'na_perception_publish':[U64,U64,p(PerceptionFrame),p(C.c_uint8),U32,p(U64)],
            'na_perception_acquire':[U64,U64,U64,p(PerceptionView)],
            'na_perception_read':[U64,U64,U32,p(C.c_uint8),U32,p(U32)],
            'na_perception_complete':[U64,U64,p(PerceptionOutput),p(PerceptionCompletion)],
            'na_perception_release':[U64,U64],'na_perception_get_stats':[U64,U64,p(PerceptionStats)]}
def initialized(kind):
    value=kind(); value.struct_size=C.sizeof(value); return value
def perception_defaults(images=True):
    return PerceptionConfig(C.sizeof(PerceptionConfig),32,32,4,int(images),4194304,8388608,0,1000000000,5000000)
class Perception:
    def __init__(self,runtime): self.runtime=runtime
    @property
    def api(self): return self.runtime.library.api
    def open(self,host,config=None):
        if config is None: config=perception_defaults()
        check(self.api.na_perception_open(self.runtime.handle,host,C.byref(config)))
    def close(self,host): check(self.api.na_perception_close(self.runtime.handle,host))
    def publish(self,agent,frame,pixels=b''):
        data=(C.c_uint8*len(pixels)).from_buffer_copy(pixels); result=U64()
        check(self.api.na_perception_publish(self.runtime.handle,agent,C.byref(frame),data,len(pixels),C.byref(result))); return result.value
    def acquire(self,agent,frame):
        view=initialized(PerceptionView); check(self.api.na_perception_acquire(self.runtime.handle,agent,frame,C.byref(view))); return view
    def read(self,lease,offset,size):
        data=(C.c_uint8*size)(); copied=U32(); check(self.api.na_perception_read(self.runtime.handle,lease,offset,data,size,C.byref(copied))); return bytes(data[:copied.value])
    def complete(self,lease,output=None):
        result=initialized(PerceptionCompletion)
        status=self.api.na_perception_complete(self.runtime.handle,lease,C.byref(output) if output is not None else None,C.byref(result)); return status,result
    def release(self,frame): check(self.api.na_perception_release(self.runtime.handle,frame))
    def stats(self,host):
        result=initialized(PerceptionStats); check(self.api.na_perception_get_stats(self.runtime.handle,host,C.byref(result))); return result
