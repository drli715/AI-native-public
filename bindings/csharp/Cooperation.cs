using System;
using System.Runtime.InteropServices;
namespace NativeAgent {
    [StructLayout(LayoutKind.Sequential)] public unsafe struct CoopConfig {public uint StructSize,MaxMessages,MaxClaims,MaxMembers;public ulong MaxTtlNs;}
    [StructLayout(LayoutKind.Sequential)] public unsafe struct CoopMessageRequest {public uint StructSize,Channel,DataSize,Reserved;public ulong MessageId,Target,TtlNs;public fixed byte Data[256];}
    [StructLayout(LayoutKind.Sequential)] public unsafe struct CoopMessage {public uint StructSize,Channel,DataSize,Reserved;public ulong Sequence,MessageId,Sender,Target,ExpiresMonotonicNs;public fixed byte Data[256];}
    [StructLayout(LayoutKind.Sequential)] public unsafe struct CoopReceiveQuery {public uint StructSize,Channel;public ulong AfterSequence;}
    [StructLayout(LayoutKind.Sequential)] public unsafe struct CoopClaimRequest {public uint StructSize,Kind;public ulong Key,RequestId,ExpectedVersion,TtlNs;}
    [StructLayout(LayoutKind.Sequential)] public unsafe struct CoopClaimQuery {public uint StructSize,Kind;public ulong Key;}
    [StructLayout(LayoutKind.Sequential)] public unsafe struct CoopClaimView {public uint StructSize,Kind,State,Reserved;public ulong Key,Owner,Version,ExpiresMonotonicNs;}
    [StructLayout(LayoutKind.Sequential)] public unsafe struct CoopChange {public uint StructSize,Kind,Operation,Reserved;public ulong Key,ExpectedVersion;}
    [StructLayout(LayoutKind.Sequential)] public unsafe struct CoopResolution {public uint StructSize,Kind;public ulong Key,ExpectedVersion,Target,TtlNs;}
    [StructLayout(LayoutKind.Sequential)] public unsafe struct CoopStats {public uint StructSize,Messages,Claims,Held;public ulong LatestSequence,ReservedBytes;}
    public static partial class NativeMethods {
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_coop_open(ulong rt,ulong host,ref CoopConfig q);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_coop_close(ulong rt,ulong host);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_coop_get_stats(ulong rt,ulong agent,ref CoopStats result);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_coop_send(ulong rt,ulong agent,ref CoopMessageRequest q,ref CoopMessage result);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_coop_receive(ulong rt,ulong agent,ref CoopReceiveQuery q,ref CoopMessage result);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_coop_claim(ulong rt,ulong agent,ref CoopClaimRequest q,ref CoopClaimView result);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_coop_inspect(ulong rt,ulong agent,ref CoopClaimQuery q,ref CoopClaimView result);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_coop_update(ulong rt,ulong agent,ref CoopChange q,ref CoopClaimView result);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_coop_resolve(ulong rt,ulong agent,ref CoopResolution q,ref CoopClaimView result);
    }
    public static class Cooperation {
        public static void Open(ulong rt,ulong h,CoopConfig q){NativeMethods.Check(NativeMethods.na_coop_open(rt,h,ref q));}
        public static void Close(ulong rt,ulong h){NativeMethods.Check(NativeMethods.na_coop_close(rt,h));}
        public static CoopStats Stats(ulong rt,ulong a){var o=new CoopStats{StructSize=32};NativeMethods.Check(NativeMethods.na_coop_get_stats(rt,a,ref o));return o;}
        public static CoopMessage Send(ulong rt,ulong a,CoopMessageRequest q){var o=new CoopMessage{StructSize=312};NativeMethods.Check(NativeMethods.na_coop_send(rt,a,ref q,ref o));return o;}
        public static CoopMessage Receive(ulong rt,ulong a,CoopReceiveQuery q){var o=new CoopMessage{StructSize=312};NativeMethods.Check(NativeMethods.na_coop_receive(rt,a,ref q,ref o));return o;}
        public static CoopClaimView Claim(ulong rt,ulong a,CoopClaimRequest q){var o=new CoopClaimView{StructSize=48};NativeMethods.Check(NativeMethods.na_coop_claim(rt,a,ref q,ref o));return o;}
        public static CoopClaimView Inspect(ulong rt,ulong a,CoopClaimQuery q){var o=new CoopClaimView{StructSize=48};NativeMethods.Check(NativeMethods.na_coop_inspect(rt,a,ref q,ref o));return o;}
        public static CoopClaimView Update(ulong rt,ulong a,CoopChange q){var o=new CoopClaimView{StructSize=48};NativeMethods.Check(NativeMethods.na_coop_update(rt,a,ref q,ref o));return o;}
        public static CoopClaimView Resolve(ulong rt,ulong a,CoopResolution q){var o=new CoopClaimView{StructSize=48};NativeMethods.Check(NativeMethods.na_coop_resolve(rt,a,ref q,ref o));return o;}
    }
}
