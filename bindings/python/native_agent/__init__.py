"""Synchronous ctypes bindings to the same native C ABI; no Python core."""
import ctypes as C
from pathlib import Path
U32, U64, I64 = C.c_uint32, C.c_uint64, C.c_int64

class ProtocolVersion(C.Structure):
    _fields_ = [(name, U32) for name in ("major", "minor", "min_reader_minor", "reserved")]
class Vector3(C.Structure):
    _fields_ = [(name, C.c_double) for name in ("x", "y", "z")]
class Value(C.Structure):
    _fields_ = [("kind", U32), ("reserved", U32), ("integer", I64), ("real", C.c_double), ("vector", Vector3), ("entity", U64), ("text", C.c_char * 96)]
class Parameter(C.Structure):
    _fields_ = [("name", C.c_char * 64), ("value", Value)]
class ParameterSpec(C.Structure):
    _fields_ = [("name", C.c_char * 64), ("kind", U32), ("required", U32), ("integer_min", I64), ("integer_max", I64), ("real_min", C.c_double), ("real_max", C.c_double)]
class Capability(C.Structure):
    _fields_ = [("struct_size", U32), ("parameter_count", U32), ("name", C.c_char * 64), ("required_permissions", U32), ("execution_thread", U32), ("idempotency", U32), ("supports_query", U32), ("parameters", ParameterSpec * 8)]
class Identity(C.Structure):
    _fields_ = [(name, U64) for name in ("host_id", "instance_id", "world_generation", "session_id", "agent_id")]
class Action(C.Structure):
    _fields_ = [("struct_size", U32), ("parameter_count", U32), ("protocol", ProtocolVersion), ("identity", Identity), ("action_id", U64), ("observation_sequence", U64), ("deadline_monotonic_ns", U64), ("valid_until_tick", U64), ("priority", C.c_int32), ("reserved", U32), ("capability", C.c_char * 64), ("parameters", Parameter * 8)]
class Observation(C.Structure):
    _fields_ = [("struct_size", U32), ("state_count", U32), ("protocol", ProtocolVersion), ("identity", Identity), ("sequence", U64), ("host_tick", U64), ("simulation_ns", U64), ("sampled_monotonic_ns", U64), ("wall_utc_ms", U64), ("permissions", U32), ("reserved", U32), ("state", Parameter * 8)]
class ValidationContext(C.Structure):
    _fields_ = [("struct_size", U32), ("live_entity_count", U32), ("identity", Identity), ("host_tick", U64), ("simulation_ns", U64), ("now_monotonic_ns", U64), ("observation_sequence", U64), ("granted_permissions", U32), ("agent_alive", U32), ("live_entities", U64 * 64)]
class RuntimeConfig(C.Structure):
    _fields_ = [(name, U32) for name in ("struct_size", "abi_major", "abi_minor", "max_agents")]
class RuntimeInfo(C.Structure):
    _fields_ = [("struct_size", U32), ("capacity", U32), ("reserved_storage_bytes", U64)]
class StatusError(RuntimeError):
    def __init__(self, status):
        self.status = status
        super().__init__(f"Native Agent status {status}")
def check(status):
    if status != 0:
        raise StatusError(status)

class NativeLibrary:
    def __init__(self, library_path):
        self.path = Path(library_path).resolve(strict=True)
        self.api = C.CDLL(str(self.path))
        p = C.POINTER
        signatures = {
            "na_abi_version": [p(U32), p(U32)], "na_get_version": [p(C.c_char), U32, p(U32)],
            "na_error_name": [U32, p(C.c_char), U32, p(U32)], "na_monotonic_ns": [p(U64)],
            "na_runtime_create": [p(RuntimeConfig), p(U64)], "na_runtime_destroy": [U64],
            "na_runtime_get_info": [U64, p(RuntimeInfo)], "na_agent_reserve": [U64, p(U64)],
            "na_agent_release": [U64, U64], "na_agent_is_active": [U64, U64, p(U32)],
            "na_validate_protocol": [p(ProtocolVersion)], "na_validate_capability": [p(Capability)],
            "na_validate_action": [p(Action), p(Capability), p(ValidationContext)],
            "na_validate_observation": [p(Observation), p(ValidationContext), U64],
        }
        for name, arguments in signatures.items():
            method = getattr(self.api, name)
            method.argtypes, method.restype = arguments, U32
        from .adapter import bind_adapter
        bind_adapter(self.api)
        from .lifecycle import bind_lifecycle
        bind_lifecycle(self.api)
        from .memory import signatures as memory_signatures
        for name, arguments in memory_signatures().items():
            method=getattr(self.api,name); method.argtypes,method.restype=arguments,U32
        from .scheduler import signatures as scheduler_signatures
        for name, arguments in scheduler_signatures().items():
            method=getattr(self.api,name); method.argtypes,method.restype=arguments,U32
        from .action import signatures as action_signatures
        for name, arguments in action_signatures().items():
            method=getattr(self.api,name); method.argtypes,method.restype=arguments,U32
        from .perception import signatures as perception_signatures
        for name, arguments in perception_signatures().items():
            method=getattr(self.api,name); method.argtypes,method.restype=arguments,U32
        from .policy import signatures as policy_signatures
        for name, arguments in policy_signatures().items():
            method=getattr(self.api,name); method.argtypes,method.restype=arguments,U32
        from .model import signatures as model_signatures
        for name, arguments in model_signatures().items():
            method=getattr(self.api,name); method.argtypes,method.restype=arguments,U32
        from .planner import signatures as planner_signatures
        for name, arguments in planner_signatures().items():
            method=getattr(self.api,name); method.argtypes,method.restype=arguments,U32
        from .learning import signatures as learning_signatures
        for name, arguments in learning_signatures().items():
            method=getattr(self.api,name); method.argtypes,method.restype=arguments,U32
        from .cooperation import signatures as cooperation_signatures
        for name, arguments in cooperation_signatures().items():
            method=getattr(self.api,name); method.argtypes,method.restype=arguments,U32
        from .recovery import signatures as recovery_signatures
        for name, arguments in recovery_signatures().items():
            method=getattr(self.api,name); method.argtypes,method.restype=arguments,U32
        from .debug import signatures as debug_signatures
        for name, arguments in debug_signatures().items():
            method=getattr(self.api,name); method.argtypes,method.restype=arguments,U32
    def version(self):
        required = U32()
        status = self.api.na_get_version(None, 0, C.byref(required))
        if status != 10: raise StatusError(status)
        buffer = C.create_string_buffer(required.value)
        check(self.api.na_get_version(buffer, required.value, C.byref(required)))
        return buffer.value.decode("ascii")

