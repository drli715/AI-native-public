using System;
using System.Runtime.InteropServices;
namespace NativeAgent
{
    [StructLayout(LayoutKind.Sequential)] public unsafe struct CommandMapping { public Capability Capability; public fixed byte ExecuteCommand[64]; public fixed byte QueryCommand[64]; public fixed byte CancelCommand[64]; public uint Directions,Reserved; public fixed byte ArgumentNames[8*64]; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct ObservationMapping { public fixed byte Source[64]; public fixed byte Target[64]; public uint Kind,Permissions,Required,Reserved; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct DirectionRequirement { public fixed byte Capability[64]; public uint Directions,Reserved; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct AdapterManifest {
        public uint StructSize,SchemaMajor,SchemaMinor,MappingCount,ObservationCount,RequirementCount,Directions,Features,GrantedPermissions,TransportKind,ObservationThread,Reserved;
        public fixed byte AdapterId[64]; public fixed byte GameBuild[64]; public fixed byte HostProtocol[64]; public fixed byte ObserveCommand[64]; public fixed byte CoordinateFrame[64];
        public ulong HostId,InstanceId,WorldGeneration,MaxObservationAgeNs; public double CoordinateScale;
        public fixed byte Mappings[8*1632]; public fixed byte Observations[8*144]; public fixed byte Requirements[16*72];
    }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct AdapterGap { public uint Code,Directions; public fixed byte Capability[64]; public fixed byte Remediation[96]; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct AdapterReport { public uint StructSize,Ready,GapCount,OmittedCount; public fixed byte Gaps[32*168]; }
    [StructLayout(LayoutKind.Sequential)] public struct AdapterRequest { public uint StructSize,Operation,Direction,Reserved; public ulong RequestId,DeadlineMonotonicNs; public NativeAction Action; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct CommandPacket { public uint StructSize,Operation,ParameterCount,ExecutionThread; public Identity Identity; public ulong RequestId,ActionId,DeadlineMonotonicNs; public fixed byte AdapterId[64]; public fixed byte Capability[64]; public fixed byte Command[64]; public fixed byte Parameters[8*216]; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct CommandReply { public uint StructSize,TransportStatus,State,ValueCount; public Identity Identity; public ulong RequestId,ActionId; public uint Confirmed,Reserved; public ulong Sequence,HostTick,SimulationNs,SampledMonotonicNs,WallUtcMs; public fixed byte Values[8*216]; }
    [StructLayout(LayoutKind.Sequential)] public struct AdapterResponse { public uint StructSize,State,OutcomeKnown,Reserved; public ulong ActionId; public Observation Observation; }
    public struct AdapterResult { public uint Status; public AdapterResponse Value; }
    public delegate uint AdapterExchange(ref CommandPacket packet,ref CommandReply reply);
    public static partial class NativeMethods {
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_adapter_preflight(ref AdapterManifest manifest,uint directions,ref AdapterReport report);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_adapter_add_mapping(ref AdapterManifest manifest,ref CommandMapping mapping);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_adapter_prepare(ref AdapterManifest manifest,ref AdapterRequest request,ref ValidationContext context,ref CommandPacket packet);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_adapter_complete(ref AdapterManifest manifest,ref CommandPacket packet,ref CommandReply reply,ref ValidationContext context,ref AdapterResponse response);
    }
    public sealed class CommandAdapter {
        AdapterManifest manifest;
        public CommandAdapter(AdapterManifest value) { manifest=value; var report=new AdapterReport { StructSize=(uint)Marshal.SizeOf(typeof(AdapterReport)) }; NativeMethods.Check(NativeMethods.na_adapter_preflight(ref manifest,0,ref report)); }
        public uint Preflight(uint directions,ref AdapterReport report) { return NativeMethods.na_adapter_preflight(ref manifest,directions,ref report); }
        public void AddMapping(ref CommandMapping mapping) { NativeMethods.Check(NativeMethods.na_adapter_add_mapping(ref manifest,ref mapping)); }
        public AdapterResult Transact(AdapterRequest request,ValidationContext context,AdapterExchange exchange) {
            var result=new AdapterResult { Value=new AdapterResponse { StructSize=(uint)Marshal.SizeOf(typeof(AdapterResponse)),State=7 } };
            var packet=new CommandPacket { StructSize=(uint)Marshal.SizeOf(typeof(CommandPacket)) };
            result.Status=NativeMethods.na_adapter_prepare(ref manifest,ref request,ref context,ref packet);
            if(result.Status!=0) return result;
            var reply=new CommandReply { StructSize=(uint)Marshal.SizeOf(typeof(CommandReply)) };
            try { reply.TransportStatus=exchange(ref packet,ref reply); } catch { reply=new CommandReply { StructSize=(uint)Marshal.SizeOf(typeof(CommandReply)),TransportStatus=11 }; }
            ulong now; NativeMethods.Check(NativeMethods.na_monotonic_ns(out now)); context.NowMonotonicNs=now;
            result.Status=NativeMethods.na_adapter_complete(ref manifest,ref packet,ref reply,ref context,ref result.Value); return result;
        }
    }
}
