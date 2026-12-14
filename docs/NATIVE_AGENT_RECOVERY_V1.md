# 原生故障恢复与重连（0.16.0 / ABI1.14）

恢复模块在宿主 owner 线程的安全边界同步运行，不声明逐帧实时资格。每个runtime最多一个恢复端点，保存该宿主的32会话、运行时容量内的角色及128动作，单角色最多8动作。`NA_ENABLE_RECOVERY=OFF`保留返回unsupported的C入口。

## 接入顺序

1. 通过已认证的适配器查询现有游戏身份、Build、协议、世界、角色和权限，再attach。恢复模块不替代适配器认证，也不创建或重置游戏。
2. `na_recovery_open`独占打开绝对路径。已有记录必须先restore；预算上限必须与存档完全相同。
3. 新任务建立会话后commit；重连对尚无会话的宿主restore，再用get_agent/get_action获取新句柄。原协议session/agent身份保留，进程内句柄重新分配并提高水位，避免重发已保存句柄。
4. 重新获取递增序号观察并加载策略。旧观察、调度工作、策略Running状态、推理租约和单调期限不复活。未派发旧动作变为cancelled；已派发未完成动作变为outcome_unknown。
5. 恢复任务通过`na_recovery_prepare`和`na_recovery_complete`派发及确认。prepare在返回packet前保存意图、尝试和预算；应用随后执行宿主I/O。complete持久化后才返回确认。绕过恢复入口的低层na_action调用不具有跨进程承诺。
6. unknown先QUERY；不支持或仍未知则保留unknown并受控退出。恢复不自动重发EXECUTE。幂等重试仍须应用显式选择且满足原动作前置条件；核心不替代宿主去重。
7. 模型/规划外部工作前，先用单调request_id及generation CAS调用`na_recovery_charge_budget`预扣请求和费用上界，未知计费保留扣除。低层模型API不自动关联恢复任务，应用必须先通过此预算闸门再发送。最近一次相同扣费幂等；更早或冲突请求拒绝。重启不清零动作、请求和费用。
8. 模型注册/激活/回滚后，commit传入weights。快照在模型锁下复制已评测不可变权重、配置、活动/前一版本及代次；恢复重新校验包与评测，创建新weights句柄。未commit的切换恢复到已提交版本。调用方拥有weights，所有后续快照操作前须保持有效，结束时显式关闭。训练中的半成品不恢复。
9. checkpoint将最后已提交状态写临时文件、flush、原子替换，再压缩日志；不隐式提交未保存状态。close释放文件锁。

## 协作与记忆

N07持久黑板继续使用独立存储及稳定应用身份，恢复后重新memory_bind。协作快照保留已完成任务和CAS水位；临时消息丢弃，持有中的任务/资源租约释放并提高版本，报告dropped_messages/released_claims。重新占用资源前须核对宿主进行中的动作；认领不授权重发旧动作。队伍/世界/权限域不合并。

## 格式、迁移及边界

recovery.nar是有界完整状态事件日志，recovery.nac是最新检查点。记录头含独立头校验及整条记录校验；FNV64用于偶发损坏检测，不是签名。只接受本地可信存档；目录权限由部署环境管理。格式绑定little-endian、64位、IEEE754及冻结POD布局。

本轮实现的格式V1已含全部预算上限/扣减、最后扣费、宿主/动作/权重/协作快照；V2在尾部添加restore_count。V1迁移只初始化该计数，保留全部额度与扣减，下次提交写V2。V1是本轮兼容格式，不冒充N07/N09曾提供跨进程会话存档；旧N07记忆仍由原模块读取，N09同存活会话snapshot不可直接导入。

只截断未完整写出的日志尾部。完整记录校验错误返回corrupt_data，未知版本返回unsupported_version；检查点损坏拒绝，不静默重置。首条提交前flush独立recovery.present标记；已使用目录的日志被清空/丢失且无检查点时拒绝恢复，防止误判为空任务。日志允许4–16MiB，默认16MiB；单事件上限2MiB。满载返回capacity_exceeded，可checkpoint后重试。I/O失败后停止派发，需关闭重开核对。整体存档回退/删除不提供防回滚攻击保证；验收是独立进程强杀和OS flush，不外推硬件断电。

宿主/实例/世界变化返回stale_world；完整manifest含Build/协议/能力/权限不一致返回conflict；角色代次不一致返回invalid_handle；目标宿主已有会话返回busy。失败清理本次创建的角色和权重，不代表已停止游戏效果。

11项操作在宿主list-operations枚举，机器入口均要求environment_admin。C/C++、C#、Python参数和错误码一致。原生独立宿主与控制器源码位于native/examples/recovery，Python只作强杀和证据监督器。无Python/网络运行硬依赖；完整发布仍由N27验收。
