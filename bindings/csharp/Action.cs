using System;
using System.Runtime.InteropServices;
namespace NativeAgent {
    [StructLayout(LayoutKind.Sequential)] public struct ActionInfo {
        public uint StructSize,State,Permissions,ValidityStatus,Attempts,ActiveDispatches,CancelRequested,ReconciliationRequired;
        public ulong Action,Host,Agent; public Identity Identity;
        public ulong ActionId,EntityId,EntityGeneration,ReceiptSequence;
        public uint Idempotent,SupportsQuery,SupportsCancel,Reserved;
    }
    [StructLayout(LayoutKind.Sequential)] public struct ActionSnapshot {
        public uint StructSize,Version; public ActionInfo Info; public NativeAction Request; public ulong Checksum;
    }
    [StructLayout(LayoutKind.Explicit,Size=2056)] public struct ActionBatchInput { [FieldOffset(0)] public NativeAction Request; [FieldOffset(0)] public CommandReply Reply; [FieldOffset(0)] public ActionSnapshot Snapshot; }
    [StructLayout(LayoutKind.Explicit,Size=2056)] public struct ActionBatchOutput { [FieldOffset(0)] public Dispatch Dispatch; [FieldOffset(0)] public ActionSnapshot Snapshot; }
    [StructLayout(LayoutKind.Sequential)] public struct ActionBatchStep { public uint Operation,Flags; public ulong Target; public uint AdapterOperation,Reserved; public ulong DeadlineMonotonicNs; public ActionBatchInput Input; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct ActionBatchRequest { public uint StructSize,Count,Reserved0,Reserved1; public fixed byte Steps[8*2088]; }
    [StructLayout(LayoutKind.Sequential)] public struct ActionBatchItem { public uint Status,Operation; public ulong Action; public ActionInfo Info; public ActionBatchOutput Output; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct ActionBatchResult { public uint StructSize,Completed,Reserved0,Reserved1; public fixed byte Items[8*2216]; }
    public static partial class NativeMethods {
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_action_batch(ulong runtime,ref ActionBatchRequest request,ref ActionBatchResult result);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_action_submit(ulong runtime,ulong agent,ref NativeAction request,out ulong action);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_action_get(ulong runtime,ulong action,ref ActionInfo info);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_action_prepare(ulong runtime,ulong action,uint operation,ulong deadline,ref Dispatch data);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_action_complete(ulong runtime,ulong lease,ref CommandReply reply,ref ActionInfo info);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl,EntryPoint="na_action_complete")] public static extern uint na_action_abort(ulong runtime,ulong lease,IntPtr noReply,ref ActionInfo info);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_action_cancel(ulong runtime,ulong action);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_action_export(ulong runtime,ulong action,ref ActionSnapshot snapshot);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_action_recover(ulong runtime,ulong action,ref ActionSnapshot snapshot);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_action_release(ulong runtime,ulong action);
    }
    public sealed class Actions {
        readonly Runtime runtime;
        public Actions(Runtime owner) { runtime=owner; }
        public ulong Submit(ulong agent,NativeAction request) { ulong action; NativeMethods.Check(NativeMethods.na_action_submit(runtime.Handle,agent,ref request,out action)); return action; }
        public ActionInfo Get(ulong action) { var info=new ActionInfo { StructSize=(uint)Marshal.SizeOf(typeof(ActionInfo)) }; NativeMethods.Check(NativeMethods.na_action_get(runtime.Handle,action,ref info)); return info; }
        public Dispatch Prepare(ulong action,uint operation,ulong deadline) { var d=new Dispatch { StructSize=2056 }; NativeMethods.Check(NativeMethods.na_action_prepare(runtime.Handle,action,operation,deadline,ref d)); return d; }
        public uint Complete(ulong lease,ref CommandReply reply,out ActionInfo info) { info=new ActionInfo { StructSize=(uint)Marshal.SizeOf(typeof(ActionInfo)) }; return NativeMethods.na_action_complete(runtime.Handle,lease,ref reply,ref info); }
        public uint Lost(ulong lease,out ActionInfo info) { info=new ActionInfo { StructSize=(uint)Marshal.SizeOf(typeof(ActionInfo)) }; return NativeMethods.na_action_abort(runtime.Handle,lease,IntPtr.Zero,ref info); }
        public void Cancel(ulong action) { NativeMethods.Check(NativeMethods.na_action_cancel(runtime.Handle,action)); }
        public ActionSnapshot Snapshot(ulong action) { var s=new ActionSnapshot { StructSize=(uint)Marshal.SizeOf(typeof(ActionSnapshot)) }; NativeMethods.Check(NativeMethods.na_action_export(runtime.Handle,action,ref s)); return s; }
        public void Recover(ulong action,ActionSnapshot snapshot) { NativeMethods.Check(NativeMethods.na_action_recover(runtime.Handle,action,ref snapshot)); }
        public uint Batch(ref ActionBatchRequest request,out ActionBatchResult result) { result=new ActionBatchResult { StructSize=17744 }; return NativeMethods.na_action_batch(runtime.Handle,ref request,ref result); }
        public void Release(ulong action) { NativeMethods.Check(NativeMethods.na_action_release(runtime.Handle,action)); }
    }
}

