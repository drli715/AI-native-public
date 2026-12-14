using System;
using System.Runtime.InteropServices;
using NativeAgent;
static unsafe class PerceptionBindingTest {
    static void Require(bool ok) { if(!ok) throw new Exception("C# perception assertion"); }
    public static void Run() {
        Require(Marshal.SizeOf(typeof(PerceptionConfig))==48&&Marshal.SizeOf(typeof(PerceptionFrame))==3720&&Marshal.SizeOf(typeof(PerceptionView))==3744&&Marshal.SizeOf(typeof(PerceptionOutput))==1736&&Marshal.SizeOf(typeof(PerceptionCompletion))==1864&&Marshal.SizeOf(typeof(PerceptionStats))==120);
        var hc=new HostConfig { StructSize=16824,Manifest=AdapterBindingTest.Manifest,EntityCount=1 }; hc.Manifest.Features|=64;
        var entity=(HostEntity*)hc.Entities; *entity=new HostEntity { EntityId=101,EntityGeneration=1 };
        using(var rt=new NativeAgent.Runtime(2)) {
            var life=new Lifecycle(rt); var host=life.Attach(hc); var session=life.Session(host,new SessionConfig { StructSize=24,Direction=2,Permissions=1 });
            var agent=life.Bind(session,new AgentBinding { StructSize=24,Permissions=1,EntityId=101,EntityGeneration=1 });
            var p=new Perception(rt); p.Open(host,Perception.Defaults(true)); ulong now; NativeMethods.Check(NativeMethods.na_monotonic_ns(out now));
            var frame=new PerceptionFrame { StructSize=3720,Kind=1,Permissions=1,Sequence=1,SampledMonotonicNs=now,Observation=new Observation { StructSize=1840,Protocol=new ProtocolVersion { Major=1 },Identity=life.AgentInfo(agent).Identity,Sequence=1,SampledMonotonicNs=now,Permissions=1 } }; frame.Source[0]=(byte)'h';
            var semantic=p.Publish(agent,frame,null); frame.Kind=2; frame.Sequence=2; frame.BaseSequence=1; frame.PixelFormat=3; frame.Width=2; frame.Height=2; frame.RowStride=8; frame.ImageBytes=16;
            var pixels=new byte[16]; for(int i=0;i<16;++i) pixels[i]=(byte)i;
            var image=p.Publish(agent,frame,pixels); Array.Clear(pixels,0,16); var view=p.Acquire(agent,image); p.Release(image); p.Release(semantic);
            var read=p.Read(view.Lease,0,16); for(int i=0;i<16;++i) Require(read[i]==i);
            Require(NativeMethods.na_runtime_destroy(rt.Handle)==17);
            var output=new PerceptionOutput { StructSize=1736 }; PerceptionCompletion result;
            Require(p.Complete(view.Lease,ref output,out result)==0&&result.Observation.Sequence==1&&result.ProcessingNs>0);
            var stats=p.Stats(host); Require(stats.LiveImageBytes==0&&stats.Frames==0&&stats.Leases==0&&stats.CopyBytes==32&&stats.Completed==1);
            p.Close(host); life.CloseSession(session); life.Detach(host);
        }
        Console.WriteLine("C# perception: 6 layouts, 8 APIs, immutable pixels, lease lifetime and metrics passed");
    }
}
