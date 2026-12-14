# 从干净下载接续 Veloren 开发

当前V00～V07通过，V08可选，V09 部署 revision 6 已通过 0.1 semantic 验收，V10 已通过 0.1 semantic 本机发布验收，具体范围见TASKS与[视觉说明](VISUAL_V07.md)。核心0.17.0 / C ABI1.15 /133操作，Rust适配0.6.0，NPC策略0.2.0，Teammate策略0.1.0，Gamer策略0.3.2及原锁保持；独立V07视觉库0.3.9/策略0.3.6不追改旧资格。V07历史结果不代替新设备复验，外部服务须自行明确授权，凭据与完整执行记录仅留本机。先读根HANDOFF、AGENTS和TASKS。每项使用独立本地分支，GitHub写入仍需本次明确授权。

## 仓库与本机依赖

仓库保留当前源码、单元测试源码、构建/验证工具、版本锁及简短交接。`runs/`中的历史证据、地图/角色存档、二进制、编译缓存、机器配置、`.vscode/`和真实凭据均不随仓库提供。下文在新设备本机重新建立这些依赖，不需要另一台设备的旧聊天或旧验收文件。

Windows x64需要Git、Git LFS、PowerShell、真实Python3.11+、CMake3.24+、MinGW UCRT64 GCC/Make，以及Visual Studio C++ x64/Windows SDK；构建图形客户端还需要Ninja。实际资格的版本见`BUILD_V00.lock.json`；不要静默升级上游、Cargo.lock或features。Unity/Unreal等其他方向的编辑器是各自README中的外部依赖，不包含在此仓库。

## 1. 下载并固定外部游戏源码

在本仓库根目录执行：

```powershell
git clone --no-checkout https://github.com/veloren/veloren.git build/veloren/upstream
git -C build/veloren/upstream checkout --detach cd75076cf157d47c97bdf21c5bd7012cc4959dfc
git -C build/veloren/upstream lfs pull
New-Item -ItemType Directory -Path runs/veloren/local-baseline/game -Force
python tools/veloren/inspect_upstream.py --checkout build/veloren/upstream --lock docs/veloren/UPSTREAM.lock.json --evidence runs/veloren/local-baseline/game
```

若本机已有该目录，先核对提交和未提交修改，不覆盖或重置。资源核对失败时保留失败，不用空资源或LFS指针继续构建。

使用官方rustup安装Windows MSVC主机工具，并把`RUSTUP_HOME`和`CARGO_HOME`分别设为本仓库的`build/veloren/rustup`、`build/veloren/cargo`；采用`--profile minimal --no-modify-path`，安装`nightly-2026-06-13-x86_64-pc-windows-msvc`及其`rustfmt`组件。这样`build/veloren/cargo/bin/cargo.exe`可被既有工具定位。工具不读取或上传外部模型密钥。

## 2. 本机构建核心并生成本机基线

把MinGW UCRT64的`bin`加入当前PowerShell子进程PATH，然后执行：

```powershell
./tools/veloren/verify_core.ps1 -CMake '<absolute-cmake.exe>' -Evidence runs/veloren/local-baseline/core
```

此步骤从仓库`native/`构建、运行CTest、安装到`build/veloren/core-install`，核对0.17.0/ABI1.15/133操作，并在本机生成`core-artifacts.json`。不同设备构建的DLL摘要可以不同；后续工具必须引用该次通过基线的DLL和收据，不能复制旧摘要或伪造验收记录。

## 3. 构建游戏并重新准备私密世界

```powershell
./tools/veloren/verify_game.ps1 -Evidence runs/veloren/local-baseline/game -Stage metadata -CMakeDirectory '<cmake-bin>'
./tools/veloren/verify_game.ps1 -Evidence runs/veloren/local-baseline/game -Stage build -CMakeDirectory '<cmake-bin>' -NinjaDirectory '<ninja-bin>' -PythonDirectory '<real-python-bin>'
```

第一次依赖下载在此完成。V01～V04验证随后使用`--locked --offline`；出现缺失缓存时先按固定锁补齐依赖，不能删除`--locked`或改版本。

运行真实客户端时，设置`VELOREN_ASSETS`为`build/veloren/upstream/assets`的绝对路径，`VELOREN_USERDATA`指向一个新的本地目录，再启动`build/veloren/target/x86_64-pc-windows-msvc/debug/veloren-voxygen.exe`。通过原生单人模式创建新世界及本地角色，不需要外部账号或API key。原基线的公开生成参数为：

|参数|值|
|---|---|
|seed|424242|
|gen_opts.x_lg / y_lg|8 / 8|
|scale / map_kind|2.0 / Square|
|erosion_quality / day_length|1.0 / 30.0|

用原生游戏操作进入Ton区域、创建角色并设置营火waypoint，正常保存退出。原参考waypoint为世界XYZ `(1616,3152,171)`。新设备应自行读取和核对原生保存结果；不能把Agent记忆或直接写角色数据库当作移动/保存。如果原生生成或出生点不同，保留差异并按开发要求冻结新场景，不能直接继承本机历史业务通过声明。

`-WorldBaseline`应指向这个已关闭的原生世界目录，其中需有`map.bin`、`meta.ron`与`saves/db.sqlite`。使用原生单人模式的本地身份及角色；运行入口会加载该身份的第一个已保存角色。不要上传该目录、角色UUID或数据库。工具只复制基线，不修改原存档。

## 4. 使用新设备自己的基线运行验证

先创建新的证据目录并写`PLAN.md`，固定任务、重点、目标、验收标准与对应版本锁；下面的`<new-cycle>`必须替换为新的目录名：

