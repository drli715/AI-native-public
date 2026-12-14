# AI Native 四层源码结构

```mermaid
flowchart TB
    Base["1 · 共享基座<br/>宿主契约、行为树、动作回执、可选模型规划"]
    Roles["2 · 角色方向<br/>Gamer、Teammate、NPC"]
    Modules["3 · 标签与策略模块<br/>路线、补给、交互与恢复"]
    subgraph Games["4 · 单游戏执行"]
        MC["Minecraft · Fabric、AltoClef、Baritone"]
        Veloren["Veloren · Rust 适配与本地策略"]
        Samples["2048、Orchard、Unity 示例"]
    end
    Base -->|"共享 SDK"| Roles
    Roles -.->|"运行时标签装配待实现"| Modules
    Modules -->|"Java 构建接入"| MC
    Modules -->|"Rust 构建接入及路线 Java 桥接"| Veloren
    Base -->|"C ABI"| Veloren
    Roles -->|"Teammate 支援树"| Veloren
    Roles -->|"现有角色模板"| Samples
```

## 1. 共享基座

[native](../native) 提供 C++ 运行时和 C ABI，[bindings](../bindings) 提供各语言绑定。基座管理宿主连接、角色与会话、动作权限和回执、策略运行及状态恢复。可选的[外部规划接口](NATIVE_AGENT_PLANNER_V1.md)异步生成提案，宿主复核后仍沿用本地动作流程。

- [宿主能力接口](../native/include/native_agent/adapter.h)定义观察、能力接入和执行回执的契约。[适配清单模板](../adapters/template/adapter_manifest.json)及[编译工具](../tools/native/compile_adapter.py)提供新宿主的接入入口。
- [共享策略接口](../native/include/native_agent/policy.h)提供行为树节点、执行预算、中断和结果处理。具体决策规则由角色策略及其所用模块提供。

## 2. 角色方向

| 方向 | 职责 | 现有代码 |
| --- | --- | --- |
| Gamer | 基于角色可用的观察推进玩家目标，选择探索、补给或恢复等行动。 | [Gamer SDK](../sdk/gamer) 包含以 2048 棋盘为输入的策略接口和运行模板。 |
| Teammate | 根据队友指令和获准的共享观察协作，处理指令替换及角色控制权交接。 | [Teammate SDK](../sdk/teammate) 包含指令和执行接口、Unity CoopRescue 实现，以及 Veloren V11 接入的 [Rust 支援策略树](../sdk/teammate/src/support_tree.rs)。 |
| NPC | 根据角色身份、职责和知识权限行动，维护私有记忆及关系状态。 | [NPC SDK](../sdk/npc) 包含 NPC 运行契约，附 Unity 村庄实现。 |

[QA SDK](../sdk/qa)是并列的验证方向，面向测试执行和结果判定。三个角色方向已有各自的 SDK 和样例，策略输入与具体决策仍含宿主规则。

Teammate 支援策略树先选择紧急避险，再确定协作站位。受停火约束时只选移动，允许交战时优先支援队友，再尝试攻击主要目标。游戏通过 `SupportTactics` 提供各节点所需的观测和候选动作，支援节点可返回备战或等待安全时机。Veloren 的招式和地形判定、武器与药品、停火阈值及原生动作回执由执行层处理。[Veloren V11 队友专项策略](../adapters/veloren/game/playthrough/boss_teammate.rs)

## 3. 标签与策略模块

Minecraft 和 Veloren 共同使用路线停滞恢复，以及配方准备、交互就绪、路点追踪、任务预算、装备选择、生命恢复和持续用物七项规则。两种构建从同一组决策表生成进程内函数。探索进展、范围避险、掉落取回、历史路线回接与易货配款也已独立为模块，分别由具备这些玩法的游戏接入。[模块清单、游戏边界与第三个游戏接入示例](GAME_BEHAVIOR_MODULES.md)

[停滞恢复模块](../sdk/strategy-modules/route-recovery/src/main/java/org/ainative/strategy/modules/RouteRecovery.java)以 `route-recovery` 为模块名。它用候选目标、时间和剩余距离判断是否停滞，并管理失败目标的冷却。调用方提供候选和测量值，保留自己的观测、目标筛选及动作执行。MC 提供自己的进展阈值和冷却时长。

[MC Gamer 的 Gradle 配置](../adapters/minecraft-fabric/gamer/build.gradle)在编译期选用该模块，[EndWaypoints](../adapters/minecraft-fabric/gamer/src/main/java/org/ainative/gamer/EndWaypoints.java)为各类末地路线分别持有恢复状态。Veloren V11 的 [Rust 调用端](../adapters/veloren/src/route_recovery.rs)通过 [Java 桥接入口](../sdk/strategy-modules/route-recovery/RouteRecoveryBridge.java)调用同一模块，使用原生观测和 `route-recovery` 决策重新选路。新增策略模块可沿用按模块名定位源码的方式。现有适配清单继续声明宿主能力，按标签发现模块和检查依赖仍待实现。

## 4. 单游戏执行

| 游戏 | 观察、规则与动作的落点 |
| --- | --- |
| Minecraft | [Fabric Mod](../adapters/minecraft-fabric)通过原生接口读取游戏状态。[SurvivalChallenge](../adapters/minecraft-fabric/gamer/src/main/java/org/ainative/gamer/SurvivalChallenge.java)负责生存挑战和游戏内任务选择，AltoClef 与 Baritone 执行任务及寻路。末地落脚条件、龙息和走路任务由 [EndWaypoints](../adapters/minecraft-fabric/gamer/src/main/java/org/ainative/gamer/EndWaypoints.java)对接。MC 这条路径在 Java 进程内直接使用策略模块。 |
| Veloren | [Rust 适配器](../adapters/veloren)接入共享 C ABI，桥接原生角色、观察和动作。[C++ 应用策略](../sdk/veloren)实现该游戏内的 Gamer、Teammate 和 NPC 决策，[任务包](../taskpacks/veloren)提供具体目标与场景。[V11 原生宿主](../adapters/veloren/game/v11_main.rs)接入共享核心执行，并由游戏侧策略处理路线、补给、战斗和原生传送门。 |
| 2048 与 Orchard | [2048 命令宿主](../adapters/command-2048)执行合法棋盘动作。[Orchard 命令宿主](../adapters/orchard-command)执行交付、修理和治疗，[角色任务包](../taskpacks/orchard)定义各方向目标。 |

[Unreal](../adapters/unreal)和 [Unity](../adapters/unity)提供引擎级宿主接入。[Unity 队友示例](../adapters/teammate-unity)和 [Unity NPC 示例](../adapters/npc-unity)实现各自的游戏观察、动作与效果。

宿主提交观察，角色策略选择意图并调用需要的策略模块，宿主执行动作后返回实际效果。角色策略用后续观察及回执确认进展，任务是否达成以游戏状态和对应判定为准。
