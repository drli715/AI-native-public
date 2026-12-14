using System;
using System.Runtime.InteropServices;
namespace NativeAgent
{
    [StructLayout(LayoutKind.Sequential)] public unsafe struct MemoryConfig { public uint StructSize,Flags,MaxEntries,Reserved; public fixed byte Directory[512]; }
    [StructLayout(LayoutKind.Sequential)] public struct MemoryIdentity { public uint StructSize,Reserved; public ulong SessionKey,ActorKey; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct MemoryQuery { public uint StructSize,Scope; public fixed byte Key[64]; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct MemoryUpdate { public uint StructSize,Scope,Tier,ValueSize; public ulong ExpectedVersion; public fixed byte Key[64]; public fixed byte Data[1024]; }
    [StructLayout(LayoutKind.Sequential)] public struct MemoryReceipt { public uint StructSize,Reserved; public ulong Version,Sequence,LockWaitNs; }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct MemoryValue { public uint StructSize,Tier,ValueSize,Durable; public ulong Version,Sequence; public fixed byte Data[1024]; }
    [StructLayout(LayoutKind.Sequential)] public struct MemoryStats { public uint StructSize,Health; public ulong Accepted,DurableSequence,LastSequence,OrdinaryPending,CriticalPending,OrdinaryPeak,CriticalPeak,Rejected,JournalBytes,CheckpointBytes,Entries,OldestPendingNs,MaxPersistNs,Flushes; }
    public static partial class NativeMethods
    {
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_memory_open(ulong runtime,ulong host,ref MemoryConfig config);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_memory_close(ulong runtime,ulong host);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_memory_bind(ulong runtime,ulong agent,ref MemoryIdentity identity);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_memory_put(ulong runtime,ulong agent,ref MemoryUpdate update,ref MemoryReceipt receipt);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_memory_get(ulong runtime,ulong agent,ref MemoryQuery query,ref MemoryValue value);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_memory_stats(ulong runtime,ulong host,ref MemoryStats stats);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_memory_flush(ulong runtime,ulong host);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_memory_checkpoint(ulong runtime,ulong host);
    }
    public sealed class Memory
    {
        readonly Runtime runtime;
        public Memory(Runtime value) { runtime=value; }
        public void Open(ulong host,ref MemoryConfig config) { NativeMethods.Check(NativeMethods.na_memory_open(runtime.Handle,host,ref config)); }
        public void Close(ulong host) { NativeMethods.Check(NativeMethods.na_memory_close(runtime.Handle,host)); }
        public void Bind(ulong agent,ref MemoryIdentity id) { NativeMethods.Check(NativeMethods.na_memory_bind(runtime.Handle,agent,ref id)); }
        public MemoryReceipt Put(ulong agent,ref MemoryUpdate update) { var r=new MemoryReceipt { StructSize=32 }; NativeMethods.Check(NativeMethods.na_memory_put(runtime.Handle,agent,ref update,ref r)); return r; }
        public MemoryValue Get(ulong agent,ref MemoryQuery query) { var v=new MemoryValue { StructSize=1056 }; NativeMethods.Check(NativeMethods.na_memory_get(runtime.Handle,agent,ref query,ref v)); return v; }
        public MemoryStats Stats(ulong host) { var s=new MemoryStats { StructSize=120 }; NativeMethods.Check(NativeMethods.na_memory_stats(runtime.Handle,host,ref s)); return s; }
        public void Flush(ulong host) { NativeMethods.Check(NativeMethods.na_memory_flush(runtime.Handle,host)); }
        public void Checkpoint(ulong host) { NativeMethods.Check(NativeMethods.na_memory_checkpoint(runtime.Handle,host)); }
    }
}
