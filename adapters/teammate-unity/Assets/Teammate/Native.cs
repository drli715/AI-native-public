using System;
using System.Runtime.InteropServices;
using System.Text;
namespace TeammateGame {
    [StructLayout(LayoutKind.Sequential)] public struct Config {
        public uint size,version,permissions,features; public ulong instance,world,actionLimit;public uint cooperative,reserved;
        public static Config Create(ulong id,bool coop){return new Config{size=(uint)Marshal.SizeOf(typeof(Config)),version=1,permissions=3,features=111,instance=id,world=id,actionLimit=720,cooperative=coop?1u:0u};}
    }
    [StructLayout(LayoutKind.Sequential)] public struct Intent {public uint size,mode;public ulong world,id,expiresTick;public double x,z;}
    [StructLayout(LayoutKind.Sequential)] public struct Observation {public uint size,online,resource,reserved;public ulong world,tick;public double selfX,selfZ,leaderX,leaderZ,resourceX,resourceZ,exitX,exitZ;}
    [StructLayout(LayoutKind.Sequential)] public struct Decision {public uint size,kind,mode,reserved;public ulong world,action,intent,lease,decisionNs;public double x,z;}
    [StructLayout(LayoutKind.Sequential)] public struct Stats {public uint size,mode,online,paused;public ulong runtime,host,leader,companion,world,actions,cancels,messages,claims,unknown,intent,lastTick,activeAction,traceEvents;}
    public static class Native {
        const string Dll="teammate";
        [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)]public static extern uint tm_version();
        [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)]public static extern uint tm_preflight(ref Config c,StringBuilder gaps,uint capacity);
        [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)]public static extern uint tm_open(ref Config c,out ulong h);
        [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)]public static extern uint tm_command(ulong h,ref Intent i);
        [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)]public static extern uint tm_step(ulong h,ref Observation o,ref Decision d);
        [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)]public static extern uint tm_feedback(ulong h,ulong action,uint state);
        [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)]public static extern uint tm_presence(ulong h,uint online);
        [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)]public static extern uint tm_pause(ulong h,uint paused);
        [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)]public static extern uint tm_get_stats(ulong h,ref Stats s);
        [DllImport(Dll,CallingConvention=CallingConvention.Cdecl,CharSet=CharSet.Ansi)]public static extern uint tm_export(ulong h,string path);
        [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)]public static extern uint tm_close(ulong h);
        public static void Check(uint status){if(status!=0)throw new InvalidOperationException("Teammate status "+status);}
        public static uint Size<T>(){return (uint)Marshal.SizeOf(typeof(T));}
        public static Stats Get(ulong h){var s=new Stats{size=Size<Stats>()};Check(tm_get_stats(h,ref s));return s;}
    }
}
