using System;
using System.IO;
using NativeAgent.Unity;
using NativeAgent;
using UnityEditor;
using UnityEditor.Build.Reporting;
using UnityEditor.SceneManagement;
using UnityEngine;
using UnityEngine.SceneManagement;
namespace NativeAgentSample.Editor
{
    public static class BuildEntry
    {
        const string First="Assets/Scenes/First.unity", Second="Assets/Scenes/Second.unity";
        public static void Prepare()
        {
            Directory.CreateDirectory("Assets/Scenes");
            var empty=EditorSceneManager.NewScene(NewSceneSetup.EmptyScene,NewSceneMode.Single);
            EditorSceneManager.SaveScene(empty,Second);
            var first=EditorSceneManager.NewScene(NewSceneSetup.EmptyScene,NewSceneMode.Single);
            new GameObject("Native Agent Acceptance").AddComponent<AcceptanceScenario>();
            var camera=new GameObject("Camera").AddComponent<Camera>(); camera.transform.position=new UnityEngine.Vector3(0,5,-10);
            EditorSceneManager.SaveScene(first,First);
            EditorBuildSettings.scenes=new[]{new EditorBuildSettingsScene(First,true),new EditorBuildSettingsScene(Second,true)};
            PlayerSettings.allowUnsafeCode=true; PlayerSettings.runInBackground=true;
            PlayerSettings.companyName="NativeAgent"; PlayerSettings.productName="NativeAgentSample";
            AssetDatabase.SaveAssets(); UnityEngine.Debug.Log("N19 scenes prepared");
        }
        public static void BuildMono() { Build(ScriptingImplementation.Mono2x,"Mono"); }
        public static void BuildIL2CPP() { Build(ScriptingImplementation.IL2CPP,"IL2CPP"); }
        static void Build(ScriptingImplementation backend,string label)
        {
            Prepare();
            PlayerSettings.SetScriptingBackend(BuildTargetGroup.Standalone,backend);
            PlayerSettings.SetApiCompatibilityLevel(BuildTargetGroup.Standalone,ApiCompatibilityLevel.NET_Standard_2_0);
            PlayerSettings.SetManagedStrippingLevel(BuildTargetGroup.Standalone,ManagedStrippingLevel.Low);
            var output=Environment.GetEnvironmentVariable("NATIVE_AGENT_BUILD_ROOT");
            if(string.IsNullOrEmpty(output)) output=Path.GetFullPath("../Players");
            var report=BuildPipeline.BuildPlayer(new BuildPlayerOptions { scenes=new[]{First,Second},locationPathName=Path.Combine(output,label,"NativeAgentSample.exe"),target=BuildTarget.StandaloneWindows64,options=BuildOptions.Development });
            UnityEngine.Debug.Log("N19 build "+label+": "+report.summary.result);
            if(report.summary.result!=BuildResult.Succeeded) throw new Exception("N19 build failed");
        }
        public static void RunEditor()
        {
            Prepare();
            SessionState.SetBool("N19.Automation",true);
            EditorApplication.EnterPlaymode();
        }
        public static void RunEditorUnload()
        {
            EditorSceneManager.NewScene(NewSceneSetup.EmptyScene,NewSceneMode.Single);
            SessionState.SetBool("N19.Automation",true); SessionState.SetBool("N19.Unload",true);
            EditorApplication.EnterPlaymode();
        }
        [InitializeOnLoadMethod]
        static void ResumeAutomation()
        {
            if(!SessionState.GetBool("N19.Automation",false)) return;
            AcceptanceScenario.Finished=code=> { SessionState.SetInt("N19.Exit",code); EditorApplication.ExitPlaymode(); };
            EditorApplication.playModeStateChanged+=state=> {
                if(state==PlayModeStateChange.EnteredPlayMode && SessionState.GetBool("N19.Unload",false)) {
                    var obj=new GameObject("In-flight domain cleanup"); var actor=obj.AddComponent<NativeAgentActor>(); actor.AutoConnect=false; actor.InferenceLatencyMs=1000; actor.Connect();
                    for(ulong i=0;i<8;++i) if(!actor.QueueInference(i)) throw new Exception("domain test admission failed");
                    SessionState.SetString("N19.OldRuntime",actor.RuntimeHandle.ToString());
                    SessionState.SetInt("N19.Exit",actor.Inference.Outstanding==8 ? 0 : 1);
                    EditorApplication.ExitPlaymode();
                }
                if(state==PlayModeStateChange.EnteredEditMode && SessionState.GetBool("N19.Automation",false)) {
                    if(SessionState.GetBool("N19.Unload",false)) {
                        var old=ulong.Parse(SessionState.GetString("N19.OldRuntime","0")); var info=new RuntimeInfo { StructSize=16 };
                        var invalid=NativeMethods.na_runtime_get_info(old,ref info)==3;
                        var passed=SessionState.GetInt("N19.Exit",1)==0 && invalid && NativeAgentActor.LiveRuntimes==0 && BoundedInference.LiveWorkers==0;
                        var output=Environment.GetEnvironmentVariable("NATIVE_AGENT_EVIDENCE");
                        File.WriteAllText(Path.Combine(output,"unload.json"),"{\"status\":\""+(passed ? "passed" : "failed")+"\",\"queued_at_exit\":8,\"old_native_runtime_invalid\":"+invalid.ToString().ToLowerInvariant()+",\"live_runtimes\":"+NativeAgentActor.LiveRuntimes+",\"live_workers\":"+BoundedInference.LiveWorkers+"}");
                        SessionState.SetInt("N19.Exit",passed ? 0 : 1); SessionState.SetBool("N19.Unload",false);
                    }
                    SessionState.SetBool("N19.Automation",false); EditorApplication.Exit(SessionState.GetInt("N19.Exit",1));
                }
            };
        }
    }
}
