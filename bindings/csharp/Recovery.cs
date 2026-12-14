using System;
using System.Runtime.InteropServices;
namespace NativeAgent {
    [StructLayout(LayoutKind.Sequential)] public unsafe struct RecoveryConfig { public uint StructSize,JournalBytesMax,Reserved0,Reserved1;public ulong ActionLimit,ModelRequestLimit,CostLimitMicroCny;public fixed byte Directory[512]; }
    [StructLayout(LayoutKind.Sequential)] public struct RecoveryInfo {public uint StructSize,Restored,Agents,Actions;public ulong Generation,ActionUsed,ModelRequestsUsed,CostUsedMicroCny,ActionLimit,ModelRequestLimit,CostLimitMicroCny,RestoreCount;public uint DroppedMessages,ReleasedClaims;}
    [StructLayout(LayoutKind.Sequential)] public struct RecoveryCharge {public uint StructSize,Reserved;public ulong RequestId,ExpectedGeneration,Actions,ModelRequests,CostMicroCny;}
    [StructLayout(LayoutKind.Sequential)] public struct RecoveryAgent {public uint StructSize,Reserved;public ulong SavedAgent,Agent,SavedSession,Session;}
    public static partial class NativeMethods {
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_recovery_open(ulong rt,ulong host,ref RecoveryConfig q);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_recovery_commit(ulong rt,ulong host,ulong weights,ulong generation,ref RecoveryInfo info);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_recovery_restore(ulong rt,ulong host,out ulong weights,ref RecoveryInfo info);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_recovery_charge_budget(ulong rt,ulong host,ref RecoveryCharge q,ref RecoveryInfo info);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_recovery_prepare(ulong rt,ulong host,ulong action,uint operation,ulong deadline,ref Dispatch d);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_recovery_complete(ulong rt,ulong host,ulong lease,ref CommandReply reply,ref ActionInfo info);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_recovery_checkpoint(ulong rt,ulong host);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_recovery_get_info(ulong rt,ulong host,ref RecoveryInfo info);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_recovery_get_agent(ulong rt,ulong host,uint index,ref RecoveryAgent info);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_recovery_get_action(ulong rt,ulong host,uint index,out ulong action);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)]public static extern uint na_recovery_close(ulong rt,ulong host);
    }
    public sealed class Recovery:IDisposable {
        readonly ulong rt,host;bool opened;
        public Recovery(ulong runtime,ulong h,RecoveryConfig q){rt=runtime;host=h;NativeMethods.Check(NativeMethods.na_recovery_open(rt,host,ref q));opened=true;}
        public RecoveryInfo Info(){var o=new RecoveryInfo{StructSize=88};NativeMethods.Check(NativeMethods.na_recovery_get_info(rt,host,ref o));return o;}
        public RecoveryInfo Commit(ulong weights){var o=Info();NativeMethods.Check(NativeMethods.na_recovery_commit(rt,host,weights,o.Generation,ref o));return o;}
        public ulong Restore(){var o=new RecoveryInfo{StructSize=88};ulong w;NativeMethods.Check(NativeMethods.na_recovery_restore(rt,host,out w,ref o));return w;}
        public RecoveryInfo Charge(RecoveryCharge q){var o=new RecoveryInfo{StructSize=88};NativeMethods.Check(NativeMethods.na_recovery_charge_budget(rt,host,ref q,ref o));return o;}
        public Dispatch Prepare(ulong a,uint op,ulong deadline){var d=new Dispatch{StructSize=2056};NativeMethods.Check(NativeMethods.na_recovery_prepare(rt,host,a,op,deadline,ref d));return d;}
        public ActionInfo Complete(ulong lease,CommandReply reply){var o=new ActionInfo{StructSize=144};NativeMethods.Check(NativeMethods.na_recovery_complete(rt,host,lease,ref reply,ref o));return o;}
        public RecoveryAgent Agent(uint index){var o=new RecoveryAgent{StructSize=40};NativeMethods.Check(NativeMethods.na_recovery_get_agent(rt,host,index,ref o));return o;}
        public ulong Action(uint index){ulong a;NativeMethods.Check(NativeMethods.na_recovery_get_action(rt,host,index,out a));return a;}
        public void Checkpoint(){NativeMethods.Check(NativeMethods.na_recovery_checkpoint(rt,host));}
        public void Dispose(){if(opened){NativeMethods.Check(NativeMethods.na_recovery_close(rt,host));opened=false;}}
    }
}
