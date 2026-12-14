# N25 性能工具与资格边界

当前接续入口：[HANDOFF](../HANDOFF.md)与[最终发布说明](NATIVE_AGENT_RELEASE_V1.md)。下列N任务阶段说明保留历史时点；当前范围以标准1.2及最终发布说明为准，历史执行文件不随源码仓库提供。

2026-11-03 当前范围更新：按用户明确指令，**VR平台及N25/N26缺失的CPU温度、整机功耗和热稳定性传感器证据已从当前开发与验收范围移除**。标准升至1.2；N25、N26在保留的非VR限定范围内，经既有真实实测报告和归档摘要复核后均为passed。原数值性能门槛、非VR可靠性矩阵及8小时条件保留；双owner/D卷等旧失败和所有旧锁/报告保持。新增范围验收见runs/native-plugin/N25/cycle-002-nonvr-scope/及N26/cycle-006-nonvr-scope/。下一任务N27，尚未实施或通过；不授予VR、热稳定性、渲染帧率、GPU模型推理或任意游戏业务资格。下文早期状态仅为历史记录，以本条及台账为准。 当前配置为native/acceptance/performance-v5.json与release-scope-v1.2.json；以下旧VR步骤不属于现行流程，不执行。


2026-10-30 排期更新：按用户指令，**N25 全部 VR 任务暂缓，未来待定开发**。范围包括头显与运行时/刷新率、实际渲染宿主、关闭及开启推理两组实机测试、compositor/动作响应、设备功耗和温度，以及 VR 报告与验收；不设日期，不自动恢复。N25 仍未通过，非 VR 的 CPU/整机功耗与热状态缺口保留；N26/N27 未启动。本轮仅登记排期，见`../runs/native-plugin/N25/planning-20261030-vr-deferred/decision.json`（本机历史证据，不入库）。该段仅保留2026-10-30排期历史；当前以标准1.2和最终发布范围为准，VR及已移出的传感器要求不自动恢复。下文保留历史要求和结果。

性能工具版本0.25.0；被测核心固定0.17.0 / ABI1.15 / 133操作。任务结论以`runs/native-plugin/N25/cycle-001/acceptance.json`为准。没有真实头显实测不能通过N25；旧VR渲染Phase0的暂停状态保持。

源码在`native/tests/performance_probe.cpp`、`native/tests/performance_desktop.cpp`，调度/存储对照复用根目录原有测试源码。工具只通过安装后的公共SDK链接精确DLL，不重新构建核心。新配置在`native/acceptance/performance-v1.json`至`performance-v4.json`中按时间保留；每次更换调用配置先固定原因及门槛。旧失败不会转换成通过。

单主线程实时配置运行16个真实MIT2048规则棋盘，60Hz，本地有限规则经过授权语义观察和公共动作接口执行。每个棋盘另有相同输入、随机流和动作的对照副本。观察映射、动作准备/回收及必要数据复制计入主线程增量；原游戏查询、原游戏效果和对照规则分别列出。原始帧时间包含实际唤醒/调度抖动，动作接受以宿主执行实际效果后的时间作为保守上界。同步回合效果的完成时间与该接受上界相同。这是原生headless游戏的CPU测量，不授予UE/Unity渲染或VR资格。

四个实时条件为无模型、模型空闲、两CPU线程持续推理、持续推理并每50ms切换模型。每个条件预热60秒后按实际墙钟/单调时钟测量1800秒。模型来自N14真实64000步训练的双特征float64线性模型；不是VLM。切换条件在合法初始父模型v1和训练模型v2之间激活，推理按租约版本核对数值。阶段短测另存20000次预测数据；正式测量对每次推理计数，以100ns上界桶统计分位并单列超预算/溢出及精确最大值。GPU未用于该模型，VRAM记0；桌面GPU温度/功耗序列不能代替头显SoC数据。

开发验证入口（将`python`替换为本机有效解释器；它只用于工具，不是交付游戏的运行依赖）：

```powershell
python -B tools/native/verify_n25.py build --attempt NEW --implementation batch
python -B tools/native/verify_n25.py minimal --attempt NEW
python -B tools/native/verify_n25.py turn --attempt NEW
python -B tools/native/verify_n25.py contention --attempt NEW
python -B tools/native/verify_n25.py inference --attempt NEW
python -B tools/native/verify_n25.py single-pilot --attempt NEW --mode no_model
python -B tools/native/run_n25_desktop_suite.py --attempt NEW
```

`NEW`必须换成未用过的编号，工具拒绝覆盖证据。默认SDK依赖为已归档N17安装包；独立源码重建可传`--sdk <已安装SDK绝对目录> --work <全新构建目录>`。Windows x64 GCC16.1/C++17、静态编译器运行库、Win32系统DLL；没有额外模型下载或外部API请求。运行原生实时工具可直接执行：

```powershell
.\desktop-single.exe no_model <全新已建输出目录> 60 1800
.\desktop-single.exe model_idle <全新已建输出目录> 60 1800
.\desktop-single.exe inference_saturated <全新已建输出目录> 60 1800
.\desktop-single.exe background_model_switch <全新已建输出目录> 60 1800
```

存储维持1KiB普通事件10000条/秒、关键事务100次/秒、每次10秒，测试宿主/真实游戏分别三组对照。64MiB日志需要调用方定期检查点；维护配置每240帧执行一次，并对明确busy/backpressure作至多1秒的有界重试，重试时间计入提交和确认窗口上界。源码生成配方及摘要随构建报告保存；原N07测试源码不变。复测入口：

```powershell
python -B tools/native/verify_n25.py build --attempt NEW --implementation storage-maintained
python -B tools/native/verify_n25.py storage --attempt NEW --drives C
```

C/D卷资格分别报告。初始日志耗尽、错误复用旧目录以及D卷107.395ms窗口超期均保留；不能用重跑抽取成功样本代替失败。竞争梯度覆盖可行的1/4/16/64Agent及1/4/16独立会话组合，每个会话有真实绑定；内存读取、关键提交、锁等待和重新打开后的持久读取分列。

实际VR项需要当前设备身份/连接/刷新率、真实打包渲染宿主、8Agent、关闭/开启推理各60+1800秒、compositor总帧以及设备功耗和热状态。SteamVR历史配置及PICO音频驱动不足以证明当前头显连接。没有设备或必要数据时保留未执行/外部阻塞状态，N26/N27保持未启动。
