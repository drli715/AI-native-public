using System;
using System.Runtime.InteropServices;
using System.Text;
namespace NPCGame {
    [StructLayout(LayoutKind.Sequential)] public struct Profile {public ulong id;public uint role,reserved;public double x,z;}
    [StructLayout(LayoutKind.Sequential,CharSet=CharSet.Ansi)] public struct Config {
        public uint size,version,permissions,features;public ulong instance,world,campaign,limit;
        [MarshalAs(UnmanagedType.ByValArray,SizeConst=4)]public Profile[] actors;
        [MarshalAs(UnmanagedType.ByValTStr,SizeConst=512)]public string directory;
    }
    [StructLayout(LayoutKind.Sequential)]public struct MemoryEvent {public uint size,kind;public ulong world,recipient,source,id,version;public int value;public uint reserved;}
    [Serializable,StructLayout(LayoutKind.Sequential)]public struct Memory {public uint size,role;public ulong id,version,lastEvent,actions;public int secret,publicCode;[MarshalAs(UnmanagedType.ByValArray,SizeConst=4)]public int[] trust;}
    [StructLayout(LayoutKind.Sequential)]public struct Observation {public uint size,danger;public ulong world,tick;[MarshalAs(UnmanagedType.ByValArray,SizeConst=4)]public double[] x;[MarshalAs(UnmanagedType.ByValArray,SizeConst=4)]public double[] z;}
    [Serializable,StructLayout(LayoutKind.Sequential)]public struct Decision {public uint size,kind;public ulong actor,action,world;public double x,z;}
    [Serializable,StructLayout(LayoutKind.Sequential)]public struct Stats {public uint size,liveDialogues;public ulong runtime,tick,actions,cancels,events,entries,journalBytes,checkpointBytes,traceEvents;}
    [Serializable,StructLayout(LayoutKind.Sequential)]public struct Dialogue {public uint size,state,status,line;public ulong actor,ticket,requestNs,cost;}
    [Serializable,StructLayout(LayoutKind.Sequential)]public struct DialogueStats {public uint size,provider,admitted,transmitted,liveTasks,reserved;public ulong cost,reservedCost,limit;}
    public static class Native {
        const string D="npc";
        [StructLayout(LayoutKind.Sequential)]struct ProcessCounters {public uint size,faults;public ulong peakWorkingSet,workingSet,peakPaged,paged,peakNonPaged,nonPaged,pagefile,peakPagefile;}
        [DllImport("psapi.dll",SetLastError=true)]static extern bool GetProcessMemoryInfo(IntPtr process,ref ProcessCounters counters,uint size);
        public static long WorkingSet(){var c=new ProcessCounters{size=(uint)Marshal.SizeOf(typeof(ProcessCounters))};if(!GetProcessMemoryInfo(new IntPtr(-1),ref c,c.size)||c.workingSet==0)throw new InvalidOperationException("Working set unavailable");return (long)c.workingSet;}
        [DllImport(D,CallingConvention=CallingConvention.Cdecl)]public static extern uint npc_version();
        [DllImport(D,CallingConvention=CallingConvention.Cdecl)]public static extern uint npc_preflight(ref Config c,StringBuilder gaps,uint cap);
        [DllImport(D,CallingConvention=CallingConvention.Cdecl)]public static extern uint npc_open(ref Config c,out ulong h);
        [DllImport(D,CallingConvention=CallingConvention.Cdecl)]public static extern uint npc_remember(ulong h,ref MemoryEvent e);
        [DllImport(D,CallingConvention=CallingConvention.Cdecl)]public static extern uint npc_recall(ulong h,ulong requester,ulong owner,ref Memory m);
        [DllImport(D,CallingConvention=CallingConvention.Cdecl)]public static extern uint npc_tick(ulong h,ref Observation o,[In,Out]Decision[] d);
        [DllImport(D,CallingConvention=CallingConvention.Cdecl)]public static extern uint npc_feedback(ulong h,ulong actor,ulong action,uint state);
        [DllImport(D,CallingConvention=CallingConvention.Cdecl)]public static extern uint npc_interrupt(ulong h,ulong actor,uint hold);
        [DllImport(D,CallingConvention=CallingConvention.Cdecl)]public static extern uint npc_checkpoint(ulong h);
        [DllImport(D,CallingConvention=CallingConvention.Cdecl,CharSet=CharSet.Ansi)]public static extern uint npc_dialogue_open(ulong h,uint provider,string path,uint timeout);
        [DllImport(D,CallingConvention=CallingConvention.Cdecl)]public static extern uint npc_dialogue_start(ulong h,ulong actor,out ulong ticket);
        [DllImport(D,CallingConvention=CallingConvention.Cdecl)]public static extern uint npc_dialogue_poll(ulong h,ulong ticket,ref Dialogue d);
        [DllImport(D,CallingConvention=CallingConvention.Cdecl)]public static extern uint npc_dialogue_cancel(ulong h,ulong ticket);
        [DllImport(D,CallingConvention=CallingConvention.Cdecl)]public static extern uint npc_dialogue_release(ulong h,ulong ticket);
        [DllImport(D,CallingConvention=CallingConvention.Cdecl)]public static extern uint npc_dialogue_get_stats(ulong h,ref DialogueStats s);
        [DllImport(D,CallingConvention=CallingConvention.Cdecl)]public static extern uint npc_get_stats(ulong h,ref Stats s);
        [DllImport(D,CallingConvention=CallingConvention.Cdecl,CharSet=CharSet.Ansi)]public static extern uint npc_export(ulong h,string path);
        [DllImport(D,CallingConvention=CallingConvention.Cdecl)]public static extern uint npc_close(ulong h);
        public static uint Size<T>(){return (uint)Marshal.SizeOf(typeof(T));}
        public static void Check(uint s){if(s!=0)throw new InvalidOperationException("NPC status "+s);}
        public static Memory Recall(ulong h,ulong id){var m=new Memory{size=Size<Memory>(),trust=new int[4]};Check(npc_recall(h,id,id,ref m));return m;}
        public static Stats Get(ulong h){var s=new Stats{size=Size<Stats>()};Check(npc_get_stats(h,ref s));return s;}
    }
}
