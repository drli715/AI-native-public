using System;
using System.Runtime.InteropServices;
namespace NativeAgent {
    [StructLayout(LayoutKind.Sequential)] public struct MemoryProposal {public uint StructSize,KeyId,Source,Reserved;public ulong ProposalId,SourceRevision,ExpectedVersion,WorldGeneration,ObservationSequence;public double Value;}
    [StructLayout(LayoutKind.Sequential)] public struct MemoryRule {public uint StructSize,KeyId,SourceMask,Reserved;public double Minimum,Maximum;}
    [StructLayout(LayoutKind.Sequential)] public struct MemoryReview {public uint StructSize,Decision,Duplicate,HasValue;public ulong Version,Sequence,ProposalId;public double Value;}
    [StructLayout(LayoutKind.Sequential)] public unsafe struct LearningSample {public fixed double Features[8];public double Target;}
    [StructLayout(LayoutKind.Sequential)] public unsafe struct LearningDataset {public uint StructSize,FeatureCount,SampleCount,Reserved;public ulong DatasetId;public fixed double Samples[576];}
    [StructLayout(LayoutKind.Sequential)] public unsafe struct WeightPackage {public uint StructSize,FormatVersion,FeatureCount,TrainerId;public ulong Version,ParentVersion,DatasetId,TrainingSteps;public fixed double Weights[8];public double Bias;public ulong Checksum;}
    [StructLayout(LayoutKind.Sequential)] public struct TrainingRequest {public uint StructSize,Epochs,Reserved0,Reserved1;public ulong TargetVersion;public double LearningRate,L2;public WeightPackage Initial;public LearningDataset Training;}
    [StructLayout(LayoutKind.Sequential)] public struct WeightsConfig {public uint StructSize,MaxVersions,MaxLeases,Reserved;public double MaxMse,MinImprovement;public LearningDataset Evaluation;}
    [StructLayout(LayoutKind.Sequential)] public struct WeightReport {public uint StructSize,Accepted,SampleCount,Reserved;public ulong Version,ParentVersion,EvaluationDatasetId;public double Mse,ParentMse;}
    [StructLayout(LayoutKind.Sequential)] public struct WeightsInfo {public uint StructSize,Versions,Leases,Reserved;public ulong Generation,ActiveVersion,PreviousVersion;}
    [StructLayout(LayoutKind.Sequential)] public unsafe struct WeightInput {public uint StructSize,FeatureCount;public fixed double Features[8];}
    [StructLayout(LayoutKind.Sequential)] public struct WeightOutput {public uint StructSize,Reserved;public ulong Version,Generation;public double Value;}
    public static partial class NativeMethods {
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_memory_review_proposal(ulong runtime,ulong agent,ref MemoryProposal proposal,ref MemoryRule rule,uint decision,ref MemoryReview result);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_memory_revoke_proposal(ulong runtime,ulong agent,uint key,ulong id,ulong expected,ref MemoryReview result);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_memory_get_review(ulong runtime,ulong agent,uint key,ref MemoryReview result);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_trainer_train(ref TrainingRequest request,out WeightPackage result);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_weights_seal(ref WeightPackage package);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_weights_open(ref WeightsConfig config,out ulong weights);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_weights_register(ulong weights,ref WeightPackage package,ref WeightReport report);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_weights_activate(ulong weights,ulong version,ulong expected,ref WeightsInfo info);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_weights_rollback(ulong weights,ulong expected,ref WeightsInfo info);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_weights_acquire(ulong weights,out ulong lease);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_weights_predict(ulong weights,ulong lease,ref WeightInput input,ref WeightOutput output);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_weights_release(ulong weights,ulong lease);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_weights_get_info(ulong weights,ref WeightsInfo info);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_weights_get_package(ulong weights,ulong version,ref WeightPackage package);
        [DllImport(Library,CallingConvention=CallingConvention.Cdecl)] public static extern uint na_weights_close(ulong weights);
    }
    public sealed class Learning {
        public static WeightPackage Seal(WeightPackage p){NativeMethods.Check(NativeMethods.na_weights_seal(ref p));return p;}
        public static WeightPackage Train(TrainingRequest q){WeightPackage p;NativeMethods.Check(NativeMethods.na_trainer_train(ref q,out p));return p;}
        public static ulong Open(WeightsConfig q){ulong h;NativeMethods.Check(NativeMethods.na_weights_open(ref q,out h));return h;}
        public static WeightReport Add(ulong h,WeightPackage p){var r=new WeightReport{StructSize=(uint)Marshal.SizeOf(typeof(WeightReport))};NativeMethods.Check(NativeMethods.na_weights_register(h,ref p,ref r));return r;}
        public static WeightsInfo Activate(ulong h,ulong v,ulong g){var r=new WeightsInfo{StructSize=(uint)Marshal.SizeOf(typeof(WeightsInfo))};NativeMethods.Check(NativeMethods.na_weights_activate(h,v,g,ref r));return r;}
        public static WeightsInfo Rollback(ulong h,ulong g){var r=new WeightsInfo{StructSize=(uint)Marshal.SizeOf(typeof(WeightsInfo))};NativeMethods.Check(NativeMethods.na_weights_rollback(h,g,ref r));return r;}
        public static ulong Acquire(ulong h){ulong l;NativeMethods.Check(NativeMethods.na_weights_acquire(h,out l));return l;}
        public static WeightOutput Predict(ulong h,ulong l,WeightInput x){var r=new WeightOutput{StructSize=(uint)Marshal.SizeOf(typeof(WeightOutput))};NativeMethods.Check(NativeMethods.na_weights_predict(h,l,ref x,ref r));return r;}
        public static void Release(ulong h,ulong l){NativeMethods.Check(NativeMethods.na_weights_release(h,l));}
        public static void Close(ulong h){NativeMethods.Check(NativeMethods.na_weights_close(h));}
        public static WeightsInfo Info(ulong h){var r=new WeightsInfo{StructSize=(uint)Marshal.SizeOf(typeof(WeightsInfo))};NativeMethods.Check(NativeMethods.na_weights_get_info(h,ref r));return r;}
        public static WeightPackage Package(ulong h,ulong v){var r=new WeightPackage{StructSize=(uint)Marshal.SizeOf(typeof(WeightPackage))};NativeMethods.Check(NativeMethods.na_weights_get_package(h,v,ref r));return r;}
        public static MemoryReview Review(ulong rt,ulong a,MemoryProposal p,MemoryRule rule,uint decision){var r=new MemoryReview{StructSize=(uint)Marshal.SizeOf(typeof(MemoryReview))};NativeMethods.Check(NativeMethods.na_memory_review_proposal(rt,a,ref p,ref rule,decision,ref r));return r;}
        public static MemoryReview Revoke(ulong rt,ulong a,uint key,ulong id,ulong expected){var r=new MemoryReview{StructSize=(uint)Marshal.SizeOf(typeof(MemoryReview))};NativeMethods.Check(NativeMethods.na_memory_revoke_proposal(rt,a,key,id,expected,ref r));return r;}
        public static MemoryReview Memory(ulong rt,ulong a,uint key){var r=new MemoryReview{StructSize=(uint)Marshal.SizeOf(typeof(MemoryReview))};NativeMethods.Check(NativeMethods.na_memory_get_review(rt,a,key,ref r));return r;}
    }
}
