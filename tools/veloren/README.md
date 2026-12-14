# Veloren 本机构建与边界验证工具

在仓库根目录使用。先读 `docs/veloren/DEVELOPMENT_REQUIREMENTS.md` 并在新的本地证据目录冻结本轮条件。工具不会升级依赖、替换固定提交或自动授予图形运行资格；不覆盖已有同名步骤日志。

从GitHub干净下载或换设备时，先按[接续指南](../../docs/veloren/CONTINUE_DEVELOPMENT.md)重建外部依赖和本机基线。V02～V04现在与V01一样接受`-CoreDll`及`-BaselineEvidence`，继续核对所选已通过核心基线的DLL摘要；`-WorldBaseline`指定本机正常关闭的原生世界。默认旧轮次路径仅为原开发机兼容，不是必须从仓库下载的历史文件。

上游放在 `build/veloren/upstream`，精确检出 `docs/veloren/UPSTREAM.lock.json` 的 SHA。Python 3.11+ 只用于生成开发收据，核心与游戏运行不依赖它：

```powershell
python tools/veloren/inspect_upstream.py --checkout build/veloren/upstream --lock docs/veloren/UPSTREAM.lock.json --evidence runs/veloren/V00/<new-cycle>
```

该命令核对提交与工作树，生成完整资源 SHA256 清单、有效 LFS 属性、未解析指针清单、Cargo.lock 摘要和上游 features/依赖来源。未解析指针、缺失文件或非干净上游返回失败。

核心需要 MinGW UCRT64 的 GCC/Make 在 PATH，以及 CMake 3.24+。以下命令执行 Release 构建、CTest、安装、自检和基线版本核对：

```powershell
./tools/veloren/verify_core.ps1 -CMake '<absolute-path>/cmake.exe' -Evidence 'runs/veloren/V00/<new-cycle>'
```

Rust 使用项目内的 `RUSTUP_HOME=build/veloren/rustup`、`CARGO_HOME=build/veloren/cargo`；先用官方 rustup 安装锁定的 `nightly-2026-06-13-x86_64-pc-windows-msvc`，采用 minimal profile 和 `--no-modify-path`。本机需 Visual Studio C++ x64 工具链、Windows SDK、Ninja 和真实 Python 解释器。默认 shaderc-from-source 在 MSVC 下必需 Ninja；可直接使用 Visual Studio 自带 Ninja。工具设置仅限子进程，不修改系统 PATH。

```powershell
./tools/veloren/verify_game.ps1 -Evidence 'runs/veloren/V00/<new-cycle>' -Stage metadata -CMakeDirectory '<absolute-CMake-bin>'
./tools/veloren/verify_game.ps1 -Evidence 'runs/veloren/V00/<same-cycle>' -Stage build -CMakeDirectory '<absolute-CMake-bin>' -NinjaDirectory '<absolute-Ninja-directory>' -PythonDirectory '<real-Python-directory>'
```

构建保持上游默认 features 和 dev profile，显式指定 Windows MSVC 目标、客户端及服务器二进制、四个作业与 `--locked`。实际 metadata、编译日志、命令数组和退出码只写入 `runs/`；产物在 `build/veloren/target`。构建失败后保留旧日志，在下一轮记录修复和新条件。上游缺陷需另存可复现补丁并版本化；不能静默改 Cargo.lock 或用其他版本代替。

若只修复构建工具路径、源码/资源/锁与 features 不变，可在新证据目录执行 build 阶段并指定 `-BaselineEvidence 'runs/veloren/V00/<previous-cycle>'`，明确承接原 source-receipt 和 metadata；旧轮次的失败与通过记录保持原样。工具会先检查 CMake、Ninja、Git、Python 的可用路径，再开始编译。

编译通过后，仍需在本机运行图形客户端、进入冻结的本地世界、观察角色控制、正常退出保存并留存 Build/场景/设置证据，V00 才能通过。单独的源码核对或 CTest 不能替代游戏运行，也不授予 V01 的 Rust/C ABI 接入资格。

## V01 Rust / C ABI 验证

