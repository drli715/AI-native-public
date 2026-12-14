# Minecraft Java 版 1.20.1 轻量数据采集 Mod 开发文档

设计稿 v0.1，2026-11-22。目标为单人原版生存世界、Fabric、JDK 17。首版交付一个客户端安装的 Mod JAR，以及供本机程序读取的 UTF-8 JSONL 观察流。本文定义接口与验收条件。[当前版本安装、构建和读取说明](../../adapters/minecraft-fabric/README.md) · [源码范围](../../HANDOFF.md) · [0.2.0 动作、回执与通关接口](../../adapters/minecraft-fabric/CONTROL.md)

## 1. 用一次采集定义接口

玩家对准橡木原木，挖掉它，再走近拾取。系统应分别回答三个问题：**玩家瞄准了什么、原坐标的方块是否变化、背包里的原木总数是否增加**。这些事实通常发生在不同 tick。满背包时，前两项仍可能成立。

首版由玩家操作，Mod 只读游戏对象，输出给本地策略或独立判定程序。单人游戏的客户端和内置服务器均在同一 JVM 内运行，各有自己的逻辑线程。首版只录制本地单人世界；远程服务器、其他玩家、隐藏箱子、种子和未加载区块均在范围外。配方等静态知识适合按游戏版本另行导出。

## 2. 工程与构建

建议后续实现放在 `adapters/minecraft-fabric/`，采用 Gradle Wrapper、Fabric Loom 和 Yarn 命名。首次构建可选用下列坐标；实施时需验证依赖解析，并锁定兼容的 Loom、Wrapper 和 JDK 补丁版本。

| 组件 | 开发配置 |
|---|---|
| 游戏与 Java | `com.mojang:minecraft:1.20.1`，JDK 17，Java 编译目标 17 |
| 映射 | `net.fabricmc:yarn:1.20.1+build.10:v2` |
| 运行依赖 | `net.fabricmc:fabric-loader:0.15.11`、`net.fabricmc.fabric-api:fabric-api:0.92.2+1.20.1` |
| 元数据 | 在 `src/main/resources/fabric.mod.json` 设置 `environment: "client"` 和 `entrypoints.client`，将 Minecraft 依赖限定为 `1.20.1`。 |

工程就绪后，在模块目录用 `gradlew.bat genSources` 查看映射源码，用 `gradlew.bat runClient` 启动开发实例，用 `gradlew.bat build` 生成重映射 JAR。将正式 JAR 和对应 Fabric API 安装到一个独立 1.20.1 Fabric 游戏目录的 `mods/` 下进行复验。源码协作仓库只收录自有代码、构建工具、配置和简短交接。

