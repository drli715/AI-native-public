using System;
using System.Runtime.InteropServices;
using NativeAgent;
static unsafe class ActionBindingTest {
    static void Require(bool ok) { if(!ok) throw new Exception("C# action assertion"); }
    static void Name(byte* p,string name) { for(int i=0;i<name.Length;++i) p[i]=(byte)name[i]; }
    public static void Run() {
        Require(Marshal.SizeOf(typeof(ActionInfo))==144&&Marshal.SizeOf(typeof(ActionSnapshot))==2056);
        Require(Marshal.OffsetOf(typeof(ActionInfo),"Identity").ToInt32()==56&&Marshal.OffsetOf(typeof(ActionSnapshot),"Request").ToInt32()==152);
        var hc=new HostConfig { StructSize=16824,Manifest=AdapterBindingTest.Manifest,EntityCount=1 }; hc.Manifest.Features|=64;
        var entity=(HostEntity*)hc.Entities; *entity=new HostEntity { EntityId=101,EntityGeneration=1 };
        using(var rt=new NativeAgent.Runtime(2)) {
            var life=new Lifecycle(rt); var host=life.Attach(hc); var session=life.Session(host,new SessionConfig { StructSize=24,Direction=2,Permissions=1 });
            var agent=life.Bind(session,new AgentBinding { StructSize=24,Permissions=1,EntityId=101,EntityGeneration=1 });
            ulong now; NativeMethods.Check(NativeMethods.na_monotonic_ns(out now));
            var identity=life.AgentInfo(agent).Identity; life.Observe(agent,new Observation { StructSize=1840,Protocol=new ProtocolVersion { Major=1 },Identity=identity,Sequence=1,SampledMonotonicNs=now,Permissions=1 });
            var request=new NativeAction { StructSize=1896,Protocol=new ProtocolVersion { Major=1 },Identity=identity,ActionId=1,ObservationSequence=1,DeadlineMonotonicNs=now+30000000000UL,ValidUntilTick=ulong.MaxValue,ParameterCount=1 };
            Name(request.Capability,"counter.change"); var p=(Parameter*)request.Parameters; Name(p->Name,"delta"); p->Value.Kind=2; p->Value.Integer=1;
            var actions=new Actions(rt); var action=actions.Submit(agent,request); Require(actions.Submit(agent,request)==action&&actions.Get(action).State==1);
            var snapshot=actions.Snapshot(action); var d=actions.Prepare(action,2,now+30000000000UL); ActionInfo info;
            Require(actions.Lost(d.Lease,out info)==11&&info.State==7&&info.Attempts==1); actions.Recover(action,snapshot);
            Require(actions.Get(action).Attempts==1&&actions.Get(action).State==7);
            d=actions.Prepare(action,3,now+30000000000UL);
            var reply=new CommandReply { StructSize=1848,State=3,Confirmed=1,Identity=d.Packet.Identity,RequestId=d.Packet.RequestId,ActionId=d.Packet.ActionId };
            Require(actions.Complete(d.Lease,ref reply,out info)==0&&info.State==3); actions.Cancel(action); actions.Release(action);
            Require(Marshal.SizeOf(typeof(ActionBatchRequest))==16720&&Marshal.SizeOf(typeof(ActionBatchResult))==17744);
            request.ActionId=2; var batch=new ActionBatchRequest { StructSize=16720,Count=4 }; var steps=(ActionBatchStep*)batch.Steps;
            steps[0].Operation=1; steps[0].Target=agent; steps[0].Input.Request=request; steps[1].Operation=6; steps[2].Operation=2; steps[3].Operation=9;
            ActionBatchResult batchResult; Require(actions.Batch(ref batch,out batchResult)==0&&batchResult.Completed==4);
            var items=(ActionBatchItem*)batchResult.Items; Require(items[2].Info.State==6);
            life.CloseSession(session); life.Detach(host);
        }
        Console.WriteLine("C# action: 2 layouts, 8 APIs, dedup, lost response, query, recovery and release passed");
    }
}