源码位于`adapters/veloren/`，配置见`docs/veloren/BRIDGE_V01.lock.json`。桥保持固定nightly、Windows MSVC x64和独立Cargo.lock，不使用MinGW导入库，无第三方Rust依赖。先为同一工具链安装`rustfmt`组件；Python传入真实可执行文件路径，避免WindowsApps占位别名。

实施前在新的`runs/veloren/V01/<new-cycle>/`冻结任务、重点、目标与验收标准；以下工具核对V00原DLL摘要，使用MSVC编译独立布局探针和三种版本/符号拒绝夹具，执行离线锁定构建、格式、Rust测试、公开API独立探针及结果核对：

```powershell
./tools/veloren/verify_bridge.ps1 -Evidence 'runs/veloren/V01/<new-cycle>' -PythonExe '<absolute-real-python.exe>'
```

默认使用`build/veloren/core-install/bin/libnative_agent.dll`和V00 `cycle-001/core-artifacts.json`；其他独立构建必须通过`-CoreDll`与`-BaselineEvidence`指定同一份已通过V00的DLL及收据，不得绕过摘要校验。Visual Studio默认用vswhere定位，也可指定`-VisualStudioDirectory`。工具只导入编译所需环境字段，不记录全部环境变量；凭据不得放入参数。Rust产物在`build/veloren/bridge-target/`，MSVC测试产物和全部执行记录在本轮忽略目录内。

布局比较覆盖38个POD的大小、对齐和每个字段偏移；同时核对原ABI锁可对应的大小/偏移。全部133符号必须解析，29个typed接口必须实际调用；结果分别列出调用和仅解析集合。100次生命周期与卸载、4类实际工作线程拒绝、两个Send/Sync编译失败测试、缓冲区保护、输入复制、取消/未知、busy关闭、Drop排空、多实例引用和创建失败释放均为边界检查。编译失败用例出现预期的E0277输出属于通过，最终以测试退出码和结果文件为准。

`generate_bridge.py`生成`src/ffi.rs`与`tests/layout_probe.cpp`，`--check`只核对不写入。头文件变化后须版本化并重跑受影响项，不能手改生成物或旧锁。`check_bridge_results.py`生成`boundary-results.json`，工具拒绝覆盖已有命令证据；失败保留原轮次，用新轮次记录修复。本工具的契约宿主不运行Veloren动作，不能替代V02真实闭环或V03保存恢复验收。

## V02 真实观察 / 控制器闭环

先在新的`runs/veloren/V02/<new-cycle>/PLAN.md`冻结任务、重点、目标与验收标准，并引用`docs/veloren/SEMANTIC_V02.lock.json`。准备V00同一seed424242地图和角色存档副本来源；默认只复制cycle-003的本机存档，不修改原存档。视距固定6，符合固定服务器真实下限；本地TCP仅绑定回环地址，无认证服务、外部模型或游戏管理指令。

```powershell
./tools/veloren/verify_v02.ps1 -Evidence 'runs/veloren/V02/<new-cycle>' -PythonExe '<absolute-real-python.exe>'
```

`prepare_v02.py`核对原固定提交、干净源码和原Cargo.lock摘要，复制普通源码到`build/veloren/v02-upstream/`，桥副本到`build/veloren/v02-agent/`。只增加server-cli宿主入口、依赖边与本地桥包锁记录；所有既有外部包记录必须相同。原始源码、上游Cargo.lock和原V00二进制不改，资源直接引用V00已核对的资产路径。重复准备会拒绝未经工具允许的源码偏差，并将本轮源代码和摘要保存在证据目录。

工具导入MSVC x64环境，以锁定nightly进行`--locked --offline`构建，产物为`build/veloren/target/x86_64-pc-windows-msvc/debug/veloren-agent-v02.exe`，随后实际运行Client/Server、100次动作及错误矩阵，再由`check_v02_results.py`重算原始服务器轨迹。`-BuildOnly`只构建，不授予游戏闭环通过。此入口不带渲染；不替代V00图形基线或后续V09性能配置。

受限沙箱若以Windows套接字10013拒绝本机回环连接，保留失败轮次，用具备本机TCP权限的新轮次继续。不要改系统安全设置或代点系统安全弹窗。上游已知地图dock/civilisation、rtsim慢执行及关闭连接提示按实际日志保留，不能删除后声称无告警。

