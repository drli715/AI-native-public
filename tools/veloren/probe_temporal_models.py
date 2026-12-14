"""Bounded development-only two-frame probe; not a game runtime dependency."""
import argparse
import base64
import json
import os
from pathlib import Path
import time
import urllib.request
import urllib.error
import io
from visual_budget import reserve


def credential(root):
    key=os.environ.get("QWEN_API_KEY") or os.environ.get("DASHSCOPE_API_KEY")
    if key:return key
    values={}
    for line in (root/".env").read_text(encoding="utf-8-sig").splitlines():
        if "=" in line:
            name,value=line.split("=",1)
            if name.strip() in ["QWEN_API_KEY","DASHSCOPE_API_KEY"]:
                values[name.strip()]=value.strip().strip("'\"")
    return values.get("QWEN_API_KEY") or values.get("DASHSCOPE_API_KEY")


def main():
    parser=argparse.ArgumentParser();parser.add_argument("--evidence",type=Path,required=True)
    parser.add_argument("--models",nargs="+",choices=["qwen3-vl-plus","qwen3.8-omni-flash"],default=["qwen3-vl-plus","qwen3.8-omni-flash"])
    parser.add_argument("--center-crop",action="store_true")
    parser.add_argument("--previous-offset",type=int,default=1)
    args=parser.parse_args();root=Path(__file__).resolve().parents[2];folder=args.evidence.resolve()
    assert (folder/"PLAN.md").is_file()
    rows=json.loads((root/"runs/veloren/V07/local-030-field-development/samples.json").read_text())["samples"]
    targets=[r for r in rows if "rat" in r["categories"]][:2]
    models=args.models
    assert len(targets)==2
    reserve(root/"runs/veloren/V07/model-budget.json",folder.name,len(targets)*len(models))
    key=credential(root)
    if not key:raise SystemExit("Credential unavailable")
    prompt=("Two consecutive actual Veloren game frames: earlier then CURRENT. "
        "Detect rats/mouse-like small mammals and dropped red apples. Green lizards and humanoids are NOT rats. "
        "Report CURRENT tight boxes normalized0..1000. Use temporal motion/pose: recognizable upright moving rats are alive, "
        "visible corpses dead, genuinely unresolved states unknown. Apple state unknown. No HUD: health_ratio null. "
        "Only JSON objects array, each with class rat/apple_drop,bbox[left,top,right,bottom],score0..1,state alive/dead/unknown,health_ratio:null. "
        "Do not omit a recognized rat merely because no health bar exists.")
    with (folder/"results.jsonl").open("x",encoding="utf-8") as output:
        for model in models:
            for sample in targets:
                image=Path(sample["image"]);previous=image.with_name(str(int(image.stem)-args.previous_offset).zfill(6)+".png")
                assert previous.is_file()
                def pixels(p):
                    data=p.read_bytes()
                    if args.center_crop:
                        from PIL import Image
                        original=Image.open(io.BytesIO(data)).convert("RGB")
                        w,h=original.size
                        tile=original.crop((w//4,h//4,3*w//4,3*h//4)).resize((1280,720))
                        out=io.BytesIO();tile.save(out,format="PNG");data=out.getvalue()
                    return data
                pictures=[{"type":"image_url","image_url":{"url":"data:image/png;base64,"+
                    base64.b64encode(pixels(p)).decode("ascii")}} for p in [previous,image]]
                body=json.dumps({"model":model,"temperature":0,"max_tokens":768,"enable_thinking":False,
                    "response_format":{"type":"json_object"},"messages":[{"role":"system","content":prompt},
                    {"role":"user","content":[{"type":"text","text":"Compare earlier frame A and current frame B. Report current target boxes and visually supported life state."},*pictures]}]}).encode()
                request=urllib.request.Request("https://maas.qianwenaiapi.com/compatible-mode/v1/chat/completions",
                    data=body,headers={"Authorization":"Bearer "+key,"Content-Type":"application/json"},method="POST")
                started=time.monotonic()
                record={"model":model,"sample_id":sample["id"],"requests":1,"reserved_micro_cny":24000,
                    "fixed_pixel_crop":[0.25,0.25,0.75,0.75] if args.center_crop else None}
                try:
                    with urllib.request.urlopen(request,timeout=15) as response:reply=json.loads(response.read(16385))
                    choice=reply["choices"][0];message=choice["message"];content=message.get("content")
                    record.update({"finish_reason":choice.get("finish_reason"),"content_type":type(content).__name__,
                        "reasoning_chars":len(message.get("reasoning_content") or ""),"usage":reply.get("usage",{})})
                    if isinstance(content,list):content="".join(p.get("text","") for p in content if isinstance(p,dict))
                    if not isinstance(content,str):raise ValueError("No text content")
                    if key in content:raise ValueError("Unsafe provider content")
                    scene=json.loads(content)
                    record["parsed_root_type"]=type(scene).__name__
                    if isinstance(scene,list):scene={"objects":scene}
                    assert set(scene)=={"objects"} and len(scene["objects"])<=8
                    record.update({"scene":scene,"usage":reply.get("usage",{})})
                except urllib.error.HTTPError as error:record["http_status"]=error.code
                except Exception as error:record["error_type"]=type(error).__name__
                record["elapsed_seconds"]=time.monotonic()-started
                output.write(json.dumps(record)+"\n");output.flush();print(json.dumps(record),flush=True)


if __name__=="__main__":main()