```powershell
./tools/veloren/verify_bridge.ps1 -Evidence 'runs/veloren/V01/<new-cycle>' -PythonExe '<absolute-python.exe>' -CoreDll build/veloren/core-install/bin/libnative_agent.dll -BaselineEvidence runs/veloren/local-baseline/core
./tools/veloren/verify_v02.ps1 -Evidence 'runs/veloren/V02/<new-cycle>' -PythonExe '<absolute-python.exe>' -CoreDll build/veloren/core-install/bin/libnative_agent.dll -BaselineEvidence runs/veloren/local-baseline/core -WorldBaseline '<closed-local-world>'
./tools/veloren/verify_v03.ps1 -Evidence 'runs/veloren/V03/<new-cycle>' -PythonExe '<absolute-python.exe>' -CoreDll build/veloren/core-install/bin/libnative_agent.dll -BaselineEvidence runs/veloren/local-baseline/core -WorldBaseline '<closed-local-world>'
./tools/veloren/verify_v04.ps1 -Evidence 'runs/veloren/V04/<new-cycle>' -PythonExe '<absolute-python.exe>' -CoreDll build/veloren/core-install/bin/libnative_agent.dll -BaselineEvidence runs/veloren/local-baseline/core -WorldBaseline '<closed-local-world>'
```

V02～V04的`-BuildOnly`可先核对源码接入，不会运行世界或授予业务资格；V04的`-Development`只跑开发样本。V03会终止自身启动的故障测试子进程，需要本机回环TCP和独立存档副本。系统安全弹窗由用户处理，不改安全设置。

这些参数替代工具默认的本机历史目录；旧默认值仅用于原开发机兼容。不得把缺失旧日志当作必须下载私密记录，也不得绕过DLL摘要核验。

## 5. 复现V05与后续接续

V05已按`TEAMMATE_V05.lock.json`revision5通过：12例候选与12例固定策略配对、162个真实事件、响应p99=2实际模拟tick。新设备仍需生成自己的本机证据，不复制旧存档、身份或测试输出。V05历史资格保持；V06当前状态见下节及台账。

`verify_v05_contract.ps1`只运行C++ DLL/Rust/核心契约与V01回归，其`game_cases=0`不能替代真实游戏验收。首次新增目标会触发核心实体屏障；旧采样须拒绝，再重新读取授权客户端。准入、取消请求、原生停止与业务成功分别记录。

先为每次执行创建新的证据目录并写`PLAN.md`，固定任务、重点、目标和验收。以第3节准备且已关闭的原生世界为起点：

```powershell
./tools/veloren/verify_v05.ps1 -Evidence 'runs/veloren/V05/<native-cycle>' -PythonExe '<absolute-python.exe>' -CoreDll build/veloren/core-install/bin/libnative_agent.dll -BaselineEvidence '<your-passed-core-baseline>' -WorldBaseline '<closed-native-world>' -Prepare
```

该入口复制世界，通过原生Client创建、保存两个角色，经邀请/接受建立原生队伍，不直接写角色数据库、位置、生命或库存。新的关闭双角色基线位于`<native-cycle>/cases/native-baseline/world`。再使用另一个新证据目录：

```powershell
./tools/veloren/verify_v05.ps1 -Evidence 'runs/veloren/V05/<evaluation-cycle>' -PythonExe '<absolute-python.exe>' -CoreDll build/veloren/core-install/bin/libnative_agent.dll -BaselineEvidence '<your-passed-core-baseline>' -WorldBaseline '<native-cycle>/cases/native-baseline/world'
```

完整入口从源码构建、运行全部24个隔离配对进程、复算原始服务器样本，并重放实际C++策略及审计反例。指令接受、墙钟回执、动作完成、团队收益和本地手动干预分别报告。`-BuildOnly`与`-Development`不授予业务资格；完整验收不能挑选子集。详见[工具说明](../../tools/veloren/README.md)。

角色停止须释放输入并通过原生Stand退出攀爬，再确认实际落地静止；接管/归还只有一个控制者。掉线依据`is_online`，重连新UID使旧绑定和旧指令失效；仅对原生明确拒绝的待保存载入做有界等待，未知结果禁止盲重发。独立判定区分原生中立输入与外部碰撞造成的物理位移。

共享核心保持C++，即时动作不等待外部LLM。当前资格限Windows固定区域、结构化无渲染、本地指令与本地手动控制器，不授予真人操作、视觉、全地图、渲染性能或NPC资格。GitHub写入仍由用户按次手动触发，源文件与简短交接之外的执行数据只留本机。

## 6. V06 四角色 NPC

V06使用原生创建并保存的四个自主Character，不需要旧设备角色或身份。新设备先按前文生成自己的核心/固定资源/世界基线，再按[NPC运行说明](NPC_V06.md)执行`verify_v06.ps1 -Prepare`；其关闭的`<prepare>/world`作为正式轮`-WorldBaseline`。完整轮保持1800秒墙钟与模拟时间、至少1000事件、三次新进程恢复；短轮及契约检查不能替代正式资格。原生UID可能在新进程复用，持久身份使用世界/CharacterId及新的宿主会话。所有输出、检查点和原生存档只留本机。

V06按NPC_V06 revision4通过：四角色连续1800.039秒墙钟、5409事件、7936隔离检查越界0、三次新进程恢复一致；55025服务器样本/503动作独立复算，重复/跨世界执行0，14反例与15恢复拒绝通过，模型0。 资格限Windows固定区域、结构化无渲染、自主保存Character四角色；实际袭击分支另有开发实机验证。最新本机报告`runs/veloren/V06/local-032-evaluation/REPORT.md`，详见[NPC说明](NPC_V06.md)。GitHub写入继续由用户按次手动触发。
