# 原生记忆接口 1.3（候选0.7.1）

8项操作定义于memory.h，C++／C#／Python提供Memory包装，机器命令与同名C函数使用相同POD和状态。当前发布状态见[最终发布说明](NATIVE_AGENT_RELEASE_V1.md)及[HANDOFF](../HANDOFF.md)；原N任务执行台账不随当前源码仓库提供。

open(runtime,host,config)与close／flush／checkpoint要求有效宿主owner；stats可由工作线程读取。open使用UTF-8路径，flags／reserved为0，max_entries=0使用4096。一个Runtime一个存储端点；重复open返回busy。NA_ENABLE_PERSISTENCE=OFF时全部8符号保留并返回unsupported，未链接存储实现。

bind(runtime,agent,identity)由owner指定非零稳定session_key／actor_key；方向、权限、团队、宿主、实例、世界来自生命周期。活跃会话不能占用另一个同域会话的稳定key，同会话所有角色使用相同session_key；同权限分区的actor_key不能重复。重复同样绑定幂等，改变绑定返回conflict。QA方向需要QA权限，Teammate方向需要TEAM权限。原生调用方是可信宿主；句柄不是面向不可信进程的认证凭证。机器入口还校验连接Runtime所有权和Agent权限子集，管理操作要求ENV_ADMIN。

put/get只接受agent、scope和key，不能自报Principal。scope1为角色，2为会话，3为团队；团队需要非零team_id和TEAM权限。同名数据按宿主／实例／世界／方向／**完整权限级别**隔离；团队跨会话共享，角色私有还包含稳定会话／角色key。高权限Agent的记忆不会因低权限Agent在同一方向或同一团队而泄漏。授权变化进入不同分区，不能隐式降权恢复旧值。

key为1～63字节字母／数字／下划线／点／横线，值≤1024字节；创建expected_version=0，之后精确CAS。tier0为易失、1普通异步、2关键耐久确认，相同key等级固定。get返回版本、序号、durable标志；未确认值可见但不算耐久确认。put失败时receipt可能仍包含已接纳但未确认的版本／序号，不能凭非零序号判断提交成功。flush等待日志水位；stats区分接纳与确认。close只释放资源，不能替代flush确认。

操作接纳时验证生命周期并固定命名空间；失效后新调用拒绝，已接纳调用可完成原命名空间，不能进入新世界。I/O不持注册锁；pin期间Runtime destroy／memory close返回busy。调用方须保持Runtime直到所有调用结束，busy后等待并显式重试关闭；C++Memory保存句柄但不拥有Runtime，不能依赖忙碌Runtime包装的析构释放所有资源。内存写在短互斥区执行，磁盘由原生后台线程处理，无外部LLM／Python路径。

新状态：18 io_error、19 corrupt_data、20 not_found、21 backpressure、22 persistence_late。其余状态不变。文件格式2将方向字段低4位用作方向，8～11位用作权限；格式1拒绝为unsupported_version，未声称存档迁移。原格式1历史文件和证据不改写。

默认普通／关键队列4096／256、批量256、刷新25ms、窗口100ms、journal64MiB、checkpoint8MiB。超容量明确拒绝，checkpoint期间新持久写busy。超过窗口属于性能失败并停止接纳持久写；不能承诺失效设备仍按时刷盘。检查点及底层文件语义沿用存储内核设计；N16迁移／游戏重连、N25实机与长时性能仍待验收。

0.7.1在恢复验证后、writer启动前以及检查点截断后按journal上限预留文件空间。Windows使用FileAllocationInfo保持逻辑EOF，默认每个端点最多预留64MiB；空间不足／预留失败明确io_error，不关闭耐久刷新或静默降级。Linux有KEEP_SIZE分支但未提供实测支持声明；其他不支持预留的文件系统／平台会明确失败。逻辑文件格式及ABI1.3保持不变，已有格式2数据可继续校验恢复。该优化不能承诺任何设备在故障或系统停顿中都满足100ms。
