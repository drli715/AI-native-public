using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using NativeAgent;
static unsafe class MemoryBindingTest
{
    static void Require(bool b) { if(!b) throw new Exception("C# memory assertion"); }
    static void Text(byte* p,string value) { var b=Encoding.UTF8.GetBytes(value); for(int i=0;i<b.Length;++i) p[i]=b[i]; }
    public static void Run()
    {
        Require(Marshal.SizeOf(typeof(MemoryConfig))==528&&Marshal.SizeOf(typeof(MemoryIdentity))==24&&Marshal.SizeOf(typeof(MemoryQuery))==72);
        Require(Marshal.SizeOf(typeof(MemoryUpdate))==1112&&Marshal.SizeOf(typeof(MemoryReceipt))==32&&Marshal.SizeOf(typeof(MemoryValue))==1056&&Marshal.SizeOf(typeof(MemoryStats))==120);
        Require(Marshal.OffsetOf(typeof(MemoryUpdate),"Data").ToInt32()==88&&Marshal.OffsetOf(typeof(MemoryValue),"Data").ToInt32()==32);
        var m=AdapterBindingTest.Manifest; m.Features|=64;
        var hc=new HostConfig { StructSize=16824,Manifest=m,EntityCount=1 }; var entity=(HostEntity*)hc.Entities; entity->EntityId=101; entity->EntityGeneration=1;
        using(var runtime=new NativeAgent.Runtime(2)) {
            var life=new Lifecycle(runtime); var host=life.Attach(hc); var sc=new SessionConfig { StructSize=24,Direction=2,Permissions=1 }; var session=life.Session(host,sc);
            var ab=new AgentBinding { StructSize=24,Permissions=1,EntityId=101,EntityGeneration=1 }; var agent=life.Bind(session,ab);
            var memory=new Memory(runtime); var config=new MemoryConfig { StructSize=528 }; Text(config.Directory,Path.GetFullPath("memory-csharp-"+Guid.NewGuid().ToString("N")));
            memory.Open(host,ref config); var id=new MemoryIdentity { StructSize=24,SessionKey=100,ActorKey=200 }; memory.Bind(agent,ref id);
            var update=new MemoryUpdate { StructSize=1112,Scope=1,Tier=2,ValueSize=1024 }; Text(update.Key,"note"); update.Data[0]=42;
            var receipt=memory.Put(agent,ref update); Require(receipt.Version==1&&receipt.Sequence==1);
            var query=new MemoryQuery { StructSize=72,Scope=1 }; Text(query.Key,"note"); var value=memory.Get(agent,ref query); Require(value.Data[0]==42&&value.Durable==1&&value.Version==1);
            var rejected=new MemoryReceipt { StructSize=32 }; Require(NativeMethods.na_memory_put(runtime.Handle,agent,ref update,ref rejected)==16);
            memory.Flush(host); memory.Checkpoint(host); Require(memory.Stats(host).JournalBytes==32);
            memory.Close(host); memory.Open(host,ref config); memory.Bind(agent,ref id); value=memory.Get(agent,ref query); Require(value.Data[0]==42&&value.Durable==1); memory.Close(host); life.CloseSession(session); life.Detach(host);
        }
        Console.WriteLine("C# memory: seven layouts, eight APIs, CAS, durable restart and checkpoint passed");
    }
}
