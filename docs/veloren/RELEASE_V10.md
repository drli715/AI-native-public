# Veloren V10 · 0.1 semantic

目标平台为登录了交互桌面的 Windows x64，使用支持 Direct3D 12 的硬件显卡。场景固定在 Bohakan。六个原生客户端与同一服务器连接，分别承载 Gamer、Teammate 和四名 NPC。演示由本地结构化接口驱动，无需账号、模型凭据或在线推理。

## 安装、运行和恢复

将发布 ZIP 完整解压至一个新的可写目录。在该目录打开 PowerShell，运行以下命令。首次启动会校验清单中的文件，检测显卡，使用附带地形建立六个角色，再在独立进程中运行六角色演示。每个演示包含 5 秒预热和 30 秒测量，进场和正常关闭另计。演示沿用 V09 的故障投递阶段，同时校验过期会话和跨世界动作拒绝。

```powershell
.\start-v10.cmd check
.\start-v10.cmd start .\sessions\first
.\start-v10.cmd resume .\sessions\second --from-session .\sessions\first
```

每次运行使用一个新目录。测量结束后，宿主排空待确认动作，关闭原生客户端和服务器，审计成功后生成 `session.json`。恢复命令复制上一轮正常关闭的原生存档，核对数据库内容，再以新的世界代号启动。异常中断时使用最近一次已正常关闭的目录恢复。会话包含本机角色和存档，应留在本机。

每个会话的 `faults/actions.csv` 记录角色序号、动作 ID、方向、派发与确认 tick；`faults/frames.csv` 记录逐帧耗时；`faults/audit.json` 给出独立复算。可在本机从会话中导出轨迹：

```powershell
Copy-Item .\sessions\second\faults\actions.csv .\second-actions.csv
```

## 接口、范围与构建

Gamer、Teammate、NPC 的 Rust 入口分别位于包内 `source/adapters/veloren/src/gamer.rs`、`teammate_host.rs`、`npc_host.rs`。各方向通过核心 0.17.0、C ABI 1.15 执行授权观察和动作。演示验证固定场景中的角色动作、回执及存档生命周期；完整方向任务的范围见源码仓库 V04、V05、V06 任务锁。视觉识别、开放世界通关和 VR 均在此配置范围外。

从本仓库 revision 6 对应的 V10 分支构建，先按 V00 指南准备固定上游、核心 DLL、MSVC x64、Rust nightly-2026-06-13 和 Cargo 离线依赖。在仓库根目录运行：

```powershell
.\tools\veloren\build_v10.ps1 -Destination build/v10
python tools/veloren/package_v10.py build/v10 artifacts/Veloren-V10-semantic.zip
```

构建脚本检出上游 `cd75076cf157d47c97bdf21c5bd7012cc4959dfc`，应用包内同版宿主补丁并核对 Git 树 `707659f7025c4213e41abc57e252300bae7fa429`。打包使用本机 V09 r2 部署包中经完整 ZIP 摘要校验的地形、资源、运行库和许可，游戏程序取自本次 release 构建。发布清单按文件记录字节数和 SHA-256。Veloren 的 GPL-3.0 文本、CPython 和第三方声明见包内 `licenses`。V09 部署 revision 6 对应验收锁 revision 2。
