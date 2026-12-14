using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using UnityEngine;
using V3=UnityEngine.Vector3;
namespace TeammateGame {
    [Serializable] public class SceneSpec {
        public string id,kind;public int variant,frames,command_frame,replace_frame,offline_frame,online_frame,pause_frame,pause_frames;
        public float dt,leader_speed,companion_speed,health,damage_per_second;public int pickup_points,escape_points;
    }
    [Serializable] public class ScenePack {public string format;public List<SceneSpec> scenes;}
    [Serializable] public class CheckRow {public string name,actual;public bool passed;}
    [Serializable] public class Response {public string reason,status;public ulong intent;public int eventFrame,acceptFrame,frames;public long wallNs;}
    [Serializable] public class FrameRow {
        public string scene,policy,eventName;public int frame;public ulong world,action,intent,lease;public uint kind,mode;
        public float leaderX,leaderZ,companionX,companionZ,health;public bool resource,online;public ulong decisionNs;public int guardFrames,pickups;
    }
    [Serializable] public class SceneResult {
        public string id,kind,policy,status,error;public ulong world,runtime,leader,companion,actions,cancels,messages,claims,nativeTraceEvents;
        public int denominator=1,frames,manualInterventions,pickups,guardFrames,followFrames,teamScore,LLM_calls,offlineMovingFrames,staleEffectFrames;
        public float health,finalDistance;public bool escape;public List<CheckRow> checks=new List<CheckRow>();public List<Response> responses=new List<Response>();public List<ulong> decisionNs=new List<ulong>();
    }
    [Serializable] public class Distribution {public int n,misses;public long p50,p95,p99,max;}
    [Serializable] public class GameReport {
        public string status="running",kit="0.23.0",core="0.17.0",unity,backend="Mono",qualification="N23 short functional scenes;not N25/N26/N27";
        public int denominatorPerPolicy=12,cooperativePassed,cooperativeScore,independentScore,LLM_calls,liveContexts;
        public List<SceneResult> cases=new List<SceneResult>();public Distribution responseWallNs,responseFrames,decisionNs;public List<CheckRow> checks=new List<CheckRow>();
    }
    [Serializable] public class PauseCheckpoint {public string format="teammate-live-pause-v1";public ulong world,intent,actions;public int frame;public float leaderX,leaderZ,companionX,companionZ,health;public bool resource;}
    sealed class Pending {public Response response;public long start;}
    // This game owns all effects. Native code never sets health, pickups, score or
    // position. The bridge confirms only effects the game actually performed.
    sealed class RescueWorld:IDisposable {
        public Transform leader,companion,resource,exit;public GameObject root;public bool available,online=true;
        public float health;public int pickups,guardFrames;public ulong movingAction;public V3 destination;public int guardedUntil=-1;
        public RescueWorld(SceneSpec s){
            root=new GameObject("Rescue World "+s.id);leader=Object("Leader",new V3(0,0,0),Color.cyan,PrimitiveType.Capsule);
            companion=Object("Companion",new V3(-1,0,0),new Color(1,.65f,.2f),PrimitiveType.Capsule);
            resource=Object("Rescue Cell",new V3(3+s.variant,0,2+s.variant),Color.green,PrimitiveType.Cube);
            exit=Object("Exit",new V3(8,0,0),Color.magenta,PrimitiveType.Cylinder);exit.localScale=new V3(1.5f,.1f,1.5f);
            var floor=Object("Ground",new V3(4,-.6f,0),new Color(.2f,.25f,.3f),PrimitiveType.Cube);floor.localScale=new V3(14,.1f,9);
            available=s.kind=="assist"||s.kind=="replace";resource.gameObject.SetActive(available);health=s.health;
        }
        Transform Object(string name,V3 pos,Color color,PrimitiveType type){var g=GameObject.CreatePrimitive(type);g.name=name;g.transform.SetParent(root.transform);g.transform.position=pos;g.transform.localScale=V3.one*.5f;g.GetComponent<Renderer>().material.color=color;return g.transform;}
        public void Apply(ulong h,Decision d,int frame,SceneResult r){
            if(d.kind==0)return;
            if(d.kind==4){if(movingAction!=d.action)throw new Exception("Cancel must match game action");movingAction=0;Native.Check(Native.tm_feedback(h,d.action,6));return;}
            if(movingAction!=0)throw new Exception("New action before cancellation/completion");
            if(d.kind==1){destination=new V3((float)d.x,0,(float)d.z);movingAction=d.action;Native.Check(Native.tm_feedback(h,d.action,2));}
            else if(d.kind==2){bool success=available&&V3.Distance(companion.position,resource.position)<=.5f&&d.lease!=0;
                if(success){available=false;++pickups;resource.gameObject.SetActive(false);}Native.Check(Native.tm_feedback(h,d.action,success?3u:4u));}
            else if(d.kind==3){bool success=online&&V3.Distance(companion.position,leader.position)<=1.2f;if(success){guardedUntil=frame+2;++guardFrames;}Native.Check(Native.tm_feedback(h,d.action,success?3u:4u));}
            else throw new Exception("Unknown action");
        }
        public void Tick(ulong h,SceneSpec s,int frame,bool autoLeader){
            if(autoLeader&&online&&health>0&&(s.kind!="assist"||pickups>0||frame>240))leader.position=V3.MoveTowards(leader.position,exit.position,s.leader_speed*s.dt);
            if(movingAction!=0){companion.position=V3.MoveTowards(companion.position,destination,s.companion_speed*s.dt);
                if(V3.Distance(companion.position,destination)<.001f){Native.Check(Native.tm_feedback(h,movingAction,3));movingAction=0;}}
            if(s.kind=="support"&&online&&frame>=80&&frame<=599&&frame>guardedUntil)health=Math.Max(0,health-s.damage_per_second*s.dt);
        }
        public Observation Observe(ulong world,int frame){return new Observation{size=Native.Size<Observation>(),online=online?1u:0u,resource=available?1u:0u,world=world,tick=(ulong)frame,selfX=companion.position.x,selfZ=companion.position.z,leaderX=leader.position.x,leaderZ=leader.position.z,resourceX=resource.position.x,resourceZ=resource.position.z,exitX=exit.position.x,exitZ=exit.position.z};}
        public void Dispose(){UnityEngine.Object.Destroy(root);}
    }
    public sealed class RescueGame:MonoBehaviour {
        GameReport report=new GameReport();string output;bool evaluate,complete;ulong handle,world,intentId;uint currentMode;RescueWorld game;SceneSpec current;SceneResult row;StreamWriter trace;
        List<Pending> pending=new List<Pending>();int frame;V3 offlinePosition;ulong oldLeader;
        static long Ns(){return (long)(Stopwatch.GetTimestamp()*(1000000000.0/Stopwatch.Frequency));}
        void Check(string name,bool value,string actual=""){row.checks.Add(new CheckRow{name=name,passed=value,actual=actual});}
        void Command(uint mode,string reason,bool manual=true){
            var q=new Intent{size=Native.Size<Intent>(),mode=mode,world=world,id=++intentId,expiresTick=(ulong)frame+700,x=game.resource.position.x,z=game.resource.position.z};
            long start=Ns();Native.Check(Native.tm_command(handle,ref q));currentMode=mode;if(manual)++row.manualInterventions;
            var response=new Response{reason=reason,status=row.policy=="cooperative"?"pending":"ignored_by_independent",intent=q.id,eventFrame=frame};row.responses.Add(response);
            if(row.policy=="cooperative")pending.Add(new Pending{response=response,start=start});
            Write(default(Decision),"command:"+reason);
        }
        void Write(Decision d,string evt){if(trace==null)return;trace.WriteLine(JsonUtility.ToJson(new FrameRow{scene=row.id,policy=row.policy,eventName=evt,frame=frame,world=world,action=d.action,intent=d.intent,lease=d.lease,kind=d.kind,mode=d.mode,leaderX=game.leader.position.x,leaderZ=game.leader.position.z,companionX=game.companion.position.x,companionZ=game.companion.position.z,health=game.health,resource=game.available,online=game.online,decisionNs=d.decisionNs,guardFrames=game.guardFrames,pickups=game.pickups}));}
        void Open(SceneSpec s,bool coop){
            current=s;frame=0;intentId=0;currentMode=0;pending.Clear();game=new RescueWorld(s);
            world=BitConverter.ToUInt64(Guid.NewGuid().ToByteArray(),0)&0x7fffffffffffffffUL;if(world==0)world=1;
            var c=Config.Create(world,coop);var gaps=new StringBuilder(256);Native.Check(Native.tm_preflight(ref c,gaps,256));Native.Check(Native.tm_open(ref c,out handle));++report.liveContexts;
            var stats=Native.Get(handle);oldLeader=stats.leader;row.world=world;row.runtime=stats.runtime;row.leader=stats.leader;row.companion=stats.companion;
            Check("local-native-kit",Native.tm_version()==0x00170000);Check("PLAYER_TEAM_no_QA",c.permissions==3);Check("actual-Unity-Player",!Application.isEditor,Application.unityVersion);
        }
        void Close(){if(handle!=0){game.movingAction=0;Native.Check(Native.tm_close(handle));handle=0;--report.liveContexts;}if(trace!=null){trace.Dispose();trace=null;}if(game!=null){game.Dispose();game=null;}}
        IEnumerator Start(){
            var args=Environment.GetCommandLineArgs();evaluate=args.Contains("--evaluate");output=Path.Combine(Application.persistentDataPath,"TeammateEvidence");
            for(int i=0;i<args.Length-1;++i)if(args[i]=="--out")output=Path.GetFullPath(args[i+1]);Directory.CreateDirectory(output);
            report.unity=Application.unityVersion;QualitySettings.vSyncCount=0;Application.targetFrameRate=-1;Application.runInBackground=true;
            if(!evaluate){var s=new SceneSpec{id="interactive",kind="support",frames=int.MaxValue,dt=1f/60,leader_speed=2,companion_speed=4,health=100,damage_per_second=12,pickup_points=100,escape_points=100};row=new SceneResult{id=s.id,kind=s.kind,policy="cooperative",status="running"};Open(s,true);yield break;}
            var routine=RunAll();while(true){bool next=false;object value=null;try{next=routine.MoveNext();if(next)value=routine.Current;}catch(Exception e){report.checks.Add(new CheckRow{name="unexpected",passed=false,actual=e.ToString()});UnityEngine.Debug.LogException(e);Finish();yield break;}if(!next)break;yield return value;}Finish();
        }
        IEnumerator RunAll(){
            var pack=JsonUtility.FromJson<ScenePack>(File.ReadAllText(Path.Combine(Application.streamingAssetsPath,"scenes.json")));if(pack.format!="teammate-scenes-v1"||pack.scenes.Count!=12)throw new Exception("Invalid taskpack");
            foreach(var s in pack.scenes)foreach(bool coop in new[]{true,false})report.cases.Add(new SceneResult{id=s.id,kind=s.kind,policy=coop?"cooperative":"independent",status="not_run"});
            foreach(var s in pack.scenes)foreach(bool coop in new[]{true,false}){
                row=report.cases.First(x=>x.id==s.id&&x.policy==(coop?"cooperative":"independent"));
                Open(s,coop);string dir=Path.Combine(output,s.id,row.policy);Directory.CreateDirectory(dir);trace=new StreamWriter(Path.Combine(dir,"game-trace.jsonl"),false,new UTF8Encoding(false));
                V3 beforePause=V3.zero;uint restore=0;int manualEffectFrames=0;
                for(frame=1;frame<=s.frames;++frame){
                    if(frame==s.command_frame)Command(s.kind=="assist"||s.kind=="replace"?1u:s.kind=="support"?3u:2u,"initial");
                    if(s.kind=="replace"&&frame==s.replace_frame)Command(2,"replace-assist-with-follow");
                    if(s.kind=="takeover"&&frame==s.replace_frame)Command(4,"manual-takeover");
                    if(s.kind=="takeover"&&frame==s.offline_frame)Command(2,"return-control");
                    if(s.kind=="offline"&&frame==s.offline_frame){long start=Ns();Native.Check(Native.tm_presence(handle,0));game.online=false;offlinePosition=game.companion.position;Write(default(Decision),"leader-offline");if(coop){var r=new Response{reason="offline",status="pending",eventFrame=frame,intent=intentId};row.responses.Add(r);pending.Add(new Pending{response=r,start=start});}}
                    if(s.kind=="offline"&&frame==s.online_frame){Native.Check(Native.tm_presence(handle,1));game.online=true;Check("reconnect-fresh-leader",Native.Get(handle).leader!=oldLeader);Command(2,"reconnected-follow");Write(default(Decision),"leader-online");}
                    if(frame==s.pause_frame){restore=currentMode;Command(0,"stop-before-checkpoint",false);}
                    if(frame==s.pause_frame+2){
                        if(coop){Check("stop-drains-game-action",game.movingAction==0);beforePause=game.companion.position;Native.Check(Native.tm_pause(handle,1));var stats=Native.Get(handle);
                            var save=new PauseCheckpoint{world=world,intent=intentId,actions=stats.actions,frame=frame,leaderX=game.leader.position.x,leaderZ=game.leader.position.z,companionX=beforePause.x,companionZ=beforePause.z,health=game.health,resource=game.available};string path=Path.Combine(dir,"checkpoint.json");File.WriteAllText(path,JsonUtility.ToJson(save,true));
                            for(int paused=0;paused<s.pause_frames;++paused)yield return null;
                            var loaded=JsonUtility.FromJson<PauseCheckpoint>(File.ReadAllText(path));var same=Native.Get(handle);Check("same-live-world-resume",loaded.world==same.world&&loaded.actions==same.actions&&same.paused==1&&game.companion.position==beforePause&&game.health==loaded.health&&game.available==loaded.resource);
                            Native.Check(Native.tm_pause(handle,0));Command(restore,"resume-authorized-intent",false);
                        }
                    }
                    var o=game.Observe(world,frame);var d=new Decision{size=Native.Size<Decision>()};Native.Check(Native.tm_step(handle,ref o,ref d));row.decisionNs.Add(d.decisionNs);
                    game.Apply(handle,d,frame,row);
                    foreach(var p in pending.ToArray())if(d.intent==p.response.intent){p.response.acceptFrame=frame;p.response.frames=frame-p.response.eventFrame;p.response.wallNs=Ns()-p.start;p.response.status="accepted";pending.Remove(p);}
                    if(coop&&s.kind=="takeover"&&frame>s.replace_frame+2&&frame<s.offline_frame){if(d.kind!=0)++row.staleEffectFrames;game.companion.position+=new V3(0,0,s.companion_speed*s.dt);++manualEffectFrames;}
                    if(coop&&s.kind=="replace"&&frame>s.replace_frame+2&&d.kind!=0&&d.kind!=4&&d.intent==1)++row.staleEffectFrames;
                    game.Tick(handle,s,frame,true);
                    if(coop&&s.kind=="offline"&&frame>s.offline_frame+2&&frame<s.online_frame&&game.companion.position!=offlinePosition)++row.offlineMovingFrames;
                    if(V3.Distance(game.companion.position,game.leader.position)<1.2f)++row.followFrames;
                    Write(d,"frame");yield return null;
                }
                row.frames=s.frames;row.pickups=game.pickups;row.guardFrames=game.guardFrames;row.health=game.health;row.finalDistance=V3.Distance(game.leader.position,game.companion.position);row.escape=game.health>0&&V3.Distance(game.leader.position,game.exit.position)<.2f&&row.finalDistance<1.2f;
                row.teamScore=game.pickups*s.pickup_points+(row.escape?s.escape_points:0)+(int)Math.Round(game.health);
                var st=Native.Get(handle);row.actions=st.actions;row.cancels=st.cancels;row.messages=st.messages;row.claims=st.claims;row.nativeTraceEvents=st.traceEvents;
                if(coop){Check("all-events-within-two-frames-100ms",pending.Count==0&&row.responses.All(r=>r.status=="accepted"&&r.frames<=2&&r.wallNs<=100000000));
                    if(s.kind=="assist")Check("real-assistance-pickup",game.pickups==1&&st.claims>0);
                    if(s.kind=="follow")Check("real-follow",row.finalDistance<1.2f&&row.followFrames>=360,row.followFrames.ToString());
                    if(s.kind=="support")Check("real-support",game.guardFrames>120&&game.health>60,game.guardFrames+" guards / "+game.health);
                    if(s.kind=="replace")Check("replace-cancel-before-effect",st.cancels>0&&row.staleEffectFrames==0&&row.finalDistance<1.2f);
                    if(s.kind=="offline")Check("offline-hold-and-reconnect",row.offlineMovingFrames==0&&st.cancels>0&&row.finalDistance<1.2f);
                    if(s.kind=="takeover")Check("manual-takeover",manualEffectFrames>60&&row.staleEffectFrames==0&&st.cancels>0);
                }
                Check("bounded-actions-and-no-LLM",st.actions<=720&&st.unknown==0&&row.LLM_calls==0);
                row.status=row.checks.All(x=>x.passed)?"succeeded":"failed";
                Native.Check(Native.tm_export(handle,Path.Combine(dir,"native-trace.jsonl")));File.WriteAllText(Path.Combine(dir,"result.json"),JsonUtility.ToJson(row,true));Close();yield return null;
            }
        }
        static Distribution Dist(IEnumerable<long> source,long limit=long.MaxValue){var a=source.OrderBy(x=>x).ToArray();if(a.Length==0)return new Distribution();return new Distribution{n=a.Length,misses=a.Count(x=>x>limit),p50=a[(int)Math.Ceiling(a.Length*.5)-1],p95=a[(int)Math.Ceiling(a.Length*.95)-1],p99=a[(int)Math.Ceiling(a.Length*.99)-1],max=a[a.Length-1]};}
        void Finish(){if(complete)return;complete=true;try{Close();}catch(Exception e){report.checks.Add(new CheckRow{name="cleanup",passed=false,actual=e.Message});}
            var coop=report.cases.Where(x=>x.policy=="cooperative").ToArray();report.cooperativePassed=coop.Count(x=>x.status=="succeeded");report.cooperativeScore=coop.Sum(x=>x.teamScore);report.independentScore=report.cases.Where(x=>x.policy=="independent").Sum(x=>x.teamScore);
            report.responseWallNs=Dist(coop.SelectMany(x=>x.responses).Where(x=>x.status=="accepted").Select(x=>x.wallNs),100000000);report.responseFrames=Dist(coop.SelectMany(x=>x.responses).Where(x=>x.status=="accepted").Select(x=>(long)x.frames),2);report.decisionNs=Dist(report.cases.SelectMany(x=>x.decisionNs).Select(x=>(long)x));
            report.checks.Add(new CheckRow{name="full-fixed-denominator",passed=report.cases.Count==24&&coop.Length==12});report.checks.Add(new CheckRow{name="team-benefit",passed=report.cooperativeScore>=report.independentScore,actual=report.cooperativeScore+" vs "+report.independentScore});report.checks.Add(new CheckRow{name="zero-live-contexts",passed=report.liveContexts==0});
            report.status=report.cooperativePassed==12&&report.checks.All(x=>x.passed)?"passed":"failed";File.WriteAllText(Path.Combine(output,"result.json"),JsonUtility.ToJson(report,true));Application.Quit(report.status=="passed"?0:1);
        }
        void Update(){if(evaluate||game==null||complete)return;try{
            ++frame;var move=new V3(Input.GetAxisRaw("Horizontal"),0,Input.GetAxisRaw("Vertical"));game.leader.position+=V3.ClampMagnitude(move,1)*current.leader_speed*Time.deltaTime;
            if(Input.GetKeyDown(KeyCode.E))Command(1,"assist");if(Input.GetKeyDown(KeyCode.F))Command(2,"follow");if(Input.GetKeyDown(KeyCode.G))Command(3,"support");if(Input.GetKeyDown(KeyCode.H))Command(0,"hold");if(Input.GetKeyDown(KeyCode.T))Command(4,"takeover");
            if(Input.GetKeyDown(KeyCode.O)){game.online=!game.online;Native.Check(Native.tm_presence(handle,game.online?1u:0u));}
            if(currentMode==4){var manual=new V3((Input.GetKey(KeyCode.L)?1:0)-(Input.GetKey(KeyCode.J)?1:0),0,(Input.GetKey(KeyCode.I)?1:0)-(Input.GetKey(KeyCode.K)?1:0));if(game.movingAction==0)game.companion.position+=manual*current.companion_speed*Time.deltaTime;}
            current.dt=Time.deltaTime;var o=game.Observe(world,frame);var d=new Decision{size=Native.Size<Decision>()};Native.Check(Native.tm_step(handle,ref o,ref d));game.Apply(handle,d,frame,row);game.Tick(handle,current,frame,false);
        }catch(Exception e){UnityEngine.Debug.LogException(e);complete=true;Close();}}
        void OnGUI(){if(evaluate||game==null)return;GUI.color=Color.white;GUI.Label(new Rect(15,15,900,90),"COOP RESCUE  |  Native Teammate 0.23.0\nWASD: leader   E: assist   F: follow   G: support   H: hold   O: peer online/offline\nT: manual takeover, IJKL: companion   |   health "+game.health.ToString("F0")+"   pickups "+game.pickups+"   mode "+currentMode);}
        void OnDestroy(){if(handle!=0)Close();}
    }
}