class Runtime:
    def __init__(self, library, capacity=64):
        self.library = library
        self.handle = U64()
        config = RuntimeConfig(C.sizeof(RuntimeConfig), 1, 0, capacity)
        check(library.api.na_runtime_create(C.byref(config), C.byref(self.handle)))
    def reserve(self):
        result = U64()
        check(self.library.api.na_agent_reserve(self.handle, C.byref(result)))
        return result.value
    def release(self, agent): check(self.library.api.na_agent_release(self.handle, agent))
    def active(self, agent):
        result = U32()
        check(self.library.api.na_agent_is_active(self.handle, agent, C.byref(result)))
        return bool(result.value)
    def info(self):
        result = RuntimeInfo(C.sizeof(RuntimeInfo), 0, 0)
        check(self.library.api.na_runtime_get_info(self.handle, C.byref(result)))
        return result
    def close(self):
        if self.handle.value:
            check(self.library.api.na_runtime_destroy(self.handle))
            self.handle.value = 0
    def __enter__(self): return self
    def __exit__(self, *_): self.close()

from .adapter import CommandMapping, ObservationMapping, DirectionRequirement, AdapterManifest, AdapterGap, AdapterReport, AdapterRequest, CommandPacket, CommandReply, AdapterResponse, CommandAdapter
from .lifecycle import HostEntity, HostConfig, HostInfo, HostEvent, SessionConfig, AgentBinding, AgentInfo, Dispatch, Lifecycle
from .memory import MemoryConfig, MemoryIdentity, MemoryQuery, MemoryUpdate, MemoryReceipt, MemoryValue, MemoryStats, Memory
from .scheduler import SchedulerConfig, ScheduleRequest, TaskInfo, TaskWork, TaskResult, TaskCompletion, SchedulerStats, Scheduler, scheduler_defaults, ScheduleBatchRequest, ScheduleBatchItem, ScheduleBatchResult
from .action import ActionInfo, ActionSnapshot, Actions, ActionBatchInput, ActionBatchOutput, ActionBatchStep, ActionBatchRequest, ActionBatchItem, ActionBatchResult
from .perception import PerceptionConfig, PerceptionFrame, PerceptionView, PerceptionOutput, PerceptionCompletion, PerceptionStats, Perception, perception_defaults
from .policy import PolicyNode, PolicyGraph, PolicyTickInput, PolicyState, Policy
from .model import ModelConfig,ModelRequest,ModelResult,ModelInfo,Models,model_defaults

from .planner import PlannerConfig,PlanGoal,PlanOption,PlanMemoryRule,PlanMemory,PlannerRequest,PlannerProposal,Planner,planner_defaults
from .learning import MemoryProposal,MemoryRule,MemoryReview,LearningSample,LearningDataset,WeightPackage,TrainingRequest,WeightsConfig,WeightReport,WeightsInfo,WeightInput,WeightOutput,Learning
from .cooperation import CoopConfig,CoopMessageRequest,CoopMessage,CoopReceiveQuery,CoopClaimRequest,CoopClaimQuery,CoopClaimView,CoopChange,CoopResolution,CoopStats,Cooperation
from .recovery import RecoveryConfig,RecoveryInfo,RecoveryCharge,RecoveryAgent,Recovery,recovery_defaults
from .debug import DebugConfig,TraceEvent,TraceQuery,TracePage,TraceMetric,TraceStats,DebugAgentState,Debug