当前V02 cycle-005通过；早期编译接入错误、沙箱TCP拒绝和非法视距3导致的上游断言均保留，修正视距为6没有降低100次动作或错误/隔离门槛。最终离线审计增加攻击区间核对时保存为`independent-audit.json`，保留原`independent-results.json`。ABI回归可调用既有`verify_bridge.ps1`并将证据放在本轮独立子目录，不覆盖V01历史。

## V03 生命周期 / 进程恢复

先在新目录`runs/veloren/V03/<new-cycle>/PLAN.md`冻结四字段，并引用`docs/veloren/LIFECYCLE_V03.lock.json`。入口继承V00/V02原上游、DLL、种子和视距，无渲染、无模型。它仅操作新的本地存档副本，并实际强杀自己启动的测试子进程；请为一整轮保留磁盘空间和本机回环TCP权限。

```powershell
./tools/veloren/verify_v03.ps1 -Evidence 'runs/veloren/V03/<new-cycle>' -PythonExe '<absolute-real-python.exe>'
```

`prepare_v02.py --task V03`建立`build/veloren/v03-upstream/`与`v03-agent/`，仅增加一个显式二进制及子目录恢复模块，不改变原始上游或外部Cargo依赖。省略`--task`仍准备V02；本地桥版本从Cargo.toml读取。`verify_v03.ps1`核对原DLL，按锁定MSVC/nightly进行离线构建；`-BuildOnly`不运行游戏，也不授予生命周期资格。

`run_v03.py`依次执行真实服务器暂停/继续、原生自杀/重生、两个世界、实际断连、单所有者交接，以及独立正常保存/恢复进程。它使用SQLite备份API复制关闭的原生存档，以带类型的十六进制编码完整保留BLOB做离线比较。六个子进程分别在提交前、提交后、执行中、效果确认后、记忆半写和检查点暂存时由父进程按PID强杀，预期非零退出单独记账；不清除旧失败。

`check_v03_results.py`从服务器原始tick/位置/速度/生死轨迹、进程命令、持久日志及SQLite独立重算：正常新进程记忆/预算和原生角色/库存/技能/waypoint一致；所有恢复进程不重放旧动作；未知阻止执行，损坏/不兼容/世界不匹配明确拒绝；冻结执行与效果分母完整。V01 ABI回归和V02完整100动作回归另存子目录，引用相同库源码摘要，不能用旧资格代替本轮受影响检查。

这是恢复基础验证工具，尚不是Gamer/Teammate/NPC应用启动器。游戏原生存档不承诺任意当前位置保存，应用日志也不提供跨游戏存档的原子事务或断电恢复；瞬时效果无法从新进程查证时保持未知。所有日志、世界标记、状态、存档、产物和故障记录只留`runs/`/`build/`，不入源码仓库。

## V04 Gamer 任务与配对验证

先在新的`runs/veloren/V04/<new-cycle>/PLAN.md`冻结任务、重点、目标和验收标准，引用`docs/veloren/GAMER_V04.lock.json`和`taskpacks/veloren/gamer-v04.json`。准备相同的V00关闭存档；工具为每个任务/策略创建独立副本，不操作原世界。

```powershell
./tools/veloren/verify_v04.ps1 -Evidence 'runs/veloren/V04/<new-cycle>' -PythonExe '<absolute-real-python.exe>'
```

工具以MSVC构建`sdk/veloren/gamer.cpp`的无模型策略DLL，核对应用POD ABI、缺失目标及非法输入边界；`prepare_v02.py --task V04`建立独立overlay，保留全部外部Cargo包记录，只增加本地桥、现有vek依赖边、一个显式入口及两个只读原生事件观察钩子。然后按锁定nightly/MSVC执行`--locked --offline`构建和真实游戏批测。`-BuildOnly`仅构建；`-Development`只运行独立开发种子9001，不能授予正式资格。

正式批次包含三任务族×八布局种子×两策略，共48个新进程。地图种子仍为424242，布局标签不进入策略；所有样本共享相同动作/时间/观察/模型预算。每例进行原生角色加载、任务、保存退出；失败/超时/未执行留在预先冻结的完整分母。用户中断时父工具终止自己启动的当前子进程，不自动重开；使用新目录继续研发，不能把新开局称为旧局恢复。

