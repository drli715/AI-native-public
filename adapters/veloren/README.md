# Veloren Rust / C ABI 与语义适配 0.6.0

V01 接入边界，Windows x64 / Rust MSVC。动态加载 V00 使用的同一份 Native Agent 0.17.0 DLL，严格校验 ABI 1.15 与 133 个冻结导出符号；不使用 MinGW 导入库，不链接 C++ ABI。无第三方 Rust 依赖，运行时不需要 Python 或模型。

该 crate 提供宿主、会话、角色、观察、动作和回执接口。`src/semantic.rs`新增V02授权观察与动作投递门，`game/v02_main.rs`使用固定Veloren实际Client/Server实现ECS采样、原生控制器和独立服务器判定。V01测试继续明确标注为契约宿主；其余104个导出只解析地址，不声明已联调。

## V02 实际闭环

配置见[语义锁](../../docs/veloren/SEMANTIC_V02.lock.json)。玩家决策仅接收自己的位置、速度、生命、能量、生存/攻击/持武状态和UID，共8个必需字段；字段缺失拒绝采样。坐标为Veloren XYZ、Z向上，一单位为一个voxel；速度单位为每模拟秒。来源为客户端已同步的自有角色ECS，序列、采样时间、世界代次、权限和模拟时间随快照传入；不读取其他角色私有数据。服务器权威快照隔离在判定器中，只生成结果回执。

三个能力为`veloren.move(direction)`、`veloren.stop`、`veloren.primary`。方向是XY单位向量，动作只映射`Client::tick(ControllerInputs)`或`Client::handle_input(Primary)`，不写位置、生命、库存或结算。每个角色一个动作所有者；此入口独占一个本地玩家，没有人类输入或原NPC AI共同驱动。`deliver`去重并核对世界、会话、UID、参数和有效lease；重复投递不再次调用控制器。动作ID必须递增，保留期间相同请求返回相同handle、参数变化拒绝；release后旧ID由核心高水位拒绝。

移动须由服务器确认沿请求方向投影位移至少0.25 voxel，停止须连续三个实际服务器tick的XY速度不超过0.1 voxel/s，主攻击须观察服务器非攻击→攻击→非攻击并释放输入。后者仅确认一次挥击，未确认伤害、击杀或掉落。接受/运行与完成分开；10秒超时停止输入并保留未知，禁止盲目execute重试。回执另核对身份、UID、序列和时间；格式错误不消耗交换。服务器tick使用成功完成的实际`Server::tick`调用计数，模拟时间读游戏`Time`资源。

当前单角色、自有观察使用1/64个实体、8/8个观察字段、3/8个映射，每动作最多1/8个参数；游戏同时执行1个动作。核心仍为每Agent8个、全局128个动作和32个dispatch，终态显式release。结果队列8项、轨迹30000条，满载明确报错，不静默丢关键结果。不把此受限自有观察配置泛化为完整场景观察；未来业务需要更多字段/实体时先另行版本化，不修改旧ABI锁。

本机cycle-005已通过100次真实动作：40移动、40停止、20主攻击，100次重复投递被抑制，重复效果/确认及跨世界投递0；25类边界、223项检查及原ABI桥回归通过。1111条服务器样本由独立工具重新核对，包括每个主攻击恰好一个攻击状态区间。该可复现入口为Windows原生无渲染Client/Server，不授予V02带渲染性能、伤害业务、V03恢复或三方向应用资格。V00既有图形基线资格保持。

运行与构建入口见[工具说明](../../tools/veloren/README.md)。构建工具只复制固定上游普通源码形成独立overlay，增加一个server-cli二进制入口及本地桥依赖；原V00源码/锁/客户端产物不变。所有外部Cargo包版本、来源和校验记录不变，使用`--locked --offline`。游戏运行不依赖Python或外部模型。

## V03 生命周期与恢复

冻结条件见[生命周期锁](../../docs/veloren/LIFECYCLE_V03.lock.json)。`Host::lifecycle`映射暂停、继续、实体死亡、世界变化和断连；世界、死亡和断连使旧绑定/交换失效，在途结果保留未知。`handoff`拒绝尚有交换的移交，移交后禁止Agent动作；`reclaim`建立新绑定，`respawn`增加角色代次。调用方必须先释放原生输入并从服务器确认中立状态，事件或取消请求本身不确认已停止。V03入口实际暂停服务器tick、调用普通玩家原生`kill`/`respawn`、打开两个存档副本及断开真实网络；手动所有者由独立本地控制器驱动，用于验证互斥，未声明真人输入验收。

`game/recovery/mod.rs`保存适配层的有界动作恢复日志：版本、Build/协议、持久世界ID、地图指纹、原生持久角色ID、动作编号高水位、已用预算、确认数及最后授权位置。它不保存FFI句柄或服务器判定真值。新进程通过游戏原生加载角色，再建立新UID/会话/Agent映射。游戏权威SQLite存档与此恢复日志分开；Veloren保存waypoint，历史移动记忆不能用于写回位置。

