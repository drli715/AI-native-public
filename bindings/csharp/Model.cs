using System;
using System.Runtime.InteropServices;
namespace NativeAgent {
    [StructLayout(LayoutKind.Sequential)] public unsafe struct ModelConfig {
        public uint StructSize,Provider,QueueCapacity,MaxRequests,TimeoutMs,MaxOutputTokens,Reserved0,Reserved1;
        public ulong MaxCostMicroCny; public fixed byte CredentialFile[512];
    }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct ModelRequest {
        public uint StructSize,CandidateCount,FeatureCount,ImageBytes;
        public ulong ObservationSequence,DeadlineMonotonicNs; public fixed byte Instruction[512];
        public fixed long CandidateIds[8]; public fixed double Features[64]; public fixed double Observation[8];
    }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct ModelResult {
        public uint StructSize,State,ResultStatus,HttpStatus,InputTokens,OutputTokens,CachedTokens,OutcomeUnknown;
        public long CandidateId; public ulong ObservationSequence,QueueNs,RequestNs,TotalNs,ReservedMicroCny,CostMicroCny;
        public fixed byte ResponseId[96];
    }
    [StructLayout(LayoutKind.Sequential)] public unsafe struct ModelInfo {
        public uint StructSize,Provider,LiveTasks,Running,Admitted,Transmitted,Completed,MaxRequests;
        public ulong ReservedMicroCny,CostMicroCny,MaxCostMicroCny; public fixed byte Model[64];
    }
    public static partial class NativeMethods {
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_model_open(ref ModelConfig config,out ulong model);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_model_submit(ulong model,ref ModelRequest request,byte[] image,uint size,out ulong task);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_model_get(ulong model,ulong task,ref ModelResult result);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_model_cancel(ulong model,ulong task);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_model_release(ulong model,ulong task);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_model_get_info(ulong model,ref ModelInfo info);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_model_close(ulong model);
    }
    public sealed class Models {
        public ulong Open(ModelConfig config) {ulong h;NativeMethods.Check(NativeMethods.na_model_open(ref config,out h));return h;}
        public ulong Submit(ulong model,ModelRequest request,byte[] image) {ulong t;NativeMethods.Check(NativeMethods.na_model_submit(model,ref request,image,(uint)(image==null?0:image.Length),out t));return t;}
        public ModelResult Get(ulong model,ulong task) {var r=new ModelResult{StructSize=(uint)Marshal.SizeOf(typeof(ModelResult))};NativeMethods.Check(NativeMethods.na_model_get(model,task,ref r));return r;}
        public ModelInfo Info(ulong model) {var r=new ModelInfo{StructSize=(uint)Marshal.SizeOf(typeof(ModelInfo))};NativeMethods.Check(NativeMethods.na_model_get_info(model,ref r));return r;}
        public void Cancel(ulong model,ulong task) {NativeMethods.Check(NativeMethods.na_model_cancel(model,task));}
        public void Release(ulong model,ulong task) {NativeMethods.Check(NativeMethods.na_model_release(model,task));}
        public void Close(ulong model) {NativeMethods.Check(NativeMethods.na_model_close(model));}
    }
}
