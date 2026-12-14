"""Independent original-rule checks plus playable Windows console smoke."""
import argparse,hashlib,json,os,subprocess
from datetime import datetime,timezone,timedelta
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]; TZ=timezone(timedelta(hours=8))
def main():
    p=argparse.ArgumentParser(); p.add_argument('--evidence',required=True,type=Path); p.add_argument('--package',type=Path,default=ROOT/'runs/native-plugin/N07/cycle-012/delivery'); a=p.parse_args(); evidence=a.evidence.resolve(); out=evidence/'game-audit'; out.mkdir(); temp=out/'temp'; temp.mkdir()
    package=a.package.resolve(); game=evidence/'host-load/work/2048.exe'; records=[]; checks=[]
    def digest(p): return hashlib.sha256(p.read_bytes()).hexdigest()
    def require(name,b):
        checks.append({'check':name,'passed':bool(b)})
        if not b: raise AssertionError(name)
    env=dict(os.environ); env['PATH']='D:/msys64/ucrt64/bin'+os.pathsep+env.get('PATH',''); env['TEMP']=env['TMP']=str(temp)
    runtime=dict(env); runtime['PATH']=os.pathsep.join([str(Path(os.environ['SystemRoot'])/'System32'),os.environ['SystemRoot']])
    def run(name,argv,compile=False,data=None):
        start=datetime.now(TZ).isoformat(); r=subprocess.run([str(v) for v in argv],cwd=out,env=env if compile else runtime,input=data,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=60)
        (out/(name+'.log')).write_bytes(r.stdout); records.append({'name':name,'argv':[str(v) for v in argv],'cwd':str(out),'started_at':start,'ended_at':datetime.now(TZ).isoformat(),'exit_code':r.returncode,'stdin':data.decode() if data else None,'runtime_system_path_only':not compile}); require(name+' exits0',r.returncode==0); return r.stdout
    status='failed'; error=None
    try:
        upstream=ROOT/'adapters/oss-2048/upstream'; source=(upstream/'2048.c').read_text(encoding='utf-8'); rules=source[source.index('uint8_t findTarget('):source.index('void setBufferedInput(')]
        require('fixed upstream source identity',digest(upstream/'2048.c')=='90f794c675a696aa10980dd120d1f0503ee4ed33a61fef92c7df8f443f5b18a8')
        require('headless rules are exact upstream bytes',(upstream/'rules.inc').read_text().split('\n',1)[1]==rules)
        port=(upstream/'2048-windows.c').read_text(encoding='utf-8'); require('playable game rules are exact upstream',port[port.index('uint8_t findTarget('):port.index('void setBufferedInput(')]==rules)
        require('MIT license retained',digest(upstream/'LICENSE')=='593783abd95546a2817d104b2656dd985a979a9e90da895729f211fc844b6402')
        code=r'''#include "game.hpp"
#include <iostream>
int main() {
    oss2048::prime(); oss2048::game_srand(20261019);
    std::uint8_t line[4]={1,1,1,1}; std::uint32_t score=0;
    if(!oss2048::slideArray(line,&score)||line[0]!=2||line[1]!=2||line[2]||line[3]||score!=8) return 1;
    std::uint8_t full[4][4]; for(unsigned x=0;x<4;++x) for(unsigned y=0;y<4;++y) full[x][y]=static_cast<std::uint8_t>((x+y)%2+1);
    if(!oss2048::gameEnded(full)) return 2;
    oss2048::Game game; unsigned ends=0,merges=0; std::uint64_t prior_score=0;
    na_command_packet bad{}; na_command_reply reply{}; bad.struct_size=sizeof(bad); bad.request_id=1;
    std::memset(bad.command,'x',sizeof(bad.command)); if(game.exchange(bad,reply)!=NA_INVALID_ARGUMENT) return 8;
    for(unsigned n=0;n<2000;++n) {
        char text[96]{}; game.text(text); std::uint8_t board[4][4]{};
        for(unsigned y=0;y<4;++y) for(unsigned x=0;x<4;++x) { unsigned v=0; if(std::sscanf(text+2*(y*4+x),"%2x",&v)!=1) return 3; board[x][y]=static_cast<std::uint8_t>(v); }
        if(oss2048::gameEnded(board)!=(game.legal()==0)) return 4;
        const auto before=game.fingerprint();
        if(!game.legal()) { game.restart(); ++ends; prior_score=0; } else { if(!game.step(game.choose())) return 5; if(game.score>prior_score) ++merges; prior_score=game.score; }
        if(before==game.fingerprint()) return 6;
    }
    if(!ends||!merges||game.moves+ends!=2000) return 7;
    std::cout<<"{\"moves\":"<<game.moves<<",\"ended_episodes\":"<<ends<<",\"merging_moves\":"<<merges<<"}\n";
}
'''
        (out/'rules.cpp').write_text(code)
        run('compile-rules',['D:/msys64/ucrt64/bin/g++.exe','-std=c++17','-O2','-Wall','-Wextra','-Wpedantic','-Werror','-static','-I'+str(package/'include'),'-I'+str(ROOT/'adapters/oss-2048'),out/'rules.cpp',package/'lib/libnative_agent.dll.a','-o',out/'rules.exe'],True)
        import shutil
        shutil.copy2(package/'bin/libnative_agent.dll',out/'libnative_agent.dll')
        mechanics=json.loads(run('rules',[out/'rules.exe'])); require('2000 real rule transitions with endings and merges',mechanics['ended_episodes']>0 and mechanics['merging_moves']>0)
        transcript=run('playable-wasd',[game],data=b'wasdqy')
        require('playable executable rendered boards',transcript.count(b'2048.c')>=2 and b'QUIT?' in transcript)
        status='passed'
    except Exception as e: error=repr(e)
    result={'status':status,'checks':checks,'error':error,'commands':records,'upstream_commit':'90343eb209e84fa9687d596f5d5eecfdf7d4df51','game_sha256':digest(game),'license':'MIT','not_claimed':['UE','Unity','VR','optimal 2048 strategy']}
    (out/'report.json').write_text(json.dumps(result,indent=2)+'\n'); print(status,len(checks),'game audit checks',error or '')
    return 0 if status=='passed' else 1
if __name__=='__main__': raise SystemExit(main())
