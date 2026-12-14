using System;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using NativeAgent;
static unsafe class SchedulerBindingTest
{
    static void Require(bool value) { if(!value) throw new Exception("C# scheduler assertion"); }
    public static void Run()
    {
        Require(Marshal.SizeOf(typeof(SchedulerConfig))==48&&Marshal.SizeOf(typeof(ScheduleRequest))==1064&&Marshal.SizeOf(typeof(TaskInfo))==152);
        Require(Marshal.SizeOf(typeof(TaskWork))==1192&&Marshal.SizeOf(typeof(TaskResult))==1040&&Marshal.SizeOf(typeof(TaskCompletion))==1184&&Marshal.SizeOf(typeof(SchedulerStats))==80);
        Require(Marshal.OffsetOf(typeof(TaskWork),"Input").ToInt32()==168&&Marshal.OffsetOf(typeof(TaskCompletion),"Output").ToInt32()==160);
        var manifest=AdapterBindingTest.Manifest; manifest.Features|=64;
        var hc=new HostConfig { StructSize=16824,Manifest=manifest,EntityCount=1 }; var entity=(HostEntity*)hc.Entities; entity->EntityId=101; entity->EntityGeneration=1;
        using(var runtime=new NativeAgent.Runtime(2)) {
            var life=new Lifecycle(runtime); var host=life.Attach(hc); var session=life.Session(host,new SessionConfig { StructSize=24,Direction=2,Permissions=1 });
            var agent=life.Bind(session,new AgentBinding { StructSize=24,Permissions=1,EntityId=101,EntityGeneration=1 });
            ulong clock; NativeMethods.Check(NativeMethods.na_monotonic_ns(out clock));
            life.Observe(agent,new Observation { StructSize=1840,Protocol=new ProtocolVersion { Major=1 },Identity=life.AgentInfo(agent).Identity,Sequence=1,SampledMonotonicNs=clock,Permissions=1 });
            var scheduler=new Scheduler(runtime); var config=Scheduler.Defaults(2); scheduler.Open(host,ref config);
            NativeMethods.Check(NativeMethods.na_monotonic_ns(out clock));
            var request=new ScheduleRequest { StructSize=1064,Lane=0,Priority=1,InputSize=1024,ObservationSequence=1,DeadlineMonotonicNs=clock+5000000000UL,BudgetNs=500000000 };
            request.Input[0]=42; var task=scheduler.Submit(agent,ref request); request.Input[0]=255;
            Require(scheduler.Get(task).State==1);
            var workTask=Task.Run(()=> {
                var work=new TaskWork(); Require(scheduler.Claim(Scheduler.Wait,ref work)==0&&work.Input[0]==42&&work.Info.Task==task&&work.Lease!=task);
                Require(scheduler.CheckWork(work.Lease)==0);
                var wrong=new TaskCompletion(); Require(scheduler.Take(host,ref wrong)==13);
                var result=new TaskResult { StructSize=1040,OutputSize=1024 }; result.Output[0]=work.Input[0]; scheduler.Complete(work.Lease,ref result);
                Require(scheduler.CheckWork(work.Lease)==3); return true;
            });
            Require(workTask.Result&&scheduler.Get(task).State==3);
            var completion=new TaskCompletion(); Require(scheduler.Take(host,ref completion)==0&&completion.Info.Task==task&&completion.Output[0]==42);
            scheduler.Release(task); var cancelled=scheduler.Submit(agent,ref request); scheduler.Cancel(cancelled);
            Require(scheduler.Get(cancelled).State==6&&scheduler.Get(cancelled).ResultStatus==23); scheduler.Release(cancelled);
            Require(Marshal.SizeOf(typeof(ScheduleBatchRequest))==8592&&Marshal.SizeOf(typeof(ScheduleBatchResult))==9616);
            var batch=new ScheduleBatchRequest { StructSize=8592,Operation=1,Count=1 }; batch.Targets[0]=agent; *(ScheduleRequest*)batch.Requests=request;
            ScheduleBatchResult batchResult; Require(scheduler.Batch(ref batch,out batchResult)==0&&batchResult.Completed==1); var items=(ScheduleBatchItem*)batchResult.Items;
            var batchTask=items[0].Task; Require(items[0].Status==0&&batchTask!=0); scheduler.Cancel(batchTask);
            batch.Operation=3; batch.Targets[0]=batchTask; Require(scheduler.Batch(ref batch,out batchResult)==0);
            Require(scheduler.Stats(host).Outstanding==0); scheduler.Close(host); life.CloseSession(session); life.Detach(host);
        }
        Console.WriteLine("C# scheduler: seven layouts, eleven APIs, copied buffers, worker lease, owner thread and cancellation passed");
    }
}
