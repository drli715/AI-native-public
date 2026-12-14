"""Compare the same approved development PNG/prompt through urllib and WinHTTP."""
import argparse
import base64
import ctypes as C
from ctypes import wintypes as W
import hashlib
import json
from pathlib import Path
import re
import threading
import time
import urllib.request
from probe_temporal_models import credential
from visual_budget import reserve


def winhttp(body,key,http2=False):
    api=C.WinDLL("winhttp",use_last_error=True)
    specs={"WinHttpOpen":([W.LPCWSTR,W.DWORD,W.LPCWSTR,W.LPCWSTR,W.DWORD],W.HANDLE),
        "WinHttpConnect":([W.HANDLE,W.LPCWSTR,W.WORD,W.DWORD],W.HANDLE),
        "WinHttpOpenRequest":([W.HANDLE,W.LPCWSTR,W.LPCWSTR,W.LPCWSTR,W.LPCWSTR,C.c_void_p,W.DWORD],W.HANDLE),
        "WinHttpSetOption":([W.HANDLE,W.DWORD,C.c_void_p,W.DWORD],W.BOOL),
        "WinHttpSetTimeouts":([W.HANDLE,C.c_int,C.c_int,C.c_int,C.c_int],W.BOOL),
        "WinHttpAddRequestHeaders":([W.HANDLE,W.LPCWSTR,W.DWORD,W.DWORD],W.BOOL),
        "WinHttpSendRequest":([W.HANDLE,W.LPCWSTR,W.DWORD,C.c_void_p,W.DWORD,W.DWORD,C.c_size_t],W.BOOL),
        "WinHttpReceiveResponse":([W.HANDLE,C.c_void_p],W.BOOL),
        "WinHttpQueryHeaders":([W.HANDLE,W.DWORD,W.LPCWSTR,C.c_void_p,C.POINTER(W.DWORD),C.c_void_p],W.BOOL),
        "WinHttpReadData":([W.HANDLE,C.c_void_p,W.DWORD,C.POINTER(W.DWORD)],W.BOOL),
        "WinHttpCloseHandle":([W.HANDLE],W.BOOL)}
    for name,(args,result) in specs.items():
        fn=getattr(api,name);fn.argtypes=args;fn.restype=result
    def ok(value):
        if not value:raise OSError(C.get_last_error())
        return value
    handles=[];request=[None];lock=threading.Lock();timer=None;stages={}
    def close_request():
        with lock:
            if request[0]:api.WinHttpCloseHandle(request[0]);request[0]=None
    started=time.perf_counter()
    try:
        session=ok(api.WinHttpOpen("VelorenVision/0.1",1,None,None,0));handles.append(session)
        tls=W.DWORD(0x800);ok(api.WinHttpSetOption(session,84,C.byref(tls),4))
        ok(api.WinHttpSetTimeouts(session,15000,15000,15000,15000))
        if http2:
            flag=W.DWORD(1);ok(api.WinHttpSetOption(session,133,C.byref(flag),4))
        connection=ok(api.WinHttpConnect(session,"maas.qianwenaiapi.com",443,0));handles.append(connection)
        req=ok(api.WinHttpOpenRequest(connection,"POST","/compatible-mode/v1/chat/completions",None,None,None,0x800000))
        request[0]=req
        timer=threading.Timer(15,close_request);timer.start()
        disabled=W.DWORD(7);ok(api.WinHttpSetOption(req,63,C.byref(disabled),4))
        header=C.create_unicode_buffer("Content-Type: application/json\r\nAuthorization: Bearer "+key+"\r\n")
        ok(api.WinHttpAddRequestHeaders(req,header,len(header.value),0xa0000000))
        C.memset(header,0,C.sizeof(header))
        payload=C.create_string_buffer(body)
        ok(api.WinHttpSendRequest(req,None,0,payload,len(body),len(body),0))
        stages["sent_seconds"]=time.perf_counter()-started
        ok(api.WinHttpReceiveResponse(req,None))
        stages["received_headers_seconds"]=time.perf_counter()-started
        status=W.DWORD();length=W.DWORD(4)
        ok(api.WinHttpQueryHeaders(req,19|0x20000000,None,C.byref(status),C.byref(length),None))
        result=bytearray()
        while True:
            buffer=C.create_string_buffer(2048);count=W.DWORD()
            ok(api.WinHttpReadData(req,buffer,2048,C.byref(count)))
            if not count.value:break
            result.extend(buffer.raw[:count.value]);assert len(result)<=16384
        assert status.value==200
        return json.loads(result),stages
    finally:
        if timer:timer.cancel();timer.join()
        close_request()
        for handle in reversed(handles):api.WinHttpCloseHandle(handle)


def main():
    parser=argparse.ArgumentParser();parser.add_argument("--evidence",type=Path,required=True)
    args=parser.parse_args();root=Path(__file__).resolve().parents[2];folder=args.evidence.resolve()
    assert (folder/"PLAN.md").is_file()
    sample=json.loads((root/"runs/veloren/V07/local-066-exact-flash-fields/samples.json").read_text())["samples"][0]
    png=Path(sample["image"]).read_bytes();assert hashlib.sha256(png).hexdigest()==sample["image_sha256"]
    prompt=json.loads(re.search(r'const PROMPT: &str = (".*");',(root/"adapters/veloren/vision/src/lib.rs").read_text()).group(1))
    body=json.dumps({"model":"qwen3.5-flash","temperature":0,"max_tokens":768,"enable_thinking":False,
        "response_format":{"type":"json_object"},"messages":[{"role":"system","content":prompt},
        {"role":"user","content":[{"type":"text","text":"Report only visible target objects in this CURRENT game image. Coordinates0..1000 within this image. Vital state is not observable."},
        {"type":"image_url","image_url":{"url":"data:image/png;base64,"+base64.b64encode(png).decode()}}]}]},sort_keys=True,separators=(",",":")).encode()
    reserve(root/"runs/veloren/V07/model-budget.json",folder.name,3)
    key=credential(root);assert key
    with (folder/"results.jsonl").open("x",encoding="utf-8") as out:
        for mode in ["urllib","winhttp","winhttp_http2"]:
            started=time.perf_counter();row={"transport":mode,"sample_id":sample["id"],"requests":1,"reserved_micro_cny":24000}
            try:
                if mode=="urllib":
                    request=urllib.request.Request("https://maas.qianwenaiapi.com/compatible-mode/v1/chat/completions",data=body,
                        headers={"Authorization":"Bearer "+key,"Content-Type":"application/json"},method="POST")
                    with urllib.request.urlopen(request,timeout=15) as response:reply=json.loads(response.read(16385))
                else:
                    reply,stages=winhttp(body,key,mode.endswith("http2"));row.update(stages)
                row.update({"content":reply["choices"][0]["message"].get("content"),"usage":reply.get("usage")})
            except Exception as error:row["error_type"]=type(error).__name__
            row["elapsed_seconds"]=time.perf_counter()-started
            out.write(json.dumps(row)+"\n");out.flush()
            print(json.dumps({k:v for k,v in row.items() if k not in ["content","usage"]}),flush=True)


if __name__=="__main__":main()
