using System;
using System.IO;
using System.Runtime.InteropServices;
using NativeAgent;
public static unsafe class RecoveryBindingTest {
 static void Require(bool b){if(!b)throw new Exception("C# recovery acceptance");}
 static void Name(byte* p,string s){for(int i=0;i<s.Length;++i)p[i]=(byte)s[i];}
 public static void Run(){
  Require(Marshal.SizeOf(typeof(RecoveryConfig))==552&&Marshal.SizeOf(typeof(RecoveryInfo))==88&&Marshal.SizeOf(typeof(RecoveryCharge))==48&&Marshal.SizeOf(typeof(RecoveryAgent))==40);
  var path=Path.GetFullPath("csharp-recovery-"+Guid.NewGuid().ToString("N"));var q=new RecoveryConfig{StructSize=552,JournalBytesMax=4194304,ActionLimit=4,ModelRequestLimit=3,CostLimitMicroCny=1000};Name(q.Directory,path);
  var hc=new HostConfig{StructSize=16824,Manifest=AdapterBindingTest.Manifest,EntityCount=1};hc.Manifest.Features|=64;*((HostEntity*)hc.Entities)=new HostEntity{EntityId=101,EntityGeneration=1};ulong saved=0;
  using(var rt=new NativeAgent.Runtime(2)){
   var life=new Lifecycle(rt);var h=life.Attach(hc);var s=life.Session(h,new SessionConfig{StructSize=24,Direction=2,Permissions=1});saved=life.Bind(s,new AgentBinding{StructSize=24,Permissions=1,EntityId=101,EntityGeneration=1});ulong now;NativeMethods.Check(NativeMethods.na_monotonic_ns(out now));var identity=life.AgentInfo(saved).Identity;life.Observe(saved,new Observation{StructSize=1840,Protocol=new ProtocolVersion{Major=1},Identity=identity,Sequence=1,SampledMonotonicNs=now,Permissions=1});
   var request=new NativeAction{StructSize=1896,Protocol=new ProtocolVersion{Major=1},Identity=identity,ActionId=1,ObservationSequence=1,DeadlineMonotonicNs=now+30000000000UL,ValidUntilTick=ulong.MaxValue,ParameterCount=1};Name(request.Capability,"counter.change");var p=(Parameter*)request.Parameters;Name(p->Name,"delta");p->Value.Kind=2;p->Value.Integer=1;var actions=new Actions(rt);var a=actions.Submit(saved,request);
   using(var recovery=new Recovery(rt.Handle,h,q)){Require(recovery.Commit(0).Generation==1);var info=recovery.Charge(new RecoveryCharge{StructSize=48,RequestId=1,ExpectedGeneration=1,ModelRequests=2,CostMicroCny=900});Require(info.CostUsedMicroCny==900);var d=recovery.Prepare(a,2,now+30000000000UL);var reply=new CommandReply{StructSize=1848,State=3,Confirmed=1,Identity=d.Packet.Identity,RequestId=d.Packet.RequestId,ActionId=d.Packet.ActionId};Require(recovery.Complete(d.Lease,reply).State==3);recovery.Checkpoint();}
  }
  using(var rt=new NativeAgent.Runtime(2)){
   var life=new Lifecycle(rt);var h=life.Attach(hc);using(var recovery=new Recovery(rt.Handle,h,q)){Require(recovery.Restore()==0);var info=recovery.Info();Require(info.Agents==1&&info.Actions==1&&info.ActionUsed==1&&info.ModelRequestsUsed==2&&info.CostUsedMicroCny==900);var m=recovery.Agent(0);Require(m.SavedAgent==saved&&m.Agent!=saved);Require(new Actions(rt).Get(recovery.Action(0)).State==3);}
  }
  Console.WriteLine("C# recovery: 11 positive operations, durable budgets, stable identities and confirmed action restore passed");
 }
}
