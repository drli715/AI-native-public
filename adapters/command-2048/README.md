# Command 2048 adapter 0.20.0

这是 N20 在冻结核心之后新增的适配包。游戏使用 `../oss-2048/game.hpp` 和 MIT 上游 `90343eb209e84fa9687d596f5d5eecfdf7d4df51` 的真实滑动、合并、计分及随机方块规则。核心仍是 **0.17.0 / ABI1.15 / 133操作**，不包含 `puzzle.slide`、2048规则或新的命令分支。

`adapter_manifest.json` 把语义能力 `puzzle.slide(choice:int0..3)` 映射为独立游戏的 `move(direction)`，观察来自 `inspect`。观察包含玩家可见的棋盘、分数、合法方向、移动数、局数及最大方块。方向0/1/2/3为上/左/下/右。board为16格指数的32字符十六进制文本；0为空，1表示2，2表示4。

## 运行已交付包

在工作区根目录执行，解压到一个新的目录；重复运行时更换目标名。

```powershell
Expand-Archive -LiteralPath 'archive/native-plugin/N20/delivery-001/native-agent-command-0.20.0-win64.zip' -DestinationPath 'build/n20-user-install'
& 'build/n20-user-install/native_agent_host.exe' --adapter-preflight 'build/n20-user-install/adapter.namp' 2
& 'build/n20-user-install/command-client.exe' 'build/n20-user-install/command-game.exe' 'build/n20-user-install/adapter.namp' 1 32
```

预检返回 ready；原生客户端启动独立游戏，通过持续管道观察并选择第一个合法方向，逐条输出真实棋盘，最后输出 `confirmed_moves:32`。该运行不需要 Python、编译器、Unity/UE Editor、模型或网络。客户端是演示任务，固定最多100步；不承诺最优策略或通关。关闭管道后游戏退出。

## 从源码构建新适配

按根目录 README 构建并安装 SDK。`-static`静态链接GCC运行库，核心仍通过精确的DLL导入库连接。

```powershell
$sdk = Join-Path $PWD 'install'
$out = Join-Path $PWD 'build/command2048-new'
New-Item -ItemType Directory -Force $out | Out-Null
$env:TEMP = $env:TMP = $out
g++ -std=c++17 -O2 -static -I "$sdk/include" -I "$sdk/include/native_agent" 'adapters/command-2048/host.cpp' "$sdk/lib/libnative_agent.dll.a" -o "$out/command-game.exe"
g++ -std=c++17 -O2 -static -I "$sdk/include" -I "$sdk/include/native_agent" 'adapters/command-2048/client.cpp' "$sdk/lib/libnative_agent.dll.a" -o "$out/command-client.exe"
Copy-Item -LiteralPath "$sdk/bin/libnative_agent.dll" -Destination $out
python -B tools/native/compile_adapter.py adapters/command-2048/adapter_manifest.json --library "$out/libnative_agent.dll" --output "$out/adapter.namp" --report "$out/preflight.json" --directions 2
& "$out/command-client.exe" "$out/command-game.exe" "$out/adapter.namp" 1 32
```

Python只用于编译作者JSON和评测。实际原生构建命令与输入摘要见N20的`build-005/report.json`。游戏规则、许可证和来源随源码包保存。

## 协议、状态和限制

游戏启动先返回 `NAD1 <manifest POD hex>`，最长65536字节。实例ID由活进程创建；文件内的占位ID不能用来恢复旧连接。当前Windows x64 little-endian POD布局锁定ABI1.15；其他架构未验证。后续请求／回复使用公共SDK的 `NAP1`／`NAR1`，请求行上限16384字节；损坏或超长帧关闭连接。每条请求要经过 `na_adapter_prepare`，传输后刷新context再用 `na_adapter_complete`。不要把任意外部文本拼成shell命令。

宿主拥有棋盘；连接或重新创建控制器会话不重置它。实例重启产生新身份，旧包返回STALE_WORLD。该版本不保存跨进程游戏棋盘，也不提供重置命令。需要恢复存档时应由游戏增加明确的存档能力。

回执容量128，按完整session/agent/action身份去重；相同编号不同参数返回CONFLICT。容量满返回BACKPRESSURE，不能清理回执后假装仍能全局去重。动作执行成功后丢失回复，先QUERY，不能无条件重发。`--deferred`使动作等待QUERY才执行，CANCEL可在实际效果前终止；立即完成的动作不能被撤销。`--non-idempotent --no-query`是验收故障配置，未知结果保留未知并受控退出。

管道是本机可信集成边界，没有网络认证；启动者授予player权限。命令包没有独立的远程用户权限字段，不能直接暴露给不可信网络客户端。QA、Teammate、NPC预检返回明确缺口。没有图像、空间、环境管理、多人协作、VR或实时资格。

跨宿主接入步骤与兼容矩阵见 `docs/NATIVE_AGENT_CROSS_GAME_V1.md`；N20证据见 `runs/native-plugin/N20/cycle-001/RESULT.md`。
