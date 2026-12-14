# Native Observation 0.2.0

这个客户端 Mod 把单人游戏中的准星、界面、玩家、背包和目标方块写成 UTF-8 JSONL。玩家照常操作游戏。准星来自客户端，方块变化和背包数量来自内置服务器。开放到局域网或退出世界时结束当前录制。

0.2.0 增加本机动作提交、独立回执和原生通关状态。默认只录制；需要让本机程序操作角色时，在该实例的 JVM 参数中添加 `-Dnative.observation.control=true`。[动作协议与 Python 客户端](CONTROL.md)

## 安装和使用

1. 在启动器中选择 Minecraft Java 1.20.1、Fabric Loader 0.15.11 和 Java 17。
2. 把 `native-observation-0.2.0.jar` 和 `fabric-api-0.92.2+1.20.1.jar` 放到**该实例**的 `mods/` 目录。升级时移出同目录中的旧版 Native Observation JAR。
3. 进入单人世界。找一棵附近没有原木掉落物的橡树，站在拾取距离外瞄准并挖掉一块原木，等片刻再走近。
4. 打开实例目录下的 `native-agent/observations/`。每次进入世界产生一个新文件。用以下命令从模块目录读取一次采集，参数换为实际文件路径。

```powershell
python tools/check_log.py "游戏实例/native-agent/observations/会话ID.jsonl"
```

`removals` 给出服务器看到原木变为空气的坐标、准星引用和 tick。`later_increases` 给出其后背包内该物品总数增加的 tick、增加前后的数量，以及之前观察到的目标引用。满背包时可以只有 `removals`。这两项描述发生顺序，普通游戏中掉落物也可能来自别处。`--item minecraft:birch_log` 可切换到物品 ID 与方块 ID 相同的其他原木。

## 构建

在模块目录执行，首次构建需要下载 Minecraft、Fabric 和 Gradle 依赖。本轮使用 Microsoft OpenJDK 17.0.13+11、Gradle 8.7、Fabric Loom 1.6.12、Yarn 1.20.1+build.10。

```powershell
.\gradlew.bat build
python -m unittest discover -s tools -v
```

正式 JAR 位于 `build/libs/native-observation-0.2.0.jar`。`.\gradlew.bat runClient` 使用开发实例。模块中的 Python 工具只依赖标准库。

## 读取观察流

- 用 `session` 区分世界会话，用 `source` 和 `seq` 标识单条记录。客户端和服务器分别计 tick。服务器的 `block.data.target_ref` 指向本会话客户端的 `target.seq`。
- `target` 区分 `block`、`miss`、`entity`、`unavailable`。服务器最多保留 16 个近期目标，离开准星后再观察至多 40 个服务器 tick。只有同维度、区块已加载、与方块的最近距离在交互范围内才读方块。
- `inventory` 给出非空槽位。同一 ID 在 `main`、`armor` 和 `offhand` 中的数量之和才是物品总量。`screen` 提供当前界面的槽位编号 `slot`、区域 `area` 和区域内索引 `index`。空界面槽位省略 `item`。
- `player` 给出存活、生命、饥饿和选中快捷栏。`position` 给出位置和视角，每 4 个服务器 tick 检查一次，在变化或重建基线时写入。
- 只读到最后一个换行符。遇到 `gap` 时，`data.from` 和 `data.to` 是该来源丢失的闭区间，应丢弃跨缺口推断。恢复时同一批次先发 `baseline` 再发快照；若会话在队列满时结束，文件可终止于 `gap`。`unavailable` 说明当前不可观测的原因。
- 正常退出世界后，游戏日志会列出两侧采样耗时的 p50/p95/p99 上界、队列峰值、丢弃记录数、合并位置数和写入字节/分钟。JVM 参数 `-Dnative.observation.disabled=true` 可做关闭录制的对照。`-Dnative.observation.writerDelayMs=150` 用于故障复验，使写线程在每批前延迟 150 ms。

[设计与实机验收场景](../../docs/minecraft/OBSERVATION_MOD_1_20_1.md)
