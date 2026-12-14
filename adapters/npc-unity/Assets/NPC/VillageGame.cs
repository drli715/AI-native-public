using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using UnityEngine;
using V3=UnityEngine.Vector3;
namespace NPCGame {
    [Serializable]public class ActorSpec {public ulong id;public uint role;public int private_code;public double home_x,home_z;}
    [Serializable]public class Pack {public string format,version;public ulong campaign;public int frames,save_frame,interrupt_frame,resume_frame,memory_events;public float dt;public ActorSpec[] npcs;}
    [Serializable]public class CheckRow {public string name,actual;public bool passed;}
    [Serializable]public class FrameRow {public int frame,index;public ulong world,actor;public uint role,kind;public ulong action,moving;public double x,z,targetX,targetZ;public int trades,heals,completed;public bool hold,danger;}
    [Serializable]public class SaveData {public string format="npc-authority-v1",directory;public ulong world,campaign;public int frame;public float[] x,z;public Memory[] memory;}
    [Serializable]public class Sample {public int frame;public long workingSet;public Stats native;}
    [Serializable]public class Report {
        public string status="running",kit="0.24.0",core="0.17.0",mode,unity,error;public ulong world;
        public int frames,memoryEvents,completed,moves,trades,heals,cancels,localTicksWhilePending,completedWhilePending,appliedLines,provider,liveContexts;
        public Memory[] memory,restoredMemory;public DialogueStats dialogueBudget;public List<Dialogue> dialogues=new List<Dialogue>();public List<CheckRow> checks=new List<CheckRow>();public List<Sample> resources=new List<Sample>();
    }
    public sealed class VillageGame:MonoBehaviour {
        Pack pack;Config config;Report report=new Report();string output,mode,savePath,credential;uint provider;ulong handle;int frame;Transform[] actors=new Transform[4];ulong[] moving=new ulong[4];V3[] targets=new V3[4];bool[] held=new bool[4];StreamWriter trace;bool finished;int trades,heals,completed,moves,cancels;
        void Assert(string name,bool value,string actual=""){report.checks.Add(new CheckRow{name=name,passed=value,actual=actual});if(!value)throw new Exception("NPC assertion "+name+" "+actual);}
        string Arg(string key,string fallback=""){var args=Environment.GetCommandLineArgs();for(int i=0;i<args.Length-1;++i)if(args[i]==key)return args[i+1];return fallback;}
        void Open(){var gaps=new System.Text.StringBuilder(256);Native.Check(Native.npc_preflight(ref config,gaps,256));Native.Check(Native.npc_open(ref config,out handle));report.liveContexts++;}
        Memory[] RecallAll(){return pack.npcs.Select(a=>Native.Recall(handle,a.id)).ToArray();}
        void Remember(int i,uint kind,ulong source,int value){var m=Native.Recall(handle,pack.npcs[i].id);var e=new MemoryEvent{size=Native.Size<MemoryEvent>(),kind=kind,world=config.world,recipient=m.id,source=source,id=m.lastEvent+1,version=m.version,value=value};Native.Check(Native.npc_remember(handle,ref e));}
        void Hold(int i,bool hold){Native.Check(Native.npc_interrupt(handle,pack.npcs[i].id,hold?1u:0u));held[i]=hold;}
        void Tick(bool write=true){
            var o=new Observation{size=Native.Size<Observation>(),world=config.world,tick=(ulong)frame,danger=(frame/240)%2==0?1u:0u,x=new double[4],z=new double[4]};for(int i=0;i<4;++i){o.x[i]=actors[i].position.x;o.z[i]=actors[i].position.z;}
            var ds=new Decision[4];for(int i=0;i<4;++i)ds[i].size=Native.Size<Decision>();Native.Check(Native.npc_tick(handle,ref o,ds));
            for(int i=0;i<4;++i){var d=ds[i];AssertQuiet(d.actor==pack.npcs[i].id&&d.world==config.world,"decision identity");if(d.kind==4){AssertQuiet(moving[i]==d.action,"cancel identity");moving[i]=0;Native.Check(Native.npc_feedback(handle,d.actor,d.action,6));cancels++;}
                else if(d.kind!=0){AssertQuiet(moving[i]==0&&!held[i],"one action and hold");if(d.kind==1){moving[i]=d.action;targets[i]=new V3((float)d.x,0,(float)d.z);Native.Check(Native.npc_feedback(handle,d.actor,d.action,2));moves++;}
                    else {bool allowed=(d.kind==2&&pack.npcs[i].role==2)||(d.kind==3&&pack.npcs[i].role==3&&o.danger==1);AssertQuiet(allowed,"role-allowed effect");AssertQuiet(V3.Distance(actors[i].position,new V3((float)d.x,0,(float)d.z))<=.06f,"effect range");if(d.kind==2)trades++;else heals++;Native.Check(Native.npc_feedback(handle,d.actor,d.action,3));completed++;}}
                if(moving[i]!=0){actors[i].position=V3.MoveTowards(actors[i].position,targets[i],3*pack.dt);if(V3.Distance(actors[i].position,targets[i])<.001f){Native.Check(Native.npc_feedback(handle,pack.npcs[i].id,moving[i],3));moving[i]=0;completed++;}}
                if(write)trace.WriteLine(JsonUtility.ToJson(new FrameRow{frame=frame,index=i,world=config.world,actor=pack.npcs[i].id,role=pack.npcs[i].role,kind=d.kind,action=d.action,moving=moving[i],x=actors[i].position.x,z=actors[i].position.z,targetX=targets[i].x,targetZ=targets[i].z,trades=trades,heals=heals,completed=completed,hold=held[i],danger=o.danger!=0}));
            }
        }
        void AssertQuiet(bool v,string n){if(!v)throw new Exception(n);}
        void VerifyMemory(){for(int i=0;i<4;++i){var m=Native.Recall(handle,pack.npcs[i].id);AssertQuiet(m.secret==pack.npcs[i].private_code,"private retained");for(int j=0;j<4;++j){if(j!=(i+1)%4)AssertQuiet(m.trust[j]==0,"directed relationship");if(j==i)continue;var other=new Memory{size=Native.Size<Memory>(),trust=new int[4]};AssertQuiet(Native.npc_recall(handle,m.id,pack.npcs[j].id,ref other)==7&&other.secret==0,"cross-role denied");}}}
        void Sample(){var s=Native.Get(handle);AssertQuiet(s.entries<=32&&s.journalBytes<=2*1024*1024&&s.traceEvents<=4096,"bounded native resources");report.resources.Add(new Sample{frame=frame,workingSet=Native.WorkingSet(),native=s});}
        void Drain(){for(int i=0;i<4;++i)Hold(i,true);frame++;Tick();AssertQuiet(moving.All(a=>a==0),"drain effects");Native.Check(Native.npc_checkpoint(handle));}
        void NativeClose(string name){Native.Check(Native.npc_export(handle,Path.Combine(output,name+"-native.jsonl")));Native.Check(Native.npc_close(handle));handle=0;report.liveContexts--;}
        void Save(string path){var save=new SaveData{directory=config.directory,world=config.world,campaign=config.campaign,frame=frame,x=actors.Select(a=>a.position.x).ToArray(),z=actors.Select(a=>a.position.z).ToArray(),memory=RecallAll()};File.WriteAllText(path,JsonUtility.ToJson(save,true));report.memory=save.memory;}
        IEnumerator Start(){
            output=Path.GetFullPath(Arg("--out",Path.Combine(Application.persistentDataPath,"NPCEvidence")));Directory.CreateDirectory(output);mode=Arg("--mode","local");savePath=Arg("--save");credential=Arg("--credential-file");uint.TryParse(Arg("--provider"),out provider);report.mode=mode;report.provider=(int)provider;report.unity=Application.unityVersion;QualitySettings.vSyncCount=0;Application.targetFrameRate=-1;Application.runInBackground=true;
            var routine=Run();while(true){bool next;object current=null;try{next=routine.MoveNext();if(next)current=routine.Current;}catch(Exception e){report.error=e.ToString();UnityEngine.Debug.LogException(e);Finish();yield break;}if(!next)break;yield return current;}Finish();
        }
        IEnumerator Run(){
            pack=JsonUtility.FromJson<Pack>(File.ReadAllText(Path.Combine(Application.streamingAssetsPath,"village.json")));Assert("fixed-pack",pack.format=="npc-v1"&&pack.npcs.Length==4);Assert("actual-Player",!Application.isEditor,Application.unityVersion);Assert("native-version",Native.npc_version()==0x00180000);
            SaveData saved=null;if(mode=="resume"){saved=JsonUtility.FromJson<SaveData>(File.ReadAllText(savePath));Assert("save-format",saved.format=="npc-authority-v1"&&saved.campaign==pack.campaign&&saved.x.Length==4&&saved.z.Length==4);}
            ulong world=saved!=null?saved.world:(BitConverter.ToUInt64(Guid.NewGuid().ToByteArray(),0)&0x7fffffffffffffffUL);if(world==0)world=1;
            config=new Config{size=Native.Size<Config>(),version=1,permissions=1,features=111,instance=world,world=world,campaign=pack.campaign,limit=10000,directory=saved!=null?saved.directory:Path.Combine(output,"memory"),actors=pack.npcs.Select(a=>new Profile{id=a.id,role=a.role,x=a.home_x,z=a.home_z}).ToArray()};report.world=world;
            for(int i=0;i<4;++i){var obj=GameObject.CreatePrimitive(PrimitiveType.Capsule);obj.name="NPC "+pack.npcs[i].role;actors[i]=obj.transform;actors[i].position=saved!=null?new V3(saved.x[i],0,saved.z[i]):new V3((float)pack.npcs[i].home_x-1,0,0);obj.GetComponent<Renderer>().material.color=new Color(.2f+i*.2f,.8f-i*.15f,.6f);}
            var ground=GameObject.CreatePrimitive(PrimitiveType.Cube);ground.transform.position=new V3(5,-1,0);ground.transform.localScale=new V3(20,.2f,10);Open();trace=new StreamWriter(Path.Combine(output,"trajectory.jsonl"));
            if(saved!=null){frame=saved.frame;report.restoredMemory=RecallAll();Assert("new-process-private-relation-budget",JsonUtility.ToJson(new SaveData{memory=saved.memory})==JsonUtility.ToJson(new SaveData{memory=report.restoredMemory}));Assert("saved-transforms-restored",actors.Select(a=>a.position.x).SequenceEqual(saved.x));}
            else {for(int i=0;i<4;++i){Remember(i,1,pack.npcs[i].id,pack.npcs[i].private_code);Remember(i,3,pack.npcs[(i+1)%4].id,7);}}
            VerifyMemory();
            if(mode=="dialogue"){
                Native.Check(Native.npc_dialogue_open(handle,provider,credential,30000));ulong ticket;Native.Check(Native.npc_dialogue_start(handle,101,out ticket));var start=Stopwatch.StartNew();int before=completed;
                Dialogue reply=new Dialogue{size=Native.Size<Dialogue>()};
                do{for(int j=0;j<4;++j){frame++;Tick();report.localTicksWhilePending++;}Native.Check(Native.npc_dialogue_poll(handle,ticket,ref reply));if(start.Elapsed.TotalSeconds>40)throw new Exception("dialogue watchdog");yield return null;}while(reply.state<3||report.localTicksWhilePending<120);
                report.dialogues.Add(reply);Assert("real-provider-success",reply.state==3&&reply.status==0&&(reply.line==11||reply.line==12),reply.status.ToString());report.completedWhilePending=completed-before;Assert("local-actions-during-HTTPS",report.localTicksWhilePending>=120&&completed>before);
                // Display only the locally mapped role line; no remote free text/tools.
                var label=new GameObject("Dialogue").AddComponent<TextMesh>();label.text=reply.line==11?"Guard: Welcome to the village.":"Guard: I can watch the gate.";report.appliedLines++;
                Hold(0,true);var stale=new Dialogue{size=Native.Size<Dialogue>()};Native.Check(Native.npc_dialogue_poll(handle,ticket,ref stale));Assert("stale-role-interaction-not-applied",stale.line==0&&stale.status==23);Hold(0,false);Native.Check(Native.npc_dialogue_release(handle,ticket));
                Native.Check(Native.npc_dialogue_start(handle,102,out ticket));Native.Check(Native.npc_dialogue_cancel(handle,ticket));Hold(1,true);start.Restart();do{frame++;Tick();reply=new Dialogue{size=Native.Size<Dialogue>()};Native.Check(Native.npc_dialogue_poll(handle,ticket,ref reply));if(start.Elapsed.TotalSeconds>5)throw new Exception("cancel watchdog");yield return null;}while(reply.state<3);report.dialogues.Add(reply);Assert("cancelled-never-applied",reply.line==0&&reply.status==23);Native.Check(Native.npc_dialogue_release(handle,ticket));report.dialogueBudget=new DialogueStats{size=Native.Size<DialogueStats>()};Native.Check(Native.npc_dialogue_get_stats(handle,ref report.dialogueBudget));Assert("dialogue-budget",report.dialogueBudget.admitted==2&&report.dialogueBudget.liveTasks==0&&report.dialogueBudget.cost+report.dialogueBudget.reservedCost<=250000);Sample();
            }else {
                int stop=mode=="save"?pack.save_frame:mode=="resume"?frame+600:pack.frames;
                for(frame++;frame<=stop;frame++){
                    if(mode=="local"&&frame==590)actors[0].position+=new V3(-3,0,0);
                    if(frame==pack.interrupt_frame)Hold(0,true);if(frame==pack.resume_frame)Hold(0,false);
                    if(mode=="local"&&frame%3==0){int n=report.memoryEvents;int i=n%4;Remember(i,n%8<4?2u:3u,n%8<4?0:pack.npcs[(i+1)%4].id,n%8<4?frame:1);report.memoryEvents++;}
                    Tick();if(frame%300==0){VerifyMemory();Sample();}
                    if(mode=="local"&&frame==pack.save_frame){Drain();var before=RecallAll();NativeClose("before-save");Open();var after=RecallAll();Assert("runtime-teardown-memory-exact",JsonUtility.ToJson(new SaveData{memory=before})==JsonUtility.ToJson(new SaveData{memory=after}));for(int i=0;i<4;++i)Hold(i,false);frame--;}
                    if(frame%16==0)yield return null;
                }
                if(mode=="local"){Assert("fixed-memory-events",report.memoryEvents==pack.memory_events,report.memoryEvents.ToString());Assert("all-roles-exercised",moves>0&&trades>0&&heals>0);Assert("interrupt-cancel",cancels>0);}
                if(mode=="resume")Assert("continued-new-process-effects",completed>0);
            }
            report.frames=frame;Drain();VerifyMemory();Sample();Save(Path.Combine(output,"game-save.json"));NativeClose("final");trace.Dispose();trace=null;report.completed=completed;report.moves=moves;report.trades=trades;report.heals=heals;report.cancels=cancels;Assert("zero-live-context",report.liveContexts==0);
        }
        void Finish(){if(finished)return;finished=true;if(trace!=null){trace.Dispose();trace=null;}report.status=report.error==null&&report.checks.All(c=>c.passed)&&report.liveContexts==0?"passed":"failed";File.WriteAllText(Path.Combine(output,"result.json"),JsonUtility.ToJson(report,true));Application.Quit(report.status=="passed"?0:1);}
    }
}
