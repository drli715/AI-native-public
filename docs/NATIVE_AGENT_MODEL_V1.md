# 原生模型 API 1.0（Native Agent 0.12.0 / C ABI 1.10）

2026-10-25用户明确将N12改为MiMo + Qwen双API后端验收，标准版本1.1。此接口运行远程模型；本地即时行为仍使用N11，不依赖网络。本轮没有本地权重、GPU/显存、UE/Unity、VR或N27发布资格。

| provider | 固定模型 | 固定 HTTPS 端点 | 认证来源（按优先级） |
|---|---|---|---|
| 1 | mimo-v2.6-pro | https://api.xiaomimimo.com/v1/chat/completions | AINATIVE_MODEL_KEY、MIMO_API_KEY；api-key头 |
| 2 | qwen3.8-flash | https://maas.qianwenaiapi.com/compatible-mode/v1/chat/completions | QWEN_API_KEY、DASHSCOPE_API_KEY；Bearer头 |

没有任意URL、重定向、自动重试、供应商间借用密钥或根据结果切换模型。Windows系统WinHTTP使用TLS证书验证、TLS1.2和直连；企业代理不在此版本支持范围。非Windows或`NA_ENABLE_MODELS=OFF`保留七个符号并返回`unsupported`。最小本地配置应显式关闭此选项，移除WinHTTP依赖。

`na_model_open(config,&model)`只读取本机凭据并建立有界上下文，不发网络请求。`credential_file`为空时只读进程环境；否则只允许绝对路径且文件名为`.env`，环境仍优先。配置不接受密钥值。请自行准备本机配置，交付包不包含`.env`或凭据。不得把密钥放入命令参数、模型指令、游戏观察、源码或报告。

`na_model_submit(model,request,png,size,&task)`复制输入并立即返回；独立工作线程串行执行该上下文的HTTPS。最多8上下文，每上下文1线程、4槽位（含终态未释放槽位）；队列容量可配置1～4。每上下文最多32次接纳、16～256输出token、10～35000ms总期限。句柄不会复用。所有期限为进程单调时钟，排队时间计入总期限。

输入是512字节以内的公开适配指令、最多8个候选ID、每个最多8维有限数值特征和8维数值观察。可附不超过8192字节、256×256的PNG。图像缓冲只在调用中借用，返回后可释放。核心不读取游戏文件，不自动把身份、序列、预算、路径、源代码、持久化内容或任意环境变量放入模型正文。调用方负责观察授权和图像来源；验收只使用合成数值与图像。指令拒绝明显凭据字段和本机路径，并检查正文不能包含当前供应商实际密钥。

模型只能返回一个候选ID。响应限16KiB、JSON深度16和1024节点；重复键、额外决策字段、截断、非整数或不在候选集合的ID被拒绝。原始供应商错误正文不记录。结果只包含候选、状态、HTTP状态、用量、费用估算、耗时和受限响应ID；请求头不导出。任务结果不是宿主事实，需由适配器通过N10完成派生感知，重新核对身份/观察后再由N11及动作授权层决定执行。

`na_model_get`轮询状态：queued → running → succeeded / failed / cancelled。`na_model_cancel`仅提出停止；排队中的任务不会发请求，运行请求通过关闭WinHTTP句柄中断。确认终态之前，`release`和`close`返回`busy`。终态用`na_model_release`释放；所有任务释放后用`na_model_close`结束线程。**卸载DLL前必须关闭全部模型上下文**；不能在DLL卸载中强行终止工作线程。模型句柄独立于游戏Runtime；销毁Runtime不代替关闭模型。机器命令会在连接结束时取消并清理其自有任务。

缺凭据返回`not_found`，非法配置返回`invalid_argument`，401/403映射`permission_denied`，404映射`unknown_capability`，429映射`backpressure`，其他供应商/网络错误为`io_error`，总期限为`deadline_exceeded`，坏输出为`corrupt_data`或`permission_denied`。取消、超时或无法确认计费结果时标记`outcome_unknown`，保留费用预留并禁止自动重试；请求次数不会因释放而重置。恢复跨进程请求账本属于N16，本接口不允许用旧请求盲目重发。

预算单位为微元人民币。发送前按正文每字节一个输入token，加2048固定余量，图像再加8192token，按输出上限预留；这是保守工程估算，不能替代供应商账单。历史登记费率：MiMo输入/缓存/输出为3/0.025/6元每百万token，Qwen为0.8/0.1/2.7，日期2026-10-17/18；需要按实际账户定期核对。成功按实际返回用量结算；未知结果保留预留。上下文新建会开始新预算，应用应在上层维持跨会话总预算。

七项同源操作：`na_model_open`、`na_model_submit`、`na_model_get`、`na_model_cancel`、`na_model_release`、`na_model_get_info`、`na_model_close`。机器命令沿用POD十六进制协议，模型配置和数据操作均要求admin，且仅可访问本连接拥有的模型。C ABI、C++ `Models`、C# `Models`和Python `Models`使用同一DLL。C++宿主示例（输出目录必须不存在）：

```powershell
.\bin\native_agent_model_demo.exe 1 'D:\YOUR_WORKSPACE\.env' 'D:\new-evidence\mimo'
.\bin\native_agent_model_demo.exe 2 'D:\YOUR_WORKSPACE\.env' 'D:\new-evidence\qwen'
```

每次示例至多6次真实请求（4次语义、2次合成图像），每上下文预算0.2元估算。示例将模型选择经感知/行为树转为真实MIT2048确认动作；等待期间另一Agent继续本地动作。报告分别保存首请求和后续耗时。此示例只检验接入与决策闭环，不证明模型具备完整2048业务策略。
