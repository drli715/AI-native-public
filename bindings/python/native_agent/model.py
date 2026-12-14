"""Native asynchronous model workers. Credentials never cross this binding."""
import ctypes as C
from . import U32,U64,check
class ModelConfig(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','provider','queue_capacity','max_requests','timeout_ms','max_output_tokens','reserved0','reserved1')]+[('max_cost_micro_cny',U64),('credential_file',C.c_char*512)]
class ModelRequest(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','candidate_count','feature_count','image_bytes')]+[('observation_sequence',U64),('deadline_monotonic_ns',U64),('instruction',C.c_char*512),('candidate_ids',C.c_int64*8),('features',(C.c_double*8)*8),('observation',C.c_double*8)]
class ModelResult(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','state','result_status','http_status','input_tokens','output_tokens','cached_tokens','outcome_unknown')]+[('candidate_id',C.c_int64)]+[(n,U64) for n in ('observation_sequence','queue_ns','request_ns','total_ns','reserved_micro_cny','cost_micro_cny')]+[('response_id',C.c_char*96)]
class ModelInfo(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','provider','live_tasks','running','admitted','transmitted','completed','max_requests')]+[(n,U64) for n in ('reserved_micro_cny','cost_micro_cny','max_cost_micro_cny')]+[('model',C.c_char*64)]
def signatures():
    p=C.POINTER
    return {'na_model_open':[p(ModelConfig),p(U64)],'na_model_submit':[U64,p(ModelRequest),p(C.c_uint8),U32,p(U64)],'na_model_get':[U64,U64,p(ModelResult)],'na_model_cancel':[U64,U64],'na_model_release':[U64,U64],'na_model_get_info':[U64,p(ModelInfo)],'na_model_close':[U64]}
def model_defaults(provider,credential_file=''):
    c=ModelConfig();c.struct_size=C.sizeof(c);c.provider=provider;c.queue_capacity=4;c.max_requests=12;c.timeout_ms=30000;c.max_output_tokens=128;c.max_cost_micro_cny=200000;c.credential_file=str(credential_file).encode('utf-8');return c
class Models:
    def __init__(self,library): self.api=library.api
    def open(self,config):
        h=U64();check(self.api.na_model_open(C.byref(config),C.byref(h)));return h.value
    def submit(self,model,request,image=b''):
        b=(C.c_uint8*len(image)).from_buffer_copy(image);h=U64();check(self.api.na_model_submit(model,C.byref(request),b,len(image),C.byref(h)));return h.value
    def get(self,model,task):
        r=ModelResult();r.struct_size=C.sizeof(r);check(self.api.na_model_get(model,task,C.byref(r)));return r
    def cancel(self,model,task):check(self.api.na_model_cancel(model,task))
    def release(self,model,task):check(self.api.na_model_release(model,task))
    def info(self,model):
        r=ModelInfo();r.struct_size=C.sizeof(r);check(self.api.na_model_get_info(model,C.byref(r)));return r
    def close(self,model):check(self.api.na_model_close(model))