方法签名按固定版本查询。[Yarn 1.20.1+build.10](https://maven.fabricmc.net/docs/yarn-1.20.1+build.10/) · [Fabric API 0.92.2+1.20.1](https://maven.fabricmc.net/docs/fabric-api-0.92.2+1.20.1/)

## 3. 数据从哪里读

在 `ClientModInitializer.onInitializeClient()` 注册两个 tick 回调。客户端描述准星与界面，服务器确认玩家状态、背包及方块变化。

| 数据 | 1.20.1 Yarn / Fabric 入口 | 采样与解释 |
|---|---|---|
| 准星 | `ClientTickEvents.END_CLIENT_TICK`、`MinecraftClient.crosshairTarget`、`BlockHitResult.getBlockPos()` | 先读命中类型，区分未就绪、未命中、方块、实体。命中方块时记录坐标、面、维度和客户端所见注册 ID。 |
| 界面 | `MinecraftClient.currentScreen`、`HandledScreen` 和对应的 `ScreenHandler` | 输出界面类型、容器同步标识和已打开界面的槽位。容器槽位与玩家背包槽位分别编号。 |
| 玩家 | `ServerTickEvents.END_SERVER_TICK`、`server.getPlayerManager().getPlayer(uuid)` | 从服务器玩家读取存活、生命、饥饿、位置、朝向、维度和选中快捷栏。UUID 仅用于进程内匹配，重生后重新取得实体。 |
| 背包与装备 | `player.getInventory()`、`ItemStack.isEmpty()/getItem()/getCount()`、`Registries.ITEM.getId(...)` | 每个非空槽位输出区域、索引、物品 ID 和数量。区分主背包、护甲和副手。主背包索引 0–8 对应快捷栏。按 ID 汇总可排除换槽导致的假增量。 |
| 目标位置 | `ServerWorld.isChunkLoaded(pos)`、`getBlockState(pos)`、`Registries.BLOCK.getId(...)` | 只查同维度、已加载且在交互距离内的坐标。挖掉原木后准星会指向后方，对前一目标保留短时有界观察，以确认原坐标变化。 |

客户端通过线程安全邮箱传递本地玩家 UUID、目标坐标、维度和样本序号。服务器只在自己的回调内访问世界。两个采集线程均复制为不可变数据，再交给后台写入；禁止将玩家、世界、物品栈对象交给后台线程。生命值以点计、坐标以方块计、角度以度计。使用注册 ID（如 `minecraft:oak_log`），避免依赖语言或材质包。首版物品字段覆盖类型和数量，耐久、附魔和药水属性按后续任务扩展。

## 4. 本机文本协议

每次进入世界分配新会话。每条记录含协议版本、会话、来源、来源内递增序号、维度、类型和载荷。客户端与服务器 tick 分别计数，跨线程目标查询用 `target_ref` 显式引用客户端序号。消费者不可按两个 tick 数值相等来配对。以下为合成示例节选，每行独立解析：

```jsonl
{"v":1,"session":"demo","source":"client","seq":8,"client_tick":81,"dim":"minecraft:overworld","type":"target","data":{"kind":"block","pos":[12,65,9],"face":"west","id":"minecraft:oak_log"}}
{"v":1,"session":"demo","source":"server","seq":6,"server_tick":79,"dim":"minecraft:overworld","type":"inventory","data":{"slots":[]}}
{"v":1,"session":"demo","source":"server","seq":7,"server_tick":80,"dim":"minecraft:overworld","type":"block","data":{"target_ref":8,"pos":[12,65,9],"id":"minecraft:oak_log"}}
{"v":1,"session":"demo","source":"server","seq":8,"server_tick":144,"dim":"minecraft:overworld","type":"block","data":{"target_ref":8,"pos":[12,65,9],"id":"minecraft:air"}}
{"v":1,"session":"demo","source":"server","seq":9,"server_tick":153,"dim":"minecraft:overworld","type":"inventory","data":{"slots":[{"area":"main","index":0,"id":"minecraft:oak_log","count":1}]}}
```

第 144 个服务器 tick 确认方块变化，第 153 个才确认背包增加。验收场景要排除附近已有原木掉落物。普通游戏中仅靠库存变化无法证明物品来自某个特定坐标。

**采样。** 建议每 tick 检查准星、界面及背包，变化才输出；连续位置默认每 4 个服务器 tick 采样。新会话、重生、换维度、数据流出现缺口时重发基线。切换维度清空旧目标。玩家未就绪、区块不可用时输出明确的 `unavailable` 原因，避免把未知解释为空气或空背包。

**写入。** 每个会话独立写入游戏运行目录的 `native-agent/observations/<session>.jsonl`。后台单线程写入，消费者只提交已换行的完整记录。有界队列满时先合并连续位置；丢失关键样本后报告来源及丢失区间，再发送基线。游戏线程只尝试非阻塞入队。磁盘写满时提示并停止录制。退出世界时解绑，正常结束时排空并关闭文件。录制仅含任务字段，账号、聊天、服务器地址、完整实体 NBT 和存档路径不进入观察流。

## 5. 实施与实机验收

| 阶段 | 操作 | 验收依据 |
|---|---|---|
| M1 生命周期 | 进入世界 A，返回菜单，进入 B | 两个会话 ID 不同；菜单期间无玩家快照；旧文件关闭；新世界收到完整基线。 |
| M2 目标采集 | 依次瞄准原木、天空和实体，再手动挖掉原木 | 能区分三个目标，服务器记录原坐标从原木变为空气；转头不会混淆两个位置。 |
| M3 背包确认 | 采掘后先停在拾取范围外，再走近；以无法叠加原木的满背包重复 | 第一次先有方块变化、后有原木总量增加；满背包时无假增量；原木换槽不增加总数。 |
| M4 界面与重绑定 | 打开背包、工作台，关闭界面，重生，进入下界 | 槽位命名正确，当前玩家与维度重新绑定，旧坐标查询失效。 |
| M5 性能与故障 | 同一场景分别关闭和开启录制各运行 10 分钟，另一次减慢写入端 | 报告回调耗时 p50/p95/p99、队列峰值、丢样数和字节/分钟；正常轮完整行均可解析；慢写轮能检测缺口并重建基线。 |
| M6 发布复验 | 在独立 1.20.1 游戏目录安装 JAR，用本机程序读取 JSONL | 重现 M1–M3，报告列出游戏、JDK、Loader、API、映射、Mod 版本和失败样例。 |

完成 M1–M3 即可验证第一条“MC 状态 → 本机文本 → 独立判定”链路。正式交付再完成 M4–M6。后续增加附近可见实体、熔炉进度或合成输入输出时，每项都补上来源、采样条件、未知值语义和至少一个验收反例。
