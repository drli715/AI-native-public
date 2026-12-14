# Adapter SDK v1

原生核心 0.5.0，C ABI 1.1。`native/include/native_agent/adapter.h` 提供 manifest、映射、缺口报告、请求、命令包、回复和结果的定宽布局。旧 C ABI 1.0 锁保持原样；新锁为 `native/abi/c-abi-v1.1.json`，1.0 的符号、结构偏移和错误码保留。

原生函数：

| 接口 | 行为 |
|---|---|
| na_adapter_preflight | 校验结构、宿主身份、观察、反馈、方向需求和映射一致性，返回有界缺口及补救信息 |
| na_adapter_add_mapping | 在完整校验后复制注册新映射；失败时原 manifest 保持原样 |
| na_adapter_prepare | 校验身份、权限、期限及语义动作，将能力／参数转换为注册的宿主命令包；不执行宿主效果 |
| na_adapter_complete | 核对身份、请求和动作编号，转回授权观察或已确认结果；丢失、损坏和不匹配结果不变成成功 |

四个接口均同步、不保留指针或回调、不自动重发动作。C++ `adapter.hpp`、C# `Adapter.cs`、Python `native_agent.adapter` 使用这些相同接口实现 CommandAdapter。新增映射由适配包定义，核心不认识测试宿主的计分或命令名称。

从 `template/adapter_manifest.json` 开始填写游戏 Build、实例／世界代次、协议、真实能力、线程、权限、单位、观察映射和各方向的任务需求。模板故意处于未就绪状态；缺少能力时预检应列出缺口。没有重置能力的 QA 包可要求人工准备独立局，但任务包必须明确声明，不能偷偷跳过必需能力。

作者配置规范是 `native/schema/adapter-manifest-v1.schema.json`。`native_agent.manifest` 的严格字段读取器和原生预检共同执行校验；JSON 字符上限之外，还检查实际 UTF-8 字节和 int64／uint64 范围。编译工具只在开发机使用：

```powershell
python tools/native/compile_adapter.py adapters/native-fixture/adapter_manifest.json --library package/bin/libnative_agent.dll --output package/fixture.namp --report report.json
package/bin/native_agent_host.exe --adapter-preflight package/fixture.namp 15
```

NAM1 文件包含 4 字节 magic、little-endian uint32 长度和完整 POD manifest；长度、版本和布局必须匹配已发布 ABI 锁。该格式当前只声明 Windows x64；不把它当作通用跨平台序列化。C++ 可直接构造 manifest 或用 `read_manifest()` 读文件，无需 Python。示例相对路径按实际安装目录替换；编译工具非零退出时查看报告，不应激活未就绪配置。

映射上限为 8 个命令、每命令 8 参数、8 个观察字段、16 个方向需求。最多返回 32 条缺口，额外数量在 omitted_count 中明示。标识符使用有界 ASCII；文本值保留 UTF-8 字节并限制 95 字节加 NUL。能力参数按类型映射为独立字段，不能拼成 shell。向量按 meters_per_host_unit 转换，坐标轴必须与声明的 frame 对齐；其他坐标变换由适配包明确实现，核心不猜测引擎坐标约定。

OBSERVE／EXECUTE／QUERY／CANCEL 的可用性来自 manifest 和每个命令映射。取消映射不存在时返回 unsupported；请求取消不表示已经停止。非幂等能力不因传输失败自动重发；QUERY 使用同一 action_id 和新的 request_id 核对。终态必须由宿主确认，未确认或关联不符则保留 outcome_unknown；完整动作状态机、去重和恢复在 N09／N16 验收。

调用顺序为 prepare → 宿主传输 → 刷新当前 context → complete。context 是宿主的真实授权快照，不能来自模型提议；完成时更新单调时钟，并提供当前宿主 tick／模拟时间、世界和实体有效性。各进程的单调时间须由适配器归一到接收方时钟域。同步 transact 辅助方法刷新本机单调时间；动态世界的快照和线程切换由宿主集成方负责，N06 将验证生命周期和主线程亲和性。当前准备的命令包保留 execution_thread，不能据此声称已自动完成线程调度。

NAP1／NAR1 示例消息为版本前缀、空格、POD 的 hex 和换行，上限 16 KiB。C++ SDK 修订 1.0.1 在完整验证后才提交解码结果；损坏输入不改写输出。MessageTransport 不可复制，失败后停止继续写请求；CommandAdapter 使用原传输对象的状态，不复制连接。它操作调用方提供的输入／输出流；流的超时、取消和断开必须由具体连接实现提供，不能在引擎主线程使用无界阻塞流。示例与评测工具通过参数数组启动专用宿主，没有 shell。每条命令数据都独立编码，带引号、分号和 $() 的文本只作为值传输。

`native-fixture/` 是带可变整数、位置、文本及结果查询的原生状态型测试宿主适配包；它不是 UE、Unity 或真实命令游戏。宿主初始值 41，读取或连接不会清空它；动作确实修改状态并由后续观察读回。其初始身份是测试配置，跨进程重启的身份发现和恢复不属于本示例的通过声明。`--drop-once`／`--stall`／`--world-4` 是验收故障注入开关。所有结果按测试宿主分类留证，不能替代 N18～N20、N25 或游戏业务指标。
