using System;
using System.Runtime.InteropServices;
using NativeAgent;
public static unsafe class DebugBindingTest {
 static void Require(bool b){if(!b)throw new Exception("C# debug acceptance");}
 public static void Run(){
  Require(Marshal.SizeOf(typeof(DebugConfig))==16&&Marshal.SizeOf(typeof(TraceEvent))==176&&Marshal.SizeOf(typeof(TracePage))==5672&&Marshal.SizeOf(typeof(TraceStats))==1168&&Marshal.SizeOf(typeof(DebugAgentState))==272);
  var hc=new HostConfig{StructSize=16824,Manifest=AdapterBindingTest.Manifest,EntityCount=1};hc.Manifest.Features|=64;*((HostEntity*)hc.Entities)=new HostEntity{EntityId=101,EntityGeneration=1};
  using(var rt=new NativeAgent.Runtime(2)){
   var life=new Lifecycle(rt);var host=life.Attach(hc);var session=life.Session(host,new SessionConfig{StructSize=24,Direction=2,Permissions=1});var agent=life.Bind(session,new AgentBinding{StructSize=24,Permissions=1,EntityId=101,EntityGeneration=1});
   using(var debug=new NativeAgent.Debug(rt.Handle,8)){
    debug.Goal(agent,1701);Require(debug.List(host,0)==agent&&debug.Agent(agent).GoalId==1701);
    ulong now;NativeMethods.Check(NativeMethods.na_monotonic_ns(out now));life.Observe(agent,new Observation{StructSize=1840,Protocol=new ProtocolVersion{Major=1},Identity=life.AgentInfo(agent).Identity,Sequence=1,SampledMonotonicNs=now,Permissions=1});
    Require(debug.Stats().Recorded==1&&debug.Read().Count==1&&debug.Read().Events[0].Agent==agent);
    Require(NativeMethods.na_trace_model_sample(rt.Handle,agent,0,0)==3);
   }
  }
 }
}
