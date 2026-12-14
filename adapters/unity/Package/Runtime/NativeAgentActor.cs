using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Threading;
using UnityEngine;
using V3 = UnityEngine.Vector3;

namespace NativeAgent.Unity
{
    public interface INativeAgentInteractable { bool Interact(GameObject actor); }

    [DisallowMultipleComponent]
    public sealed unsafe class NativeAgentActor : MonoBehaviour
    {
        public bool AutoConnect = true;
        public float Speed = 3;
        [Range(0,1000)] public int InferenceLatencyMs;
        public MonoBehaviour InteractionTarget;
        public ulong RuntimeHandle { get; private set; }
        public ulong AgentHandle { get; private set; }
        public ulong HostHandle { get; private set; }
        public ulong Epoch { get; private set; }
        public uint LastStatus { get; private set; }
        public uint ActionState { get; private set; }
        public bool Moving { get; private set; }
        public bool Connected { get { return RuntimeHandle!=0; } }
        public int RejectedInference { get; private set; }
        public int AppliedInference { get; private set; }
        public double LastPrediction { get; private set; }
        public ulong Entity { get; private set; }
        public BoundedInference Inference { get; private set; }
        public NativeAction LastRequest { get; private set; }
        public Identity Identity { get { Guard(); return observation.Identity; } }
        ulong session, action, frame, simulation, eventSequence, observationSequence, nextAction, policyToken;
        int ownerThread;
        bool paused, manualPaused, policyActive;
        V3 destination;
        Observation observation;
        NativeAgent.Debug debug;
        static long serial;
        static readonly HashSet<NativeAgentActor> live = new HashSet<NativeAgentActor>();
        public static int LiveRuntimes { get { return live.Count; } }
        internal static void Text(byte* buffer, string value)
        {
            if(value.Length>=64) throw new ArgumentOutOfRangeException("value");
            for(var i=0;i<64;++i) buffer[i]=i<value.Length ? (byte)value[i] : (byte)0;
        }
        static uint Size(Type t) { return (uint)Marshal.SizeOf(t); }
        static ulong Now() { ulong now; NativeMethods.Check(NativeMethods.na_monotonic_ns(out now)); return now; }
        void Guard()
        {
            if(Thread.CurrentThread.ManagedThreadId!=ownerThread) throw new InvalidOperationException("Unity owner thread required");
            if(!Connected) throw new ObjectDisposedException("NativeAgentActor");
        }
        void Check(uint value) { LastStatus=value; NativeMethods.Check(value); }
        void Start() { if(AutoConnect) Connect(); }
        public void Connect()
        {
            if(ownerThread!=0 && Thread.CurrentThread.ManagedThreadId!=ownerThread) throw new InvalidOperationException("Unity owner thread required");
            if(Connected) return;
            ownerThread=Thread.CurrentThread.ManagedThreadId;
            var config=new RuntimeConfig { StructSize=16,AbiMajor=1,AbiMinor=15,MaxAgents=1 };
            ulong handle; Check(NativeMethods.na_runtime_create(ref config,out handle)); RuntimeHandle=handle; live.Add(this);
            try {
                Epoch=(ulong)Interlocked.Increment(ref serial); Entity=(ulong)(uint)GetInstanceID()+1;
                var host=new HostConfig { StructSize=Size(typeof(HostConfig)),EntityCount=1 };
                var m=new AdapterManifest { StructSize=Size(typeof(AdapterManifest)),SchemaMajor=1,Directions=2,Features=111,GrantedPermissions=1,TransportKind=1,ObservationThread=1,
                    HostId=Entity,InstanceId=Epoch,WorldGeneration=Epoch,MaxObservationAgeNs=1000000000,CoordinateScale=1,ObservationCount=1 };
                Text(m.AdapterId,"unity.actor.v1"); Text(m.GameBuild,"NativeAgentUnity-0.19.0"); Text(m.HostProtocol,"unity-cabi-1"); Text(m.ObserveCommand,"actor.observe"); Text(m.CoordinateFrame,"unity.left.xyz.m");
                var obs=(ObservationMapping*)m.Observations; Text(obs->Source,"actor.position"); Text(obs->Target,"position"); obs->Kind=5; obs->Permissions=1; obs->Required=1;
                for(int i=0;i<2;++i) {
                    var map=new CommandMapping { Directions=2,Capability=new Capability { StructSize=920,RequiredPermissions=1,ExecutionThread=1,Idempotency=1,SupportsQuery=1 } };
                    var name=i==0 ? "actor.move" : "actor.interact";
                    Text(map.Capability.Name,name); Text(map.ExecuteCommand,name); Text(map.QueryCommand,"actor.query"); Text(map.CancelCommand,"actor.cancel");
                    if(i==0) { map.Capability.ParameterCount=1; var spec=(ParameterSpec*)map.Capability.Parameters; Text(spec->Name,"destination"); spec->Kind=5; spec->Required=1; spec->RealMin=-100000; spec->RealMax=100000; Text(map.ArgumentNames,"destination"); }
                    Check(NativeMethods.na_adapter_add_mapping(ref m,ref map));
                    var requirement=(DirectionRequirement*)m.Requirements+i; Text(requirement->Capability,name); requirement->Directions=2; ++m.RequirementCount;
                }
                var report=new AdapterReport { StructSize=Size(typeof(AdapterReport)) }; Check(NativeMethods.na_adapter_preflight(ref m,2,ref report));
                host.Manifest=m; var entity=(HostEntity*)host.Entities; entity->EntityId=Entity; entity->EntityGeneration=Epoch;
                Check(NativeMethods.na_host_attach(RuntimeHandle,ref host,out handle)); HostHandle=handle;
                var sc=new SessionConfig { StructSize=24,Direction=2,Permissions=1,TeamId=1 }; Check(NativeMethods.na_session_create(RuntimeHandle,HostHandle,ref sc,out session));
                var binding=new AgentBinding { StructSize=24,Permissions=1,EntityId=Entity,EntityGeneration=Epoch }; Check(NativeMethods.na_agent_bind(RuntimeHandle,session,ref binding,out handle)); AgentHandle=handle;
                frame=simulation=eventSequence=observationSequence=nextAction=policyToken=0; paused=manualPaused=policyActive=Moving=false; action=0;
                Inference=new BoundedInference(2,-1,0.5,1,8,InferenceLatencyMs);
                debug=new NativeAgent.Debug(RuntimeHandle,1024);
                Observe();
            } catch { Disconnect(); throw; }
        }
        void Event(uint kind)
        {
            var e=new HostEvent { StructSize=64,Type=kind,Sequence=++eventSequence,WorldGeneration=Epoch };
            if(kind==1) { e.HostTick=frame; e.SimulationNs=simulation; }
            if(kind==5 || kind==6) { e.EntityId=Entity; e.EntityGeneration=Epoch; }
            Check(NativeMethods.na_host_event(RuntimeHandle,HostHandle,ref e));
        }
        void Observe()
        {
            var info=new AgentInfo { StructSize=112 }; Check(NativeMethods.na_agent_get_info(RuntimeHandle,AgentHandle,ref info));
            var o=new Observation { StructSize=Size(typeof(Observation)),Protocol=new ProtocolVersion { Major=1 },Identity=info.Identity,Sequence=++observationSequence,HostTick=frame,SimulationNs=simulation,SampledMonotonicNs=Now(),Permissions=1,StateCount=1 };
            var p=(Parameter*)o.State; Text(p->Name,"position"); p->Value.Kind=5; var pos=transform.position; p->Value.Vector=new NativeAgent.Vector3 { X=pos.x,Y=pos.y,Z=pos.z };
            Check(NativeMethods.na_agent_observe(RuntimeHandle,AgentHandle,ref o)); observation=o;
        }
        void Submit(string capability, V3 target, bool move)
        {
            Guard();
            if(paused || Time.timeScale==0) throw new NativeStatusException(14);
            if(Moving) throw new NativeStatusException(17);
            if(!Finite(target) || float.IsNaN(Speed) || float.IsInfinity(Speed) || Speed<=0) throw new ArgumentOutOfRangeException();
            Observe();
            if(action!=0) { Check(NativeMethods.na_action_release(RuntimeHandle,action)); action=0; }
            var request=new NativeAction { StructSize=1896,Protocol=new ProtocolVersion { Major=1 },Identity=observation.Identity,ActionId=++nextAction,ObservationSequence=observation.Sequence,DeadlineMonotonicNs=Now()+30000000000UL,ValidUntilTick=ulong.MaxValue };
            Text(request.Capability,capability);
            if(move) { request.ParameterCount=1; var p=(Parameter*)request.Parameters; Text(p->Name,"destination"); p->Value.Kind=5; p->Value.Vector=new NativeAgent.Vector3 { X=target.x,Y=target.y,Z=target.z }; }
            Check(NativeMethods.na_action_submit(RuntimeHandle,AgentHandle,ref request,out action)); LastRequest=request;
            var d=Prepare(2); uint state=4;
            if(move) { destination=target; Moving=true; state=2; }
            else if(InteractionTarget!=null && InteractionTarget is INativeAgentInteractable) {
                try { state=((INativeAgentInteractable)InteractionTarget).Interact(gameObject) ? 3u : 4u; }
                catch { state=4; }
            }
            Complete(d,state);
        }
        static bool Finite(V3 v) { return !(float.IsNaN(v.x)||float.IsNaN(v.y)||float.IsNaN(v.z)||float.IsInfinity(v.x)||float.IsInfinity(v.y)||float.IsInfinity(v.z)); }
        Dispatch Prepare(uint operation)
        {
            var d=new Dispatch { StructSize=2056 }; Check(NativeMethods.na_action_prepare(RuntimeHandle,action,operation,Now()+1000000000UL,ref d)); return d;
        }
        void Complete(Dispatch dispatch,uint state)
        {
            var reply=new CommandReply { StructSize=1848,Identity=dispatch.Packet.Identity,RequestId=dispatch.Packet.RequestId,ActionId=dispatch.Packet.ActionId,Confirmed=1,State=state };
            var info=new ActionInfo { StructSize=Size(typeof(ActionInfo)) }; Check(NativeMethods.na_action_complete(RuntimeHandle,dispatch.Lease,ref reply,ref info)); ActionState=info.State;
        }
        public void MoveTo(V3 target) { Submit("actor.move",target,true); }
        public void Interact() { Submit("actor.interact",V3.zero,false); }
        public bool RepeatLast()
        {
            Guard(); var request=LastRequest; ulong repeated; Check(NativeMethods.na_action_submit(RuntimeHandle,AgentHandle,ref request,out repeated)); return repeated==action;
        }
        public void Interrupt()
        {
            Guard();
            if(Moving) { Moving=false; Check(NativeMethods.na_action_cancel(RuntimeHandle,action)); Complete(Prepare(4),6); }
            if(policyActive) {
                Check(NativeMethods.na_policy_interrupt(RuntimeHandle,AgentHandle));
                if(policyToken!=0) Check(NativeMethods.na_policy_resolve(RuntimeHandle,AgentHandle,policyToken,4));
                Check(NativeMethods.na_policy_clear(RuntimeHandle,AgentHandle)); policyToken=0; policyActive=false;
            }
        }
        public void SetPaused(bool value) { Guard(); manualPaused=value; UpdatePause(); }
        void UpdatePause()
        {
            var value=manualPaused || Time.timeScale==0;
            if(value==paused) return;
            if(value) Interrupt(); Event(value ? 2u : 3u); paused=value;
        }
        public void StartLocalMove(V3 target)
        {
            Guard(); Interrupt(); if(!Finite(target)) throw new ArgumentOutOfRangeException("target");
            var graph=new PolicyGraph { StructSize=Size(typeof(PolicyGraph)),Version=1,NodeCount=1 };
            var n=(PolicyNode*)graph.Nodes; n->Kind=4; n->TimeoutNs=30000000000UL; Text(n->Key,"actor.move"); n->ParameterCount=1;
            var p=(Parameter*)n->Parameters; Text(p->Name,"destination"); p->Value.Kind=5; p->Value.Vector=new NativeAgent.Vector3 { X=target.x,Y=target.y,Z=target.z };
            Check(NativeMethods.na_policy_load(RuntimeHandle,AgentHandle,ref graph)); policyActive=true;
        }
        void PolicyTick()
        {
            if(!policyActive) return;
            var input=new PolicyTickInput { StructSize=Size(typeof(PolicyTickInput)),MaxVisits=32,BudgetNs=1000000,Observation=observation };
            var state=new PolicyState { StructSize=Size(typeof(PolicyState)) }; Check(NativeMethods.na_policy_tick(RuntimeHandle,AgentHandle,ref input,ref state));
            if(state.CancelRequested!=0) { Interrupt(); return; }
            if(state.State!=1) { Check(NativeMethods.na_policy_clear(RuntimeHandle,AgentHandle)); policyActive=false; return; }
            if(state.Token!=0 && policyToken!=state.Token) {
                if(state.RequestKind!=4 || state.ParameterCount!=1) throw new InvalidOperationException("unsupported policy request");
                policyToken=state.Token; var p=(Parameter*)state.Parameters; var v=p->Value.Vector; MoveTo(new V3((float)v.X,(float)v.Y,(float)v.Z));
            }
        }
        public bool QueueInference(ulong request)
        {
            Guard(); var pos=transform.position;
            return Inference.TrySubmit(new InferenceInput { Epoch=Epoch,Entity=Entity,Observation=observation.Sequence,Request=request,X=pos.x,Y=pos.y,Z=pos.z });
        }
        public bool ApplyInference(InferenceOutput value)
        {
            Guard();
            if(value.Input.Epoch!=Epoch || value.Input.Entity!=Entity || value.Input.Observation==0 || value.Input.Observation>observation.Sequence || observation.Sequence-value.Input.Observation>120 || double.IsNaN(value.Prediction) || double.IsInfinity(value.Prediction)) { ++RejectedInference; return false; }
            LastPrediction=value.Prediction; ++AppliedInference; return true;
        }
        public TracePage ReadTrace(ulong after=0) { Guard(); return debug.Read(after); }
        void Update()
        {
            if(!Connected) return;
            try {
                Guard(); UpdatePause(); if(paused) return;
                ++frame; simulation+=(ulong)(Math.Max(0,Time.deltaTime)*1000000000); Event(1);
                InferenceOutput inferred; while(Inference.TryTake(out inferred)) ApplyInference(inferred);
                Observe();
                if(Moving) {
                    var info=new ActionInfo { StructSize=Size(typeof(ActionInfo)) }; Check(NativeMethods.na_action_get(RuntimeHandle,action,ref info));
                    if(info.ValidityStatus!=0 || Now()>=LastRequest.DeadlineMonotonicNs) { Interrupt(); return; }
                    transform.position=V3.MoveTowards(transform.position,destination,Speed*Time.deltaTime);
                    if(V3.Distance(transform.position,destination)<0.001f) {
                        Moving=false; Complete(Prepare(3),3);
                        if(policyToken!=0) { Check(NativeMethods.na_policy_resolve(RuntimeHandle,AgentHandle,policyToken,2)); policyToken=0; }
                    }
                }
                PolicyTick();
            } catch(Exception e) { UnityEngine.Debug.LogException(e); Disconnect(); }
        }
        public void Disconnect()
        {
            if(!Connected) return; Guard();
            if(Inference!=null) { Inference.Dispose(); Inference=null; }
            if(debug!=null) { debug.Dispose(); debug=null; }
            if(AgentHandle!=0) {
                Interrupt(); if(action!=0) { Check(NativeMethods.na_action_release(RuntimeHandle,action)); action=0; }
                var cleared=NativeMethods.na_policy_clear(RuntimeHandle,AgentHandle); if(cleared!=20) Check(cleared);
                Check(NativeMethods.na_agent_unbind(RuntimeHandle,AgentHandle)); AgentHandle=0;
            }
            if(session!=0) { Check(NativeMethods.na_session_destroy(RuntimeHandle,session)); session=0; }
            if(HostHandle!=0) { Event(7); Check(NativeMethods.na_host_detach(RuntimeHandle,HostHandle)); HostHandle=0; }
            Check(NativeMethods.na_runtime_destroy(RuntimeHandle)); RuntimeHandle=0; live.Remove(this);
        }
        public void Reconnect() { Guard(); Disconnect(); Connect(); }
        void OnDisable() { Disconnect(); }
        void OnDestroy() { Disconnect(); }
        void OnApplicationQuit() { Disconnect(); }
        public static void CloseAll() {
            Exception failure=null;
            foreach(var item in new List<NativeAgentActor>(live)) { if(item!=null) { try { item.Disconnect(); } catch(Exception error) { failure=error; } } }
            if(failure!=null) throw new InvalidOperationException("Native Agent cleanup failed",failure);
        }
        [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.SubsystemRegistration)]
        static void ResetStatics() { CloseAll(); }
    }
}
