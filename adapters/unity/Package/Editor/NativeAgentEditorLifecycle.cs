using NativeAgent.Unity;
using UnityEditor;
namespace NativeAgent.Unity.Editor
{
    [InitializeOnLoad]
    public static class NativeAgentEditorLifecycle
    {
        static NativeAgentEditorLifecycle()
        {
            AssemblyReloadEvents.beforeAssemblyReload+=NativeAgentActor.CloseAll;
            EditorApplication.quitting+=NativeAgentActor.CloseAll;
            EditorApplication.playModeStateChanged+=state=> {
                if(state==PlayModeStateChange.ExitingPlayMode) NativeAgentActor.CloseAll();
            };
        }
    }
}
