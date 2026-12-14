"""Safe-boundary recovery; debit before external work, query unknown effects."""
import ctypes as C
from . import U32,U64,check
from .lifecycle import Dispatch
from .adapter import CommandReply
from .action import ActionInfo
class RecoveryConfig(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','journal_bytes_max','reserved0','reserved1')]+[(n,U64) for n in ('action_limit','model_request_limit','cost_limit_micro_cny')]+[('directory',C.c_char*512)]
class RecoveryInfo(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','restored','agents','actions')]+[(n,U64) for n in ('generation','action_used','model_requests_used','cost_used_micro_cny','action_limit','model_request_limit','cost_limit_micro_cny','restore_count')]+[(n,U32) for n in ('dropped_messages','released_claims')]
class RecoveryCharge(C.Structure):
    _fields_=[('struct_size',U32),('reserved',U32)]+[(n,U64) for n in ('request_id','expected_generation','actions','model_requests','cost_micro_cny')]
class RecoveryAgent(C.Structure):
    _fields_=[('struct_size',U32),('reserved',U32)]+[(n,U64) for n in ('saved_agent','agent','saved_session','session')]
TYPES=(RecoveryConfig,RecoveryInfo,RecoveryCharge,RecoveryAgent)
def signatures():
    p=C.POINTER
    return {'na_recovery_open':[U64,U64,p(RecoveryConfig)],'na_recovery_commit':[U64,U64,U64,U64,p(RecoveryInfo)],'na_recovery_restore':[U64,U64,p(U64),p(RecoveryInfo)],'na_recovery_charge_budget':[U64,U64,p(RecoveryCharge),p(RecoveryInfo)],'na_recovery_prepare':[U64,U64,U64,U32,U64,p(Dispatch)],'na_recovery_complete':[U64,U64,U64,p(CommandReply),p(ActionInfo)],'na_recovery_checkpoint':[U64,U64],'na_recovery_get_info':[U64,U64,p(RecoveryInfo)],'na_recovery_get_agent':[U64,U64,U32,p(RecoveryAgent)],'na_recovery_get_action':[U64,U64,U32,p(U64)],'na_recovery_close':[U64,U64]}
def recovery_defaults(directory,actions=1000,requests=32,cost=1000000):
    q=RecoveryConfig();q.struct_size=C.sizeof(q);q.journal_bytes_max=16777216;q.action_limit=actions;q.model_request_limit=requests;q.cost_limit_micro_cny=cost;q.directory=str(directory).encode('utf-8');return q
class Recovery:
    def __init__(self,library,rt,host,config):
        self.api=library.api;self.rt=rt;self.host=host;check(self.api.na_recovery_open(rt,host,C.byref(config)))
    def _out(self,name,t,*args):
        o=t();o.struct_size=C.sizeof(o);check(getattr(self.api,'na_recovery_'+name)(self.rt,self.host,*args,C.byref(o)));return o
    def info(self):return self._out('get_info',RecoveryInfo)
    def commit(self,weights=0,expected=None):return self._out('commit',RecoveryInfo,weights,self.info().generation if expected is None else expected)
    def restore(self):
        w=U64();o=self._out('restore',RecoveryInfo,C.byref(w));return w.value,o
    def charge(self,q):return self._out('charge_budget',RecoveryInfo,C.byref(q))
    def prepare(self,a,op,deadline):return self._out('prepare',Dispatch,a,op,deadline)
    def complete(self,lease,reply):return self._out('complete',ActionInfo,lease,C.byref(reply) if reply is not None else None)
    def checkpoint(self):check(self.api.na_recovery_checkpoint(self.rt,self.host))
    def agent(self,i):return self._out('get_agent',RecoveryAgent,i)
    def action(self,i):
        o=U64();check(self.api.na_recovery_get_action(self.rt,self.host,i,C.byref(o)));return o.value
    def close(self):check(self.api.na_recovery_close(self.rt,self.host))
