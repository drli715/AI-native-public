# Veloren 应用开发入口

更新于 2026-11-22。**V00～V07 和 V09 已通过，V08 可选，V10 已通过 0.1 semantic 本机发布验收。**本次 V09 采用 0.1 semantic 六角色混合负载，见[压测配置](STRESS_V09.lock.json)及[任务台账](TASKS.json)。

V07按VISION_V07 revision26在本机通过：原生48进程视觉21/24（导航8、交付6、战斗7）、结构化24/24；全新独立200图精确率0.9383、召回率0.95，定位/可见性/不可观察保持未知均1.00。vision0.3.9、C++策略0.3.6，Rust直接调用Windows原生curl，游戏无Python运行依赖。13项原生契约、开发40图及V01/V02/V03诊断回归通过，原V03正常恢复失败及所有视觉失败保留。资格只覆盖固定Bohakan区域的可见对象/可见性/位置，生命由授权原生接口提供；不授予图像生命/健康、FPS或8小时资格。本机报告`runs/veloren/V07/local-132-final-joint-audit/REPORT.md`；GitHub未写入，新设备须自建基线复验。详见[视觉说明](VISUAL_V07.md)。

V05按TEAMMATE_V05 revision5通过：24个实际配对进程全部正常退出，候选12/12、固定策略12/12；候选162个真实指令/打断/掉线事件，发布到宿主接受响应p99=2个实际模拟tick。独立复算9333条服务器样本、366次动作/决策；19个判定器反例通过，重复/跨世界执行0，外部模型0。 本轮V01/V02/V03受影响回归通过。资格限固定区域、Windows结构化无渲染、本地指令和本地手动控制器。最新本机报告`runs/veloren/V05/local-020-evaluation/REPORT.md`；新设备必须生成自己的基线和证据。

目标是在Veloren实际游戏中开发Gamer、Teammate、NPC三个方向，复用现有C++ Native Agent核心。支持目标为Windows x64、非VR；后续开发以本目录要求和独立任务清单为准。

