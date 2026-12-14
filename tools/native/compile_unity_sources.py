"""Compile against installed Unity reference assemblies; not an Editor/run substitute."""
import argparse,hashlib,json,subprocess
from pathlib import Path
from datetime import datetime,timezone,timedelta
R=Path(__file__).resolve().parents[2]; U=R/'.tools/unity/2022.3.62f1/Editor/Data'; O=R/'runs/native-plugin/N19/cycle-001/source-compile-001'; W=R/'build/n19/source-compile'
def main():
    global O
    ap=argparse.ArgumentParser(); ap.add_argument('--attempt',default='001'); args=ap.parse_args()
    O=R/('runs/native-plugin/N19/cycle-001/source-compile-'+args.attempt)
    O.mkdir(parents=True,exist_ok=False); W.mkdir(parents=True,exist_ok=True)
    runtime=U/'NetCoreRuntime/dotnet.exe'; compiler=U/'DotNetSdkRoslyn/csc.dll'
    refs=sorted((U/'NetStandard/ref/2.1.0').glob('*.dll'))+sorted((U/'NetStandard/compat/2.1.0/shims/netfx').glob('*.dll'))
    # Referencing a facade and its forward target is expected; no runtime substitutes.
    engine=sorted((U/'Managed/UnityEngine').glob('*.dll'))
    sources=[sorted((R/'bindings/csharp').glob('*.cs')),sorted((R/'adapters/unity/Package/Runtime').glob('*.cs')),sorted((R/'adapters/unity/Sample/Assets/NativeAgentSample').glob('*.cs')),sorted((R/'adapters/unity/Sample/Assets/NativeAgentSample/Editor').glob('*.cs'))]
    names=['NativeAgent.CSharp','NativeAgent.Unity','NativeAgent.Sample','NativeAgent.Sample.Editor']; commands=[]; status='passed'
    for i,name in enumerate(names):
        argv=[str(runtime),str(compiler),'/nologo','/unsafe','/target:library','/nostdlib+','/out:'+str(W/(name+'.dll')),*['/reference:'+str(p) for p in refs],*(['/reference:'+str(p) for p in engine] if i>0 else []),*['/reference:'+str(W/(n+'.dll')) for n in names[:i]],*[str(p) for p in sources[i]]]
        start=datetime.now(timezone(timedelta(hours=8))).isoformat(); run=subprocess.run(argv,cwd=W,capture_output=True,timeout=120)
        (O/(name+'.log')).write_bytes(run.stdout+run.stderr); commands.append({'name':name,'argv':argv,'cwd':str(W),'started':start,'exit_code':run.returncode}); print(name,run.returncode,flush=True)
        if run.returncode: status='failed'; break
    (O/'commands.json').write_text(json.dumps(commands,indent=2)+'\n')
    (O/'report.json').write_text(json.dumps({'status':status,'scope':'Installed Unity2022.3.62f1 reference assembly compilation only; no Editor runtime or Build qualification','sources':{p.relative_to(R).as_posix():hashlib.sha256(p.read_bytes()).hexdigest() for group in sources for p in group}},indent=2)+'\n')
    return status!='passed'
if __name__=='__main__': raise SystemExit(main())
