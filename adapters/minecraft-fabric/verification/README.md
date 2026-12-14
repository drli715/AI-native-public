# Minecraft 1.20.1 本地功能验证

此目录单独构建一个 Fabric 测试 Mod。它在一次性生存世界内施加固定输入，再从内置服务器读取结果。发布版观察 Mod 独立写出 JSONL。验证器分别检查服务器断言和观察流，进程正常退出仍可能有失败项。

## 复验

1. 从上一级模块执行 `.\gradlew.bat build` 和 `.\gradlew.bat -p verification build`。新建独立的 1.20.1 Fabric 游戏目录，安装发布版观察 JAR、Fabric API，以及 `verification/build/libs/observation-functional-test-1.0.0.jar`。
2. 在**新游戏目录**中新建空文件 `.observation-test-instance`。为该实例添加 JVM 参数 `-Dnative.observation.functionalTest=true`，进入标题界面。驱动创建自己的随机命名存档，完成试验后关闭客户端。
3. 从本目录执行 `python verify_trial.py "游戏目录"`。脚本读取实例的 `stdout.txt` 或 `logs/latest.log` 以及观察文件。成功返回 0，会话号、完整记录数、服务器断言和 JSONL 检查结果分别列出。每轮使用新的游戏目录。

合成、熔炼、进食、穿戴、放置、近战、射箭、点燃下界门、填入最后一枚末影之眼和穿越传送门均使用原版客户端交互或按键。测试预置原料、熔炉、传送门框架和靶标。终局用例在末地测试射击水晶，随后移除其余治疗来源、固定原生龙、将生命设为 1 点并布置最后一击的位置。服务器分别检查打击距离、生命变化、原生战斗管理器的胜利标记和玩家击龙进度；结算后还要观察到字幕界面以及玩家返回主世界。

生产观察协议输出目标、界面、背包、玩家和维度。服务器测试断言可以读取原生实体生命、进度和龙战结果。这些测试专用数据不会成为发布版的观察字段。完整寻路、资源自主获取、跨阶段决策及无预置条件的龙战不属于此固定输入试验。

## 异常用例

- **写入目录故障**。在新实例中将 `native-agent` 建为普通文件，额外添加 `-Dnative.observation.ioTest=true`。完成后运行 `python verify_trial.py "游戏目录" --mode io`，核对写线程停止、界面提示一次及随后的服务器存活断言。
- **单人范围与隐私**。在新实例中额外添加 `-Dnative.observation.filterTest=true`。测试临时切换 1.20.1 内置服务器的局域网发布标志，期间在服务器背包中放入并移走一个哨兵物品，全程不绑定监听端口。运行 `python verify_trial.py "游戏目录" --mode filter`，核对两次基线、越距状态、界面类型，以及发布期间的库存、聊天输入和自定义物品名均未进入观察流。

## 0.2.0 外部控制接口

继续使用上述独立实例和验证标志，每轮另建目录，将客户端标准输出重定向至实例的 `stdout.txt`。两个用例均开启 `-Dnative.observation.control=true`。

- **基本输入和回执**。额外添加 `-Dnative.observation.interfaceTest=true`。启动后从本目录运行 `python verify_control.py "游戏目录"`。测试 Mod 只布置平台、物品与靶标；独立 Python 进程通过发布接口执行输入，并检查成功、拒绝、超时、取消、重读回执和重生旧绑定。
- **终局**。额外添加 `-Dnative.observation.publicEnding=true`。客户端启动后运行 `python verify_public_ending.py "游戏目录"`。测试驱动布置终局并瞄准，外部进程提交最后一击、关闭结算字幕和查询通关状态。游戏关闭后可再用 `verify_trial.py` 核对原生结果，用 `tools/check_victory.py --require-new-victory --require-return` 对该会话的观察文件独立判定。

## 自主策略实机试验

使用独立的 MC AI Gamer 实例，创建 `.observation-test-instance`。将验证 JAR 放在实例外，通过 Fabric 参数 `-Dfabric.addMods=<验证JAR的绝对路径>` 载入。设定 `-Dmc.gamer.verify=natural-fresh` 开始随机空手挑战，或恢复存档后设定 `-Dmc.gamer.verify=natural-resume` 续跑。验证驱动使用该实例的默认无障碍设置完成原版首次启动引导，设置 Gamer 的对应启动参数 `mc.gamer.newWorld` 或 `mc.gamer.resume`，并记录原生龙血量及水晶数。采集、战斗及字幕处理由 Gamer 自主完成。保持外部动作邮箱关闭。

驱动在观察到活着的击龙玩家从末地回到主世界后关闭客户端。可在实例目录创建 `.mc-gamer-stop` 请求正常保存退出，也可设定 `-Dmc.gamer.verifySeconds=<秒数>` 为本轮设时限。下次启动前移除停止文件。用 `tools/check_victory.py --require-new-victory --require-return` 复核续跑，用 `gamer/audit.py --require-complete` 额外复核随机空手单会话路线及生产模组摘要。

在已完成原版首次启动设置的另一个实例中恢复末地快照，以 `-Dmc.gamer.verify=resume-low-health` 和 `-Dmc.gamer.verifySave=<存档目录名>` 复现低血量。驱动将生命设为 8、饥饿值设为 17，并移除副手物品，随后交由 Gamer 自主回血。如果 90 秒内原生生命超过 12，记录 `end_combat_regenerated_from_low_health true` 并保存退出。这项试验使用独立的存档副本。
