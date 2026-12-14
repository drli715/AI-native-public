using System;
using System.Runtime.InteropServices;
namespace NativeAgent {
    [StructLayout(LayoutKind.Sequential)] public struct PerceptionConfig {
        public uint StructSize,Frames,Leases,PerAgentFrames,EnableImages,MaxImageBytes,TotalImageBytes,Reserved;
        public ulong MaxAgeNs,MaxAlignmentSkewNs;
    }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct PerceptionFrame {
        public uint StructSize,Kind,Permissions,EventCount; public Observation Observation;
        public ulong Sequence,BaseSequence,PreviousEventSequence,SampledMonotonicNs;
        public uint PixelFormat,Width,Height,RowStride,ImageBytes,Transfer,Reserved0,Reserved1;
        public ulong GpuReadbackNs; public fixed byte Source[64]; public fixed byte Events[8*216];
    }
    [StructLayout(LayoutKind.Sequential)] public struct PerceptionView {
        public uint StructSize,Reserved; public ulong Frame,Lease; public PerceptionFrame Data;
    }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct PerceptionOutput {
        public uint StructSize,StateCount; public fixed byte State[8*216];
    }
    [StructLayout(LayoutKind.Sequential)] public struct PerceptionCompletion {
        public uint StructSize,ResultStatus; public ulong Frame,ProcessingNs; public Observation Observation;
    }
    [StructLayout(LayoutKind.Sequential)] public struct PerceptionStats {
        public uint StructSize,Frames,Leases,ImagesEnabled;
        public ulong LiveImageBytes,PeakImageBytes,Published,Rejected,CopyBytes,CopyNs,GpuReadbackCount,GpuReadbackNs;
        public ulong Completed,Failed,PerceptionNs,MaxPerceptionNs,ReservedBytes;
    }
    public static partial class NativeMethods {
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_perception_open(ulong runtime,ulong host,ref PerceptionConfig config);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_perception_close(ulong runtime,ulong host);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_perception_publish(ulong runtime,ulong agent,ref PerceptionFrame frame,[In] byte[] pixels,uint size,out ulong id);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_perception_acquire(ulong runtime,ulong agent,ulong frame,ref PerceptionView view);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_perception_read(ulong runtime,ulong lease,uint offset,[Out] byte[] buffer,uint size,out uint copied);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_perception_complete(ulong runtime,ulong lease,ref PerceptionOutput output,ref PerceptionCompletion completion);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl,EntryPoint="na_perception_complete")] public static extern uint na_perception_abort(ulong runtime,ulong lease,IntPtr output,ref PerceptionCompletion completion);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_perception_release(ulong runtime,ulong frame);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_perception_get_stats(ulong runtime,ulong host,ref PerceptionStats stats);
    }
    public sealed class Perception {
        readonly Runtime runtime;
        public Perception(Runtime owner) { runtime=owner; }
        public static PerceptionConfig Defaults(bool images) { return new PerceptionConfig { StructSize=48,Frames=32,Leases=32,PerAgentFrames=4,EnableImages=images?1u:0u,MaxImageBytes=4194304,TotalImageBytes=8388608,MaxAgeNs=1000000000,MaxAlignmentSkewNs=5000000 }; }
        public void Open(ulong host,PerceptionConfig config) { NativeMethods.Check(NativeMethods.na_perception_open(runtime.Handle,host,ref config)); }
        public void Close(ulong host) { NativeMethods.Check(NativeMethods.na_perception_close(runtime.Handle,host)); }
        public ulong Publish(ulong agent,PerceptionFrame frame,byte[] pixels) { ulong id; NativeMethods.Check(NativeMethods.na_perception_publish(runtime.Handle,agent,ref frame,pixels,(uint)(pixels==null?0:pixels.Length),out id)); return id; }
        public PerceptionView Acquire(ulong agent,ulong frame) { var view=new PerceptionView { StructSize=(uint)Marshal.SizeOf(typeof(PerceptionView)) }; NativeMethods.Check(NativeMethods.na_perception_acquire(runtime.Handle,agent,frame,ref view)); return view; }
        public byte[] Read(ulong lease,uint offset,uint size) { var data=new byte[size]; uint copied; NativeMethods.Check(NativeMethods.na_perception_read(runtime.Handle,lease,offset,data,size,out copied)); return data; }
        public uint Complete(ulong lease,ref PerceptionOutput output,out PerceptionCompletion result) { result=new PerceptionCompletion { StructSize=(uint)Marshal.SizeOf(typeof(PerceptionCompletion)) }; return NativeMethods.na_perception_complete(runtime.Handle,lease,ref output,ref result); }
        public uint Abort(ulong lease,out PerceptionCompletion result) { result=new PerceptionCompletion { StructSize=(uint)Marshal.SizeOf(typeof(PerceptionCompletion)) }; return NativeMethods.na_perception_abort(runtime.Handle,lease,IntPtr.Zero,ref result); }
        public void Release(ulong frame) { NativeMethods.Check(NativeMethods.na_perception_release(runtime.Handle,frame)); }
        public PerceptionStats Stats(ulong host) { var s=new PerceptionStats { StructSize=(uint)Marshal.SizeOf(typeof(PerceptionStats)) }; NativeMethods.Check(NativeMethods.na_perception_get_stats(runtime.Handle,host,ref s)); return s; }
    }
}
