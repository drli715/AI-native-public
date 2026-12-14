# NPC development kit 0.24.0

Windows x64 C++17 NPC extension; frozen NativeAgent0.17.0 / ABI1.15 /133 core operations. New `npc_*` extension ABI1 is separate from the core ABI. Unity2022.3.62f1c1 Mono functional example: four village NPCs with authoritative movement/trade/heal effects, private knowledge, directed relationship memory and optional asynchronous dialogue.

Runtime installation: extract `native-agent-npc-0.24.0-win64.zip` to a writable local directory. No Python, compiler, Editor or model is needed for local play.

```powershell
.\native\npc-tool.exe preflight
.\Player\Village.exe -batchmode -nographics --mode local --out D:\NPC-run
.\Player\Village.exe -batchmode -nographics --mode save --out D:\NPC-save
.\Player\Village.exe -batchmode -nographics --mode resume --save D:\NPC-save\game-save.json --out D:\NPC-resume
```

`--out` must be a new directory for a fresh run. A saved game includes exact instance/world/campaign/roster identity, authority positions and a memory directory path. Copy the memory directory with the game save when relocating it, and update only its path. Save/restore accepts the same saved authority; it never attaches old actions to a newly generated world. Stop/cancel and confirm all game effects before checkpointing. Unknown effects remain a durable pending marker and the next open returns CONFLICT; the game must reconcile them through a future game-specific recovery tool. Do not erase pending markers or blindly retry effects.

`--mode dialogue --provider 1|2 --credential-file <absolute .env path>` runs an opt-in live test. Provider1=MiMo,2=Qwen; each invocation allows two requests and 0.25CNY inclusive of unknown reservations. No keys are shipped. Credential values stay inside the existing frozen model backend. Public synthetic role numbers and two line IDs are the only scenario data sent. Role lines are mapped locally; model output has no tools, memory-write or action authority. Failure/timeout leaves local behavior running; the live test records a failed result. No generative free-text conversation claim.

Source build requires the separately locked N17 public SDK, MinGW UCRT64 and CMake, plus the listed Unity Editor for the example game. Point `NATIVE_AGENT_SDK` to the extracted N17 package:

```powershell
cmake -S sdk/npc -B build-npc -G "MinGW Makefiles" -DNATIVE_AGENT_SDK=D:/SDK/native-agent-0.17.0 -DCMAKE_CXX_COMPILER=D:/msys64/ucrt64/bin/g++.exe -DCMAKE_MAKE_PROGRAM=D:/msys64/ucrt64/bin/mingw32-make.exe
cmake --build build-npc --parallel 2
```

Copy `npc.dll` and the exact `libnative_agent.dll` into `Assets/Plugins/x86_64` of a copy of `adapters/npc-unity`, mark them Win64/Editor x64 only, and copy `taskpacks/npc/village.json` into `Assets/StreamingAssets`. Set `NPC_BUILD_ROOT` to an absolute output directory and invoke Unity `-batchmode -nographics -projectPath <project> -executeMethod NPCGame.Editor.BuildEntry.Build -quit -logFile <log>`. `tools/native/verify_n24.py` provides the automated staging/build/verification steps; Python is build tooling only.

Integration: implement `npc::Strategy` for the new game's local behavior, map authoritative observations and three capabilities in the adapter, and enforce your game's role rules again at effect execution. The current reference policy uses bounded direct dispatch through core action APIs; it does not require a remote planner. All configuration, event, memory, tick, result, interruption, checkpoint, dialogue, stats, trace and lifecycle operations are machine-callable C ABI functions in `include/npc/kit.h`. The command tools expose preflight/contract verification and the Player exposes local/save/resume/dialogue workflows. There is no arbitrary shell command bridge.

Limits:4 contexts/process;4 NPCs/context;32 memory entries;one fixed-size durable state/NPC;256-write checkpoint cadence;4096 trace events;8 dialogue slots (backend2, total2 requests);100000 maximum configured action budget/NPC (example10000);coordinates within10000m. Private and public knowledge are separate fields; directed trust is a bounded four-entry vector and clamps at100. The host event ingress is trusted: authenticate the recipient/source and derive requester identity from the bound actor, never user-supplied text. State is not encrypted against a local machine administrator.

Artifacts: `result.json`, `trajectory.jsonl`, native trace JSONL, authority `game-save.json`, critical memory/checkpoint and resource samples. Frame positions use3m/s and dt1/60; simulation may run faster than wall time. `taskpacks/npc/report-template.md` gives the qualification report. Tested functional paths do not grant graphics, navigation, IL2CPP, VR,30-minute realtime,8-hour reliability,all-game NPC business quality or N27 release qualification.
