# AI-native

**Build game agents that can tell whether an action worked.** The host exposes observations and permitted actions. A player, teammate or NPC policy picks an action, then uses the host’s receipt and the next observation to decide what to do next.

例如，Agent 发出采集请求后，先核对动作回执和背包变化，再决定合成、重试或重新寻找资源。游戏负责判定实际结果。你可以从本地策略开始，外部模型可选。

**Windows x64** · C++ core 0.17.0 · C ABI 1.15 · [架构与接入边界](docs/NATIVE_AGENT_ARCHITECTURE.md) · [Agent 工作指南](AGENTS.md)

## Choose a task / 按任务进入

| Goal | Start here | What to check |
| --- | --- | --- |
| 接入自己的游戏 | [宿主接口](native/include/native_agent/adapter.h) · [清单模板](adapters/template/adapter_manifest.json) · [Orchard 示例](sdk/command-orchard/README.md) | 观察字段、可执行动作和回执是否一致 |
| 编写角色策略 | [Gamer](sdk/gamer/) · [Teammate](sdk/teammate/) · [NPC](sdk/npc/) · [QA](sdk/qa/) | 角色权限与任务完成条件 |
| 跨游戏复用行为 | [模块清单](docs/GAME_BEHAVIOR_MODULES.md) · [策略源码](sdk/strategy-modules/) | 共享决策输入和输出，游戏端分别执行 |
| 连接 Minecraft Java 1.20.1 | [Fabric 观察](adapters/minecraft-fabric/) · [本机动作协议](adapters/minecraft-fabric/CONTROL.md) · [生存策略](adapters/minecraft-fabric/gamer/) | 默认仅观察，启用控制后逐条核对回执 |
| 构建 Veloren 宿主 | [V10 多角色](docs/veloren/RELEASE_V10.md) · [V11 通关任务](docs/veloren/BUILD_V11.md) | 固定上游、资源、存档起点及独立判定 |
| 嵌入现有工程 | [语言绑定](bindings/) · [Unity](adapters/unity/) · [Unreal](adapters/unreal/) | [支持版本与平台范围](docs/NATIVE_AGENT_RELEASE_V1.md) |

## First offline check / 首次离线验证

From the repository root on Windows with Python 3.11+, run the Veloren tooling tests. No game installation, API key or model service is needed.

```powershell
python -B -m unittest discover -s tools/veloren -p "test_*.py"
```

以末尾的 `OK` 和退出码 0 判断通过。部分用例模拟任务失败和取消。此检查只覆盖工具逻辑，游戏内表现需在对应宿主中验证。

## Build the core / 构建核心

Use CMake 3.24+ and MinGW-w64 x64 with `mingw32-make` on PATH.

```powershell
cmake -S native -B build/core -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build/core --parallel 4
ctest --test-dir build/core --output-on-failure
cmake --install build/core --prefix install
```

Next, build [Orchard](sdk/command-orchard/) against the installed SDK. Engine SDKs, games, saves and model credentials are supplied separately.

## Contributions and licensing

Agent-authored and human-authored PRs are welcome. Maintainers can merge without a required review. Include the affected interface, a reproduction command and the observed result. [Contribution guide](CONTRIBUTING.md)

Original project code is released under [The Unlicense](LICENSE). Third-party code and assets retain their [own terms](THIRD_PARTY.md).
