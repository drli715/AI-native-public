"""Frozen V05 paired real-game processes. Never retry or remove failed cases."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import time
from run_v03 import copy_world, database, write


def digest(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()


def main():
    p = argparse.ArgumentParser()
    for name in ['exe', 'dll', 'policy', 'evidence', 'baseline']:
        p.add_argument('--' + name, type=Path, required=True)
    p.add_argument('--prepare', action='store_true')
    p.add_argument('--development', action='store_true')
    p.add_argument('--development-case', action='append', default=[])
    args = p.parse_args()
    assert not (args.prepare and args.development), 'Preparation and development are separate modes'
    assert not args.development_case or args.development, 'Case selection is development-only'
    evidence = args.evidence.resolve()
    assert not (evidence / 'case-manifest.json').exists(), 'Fresh evidence required'
    root = Path(__file__).resolve().parents[2]
    lock = json.loads((evidence / 'acceptance-lock.json').read_text('utf-8-sig'))
    pack = json.loads((evidence / 'taskpack.json').read_text('utf-8-sig'))
    assert pack == json.loads((root / lock['taskpack']).read_text('utf-8'))
    baseline = args.baseline.resolve()
    before = database(baseline)
    planned = [{**c, 'family_index':i // 2, 'policy':policy, 'policy_index':j,
                'world':1000 + i * 2 + j, 'case_id':c['id'] + '-' + policy}
               for i, c in enumerate(pack['evaluation'])
               for j, policy in enumerate(['candidate', 'direct'])]
    if args.prepare:
        planned = [dict(case_id='native-baseline', family_index=0, variant=0,
                        policy='candidate', policy_index=0, world=999)]
    elif args.development:
        if args.development_case:
            wanted = set(args.development_case)
            planned = [c for c in planned if c['case_id'] in wanted]
            assert {c['case_id'] for c in planned} == wanted, 'Unknown development case'
        else:
            planned = [planned[0]]
    binary = evidence / 'bin'
    binary.mkdir()
    for src, name in [(args.policy, 'veloren_teammate.dll'), (args.dll, 'libnative_agent.dll')]:
        shutil.copy2(src, binary / name)
    policy = (binary / 'veloren_teammate.dll').resolve()
    dll = (binary / 'libnative_agent.dll').resolve()
    write(evidence / 'case-manifest.json', dict(cases=planned, prepare=args.prepare,
          development=args.development, game_sha256=digest(args.exe), core_sha256=digest(dll),
          policy_sha256=digest(policy), initial_map_sha256=digest(baseline / 'map.bin'),
          baseline_native_save=before, lock_sha256=digest(evidence / 'acceptance-lock.json'),
          taskpack_sha256=digest(evidence / 'taskpack.json')))
    results = []
    for case in planned:
        folder = evidence / 'cases' / case['case_id']
        folder.mkdir(parents=True)
        world = folder / 'world'
        copy_world(baseline, world, 'v05-' + case['case_id'])
        assert database(world) == before
        argv = [str(args.exe.resolve()), str(folder), str(dll), str(policy), str(world),
                str(case['family_index']), str(case['variant']), str(case['policy_index']),
                str(case['world']), 'prepare' if args.prepare else 'evaluate']
        started = time.time()
        reason = ''
        with (folder / 'process.log').open('xb') as log:
            process = subprocess.Popen(argv, stdout=log, stderr=subprocess.STDOUT,
                env={**os.environ, 'VELOREN_ASSETS':str(root / 'build/veloren/upstream/assets'),
                     'VELOREN_USERDATA':str(folder / 'userdata')},
                creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
            try:
                code = process.wait(timeout=lock['limits']['startup_seconds'] + lock['limits']['case_wall_seconds'] + 60)
            except subprocess.TimeoutExpired:
                process.kill()
                code = process.wait()
                reason = 'process deadline; killed only this test PID'
            except BaseException:
                process.kill()
                process.wait()
                raise
        result = dict(**case, argv=argv, pid=process.pid, started_unix=started,
                      elapsed_seconds=time.time()-started, exit_code=code, reason=reason)
        results.append(result)
        with (evidence / 'process-commands.jsonl').open('a', encoding='utf-8') as f:
            f.write(json.dumps(result, ensure_ascii=False) + '\n')
        print(f"V05 {case['case_id']}: exit={code}, {result['elapsed_seconds']:.2f}s {reason}", flush=True)
        assert digest(args.exe) == json.loads((evidence / 'case-manifest.json').read_text('utf-8'))['game_sha256']
    assert database(baseline) == before, 'Original native save changed'
    write(evidence / 'execution-summary.json', dict(cases_planned=len(planned), cases_attempted=len(results),
          zero_exit_cases=sum(x['exit_code'] == 0 for x in results), original_save_unchanged=True))
    if args.prepare and any(x['exit_code'] != 0 for x in results):
        raise SystemExit('Native baseline preparation failed; preserve this cycle')


if __name__ == '__main__':
    main()
