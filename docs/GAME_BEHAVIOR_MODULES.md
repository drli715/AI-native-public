# 从 Minecraft 和 Veloren 提取的游戏行为

Minecraft AI Gamer 1.1.37 用 Java 运行策略，Veloren V11 用 Rust 运行策略。两者共用路线停滞恢复和七项决策规则。角色层选择当前目标，行为模块根据可观测事实选择下一步，执行层负责取得事实、操作游戏和核对实际效果。

## 两个游戏都在调用的行为

| 模块 | 适用玩法与通用决策 | Minecraft 的数据和动作 | Veloren 的数据和动作 |
| --- | --- | --- | --- |
| `route-recovery` | 有路点的探索游戏。记录对同一目标的实质进展，停滞后换点，并在冷却结束后允许重试。 | 末地可站立方块、龙息检查、Baritone 走路。 | 原生位置、候选路线、重新选路和移动回执。 |
| `waypoint-pursuit` | 分段寻路。到点即结束当前段，路点失效或超时就放弃，其余时间继续追踪。 | 要塞掘进的下一格是否到达、是否仍在局部范围内。 | 城镇整备时的侦察点、着地距离和本段时限。 |
| `activity-budget` | 有限时间的探索和准备任务。依次检查完成、候选耗尽、总时间耗尽、无进展，返回停止原因或继续。 | 调度器区分迁移超时和采集工作停滞。 | 整备目标是否达到、城镇是否搜尽、旅行和搜索各自的时限。 |
| `recipe-preparation` | 有库存与配方的生存、制作类游戏。成品足量即结束，先补前置材料，再补剩余材料，最后才选择制作。 | 末影之眼、珍珠与烈焰粉的折算，交给 AltoClef 合成。 | 药瓶、蜂蜜、苹果与小药水，核对原生配方、坩埚与背包变化。 |
| `equipment-choice` | 使用装备槽的 RPG。空槽可装备，同一装备可保留，替换由宿主确认的升级条件决定。 | 返场时只填空护甲槽和副手，末地南瓜有单独的替换许可。 | 自有或可交易的弓，需要不同物品身份且威力和输出效率同时提高。 |
| `interaction-readiness` | 需要接近对象的动作游戏。不可触及时接近，触及后若未就绪则准备，就绪后才发起交互。 | 铁栏的距离、准星命中、镐和挖掘输入。 | 传送门双侧距离、角色速度、原生姿态和激活请求。 |
| `sustained-use` | 进食、读条或持续交互。依据中断、结束观测和时限决定继续或结束使用。 | 使用按键、实际进食状态、饥饿值和用餐时限。 | 饮药动作、库存变化、受击与时钟。是否实际消耗仍查原生回执。 |
| `recovery-mode` | 有资源约束的生命恢复。决定何时进入恢复、维持恢复，以及达到目标或失去机会时恢复原任务。 | 低血量进入，恢复到较高血量才离开，考虑食物与自然回血。 | 已确认篝火后的休息，按坐姿、位置、生命和受威胁状态决定是否继续。 |

`route-recovery` 有自己的历史状态和 Java 实现。其余七项的决策表各有一份源码，构建时生成 Java 和 Rust 的本地函数。MC 的 Gradle 与 Veloren 的离线构建脚本均直接调用规则编译器。冻结任务包中的 `strategy_tags` 仍表示运行时选用的路线模块。[决策表](../sdk/strategy-modules/policies) · [路线模块](../sdk/strategy-modules/route-recovery) · [MC 构建](../adapters/minecraft-fabric/gamer/build.gradle) · [V11 构建](../tools/veloren/build_playthrough.ps1)

## 已抽离、当前由一个游戏调用的行为

| 模块与实现 | 当前调用方 | 第三个游戏需要提供什么 |
| --- | --- | --- |
| [exploration-progress](../sdk/strategy-modules/exploration-progress/src/main/java/org/ainative/strategy/modules/ExplorationProgress.java) · Java | MC `ProgressWatch` | 区域标识、按物品汇总的库存、有效生产信号和时钟。模块记住已探索区域，区分绕圈、库存变化和持续生产。 |
| [hazard-retreat](../sdk/strategy-modules/hazard-retreat/src/main/java/org/ainative/strategy/modules/HazardRetreat.java) · Java | MC `DragonBreath` | 判断当前位置是否危险、避难点是否还能用、如何向它移动。模块保留可用目的地，移动失效时重新选点，无点可选时调用宿主的撤离动作。 |
| [loot-recovery](../sdk/strategy-modules/policies/loot-recovery.csv) · 决策表 | MC `EndBattle` | 死亡点是否进入搜索范围、是否有可达掉落、是否已抵达搜寻终点。适用于死亡掉落玩法。 |
| [recorded-route](../sdk/strategy-modules/recorded-route/recorded_route.rs) · Rust | Veloren `OverlandRoute` | 带版本或目标身份的有序路径、距离函数、危险判定和距离及时限配置。模块选择可接入的历史路段，前进、跳过失效路点并管理重试。 |
| [barter-payment](../sdk/strategy-modules/barter-payment/barter_payment.rs) · Rust | Veloren `trade` | 两种可支付资源的单位估值、玩家库存、报价和支付件数上限。模块优先减少支付价值，再减少件数。报价确认、双方同意和扣款由游戏处理。 |

Teammate 的避险、站位、停火、优先支援与直接交战属于角色层。V11 队友已接入共享支援树，其他游戏可实现同一组战术回调。[Teammate 支援树](../sdk/teammate/src/support_tree.rs)

## 其余模块的边界

