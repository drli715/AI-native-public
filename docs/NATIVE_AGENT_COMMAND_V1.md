# Native Command v1

实现入口：`native/host/commands.cpp`。当前0.11.0 / C ABI1.9有75项操作，每项直接调用对应C函数。`--list-operations`返回完整操作名和参数表；N11的7项策略操作、图配置编译与中断确认见[策略说明](NATIVE_AGENT_POLICY_V1.md)，N10的感知入口见[感知说明](NATIVE_AGENT_PERCEPTION_V1.md)。SDK可直接使用C ABI／C++／C#／ctypes，也可使用Python CommandClient维持持续连接。下文保留初版协议与后续扩展说明。

```powershell
./native_agent_host.exe --list-operations
./native_agent_host.exe --call na_get_version
./native_agent_host.exe --stdio --role player
```

持续连接使用 ASCII 请求行：`request_id operation arg...`。request_id 是正整数；参数是独立无空白 token。每条响应一行 JSON：`{"id":1,"status":0,"error":"ok","result":...}`。进程退出码表示传输／启动状态，操作错误读取 status；与直接 API 的数值和语义相同。进程退出后资源句柄失效；有状态操作使用持续连接或嵌入 API，不为每帧启动 CLI。

示例输入：

```text
1 na_get_version
2 na_runtime_create 8 1 0
3 na_runtime_get_info 1
4 na_agent_reserve 1
5 na_agent_release 1 1
6 na_runtime_destroy 1
```

示例中的句柄仅用于说明；客户端必须使用实际返回值。运行目录的程序名、实际句柄和系统时钟均由已实现宿主提供，不是游戏观察或动作效果。

POD 输入使用 C ABI 默认布局的十六进制字节，长度必须精确等于 struct 大小；当前平台是 Windows x64、little-endian、默认 8 字节对齐。这是命令数据的二进制包裹，不是语义 JSON 转码器。Python `command_client.pack()` 从有类型 ctypes 结构生成字节；其他语言按已安装 ABI 锁填充。跨平台将需要新明确的序列化配置，不推测兼容。

`na_runtime_create` 参数为 max_agents、abi_major、abi_minor。其他参数表由 operations／--list-operations 发现。validate_action 的能力参数用 `-` 表示未知能力，返回 unknown_capability；验证器只校验，不执行游戏动作。客户端整数解析必须保留完整 uint64 精度。

元操作：

| 操作 | 参数与结果 |
|---|---|
| operations | 无参数，返回当前 31 项稳定公开核心操作及参数 |
| batch | 一个 hex token，解码为最多 32 条请求行，返回每项完整结果；重复 ID／嵌套批量／订阅控制在执行前拒绝；其他操作错误逐项保留 |
| subscribe | after_sequence；之后产生独立 JSON 事件行，不占请求 ID |
| unsubscribe | 停止主动通知 |
| events | after_sequence；查询有界历史并返回 gap、latest、events |

单请求最多 65,536 字节；超长帧丢弃至换行并明确返回 invalid_argument，下一条合法请求仍可使用。资源变化事件历史最多 128 条；丢失旧历史时报告 gap，不静默声称完整。这些是当前同步资源操作的调试通知，直接请求结果逐条返回；尚无游戏任务／后台动作进度，N08／N09 新增后须扩展接口和复验。

--role 在宿主启动时固定：player=1，team=3，qa=5，admin=15。调用中不能提高授权；验证／适配上下文包含超出主体的位会直接返回 permission_denied。QA 不自动获得环境管理位。启动宿主的集成方必须是可信授权方；这个本地 stdio 协议没有网络身份认证。角色只能操作本命令进程创建的资源句柄。CLI 不注册或执行外部程序／shell；适配接口只准备和核对已注册协议消息，由宿主集成方传输。

适配操作为 na_adapter_preflight（manifest_hex directions）、na_adapter_add_mapping（manifest_hex mapping_hex）、na_adapter_prepare（manifest_hex request_hex context_hex）、na_adapter_complete（manifest_hex packet_hex reply_hex context_hex）。结构输出包含 hex，预检同时给出可读缺口，完成接口在错误时仍返回 outcome_unknown。配置数据较大，使用持续 stdin 连接，避免操作系统 argv 长度限制。`--adapter-preflight <file.namp> <direction-mask>` 是同源文件预检入口，使用 NAM1 格式；详见 `adapters/README.md`。

生命周期操作包括 host attach/detach/info/event、session create/destroy、agent bind/unbind/info/observe、dispatch begin/check/end。宿主配置／事件／会话／绑定／观察源管理要求 environment_admin 位；dispatch 检查 Agent 授权和该连接所拥有的令牌。begin 只产生准备包和执行令牌，实际宿主交换由集成方完成，再用 end 核对。end 的 reply 参数可用 `-` 表示未确认；该连接退出时结束遗留令牌，再释放 Runtime。核心不在进程退出时清空外部游戏。规则见 `NATIVE_AGENT_LIFECYCLE_V1.md`。

Python CommandClient 通过参数数组和 shell=False 启动宿主。它是单消费者客户端，call 返回响应，独立事件暂存为最多 128 条并记录 dropped_notifications；read_event 可接收已订阅事件。多线程高频调用使用原生 ABI 或自行提供请求多路复用，不共享此客户端的读取端。

可选 diagnostics C++ 库目前属于宿主内部诊断组件，其原始 C++ 符号不属于稳定产品契约；对外调试能力在 N17 定义后必须加入同源接口。后续新增任何稳定核心操作须更新 ABI 锁、枚举、命令、包装及验证；当前 N04 证据不会自动覆盖未来操作。
