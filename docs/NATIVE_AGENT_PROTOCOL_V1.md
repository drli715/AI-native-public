# 语义协议 1.0.0

可执行校验器位于 `native/src/contracts.cpp`；公开 POD 布局在 `native/include/native_agent/contract.h`；JSON 投影由 `native/schema/protocol-v1.schema.json` 描述。核心不依赖 JSON 解析库。JSON 是供适配工具使用的投影，不能跳过宿主上下文校验。

major 必须为 1。producer minor 可以包含新增可选信息，但 min_reader_minor 必须不大于 0，且不大于 producer minor；需新读者处理的功能明确拒绝。固定布局结构用 struct_size 检查最小长度，未来尾部可选字段不被当前读者解引用；reserved 字段必须为 0。修改必需字段语义或既有布局须新 major。schema 允许消息顶层的可选扩展字段。

所有身份均非零，host／instance／world_generation 精确匹配；session／agent 匹配且角色存活。entity 参数必须出现在同一世界授权快照的 live_entities 中。能力参数最多 8 个，名称唯一且有类型；支持布尔、有符号 64 位整数、有限实数、文本、三维向量、实体 ID。整数范围与实数范围独立，避免用 double 丢失 int64 精度。文本是最多 95 字节加 NUL 的调用方缓冲区；JSON schema 的字符上限只是结构门槛，转码器仍须验证 UTF-8 字节长度。当前不提供 JSON 转码器。

权限按位授予：player=1、team=2、qa=4、environment admin=8；能力要求的全部位必须已授权。观察不能携带授权之外的数据范围。动作须带合法能力、非零 action_id、当前 observation_sequence、优先级 [-100,100]、单调时钟期限、宿主 tick 有效期。过期／未来观察和不同世界均拒绝。wall_utc_ms 仅用于跨进程关联，不参与本地过期判断；跨进程适配器负责转换到接收进程的单调时钟域，不允许直接比较两个未校准时钟。

错误码 0～12 依次为 ok、invalid_argument、unsupported_version、invalid_handle、capacity_exceeded、unknown_capability、stale_world、permission_denied、deadline_exceeded、unsupported、buffer_too_small、internal_error、stale_observation。校验按结构→版本→身份→时间→能力→权限→参数执行，同一输入返回同一错误。

动作状态定义 accepted、running、succeeded、failed、cancel_requested、cancelled、outcome_unknown；这里只定义数据契约，没有承诺执行器或取消已实现。取消确认、结果核对和幂等执行在 N09 验收。执行线程声明不会自动执行主线程切换，N06／适配器必须落实。
