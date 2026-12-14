import ctypes as C
from . import U32, U64, Identity, Action, Dispatch, CommandReply, check

class ActionInfo(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','state','permissions','validity_status','attempts','active_dispatches','cancel_requested','reconciliation_required')]+[(n,U64) for n in ('action','host','agent')]+[('identity',Identity)]+[(n,U64) for n in ('action_id','entity_id','entity_generation','receipt_sequence')]+[(n,U32) for n in ('idempotent','supports_query','supports_cancel','reserved')]
class ActionSnapshot(C.Structure):
    _fields_=[('struct_size',U32),('version',U32),('info',ActionInfo),('request',Action),('checksum',U64)]
class ActionBatchInput(C.Union):
    _fields_=[('request',Action),('reply',CommandReply),('snapshot',ActionSnapshot)]
class ActionBatchOutput(C.Union):
    _fields_=[('dispatch',Dispatch),('snapshot',ActionSnapshot)]
class ActionBatchStep(C.Structure):
    _fields_=[('operation',U32),('flags',U32),('target',U64),('adapter_operation',U32),('reserved',U32),('deadline_monotonic_ns',U64),('input',ActionBatchInput)]
class ActionBatchRequest(C.Structure):
    _fields_=[('struct_size',U32),('count',U32),('reserved0',U32),('reserved1',U32),('steps',ActionBatchStep*8)]
class ActionBatchItem(C.Structure):
    _fields_=[('status',U32),('operation',U32),('action',U64),('info',ActionInfo),('output',ActionBatchOutput)]
class ActionBatchResult(C.Structure):
    _fields_=[('struct_size',U32),('completed',U32),('reserved0',U32),('reserved1',U32),('items',ActionBatchItem*8)]
def signatures():
    p=C.POINTER
    return {'na_action_submit':[U64,U64,p(Action),p(U64)],'na_action_get':[U64,U64,p(ActionInfo)],
            'na_action_prepare':[U64,U64,U32,U64,p(Dispatch)],'na_action_complete':[U64,U64,p(CommandReply),p(ActionInfo)],
            'na_action_cancel':[U64,U64],'na_action_export':[U64,U64,p(ActionSnapshot)],
            'na_action_recover':[U64,U64,p(ActionSnapshot)],'na_action_release':[U64,U64],
            'na_action_batch':[U64,p(ActionBatchRequest),p(ActionBatchResult)]}
def initialized(kind):
    value=kind(); value.struct_size=C.sizeof(value); return value
class Actions:
    def __init__(self,runtime): self.runtime=runtime
    @property
    def api(self): return self.runtime.library.api
    def submit(self,agent,request):
        action=U64(); check(self.api.na_action_submit(self.runtime.handle,agent,C.byref(request),C.byref(action))); return action.value
    def get(self,action):
        info=initialized(ActionInfo); check(self.api.na_action_get(self.runtime.handle,action,C.byref(info))); return info
    def prepare(self,action,operation,deadline):
        d=initialized(Dispatch); check(self.api.na_action_prepare(self.runtime.handle,action,operation,deadline,C.byref(d))); return d
    def complete(self,lease,reply=None):
        info=initialized(ActionInfo)
        status=self.api.na_action_complete(self.runtime.handle,lease,C.byref(reply) if reply is not None else None,C.byref(info))
        return status,info
    def cancel(self,action): check(self.api.na_action_cancel(self.runtime.handle,action))
    def snapshot(self,action):
        value=initialized(ActionSnapshot); check(self.api.na_action_export(self.runtime.handle,action,C.byref(value))); return value
    def recover(self,action,snapshot): check(self.api.na_action_recover(self.runtime.handle,action,C.byref(snapshot)))
    def release(self,action): check(self.api.na_action_release(self.runtime.handle,action))
    def batch(self,request):
        result=initialized(ActionBatchResult); status=self.api.na_action_batch(self.runtime.handle,C.byref(request),C.byref(result)); return status,result
