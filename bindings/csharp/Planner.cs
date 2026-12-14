using System;
using System.Runtime.InteropServices;
namespace NativeAgent {
    [StructLayout(LayoutKind.Sequential)] public struct PlannerConfig {
        public uint StructSize,AllowRemote,Reserved0,Reserved1; public ModelConfig Backend;
    }
    [StructLayout(LayoutKind.Sequential)] public struct PlanGoal {public uint Id,Reserved;public double Target;}
    [StructLayout(LayoutKind.Sequential)] public unsafe struct PlanOption {public uint Id,Reserved;public fixed double Features[8];}
    [StructLayout(LayoutKind.Sequential)] public struct PlanMemoryRule {public uint KeyId,Reserved;public ulong ExpectedVersion;public double Minimum,Maximum;}
    [StructLayout(LayoutKind.Sequential)] public struct PlanMemory {public uint KeyId,Reserved;public ulong ExpectedVersion;public double Value;}
    [StructLayout(LayoutKind.Sequential)] public unsafe struct PlannerRequest {
        public uint StructSize,GoalCount,OptionCount,MemoryCount,FeatureCount,Reserved;
        public ulong ObservationSequence,PlanRevision,DeadlineMonotonicNs;public fixed double Observation[8];
        public PlanGoal Goal0,Goal1,Goal2,Goal3;
        public PlanOption Option0,Option1,Option2,Option3,Option4,Option5,Option6,Option7;
        public PlanMemoryRule Memory0,Memory1,Memory2,Memory3;
    }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct PlannerProposal {
        public uint StructSize,Provider,GoalId,StepCount,MemoryCount,Reserved;
        public ulong WorldGeneration,ObservationSequence,PlanRevision;public fixed uint Steps[4];
        public PlanMemory Memory0,Memory1,Memory2,Memory3;public ModelResult Transport;
    }
    public static partial class NativeMethods {
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_planner_open(ref PlannerConfig config,out ulong planner);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_planner_submit(ulong planner,ulong runtime,ulong agent,ref PlannerRequest request,out ulong task);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_planner_get(ulong planner,ulong task,ref PlannerProposal proposal);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_planner_review(ulong planner,ulong task,ulong runtime,ulong agent,ref PlannerProposal proposal);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_planner_cancel(ulong planner,ulong task);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_planner_release(ulong planner,ulong task);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_planner_get_info(ulong planner,ref ModelInfo info);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_planner_close(ulong planner);
    }
    public sealed class Planner {
        public ulong Open(PlannerConfig c){ulong h;NativeMethods.Check(NativeMethods.na_planner_open(ref c,out h));return h;}
        public ulong Submit(ulong h,ulong runtime,ulong agent,PlannerRequest q){ulong t;NativeMethods.Check(NativeMethods.na_planner_submit(h,runtime,agent,ref q,out t));return t;}
        public PlannerProposal Get(ulong h,ulong t){var r=new PlannerProposal{StructSize=(uint)Marshal.SizeOf(typeof(PlannerProposal))};NativeMethods.Check(NativeMethods.na_planner_get(h,t,ref r));return r;}
        public PlannerProposal Review(ulong h,ulong t,ulong runtime,ulong agent){var r=new PlannerProposal{StructSize=(uint)Marshal.SizeOf(typeof(PlannerProposal))};NativeMethods.Check(NativeMethods.na_planner_review(h,t,runtime,agent,ref r));return r;}
        public ModelInfo Info(ulong h){var r=new ModelInfo{StructSize=(uint)Marshal.SizeOf(typeof(ModelInfo))};NativeMethods.Check(NativeMethods.na_planner_get_info(h,ref r));return r;}
        public void Cancel(ulong h,ulong t){NativeMethods.Check(NativeMethods.na_planner_cancel(h,t));}
        public void Release(ulong h,ulong t){NativeMethods.Check(NativeMethods.na_planner_release(h,t));}
        public void Close(ulong h){NativeMethods.Check(NativeMethods.na_planner_close(h));}
    }
}
