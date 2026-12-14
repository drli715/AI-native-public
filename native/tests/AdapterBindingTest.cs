using System;
using System.Runtime.InteropServices;
using NativeAgent;
static unsafe class AdapterBindingTest
{
    public static AdapterManifest Manifest;
    static void Require(bool condition) { if(!condition) throw new Exception("C# adapter ABI check failed"); }
    static void Name(byte* destination,string value) { for(int i=0;i<64;++i) destination[i]=0; for(int i=0;i<value.Length;++i) destination[i]=(byte)value[i]; }
    public static void Run()
    {
        Require(Marshal.SizeOf(typeof(CommandMapping))==1632 && Marshal.SizeOf(typeof(ObservationMapping))==144 && Marshal.SizeOf(typeof(DirectionRequirement))==72);
        Require(Marshal.SizeOf(typeof(AdapterManifest))==15768 && Marshal.SizeOf(typeof(AdapterReport))==5392 && Marshal.SizeOf(typeof(AdapterGap))==168);
        Require(Marshal.SizeOf(typeof(AdapterRequest))==1928 && Marshal.SizeOf(typeof(CommandPacket))==2000 && Marshal.SizeOf(typeof(CommandReply))==1848 && Marshal.SizeOf(typeof(AdapterResponse))==1864);
        Require(Marshal.OffsetOf(typeof(AdapterManifest),"Mappings").ToInt32()==408 && Marshal.OffsetOf(typeof(CommandPacket),"Parameters").ToInt32()==272);
        var manifest=new AdapterManifest { StructSize=15768,SchemaMajor=1,ObservationCount=1,RequirementCount=1,Directions=2,Features=7,GrantedPermissions=1,TransportKind=1,HostId=1,InstanceId=2,WorldGeneration=3,MaxObservationAgeNs=1000000000,CoordinateScale=1 };
        Name(manifest.AdapterId,"csharp_adapter"); Name(manifest.GameBuild,"binding-fixture-1"); Name(manifest.HostProtocol,"NAP1"); Name(manifest.ObserveCommand,"inspect"); Name(manifest.CoordinateFrame,"non_spatial");
        var observation=(ObservationMapping*)manifest.Observations;
        Name(observation->Source,"counter"); Name(observation->Target,"score"); observation->Kind=2; observation->Permissions=1; observation->Required=1;
        var requirement=(DirectionRequirement*)manifest.Requirements; Name(requirement->Capability,"counter.change"); requirement->Directions=2;
        var mapping=new CommandMapping { Directions=2,Capability=new Capability { StructSize=920,ParameterCount=1,RequiredPermissions=1,SupportsQuery=1 } };
        Name(mapping.Capability.Name,"counter.change"); Name(mapping.ExecuteCommand,"apply"); Name(mapping.QueryCommand,"lookup"); Name(mapping.ArgumentNames,"amount");
        var spec=(ParameterSpec*)mapping.Capability.Parameters; Name(spec->Name,"delta"); spec->Kind=2; spec->Required=1; spec->IntegerMin=-10; spec->IntegerMax=10;
        NativeMethods.Check(NativeMethods.na_adapter_add_mapping(ref manifest,ref mapping));
        Manifest=manifest;
        var report=new AdapterReport { StructSize=5392 }; NativeMethods.Check(NativeMethods.na_adapter_preflight(ref manifest,2,ref report)); Require(report.Ready==1);
        ulong now; NativeMethods.Check(NativeMethods.na_monotonic_ns(out now));
        var identity=new Identity { HostId=1,InstanceId=2,WorldGeneration=3,SessionId=4,AgentId=5 };
        var context=new ValidationContext { StructSize=600,Identity=identity,GrantedPermissions=1,AgentAlive=1,NowMonotonicNs=now,ObservationSequence=1 };
        var request=new AdapterRequest { StructSize=1928,Operation=2,Direction=2,RequestId=9,DeadlineMonotonicNs=now+30000000000UL,Action=new NativeAction { StructSize=1896,Protocol=new ProtocolVersion { Major=1 },Identity=identity,ActionId=7,ObservationSequence=1,DeadlineMonotonicNs=now+30000000000UL,ParameterCount=1 } };
        Name(request.Action.Capability,"counter.change"); var parameter=(Parameter*)request.Action.Parameters; Name(parameter->Name,"delta"); parameter->Value.Kind=2; parameter->Value.Integer=1;
        var packet=new CommandPacket { StructSize=2000 }; NativeMethods.Check(NativeMethods.na_adapter_prepare(ref manifest,ref request,ref context,ref packet));
        Require(packet.Command[0]=='a' && packet.Parameters[0]=='a');
        var reply=new CommandReply { StructSize=1848,State=3,Confirmed=1,Identity=identity,RequestId=packet.RequestId,ActionId=packet.ActionId };
        var response=new AdapterResponse { StructSize=1864 }; NativeMethods.Check(NativeMethods.na_adapter_complete(ref manifest,ref packet,ref reply,ref context,ref response)); Require(response.OutcomeKnown==1);
        reply.RequestId++; Require(NativeMethods.na_adapter_complete(ref manifest,ref packet,ref reply,ref context,ref response)==1 && response.State==7);
        Console.WriteLine("C# adapter ABI: 10 layouts, offsets, registration, preflight, mapping and unknown-result validation passed");
    }
}
