using System;
using System.Runtime.InteropServices;
namespace NativeAgent {
    [StructLayout(LayoutKind.Sequential)] public unsafe struct PolicyNode {
        public uint Kind,ChildCount,ParameterCount,Comparison;
        public fixed uint Children[8]; public fixed byte Key[64];
        public uint ExpectedKind,Reserved; public long Expected; public ulong TimeoutNs;
        public fixed byte Parameters[2*216];
    }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct PolicyGraph {
        public uint StructSize,Version,NodeCount,Root; public fixed byte Nodes[32*568];
    }
    [StructLayout(LayoutKind.Sequential)] public struct PolicyTickInput {
        public uint StructSize,MaxVisits; public ulong BudgetNs; public Observation Observation;
    }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct PolicyState {
        public uint StructSize,State,Visits,Node,RequestKind,CancelRequested,ResultStatus,ParameterCount;
        public ulong Token,Revision,ObservationSequence,DeadlineMonotonicNs;
        public fixed byte Key[64]; public fixed byte Parameters[2*216]; public ulong TickNs,Ticks;
    }
    public static partial class NativeMethods {
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_policy_load(ulong runtime,ulong agent,ref PolicyGraph graph);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_policy_tick(ulong runtime,ulong agent,ref PolicyTickInput input,ref PolicyState state);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_policy_get(ulong runtime,ulong agent,ref PolicyState state);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_policy_resolve(ulong runtime,ulong agent,ulong token,uint result);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_policy_interrupt(ulong runtime,ulong agent);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_policy_restart(ulong runtime,ulong agent);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_policy_clear(ulong runtime,ulong agent);
    }
    public sealed class Policy {
        readonly Runtime runtime;
        public Policy(Runtime owner) { runtime=owner; }
        public void Load(ulong agent,PolicyGraph graph) { NativeMethods.Check(NativeMethods.na_policy_load(runtime.Handle,agent,ref graph)); }
        public PolicyState Tick(ulong agent,Observation observation,uint visits=64,ulong budgetNs=1000000) {
            var input=new PolicyTickInput { StructSize=(uint)Marshal.SizeOf(typeof(PolicyTickInput)),MaxVisits=visits,BudgetNs=budgetNs,Observation=observation };
            var state=new PolicyState { StructSize=(uint)Marshal.SizeOf(typeof(PolicyState)) }; NativeMethods.Check(NativeMethods.na_policy_tick(runtime.Handle,agent,ref input,ref state)); return state;
        }
        public PolicyState Get(ulong agent) { var state=new PolicyState { StructSize=(uint)Marshal.SizeOf(typeof(PolicyState)) }; NativeMethods.Check(NativeMethods.na_policy_get(runtime.Handle,agent,ref state)); return state; }
        public void Resolve(ulong agent,ulong token,uint result) { NativeMethods.Check(NativeMethods.na_policy_resolve(runtime.Handle,agent,token,result)); }
        public void Interrupt(ulong agent) { NativeMethods.Check(NativeMethods.na_policy_interrupt(runtime.Handle,agent)); }
        public void Restart(ulong agent) { NativeMethods.Check(NativeMethods.na_policy_restart(runtime.Handle,agent)); }
        public void Clear(ulong agent) { NativeMethods.Check(NativeMethods.na_policy_clear(runtime.Handle,agent)); }
    }
}
