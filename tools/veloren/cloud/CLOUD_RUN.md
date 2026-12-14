# 在 Windows GPU 云桌面运行 V09

在已登录的 Windows 10/11 x64 或兼容的 Windows Server 桌面会话中，将 ZIP 完整解压到可写的短路径，例如 `C:\V09`。使用支持 Direct3D 12 的硬件 GPU 和厂商驱动，保持桌面和主机在线，允许本机回环 TCP。程序绑定本地临时端口。原生宿主使用一个 1280×720 窗口。包内附游戏资源、Python、所需应用运行库及固定地形，正式运行约需 9 小时 5 分钟以上。

## 给 Codex 的启动命令

当用户要求开始正式压测时，在解包目录用 PowerShell 执行：

```powershell
.\start-v09.cmd run
```

让前台命令持续运行并监看到退出。它先校验包内文件和 D3D12 硬件，再依次执行原生建档、带 Agent 性能对照、关闭 Agent 的基线、连续八小时混合负载、独立故障注入、最终审计。两个性能臂各含 60 秒预热和 1800 秒计时。六个角色由云桌面上的原生服务器创建。首次部署只需要这一个命令。

| 其他命令 | 用途 |
| --- | --- |
| `.\start-v09.cmd check` | 核对 SHA-256、运行架构、桌面会话和硬件 D3D12；退出后即可看到检查结果。 |
| `.\start-v09.cmd smoke` | 单独验证六客户端、原生服务器、GPU 首帧和正常保存，完成准备阶段后退出。 |
| `.\start-v09.cmd status` | 从另一个终端查看最近一次运行的原生 PID、阶段或退出原因。 |

启动器会打印本轮证据目录。正式结果位于 `runs/veloren/V09/run-*/`。退出码 0 且该轮 `status.json` 为 `passed` 时，查看 `REPORT.md` 与 `final-results.json`。短测目录前缀是 `smoke-`，成功状态是 `smoke_complete`。出现非零退出码时保留该目录，检查阶段下的 `exit.json`、`process.log`、`native-health.jsonl` 或 `audit.log`。每次调用都使用新目录。新运行遵循用户对修复、重跑和中断的当次指令。

## 配置与验收

V09 部署 revision 6 已按验收锁 revision 2 通过 0.1 semantic 验收，场景为 seed 424242、Bohakan、六角色、外部模型调用 0。启动所用输入只有冻结地形；角色、SQLite 与世界模拟状态在目标机生成。验收门槛见 `docs/veloren/STRESS_V09.lock.json`。

原生二进制摘要见 `bin/binaries.json`，文件清单见 `manifest.json`。随包的 V09 适配源码用于定位原生日志。上游 Veloren 提交为 `cd75076cf157d47c97bdf21c5bd7012cc4959dfc`，许可及资源署名见 `licenses/` 与 `assets/credits.ron`。
