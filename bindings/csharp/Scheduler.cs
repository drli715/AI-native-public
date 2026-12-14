using System;
using System.Runtime.InteropServices;
namespace NativeAgent
{
    [StructLayout(LayoutKind.Sequential)] public struct SchedulerConfig { public uint StructSize,CpuWorkers,InferenceWorkers,CpuSlots,InferenceSlots,Agents,PerAgentLimit,HostReadyLimit; public ulong MaxExecutionNs; public uint Reserved0,Reserved1; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct ScheduleRequest { public uint StructSize,Lane,Priority,InputSize; public ulong ObservationSequence,DeadlineMonotonicNs,BudgetNs; public fixed byte Input[1024]; }
    [StructLayout(LayoutKind.Sequential)] public struct TaskInfo { public uint StructSize,State,ResultStatus,StopRequested,Lane,Priority,Permissions,Reserved; public ulong Task,Host; public Identity Identity; public ulong EntityId,EntityGeneration,ObservationSequence,SubmittedMonotonicNs,StartedMonotonicNs,FinishedMonotonicNs,DeadlineMonotonicNs,BudgetNs; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct TaskWork { public uint StructSize,InputSize; public ulong Lease; public TaskInfo Info; public fixed byte Input[1024]; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct TaskResult { public uint StructSize,ResultStatus,OutputSize,Reserved; public fixed byte Output[1024]; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct TaskCompletion { public uint StructSize,OutputSize; public TaskInfo Info; public fixed byte Output[1024]; }
    [StructLayout(LayoutKind.Sequential)] public struct SchedulerStats { public uint StructSize,HostCount,Outstanding,Queued,Running,Ready,OutstandingPeak,RunningPeak,ReadyPeak,CpuRunning,InferenceRunning,Reserved; public ulong Admitted,Released,Rejected,ReservedBytes; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct ScheduleBatchRequest { public uint StructSize,Operation,Count,Reserved; public fixed ulong Targets[8]; public fixed byte Requests[8*1064]; }
    [StructLayout(LayoutKind.Sequential)] public struct ScheduleBatchItem { public uint Status,Reserved; public ulong Task; public TaskCompletion Completion; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct ScheduleBatchResult { public uint StructSize,Completed,Reserved0,Reserved1; public fixed byte Items[8*1200]; }
    public static partial class NativeMethods
    {
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_scheduler_open(ulong runtime,ulong host,ref SchedulerConfig config);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_scheduler_close(ulong runtime,ulong host);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_scheduler_stats(ulong runtime,ulong host,ref SchedulerStats stats);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_schedule_submit(ulong runtime,ulong agent,ref ScheduleRequest request,out ulong task);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_schedule_claim(ulong runtime,uint lane,ref TaskWork work);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_schedule_check(ulong runtime,ulong lease);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_schedule_complete(ulong runtime,ulong lease,ref TaskResult result);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_schedule_cancel(ulong runtime,ulong task);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_schedule_get(ulong runtime,ulong task,ref TaskInfo info);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_schedule_take(ulong runtime,ulong host,ref TaskCompletion completion);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_schedule_release(ulong runtime,ulong task);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_schedule_batch(ulong runtime,ref ScheduleBatchRequest request,ref ScheduleBatchResult result);
    }
    public sealed class Scheduler
    {
        public const uint Wait=0x80000000;
        readonly Runtime runtime;
        public Scheduler(Runtime value) { runtime=value; }
        public static SchedulerConfig Defaults(uint agents) { return new SchedulerConfig { StructSize=48,CpuWorkers=2,InferenceWorkers=1,CpuSlots=128,InferenceSlots=32,Agents=agents,PerAgentLimit=8,HostReadyLimit=32,MaxExecutionNs=500000000 }; }
        public void Open(ulong host,ref SchedulerConfig config) { NativeMethods.Check(NativeMethods.na_scheduler_open(runtime.Handle,host,ref config)); }
        public void Close(ulong host) { NativeMethods.Check(NativeMethods.na_scheduler_close(runtime.Handle,host)); }
        public ulong Submit(ulong agent,ref ScheduleRequest request) { ulong task; NativeMethods.Check(NativeMethods.na_schedule_submit(runtime.Handle,agent,ref request,out task)); return task; }
        public uint Claim(uint lane,ref TaskWork work) { work=new TaskWork { StructSize=1192 }; return NativeMethods.na_schedule_claim(runtime.Handle,lane,ref work); }
        public uint CheckWork(ulong lease) { return NativeMethods.na_schedule_check(runtime.Handle,lease); }
        public void Complete(ulong lease,ref TaskResult result) { NativeMethods.Check(NativeMethods.na_schedule_complete(runtime.Handle,lease,ref result)); }
        public uint Batch(ref ScheduleBatchRequest request,out ScheduleBatchResult result) { result=new ScheduleBatchResult { StructSize=9616 }; return NativeMethods.na_schedule_batch(runtime.Handle,ref request,ref result); }
        public void Cancel(ulong task) { NativeMethods.Check(NativeMethods.na_schedule_cancel(runtime.Handle,task)); }
        public TaskInfo Get(ulong task) { var info=new TaskInfo { StructSize=152 }; NativeMethods.Check(NativeMethods.na_schedule_get(runtime.Handle,task,ref info)); return info; }
        public uint Take(ulong host,ref TaskCompletion completion) { completion=new TaskCompletion { StructSize=1184 }; return NativeMethods.na_schedule_take(runtime.Handle,host,ref completion); }
        public void Release(ulong task) { NativeMethods.Check(NativeMethods.na_schedule_release(runtime.Handle,task)); }
        public SchedulerStats Stats(ulong host) { var stats=new SchedulerStats { StructSize=80 }; NativeMethods.Check(NativeMethods.na_scheduler_stats(runtime.Handle,host,ref stats)); return stats; }
    }
}
