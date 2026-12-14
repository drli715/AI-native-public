using System;
using System.Runtime.InteropServices;
using NativeAgent;
public static unsafe class CooperationBindingTest {
    static void Require(bool b){if(!b)throw new Exception("C# cooperation acceptance");}
    public static void Run(){
        Require(Marshal.SizeOf(typeof(CoopConfig))==24&&Marshal.SizeOf(typeof(CoopMessageRequest))==296&&Marshal.SizeOf(typeof(CoopMessage))==312);
        Require(Marshal.SizeOf(typeof(CoopReceiveQuery))==16&&Marshal.SizeOf(typeof(CoopClaimRequest))==40&&Marshal.SizeOf(typeof(CoopClaimQuery))==16&&Marshal.SizeOf(typeof(CoopClaimView))==48&&Marshal.SizeOf(typeof(CoopChange))==32&&Marshal.SizeOf(typeof(CoopResolution))==40&&Marshal.SizeOf(typeof(CoopStats))==32);
        var m=AdapterBindingTest.Manifest;m.Features|=64;m.GrantedPermissions=15;
        var h=new HostConfig{StructSize=16824,Manifest=m,EntityCount=2};var entities=(HostEntity*)h.Entities;entities[0]=new HostEntity{EntityId=101,EntityGeneration=1};entities[1]=new HostEntity{EntityId=102,EntityGeneration=2};
        using(var rt=new NativeAgent.Runtime(4)){
            var life=new Lifecycle(rt);var host=life.Attach(h);var s=life.Session(host,new SessionConfig{StructSize=24,Direction=2,Permissions=15,TeamId=7});
            var a=life.Bind(s,new AgentBinding{StructSize=24,Permissions=15,EntityId=101,EntityGeneration=1});var b=life.Bind(s,new AgentBinding{StructSize=24,Permissions=15,EntityId=102,EntityGeneration=2});
            Cooperation.Open(rt.Handle,host,new CoopConfig{StructSize=24,MaxMessages=4,MaxClaims=4,MaxMembers=4,MaxTtlNs=1000000000});
            var q=new CoopMessageRequest{StructSize=296,Channel=1,MessageId=1,Target=b,TtlNs=1000000000,DataSize=1};q.Data[0]=42;var sent=Cooperation.Send(rt.Handle,a,q);var received=Cooperation.Receive(rt.Handle,b,new CoopReceiveQuery{StructSize=16,Channel=1});Require(sent.Sequence==received.Sequence&&received.Data[0]==42);
            var claim=Cooperation.Claim(rt.Handle,a,new CoopClaimRequest{StructSize=40,Kind=1,Key=1,RequestId=1,TtlNs=1000000000});Require(Cooperation.Inspect(rt.Handle,b,new CoopClaimQuery{StructSize=16,Kind=1,Key=1}).Owner==a);
            var transferred=Cooperation.Resolve(rt.Handle,a,new CoopResolution{StructSize=40,Kind=1,Key=1,ExpectedVersion=claim.Version,Target=b,TtlNs=1000000000});
            var done=Cooperation.Update(rt.Handle,b,new CoopChange{StructSize=32,Kind=1,Operation=2,Key=1,ExpectedVersion=transferred.Version});Require(done.State==2&&Cooperation.Stats(rt.Handle,a).Claims==1);
            Cooperation.Close(rt.Handle,host);
        }
        Console.WriteLine("C# cooperation: 9 positive operations, messages, claims, resolver and terminal task passed");
    }
}
