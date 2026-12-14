"""Read-only model discovery at the explicitly authorized Qwen-compatible host."""
import argparse
import json
import os
from pathlib import Path
import urllib.request
import urllib.error


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--output",type=Path,required=True)
    args=parser.parse_args()
    root=Path(__file__).resolve().parents[2]
    key=os.environ.get("QWEN_API_KEY") or os.environ.get("DASHSCOPE_API_KEY")
    if not key:
        values={}
        for line in (root/".env").read_text(encoding="utf-8-sig").splitlines():
            if "=" in line:
                name,value=line.split("=",1)
                if name.strip() in ["QWEN_API_KEY","DASHSCOPE_API_KEY"]:
                    values[name.strip()]=value.strip().strip("'\"")
        key=values.get("QWEN_API_KEY") or values.get("DASHSCOPE_API_KEY")
    if not key:
        raise SystemExit("Qwen credential unavailable")
    reports=[]
    for path in ["/compatible-mode/v1/models","/v1/models"]:
        request=urllib.request.Request("https://maas.qianwenaiapi.com"+path,
            headers={"Authorization":"Bearer "+key},method="GET")
        try:
            with urllib.request.urlopen(request,timeout=15) as response:
                value=json.loads(response.read(1024*1024))
            names=[item.get("id","") for item in value.get("data",[]) if isinstance(item,dict)]
            names=[name for name in names if isinstance(name,str) and key not in name
                and "qwen" in name.lower() and len(name)<120]
            reports.append({"path":path,"status":200,"model_ids":names})
            break
        except urllib.error.HTTPError as error:
            reports.append({"path":path,"status":error.code})
        except Exception as error:
            reports.append({"path":path,"error_type":type(error).__name__})
    assert not args.output.exists()
    args.output.write_text(json.dumps(reports,indent=2),encoding="utf-8")
    print(json.dumps(reports))


if __name__=="__main__":
    main()
