# 原生异步调度接口1.4（候选0.8.9，兼容修订1.4.1）

当前接续入口：[HANDOFF](../HANDOFF.md)与[最终发布说明](NATIVE_AGENT_RELEASE_V1.md)。下列N任务阶段说明保留历史时点；当前范围以标准1.2及最终发布说明为准，历史执行文件不随源码仓库提供。

2026-10-24，0.8.9已通过N08-C和N08父任务：完整60秒预热+1800秒测量，主线程合计保守p99=454200ns，普通事件p99=30975300ns。范围为本次Windows x64双owner/16Agent原生headless2048配置，详情见`../runs/native-plugin/N08/cycle-012/RESULT.md`（本机历史证据，不入库）。历史失败保持，N09动作一致性和N12真实模型仍待各自验收，N27未完成。

0.8.9为CPU和推理分别设置等待通知；提交和完成仅通知相关lane的一个执行端，提交先释放队列锁再通知。暂停/恢复、关闭/断开和全局停止仍唤醒全部lane。公开WAIT修饰、25ms等待窗口、运行配额和优先次序不变。

0.8.8的已登记Agent提交在Lifecycle授权快照查询后释放Runtime元数据锁，再通过同一队列锁核对最新身份、观察及关闭状态；首次绑定仍与生命周期变化串行完成。endpoint pin在整个提交期间阻止退役。观察、暂停和身份变更仍在生命周期调用返回前同步，提交不得恢复被失效的旧上下文。

N08的实现和资格以任务台账及逐轮验收为准。此接口调度复制的策略／感知工作和计划结果；实际模型在N12验收，游戏动作一致性在N09验收。推理队列不代表已经有真实模型。

公共头文件`native_agent/scheduler.h`，包装为C++ `scheduler.hpp`、C# `Scheduler.cs`、Python `native_agent.scheduler`。参数／结果是调用方拥有的固定POD，输入、工作与输出均为复制，最大1024字节，不跨C ABI保留回调、STL或引擎指针。

默认配置：CPU运行配额2、推理运行配额1，CPU槽128、推理槽32，最多64个已登记Agent、8个host，每Agent最多8个未释放任务，单host最多32个ready结果，单任务执行预算上界500ms。配置的Agent数不得超过Runtime容量；每个host用相同配置open。CPU1～16、两池总运行配额≤16、总槽≤4096，推理配额与槽可同时为0，执行预算上界≤60秒。无可用推理队列返回unsupported。配置不是OS硬实时保证。

队列、运行、ready和终态共用预分配槽；终态必须release才能回收。ready容量单独受限，满时完成的任务以backpressure失败；可以从get查询，不能当成成功计划。有效低／中／高优先级为0／1／2，以高4、中2、低1的七次轮转派发；每个池中每Agent同时最多一个运行工作。可运行同级按准入顺序，低优先级可运行任务在最多七次派发内得到该优先级机会，其前方同级工作还受固定容量约束。暂停／已有同Agent工作未停止时不具备可运行条件。

| 操作 | 参数（除Runtime外） | 行为 |
|---|---|---|
| na_scheduler_open | host、config | 实际host owner登记调度端；相同配置重复open幂等；不同配置conflict |
| na_scheduler_close | host | 实际owner发起关闭该host；停止新工作、取消待处理工作；有运行租约返回busy，须结束租约后重试；成功关闭明确丢弃该host剩余终态并回收槽 |
| na_scheduler_stats | host、out | 返回同Runtime两池合计的容量峰值、当前计数和已准入／释放／拒绝计数 |
| na_schedule_submit | agent、request、out task | 从Lifecycle取得真实身份／实体代次／权限；只接收该Agent最新观察编号；复制输入并分配typed task |
| na_schedule_claim | lane、out work | 非阻塞领取可运行工作；busy表示暂无可领取任务或运行配额已满；返回单独typed lease和复制输入 |
| na_schedule_check | lease | 合作式执行器查询：OK可继续，取消23、超时8、旧观察12、身份失效3须停止；已完成租约无效 |
| na_schedule_complete | lease、result | 结束运行租约；result_status只接受OK或internal_error，输出≤1024字节；返回OK表示租约结束，须get核对真实终态；重复完成invalid_handle |
| na_schedule_cancel | task | 排队／ready可直接取消；运行中只请求停止；已交付等终态不改写 |
| na_schedule_get | task、out info | 查询状态、最终原因、停止请求、完整身份和排队／开始／完成时间；不泄露工作租约 |
| na_schedule_take | host、out completion | 只有绑定的实际owner线程可取计划；再次验证观察、身份和已交付计划次序；暂停返回paused |
| na_schedule_release | task | 回收终态（也可明确丢弃ready）；排队／运行返回busy；旧句柄永久失效 |

task和lease是两类不复用的64位opaque句柄。不能猜测其值、用task冒充lease，或跨Runtime使用。公开工作协议允许外部执行端领取并完成；多个执行端共享同一内核预算，没有绕过配额的入口。游戏权威状态不在输入缓冲区内自动重建或修改。

绝对期限使用`na_monotonic_ns`同一时钟；排队／暂停时间计入绝对期限。`budget_ns`从实际领取开始计算，不超过配置上界。期限到达或cancel只发出停止请求，非合作执行器仍可能运行；租约未确认结束时release／close／destroy不能把它当已停止。没有强杀C++线程或回调的承诺。执行器必须周期调用check，尽快结束并complete；超时后的成功输出仍按expired丢弃。

