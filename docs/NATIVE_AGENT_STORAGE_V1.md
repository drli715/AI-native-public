# N07-A 原生存储内核 v1

历史范围：本文件记录N07-A的私有存储格式1及0.6.0／C ABI1.2阶段。后续0.7.0候选接入公开记忆API和权限分区格式2，当前用法见[NATIVE_AGENT_MEMORY_V1.md](NATIVE_AGENT_MEMORY_V1.md)。以下格式1说明和原验收证据保留，不能作为新格式通过的证据。N07完整状态以台账为准；本文件不表示游戏恢复或最终发布通过。

## 状态与作用域

`MemoryStore` 管理 Agent 记忆键值数据库及内存镜像，不管理游戏位置、库存或世界重建。调用方必须从可信生命周期数据解析 `Principal`，其字段为稳定的宿主、实例、世界、方向、团队、会话和角色标识；进程临时句柄不应进入这些字段。私有内核本身不能验证 Principal 的授权来源；公开接入层尚待N07后续完成。

| 作用域 | 命名空间 |
|---|---|
| actor | 宿主／实例／世界／方向／会话／角色 |
| session | 宿主／实例／世界／方向／会话 |
| team | 宿主／实例／世界／方向／非零团队，可跨会话共享 |

方向固定为一个方向位，QA与玩家不会因同名key合并。key为1～63字节字母、数字、下划线、点或横线；值为0～1024字节。默认最多4096个key；没有无界历史或隐式删除。更新必须提供精确的64位版本；创建使用版本0。版本耗尽拒绝，禁止回绕。相同key的存储等级固定，以免内存覆盖掩盖旧的持久版本。

| 等级 | 返回成功的含义 | 重启 |
|---|---|---|
| memory | 已在内存发布 | 不恢复 |
| ordinary | 已发布并接纳到有界持久队列 | 只承诺到耐久水位的数据；未确认部分可能恢复，也可能丢失 |
| critical | 所在批次已成功完成系统耐久刷新 | 已确认版本可恢复 |

读取始终走内存镜像，返回值版本、日志序号、等级和 `durable` 标志。关键提交中的值也可能先被读取，此时 `durable=false`。失败并不证明数据未写入磁盘，因此不得无条件重发外部游戏效果。`barrier` 单独等待当前日志水位，`stats` 区分已接纳与耐久序号。此处单个key的CAS更新是事务单位，多key原子事务尚未提供。

## 线程与边界

读写在短时互斥区完成，专用线程执行文件写入与刷新；磁盘I/O不持有黑板锁，慢／失败存储不阻止memory等级读写。关闭会等待该线程退出，不注册回调到游戏或核心生命周期。普通队列4096、关键256，容量包含正在写入但未刷新的记录；批量256，普通刷新间隔25ms，关键写入立即唤醒。队列满返回backpressure，没有静默丢弃。互斥锁提供数据一致性；没有宣称无锁或形式化的线程调度公平性。

默认journal上限64MiB，checkpoint上限8MiB。包括在途记录的字节预留到上限时返回capacity；调用方须执行checkpoint压缩后重试。检查点期间新的持久写返回busy，memory写仍可用。记录当前key，不承诺无限保留历史事件；需要动作审计保留策略时由后续N09/N17接口定义。

已接纳记录超过100ms仍未耐久时返回／记录window_exceeded，停止接纳持久写。I/O错误也停止后续持久写；已经可见但未耐久的值保留未确认标志，不能变成假确认。内存操作可以继续。OS或设备无限阻塞时无法保证物理写入时限；超过门槛必须计为性能失败，不能将fail-stop当作满足100ms持久窗口。重启后从有效文件重新验证，不自动恢复游戏会话。

## 文件与恢复

Windows使用独占写文件共享规则、`FlushFileBuffers`、`MoveFileExW(REPLACE_EXISTING|WRITE_THROUGH)`。第二个写进程返回busy；路径、权限等打开失败返回io_error。POSIX实现有flock/fsync分支，目前只有Windows x64的GCC与MSVC有运行证据。

全部字段显式小端编码，不dump C++对象。每个文件头32字节：magic4、版本u32、基准耐久序号u64、记录数u64、保留u32、前28字节CRC32。journal magic为NAJ1，记录数固定0；checkpoint magic为NAC1。

每个事件为156+payload字节（最大1180）：NAE1、总长u32、序号u64、6个u64身份字段、方向u32、scope u32、零结尾key[64]、版本u64、tier u32、payload长度u32、payload和前面内容的CRC32。序号连续，key版本连续，恢复检验scope规范、尺寸、版本和校验和。CRC用于损坏检测，不是防篡改认证。

恢复先读有效checkpoint，再扫描journal；检查点水位之前的重复日志校验后跳过。完整记录损坏或不兼容版本拒绝打开；只截断未完成的尾记录。checkpoint先写并刷新临时文件，再原子替换；替换完成后才截断journal并写新头。截断边界强杀造成空／短journal时，可由已耐久checkpoint重新生成。临时checkpoint不冒充已提交检查点。不兼容版本明确拒绝；迁移及游戏重连由后续N16承担。

## 复验

```powershell
python tools/native/verify_build.py --task N07-A --evidence runs/native-plugin/N07/new-check
python tools/native/verify_storage.py --evidence runs/native-plugin/N07/new-check
python tools/native/verify_storage_configuration.py --evidence runs/native-plugin/N07/new-check
```

使用新目录，保留失败。原生工具支持unit、contention、server与load，仅用于独立证据，不是公开产品命令。`NA_ENABLE_PERSISTENCE=OFF` 不构建私有模块和存储测试；核心不链接该模块。N07后续将接入同源公开接口，并分别验证授权、生命周期失效及游戏并发负载。强杀证据只覆盖进程故障，不等同物理断电；写失败是私有OS调用边界注入，未实际填满用户磁盘。日志容量满另有原生配额检查。
