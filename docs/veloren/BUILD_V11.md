# Veloren V11 源码构建

## 从源码构建

准备 Windows x64、MSVC x64、Rust `nightly-2026-06-13`、Java 17、Python 3.11+，以及固定 Veloren 上游提交 `cd75076cf157d47c97bdf21c5bd7012cc4959dfc` 的源码和完整 `assets`。按依赖指南准备 Git LFS 资源、锁定的 Cargo 依赖和共享核心 DLL，再从仓库根目录构建。[Veloren 依赖说明](../../docs/veloren/README.md) · [构建工具说明](../../tools/veloren/README.md)

```powershell
./tools/veloren/build_playthrough.ps1 -Javac $javac
```

`$javac` 指向 Java 17 编译器。构建脚本应用固定的宿主补丁，并编译原生宿主和共享策略模块。[V11 宿主补丁](../../tools/veloren/v11-host.patch) · [V11 原生宿主](../../adapters/veloren/game/v11_main.rs) · [route-recovery 模块](../../sdk/strategy-modules/route-recovery)

从全新世界开始时，使用通关工具创建新的本机工作目录。首次运行由原生服务器生成地图和普通角色，后续每轮从同一目录恢复。运行器接收构建目录、共享核心 DLL、Java 17 和客户端 tick 数。全部阶段完成后，运行独立审计器核验原生角色、补给、地牢、Boss 击杀、存活撤离和共享策略调用。[全新世界通关流程](../../tools/veloren/README.md#veloren-四层架构通关验收) · [任务包](../../taskpacks/veloren/gamer-playthrough.json)
