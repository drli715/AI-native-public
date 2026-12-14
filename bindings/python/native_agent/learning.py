"""Bounded native learning; synchronous trainer belongs on an application worker."""
import ctypes as C
from . import U32,U64,check
D=C.c_double
class MemoryProposal(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','key_id','source','reserved')]+[(n,U64) for n in ('proposal_id','source_revision','expected_version','world_generation','observation_sequence')]+[('value',D)]
class MemoryRule(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','key_id','source_mask','reserved')]+[('minimum',D),('maximum',D)]
class MemoryReview(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','decision','duplicate','has_value')]+[(n,U64) for n in ('version','sequence','proposal_id')]+[('value',D)]
class LearningSample(C.Structure):
    _fields_=[('features',D*8),('target',D)]
class LearningDataset(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','feature_count','sample_count','reserved')]+[('dataset_id',U64),('samples',LearningSample*64)]
class WeightPackage(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','format_version','feature_count','trainer_id')]+[(n,U64) for n in ('version','parent_version','dataset_id','training_steps')]+[('weights',D*8),('bias',D),('checksum',U64)]
class TrainingRequest(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','epochs','reserved0','reserved1')]+[('target_version',U64),('learning_rate',D),('l2',D),('initial',WeightPackage),('training',LearningDataset)]
class WeightsConfig(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','max_versions','max_leases','reserved')]+[('max_mse',D),('min_improvement',D),('evaluation',LearningDataset)]
class WeightReport(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','accepted','sample_count','reserved')]+[(n,U64) for n in ('version','parent_version','evaluation_dataset_id')]+[('mse',D),('parent_mse',D)]
class WeightsInfo(C.Structure):
    _fields_=[(n,U32) for n in ('struct_size','versions','leases','reserved')]+[(n,U64) for n in ('generation','active_version','previous_version')]
class WeightInput(C.Structure):
    _fields_=[('struct_size',U32),('feature_count',U32),('features',D*8)]
class WeightOutput(C.Structure):
    _fields_=[('struct_size',U32),('reserved',U32),('version',U64),('generation',U64),('value',D)]
TYPES=(MemoryProposal,MemoryRule,MemoryReview,LearningSample,LearningDataset,WeightPackage,TrainingRequest,WeightsConfig,WeightReport,WeightsInfo,WeightInput,WeightOutput)
def signatures():
    p=C.POINTER
    return {
        'na_memory_review_proposal':[U64,U64,p(MemoryProposal),p(MemoryRule),U32,p(MemoryReview)],
        'na_memory_revoke_proposal':[U64,U64,U32,U64,U64,p(MemoryReview)],
        'na_memory_get_review':[U64,U64,U32,p(MemoryReview)],
        'na_trainer_train':[p(TrainingRequest),p(WeightPackage)],'na_weights_seal':[p(WeightPackage)],
        'na_weights_open':[p(WeightsConfig),p(U64)],'na_weights_register':[U64,p(WeightPackage),p(WeightReport)],
        'na_weights_activate':[U64,U64,U64,p(WeightsInfo)],'na_weights_rollback':[U64,U64,p(WeightsInfo)],
        'na_weights_acquire':[U64,p(U64)],'na_weights_predict':[U64,U64,p(WeightInput),p(WeightOutput)],
        'na_weights_release':[U64,U64],'na_weights_get_info':[U64,p(WeightsInfo)],
        'na_weights_get_package':[U64,U64,p(WeightPackage)],'na_weights_close':[U64]}
class Learning:
    def __init__(self,library):
        self.library=library;self.api=library.api
        for n,args in signatures().items():
            f=getattr(self.api,n);f.argtypes=args;f.restype=U32
    def _out(self,name,kind,*args):
        out=kind()
        if hasattr(out,'struct_size'):out.struct_size=C.sizeof(kind)
        check(getattr(self.api,name)(*args,C.byref(out)));return out
    def seal(self,p):check(self.api.na_weights_seal(C.byref(p)));return p
    def train(self,q):return self._out('na_trainer_train',WeightPackage,C.byref(q))
    def open(self,q):return self._out('na_weights_open',U64,C.byref(q)).value
    def add(self,h,p):return self._out('na_weights_register',WeightReport,h,C.byref(p))
    def activate(self,h,v,g):return self._out('na_weights_activate',WeightsInfo,h,v,g)
    def rollback(self,h,g):return self._out('na_weights_rollback',WeightsInfo,h,g)
    def acquire(self,h):return self._out('na_weights_acquire',U64,h).value
    def predict(self,h,l,x):return self._out('na_weights_predict',WeightOutput,h,l,C.byref(x))
    def release(self,h,l):check(self.api.na_weights_release(h,l))
    def info(self,h):return self._out('na_weights_get_info',WeightsInfo,h)
    def package(self,h,v):return self._out('na_weights_get_package',WeightPackage,h,v)
    def close(self,h):check(self.api.na_weights_close(h))
    def review(self,rt,a,p,rule,decision):return self._out('na_memory_review_proposal',MemoryReview,rt,a,C.byref(p),C.byref(rule),decision)
    def revoke(self,rt,a,key,id,expected):return self._out('na_memory_revoke_proposal',MemoryReview,rt,a,key,id,expected)
    def memory(self,rt,a,key):return self._out('na_memory_get_review',MemoryReview,rt,a,key)
