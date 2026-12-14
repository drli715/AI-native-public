using System;
using System.Runtime.InteropServices;
namespace NativeAgent
{
    [StructLayout(LayoutKind.Sequential)] public struct HostEntity { public ulong EntityId,EntityGeneration; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct HostConfig { public uint StructSize,EntityCount,Paused,Reserved; public AdapterManifest Manifest; public ulong HostTick,SimulationNs; public fixed byte Entities[64*16]; }
    [StructLayout(LayoutKind.Sequential)] public struct HostInfo { public uint StructSize,Paused,Connected,OwnerThread,SessionCount,AgentCount,ActiveDispatches,EntityCount; public ulong HostId,InstanceId,WorldGeneration,HostTick,SimulationNs,LastEventSequence; }
    [StructLayout(LayoutKind.Sequential)] public struct HostEvent { public uint StructSize,Type,Reserved0,Reserved1; public ulong Sequence,WorldGeneration,HostTick,SimulationNs,EntityId,EntityGeneration; }
    [StructLayout(LayoutKind.Sequential)] public struct SessionConfig { public uint StructSize,Direction,Permissions,Reserved; public ulong TeamId; }
    [StructLayout(LayoutKind.Sequential)] public struct AgentBinding { public uint StructSize,Permissions; public ulong EntityId,EntityGeneration; }
    [StructLayout(LayoutKind.Sequential)] public struct AgentInfo { public uint StructSize,Permissions,Paused,OwnerThread; public ulong Host,Session,Agent,EntityId,EntityGeneration; public Identity Identity; public ulong ObservationSequence,LastSampledMonotonicNs; }
    [StructLayout(LayoutKind.Sequential)] public struct Dispatch { public uint StructSize,Reserved; public ulong Lease,Host,Session,Agent,EntityId,EntityGeneration; public CommandPacket Packet; }
    public delegate uint HostExchange(ref Dispatch data,ref CommandReply reply);
    public struct DispatchResult { public uint Status; public Dispatch Dispatch; public CommandReply Reply; public AdapterResponse Value; }
    public static partial class NativeMethods {
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_host_attach(ulong runtime,ref HostConfig config,out ulong host);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_host_detach(ulong runtime,ulong host);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_host_get_info(ulong runtime,ulong host,ref HostInfo info);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_host_event(ulong runtime,ulong host,ref HostEvent data);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_session_create(ulong runtime,ulong host,ref SessionConfig config,out ulong session);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_session_destroy(ulong runtime,ulong session);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_agent_bind(ulong runtime,ulong session,ref AgentBinding binding,out ulong agent);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_agent_unbind(ulong runtime,ulong agent);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_agent_get_info(ulong runtime,ulong agent,ref AgentInfo info);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_agent_observe(ulong runtime,ulong agent,ref Observation observation);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_dispatch_begin(ulong runtime,ulong agent,ref AdapterRequest request,ref Dispatch data);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_dispatch_check(ulong runtime,ulong lease);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_dispatch_end(ulong runtime,ulong lease,ref CommandReply reply,ref AdapterResponse response);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl,EntryPoint="na_dispatch_end")] public static extern uint na_dispatch_abort(ulong runtime,ulong lease,IntPtr noReply,ref AdapterResponse response);
    }
    public sealed class Lifecycle {
        readonly Runtime runtime;
        public Lifecycle(Runtime owner) { runtime=owner; }
        public ulong Attach(HostConfig config) { ulong id; NativeMethods.Check(NativeMethods.na_host_attach(runtime.Handle,ref config,out id)); return id; }
        public void Detach(ulong id) { NativeMethods.Check(NativeMethods.na_host_detach(runtime.Handle,id)); }
        public HostInfo HostInfo(ulong id) { var info=new HostInfo { StructSize=80 }; NativeMethods.Check(NativeMethods.na_host_get_info(runtime.Handle,id,ref info)); return info; }
        public void Event(ulong id,HostEvent data) { NativeMethods.Check(NativeMethods.na_host_event(runtime.Handle,id,ref data)); }
        public ulong Session(ulong host,SessionConfig config) { ulong id; NativeMethods.Check(NativeMethods.na_session_create(runtime.Handle,host,ref config,out id)); return id; }
        public void CloseSession(ulong id) { NativeMethods.Check(NativeMethods.na_session_destroy(runtime.Handle,id)); }
        public ulong Bind(ulong session,AgentBinding binding) { ulong id; NativeMethods.Check(NativeMethods.na_agent_bind(runtime.Handle,session,ref binding,out id)); return id; }
        public void Unbind(ulong agent) { NativeMethods.Check(NativeMethods.na_agent_unbind(runtime.Handle,agent)); }
        public AgentInfo AgentInfo(ulong id) { var info=new AgentInfo { StructSize=112 }; NativeMethods.Check(NativeMethods.na_agent_get_info(runtime.Handle,id,ref info)); return info; }
        public void Observe(ulong id,Observation observation) { NativeMethods.Check(NativeMethods.na_agent_observe(runtime.Handle,id,ref observation)); }
        public DispatchResult Dispatch(ulong agent,AdapterRequest request,HostExchange exchange) {
            var result=new DispatchResult { Dispatch=new Dispatch { StructSize=2056 },Value=new AdapterResponse { StructSize=1864,State=7 } };
            var runtimeId=runtime.Handle;
            result.Status=NativeMethods.na_dispatch_begin(runtimeId,agent,ref request,ref result.Dispatch); if(result.Status!=0) return result;
            var lease=result.Dispatch.Lease; result.Status=NativeMethods.na_dispatch_check(runtimeId,lease);
            if(result.Status!=0) { NativeMethods.na_dispatch_abort(runtimeId,lease,IntPtr.Zero,ref result.Value); return result; }
            result.Reply=new CommandReply { StructSize=1848 };
            try { result.Reply.TransportStatus=exchange(ref result.Dispatch,ref result.Reply); }
            catch { result.Reply=new CommandReply { StructSize=1848,TransportStatus=11 }; }
            result.Status=NativeMethods.na_dispatch_end(runtimeId,lease,ref result.Reply,ref result.Value); return result;
        }
    }
}
