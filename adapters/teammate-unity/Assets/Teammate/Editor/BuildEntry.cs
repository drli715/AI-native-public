using System;
using System.IO;
using UnityEditor;
using UnityEditor.Build.Reporting;
using UnityEditor.SceneManagement;
using UnityEngine;
using UnityEngine.SceneManagement;
namespace TeammateGame.Editor {
    public static class BuildEntry {
        public static void Build(){
            Directory.CreateDirectory("Assets/Scenes");var scene=EditorSceneManager.NewScene(NewSceneSetup.EmptyScene,NewSceneMode.Single);
            new GameObject("Coop Rescue").AddComponent<RescueGame>();
            var camera=new GameObject("Camera").AddComponent<Camera>();camera.transform.position=new Vector3(4,12,-5);camera.transform.LookAt(new Vector3(4,0,0));camera.orthographic=true;camera.orthographicSize=7;camera.backgroundColor=new Color(.08f,.1f,.15f);
            var light=new GameObject("Light").AddComponent<Light>();light.type=LightType.Directional;light.transform.rotation=Quaternion.Euler(60,30,0);
            const string path="Assets/Scenes/Rescue.unity";EditorSceneManager.SaveScene(scene,path);
            EditorBuildSettings.scenes=new[]{new EditorBuildSettingsScene(path,true)};
            PlayerSettings.companyName="NativeAgent";PlayerSettings.productName="CoopRescue";PlayerSettings.runInBackground=true;PlayerSettings.resizableWindow=true;PlayerSettings.defaultScreenWidth=960;PlayerSettings.defaultScreenHeight=640;
            PlayerSettings.SetScriptingBackend(BuildTargetGroup.Standalone,ScriptingImplementation.Mono2x);
            PlayerSettings.SetApiCompatibilityLevel(BuildTargetGroup.Standalone,ApiCompatibilityLevel.NET_Standard_2_0);
            var output=Environment.GetEnvironmentVariable("TM_BUILD_ROOT");if(string.IsNullOrEmpty(output))throw new Exception("Set TM_BUILD_ROOT");
            var report=BuildPipeline.BuildPlayer(new BuildPlayerOptions{scenes=new[]{path},locationPathName=Path.Combine(output,"CoopRescue.exe"),target=BuildTarget.StandaloneWindows64,options=BuildOptions.Development});
            if(report.summary.result!=BuildResult.Succeeded)throw new Exception("Teammate build "+report.summary.result);
            UnityEngine.Debug.Log("N23 actual Unity Mono build succeeded");
        }
    }
}
