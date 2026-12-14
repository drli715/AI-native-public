using System;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using NativeAgent;
static unsafe class LifecycleBindingTest
{
    static void Require(bool value) { if(!value) throw new Exception("C# lifecycle assertion failed"); }
    static void Name(byte* destination,string value) { for(int i=0;i<64;++i) destination[i]=0; for(int i=0;i<value.Length;++i) destination[i]=(byte)value[i]; }
    public static void Run()
    {
        Require(Marshal.SizeOf(typeof(HostEntity))==16 && Marshal.SizeOf(typeof(HostConfig))==16824 && Marshal.SizeOf(typeof(HostInfo))==80 && Marshal.SizeOf(typeof(HostEvent))==64);
        Require(Marshal.SizeOf(typeof(SessionConfig))==24 && Marshal.SizeOf(typeof(AgentBinding))==24 && Marshal.SizeOf(typeof(AgentInfo))==112 && Marshal.SizeOf(typeof(Dispatch))==2056);
        Require(Marshal.OffsetOf(typeof(HostConfig),"Entities").ToInt32()==15800 && Marshal.OffsetOf(typeof(AgentInfo),"Identity").ToInt32()==56 && Marshal.OffsetOf(typeof(Dispatch),"Packet").ToInt32()==56);
        var manifest=AdapterBindingTest.Manifest; manifest.Features|=64; manifest.ObservationThread=1; ((CommandMapping*)manifest.Mappings)->Capability.ExecutionThread=1;
        var config=new HostConfig { StructSize=16824,Manifest=manifest,EntityCount=1 }; var entity=(HostEntity*)config.Entities; entity->EntityId=101; entity->EntityGeneration=1;
        using(var runtime=new NativeAgent.Runtime(4)) {
            var life=new Lifecycle(runtime); var host=life.Attach(config); var sc=new SessionConfig { StructSize=24,Direction=2,Permissions=1 }; var session=life.Session(host,sc); var binding=new AgentBinding { StructSize=24,Permissions=1,EntityId=101,EntityGeneration=1 }; var agent=life.Bind(session,binding);
            Require(life.HostInfo(host).AgentCount==1 && life.AgentInfo(agent).OwnerThread==1);
            long worldValue=41; int callbacks=0; ulong sequence=0;
            HostExchange exchange=delegate(ref Dispatch data,ref CommandReply reply) {
                ++callbacks; Require(NativeMethods.na_runtime_destroy(runtime.Handle)==17);
                reply.StructSize=1848; reply.Identity=data.Packet.Identity; reply.RequestId=data.Packet.RequestId; reply.ActionId=data.Packet.ActionId; reply.Confirmed=1; reply.State=3;
                if(data.Packet.Operation==1) {
                    reply.Sequence=++sequence; reply.ValueCount=1; ulong stamp; NativeMethods.Check(NativeMethods.na_monotonic_ns(out stamp)); reply.SampledMonotonicNs=stamp;
                    fixed(byte* values=reply.Values) { var value=(Parameter*)values; Name(value->Name,"counter"); value->Value.Kind=2; value->Value.Integer=worldValue; }
                } else {
                    fixed(byte* parameters=data.Packet.Parameters) { var amount=(Parameter*)parameters; worldValue+=amount->Value.Integer; }
                }
                data.Lease=0; // The SDK must retain its own immutable lease identity for cleanup.
                return 0;
            };
            ulong now; NativeMethods.Check(NativeMethods.na_monotonic_ns(out now));
            var request=new AdapterRequest { StructSize=1928,Operation=1,Direction=2,RequestId=1,DeadlineMonotonicNs=now+30000000000UL };
            var observed=life.Dispatch(agent,request,exchange); Require(observed.Status==0 && observed.Value.Observation.StateCount==1 && life.AgentInfo(agent).ObservationSequence==1 && worldValue==41);
            var current=life.AgentInfo(agent); request.Operation=2; request.RequestId=2;
            request.Action=new NativeAction { StructSize=1896,Protocol=new ProtocolVersion { Major=1 },Identity=current.Identity,ActionId=2,ObservationSequence=1,DeadlineMonotonicNs=request.DeadlineMonotonicNs,ValidUntilTick=ulong.MaxValue,ParameterCount=1 };
            Name(request.Action.Capability,"counter.change"); var parameter=(Parameter*)request.Action.Parameters; Name(parameter->Name,"delta"); parameter->Value.Kind=2; parameter->Value.Integer=1;
            var changed=life.Dispatch(agent,request,exchange); Require(changed.Status==0 && changed.Value.OutcomeKnown==1 && worldValue==42);
            var published=observed.Value.Observation; published.Sequence=2; NativeMethods.Check(NativeMethods.na_monotonic_ns(out now)); published.SampledMonotonicNs=now; life.Observe(agent,published);
            request.Operation=1; request.RequestId=3; var before=callbacks;
            var backgroundRequest=request;
            Require(Task.Run(()=>life.Dispatch(agent,backgroundRequest,exchange).Status).Result==13 && callbacks==before);
            life.Event(host,new HostEvent { StructSize=64,Type=2,Sequence=1,WorldGeneration=3 }); Require(life.Dispatch(agent,request,exchange).Status==14 && callbacks==before);
            life.Event(host,new HostEvent { StructSize=64,Type=3,Sequence=2,WorldGeneration=3 });
            life.Unbind(agent); var replacement=life.Bind(session,binding); Require(replacement!=agent && worldValue==42); life.CloseSession(session);
            session=life.Session(host,sc); agent=life.Bind(session,binding); var pending=new Dispatch { StructSize=2056 };
            NativeMethods.Check(NativeMethods.na_dispatch_begin(runtime.Handle,agent,ref request,ref pending));
            life.Event(host,new HostEvent { StructSize=64,Type=4,Sequence=3,WorldGeneration=4 }); Require(NativeMethods.na_dispatch_check(runtime.Handle,pending.Lease)==6);
            var unknown=new AdapterResponse { StructSize=1864 }; Require(NativeMethods.na_dispatch_abort(runtime.Handle,pending.Lease,IntPtr.Zero,ref unknown)==6 && unknown.State==7);
            Require(life.HostInfo(host).ActiveDispatches==0 && worldValue==42); life.Detach(host);
        }
        Console.WriteLine("C# lifecycle: 8 layouts, 13 APIs, state 41->42, wrong-thread/pause/world invalidation, callback-safe lease cleanup passed");
    }
}
