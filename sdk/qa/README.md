# Native QA development kit 0.21.0

Windows x64 development package, using the unchanged core0.17.0 / C ABI1.15 (133 operations). Runtime requires Windows and the supplied DLL only. Python, an Editor, a compiler and a model service are unnecessary for running the package. This kit qualifies the supplied MIT2048 QA task; other games supply their own host mapping, generator, judge and task thresholds.

Unzip `native-agent-qa-0.21.0-win64.zip` into a fresh directory. Run these commands in that directory, with new output names each time:

```powershell
.\qa-runner.exe --preflight --out preflight
.\qa-runner.exe --pack mit2048-fixed.qac --jobs 4 --out batch
.\qa-runner.exe --generate --seed-start 200 --count 4 --steps 12 --out generated.qac
.\qa-runner.exe --pack generated.qac --jobs 4 --out generated-run
```

`report.json` and `report.md` retain the complete denominator. The fixed pack deliberately contains 12 normal cases, 12 injected defects and two each of host error and timeout. `completed` means all cases produced a result. It does not mean the game passed. A host error or missing reply is an infrastructure result with unknown outcome, never a passing test. Pending cases remain `not_run`; they do not disappear from coverage.

Each case has a separate actual game process, live instance identity, bounded request deadline, native pipe and evidence directory. `trace.jsonl` contains actions, observations and first failing step. `protocol.jsonl` retains exact NAP1/NAR1 packets. `launch.json` and `process.json` identify the executable, PID, lifetime and drain result. A defect additionally produces `defect.md`, `result.json`, a single-case `repro.qac` and machine-readable `reproduce.json` containing argv. For example:

```powershell
.\qa-runner.exe --pack batch/cases/score_bonus-7/repro.qac --out replay-score-7
```

The native process driver passes an executable and an argument array directly to Windows, with a restricted inherited handle list and an owned process job. It does not run a shell. Limits: 256 cases per batch, 100 moves per case, 8 workers, 128 host receipts and 64KiB maximum pipe frame. The qualified load is 28 cases, 12 moves and 4 workers. Ordinary request deadlines are 3000ms; the timeout scenario uses 300ms after discovery.

To stop a batch at a case boundary and resume it in a new coordinator process:

```powershell
.\qa-runner.exe --pack mit2048-fixed.qac --jobs 4 --stop-after-cases 5 --out resumable
.\qa-runner.exe --pack mit2048-fixed.qac --jobs 4 --resume --out resumable
```

The first command returns exit3, retaining 5 completed and 23 pending samples. Resume keeps committed case bytes and runs only pending cases. A `--stop-file PATH` stops new dispatch when that file exists; already launched cases finish. Remove the signal file before resuming. Checkpoints use a flushed atomic replacement, a content checksum, input/build fingerprints and exclusive output ownership. Checksums detect accidental damage within this trusted local boundary; they do not authenticate hostile files. Changed task packs, runner/game binaries, DLL, mappings or damaged evidence are refused.

An uncommitted case found after a controller crash is retained as `error/outcome_unknown` and requires manual reconciliation. Its game process is terminated by the owned Windows job. The kit does not reconstruct an external game from Agent memory or replay unknown effects. Core-level action recovery examples and the N16 evidence remain available separately.

For an in-case stop/reconnect example that keeps the existing game alive:

```powershell
.\qa-runner.exe --case normal-7 --pause-after 4 --pause-ms 100 --out live-stop
```

The coordinator stops dispatch, atomically exports `live-checkpoint.qas`, re-observes the same live identity and board, then continues. `stopped`/`resumed` trace events verify zero extra moves. This is a live safe-boundary pause, not game persistence across a process restart.

Preflight reports include actionable gaps for observations, results, QA control and truth. Demonstration negatives:

```powershell
.\qa-runner.exe --preflight --role player --out player-gaps
.\qa-runner.exe --preflight --gap results --out feedback-gaps
```

`puzzle.slide` requires player permission. `qa.fault` requires environment-admin and `qa.truth`/`qa_seed` require QA permission. The host has a fixed launch role and checks it again even on forged packets. Player connections expose six ordinary fields and cannot change faults or read test truth. This is a local trusted IPC boundary, not remote authentication. The test host is for prepared isolated QA instances; no automatic reset of an existing user's world is provided.

`include/qa/kit.hpp` defines `CaseGenerator`, `Judge` and `HostDriver`. The coordinator source and the MIT2048 judge are supplied as a runnable extension template. A new game replaces the game-specific generator/judge, observation mapping, case format fields and preflight truth requirements, while continuing to use the public C ABI. The judge receives only player-visible before/after observations and the chosen action; it cannot read injection mode, labels, seed or QA truth. Its independent compaction/merge oracle checks score, exactly one legal spawn, move count, legal mask, episode and maximum tile.

QAC1 is a versioned UTF-8/ASCII tab-separated format: header `QAC1`, then `case_id`, `seed`, `max_moves`, `scenario`, `fault_step`. IDs use ASCII letters/digits/hyphen/underscore; traversal, duplicate IDs, invalid numbers and unknown scenarios are rejected. Scenarios belong to the QA fixture; they are not expected-result labels. Ground truth is frozen separately by the verifier. The three defects are real score corruption, double execution and stale board publication; errors reject an action, and timeout executes the move then delays its reply. No label is converted directly into a verdict.

Exit codes: 0=batch completed/generation/preflight ready; 2=configuration/checkpoint/IO failure; 3=stopped with pending cases; 4=preflight gaps. Read `counts` and per-case status to enforce your own CI gate. Public SDK operation names and ABI remain unchanged.

Source build: use CMake3.31+, MinGW UCRT64 GCC16.1 and the frozen installed SDK. In the extracted source tree:

```powershell
cmake -S sdk/qa -B build/qa -G "MinGW Makefiles" -DNATIVE_AGENT_SDK="D:/path/native-agent-0.17.0"
cmake --build build/qa
```

The source archive includes the precompiled manifest `taskpacks/qa/adapter.namp`, fixed pack and upstream MIT rules/license. The runtime zip includes license notices and the version/dependency lock. `docs/NATIVE_AGENT_QA_V1.md` describes qualification. This is not N25 realtime/VR, N26 long-run or N27 release qualification, and it does not establish complete QA coverage of arbitrary games.
