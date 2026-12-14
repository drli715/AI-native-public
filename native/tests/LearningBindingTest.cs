using System;
using System.Runtime.InteropServices;
using NativeAgent;
public static unsafe class LearningBindingTest {
    static void Require(bool b){if(!b)throw new Exception("C# learning acceptance");}
    public static void Run(){
        Require(Marshal.SizeOf(typeof(MemoryProposal))==64&&Marshal.SizeOf(typeof(MemoryRule))==32&&Marshal.SizeOf(typeof(MemoryReview))==48);
        Require(Marshal.SizeOf(typeof(WeightPackage))==128&&Marshal.SizeOf(typeof(LearningDataset))==4632&&Marshal.SizeOf(typeof(TrainingRequest))==4800&&Marshal.SizeOf(typeof(WeightsConfig))==4664);
        Require(Marshal.SizeOf(typeof(WeightReport))==56&&Marshal.SizeOf(typeof(WeightsInfo))==40&&Marshal.SizeOf(typeof(WeightInput))==72&&Marshal.SizeOf(typeof(WeightOutput))==32);
        var p=Learning.Seal(new WeightPackage{StructSize=128,FormatVersion=1,FeatureCount=1,Version=1,DatasetId=1});
        var train=new LearningDataset{StructSize=4632,FeatureCount=1,SampleCount=2,DatasetId=2};train.Samples[0]=-0.5;train.Samples[8]=-0.5;train.Samples[9]=0.5;train.Samples[17]=0.5;
        var eval=train;eval.DatasetId=3;eval.Samples[0]=-0.6;eval.Samples[8]=-0.6;eval.Samples[9]=0.6;eval.Samples[17]=0.6;
        var c=new WeightsConfig{StructSize=4664,MaxVersions=4,MaxLeases=4,MaxMse=2,MinImprovement=0.01,Evaluation=eval};var h=Learning.Open(c);var before=Learning.Add(h,p);Require(before.Accepted==1);var s=Learning.Activate(h,1,0);var old=Learning.Acquire(h);
        var q=new TrainingRequest{StructSize=4800,Epochs=1000,TargetVersion=2,LearningRate=0.02,Initial=p,Training=train};var updated=Learning.Train(q);var after=Learning.Add(h,updated);Require(after.Mse<0.001&&after.ParentMse>0.1&&updated.TrainingSteps==2000);
        s=Learning.Activate(h,2,s.Generation);var fresh=Learning.Acquire(h);var x=new WeightInput{StructSize=72,FeatureCount=1};x.Features[0]=0.7;
        Require(Learning.Predict(h,old,x).Value==0&&Math.Abs(Learning.Predict(h,fresh,x).Value-0.7)<0.001);s=Learning.Rollback(h,s.Generation);Require(s.ActiveVersion==1&&Learning.Info(h).Versions==2&&Learning.Package(h,2).Checksum==updated.Checksum);
        Require(NativeMethods.na_weights_close(h)==17);Learning.Release(h,old);Learning.Release(h,fresh);Learning.Close(h);
        var m=new MemoryProposal{StructSize=64,KeyId=1,Source=3,ProposalId=1,SourceRevision=1,WorldGeneration=1,ObservationSequence=1};var rule=new MemoryRule{StructSize=32,KeyId=1,SourceMask=4,Minimum=0,Maximum=1};var r=new MemoryReview{StructSize=48};
        Require(NativeMethods.na_memory_review_proposal(0,0,ref m,ref rule,1,ref r)==3&&NativeMethods.na_memory_revoke_proposal(0,0,1,1,0,ref r)==3&&NativeMethods.na_memory_get_review(0,0,1,ref r)==3);
        Console.WriteLine("C# learning: 15 operations, real training, version pins and rollback passed");
    }
}
