using System;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using NativeAgent;
class CSharpBindingTest
{
    static void Require(bool value) { if (!value) throw new Exception("C# ABI assertion failed"); }
    static void Size(Type type, int expected) { Require(Marshal.SizeOf(type)==expected); }
    static int Main(string[] args)
    {
        try { return Run(args); }
        catch(AggregateException error) {
            foreach(var inner in error.Flatten().InnerExceptions) {
                var native=inner as NativeStatusException;
                Console.Error.WriteLine(native==null ? inner.GetType().FullName : "native status="+native.Status);
            }
            return 1;
        }
        catch(Exception error) { Console.Error.WriteLine(error.GetType().FullName); return 1; }
    }
    static unsafe int Run(string[] args)
    {
        Size(typeof(RuntimeConfig),16); Size(typeof(RuntimeInfo),16); Size(typeof(ProtocolVersion),16);
        Size(typeof(Value),152); Size(typeof(Parameter),216); Size(typeof(ParameterSpec),104);
        Size(typeof(Capability),920); Size(typeof(NativeAction),1896); Size(typeof(Observation),1840); Size(typeof(ValidationContext),600);
        Require(Marshal.OffsetOf(typeof(NativeAction),"Parameters").ToInt32()==168);
        Require(args.Length==1 && NativeMethods.Version()==args[0]);
        AdapterBindingTest.Run();
        CooperationBindingTest.Run();
        CooperationBindingTest.Run();
        ActionBindingTest.Run();
        PerceptionBindingTest.Run();
        LifecycleBindingTest.Run();
        MemoryBindingTest.Run();
        SchedulerBindingTest.Run();
        DebugBindingTest.Run();
        PolicyBindingTest.Run();
        PolicyBindingTest.Run();
        ModelBindingTest.Run();
        PlannerBindingTest.Run();
        LearningBindingTest.Run();
        RecoveryBindingTest.Run();
        SchedulerBindingTest.Run();
        var runtime=new NativeAgent.Runtime(8);
        using(runtime) {
            Require(runtime.Info().Capacity==8);
            Parallel.For(0,400,new ParallelOptions { MaxDegreeOfParallelism=8 },i=> { var agent=runtime.Reserve(); Require(runtime.Active(agent)); runtime.Release(agent); Require(!runtime.Active(agent)); });
            var full=new ulong[8];
            for(int i=0;i<8;++i) full[i]=runtime.Reserve();
            bool rejected=false;
            try { runtime.Reserve(); } catch(NativeStatusException error) { Require(error.Status==4); rejected=true; }
            Require(rejected);
            foreach(var agent in full) runtime.Release(agent);
        }
        try { runtime.Reserve(); return 1; } catch(NativeStatusException error) { Require(error.Status==3); }
        var version=new ProtocolVersion { Major=2 };
        Require(NativeMethods.na_validate_protocol(ref version)==2);
        var identity=new Identity { HostId=1,InstanceId=2,WorldGeneration=3,SessionId=4,AgentId=5 };
        var ctx=new ValidationContext { StructSize=600,Identity=identity,AgentAlive=1,GrantedPermissions=1,NowMonotonicNs=10,ObservationSequence=1 };
        var cap=new Capability { StructSize=920,RequiredPermissions=1 };
        cap.Name[0]=(byte)'a';
        var action=new NativeAction { StructSize=1896,Protocol=new ProtocolVersion { Major=1 },Identity=identity,ActionId=1,ObservationSequence=1,DeadlineMonotonicNs=11 };
        action.Capability[0]=(byte)'a';
        Require(NativeMethods.na_validate_action(ref action,ref cap,ref ctx)==0);
        ctx.GrantedPermissions=2;
        Require(NativeMethods.na_validate_action(ref action,ref cap,ref ctx)==7);
        Console.WriteLine("C# P/Invoke: locked layouts, 8-worker/400 roundtrips, ninth-slot rejection=4, action validation and disposal passed");
        return 0;
    }
}
