"""Small development-only same-prompt comparison at the authorized Qwen host."""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import re
import time
import urllib.error
import urllib.request
from probe_temporal_models import credential
from visual_budget import reserve


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--evidence",type=Path,required=True)
    args=parser.parse_args()
    root=Path(__file__).resolve().parents[2];folder=args.evidence.resolve()
    assert folder.is_relative_to((root/"runs/veloren/V07").resolve())
    assert (folder/"PLAN.md").is_file()
    samples=json.loads((root/"runs/veloren/V07/local-043-visible-fields/samples.json").read_text())["samples"]
    selected=[]
    for category in ["rat","apple_drop","negative"]:
        selected.extend([s for s in samples if category in s["categories"]][:2])
    assert len(selected)==6 and len({s["id"] for s in selected})==6
    models=["qwen3.8-flash","qwen3.5-flash"]
    prompt=json.loads(re.search(r'const PROMPT: &str = (".*");',
        (root/"adapters/veloren/vision/src/lib.rs").read_text()).group(1))
    reserve(root/"runs/veloren/V07/model-budget.json",folder.name,12)
    (folder/"selection.json").write_text(json.dumps({"samples":selected,"models":models,
        "prompt_sha256":hashlib.sha256(prompt.encode()).hexdigest(),"requests":12},indent=2))
    key=credential(root)
    assert key,"Credential missing"
    with (folder/"results.jsonl").open("x",encoding="utf-8") as output:
        for model in models:
            for sample in selected:
                png=Path(sample["image"]).read_bytes()
                assert hashlib.sha256(png).hexdigest()==sample["image_sha256"]
                body=json.dumps({"model":model,"temperature":0,"max_tokens":768,
                    "enable_thinking":False,"response_format":{"type":"json_object"},
                    "messages":[{"role":"system","content":prompt},{"role":"user","content":[
                        {"type":"text","text":"Report only visible target objects in this CURRENT game image. Coordinates0..1000 within this image. Vital state is not observable."},
                        {"type":"image_url","image_url":{"url":"data:image/png;base64,"+base64.b64encode(png).decode()}}]}]}).encode()
                request=urllib.request.Request("https://maas.qianwenaiapi.com/compatible-mode/v1/chat/completions",
                    data=body,headers={"Authorization":"Bearer "+key,"Content-Type":"application/json"},method="POST")
                row={"model":model,"sample_id":sample["id"],"image_sha256":sample["image_sha256"],
                    "development_only":True,"requests":1,"reserved_micro_cny":24000}
                started=time.perf_counter()
                try:
                    with urllib.request.urlopen(request,timeout=15) as response:
                        reply=json.loads(response.read(16385))
                    message=reply["choices"][0]["message"]
                    row.update({"content":message.get("content"),"usage":reply.get("usage"),
                        "finish_reason":reply["choices"][0].get("finish_reason")})
                except urllib.error.HTTPError as error:
                    row["http_status"]=error.code
                except Exception as error:
                    row["error_type"]=type(error).__name__
                row["elapsed_seconds"]=time.perf_counter()-started
                output.write(json.dumps(row,ensure_ascii=False)+"\n");output.flush()
                print(json.dumps({k:row.get(k) for k in ["model","sample_id","elapsed_seconds","http_status","error_type"]}),flush=True)
                if row.get("http_status") in [401,403,429]:
                    raise SystemExit("Provider refused; no retry, all allocation retained")


if __name__=="__main__":main()