`run_v04.py`保存命令、PID、退出状态、原始轨迹与输入/输出，`check_v04_results.py`独立核对动作效果、目标伤害/死亡归因、存活返回、真实背包和掉落物，并用冻结的C++ DLL逐决策重放；输出`independent-results.json`、`cases.csv`及24个配对差值。模型请求/费用固定0；计时区分完整进程墙钟、任务、模拟与策略核对时间，不授予V09渲染性能。详细接口、结束提案与判定边界见`../../sdk/veloren/README.md`。

V04改变库版本或通用准备工具后，在独立子目录运行`verify_bridge.ps1`、`verify_v02.ps1`和`verify_v03.ps1`作受影响回归。V03回归仍须先写PLAN，覆盖正常新进程恢复及六个强杀点；执行输出只留本机。已有失败和旧版本锁保持原样，GitHub同步继续由用户单次手动触发。

## V05策略/契约验证（真实游戏入口见下文）

先在新证据目录写PLAN，执行`verify_v05_contract.ps1 -Evidence <new-directory> -PythonExe <python.exe> -BaselineEvidence <passed-local-core-baseline>`。可传`-CoreDll`与`-VisualStudioDirectory`；复用本机固定Rust nightly-2026-06-13，离线编译，不使用模型或账号。

工具先用MSVC C++17/W4/WX/MT构建`veloren_teammate.dll`，运行`check_v05_policy.py`的150项实际DLL检查，再重跑V01及Rust公开契约探针。输入/布局、错误DLL、重复/跨世界/队伍权限、在途取消、手动接管与未知阻塞均覆盖；contract-summary明确写game_cases=0、native_response_samples=0及V05 not_qualified。不能把该工具当作真实游戏测试。

`TEAMMATE_V05.lock.json`和`teammate-v05.json`已冻结原12例/100事件/响应门槛。V05真实执行器、事件测量及独立审计现已通过；cycle-005/006为前设备下载/缓存阶段记录。实际游戏及合法双角色基线步骤见下文。继续前先看根HANDOFF和本地最新报告。

## 固定上游断点下载

`fetch_upstream.py`用于官方固定Git树的对象恢复、断点下载和逐文件核对。`--fetch`使用不更新引用/FETCH_HEAD的分批Git对象下载；`--api`为Git网络故障时的官方API回退，只使用现有非交互GitHub凭据，值仅在进程内存中使用，遇认证/速率错误停止新请求。大文件以完整对象传输，严格核对字节数及Git blob SHA。`--recover-zip`只导入旧ZIP前缀中与固定树一致的完整条目，不能将截断ZIP本身称为通过。

参数为`--checkout <dedicated-download-checkout> --manifest <pinned-official-tree-json> --evidence <new-cycle>`；当前官方清单在本机cycle-005-download中。`--materialize`要求全部对象齐全，使用原生Git展开并核对整个索引树/HEAD、全部文件及原Cargo锁。Cargo.lock采用与旧Windows锁一致的原生CRLF形式，源Git对象不变；可追溯说明见本机PLAN-rev002及报告。

cycle-005已完成`build/veloren/upstream`的11842文件/10654资源，独立源基线为`runs/veloren/V05/cycle-005-download/source-baseline`。这只授予下载完整性；cycle-006又通过Windows Cargo缓存验收，该下载轮次当时尚未完成游戏验收，当前V05结果见根HANDOFF。

## Cargo锁定依赖缓存

cycle-006已补齐Windows MSVC x64所需的5个Git源及809个crate；在线fetch、离线fetch、离线metadata及809个原锁SHA256核对均通过。证据在`runs/veloren/V05/cycle-006-dependencies`。完整锁中其余256个registry包不属于本次目标/默认解析集合，不宣称其他平台或所有feature均已缓存。

