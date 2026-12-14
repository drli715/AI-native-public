using System;
using System.Runtime.InteropServices;
using NativeAgent;
public static class ModelBindingTest {
    public static void Run() {
        if(Marshal.SizeOf(typeof(ModelConfig))!=552||Marshal.SizeOf(typeof(ModelRequest))!=1184||Marshal.SizeOf(typeof(ModelResult))!=184||Marshal.SizeOf(typeof(ModelInfo))!=120)throw new Exception("model layouts");
        if(Marshal.OffsetOf(typeof(ModelRequest),"Features").ToInt32()!=608||Marshal.OffsetOf(typeof(ModelResult),"ResponseId").ToInt32()!=88)throw new Exception("model offsets");
        var config=new ModelConfig{StructSize=552,Provider=0};ulong h;
        if(NativeMethods.na_model_open(ref config,out h)!=1||h!=0)throw new Exception("model validation");
        var result=new ModelResult{StructSize=184};if(NativeMethods.na_model_get(0,0,ref result)!=3||NativeMethods.na_model_cancel(0,0)!=3||NativeMethods.na_model_release(0,0)!=3||NativeMethods.na_model_close(0)!=3)throw new Exception("model invalid handles");
        var info=new ModelInfo{StructSize=120};if(NativeMethods.na_model_get_info(0,ref info)!=3)throw new Exception("model info");
        var request=new ModelRequest{StructSize=1184};if(NativeMethods.na_model_submit(0,ref request,null,0,out h)!=3)throw new Exception("model submit");
        Console.WriteLine("C# native model ABI validation passed");
    }
}
