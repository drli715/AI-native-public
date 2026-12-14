# Teammate 开发套件 0.23.0

运行包解压后，双击 `Player/CoopRescue.exe` 进入本地双角色小游戏。蓝色角色由玩家控制，橙色角色由 C++ 队友策略控制；移动、拾取、护卫、伤害和出口结算均在 Unity 游戏内执行。无需 Python、编译器、Editor、账户、模型或网络。实际资格为 Windows x64 / Unity2022.3.62f1c1 / Mono，功能测试使用 `-nographics`；未授予图形、导航、IL2CPP、实时、VR、长时或 N27 资格。

WASD 移动玩家；E 协助拾取，F 跟随，G 支援，H 停留，O 切换玩家在线状态；T 接管橙色角色，IJKL 手动移动。交互场景默认支援任务；批测中的协助场景提供绿色拾取物。重新启动游戏建立新世界。交互示例保留720动作预算，耗尽后安全退出本次队友会话；不是无限运行产品。

在运行包根目录执行以下 PowerShell 命令。`--out` 指向新的证据目录。

```powershell
.\native\teammate-tool.exe preflight
.\native\teammate-tool.exe verify
.\Player\CoopRescue.exe -batchmode -nographics --evaluate --out "$PWD\evidence"
```

批测读取 `Player/CoopRescue_Data/StreamingAssets/scenes.json`。原始12项任务先冻结，再以同预算的协作策略和独立策略分别运行。独立策略主动收集可见物资后前往出口，忽略队友指令；速度、初始状态、模拟时间及动作上限相同。六类场景各两项；部分变体只改变拾取位置，不代表12种独立玩法。

每例输出 `result.json`、`game-trace.jsonl`、`native-trace.jsonl`；协作例还输出 `checkpoint.json`。总报告固定每策略12的分母，包括失败、错误与未运行。`status` 表示该策略的运行及适用断言结果，游戏结果单列 `escape`、`health`、`pickups`、`teamScore`；独立策略运行通过不表示玩家存活或遵从队友指令。评分为拾取数×100＋存活且双角色到达出口×100＋最终生命值取整。人工干预计初始指令、替换、重连后指令和接管/归还，自动暂停/恢复不计；策略不假称减少干预。`decisionNs` 不包含动作效果，响应从发布指令/离线事件到 Unity 接受动作、确认取消或进入停留，另记墙钟与模拟帧。

停止恢复示例在每局第300帧发送停留，确认游戏动作排空后暂停同一个实际世界，保存身份、预算和权威状态指纹，等待30个引擎更新后核对并恢复。检查点是同一存活世界的核对记录，不能用来重建被杀死的游戏。更换世界须创建新会话；不得将旧动作、句柄或未知结果重新投递。运行库对 `outcome_unknown` 阻止继续派发。游戏关闭先停止自身移动再销毁原生运行时。

从源码包构建本地扩展：

```powershell
cmake -S sdk/teammate -B build/teammate -G "MinGW Makefiles" -DNATIVE_AGENT_SDK=D:/path/native-agent-0.17.0
cmake --build build/teammate --parallel 2
```

使用64位 MinGW UCRT64；公共 SDK 和冻结 DLL 的摘要见 `N23-LOCK.json`。Unity 项目在 `adapters/teammate-unity`，将 `teammate.dll`、`libnative_agent.dll` 放入 `Assets/Plugins/x86_64`，将任务包放入 `Assets/StreamingAssets/scenes.json`。设置 `TM_BUILD_ROOT` 为输出目录，用现有 Unity 许可证执行：

```powershell
Unity.exe -batchmode -nographics -projectPath adapters/teammate-unity -executeMethod TeammateGame.Editor.BuildEntry.Build -quit
```

推荐使用源码中的 `tools/native/verify_n23.py` 完成暂存、构建和验收；它只用于开发。CMake 与 Unity 都不重建冻结核心。

新游戏实现自己的权威效果/观察桥，并替换 `Strategy::choose`。原生接口在 `include/teammate/kit.h`，语义和限制见 `docs/NATIVE_AGENT_TEAMMATE_V1.md`；适配包声明见 `adapters/teammate-unity/adapter_manifest.json`。所有机器调用均走导出的 C ABI；命令工具提供预检与契约验证。不得把测试控制权、隐藏规则、QA真值或凭据加入策略观察。
