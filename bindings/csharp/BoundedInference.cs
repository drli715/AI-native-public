using System;
using System.Collections.Generic;
using System.Threading;

namespace NativeAgent
{
    // Value-only numerical CPU inference. No engine objects, callbacks, native pointers,
    // reflection or per-request Tasks cross this boundary. This is not an LLM backend.
    public struct InferenceInput
    {
        public ulong Epoch, Entity, Observation, Request;
        public double X, Y, Z;
    }
    public struct InferenceOutput
    {
        public InferenceInput Input;
        public double Prediction;
    }
    public sealed class BoundedInference : IDisposable
    {
        readonly object gate = new object();
        readonly Queue<InferenceInput> inputs = new Queue<InferenceInput>();
        readonly Queue<InferenceOutput> outputs = new Queue<InferenceOutput>();
        readonly Thread worker;
        readonly double x, y, z, bias;
        readonly int capacity, latencyMs;
        bool stopped;
        int outstanding;
        static int liveWorkers;
        public static int LiveWorkers { get { return Volatile.Read(ref liveWorkers); } }
        public int Outstanding { get { lock(gate) return outstanding; } }
        // latencyMs permits slow-backend fault injection without touching engine state.
        public BoundedInference(double wx, double wy, double wz, double b, int limit = 8, int latencyMs = 0)
        {
            if(limit < 1 || limit > 64 || latencyMs < 0 || latencyMs > 1000 ||
               !Finite(wx) || !Finite(wy) || !Finite(wz) || !Finite(b)) throw new ArgumentOutOfRangeException();
            x=wx; y=wy; z=wz; bias=b; capacity=limit; this.latencyMs=latencyMs;
            worker=new Thread(Run); worker.IsBackground=true; worker.Name="NativeAgent numeric inference";
            worker.Start();
        }
        static bool Finite(double value) { return !double.IsNaN(value) && !double.IsInfinity(value); }
        public bool TrySubmit(InferenceInput input)
        {
            if(!Finite(input.X) || !Finite(input.Y) || !Finite(input.Z)) return false;
            lock(gate) {
                if(stopped || outstanding >= capacity) return false;
                inputs.Enqueue(input); ++outstanding; Monitor.PulseAll(gate); return true;
            }
        }
        public bool TryTake(out InferenceOutput output)
        {
            lock(gate) {
                output=default(InferenceOutput);
                if(stopped || outputs.Count==0) return false;
                output=outputs.Dequeue(); --outstanding; return true;
            }
        }
        void Run()
        {
            Interlocked.Increment(ref liveWorkers);
            try {
                while(true) {
                    InferenceInput input;
                    lock(gate) {
                        while(!stopped && inputs.Count==0) Monitor.Wait(gate);
                        if(stopped) return;
                        input=inputs.Dequeue();
                        // Monitor.Wait is interruptible by Dispose, including injected latency.
                        if(latencyMs>0) {
                            var deadline=Environment.TickCount + latencyMs;
                            while(!stopped) {
                                var remaining=unchecked(deadline-Environment.TickCount);
                                if(remaining<=0) break;
                                Monitor.Wait(gate,remaining);
                            }
                            if(stopped) return;
                        }
                    }
                    var prediction=x*input.X+y*input.Y+z*input.Z+bias;
                    lock(gate) { if(!stopped) outputs.Enqueue(new InferenceOutput { Input=input,Prediction=prediction }); }
                }
            } finally { Interlocked.Decrement(ref liveWorkers); }
        }
        public void Dispose()
        {
            lock(gate) { stopped=true; inputs.Clear(); outputs.Clear(); outstanding=0; Monitor.PulseAll(gate); }
            // Never unload the owner while its worker could still run.
            if(Thread.CurrentThread==worker || !worker.Join(2000)) throw new InvalidOperationException("inference worker did not stop");
        }
    }
}
