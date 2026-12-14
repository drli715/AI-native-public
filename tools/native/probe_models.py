"""One synthetic vision request per fixed provider through the native C ABI."""
import argparse,ctypes as C,hashlib,json,struct,sys,time,zlib
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'bindings/python'))
import native_agent as na
def png():
    def chunk(name,data):return struct.pack('>I',len(data))+name+data+struct.pack('>I',zlib.crc32(name+data)&0xffffffff)
    return b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',48,24,8,0,0,0,0))+chunk(b'IDAT',zlib.compress((b'\0'+b'\x10'*24+b'\xff'*24)*24))+chunk(b'IEND',b'')
def main():
    p=argparse.ArgumentParser();p.add_argument('--dll',type=Path,required=True);p.add_argument('--evidence',type=Path,required=True);p.add_argument('--credential-file',type=Path,required=True);a=p.parse_args();out=a.evidence.resolve();out.mkdir(parents=True,exist_ok=False)
    lib=na.NativeLibrary(a.dll.resolve());models=na.Models(lib);rows=[];image=png();(out/'synthetic.png').write_bytes(image)
    for provider in (1,2):
        config=na.model_defaults(provider,a.credential_file.resolve());config.max_requests=1;model=models.open(config);q=na.ModelRequest();q.struct_size=C.sizeof(q);q.candidate_count=2;q.feature_count=1;q.image_bytes=len(image);q.observation_sequence=1;n=na.U64();na.check(lib.api.na_monotonic_ns(C.byref(n)));q.deadline_monotonic_ns=n.value+30000000000;q.instruction=b'The image shows two vertical tiles left to right, corresponding to candidates array order. Select the candidate for the white brightest tile.';q.candidate_ids[0]=11;q.candidate_ids[1]=22
        task=models.submit(model,q,image)
        while True:
            r=models.get(model,task)
            if r.state>=3:break
            time.sleep(.01)
        rows.append({'provider':provider,'status':r.result_status,'http_status':r.http_status,'choice':r.candidate_id,'expected':22,'input_tokens':r.input_tokens,'output_tokens':r.output_tokens,'request_ns':r.request_ns,'outcome_unknown':r.outcome_unknown,'response_id':r.response_id.decode('ascii'),'result_hex':bytes(r).hex()});models.release(model,task);models.close(model)
        (out/'report.json').write_text(json.dumps({'dll_sha256':hashlib.sha256(a.dll.read_bytes()).hexdigest(),'requests':rows},indent=2)+'\n',encoding='utf-8');print(json.dumps(rows[-1]),flush=True)
    return 0 if all(r['status']==0 and r['choice']==22 for r in rows) else 1
if __name__=='__main__':raise SystemExit(main())
