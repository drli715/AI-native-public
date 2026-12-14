# Native Agent v1：安装、接入与交付边界

套件 **1.0.0**，开发标准 **1.2**。共享核心 **0.17.0 / C ABI 1.15 / 133 操作**。
交付目标：Windows x64；UE 5.8.3、Unity 2022.3.62f1c1、原生开放命令游戏。VR已移出当前开发范围。

## 安装与运行

将运行ZIP解压到一个全新目录，在该目录打开PowerShell。运行不需要Python、编译器、UE/Unity Editor或模型账号。

```powershell
.\bin\native_agent_host.exe --self-test
.\bin\native_agent_host.exe --list-operations
.\bin\native_agent_host.exe --adapter-preflight .\bin\adapter.namp 15
.\bin\orchard-agent.exe --task .\taskpacks\orchard\qa.task --host .\bin\orchard-game.exe --manifest .\bin\adapter.namp --state .\qa-state --out .\qa-result
.\bin\orchard-agent.exe --task .\taskpacks\orchard\gamer.task --host .\bin\orchard-game.exe --manifest .\bin\adapter.namp --state .\gamer-state --out .\gamer-result
.\bin\orchard-agent.exe --task .\taskpacks\orchard\teammate.task --host .\bin\orchard-game.exe --manifest .\bin\adapter.namp --state .\teammate-state --out .\teammate-result
.\bin\orchard-agent.exe --task .\taskpacks\orchard\npc.task --host .\bin\orchard-game.exe --manifest .\bin\adapter.namp --state .\npc-state --out .\npc-result
```

每条命令完成真实游戏动作后退出，`report.json`记录目标与剩余预算，`trace.jsonl`导出观察、动作及游戏确认后的状态；`host/protocol.jsonl`记录实际协议，`host/launch.json`与`process.json`记录独立游戏进程。
`--state`和`--out`必须使用新的目录；复跑时更换名字。四角色依次注册到独占本地管道：两名搬运员、一名维修员、一名医护员；该连接由本地应用拥有，不提供远程多租户认证。

停止与新进程恢复示例：

```powershell
.\bin\orchard-agent.exe --task .\taskpacks\orchard\npc.task --host .\bin\orchard-game.exe --manifest .\bin\adapter.namp --state .\npc-save --out .\npc-stop --pause-after 8
.\bin\orchard-agent.exe --task .\taskpacks\orchard\npc.task --host .\bin\orchard-game.exe --manifest .\bin\adapter.namp --state .\npc-save --out .\npc-resume --resume
```

游戏存档保存权威世界、已确认效果与有界收据；Agent保存任务摘要、已用动作预算和四角色隔离的原生私有记忆。恢复不清零预算、不从Agent记忆重建游戏世界；任务变化、损坏或世界/预算/记忆不一致时明确拒绝，进入人工核对。该额外宿主模板支持有序停止恢复；跨文件中途强杀不保证原子事务。一般核心故障恢复见`docs/NATIVE_AGENT_RECOVERY_V1.md`及N16/N26证据，不将其扩大为此模板的任意崩溃恢复保证。

关键记忆事务若返回`NA_PERSISTENCE_LATE`，SDK关闭异常端点并重开实际日志，核对已持久化值、版本和角色。确认已提交则不再写入；只有磁盘版本明确未变化时，才允许在三次上限内重试该记忆CAS，游戏动作不会重发。报告以`late_persistence_acks`保留迟到次数；功能恢复不授予当前磁盘性能资格。

## 额外命令宿主接入步骤

Orchard Relay是核心冻结后新增的独立游戏，规则仅在`adapters/orchard-command/host.cpp`。站点0为交付点，1～4各有一件货物；搬运员移动、拾取并交付，每件10分。维修员在2号站点修理获5分，医护员在4号站点治疗获7分。各方向任务基于观察选择动作，经核心策略/动作接口送入独立游戏；游戏验证角色和位置，持久化效果后才确认。

1. 运行宿主后，读取其`NAD1`实时发现帧，使用该Build、实例和世界代次；配置文件中的实例值不能冒充活进程身份。
2. 按`adapters/orchard-command/adapter_manifest.json`映射八项观察、`orchard.act`的`kind/step`参数与四方向必需能力。`adapter.namp`是本版二进制清单。
3. `na_adapter_preflight`校验方向；附着现有世界、绑定角色并建立会话。QA角色额外授予QA记忆权限，其他方向没有该权限；游戏没有调试真值字段或远程命令执行。
4. 使用有界本地策略tick、动作prepare/check/complete，以及宿主采样时钟事件；不等待外部LLM。持续连接复用同一游戏进程。
5. 根据游戏确认效果判定任务，导出轨迹；查询、取消均保留既有终态，未知结果保持未知。每实例最多512条动作收据，4个私有记忆条目；任务预算最多128动作。
6. 修改任务模板中的种子、方向和合法策略，先固定目标与预算，再执行并保存完整失败分母。