新轮先写PLAN，再运行`fetch_dependencies.py --evidence <new-cycle> --native-auth`，默认使用Git CLI；`--libgit2`切换Cargo内置后端。若初始离线检查已通过，工具明确记录跳过在线步骤，复验同一缓存。`--native-auth`只非交互读取现有GitHub凭据，认证限于github.com子进程内存；日志不保存认证值。

正常Git传输失败时，`fetch_git_dependencies.py --evidence <cycle>/official-api --id-helper build/veloren/cache-tools/cargo-cache-id.exe`从各源官方只读API恢复原Git对象。每个blob/tree和原提交都必须严格复现锁定对象ID，通过fsck后才能作为完成的锁定提交发布到普通Cargo缓存；使用浅缓存，不冒充完整仓库历史，不改URL/锁或使用替代版本。之后仍须让原生Cargo执行fetch与离线核验。

缓存定位helper为`cargo_cache_id.rs`，使用当前Cargo fe63976b相同的rustc-stable-hash0.1.2及小端64位输出；官方crate摘要为781442f29170c5c93b7185ad559492601acdc71d5bb0706f5868094f45cfcd08。临时源码可从官方static.crates.io取得，按该摘要核对后展开；在已导入MSVC x64和固定Rust环境的PowerShell中，以`rustc --crate-name rustc_stable_hash --crate-type rlib --edition 2021 <crate>/src/lib.rs -o <build>/librustc_stable_hash.rlib`编译，再以`rustc --edition 2021 tools/veloren/cargo_cache_id.rs --extern rustc_stable_hash=<build>/librustc_stable_hash.rlib -o <build>/cargo-cache-id.exe`生成。已有本机helper和原生Cargo缓存标识一致性证据在cache-id-helper.json；只用于开发缓存，不随游戏交付。

`audit_dependencies.py --evidence <cycle>`独立核对所有已缓存归档与原锁摘要、5个原提交和原生Cargo实际checkouts，并强制离线运行Windows目标metadata。它不编译/运行游戏；父任务资格仍以真实游戏验收为准。

审计直接从本次Cargo离线元数据发现缓存路径，不需要旧轮official-api报告。可用`--checkout`、`--cargo-home`和`--rustup-home`选择本机已准备的数据/工具链；默认采用本仓库build/veloren布局。

## V05 原生双角色与配对验收

先按接续指南准备核心通过收据、固定上游资源和锁定依赖。每次执行先在新目录写`PLAN.md`，禁止覆盖旧输出。`verify_v05.ps1`从源码构建实际游戏入口和C++策略，`-BuildOnly`只授予编译检查。

```powershell
./tools/veloren/verify_v05.ps1 -Evidence 'runs/veloren/V05/<native-cycle>' -PythonExe '<python.exe>' -BaselineEvidence '<passed-core-receipt>' -WorldBaseline '<closed-native-world>' -Prepare
```

该步骤只在原生世界副本创建并保存两个角色及组队基线。后续`-WorldBaseline`取其`cases/native-baseline/world`，不要直接修改SQLite或角色状态。完整验收使用另一个新目录：

```powershell
./tools/veloren/verify_v05.ps1 -Evidence 'runs/veloren/V05/<evaluation-cycle>' -PythonExe '<python.exe>' -BaselineEvidence '<passed-core-receipt>' -WorldBaseline '<native-cycle>/cases/native-baseline/world'
```

完整执行12例候选与12例固定策略，每个进程使用同一关闭基线的独立副本。`check_v05_results.py`从原始服务器样本重算效果、组队任务、响应tick、墙钟时延、完成时间、干预和配对收益，并实际重放C++策略。`check_v05_audit.py`使用真实成功轨迹的篡改副本检查假效果、他人击杀、重复执行、迟到接受及控制权冲突均被拒绝。输出只保留本机。

`-Development`只运行开发样本，不授予V05资格。直接调用`run_v05.py --development --development-case <完整案例id>`可选择多个冻结开发案例；完整验收不允许选择子集。只读契约验证仍见`verify_v05_contract.ps1`，不能替代真实游戏。

## V06 四角色 NPC 构建与验收

