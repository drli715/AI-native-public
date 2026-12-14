# 可选外部规划 API v1（0.13.0 / ABI1.11）

`NA_ENABLE_PLANNER` 默认 ON，实际实现要求 Windows、`NA_ENABLE_MODELS` 和 `NA_ENABLE_POLICIES` 同时开启；否则八个稳定符号返回 `NA_UNSUPPORTED`。默认初始化不访问网络。调用者必须显式设置 `allow_remote=1` 并选择 MiMo 或 Qwen，凭据仍只从本机环境或绝对 `.env` 路径读取。

规划使用与 N12 相同的固定供应商 HTTPS、独立工作线程、队列容量（最多4）、最大请求数、单调期限、输出token和费用预算。上下文最多8个。取消需等待终态后释放；所有任务释放后方可关闭。卸载DLL前关闭所有上下文，并停止调用线程。不自动重试；传输结果不明时保留费用预留。费用为按固定单价估算的微元人民币，不替代供应商账单；预算在单个上下文生命周期内累计，跨进程预算恢复属于 N16。

宿主先加载本地策略并发布观察，然后构建 `na_planner_request`：1～4个目标、1～8个步骤选项、0～4个记忆键规则和0～8维数值观察。ID范围1～1000000，数值绝对值≤1e9，模型输出最多4个有序步骤。步骤ID由适配/任务包映射到正常动作或策略节点；每次执行仍须走 `na_action_submit` 等既有授权、前置条件、结果确认流程。

发送的数据只有调用者显式选择的数值观察、目标、候选特征、记忆键ID及数值上下界。世界/Agent/会话标识、策略版本、记忆版本、内存/数据库内容、完整游戏状态均不自动发送。没有自由文本、工具调用或文件访问入口。调用方负责仅选择已获授权的可外发数据；此接口不推断某个数值的隐私含义。`allow_remote=0` 在读取凭据/创建传输前拒绝。密钥只用于TLS请求头，不进入模型输入、返回结构或日志。

`submit(planner,runtime,agent,request)` 是宿主线程操作，要求当前观察序号和策略revision完全匹配且未暂停。请求和输入被复制，异步期间本地tick继续。`get` 可在其他线程轮询，返回仅包含通过严格JSON校验的提案；坏输出只返回状态、统计及安全响应ID。原始模型文本不对外暴露。

`review(planner,task,runtime,agent)` 必须在宿主线程调用，检查绑定的运行实例、角色、当前观察、策略revision、世界/实体代次、暂停和请求期限。迟到或来自其他角色的结果被拒绝，输出清零。复核是当时的只读快照，不是执行许可；复核后环境变化仍由动作和记忆接口再次校验。复核不加载策略、不增加权限、不提交记忆，不修改游戏权威状态。

提案包含供应商、响应ID、token、费用、排队/请求/总耗时、世界、观察和策略版本。记忆提案只有白名单键ID、范围内数值和由宿主保存的 `expected_version`；宿主可审查或拒绝。N14负责独立的事务验证、去重、撤销与训练闭环；LLM文本不是权重更新。

同源命令：`na_planner_open config_hex`、`na_planner_submit planner runtime agent request_hex`、`na_planner_get planner task`、`na_planner_review planner task runtime agent`、`na_planner_cancel planner task`、`na_planner_release planner task`、`na_planner_get_info planner`、`na_planner_close planner`。机器宿主要求管理员显式启用远程功能；运行实例和规划句柄归当前连接所有。C++ `planner.hpp`、C# `Planner.cs` 和 Python `planner.py` 使用同一ABI。

本地离线行为由任务包选择继续、暂停或退出。本轮示例选择继续本地策略；禁用规划后仍可直接使用 N11。N13没有新的实时/VR性能、UE/Unity、训练、N25/N26或N27资格。
