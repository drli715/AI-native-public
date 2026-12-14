using System;
using System.Threading;
using System.Threading.Tasks;
using NativeAgent;
public static class BoundedInferenceTest
{
    static int count;
    static void Check(bool v) { if(!v) throw new Exception("bounded inference check "+count); ++count; }
    public static void Main()
    {
        using(var work=new BoundedInference(2,-1,.5,1,8,100)) {
            for(ulong i=0;i<8;++i) Check(work.TrySubmit(new InferenceInput { Epoch=1,Entity=2,Observation=3,Request=i,X=i,Y=2,Z=4 }));
            Check(!work.TrySubmit(default(InferenceInput)) && work.Outstanding==8);
            Check(!work.TrySubmit(new InferenceInput { X=double.NaN }));
            GC.Collect(); GC.WaitForPendingFinalizers();
            int received=0; var deadline=DateTime.UtcNow.AddSeconds(4);
            while(received<8 && DateTime.UtcNow<deadline) {
                InferenceOutput output;
                if(work.TryTake(out output)) { Check(output.Input.Request==(ulong)received && output.Input.Epoch==1 && output.Input.Entity==2 && output.Input.Observation==3); Check(output.Prediction==2*received+1); ++received; }
                else Thread.Sleep(2);
            }
            Check(received==8 && work.Outstanding==0);
        }
        Check(BoundedInference.LiveWorkers==0);
        for(var i=0;i<32;++i) {
            var work=new BoundedInference(1,2,3,4,8,1000);
            Check(work.TrySubmit(new InferenceInput { X=1 }));
            var submit=Task.Run(()=> { for(int n=0;n<100;++n) work.TrySubmit(new InferenceInput { X=n }); });
            work.Dispose(); submit.Wait();
            Check(work.Outstanding==0 && !work.TrySubmit(default(InferenceInput)));
            work.Dispose();
        }
        Check(BoundedInference.LiveWorkers==0);
        Console.WriteLine("Bounded inference: "+count+" checks passed; actual worker results, capacity, copied identities, GC, dispose/submit races, zero workers");
    }
}