- [开发要求与验收条件](DEVELOPMENT_REQUIREMENTS.md)
- [干净下载与新设备接续指南](CONTINUE_DEVELOPMENT.md)
- [任务、依赖与发布配置](TASKS.json)
- [Veloren GitHub引用锁](UPSTREAM.lock.json)
- [V00构建配置锁](BUILD_V00.lock.json)
- [V01 Rust/C ABI边界锁](BRIDGE_V01.lock.json)
- [V02授权观察/动作闭环锁](SEMANTIC_V02.lock.json)
- [V03生命周期/保存恢复锁](LIFECYCLE_V03.lock.json)
- [V04 Gamer场景/任务/策略锁](GAMER_V04.lock.json)
- [V05 Teammate冻结条件](TEAMMATE_V05.lock.json)
- [V06 NPC冻结条件](NPC_V06.lock.json)
- [四角色NPC架构、边界与运行](NPC_V06.md)
- [V07视觉范围与运行](VISUAL_V07.md)
- [V07视觉冻结条件](VISION_V07.lock.json)
- [C++ Gamer应用与运行说明](../../sdk/veloren/README.md)
- [Rust桥接源码与生命周期说明](../../adapters/veloren/README.md)
- [本机构建与资源核对工具](../../tools/veloren/README.md)
- [Veloren源代码](https://github.com/veloren/veloren)
- [本轮固定上游提交](https://github.com/veloren/veloren/tree/cd75076cf157d47c97bdf21c5bd7012cc4959dfc)

本仓库保留Agent源码和游戏适配；Veloren主工程直接从上述GitHub仓库取得，以完整提交号固定，不向本仓库复制整个游戏或大型资源。Cargo依赖、资源与平台工具链按锁定版本另行准备。主分支更新不会自动替换本轮引用。

先读仓库根目录`HANDOFF.md`、`AGENTS.md`、`README.md`，然后阅读本目录。当前v1.0.0 / 核心0.17.0 / ABI1.15 /133操作及标准1.2的既有资格保持；新应用使用V00～V10编号，不把旧通用层验收当作Veloren业务验收。

本机已接收PR #1并实施V00：核心独立构建、31项CTest、安装后自检、ABI1.15/133操作、固定上游与资源核对，以及Veloren客户端/服务器源码构建均通过。第一轮因Ninja不在PATH失败，保留日志后仅补齐工具路径，第二轮构建成功；上游源码和Cargo.lock未改。

用户要求继续后，cycle-003复用相同构建并在独立存档副本中完成实机验收：seed424242、1280×800窗口、Vulkan、Ton出生区域，创建V00-Player并进入真实场景；通过游戏原生控制观察到移动与停止，菜单正常退出码0，实际SQLite角色存档完整性核对通过。系统安全弹窗由用户手动处理；此前中止与失败记录均保留。

V01现已通过：新增无第三方依赖的Rust MSVC桥，动态加载V00同一DLL，未修改核心、上游或上游Cargo.lock。38个POD的359项大小/对齐/字段偏移与MSVC探针对齐，另核对原ABI锁；133个导出全部解析，实际调用29个接口，其余104个仅解析。版本/缺符号拒绝、缓冲区保护、输入复制、4类跨线程拒绝、取消/未知结果、busy关闭、多实例引用、Drop排空及100次生命周期/卸载验证通过；两个编译失败用例验证`Core`不能跨线程发送或共享，独立公开API探针通过。

首轮MSVC环境命令引号错误和工具预检问题保留于`runs/veloren/V01/cycle-001/`；第二轮通过，源码复核后第三轮验证最终源码通过。Rust增量缓存硬链接失败后自动复制的本机警告已记录，不改变功能通过结果。完整输出只保留本机，当前报告为`runs/veloren/V01/cycle-003/REPORT.md`。

V02现已通过：Rust适配0.2.0在独立源码overlay中运行固定Veloren实际Client/Server，自有角色8字段授权观察，原生移动/停止/主攻击控制器，独立服务器判定；cycle-005的40移动、40停止、20主攻击全部确认。100次重复投递被抑制，重复效果/确认与跨世界投递0；25类边界、223项检查，1111条服务器原始样本独立复算，以及V01 ABI桥回归通过。该入口无渲染；主攻击确认一次挥击，不声明伤害/击杀，未授予V03恢复、三方向业务或FPS资格。

早期编译类型接入、沙箱TCP10013与视距低于上游下限导致的失败轮次保留；语义锁revision2纠正视距为6，验收门槛不变。原核心、V00上游源码/Cargo.lock和既有产物不变；overlay只新增宿主入口与本地桥依赖，所有外部Cargo包记录相同。报告为`runs/veloren/V02/cycle-005/REPORT.md`。

V03现已按生命周期锁通过：适配0.3.0在真实Client/Server验证暂停/继续、死亡/重生、两个存档世界、断连和控制权交接；正常保存后新进程原生加载角色，Agent动作日志/预算以及SQLite角色、库存、技能、waypoint一致。6个OS强杀点和9类损坏/兼容/世界拒绝通过，未知阻止新执行，半写记录直接拒绝，不盲重发。最终cycle-006独立复算通过；V01桥回归及V02完整100动作/223边界回归通过。

预备格式、原生CharacterId接入、暂停恢复帧同步与SQLite BLOB导出失败均保留；cycle-005先完整通过，cycle-006将辅助模块置于子目录以避免Cargo自动发现额外二进制，并按同一门槛复验。资格仍是Windows无渲染恢复基础；手动所有者为本地控制器，游戏只持久化waypoint，瞬时未知效果无法由新进程查证时保持未知，不授予全局exactly-once、断电或三方向业务资格。报告为`runs/veloren/V03/cycle-006/REPORT.md`。

V04已通过：Rust适配0.4.0、C++策略0.3.2、任务包0.3.0，在固定区域完成48个实际配对进程；候选21/24（导航8、玩家归属任务物品交付7、战斗6），固定策略19/24。24018条服务器样本、680个决策和650次瞄准独立复算，32次原生跳跃效果，重复/跨世界执行0，模型调用0。seed704交付/战斗预检拒绝及seed708战斗预算耗尽仍在分母；原公共物品场景失败保留，资格只覆盖当前玩家归属任务物品配置。V01同源码桥回归、V02的100动作/223边界、V03的6强杀/9拒绝及保存恢复均通过。核心、原上游/锁与外部依赖记录不变；报告仅留本机`runs/veloren/V04/cycle-019/REPORT.md`。

V04历史资格仍为结构化无渲染Gamer；当前Teammate资格以V05锁及任务台账为准。视觉、渲染性能、全开放世界和NPC不在本次通过范围。GitHub写入继续手动触发，执行记录与存档仅留本机。

V06按NPC_V06 revision4通过：四角色连续1800.039秒墙钟、5409事件、7936隔离检查越界0、三次新进程恢复一致；55025服务器样本/503动作独立复算，重复/跨世界执行0，14反例与15恢复拒绝通过，模型0。 资格限Windows固定区域、结构化无渲染、自主保存Character四角色；实际袭击分支另有开发实机验证。最新本机报告`runs/veloren/V06/local-032-evaluation/REPORT.md`，详见[NPC说明](NPC_V06.md)。GitHub写入继续由用户按次手动触发。
