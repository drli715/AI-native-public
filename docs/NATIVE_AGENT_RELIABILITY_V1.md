# N26 非 VR 可靠性资格与复核入口

当前接续入口：[HANDOFF](../HANDOFF.md)与[最终发布说明](NATIVE_AGENT_RELEASE_V1.md)。下列N任务阶段说明保留历史时点；当前范围以标准1.2及最终发布说明为准，历史执行文件不随源码仓库提供。

2026-11-03 当前范围更新：按用户明确指令，**VR平台及N25/N26缺失的CPU温度、整机功耗和热稳定性传感器证据已从当前开发与验收范围移除**。标准升至1.2；N25、N26在保留的非VR限定范围内，经既有真实实测报告和归档摘要复核后均为passed。原数值性能门槛、非VR可靠性矩阵及8小时条件保留；双owner/D卷等旧失败和所有旧锁/报告保持。新增范围验收见runs/native-plugin/N25/cycle-002-nonvr-scope/及N26/cycle-006-nonvr-scope/。下一任务N27，尚未实施或通过；不授予VR、热稳定性、渲染帧率、GPU模型推理或任意游戏业务资格。下文早期状态仅为历史记录，以本条及台账为准。 当前配置为native/acceptance/performance-v5.json与release-scope-v1.2.json；以下旧VR步骤不属于现行流程，不执行。


2026-11-03；验收工具 **0.26.4**；冻结核心 **0.17.0 / ABI 1.15 / 133 操作**；Windows x64。

**cycle-005-nonvr 非 VR 可靠性矩阵独立子任务通过。完整 N26 仍 blocked，N27 未启动。** N25 的 CPU 温度、整机功耗/热状态缺口仍保留；实际 VR 设备及关联验收继续暂缓，不自动恢复。

本轮核心、绑定、适配和原压力驱动没有修改。复用了 cycle-004-local8h 同一原生 ASan 进程 28800.125 秒的真实证据，重新验证全部 ZIP 成员与日志分片，未启动新的 8 小时测试。非 VR 故障/宿主补验是独立有界测试，不能表述为各引擎新增了 8 小时资格。

## 任务

覆盖开发标准第 7 节适用的身份/生命周期、并发/时序、动作副作用、持久化、模型/记忆、接口/权限、宿主/后端及四方向效果。逐点结果及直接证据见 `../runs/native-plugin/N26/cycle-005-nonvr/matrix.json`（本机历史证据，不入库），本轮反馈见 `../runs/native-plugin/N26/cycle-005-nonvr/RESULT.md`（本机历史证据，不入库）。

## 重点

发布 DLL 的 SHA256 必须是 `6cf6f9cc1972d9f63a928670b5ef882250a46255c04a6dbbc08423597dd8f0aa`。原 8 小时 ASan DLL 是同源的独立检测构建，二者的二进制摘要不同并分别保留，不混称同一 DLL。Windows ASan 不提供 TSAN/LSan 资格；本轮采用既有并发不变量、分配追踪、退出回收及内存/句柄/线程时间序列作为明确的替代检查，不能证明所有潜在数据竞争不存在。

存储满检查仅在独立测试进程中替换冻结 DLL 的 WriteFile 导入槽，对两个确切的临时文件返回 Windows ERROR_DISK_FULL（112）；恢复导入槽后重开检查确认数据和预算。源码与 DLL 文件原字节不改，不填满物理磁盘，不授予硬件断电资格。

真实模型训练是 CPU 数值 SGD；网络错误使用标注清楚的故障注入。既有 MiMo/Qwen 真请求保留原版本与资格，本轮没有新外部 API 请求。GPU 检查只验证 RTX 3060 Ti 硬件队列纹理拷贝争用与感知数据往返，不代表 GPU 推理、渲染帧率或 VR。

## 目标与复核

运行入口为 `tools/native/verify_n26_matrix.py`，各阶段使用新目录、失败即退出，任何历史结果不会被覆盖。当前实现只面向本轮固定证据目录；后续迭代先定义新的 cycle/output 和冻结条件，不能直接覆盖本轮。阶段包括 eight-hour（只读复核既有长测）、core、bindings、interfaces、commands、recovery、crash、hosts、directions、disk-full、gpu。该入口不包含压力测试启动操作。

恢复格式检查由历史 N16 验证器派生，只调整代码位置、期望核心版本、125→133 操作枚举及报告任务名，89 项原断言保留。精确变换和两个源码摘要在 recovery-002/verifier-provenance.json。

## 验收标准与证据

实施前冻结条件在本轮 ITERATION.md 和 acceptance-frozen.json。验收通过须同时有真实执行、结果判定、历史/源码保持性和证据归档；计划或源码文件本身不能通过验收。

本轮原始运行资料位于 `archive/native-plugin/N26/nonvr-005/`，按 runtime-evidence-index.json 的 archive/member/SHA256 恢复。源码 ZIP 及独立 Git 裸仓库 `archive/native-plugin/N26/source-004-nonvr.git` 保留本轮导入快照；它不是旧开发提交。已安装输入包继续使用原 N17/N18/N19/N21～N24 交付索引，避免重复归档。构建目录在逐成员核验后清理。

本轮首次派生验证器写入失败及存储满测试错误复用 CAS 版本号的失败均保留，见 harness-corrections.json；修正的是测试工具和输入，没有修改核心或放宽验收门槛。后续若必须修改原核心/长测负载，或原 8 小时证据无法再支持候选版本，按用户要求停止，不自动重跑长测。
