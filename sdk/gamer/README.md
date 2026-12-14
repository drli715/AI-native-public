# Gamer 开发套件 0.22.0

Windows x64 原生玩家模板。冻结 Native Agent 核心 0.17.0 / C ABI 1.15 / 133 操作。宿主沿用 N20 的真实 MIT2048 命令游戏；新增目标、玩家策略和判定都在套件扩展层。运行不需要 Python、编译器、游戏编辑器或模型服务。

## 任务

固定任务包 `mit2048-fixed.gac` 含 24 个目标：8 例达到 32 方块（最多64动作），8 例得分256（最多96动作），8 例存活48步（最多48动作）。每个目标使用同一组8个种子。任务包在首次实施前冻结，不根据结果调整。新游戏或新目标应创建新的任务包与验收证据。

## 重点

玩家只读取游戏公开的棋盘、分数、合法动作、步数和最大方块。策略输入 `PlayerView` 不含种子、随机数状态、QA标签、原始协议或宿主句柄。启动器用种子准备新的独立游戏局；这不是策略的输入，也不是对现有场景的重置。游戏动作必须经公共SDK准备、真实宿主执行、SDK核对及新观察确认。单步观察还经过独立合并/出生规则检查。

`greedy` 按可见棋盘评估合法动作，偏好空位与合并得分；`first` 按上、左、下、右选择第一个合法动作。两者都确定、无搜索未来随机出生。`Strategy` 可替换；游戏映射和任务判定由 `GameExtension` 扩展。该交付是2048玩家开发模板；棋盘状态结构与评分需按其他游戏改写扩展层，不代表任意游戏通关或最优策略。

## 目标与运行

解压 `native-agent-gamer-0.22.0-win64.zip` 后，在该目录使用 PowerShell：

```powershell
.\gamer-runner.exe --preflight --out preflight-new
.\gamer-runner.exe --policy paired --jobs 4 --out paired-new
.\gamer-runner.exe --policy first --out first-new
.\gamer-runner.exe --policy greedy --policy-config greedy.policy --out configured-new
.\gamer-runner.exe --policy paired --jobs 4 --stop-after 5 --out resumable-new
.\gamer-runner.exe --policy paired --jobs 4 --resume --out resumable-new
.\gamer-runner.exe --policy greedy --pause-after 4 --pause-ms 100 --out live-pause-new
```

`--game`、`--manifest`、`--pack` 可指定路径；含空格的路径使用引号。`--out` 必填，首次运行必须为新目录。程序以参数数组启动宿主，无shell字符串执行。控制器拥有每个子进程的Windows Job，退出时排空，强杀控制器时系统终止所属游戏进程。

退出码：0表示批次执行完并导出报告，具体任务成功与失败见报告；2表示配置、文件、恢复校验或命令错误；3表示计划停止或检测到中断未提交的局；4表示预检能力缺口。任务失败、错误和超时不会被丢掉，也不会仅凭进程退出码变为成功。

`--stop-after N` 在完整任务配对提交的边界停止。恢复绑定游戏EXE、manifest、任务包、策略配置、动作成本上限、超时和暂停配置；参数必须相同，`--jobs`可变。已提交配对不重跑。中断时的active标记会产生 `outcome_unknown`；`--resume` 导出保守结果并返回3，不自动重新开局。由用户明确决定是否在新的目录启动新的实验。检查点用校验和与持久原子替换防止意外截断；它不是防篡改签名。

`--pause-after` 是同一个仍存活的游戏实例在指定动作数后的暂停示例。恢复先重新观察并验证棋盘、分数及步数，随后继续行动。它不声称游戏进程已销毁后能恢复其权威棋盘。响应丢失/断开/超时保存未知结果并退出本局，不盲目重发。

## 验收标准与输出

`report.json` 提供每策略完整分母、成功率、状态计数、分数及每例数据；`report.md`、`scores.csv` 为可读和表格导出。状态包括 `succeeded`、`failed`、`error`、`timeout`、`not_run` 和 `outcome_unknown`。`cases/<任务>/<策略>/` 保存真实进程身份、轨迹、请求/响应原始协议和结果；每个实例的序列、世界代次、动作、观察、目标与剩余预算可关联。回放仅为观察性轨迹，不保证墙钟或游戏确定性恢复。

成本单位为确认动作数、协议请求数、局部候选评估数和模型调用/令牌/费用（本配置全为0）。`wall_us` 包含启动、IPC和排空；`decision_ns` 单独测量本地策略。配对比较应按相同任务ID查看，不以成功例子子集替换完整分母。性能/VR/长时资格仍由N25/N26验收。

任务格式：首行 `GAC1`，随后制表符分隔 `id seed goal target max_actions`；goal为 `tile`、`score`、`survive`，最多256任务、单局最多120动作。ID使用小写字母、数字和连字符。动作预算额外受 `--cost-limit`（默认128）限制，`--timeout-ms` 默认3000。`greedy.policy` 格式为 `GREEDY1 empty_weight gain_weight`，权重0～10000。

## 独立源码构建

先解压源码ZIP到新目录，使用N17锁定SDK（其确切DLL摘要见 `N22-LOCK.json`），再执行：

```powershell
cmake -S sdk/gamer -B build-gamer -G "MinGW Makefiles" -DNATIVE_AGENT_SDK="D:/path/native-agent-0.17.0" -DCMAKE_CXX_COMPILER="D:/msys64/ucrt64/bin/g++.exe" -DCMAKE_MAKE_PROGRAM="D:/msys64/ucrt64/bin/mingw32-make.exe"
cmake --build build-gamer --parallel 2
cd build-gamer
.\gamer-runner.exe --preflight --out preflight-new
.\gamer-runner.exe --policy paired --jobs 4 --out paired-new
```

构建只链接安装SDK的公共头、导入库和冻结DLL，不编译或包含核心内部源码。`command-game` 从未改动的N20宿主源码及MIT原游戏规则重建。MinGW UCRT64为本轮验证平台，其他系统未验证。

新增策略时实现 `gamer::Strategy::choose(const PlayerView&)`，并在 `main.cpp` 的策略选择及命令参数校验处注册；例如改变 Greedy 权重或添加可见状态搜索。新增游戏时实现 `GameExtension` 的合法观察转换、完成条件和结果检查，以及 `HostDriver` 的实际宿主传输，更新能力预检和任务配置。每次扩展单独冻结评测集。核心源码保持冻结。

依赖：Windows系统库、随包冻结核心、MIT2048规则（提交90343eb）。许可证见 `MIT2048-LICENSE.txt` 和 `THIRD_PARTY.md`。原始规则与移植来源记录随源码交付。
