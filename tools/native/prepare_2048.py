"""Reproducible headless/Windows port. Preserve upstream rules byte-for-byte."""
import hashlib,json
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]
COMMIT='90343eb209e84fa9687d596f5d5eecfdf7d4df51'
def main():
    source=ROOT/'.tools/oss-games/2048.c'/COMMIT; target=ROOT/'adapters/oss-2048/upstream'; target.mkdir(parents=True,exist_ok=True)
    data=(source/'2048.c').read_bytes(); assert hashlib.sha256(data).hexdigest()=='90f794c675a696aa10980dd120d1f0503ee4ed33a61fef92c7df8f443f5b18a8'
    for name in ['2048.c','README.md','LICENSE','provenance.json']:
        payload=(source/name).read_bytes()
        if (target/name).exists(): assert (target/name).read_bytes()==payload
        else: (target/name).write_bytes(payload)
    text=data.decode(); start=text.index('uint8_t findTarget('); end=text.index('void setBufferedInput(')
    rules=text[start:end]
    (target/'rules.inc').write_text('// MIT: Maurits van der Schee; see LICENSE. Exact upstream rules slice.\n'+rules,encoding='utf-8')
    terminal_end=text.index('bool testSucceed()')
    win='''void setBufferedInput(bool enable) {
    static DWORD old_mode=0; static bool saved=false;
    HANDLE input=GetStdHandle(STD_INPUT_HANDLE); DWORD mode=0;
    if(enable) { if(saved) SetConsoleMode(input,old_mode); }
    else if(GetConsoleMode(input,&mode)) { old_mode=mode; saved=true; SetConsoleMode(input,mode & ~(ENABLE_LINE_INPUT|ENABLE_ECHO_INPUT)); }
    HANDLE output=GetStdHandle(STD_OUTPUT_HANDLE);
    if(GetConsoleMode(output,&mode)) SetConsoleMode(output,mode|ENABLE_VIRTUAL_TERMINAL_PROCESSING);
}

'''
    port=text[:end]+win+text[terminal_end:]
    port=port.replace('#include <termios.h>\t  // defines: termios, TCSANOW, ICANON, ECHO','#include <windows.h>\n#define usleep(microseconds) Sleep((microseconds)/1000)')
    # Windows UCRT lacks POSIX usleep. All game rule functions remain unchanged.
    assert port[port.index('uint8_t findTarget('):port.index('void setBufferedInput(')]==rules
    (target/'2048-windows.c').write_text(port,encoding='utf-8')
    metadata={'commit':COMMIT,'license':'MIT','upstream_source_sha256':hashlib.sha256(data).hexdigest(),'rules_start_line':text[:start].count('\n')+1,'rules_end_line':text[:end].count('\n'),
              'rules_sha256':hashlib.sha256(rules.encode()).hexdigest(),'modifications':['Windows console mode and Sleep replace termios/usleep in playable executable','headless rules slice is exact upstream source; deterministic per-owner PRNG is supplied by adapter for paired runs'],
              'files':{p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in target.iterdir() if p.is_file()}}
    (target/'port-provenance.json').write_text(json.dumps(metadata,indent=2)+'\n')
    print(json.dumps(metadata))
if __name__=='__main__': main()
