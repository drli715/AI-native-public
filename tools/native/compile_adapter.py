"""Build and natively preflight a JSON adapter package; development tool only."""
import argparse
import ctypes as C
import hashlib
import json
from pathlib import Path
import sys
ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'bindings/python'))
from native_agent import NativeLibrary,AdapterReport
from native_agent.adapter import initialized,write_manifest
from native_agent.manifest import load_config

def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("manifest",type=Path)
    parser.add_argument("--library",required=True,type=Path)
    parser.add_argument("--output",required=True,type=Path)
    parser.add_argument("--report",required=True,type=Path)
    parser.add_argument("--directions",type=int,default=15)
    args=parser.parse_args()
    try:
        manifest=load_config(args.manifest)
    except (ValueError,TypeError,KeyError,OverflowError,AttributeError) as error:
        args.report.parent.mkdir(parents=True,exist_ok=True)
        data={"status":1,"ready":False,"error":"Invalid author configuration: "+type(error).__name__}
        args.report.write_text(json.dumps(data,indent=2)+'\n',encoding='utf-8'); print(json.dumps(data)); return 1
    library=NativeLibrary(args.library); report=initialized(AdapterReport)
    status=library.api.na_adapter_preflight(C.byref(manifest),args.directions,C.byref(report))
    args.output.parent.mkdir(parents=True,exist_ok=True); write_manifest(args.output,manifest)
    data={"status":status,"ready":bool(report.ready),"gap_count":report.gap_count,"omitted_count":report.omitted_count,"gaps":[{"code":g.code,"directions":g.directions,"capability":g.capability.decode('ascii'),"remediation":g.remediation.decode('ascii')} for g in report.gaps[:report.gap_count]],"binary_sha256":hashlib.sha256(args.output.read_bytes()).hexdigest(),"source_sha256":hashlib.sha256(args.manifest.read_bytes()).hexdigest(),"library_sha256":hashlib.sha256(args.library.read_bytes()).hexdigest()}
    args.report.parent.mkdir(parents=True,exist_ok=True); args.report.write_text(json.dumps(data,indent=2)+'\n',encoding='utf-8')
    print(json.dumps(data))
    return status

if __name__=='__main__': raise SystemExit(main())
