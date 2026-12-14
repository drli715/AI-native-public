using System;
using System.Runtime.InteropServices;
using NativeAgent;
public static class PlannerBindingTest {
    public static void Run(){
        if(Marshal.SizeOf(typeof(PlannerConfig))!=568||Marshal.SizeOf(typeof(PlannerRequest))!=880||Marshal.SizeOf(typeof(PlannerProposal))!=344||Marshal.SizeOf(typeof(PlanOption))!=72)throw new Exception("planner layouts");
        if(Marshal.OffsetOf(typeof(PlannerRequest),"Option0").ToInt32()!=176||Marshal.OffsetOf(typeof(PlannerProposal),"Transport").ToInt32()!=160)throw new Exception("planner offsets");
        ulong h;var c=new PlannerConfig{StructSize=568};if(NativeMethods.na_planner_open(ref c,out h)!=7||h!=0)throw new Exception("planner consent");
        var q=new PlannerRequest{StructSize=880};var p=new PlannerProposal{StructSize=344};var info=new ModelInfo{StructSize=120};
        if(NativeMethods.na_planner_submit(0,0,0,ref q,out h)!=3||h!=0||NativeMethods.na_planner_get(0,0,ref p)!=3||NativeMethods.na_planner_review(0,0,0,0,ref p)!=3||NativeMethods.na_planner_cancel(0,0)!=3||NativeMethods.na_planner_release(0,0)!=3||NativeMethods.na_planner_get_info(0,ref info)!=3||NativeMethods.na_planner_close(0)!=3)throw new Exception("planner invalid handles");
        Console.WriteLine("C# planner 8 operations/layouts passed");
    }
}
