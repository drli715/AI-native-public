# Native Agent UE Runtime 0.18.0

This adapter uses the unchanged N17 shared core **0.17.0 / C ABI1.15 / 133 operations**. Plugin and core have separate versions. The core owns Agent memory and action protocol; Unreal owns actors, transforms, collision and interaction effects. The supported candidate is Windows x64, UE **5.8.3 CL58210709**, MSVC 14.44 and Windows SDK 10.0.26100. Runtime qualification is recorded in `runs/native-plugin/N18/cycle-001/RESULT.md`; untested engine/platform/rendering configurations are not implied.

## Install

This repository contains source only. Prepare a complete plugin directory before installation, including the following files. descriptor, C++ module, public core headers and `Binaries/ThirdParty/NativeAgent/Win64/libnative_agent.dll`. Copy it into `<YourProject>/Plugins/NativeAgentRuntime`, enable the plugin in your `.uproject`, and build your Editor and Game targets. Blueprint projects need a C++ target/toolchain to compile this source plugin. The DLL is declared as a NonUFS RuntimeDependency and is staged with packaged games. No editor Python, Python interpreter, network startup or remote model request is required.

For a workspace build, run `tools/native/verify_unreal.py stage` using a local Python development interpreter. This copies the canonical sample/plugin sources into `build/n18/NativeAgentSample`, stages the root public headers and verifies the exact archived N17 DLL SHA256. Python is only an authoring/evidence tool. Set UE_ROOT to your local engine directory and compile with:

```powershell
& "$env:UE_ROOT/Engine/Build/BatchFiles/Build.bat" NativeAgentSampleEditor Win64 Development "-Project=$PWD/build/n18/NativeAgentSample/NativeAgentSample.uproject" -WaitMutex -NoHotReloadFromIDE
& "$env:UE_ROOT/Engine/Binaries/Win64/UnrealEditor-Cmd.exe" "$PWD/build/n18/NativeAgentSample/NativeAgentSample.uproject" -run=NativeAgentPrepare -unattended -nullrhi
```

UE's Editor target requires the Microsoft .NET Framework SDK as well as MSVC and Windows SDK. Install the actual Microsoft Developer Pack if UnrealBuildTool reports a missing NetFxSDK. This is a build dependency, not a game runtime dependency. The supplied `NativeAgentPrepare` commandlet creates the map with C++; no Python scripting plugin is enabled.

## Bind an existing actor

Add `UNativeAgentComponent` to a movable Actor or Pawn. `bAutoConnect` binds it at BeginPlay. Attach does not move it, reset the world or spawn replacement gameplay actors. C++ projects depending on the component add `NativeAgentRuntime` to their module dependencies. Each component owns one bounded core runtime, host, session and Agent; component runtime count is explicit and per-Actor memory overhead must be measured for your target load. This first adapter grants only `NA_PLAYER` and advertises the Gamer capability subset. It does not claim all four direction templates or navigation/pathfinding.

All component commands must be called on the Unreal game thread. Worker calls return false with `NA_WRONG_THREAD` before reading engine objects. The core retains numeric identities, never UObject pointers. The bridge has no model/worker callbacks into Unreal. Its per-frame path uses direct C function pointers from the same DLL as the CLI and language Layers.

- `MoveToLocation(DestinationCm)` submits `actor.move` with a destination in Unreal centimetres. The public core action/observation use metres and the adapter converts once in each direction. Movement uses Unreal's swept `SetActorLocation` at `SpeedCmPerSecond`; collisions fail the action. There is no implicit teleport, navigation or animation integration. Replace the execution implementation in a separate adapter for CharacterMovement/NavMesh semantics.
- Set `InteractionTarget` to an Actor implementing `NativeAgentInteractable`; `Interact()` calls its game-owned `NativeAgentInteract` interface. A missing target or host rejection becomes a failed action. The game interface decides whether the effect occurs.
- `Interrupt()` stops local movement before confirming `cancelled` through the core protocol. `SetAgentPaused(true)` interrupts active work and posts the host pause event. A later resume requires a fresh task. World pause is observed by a tick-even-when-paused component.
- `Reconnect()` drains the old runtime and reattaches to the existing actor with a new identity. Old action/runtime handles are invalid and are never replayed. This is controlled reconnect, not crash restoration or a portable game save. Durable recovery APIs remain available from the shared core for an adapter implementing stable host identity and result reconciliation.
- EndPlay/OnUnregister drain actions and policy tokens, retire the host and destroy the runtime. World travel follows the same path. The module refuses to free DLL code if live runtimes remain and disallows hot reload. Stop PIE before recompiling the plugin.

`ActionState()` and `LastError()` return the public numeric C ABI enums. `ReadDebug` and `ExportTrace` expose N17 numeric query/trace data. Trace replay is observational; it cannot reproduce engine physics, random world state or external services. Tracing retains 1024 events per component and can overwrite older rows; use the core statistics for retention accounting. Native C API callers can inspect the same action/lifecycle state; they must preserve the owner-thread and game-permission contract.

## Behavior trees

`UBTTask_NativeAgentMove` runs on the AIController's currently possessed Pawn and finds its existing Agent component. The task is instanced per controller, returns InProgress, observes the confirmed C ABI terminal state in TickTask, and confirms cancellation on AbortTask. `DestinationCm` is a configurable literal destination. The sample constructs and actually runs a UE `UBehaviorTree` containing this task. `StartLocalMove` demonstrates the independent bounded core policy interpreter; neither path waits for an LLM.

## Reproduce acceptance

After `stage`, the development tool supports `editor`, `prepare`, `standalone`, `pie`, `package`, `packaged`. Each attempt uses a new `--attempt` value and preserves command arguments, timestamps, exit status and logs under the N18 cycle. Runtime results include actual world type, cooked-data flag, per-assertion outcomes and resource counts. PIE uses UE's C++ Automation framework; Standalone uses UnrealEditor `-game`; the packaged run uses the Cook/Stage/Pak game executable. These are distinct modes.

The fixed scene preserves an existing actor position and switch count, moves 150cm through a local core policy, performs a real UE interface interaction, checks duplicate suppression, pause, mid-move interruption and reconnect, runs a UE behavior tree task, destroys an Actor during movement, travels to a newly cooked world and validates fresh actions and complete teardown. The original failure logs remain part of the evidence. N25/VR performance and general game-business effectiveness require their own acceptance.
