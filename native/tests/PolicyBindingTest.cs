using System;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using NativeAgent;
static unsafe class PolicyBindingTest {
    static void Require(bool ok) { if(!ok) throw new Exception("C# policy assertion"); }
    public static void Run() {
        Require(Marshal.SizeOf(typeof(PolicyNode))==568&&Marshal.SizeOf(typeof(PolicyGraph))==18192&&Marshal.SizeOf(typeof(PolicyTickInput))==1856&&Marshal.SizeOf(typeof(PolicyState))==576);
        var hc=new HostConfig { StructSize=16824,Manifest=AdapterBindingTest.Manifest,EntityCount=1 }; hc.Manifest.Features|=64;
        *(HostEntity*)hc.Entities=new HostEntity { EntityId=101,EntityGeneration=1 };
        using(var rt=new NativeAgent.Runtime(2)) {
            var life=new Lifecycle(rt); var host=life.Attach(hc); var session=life.Session(host,new SessionConfig { StructSize=24,Direction=2,Permissions=1 });
            var agent=life.Bind(session,new AgentBinding { StructSize=24,Permissions=1,EntityId=101,EntityGeneration=1 }); ulong now; NativeMethods.Check(NativeMethods.na_monotonic_ns(out now));
            var observation=new Observation { StructSize=1840,Protocol=new ProtocolVersion { Major=1 },Identity=life.AgentInfo(agent).Identity,Sequence=1,SampledMonotonicNs=now,Permissions=1 }; life.Observe(agent,observation);
            var graph=new PolicyGraph { StructSize=18192,Version=1,NodeCount=1 }; var node=(PolicyNode*)graph.Nodes; node->Kind=5; node->TimeoutNs=30000000000; node->Key[0]=(byte)'e';
            var p=new Policy(rt); p.Load(agent,graph); var s=p.Tick(agent,observation); Require(s.Token!=0&&s.RequestKind==5&&s.State==1&&s.Visits<=64);
            var token=s.Token; Task.Run(()=>p.Resolve(agent,token,2)).Wait(); Require(p.Tick(agent,observation).State==2);
            p.Restart(agent); s=p.Tick(agent,observation); p.Interrupt(agent); s=p.Get(agent); Require(s.CancelRequested==1&&s.State==4&&NativeMethods.na_policy_load(rt.Handle,agent,ref graph)==17);
            Require(NativeMethods.na_runtime_destroy(rt.Handle)==17); p.Resolve(agent,s.Token,4); p.Clear(agent); life.CloseSession(session); life.Detach(host);
        }
        Console.WriteLine("C# policy: 4 layouts, 7 APIs, worker result, running, cancellation and teardown passed");
    }
}