完整步骤见[四角色NPC说明](../../docs/veloren/NPC_V06.md)。`verify_v06.ps1`离线构建应用DLL和真实游戏入口，核对原核心收据及原上游/外部依赖；`-Prepare`创建原生四角色关闭基线，`-Development`只跑32秒首进程与三次恢复，`-BuildOnly`不运行游戏。完整轮首进程连续1800秒墙钟与模拟，随后三个新进程恢复。

`run_v06.py`固定进程分母并保存退出码、原生SQLite和检查点收据；`check_v06_results.py`重算连续四角色、输入/动作回执、交易/服用、隐私/关系和完整C++策略；`check_v06_audit.py`在副本核对反例。`verify_v06_contract.ps1`另跑V01、42项三语言布局值及56项实际核心契约；`check_v06_recovery_faults.py`对已完成检查点运行15类实际新进程拒绝。契约和开发轮均不授予V06资格，失败不删除。新设备必须建立自己的证据，所有原生存档与输出仅留本机。

策略0.2增加四角色原生组队和独立并发动作通道：受伤后可用原生翻滚、守卫primary和已有补给自保。`run_v06.py --development --threat-development`仅开发副本可创建普通原生rat AI，用真实伤害触发求援/保护；正式轮不创建该开发敌人。已知失败动作保留，未知阻止新派发，动画未结束时不重复申请补给。

## 复核已完成的V05/V06证据

`check_v05_results.py`、`check_v05_audit.py`、`check_v06_results.py`及`check_v06_audit.py`支持`--output <新目录>`，把复算结果及反例副本写入新目录，保留`--evidence`中的原始记录。原有省略`--output`的首次验收入口保持兼容；输出目录必须不存在。历史轨迹重放和契约重编译不能记作新的游戏运行或30分钟长测。V06反例文本显式采用UTF-8，中文旁注不会依赖Windows本机代码页。

## 四层架构通关验收后的关机

[关机包装脚本](playthrough_shutdown.py)在 Windows 上启动指定的前台验收程序。程序退出码为 0，且独立判定器交付本轮最终通过回执后，脚本才开始 600 秒倒计时。默认模拟，可在新的本地目录通过 `status.json` 查看进度。

从仓库根目录运行。`$python` 是本机 Python 解释器路径，`$pipeline` 是实际前台验收入口及其参数的数组，首项为可执行程序路径。每轮使用一个新目录。

```powershell
$session = 'runs/veloren/playthrough/power-001'
& $python -B tools/veloren/playthrough_shutdown.py run --run-dir $session -- @pipeline
```

正式启用时在 `--` 前加 `--shutdown`。从另一终端运行以下命令可在关机请求发出前撤销本轮关机，前台验收程序继续运行。

```powershell
& $python -B tools/veloren/playthrough_shutdown.py cancel --run-dir $session
```

验收入口应等待游戏及独立判定器结束，并在退出前完成存档、报告和证据写入。包装脚本向本轮前台程序提供 `VELOREN_PLAYTHROUGH_RUN_ID` 和 `VELOREN_PLAYTHROUGH_FINAL_AUDIT`。独立判定器确认全部通关任务和四层调用证据后，将以下 UTF-8 JSON 写到同目录临时文件，再原子替换 `VELOREN_PLAYTHROUGH_FINAL_AUDIT` 指定的文件。

```json
{"task":"VELOREN_PLAYTHROUGH","stage":"final","run_id":"<VELOREN_PLAYTHROUGH_RUN_ID>","passed":true}
```

## Veloren 四层架构通关验收

从完整源码检出运行 `build_playthrough.ps1`。脚本暂存 Teammate 支援树、历史路径和配款模块，并用同一套 JDK 从公共决策表生成 V11 选用的 Rust 规则。[行为模块与接入说明](../../docs/GAME_BEHAVIOR_MODULES.md)

[任务包](../../taskpacks/veloren/gamer-playthrough.json)以原生新世界和普通角色为起点。Gamer 从游戏内取得补给，进入原版 Cultist Dungeon，击败 Mindflayer，经原生出口返回地表并存活落地。游戏动作走 Native Agent C ABI，路线恢复直接调用 Minecraft 使用的 Java 17 `route-recovery` 实现。

在开发开始时启动监护，并在同一轮次目录运行各版 Mod。`$python` 为本地 Python，`$javac` 和 `$java` 为 Java 17 编译器和运行时。`$branch` 是本轮独立 Git 分支。

