using System;
using System.Runtime.InteropServices;
using System.Text;
namespace NativeAgent
{
    [StructLayout(LayoutKind.Sequential)] public struct RuntimeConfig { public uint StructSize, AbiMajor, AbiMinor, MaxAgents; }
    [StructLayout(LayoutKind.Sequential)] public struct RuntimeInfo { public uint StructSize, Capacity; public ulong ReservedStorageBytes; }
    [StructLayout(LayoutKind.Sequential)] public struct ProtocolVersion { public uint Major, Minor, MinReaderMinor, Reserved; }
    [StructLayout(LayoutKind.Sequential)] public struct Vector3 { public double X, Y, Z; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct Value { public uint Kind, Reserved; public long Integer; public double Real; public Vector3 Vector; public ulong Entity; public fixed byte Text[96]; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct Parameter { public fixed byte Name[64]; public Value Value; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct ParameterSpec { public fixed byte Name[64]; public uint Kind, Required; public long IntegerMin, IntegerMax; public double RealMin, RealMax; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct Capability { public uint StructSize, ParameterCount; public fixed byte Name[64]; public uint RequiredPermissions, ExecutionThread, Idempotency, SupportsQuery; public fixed byte Parameters[8*104]; }
    [StructLayout(LayoutKind.Sequential)] public struct Identity { public ulong HostId, InstanceId, WorldGeneration, SessionId, AgentId; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct NativeAction { public uint StructSize, ParameterCount; public ProtocolVersion Protocol; public Identity Identity; public ulong ActionId, ObservationSequence, DeadlineMonotonicNs, ValidUntilTick; public int Priority; public uint Reserved; public fixed byte Capability[64]; public fixed byte Parameters[8*216]; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct Observation { public uint StructSize, StateCount; public ProtocolVersion Protocol; public Identity Identity; public ulong Sequence, HostTick, SimulationNs, SampledMonotonicNs, WallUtcMs; public uint Permissions, Reserved; public fixed byte State[8*216]; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct ValidationContext { public uint StructSize, LiveEntityCount; public Identity Identity; public ulong HostTick, SimulationNs, NowMonotonicNs, ObservationSequence; public uint GrantedPermissions, AgentAlive; public fixed ulong LiveEntities[64]; }
    public static partial class NativeMethods
    {
        const string Library = "libnative_agent.dll";
        [DllImport(Library, CallingConvention=CallingConvention.Cdecl)] public static extern uint na_abi_version(out uint major, out uint minor);
        [DllImport(Library, CallingConvention=CallingConvention.Cdecl)] public static extern uint na_get_version([Out] byte[] buffer, uint capacity, out uint required);
        [DllImport(Library, CallingConvention=CallingConvention.Cdecl)] public static extern uint na_error_name(uint code, [Out] byte[] buffer, uint capacity, out uint required);
        [DllImport(Library, CallingConvention=CallingConvention.Cdecl)] public static extern uint na_monotonic_ns(out ulong result);
        [DllImport(Library, CallingConvention=CallingConvention.Cdecl)] public static extern uint na_runtime_create(ref RuntimeConfig config, out ulong result);
        [DllImport(Library, CallingConvention=CallingConvention.Cdecl)] public static extern uint na_runtime_destroy(ulong runtime);
        [DllImport(Library, CallingConvention=CallingConvention.Cdecl)] public static extern uint na_runtime_get_info(ulong runtime, ref RuntimeInfo info);
        [DllImport(Library, CallingConvention=CallingConvention.Cdecl)] public static extern uint na_agent_reserve(ulong runtime, out ulong result);
        [DllImport(Library, CallingConvention=CallingConvention.Cdecl)] public static extern uint na_agent_release(ulong runtime, ulong agent);
        [DllImport(Library, CallingConvention=CallingConvention.Cdecl)] public static extern uint na_agent_is_active(ulong runtime, ulong agent, out uint result);
        [DllImport(Library, CallingConvention=CallingConvention.Cdecl)] public static extern uint na_validate_protocol(ref ProtocolVersion version);
        [DllImport(Library, CallingConvention=CallingConvention.Cdecl)] public static extern uint na_validate_capability(ref Capability capability);
        [DllImport(Library, CallingConvention=CallingConvention.Cdecl)] public static extern uint na_validate_action(ref NativeAction action, ref Capability capability, ref ValidationContext context);
        [DllImport(Library, CallingConvention=CallingConvention.Cdecl)] public static extern uint na_validate_observation(ref Observation observation, ref ValidationContext context, ulong maxAgeNs);
        public static void Check(uint status) { if (status != 0) throw new NativeStatusException(status); }
        public static string Version() { uint size; if (na_get_version(null,0,out size)!=10) throw new InvalidOperationException("version query failed"); var buffer=new byte[size]; Check(na_get_version(buffer,size,out size)); return Encoding.ASCII.GetString(buffer,0,(int)size-1); }
    }
    public class NativeStatusException : Exception
    {
        public uint Status { get; private set; }
        public NativeStatusException(uint status) : base("Native Agent status " + status) { Status=status; }
    }
    public sealed class Runtime : IDisposable
    {
        readonly object gate=new object();
        ulong handle;
        internal ulong Handle { get { lock(gate) return handle; } }
        public Runtime(uint capacity) { var config=new RuntimeConfig { StructSize=16, AbiMajor=1, AbiMinor=0, MaxAgents=capacity }; NativeMethods.Check(NativeMethods.na_runtime_create(ref config,out handle)); }
        public ulong Reserve() { lock(gate) { ulong agent; NativeMethods.Check(NativeMethods.na_agent_reserve(handle,out agent)); return agent; } }
        public void Release(ulong agent) { lock(gate) NativeMethods.Check(NativeMethods.na_agent_release(handle,agent)); }
        public bool Active(ulong agent) { lock(gate) { uint active; NativeMethods.Check(NativeMethods.na_agent_is_active(handle,agent,out active)); return active!=0; } }
        public RuntimeInfo Info() { lock(gate) { var info=new RuntimeInfo { StructSize=16 }; NativeMethods.Check(NativeMethods.na_runtime_get_info(handle,ref info)); return info; } }
        public void Dispose() { lock(gate) { if (handle!=0) { NativeMethods.Check(NativeMethods.na_runtime_destroy(handle)); handle=0; } } GC.SuppressFinalize(this); }
        ~Runtime() { lock(gate) { if (handle!=0) { NativeMethods.na_runtime_destroy(handle); handle=0; } } }
    }
}
