"""Bounded local cooperation; reservations do not grant game permissions."""
import ctypes as C
from . import U32,U64,check
class CoopConfig(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','max_messages','max_claims','max_members')]+[('max_ttl_ns',U64)]
class CoopMessageRequest(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','channel','data_size','reserved')]+[(n,U64) for n in ('message_id','target','ttl_ns')]+[('data',C.c_uint8*256)]
class CoopMessage(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','channel','data_size','reserved')]+[(n,U64) for n in ('sequence','message_id','sender','target','expires_monotonic_ns')]+[('data',C.c_uint8*256)]
class CoopReceiveQuery(C.Structure):
    _fields_=[('struct_size',U32),('channel',U32),('after_sequence',U64)]
class CoopClaimRequest(C.Structure):
    _fields_=[('struct_size',U32),('kind',U32)]+[(n,U64) for n in ('key','request_id','expected_version','ttl_ns')]
class CoopClaimQuery(C.Structure):
    _fields_=[('struct_size',U32),('kind',U32),('key',U64)]
class CoopClaimView(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','kind','state','reserved')]+[(n,U64) for n in ('key','owner','version','expires_monotonic_ns')]
class CoopChange(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','kind','operation','reserved')]+[('key',U64),('expected_version',U64)]
class CoopResolution(C.Structure):
    _fields_=[('struct_size',U32),('kind',U32)]+[(n,U64) for n in ('key','expected_version','target','ttl_ns')]
class CoopStats(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','messages','claims','held')]+[('latest_sequence',U64),('reserved_bytes',U64)]
TYPES=(CoopConfig,CoopMessageRequest,CoopMessage,CoopReceiveQuery,CoopClaimRequest,CoopClaimQuery,CoopClaimView,CoopChange,CoopResolution,CoopStats)
def signatures():
    p=C.POINTER
    result={'na_coop_open':[U64,U64,p(CoopConfig)],'na_coop_close':[U64,U64], 'na_coop_get_stats':[U64,U64,p(CoopStats)]}
    for n,q,o in (('send',CoopMessageRequest,CoopMessage),('receive',CoopReceiveQuery,CoopMessage),('claim',CoopClaimRequest,CoopClaimView),('inspect',CoopClaimQuery,CoopClaimView),('update',CoopChange,CoopClaimView),('resolve',CoopResolution,CoopClaimView)):
        result['na_coop_'+n]=[U64,U64,p(q),p(o)]
    return result
class Cooperation:
    def __init__(self,library):self.api=library.api
    def open(self,rt,h,q):check(self.api.na_coop_open(rt,h,C.byref(q)))
    def close(self,rt,h):check(self.api.na_coop_close(rt,h))
    def _call(self,n,t,rt,a,q=None):
        out=t();out.struct_size=C.sizeof(t)
        args=[rt,a]+([C.byref(q)] if q is not None else [])+[C.byref(out)]
        check(getattr(self.api,'na_coop_'+n)(*args));return out
    def send(self,rt,a,q):return self._call('send',CoopMessage,rt,a,q)
    def receive(self,rt,a,q):return self._call('receive',CoopMessage,rt,a,q)
    def claim(self,rt,a,q):return self._call('claim',CoopClaimView,rt,a,q)
    def inspect(self,rt,a,q):return self._call('inspect',CoopClaimView,rt,a,q)
    def update(self,rt,a,q):return self._call('update',CoopClaimView,rt,a,q)
    def resolve(self,rt,a,q):return self._call('resolve',CoopClaimView,rt,a,q)
    def stats(self,rt,a):return self._call('get_stats',CoopStats,rt,a)
