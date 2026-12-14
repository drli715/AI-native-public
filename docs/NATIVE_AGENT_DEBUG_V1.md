# 原生观测与调试 V1

候选0.17.0 / C ABI1.15。N17资格以本轮验收报告为准；不替代N25、UE、Unity或VR。

## 接入与查询

`NA_ENABLE_OBSERVABILITY=ON`编入观测实现，默认无采集和文件/网络活动。可信宿主调用`na_debug_open(runtime,config)`开始采集；容量1–65536，stage_mask低7位选择排队、感知、推理、提交、持久化、策略、生命周期。`na_debug_close`关闭，成功销毁runtime自动清理。OFF构建保留8个ABI符号，返回unsupported。

`na_debug_list(runtime,host,index)`枚举存活Agent；`na_debug_agent`在元数据边界读取真实生命周期、策略节点/版本/token、动作、调度状态、恢复预算及最近失败操作/节点/序号。available位表示该数据来源存在，不存在的预算不是无限预算。预算属于整个恢复宿主，不是每Agent各一份。wait_flags可同时出现多个原因：1无观察、2暂停、4排队、8工作线程、16宿主结果、32核对、64策略外部请求、128某类预算已用尽、256模型等待；128不表示所有动作都必须停止。

`na_debug_goal`设置应用目标的数值引用，仅标注调试信息，不改变策略。实际目标含义由任务配置解释；未提供引用显示0，策略版本和节点仍可查询。所有接口为可信嵌入宿主接口；命令入口8项均要求ENV_ADMIN且runtime属于当前连接，player/team/qa不能读取调试数据。

## 结构化轨迹与指标

`na_trace_read`用after_sequence分页，每页最多32条，可按Agent过滤。next_sequence是已扫描位置，空筛选页也会推进；lost_events报告游标之前被覆盖的全局事件数，不代表筛选Agent实际丢失数。读取未来游标拒绝。记录顺序以序号为准，跨线程调用的开始时间可能重叠。monotonic_ns是记录时钟，duration_ns是该操作观测边界内耗时。查询不制造轨迹。

事件包含runtime/host/session/agent与协议身份、world、observation、宿主tick/模拟时间、动作/任务对象及租约关联。没有Agent的宿主级持久化操作保留host并标记CONTEXT_MISSING；不能从仅有租约的历史补回已覆盖的关联时也明确标记。trace操作ID锁在`abi/debug-operations-v1.json`。

动作批次在原有锁边界内逐步骤记录；调度批量提交记录实际单项准入，后续claim/complete仍记录排队和执行时段。预检即拒绝的畸形批次不进入单项轨迹。普通API的duration包含观测快照开销；工作阶段的TIMING_ONLY记录使用原有调度/模型时间戳。failure_status为接口错误码；策略或宿主返回业务失败时接口仍可为OK，应同时查看policy_state/action_state和failure_operation/failure_sequence。

指标是累计count/errors/total/max及16桶直方图，桶0为<2μs，后续按2倍增长，最后一桶含溢出。API耗时与实际排队/工作耗时分开：TIMING_ONLY表示调度提交到启动、工作启动到完成或模型transport的实际时段。提交表示核心验证/准备/确认的边界，不把该数字当作游戏实际动作耗时；持久化指标为同步API及其内部flush的实际耗时，不声称每个普通写都已耐久。

模型上下文不属于runtime。使用`na_trace_model_sample(runtime,agent,model,task)`显式关联并采样真实`na_model_get`结果：排队/运行时可重复调用，完成后导入一次queue_ns/request_ns及实际错误。必须匹配Agent观察序号。采样不发送模型请求，关联是可信宿主提供的断言。终态样本去重表最多1024个/采集周期，满时明确capacity；重新open开始新周期。未采样模型不声称已采集。

## 导出、回放、查看

Python Layer：`with Debug(runtime) as debug:`；`debug.goal(agent,123)`；`debug.export(path,[agent])`。冻结采集或在安全边界导出以获得一致视图。导出只包含固定结构的数值白名单，不包含参数、观察正文、模型输入输出、响应ID、路径、任意文本或凭据。协议身份和数值目标引用仍是调试信息，应由宿主控制访问。

安装包自带离线工具，无Python依赖的C++核心可单独运行；以下Python仅用于桌面分析：

```powershell
python -m native_agent.trace_tools validate trace.json
python -m native_agent.trace_tools replay trace.json --output replay.json --until 100
python -m native_agent.trace_tools view trace.json --output viewer.html
```

工具拒绝重复字段、错误schema、摘要不符、倒序/重复序号、超容量及非数值记录；SHA256验证传输完整性，不提供签名认证。新输出采用独占创建，不覆盖旧证据。查看器离线打开，按Agent/阶段/错误筛选并用序号滑块播放；uint64显示为十进制字符串以避免浏览器精度丢失。

回放只重建最后观察到的事件与失败列表，不调用游戏、模型、策略或恢复接口。缺口、外部响应、随机游戏结果、时钟及被排除的参数均不可确定重放；导出与回放输出总是携带这些限制。导出时的实时快照不会冒充历史任意时点的完整状态。
