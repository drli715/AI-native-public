using System;
using System.Collections;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;
using NativeAgent;
using NativeAgent.Unity;
using UnityEngine;
using UnityEngine.SceneManagement;
using V3 = UnityEngine.Vector3;

namespace NativeAgentSample
{
    [Serializable] public class CheckRow { public string name; public bool passed; public string actual; }
    [Serializable] public class NativeTraceRow { public ulong sequence, runtime, agent, world, action, duration; public uint operation, stage, status, state; }
    [Serializable] public class NativeTraceDump { public string format="native-agent-unity-trace-v1"; public bool observationalOnly=true; public List<NativeTraceRow> events=new List<NativeTraceRow>(); }
    [Serializable] public class ScenarioReport
    {
        public string status, unity, backend, core, platform;
        public bool editor;
        public int liveRuntimes, liveWorkers;
        public List<CheckRow> checks = new List<CheckRow>();
    }
    public sealed class AcceptanceScenario : MonoBehaviour
    {
        public static Action<int> Finished;
        ScenarioReport report = new ScenarioReport();
        string evidence;
        bool finished;
        void Check(string name,bool passed,string actual="")
        {
            report.checks.Add(new CheckRow { name=name,passed=passed,actual=actual });
            UnityEngine.Debug.Log("N19 "+name+"="+passed+" "+actual);
            if(!passed) throw new InvalidOperationException("N19 assertion: "+name);
        }
        static NativeAgentActor Actor(string name,V3 position,int delay=0)
        {
            var obj=new GameObject(name); obj.transform.position=position;
            var actor=obj.AddComponent<NativeAgentActor>(); actor.AutoConnect=false; actor.InferenceLatencyMs=delay; actor.Connect(); return actor;
        }
        IEnumerator Start()
        {
            DontDestroyOnLoad(gameObject);
            var args=Environment.GetCommandLineArgs(); evidence=Application.persistentDataPath+"/NativeAgentEvidence";
            for(int i=0;i<args.Length-1;++i) if(args[i]=="-NativeAgentEvidence") evidence=args[i+1];
            if(!string.IsNullOrEmpty(Environment.GetEnvironmentVariable("NATIVE_AGENT_EVIDENCE"))) evidence=Environment.GetEnvironmentVariable("NATIVE_AGENT_EVIDENCE");
            Directory.CreateDirectory(evidence); Application.logMessageReceived+=LogFailure;
            report.unity=Application.unityVersion; report.editor=Application.isEditor; report.platform=Application.platform.ToString();
            #if ENABLE_IL2CPP
            report.backend="IL2CPP";
            #else
            report.backend="Mono";
            #endif
            var routine=Run();
            while(true) {
                bool next=false; object current=null;
                try { next=routine.MoveNext(); if(next) current=routine.Current; }
                catch(Exception e) { UnityEngine.Debug.LogException(e); Complete(false); yield break; }
                if(!next) break;
                yield return current;
            }
            Complete(true);
        }
        void LogFailure(string condition,string stack,LogType type)
        {
            if(type==LogType.Exception || type==LogType.Error || type==LogType.Assert)
                report.checks.Add(new CheckRow { name="unexpected-log",passed=false,actual=condition });
        }
        IEnumerator Run()
        {
            report.core=NativeMethods.Version();
            uint major,minor; NativeMethods.Check(NativeMethods.na_abi_version(out major,out minor));
            Check("shared-core",report.core=="0.17.0" && major==1 && minor==15,report.core+" ABI"+major+"."+minor);
            Check("abi-layouts",Marshal.SizeOf(typeof(NativeAction))==1896 && Marshal.SizeOf(typeof(HostConfig))==16824 && Marshal.SizeOf(typeof(CommandReply))==1848 && Marshal.SizeOf(typeof(PolicyGraph))==18192 && Marshal.OffsetOf(typeof(Dispatch),"Packet").ToInt32()==56);
            var a=Actor("Existing Actor",new V3(2,0,0));
            var target=new GameObject("Existing interaction").AddComponent<CounterTarget>(); a.InteractionTarget=target;
            var b=Actor("Independent Actor",new V3(-2,0,0));
            Check("attach-keeps-world",a.transform.position==new V3(2,0,0) && target.Count==41);
            Check("two-hosts",NativeAgentActor.LiveRuntimes==2 && a.Identity.InstanceId!=b.Identity.InstanceId);
            a.MoveTo(new V3(3.2f,0,0)); b.MoveTo(new V3(-3.2f,0,0));
            float until=Time.realtimeSinceStartup+5;
            while((a.Moving || b.Moving) && Time.realtimeSinceStartup<until) yield return null;
            Check("real-movement",V3.Distance(a.transform.position,new V3(3.2f,0,0))<.01f && V3.Distance(b.transform.position,new V3(-3.2f,0,0))<.01f && a.ActionState==3);
            a.Interact(); Check("real-interaction",target.Count==42 && a.ActionState==3);
            Check("duplicate-no-effect",a.RepeatLast() && a.RepeatLast() && target.Count==42);
            GC.Collect(); GC.WaitForPendingFinalizers(); GC.Collect();
            Check("gc-retains-buffers",a.RepeatLast() && a.Connected && NativeMethods.Version()=="0.17.0");
            var dump=new NativeTraceDump(); ulong after=0;
            for(int page=0;page<33;++page) {
                var tracePage=a.ReadTrace(after);
                for(int n=0;n<tracePage.Count;++n) { var e=tracePage.Events[n]; dump.events.Add(new NativeTraceRow { sequence=e.Sequence,runtime=e.Runtime,agent=e.Agent,world=e.Identity.WorldGeneration,action=e.ActionId,duration=e.DurationNs,operation=e.Operation,stage=e.Stage,status=e.Status,state=e.State }); }
                if(tracePage.Count==0 || tracePage.NextSequence<=after) break; after=tracePage.NextSequence;
            }
            Check("native-trace-gc-marshalling",dump.events.Count>0 && dump.events.TrueForAll(e=>e.runtime==a.RuntimeHandle));
            File.WriteAllText(Path.Combine(evidence,"native-trace.json"),JsonUtility.ToJson(dump,true));
            a.StartLocalMove(new V3(4.4f,0,0)); until=Time.realtimeSinceStartup+5;
            do { yield return null; } while((a.Moving || V3.Distance(a.transform.position,new V3(4.4f,0,0))>.01f) && Time.realtimeSinceStartup<until);
            Check("native-local-policy",V3.Distance(a.transform.position,new V3(4.4f,0,0))<.01f && a.ActionState==3);
            a.MoveTo(new V3(30,0,0)); yield return null; a.Interrupt(); var position=a.transform.position;
            yield return null; yield return null;
            Check("confirmed-interruption",!a.Moving && a.ActionState==6 && position==a.transform.position);
            a.MoveTo(new V3(30,0,0)); yield return null; a.SetPaused(true); position=a.transform.position;
            bool refused=false; try { a.Interact(); } catch(NativeStatusException e) { refused=e.Status==14; }
            yield return null; Check("manual-pause",refused && a.transform.position==position && target.Count==42);
            a.SetPaused(false); a.MoveTo(new V3(30,0,0)); yield return null; Time.timeScale=0; yield return null; position=a.transform.position;
            yield return null; Check("world-pause",!a.Moving && a.transform.position==position);
            Time.timeScale=1; yield return null;
            var threadTest=Task.Run(()=> { try { var identity=a.Identity; return false; } catch(InvalidOperationException) { return true; } });
            while(!threadTest.IsCompleted) yield return null;
            Check("wrong-thread-rejected",threadTest.Result);
            var oldRuntime=a.RuntimeHandle; var oldAgent=a.AgentHandle; var oldRequest=a.LastRequest; var oldEpoch=a.Epoch; position=a.transform.position;
            a.Reconnect(); a.InteractionTarget=target;
            Check("fresh-reconnect",a.Epoch!=oldEpoch && a.RuntimeHandle!=oldRuntime && a.transform.position==position && target.Count==42);
            var oldInfo=new AgentInfo { StructSize=112 };
            Check("retired-runtime",NativeMethods.na_agent_get_info(oldRuntime,oldAgent,ref oldInfo)==3);
            ulong invalid; var oldStatus=NativeMethods.na_action_submit(a.RuntimeHandle,a.AgentHandle,ref oldRequest,out invalid);
            Check("old-world-action-rejected",oldStatus!=0,oldStatus.ToString());
            Check("inference-queued",a.QueueInference(1)); until=Time.realtimeSinceStartup+3;
            while(a.AppliedInference==0 && Time.realtimeSinceStartup<until) yield return null;
            Check("background-inference",a.AppliedInference==1 && Math.Abs(a.LastPrediction-(2*position.x+1))<.001,a.LastPrediction.ToString());
            var stale=new InferenceOutput { Input=new InferenceInput { Epoch=oldEpoch,Entity=a.Entity,Observation=1 },Prediction=99 };
            Check("late-identity-rejected",!a.ApplyInference(stale) && a.RejectedInference==1);
            var slow=Actor("Slow inference owner",V3.zero,300);
            var pureWorker=slow.Inference;
            for(ulong i=0;i<8;++i) Check("bounded-admit-"+i,slow.QueueInference(i));
            Check("bounded-rejection",!slow.QueueInference(9) && pureWorker.Outstanding==8);
            var slowHandle=slow.RuntimeHandle; var slowAgent=slow.AgentHandle;
            Destroy(slow.gameObject); yield return null;
            Check("destroy-drains-inference",pureWorker.Outstanding==0 && !pureWorker.TrySubmit(default(InferenceInput)));
            Check("destroy-invalidates-native",NativeMethods.na_agent_get_info(slowHandle,slowAgent,ref oldInfo)==3);
            using(var delayed=new BoundedInference(2,-1,.5,1,8,100)) {
                Check("delayed-copy-submitted",delayed.TrySubmit(new InferenceInput { Epoch=a.Epoch,Entity=a.Entity,Observation=1,X=2 }));
                a.Reconnect(); InferenceOutput late; until=Time.realtimeSinceStartup+3;
                while(!delayed.TryTake(out late) && Time.realtimeSinceStartup<until) yield return null;
                Check("actual-late-return-rejected",late.Input.Epoch!=0 && !a.ApplyInference(late));
            }
            a.InteractionTarget=target; a.Interact(); Check("local-after-reconnect",target.Count==43);
            var sceneHandle=a.RuntimeHandle; var sceneAgent=a.AgentHandle; var bHandle=b.RuntimeHandle; var bAgent=b.AgentHandle;
            var load=SceneManager.LoadSceneAsync("Second",LoadSceneMode.Single);
            while(!load.isDone) yield return null;
            Check("actual-scene-switch",SceneManager.GetActiveScene().name=="Second");
            Check("scene-zero-runtimes",NativeAgentActor.LiveRuntimes==0 && BoundedInference.LiveWorkers==0);
            Check("scene-handles-invalid",NativeMethods.na_agent_get_info(sceneHandle,sceneAgent,ref oldInfo)==3 && NativeMethods.na_agent_get_info(bHandle,bAgent,ref oldInfo)==3);
            var c=Actor("New world actor",new V3(7,0,0)); var t=new GameObject("New world interaction").AddComponent<CounterTarget>(); c.InteractionTarget=t;
            Check("new-scene-isolated",t.Count==41 && c.Epoch!=oldEpoch && c.transform.position.x==7);
            c.Interact(); Check("new-scene-local-action",t.Count==42);
            c.MoveTo(new V3(20,0,0)); yield return null; c.enabled=false; position=c.transform.position;
            yield return null; Check("disable-cleans-runtime",!c.Connected && !c.Moving && c.transform.position==position && NativeAgentActor.LiveRuntimes==0);
            c.enabled=true; c.Connect(); Check("managed-plugin-reopen",c.Connected && NativeMethods.Version()=="0.17.0");
            NativeAgentActor.CloseAll(); Check("shutdown-zero-resources",NativeAgentActor.LiveRuntimes==0 && BoundedInference.LiveWorkers==0);
            var trace=JsonUtility.ToJson(report,true); File.WriteAllText(Path.Combine(evidence,"trace.json"),trace);
        }
        void Complete(bool success)
        {
            if(finished) return; finished=true; Time.timeScale=1;
            try { NativeAgentActor.CloseAll(); } catch(Exception e) { report.checks.Add(new CheckRow { name="cleanup",passed=false,actual=e.GetType().Name }); }
            report.liveRuntimes=NativeAgentActor.LiveRuntimes; report.liveWorkers=BoundedInference.LiveWorkers;
            report.status=success && report.checks.TrueForAll(x=>x.passed) && report.liveRuntimes==0 && report.liveWorkers==0 ? "passed" : "failed";
            File.WriteAllText(Path.Combine(evidence,"result.json"),JsonUtility.ToJson(report,true));
            Application.logMessageReceived-=LogFailure;
            if(Finished!=null) Finished(report.status=="passed" ? 0 : 1);
            else if(!Application.isEditor) Application.Quit(report.status=="passed" ? 0 : 1);
        }
        void OnDestroy() { Application.logMessageReceived-=LogFailure; }
    }
}
