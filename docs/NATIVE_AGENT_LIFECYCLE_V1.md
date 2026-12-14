# 生命周期与主线程边界 v1

核心 0.6.0，C ABI 1.2。定义在 `native/include/native_agent/lifecycle.h`；当前共 31 个稳定 C 操作，其中新增生命周期 13 项。旧 1.0／1.1 锁、字段和错误码 0～12 保留；新增 wrong_thread=13、paused=14、disconnected=15、conflict=16、busy=17。所有句柄仍为 opaque uint64，分类型且本次 DLL 加载期间不复用，不应假定从 1 开始。

| 操作 | 功能 |
|---|---|
| na_host_attach / detach / get_info | 登记已有宿主快照、释放绑定、查询身份与计数 |
| na_host_event | 接收 Frame、Pause、Resume、WorldChanged、EntityAdded、EntityDestroyed、Disconnected |
| na_session_create / destroy | 方向、权限、队伍归属及当前世界会话 |
| na_agent_bind / unbind / get_info | 绑定已有实体和生命代次、解绑控制器、读取身份和观察版本 |
| na_agent_observe | 接收授权语义观察，只推进较新的版本和采样时间 |
| na_dispatch_begin / check / end | 主线程执行令牌、最后校验、确认／未知结果与令牌释放 |

attach 只复制描述、能力、实体身份和时钟元数据，不调用引擎，不清空场景，不创建／销毁角色。实际世界／实体由游戏拥有，Agent 记忆和持久化在后续任务独立管理。一个 Runtime 最多 8 个逻辑宿主端点、32 个会话、每端点 64 个活跃实体及 32 个活动 dispatch；Agent 数量共享 Runtime max_agents 的有界资源槽位。一个端点代表一个当前世界；同进程的并行世界用不同逻辑 host_id 描述。没有后台轮询、推理进程或每帧数据库依赖。

HostConfig 的 manifest 必须通过预检并声明 lifecycle 事件能力。HostEntity 由已有 entity_id 与非零 entity_generation 组成；同端点同生命实体只允许一个控制 Agent，两个端点可以各有相同 entity_id。新增实体使用大于本世界此前最高出生代次的值；适配包可以在实体出生时分配递增代次，不必复用引擎指针或对象地址。销毁后 ID 可以再用，但旧绑定、旧可见实体引用和旧令牌都不能作用于新生命。

attach 的真实调用线程成为宿主 owner。会话／绑定／事件修改和实际 dispatch 都须在该线程，线程 ID 不从输入接受。工作线程可以读复制的元数据，发布已授权的纯数据观察；它们不能通过这些 API 调用要求主线程的引擎对象。这个版本保守地统一使用 owner 线程执行，即使能力本身声明 any_thread；异步排队与资源调度在 N08 实现。UE／Unity 的实际引擎主线程桥接仍须在 N18／N19 编译运行验收。

事件序号在端点寿命内单调增加。完全相同的已接受最后事件可重复；同号不同内容返回 conflict，更旧事件返回 stale_observation。WorldChanged 要求更大的世界代次，清理核心中的旧会话／绑定并使未结束令牌失效；游戏世界保持由宿主控制。实体出生／销毁形成采样屏障，早于或等于最近实体变更接收时刻的旧观察不再发布，避免仅含 entity_id 的迟到数据把旧生命解释为新生命。多进程时间先按适配契约归一。Frame 提供当前 host_tick／simulation_ns，观察须按当前世界和授权发布；旧序号或采样时间倒退被拒绝。

会话权限必须覆盖该方向的必需能力且不能超出宿主授权；Agent 权限不能超出会话。动作可引用的实体由自身绑定与最新授权观察中的实体构成，另核对当前生命代次。核心的全部实体登记用于校验存在性，不作为玩家自动可见列表。观察状态值不变成核心权威世界；当前生命周期只保留观察版本、时间和可见实体身份，黑板／记忆内容属于 N07。

dispatch_begin 产生不可变准备包和 lease；check 在实际交换前再次核对线程、世界、角色、暂停、时限和观察版本。SDK 仅在 check 通过后调用同步宿主交换。交换发生在元数据锁之外，另一宿主的 owner 可以同时完成自己的请求。Runtime 在任何令牌未结束时返回 busy，不会释放正在使用的元数据；没有保存的引擎指针或用户回调。C++ 包装借用其 Runtime，Python／C# 包装保留 Runtime 对象。调用方必须在 owner 退出前结束令牌，卸载 DLL 前停止全部调用。

暂停阻止新投递及未执行令牌的 check；已经返回的有效结果仍可核对。世界／实体／会话／断开事件使相关令牌失效，原 owner 仍可 end 将其释放；不能把失效视为游戏效果已经停止。end 的 NULL reply 表示未能获得确认，返回明确错误并保留 outcome_unknown。已投递结果的完整取消、去重、迟到核对和恢复在 N09／N16 实现。SDK 保存原始 lease 身份，即使调用方的交换函数误改返回的 envelope，也会结束正确令牌。交换函数不得绕过包中的世界与实体生命校验。

C++ `bindings/cpp/lifecycle.hpp`、C# `Lifecycle.cs`、Python `native_agent.lifecycle` 均使用同一 ABI。SDK 作用域修订 1.2.1 固定本次 runtime_id／lease_id，回调内转移 C++ Runtime 所有权到仍存活对象后，原调用也能结束正确令牌；旧 Lifecycle 包装仍引用 moved-from 对象，后续使用应绑定新所有者。C++ Runtime 的 move／close 需要调用方协调，跨线程低层调用使用稳定 C 句柄并遵守 busy；不能并发修改同一个 C++ 包装对象。C# 将 NativeAgent.cs、Adapter.cs、Lifecycle.cs 一起编译并启用 unsafe／x64。准备和完成之间不保留传入缓冲区；所有结构必须在调用期间有效，使用 struct_size 和零初始化。需要托管回调时仅本次同步调用持有委托，不把它存入原生核心。

机器参数由 --list-operations 枚举。新接口使用 runtime、目标句柄及 POD hex；dispatch_end 的 `-` 对应 NULL reply。宿主配置较大，使用 --stdio 持续连接。宿主／会话／绑定／观察源接口要求启动主体具备 environment_admin 位；dispatch 还核对 Agent 的授权范围和该连接创建的令牌。metadata 操作不会直接启动外部程序，实际传输由宿主集成方执行。

可运行验证入口为 native_agent_lifecycle_tests；它使用有真实可变状态的原生测试宿主，验证 41→42 与 141→142、实体重建 55→56、工作线程禁止引擎调用、事件重入及活动令牌销毁。该证据分类为 stateful_native_test_host；不代替真实游戏、VR 或 N25 性能结果。