每次执行先`reserve`并同步日志，再提交核心/控制器；只有真实宿主回执后才`confirm`。日志64KiB、检查点4KiB、动作预算128，满载显式拒绝；Windows独占文件句柄限制同一日志的并行所有者。完整检查点采用同卷原子替换；日志校验、状态转换、世界/地图/角色和版本均须通过。FNV-1a用于本地意外损坏检查，不提供防篡改或磁盘断电保证。

强杀后的未结意图保持`pending`并阻止所有新执行，恢复只查询实际角色。瞬时移动/挥击没有跨进程权威收据时仍为未知，不补发、不补记成功、不重置预算。半写日志和残留检查点暂存文件直接拒绝，需保留现场核对。本模块尚不提供通用私有记忆业务、自动修复、全局exactly-once或三方向策略资格。

V03本机验收覆盖5类生命周期、正常新进程恢复、6个真实OS强杀点和9类损坏/兼容/世界拒绝；完整结果与受影响V01/V02回归见本机交接说明。源码入口为`game/v03_main.rs`，所有执行输出仍只保留在忽略的`runs/`。

## V04 Gamer 应用

`src/gamer.rs` 为独立的 V04 契约，保留 V02/V03 的语义映射。最多8字段与2个核心实体（自有角色及一个实际可见目标），增加原生拾取/投放和带瞄准的有界连击；可选目标不存在时省略字段，不补造生命或死亡。拾取/背包槽权限、交换重复、参数/世界变化和未知阻止新执行均有契约检查。

`game/v04_main.rs` 运行真实Client/Server，加载 `sdk/veloren/gamer.cpp` 的C++本地策略。场景、种子、两策略预算和验收条件见[GAMER_V04](../../docs/veloren/GAMER_V04.lock.json)，使用和边界见[Gamer说明](../../sdk/veloren/README.md)。C++输入只有授权客户端观察、公开伤害反馈及任务意图，不含服务器真值、种子或判定标签。服务器原生生命变化/死亡观察钩子在可复现overlay中只读记录，独立Python重新核对任务结果；结束提案不直接算成功。

游戏运行仍不需要Python或外部模型；Python仅为构建、批测、存档副本和离线审计工具。正式资格以任务台账和本机证据为准，不把单个开发样本通过当作24例通过。

## 使用与构建

先完成 [V00](../../docs/veloren/BUILD_V00.lock.json)，阅读 [边界锁](../../docs/veloren/BRIDGE_V01.lock.json) 和 [开发要求](../../docs/veloren/DEVELOPMENT_REQUIREMENTS.md)。使用既定 nightly-2026-06-13、MSVC x64 和 Windows SDK。在仓库根目录的 PowerShell 子进程中：

```powershell
$env:RUSTUP_HOME = "$PWD/build/veloren/rustup"
$env:CARGO_HOME = "$PWD/build/veloren/cargo"
$env:RUSTUP_TOOLCHAIN = 'nightly-2026-06-13'
$env:CARGO_TARGET_DIR = "$PWD/build/veloren/bridge-target"
& "$env:CARGO_HOME/bin/cargo.exe" build --manifest-path adapters/veloren/Cargo.toml --locked --offline --target x86_64-pc-windows-msvc --all-targets
& "$env:CARGO_TARGET_DIR/x86_64-pc-windows-msvc/debug/examples/probe.exe" "$PWD/build/veloren/core-install/bin/libnative_agent.dll"
```

`probe.exe` 使用公开 Rust API 创建、查询、关闭运行时，仅输出版本与容量，不运行游戏或 Python。后续上游集成可将本 crate 配置为 path dependency；实际补丁与游戏映射由 V02 版本化提供。

```rust,ignore
use veloren_native_agent::{Core, wire};
let mut core = Core::open(absolute_dll_path, 6)?;
// 游戏 owner 线程准备 caller-owned wire::na_host_config 等 POD，
// 然后 attach → session → bind → observe → submit → prepare。
// 只有游戏确认实际结果后才能 complete；停止请求另经 cancel 与回执确认。
core.close()?;
```

## 边界与生命周期

