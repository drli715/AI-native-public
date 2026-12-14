# 本地行为树与策略接口（0.11.0 / ABI 1.9）

N11 提供内置有界解释器。图版本1，最多32个节点、8个子节点、2个叶参数、每 Runtime 最多64个同时加载的策略。宿主在游戏owner线程提供已发布的同身份、同序号、同采样时间的观察；条件读取此授权快照，策略结果不写回游戏权威状态。策略模块可通过 `NA_ENABLE_POLICIES=OFF` 裁剪，7个API保留并返回 `NA_UNSUPPORTED`。

## 节点和执行

Sequence 按顺序执行，遇 Failed 短路；Selector 按顺序尝试，遇 Succeeded 短路。两者记忆 Running 子节点与遍历游标，不在每帧重复启动已完成的子节点。条件支持 bool/int 的相等、不等，int 的大于等于和包含位；字段缺失或类型不符判失败。条件访问时读取当前观察；已经通过的条件不会自动变成响应式守卫，需要宿主显式 interrupt/restart。

Action 叶的 key 是能力名，External 叶的 key 是宿主现有行为树/状态机/本地策略标识。两类叶均返回一个唯一token、策略revision、观察序号、期限和复制的参数。Running 期间再次 tick 返回同一token，执行桥必须按token去重。核心不执行叶代码、不存函数指针、不启动线程、不等待网络或模型。Action 意图仍须通过N09 `na_action_submit/prepare/complete` 接受能力、权限、时限、世界、角色及结果核对；策略成功不能冒充动作已完成。

每 tick 的 max_visits 为1..256，budget_ns 为1..5000000；每次结构转移、条件/叶访问计入visit。预算用完保留游标，下一tick继续。budget_ns 是解释循环的合作预算，包含整个C API、锁等待和OS调度的实际时间另计，不宣称硬实时。无递归、无图内循环，最大路径32。图验证拒绝环、共享子节点、不可达节点、错误索引/版本/名称/类型和越界参数，失败不替换旧图。无待执行请求时可load替换；restart重置为Idle并更新revision；终态稳定到显式restart/load。

## Running、中断与线程

`na_policy_resolve(runtime, agent, token, result)` 接受 Succeeded(2)、Failed(3)、Interrupted(4)，可由worker提交。反馈只结束该叶，不携带新世界状态或新动作。重复终态反馈返回Conflict；旧token返回InvalidHandle。超过叶期限、暂停、断连、角色销毁和世界切换在下一policy get/tick/resolve时提出中断；宿主应每帧poll/get或事件后立即get。中断是停止请求：state=Interrupted、cancel_requested=1、token保留；晚到成功/失败返回OperationCancelled。外部执行端确认停止后resolve Interrupted才能清除token。load/restart拒绝未消费token，clear/Runtime销毁拒绝未确认工作。叶已有终态反馈时clear可释放，不再有运行中的回调。宿主中断动作还须沿N09取消/查询协议核对；policy停止不代表物理动作已停止。

load/tick/restart要求宿主owner，clear要求原load线程；get/resolve/interrupt可跨线程，C API串行化状态，返回复制POD。没有核心回调或跨ABI对象，执行端持有自身资源、线程与异常边界。C++ `ExistingPolicy` / `ExistingPolicyBridge` 复用现有引擎begin/poll/cancel：宿主根据引擎线程要求，在自己的owner pump或worker调用bridge；不会在核心tick调用bridge。poll返回Running时不resolve；异常转换为Failed；cancel只有真实停止才返回true。可能阻塞的策略必须放宿主有界worker或隔离进程，不能在引擎主线程执行。不可合作的worker无法由核心强杀；核心保持停止请求、拒绝替换和释放，由宿主隔离/退出处理。

## 机器入口和示例

七项同源操作为 `na_policy_load`、`na_policy_tick`、`na_policy_get`、`na_policy_resolve`、`na_policy_interrupt`、`na_policy_restart`、`na_policy_clear`，参数见 `native_agent_host --list-operations`。命令形式load/tick使用ABI固定POD十六进制，和C/C++、C#、Python接口相同。机器policy操作属于可信宿主桥，要求environment_admin并仅操作该连接拥有的runtime；动作仍受会话角色权限控制。

源码树编译图：

```powershell
python tools/native/compile_policy.py adapters/oss-2048/policy-first-legal.json --output first.bin
python tools/native/compile_policy.py adapters/oss-2048/policy-last-legal.json --output last.bin
native_agent_policy_demo.exe first.bin last.bin new-evidence-dir 32 16
```

已安装编译工具在 `share/NativeAgent/tools/compile_policy.py`，自动使用同包的 `python` 绑定目录。工具严格验证JSON schema，不加载DLL；`--machine --runtime <id> --agent <id>` 输出可直接送入持续机器连接的load命令。图是配置数据，不含脚本或可执行代码。开发包的预编译 `share/NativeAgent/policies/first.bin` 和 `last.bin` 可直接供纯C++ demo运行，无须Python。

demo是实际MIT2048原始规则的原生嵌入宿主；条件决定合法移动，动作经过N09执行、宿主确认，再把终态反馈给树。中途替换方向优先级，保存观察/策略/动作/宿主回包和独立配对棋盘。该功能证据不授予0.11.0新版实时资格；UE/Unity实包、真实模型、VR及最终发布由后续任务验收。