```powershell
$session = 'runs/veloren/playthrough/power-001'
$pipeline = @($python, '-B', 'tools/veloren/playthrough_workflow.py', '--branch', $branch)
& $python -B tools/veloren/playthrough_shutdown.py run --run-dir $session --shutdown -- @pipeline
```

另开终端构建和启动实机。每次执行用同一轮次目录。首次执行抽取一次地图种子，后续执行恢复同一原生地图和角色。`--ticks` 控制当前进程的执行长度。

```powershell
./tools/veloren/build_playthrough.ps1 -Javac $javac
& $python -B tools/veloren/run_playthrough.py --run-dir $session --build build/v11 `
  --core-dll build/veloren/core-install/bin/libnative_agent.dll --java $java --ticks 2400
& $python -B tools/veloren/check_playthrough.py --run-dir $session
```

策略迭代可给构建脚本加 `-Iteration`，跳过链接时优化并使用独立的构建缓存。运行器相应加 `--iteration-build`，继续使用同一份原生存档。长轮次可用 `--pace 2` 加快墙钟运行节奏，游戏模拟步长仍为约 33.3 毫秒。

需要暂停当前实机轮次时，在其 `evidence/iteration-NNN/session` 目录新建空的 `stop.request`。当前动作结束后，运行器正常保存并退出，以便后续版本接着运行。

判定器检查原生服务端、地图和角色存档、动作回执及 `route-recovery` 的重选证据。Token 汇总工具通过根会话及子会话的累计用量计算本轮增量。把完整 Token 汇总保存为轮次目录中的 `token-usage.json`，原始游戏和会话日志保存在本机。独立分支发布后，把本轮 `run_id` 和远端确认的完整 `commit` 写入 `publication.json`。监护复核独立分支和终审回执后启动倒计时。

## V09 原生带渲染压测

从仓库根目录运行。使用已核验的本机核心收据、固定上游资源和锁定的 MSVC Rust 工具链。`$python` 为本机 Python 3.11+ 可执行文件，`$world` 指向含 Bohakan、seed 424242、已正常保存并关闭的本地世界。每次构建和正式运行各用一个新目录。

```powershell
./tools/veloren/build_v09.ps1 -Evidence runs/veloren/V09/build-001 -PythonExe $python -BaselineEvidence runs/veloren/local-baseline/core-002
& $python -B tools/veloren/run_v09.py --attempt runs/veloren/V09/attempt-001 --build runs/veloren/V09/build-001 --baseline $world
```

运行器在世界副本中原生创建并保存六个角色。随后各进程从同一六角色存档开始，依次执行带 Agent 的性能臂、相同控制输入的游戏基线、连续八小时混合负载和独立故障注入。完整性能臂和基线各含 60 秒预热及 1800 秒测量。六个客户端使用同一回环服务器，第一个客户端实际渲染。负载采用三方向生产适配器和定时移动、停止动作，模型调用为零。

查看轮次目录的 `status.json`、各阶段 `exit.json` 和 `audit.json`。判定器重放服务器位移、停止状态与动作回执，复算实际渲染帧、主线程 p99、模拟 tick 及进程资源。完整通过的轮次生成 `REPORT.md` 和 `final-results.json`，门槛见[压测配置](../../docs/veloren/STRESS_V09.lock.json)。

### Windows GPU 云桌面部署包

云桌面启动命令及结果位置见[包内 Codex 指南](cloud/CLOUD_RUN.md)。`package_v09.py` 使用 Windows x64 CPython 3.12 构建离线 ZIP；`--build` 指向包含源码快照和收据的构建目录，`--bin-dir` 指向对应的游戏 EXE 和核心 DLL，`--map` 指向冻结的 Bohakan 地形文件。另传入 x64 Microsoft.VC143.CRT 再分发目录、MinGW 的许可证目录和新 ZIP 路径，具体参数见 `package_v09.py --help`。打包时按固定 Git 树逐个校验资源。云端由原生 `prepare` 从地形创建当地数据库；仓库内原有的 `--baseline` 模式仍可使用已关闭的本地存档。