- `Core` 同时拥有 DLL 引用和运行时；不实现 `Send` / `Sync`，所有操作限定创建线程。ECS 工作者先把授权快照交回 owner；不直接调用宿主变更操作。桥不暴露函数指针、ECS 引用、回调、Rust 对象或借用缓冲给 DLL。
- `wire` 仅为固定头文件生成的 `repr(C)` 数字 POD；大小、对齐、每个字段偏移由独立 MSVC 探针和 Rust 对比，另核对既有 ABI 锁。带 `struct_size` 的类型用 `new()` 初始化。常量与错误码来自相同头文件，`Error::Status(u32)` 保留原始 0～23 状态码。
- 所有输入、输出归调用方；DLL 同步复制输入，不保留借用。字符串是头文件规定的有界、NUL 结尾字符数组，名称字段容量 64 字节、文本值 96 字节，长度包含结尾 NUL；调用方不能依赖填充字节。游戏单位、坐标和权限由 V02 manifest 明确，V01 不假定 Veloren 世界单位。
- `prepare` 返回最多 32 个在途 lease；超限明确背压。动作数沿用核心每角色 8 个、总计 128 个上限。`complete(None)` 回收丢失的交换并保留未知结果；发生错误后通过 `action_info` 核对，禁止盲目重复非幂等动作。格式错误可能保留 lease，语义错误可能消费 lease，桥会查询实际有效性后更新本地记录。
- `cancel` 只表达请求。已经派发的动作在宿主停止回执前仍为 `cancel_requested`；终态以宿主回执为准。契约宿主的测试回执不代表游戏已经停止。
- `close` 遇未回收交换返回 `NA_BUSY`，保持对象可继续使用。成功后所有方法拒绝旧运行时。`Drop` 在 owner 上将遗留交换按丢失回执排空后销毁；异常清理失败时保留模块驻留，避免卸载仍可能执行的代码。正常路径已实际验证卸载。应用应在游戏停止并处理完结果后显式关闭，不能将 Drop 当作游戏状态保存或停止确认。
- 数字句柄仅在所属 `Core` 本次存活期间有效，不得跨运行时传递或写入存档。持久身份采用游戏 UID、世界代次与会话映射；V03 负责保存恢复。多实例各持 DLL 引用，关闭一个不会卸载另一个仍在使用的模块。
- DLL 使用绝对路径以及 DLL 目录 / System32 依赖搜索范围。版本/符号失败先拒绝再释放模块，不创建运行时；不得以不受信任 DLL 替代固定构建。

## 验证

完整入口见 [验证工具](../../tools/veloren/README.md)。工具自动构建三份专用于拒绝测试的 DLL（错误 ABI、错误核心版本、缺少符号），不将它们用于功能测试。其余功能均使用 V00 原 DLL；100 次生命周期、真实工作线程错误、可变输入复制、缓冲区保护、取消/未知结果和多实例模块引用均有本机测试。

`src/ffi.rs` 与 `tests/layout_probe.cpp` 由 `tools/veloren/generate_bridge.py` 生成；只修改头文件或生成器，再重新生成及运行 `--check`，不手改生成结果。新增接口必须增加类型声明、实际调用测试和版本影响记录；不能把剩余符号解析当作功能覆盖。

## V05本机契约子任务（适配0.5.0）

`src/teammate.rs`加载实际C++队友DLL并核对应用ABI1；与核心DLL各自持有模块引用。策略记忆私有、同输入双调用核对、owner线程及非Send/Sync限制；目标命令重新校验。`src/teammate_host.rs`注册Teammate方向和`NA_PLAYER|NA_TEAM`，八字段观察只包含自有、显式队伍和可见目标。非停止动作在死亡、掉线或无队伍授权时被Host再次拒绝。

本地游戏适配必须先核验原生组队与观察权限，再构造View；只有只读判定确认原生效果/停止才能调用complete/cancelled。request_cancel仅发取消请求，不能允许接管；manual期间解除绑定，归还重建新绑定并要求新观察/新指令。未知结果不释放为新执行资格。examples/teammate_probe.rs是明确的契约夹具，使用真实核心及策略DLL，实际游戏案例和响应样本为0。

完整V05现已按revision5通过，实际双角色/原生组队、事件采样与独立审计以及V01/V02/V03回归均通过。旧Gamer及所有旧锁保持；当前资格见根HANDOFF。

## V05 真实队伍执行器

`game/v05_main.rs`使用同一实际服务器和两个原生Client。角色经`create_character`创建、原生保存；队伍经邀请/接受建立。不直接写角色数据库、位置、生命或物品。执行器只把队友客户端可见状态及原生队伍共享状态复制给C++策略；服务器样本与伤害/死亡只读钩子用于效果回收及离线复算。

发布指令、C++接受、服务器owner队列接受分别采样，接受与原生完成分别记录。停止/取消和手动归还等待三个实际静止样本，包括垂直速度；未知结果阻止新动作。接管者是独立本地控制器，未声明真人操作。

首次目标注册会提高核心实体屏障；其前采样的观察返回`NA_STALE_OBSERVATION`，执行器重新读取授权客户端一次，不重标旧样本时间，也不重试未知动作。掉线依据原生`PlayerInfo.is_online`；重连生成新UID后重建绑定和策略，先停止，再要求新指令。

## V06 四角色 NPC 适配

`src/npc.rs`固定C++应用ABI1及owner线程，`src/npc_host.rs`使用核心NPC direction和八项原生能力，`game/v06_main.rs`运行四个自主保存Character。私有和定向关系按角色/CharacterId隔离；事件有64项有界重放窗口，未知阻止执行/恢复。交易双侧分别同意和持有核心动作。停止回执同时核对三个连续原生样本的落地、速度、攻击及已释放输入。角色SQLite与Agent检查点分开，正常新进程恢复不写回历史位置。当前资格以TASKS为准；架构和复现见[四角色NPC说明](../../docs/veloren/NPC_V06.md)。