任务格式：`ORCHARD_TASK_V1 <qa|gamer|teammate|npc> <seed:1..8> <budget:1..128> <QA计分缺陷:0|1> <nearest|farthest>`。缺陷开关仅限QA，改变真实游戏计分供判定器定位；正常游戏为0。Teammate共享资源认领和意图消息；NPC执行四种角色行为并持久保存角色私有进度。

## 组件入口

`include/`和`lib/`为C/C++ SDK；`bindings/csharp/`及`bindings/python/`为完整语言Layer，Python仅用于可选工具。`bin/native_agent_host.exe --stdio --role player`提供持久机器端点；操作与错误码见同包`docs/NATIVE_AGENT_COMMAND_V1.md`及`include/native_agent/*.h`。

`kits/qa`、`kits/gamer`、`kits/teammate`、`kits/npc`保留原已验收的四方向运行套件与教程；版本分别0.21.0、0.22.0、0.23.0、0.24.0。新宿主四方向启动不替代这些既有功能模板的业务验收。

`plugins/unreal/NativeAgentRuntime`是UE插件，将其放到游戏`Plugins/`，按插件教程编译；`plugins/unity/com.nativeagent.runtime-0.19.0.tgz`通过Unity Package Manager安装。插件使用同一冻结核心。原生打包游戏示例ZIP在`examples/engines/`，解压后可运行；Editor和引擎SDK不随包分发。

## 独立源码构建

解压源码ZIP到新目录。安装Windows x64 MinGW UCRT64 GCC16.1、CMake3.24或以上，确保编译器和mingw32-make在PATH；在源码根目录运行：

```powershell
cmake -S native -B build/core -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build/core --parallel 4
ctest --test-dir build/core --output-on-failure
cmake --install build/core --prefix install
cmake -S sdk/command-orchard -B build/orchard -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$PWD/install"
cmake --build build/orchard --parallel 4
cmake --install build/orchard --prefix install
```

将运行包的`bin/adapter.namp`复制到新`install/bin`，在新生成的程序上运行上面的任务命令；修改清单时使用源码`tools/native/compile_adapter.py`重新编译，需Python3及本源码绑定。原四方向SDK的构建参数见各自README。源码独立构建会生成新的产物摘要，不能用重建二进制覆盖冻结发布DLL。

## 兼容性与资格

|范围|已支持或已测|边界|
|---|---|---|
|原生/ABI/语言|Windows x64，C/C++、C#、Python工具，MinGW与MSVC消费者|MSVC使用C ABI；不承诺C++编译器ABI通用|
|UE|5.8.3，实际打包Game，40项功能断言|NullRHI功能；无渲染帧率或导航性能资格|
|Unity|2022.3.62f1c1 Win64 Mono与IL2CPP，42项功能断言|nographics功能；四方向Teammate/NPC场景为Mono|
|桌面性能|N25单owner原生16Agent/60Hz、64Agent回合、C卷存储、CPU小模型|原双owner、D卷失败保留；总帧抖动另列，非硬实时|
|可靠性|N26同一原生ASan进程8小时、10维非VR矩阵及独立引擎/故障测试|8小时资格不扩大为各引擎8小时测试|
|模型|可裁剪MiMo/Qwen异步API、真实CPU小模型训练/切换|新宿主本地任务零API；不含账号、凭据、远程或本地大模型权重|
|范围外|VR、Linux/macOS/移动设备、ARM、GPU模型推理、热电资格|未授予相关支持或性能资格|

四方向是开发模板，不代表任意游戏的完整QA覆盖、最优玩家、成熟队友或完整NPC产品。版本与每文件摘要见`RELEASE-LOCK.json`；模块、依赖与许可证见`MODULES.json`、`DEPENDENCIES.json`及`licenses/`；原失败索引和验收来源见`evidence/`。
项目自有源码/二进制按项目所有者的本地交付授权提供，不在本轮添加新的第三方再分发授权。MinGW/GCC运行库、MIT2048以及引擎相关文件保留各自许可与声明；不包含Editor安装器或凭据。
