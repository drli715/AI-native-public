# 动作生命周期（0.9.15 / ABI 1.7）

C/C++、C#、Python和机器入口提供同源9项操作，语义协议1.0.0、旧错误码0～23及旧POD不变。

1. attach现有宿主、创建session、绑定Agent并发布授权观察后，na_action_submit复制动作。逻辑身份含host/instance/world/session/agent/action_id及实体代次。每Agent使用递增非零action_id；同编号同语义复用记录，异参或有效条件改变返回conflict。未用值字段、填充、终止符后字节不参与比较。
2. na_action_prepare获得交换租约（execute=2/query=3/cancel=4），先na_dispatch_check再由owner发送packet，随后na_action_complete消费租约。prepare/check/complete须在owner线程，其余操作元数据串行保护可跨线程。游戏代码不在核心锁内执行，核心不保存游戏回调。
3. 未handoff取消可本地cancelled；发送后na_action_cancel仅记录cancel_requested。只有宿主回执可确认cancelled/succeeded/failed，取消不等于停止。首个确认终态保持；矛盾终态conflict；重复租约消费invalid_handle；旧进度不覆盖新修订或终态。reply.sequence为可选单调修订（0表示未提供）。
4. 无响应或传输失败保持outcome_unknown并要求核对。非幂等宿主不能重发，只能query或显式退出。幂等映射且unknown、无未结束execute租约时可同ID重试，最多3次，期限/观察/世界/实体条件仍须有效。宿主须在效果边界按完整identity+action_id去重；核心不承诺无此能力的宿主exactly-once。
5. na_action_export输出version=1的2056字节快照（144字节info、规范化动作、FNV-1a校验）。na_action_recover仅合并同一存活会话仍保留的记录：最大已用执行次数/修订号，合并取消意图，不回退终态；已发非终态进入unknown，有活跃租约busy。快照不提供身份认证，不能加载不可信来源。跨进程重建、强杀、迁移属于N16。
6. na_action_get查询七态、意图、核对标志、能力、已用执行次数、租约数和有效性错误。世界/实体/会话失效后旧记录仍可查，禁止向新世界执行旧动作。na_action_release显式放弃记录，有活跃租约busy；放弃unknown不等于成功或停止。Agent保留ID高水位，释放后同编号仍冲突，recover不复活已释放记录。

固定每Runtime128条、每Agent8条，不隐式淘汰，满额backpressure。accepted/running不是完成。旧dispatch_begin/end单独使用不提供逻辑去重；action_prepare创建的租约即使用dispatch_end完成也更新账本。

机器参数由native_agent_host --list-operations枚举，结构体为本机ABI锁定POD十六进制。prepare/complete/recover要求environment_admin；数据操作检查绑定权限及runtime所有权。

真实MIT2048宿主native_agent_2048_action_host支持--seed N、--idempotent、--no-query、--deferred；--manifest输出二进制HostConfig。持续NAP1/NAR1经stdin/stdout交换；deferred由query推进真实移动，原始游戏规则保持不变。

本版功能证据不赋予新的N08实时性能、UE/Unity、模型、VR或N27资格。0.8.9性能证据继续只绑定原DLL。


ABI1.6新增na_action_batch：最多8步，请求16720字节、结果17744字节；一次准入顺序执行原动作方法，不调用宿主。operation为submit=1/get=2/prepare=3/check=4/complete=5/cancel=6/export=7/recover=8/release=9。target=0引用前一步逻辑动作，check/complete则引用前一prepare租约；submit target是Agent。complete flags=1表示无响应；recover flags=1使用同批前一export快照，其余flags=0。每步保留status/output，失败立即停止，completed包含失败步，未执行步status=operation_cancelled；已完成步骤不回滚、不隐式重试。可先submit/duplicate/prepare/check一批，在批量之外调用游戏，再complete/export/recover/get/release一批。机器入口要求environment_admin与runtime所有权。请求和输出缓冲区不得重叠。


C++ ActionCycleBuffer（0.9.8）为每个宿主owner复用固定容量批量存储。begin仍执行submit/重复submit/prepare/check，begun().items[2].output.dispatch在下次begin前有效；调用方在批量之外运行宿主交换。finish执行complete/export/recover/get，只有收到确认终态才增加release。未知、运行中或失败前缀必须检查返回状态和逐步结果，再通过Actions核对或显式退出。该可变缓冲区不能跨owner并发共享，Runtime必须比它活得更久；不保留游戏回调或外部指针。Python/C#可复用原有批量POD实现同样的调用步骤。