Lifecycle的观察发布／实体销毁／session关闭／世界切换／断开由每Runtime元数据锁串行化，并在返回前同步关联队列视图。0.8.6的registry负责准入、Entry生命期、endpoint发布与退役；纯调度操作只在registry内固定endpoint与在途计数，再使用队列自己的锁，不获取Runtime元数据锁。pin退出原子释放，最后关闭和销毁在registry内核对调度在途计数。领取、check、complete、get、take使用同步视图，不在每个只读调用中重扫全部Agent。观察发布只更新对应Agent。旧观察结果不会替换新计划；同观察较新任务先交付后，较旧任务的迟到结果变为stale。take是计划交接，游戏动作仍要通过生命周期／动作接口校验并由游戏确认；它不等于动作成功。

C++ `WorkerPool(runtime, config, executor)`在宿主侧创建有界原生线程，通过同一claim/check/complete接口执行。先open再创建池，同一回调可能由多个worker并发调用；回调必须线程安全，不能操作owner线程引擎对象。它收到`WorkStopToken`，输出`na_task_result`。异常变为单任务internal_error。池不下载模型、不联网、不启动Python。`stop()`只请求停止；在持有任何宿主／registry锁之外`join()`，确认回调结束后close。Runtime包装及执行器捕获必须存活至join；核心不保留这些捕获或回调。C#／Python包装保留其Runtime引用，可用claim/complete建立自己的执行端。

机器入口沿用`--list-operations`和`--stdio --role admin`，可枚举50个稳定操作，新增11个接口参数见枚举结果。POD仍用固定布局hex；新结构需要ABI1.4。配置、领取／完成和宿主提取要求environment_admin；submit/get/cancel/release还按Agent完整权限检查。Runtime必须属于该持续连接，工作租约还必须是该连接实际领取的租约。连接正常关闭会结束其未完成工作租约。

状态码0～22和旧动作状态`NA_CANCELLED=6`保持不变。新增错误`NA_OPERATION_CANCELLED=23`，error_name为cancelled。任务状态数值为queued1、running2、ready3、delivered4、failed5、cancelled6、expired7、stale8、invalidated9。running加stop_requested不表示已经结束。

新锁`native/abi/c-abi-v1.4.json`增加7种POD和11个符号，原39符号／布局原样保留，旧minor0～3可创建Runtime。当前候选不等于N08-C真实游戏／30分钟实时、N25/N26可靠性或N27完整发布已通过。N07的C卷限定存储资格与D卷失败仍保持。

0.8.1增加兼容修订锁`c-abi-v1.4.1.json`，原50符号及所有布局／错误码保持。`na_schedule_claim`的lane可以显式加`NA_SCHEDULE_WAIT=0x80000000`：CPU为2147483648，推理为2147483649。此时在registry锁之外等待提交通知或最多25ms，返回后重新竞争领取；超时或其他worker抢先可返回busy，调用方可重试。普通0／1仍立即返回。等待调用固定Runtime和endpoint生命期；销毁或最后一个host关闭遇在途等待返回busy，关闭会唤醒等待者。C++ WorkerPool默认使用新模式，旧DLL拒绝该修饰时回退轮询；Python为claim(wait=True)，C#为Claim(lane|Scheduler.Wait)。这些等待不会调整Windows全局计时或电源设置。


## ABI1.7 调度批量入口（0.9.15）

`na_schedule_batch(runtime, request, result)`每批最多8项，全部项使用同一operation：submit=1、take=2、release=3。请求8592字节，结果9616字节，单项结果1200字节，均为调用方拥有的POD。请求reserved必须0，输出struct_size先设置；count范围1..8。

- submit：targets[i]为Agent，requests[i]为完整na_schedule_request，输入最多1024字节，逐项复制。身份/权限上下文来自已绑定Agent；观察序号、生命期、期限、预算、队列与每Agent上限仍逐项校验。
- take：targets[i]为宿主，requests[i]忽略。必须由该宿主owner调用。单项成功时返回完整completion与同一task编号，空队列单项status=busy，其他项仍有独立结果。
- release：targets[i]为task，requests[i]忽略。运行中的工作仍busy，重复释放单项invalid_handle，不会重复回收。

返回NA_OK仅表示本批已处理，completed给出已处理项数，调用方必须逐项检查items[i].status。元素失败不回滚成功元素。请求结构、operation、count或runtime本身错误返回顶层错误，不得当成全部成功。批量提交只合并每lane通知，不增加配置中的worker预算，也不改变优先级、公平性、截止时间、取消或旧观察失效语义。生命周期在准备与队列准入之间变化时，队列仍重新核对当前context。

C++使用Scheduler::batch，C#使用Scheduler.Batch，Python使用Scheduler.batch；原单项方法保持兼容。所有公开符号现为60项，旧59符号、POD、错误码0..23、语义协议1.0及动作snapshot1不变，独立锁见c-abi-v1.7.json。机器入口`na_schedule_batch runtime batch_hex`要求environment_admin与本连接拥有的runtime，沿用同一POD/状态契约。

性能资格必须绑定精确DLL、SDK、配置及完整报告；批量入口本身不赋予N09/N25/N26/N27资格。调用方可复用固定容量缓冲区，仍需在调用期间保持有效，不得并发改写同一缓冲。
