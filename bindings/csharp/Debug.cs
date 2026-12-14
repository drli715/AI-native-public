using System;
using System.Runtime.InteropServices;
namespace NativeAgent {
    [StructLayout(LayoutKind.Sequential)]public struct DebugConfig {public uint StructSize,Capacity,StageMask,Reserved;}
    [StructLayout(LayoutKind.Sequential)]public struct TraceEvent {
        public uint StructSize,Operation,Stage,Status,State,Flags,Node,Reserved;
        public ulong Sequence,MonotonicNs,DurationNs,Runtime,Host,Session,Agent;
        public Identity Identity;
        public ulong ObservationSequence,HostTick,SimulationNs,Object,Related,ActionId;
    }
    [StructLayout(LayoutKind.Sequential)]public struct TraceQuery {public uint StructSize,Reserved;public ulong AfterSequence,Agent;}
    [StructLayout(LayoutKind.Sequential)]public struct TracePage {
        public uint StructSize,Count;public ulong OldestSequence,NewestSequence,NextSequence,LostEvents;
        [MarshalAs(UnmanagedType.ByValArray,SizeConst=32)]public TraceEvent[] Events;
    }
    [StructLayout(LayoutKind.Sequential)]public unsafe struct TraceMetric {public ulong Count,Errors,TotalNs,MaxNs;public fixed ulong Buckets[16];}
    [StructLayout(LayoutKind.Sequential)]public struct TraceStats {
        public uint StructSize,Capacity,StageMask,Reserved;public ulong Recorded,Overwritten,ReservedBytes,CorrelationMisses;
        [MarshalAs(UnmanagedType.ByValArray,SizeConst=7)]public TraceMetric[] Stages;
    }
    [StructLayout(LayoutKind.Sequential)]public struct DebugAgentState {
        public uint StructSize,Available,WaitFlags,PolicyState,PolicyNode,ActionState,TaskState,FailureStatus;
        public uint FailureOperation,FailureNode,ActiveActions,QueuedTasks,RunningTasks,ModelState,Reserved0,Reserved1;
        public ulong Agent,Host,Session,Action,Task,Model,ModelTask;public Identity Identity;
        public ulong ObservationSequence,GoalId,PolicyRevision,PolicyToken,ActionId;
        public ulong ActionUsed,ActionLimit,ModelRequestsUsed,ModelRequestLimit,CostUsedMicroCny,CostLimitMicroCny;
        public ulong FailureSequence,HostTick,SimulationNs;
    }
    public static partial class NativeMethods {
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_debug_open(ulong rt,ref DebugConfig c);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_debug_close(ulong rt);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_trace_read(ulong rt,ref TraceQuery q,ref TracePage o);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_trace_get_stats(ulong rt,ref TraceStats o);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_debug_agent(ulong rt,ulong agent,ref DebugAgentState o);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_debug_list(ulong rt,ulong host,uint index,out ulong agent);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_debug_goal(ulong rt,ulong agent,ulong goalId);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_trace_model_sample(ulong rt,ulong agent,ulong model,ulong task);
    }
    public sealed class Debug:IDisposable {
        readonly ulong rt;bool opened;
        public Debug(ulong runtime,uint capacity=4096){rt=runtime;var c=new DebugConfig{StructSize=16,Capacity=capacity,StageMask=127};NativeMethods.Check(NativeMethods.na_debug_open(rt,ref c));opened=true;}
        public TraceStats Stats(){var o=new TraceStats{StructSize=1168,Stages=new TraceMetric[7]};NativeMethods.Check(NativeMethods.na_trace_get_stats(rt,ref o));return o;}
        public TracePage Read(ulong after=0,ulong agent=0){var q=new TraceQuery{StructSize=24,AfterSequence=after,Agent=agent};var o=new TracePage{StructSize=5672,Events=new TraceEvent[32]};NativeMethods.Check(NativeMethods.na_trace_read(rt,ref q,ref o));return o;}
        public DebugAgentState Agent(ulong agent){var o=new DebugAgentState{StructSize=272};NativeMethods.Check(NativeMethods.na_debug_agent(rt,agent,ref o));return o;}
        public ulong List(ulong host,uint index){ulong o;NativeMethods.Check(NativeMethods.na_debug_list(rt,host,index,out o));return o;}
        public void Goal(ulong agent,ulong goalId){NativeMethods.Check(NativeMethods.na_debug_goal(rt,agent,goalId));}
        public void ModelSample(ulong agent,ulong model,ulong task){NativeMethods.Check(NativeMethods.na_trace_model_sample(rt,agent,model,task));}
        public void Dispose(){if(opened){NativeMethods.Check(NativeMethods.na_debug_close(rt));opened=false;}}
    }
}