| 模块族 | 可复用的部分 | 执行层或验证工具负责的部分 |
| --- | --- | --- |
| 任务主干 | 可用策略树组合探索、准备、交互和返回等目标。不同任务可用相同的子行为。 | MC `SurvivalChallenge` 安排下界、要塞及末地阶段。Veloren `progression` 安排聚落、邪教徒地牢与两道出口，任务包定义实际胜利条件。 |
| 导航、危险和地形改造 | 目标保留、停滞退避、历史路径回接、工作区搜索和避难点选择。 | MC `EndWaypoints`、`StrongholdJourney`、`NetherSafety`、`CageOpening`、`FountainCover`、`ArcheryCover` 读取维度、方块、液体和射线，决定放置或拆除。Veloren `overland` 与 `progression` 根据地图、碰撞体、可落脚面和体力决定行走、攀爬或滑翔。 |
| 物资、交易与装备 | 限时备料、配方准备、装备替换和有界配款。 | MC `RecoverySupplies`、`RangedSupplies`、`PortalCache` 提供食物价值、工具前置、箱子和槽位操作。Veloren `equipment`、`trade` 提供物品属性、修理台、商人、价格、供货和成交回执。 |
| 战斗与恢复 | 避难点保留、恢复窗口、持续使用、协作优先级。 | MC `EndBattle`、`DragonStrike`、`DragonBreath`、`FireResistance`、战斗 mixin 识别龙息、水晶、龙阶段和原生效果。Veloren `boss_teammate` 与 `progression` 识别 Mindflayer 招式、召唤物、地牢边界和队友位置。可见性、碰撞、物品效果和实际输入在宿主中核对。 |
| 重生、补装和存档 | 有掉落机制时使用返场搜寻，已有历史路标时可复行。 | MC `PortalBed`、`PlatformReturn`、`RecoveryMemory` 保存及核对出生床、门房、掉落坐标与 NBT。Veloren 读取原生篝火、角色身份、地图和 SQLite 存档，用恢复后的原生观测确认位置。 |
| 宿主、角色和验收 | 共享基座提供身份、控制权、动作回执与生命周期契约，角色目标由 Gamer、Teammate 或 NPC 方向管理。 | MC 的 Fabric 采样、输入邮箱、AltoClef/Baritone、Mixin 和验收驱动均绑定其客户端与集成服务器。Veloren 的 Rust 宿主接入 C ABI 和 ECS，工具独立复核服务端事件。两个游戏分别核对通关归属、返回及存档。 |

Veloren 的历史版本另有 V02 动作投递、V03 保存恢复、V04 Gamer、V05 队友、V06 NPC、V07 视觉及 V09/V10 多角色部署。授权、停止与恢复可沿用基座契约，跟随、协助与职责选择可沿用角色层。相机帧、物品归属、角色知识、原生保存和压力测试的测量仍依赖对应宿主。上述历史版本的冻结资格见各自验收记录。[Veloren 适配](../adapters/veloren/README.md) · [角色策略](../sdk/veloren/README.md) · [MC 执行与验收入口](../adapters/minecraft-fabric/verification/README.md)

## 按玩法组合行为

| 玩法 | 可复用的组合 | 执行层需要给出的关键事实 |
| --- | --- | --- |
| 开放世界探索与远征 | 用活动预算限制一次探索。路点追踪决定当前段是否继续，停滞恢复处理失败目标，有实走记录时再接历史路线。 | 当前地图和角色、加载范围、可达地面、距离及计时单位。是否允许挖穿、搭桥、攀爬或滑翔由游戏决定。 |
| 生存制作与交易 RPG | 用配方准备发现短缺，用装备选择评估替代品。可易货的游戏再以本地报价求支付组合，靠近设施后检查交互就绪。 | 物品身份和等价数量、角色持有量、设施能力，以及报价的有效期和成交证据。 |
| 动作冒险与队伍副本 | 范围危险出现时保持撤离目的地，恢复模式决定是否暂缓任务，持续用物决定何时松开输入。队友可在独立的支援树中选择协作优先级。 | 原生危险信号、动作窗口、目标身份、可行落脚点和实际消耗。具体首领阶段及伤害归属由各游戏解释。 |
| 有重生点与死亡掉落的游戏 | 先恢复到原生重生点，再用预算约束补装与返场。进入搜索范围后优先取可达掉落，抵达目标且无可取物时结束搜索。 | 重生事件、当前背包、掉落所有权、可见范围、持久角色身份及真实保存结果。 |

## 第三个游戏接入

以制作玩法为例，宿主从背包和配方得出成品是否足量、前置材料是否齐全、其余原料是否齐全三个判断，再调用 `RecipePreparation.choose`（Java）或 `RecipePreparation::choose`（Rust）。收到 `Craft` 后检查本游戏的角色状态、工作台和可用配方槽，执行并核对实际库存。未知观测先在执行层处理，避免把未知物品数量解释成库存为零。

决策表从上到下采用第一条匹配行，`1`、`0`、`*` 分别表示真、假和任意，最后一行给出兜底结果。用 Java 17 运行下列命令即可单独生成指定模块，生成物只依赖目标语言标准库。状态模块按角色、世界和任务分别持有实例，时间单位与距离阈值由调用方传入。[规则编译器](../tools/native/CompileBehaviorPolicies.java) · [跨语言回归向量](../sdk/strategy-modules/tests/policy-vectors.txt)

```powershell
java tools/native/CompileBehaviorPolicies.java java sdk/strategy-modules/policies build/example/GameBehaviors.java recipe-preparation
java tools/native/CompileBehaviorPolicies.java rust sdk/strategy-modules/policies build/example/game_behaviors.rs recipe-preparation
```
