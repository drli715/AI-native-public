using System;
using System.IO;
using UnityEditor;
using UnityEditor.Build.Reporting;
using UnityEditor.SceneManagement;
using UnityEngine;
namespace NPCGame.Editor {
    public static class BuildEntry {
        public static void Build(){
            Directory.CreateDirectory("Assets/Scenes");var scene=EditorSceneManager.NewScene(NewSceneSetup.EmptyScene,NewSceneMode.Single);new GameObject("Village NPCs").AddComponent<VillageGame>();
            var camera=new GameObject("Camera").AddComponent<Camera>();camera.transform.position=new Vector3(5,13,-9);camera.transform.LookAt(new Vector3(5,0,0));camera.orthographic=true;camera.orthographicSize=8;camera.backgroundColor=new Color(.08f,.12f,.16f);var light=new GameObject("Sun").AddComponent<Light>();light.type=LightType.Directional;light.transform.rotation=Quaternion.Euler(60,30,0);
            const string path="Assets/Scenes/Village.unity";EditorSceneManager.SaveScene(scene,path);EditorBuildSettings.scenes=new[]{new EditorBuildSettingsScene(path,true)};PlayerSettings.companyName="NativeAgent";PlayerSettings.productName="VillageNPC";PlayerSettings.runInBackground=true;PlayerSettings.resizableWindow=true;PlayerSettings.defaultScreenWidth=960;PlayerSettings.defaultScreenHeight=640;PlayerSettings.SetScriptingBackend(BuildTargetGroup.Standalone,ScriptingImplementation.Mono2x);PlayerSettings.SetApiCompatibilityLevel(BuildTargetGroup.Standalone,ApiCompatibilityLevel.NET_Standard_2_0);
            var output=Environment.GetEnvironmentVariable("NPC_BUILD_ROOT");if(string.IsNullOrEmpty(output))throw new Exception("Set NPC_BUILD_ROOT");var report=BuildPipeline.BuildPlayer(new BuildPlayerOptions{scenes=new[]{path},locationPathName=Path.Combine(output,"Village.exe"),target=BuildTarget.StandaloneWindows64,options=BuildOptions.Development});if(report.summary.result!=BuildResult.Succeeded)throw new Exception("NPC build "+report.summary.result);UnityEngine.Debug.Log("N24 actual Mono Player build passed");
        }
    }
}
