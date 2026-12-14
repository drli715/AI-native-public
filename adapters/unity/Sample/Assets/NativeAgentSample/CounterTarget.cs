using UnityEngine;
using NativeAgent.Unity;
namespace NativeAgentSample
{
    public sealed class CounterTarget : MonoBehaviour, INativeAgentInteractable
    {
        public int Count = 41;
        public bool Interact(GameObject actor) { if(actor==null) return false; ++Count; return true; }
    }
}
