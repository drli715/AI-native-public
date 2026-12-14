# 跨游戏命令接入与 N20 兼容报告

日期：2026-10-29（Asia/Shanghai）。新增命令适配包 **0.20.0**，共享核心 **0.17.0 / ABI1.15 / 133操作**。核心DLL SHA256：`6cf6f9cc1972d9f63a928670b5ef882250a46255c04a6dbbc08423597dd8f0aa`。N20只验证接入独立性和功能一致性；完整发布仍由N27验收。

## 接入步骤

1. 冻结核心SDK、DLL、ABI锁和既有报告；记录摘要。新游戏只新增适配包、任务配置和策略扩展。修改核心时须发布新核心版本、重新冻结并重跑受影响宿主；不能沿用本轮资格。
2. 发现游戏Build、活实例、世界代次、当前角色和真实可用能力。保留当前世界，不能在连接时清空或重建游戏。
3. 定义观察映射、能力及参数schema、坐标单位、线程、授权、前置条件、完成条件、查询/取消和容量限制。只有输入命令而没有观察或结果核对的环境不能通过。
4. 从`adapters/template/adapter_manifest.json`编写配置；命令宿主例子为`adapters/command-2048/adapter_manifest.json`。使用`compile_adapter.py --directions 2`生成NAM1，或直接通过C ABI构造manifest。按实际方向预检；需要四方向时用15，缺少能力必须列为缺口。
5. 使用公共生命周期接口建立host/session/agent并绑定现有对象；在宿主owner线程提交当前观察。对消息适配则维护可信的ValidationContext快照，按照prepare→宿主传输→complete运行。主线程不得使用无界阻塞管道。
6. 以当前观察及身份下发有类型动作。持续订阅/查询accepted、running及宿主确认终态；取消请求不等于停止。结果丢失先QUERY核对；不支持查询时保留outcome_unknown，按任务规则停止，不盲目重发。
7. 暂停、销毁、切世界或断线时停止并排空旧工作。重连先检查新身份；不能向新世界投递旧动作。导出任务轨迹和实际游戏结果，重跑固定一致性样本。

## 已运行的宿主矩阵

|项目|UE空间示例|Unity空间示例|独立命令2048|
|---|---|---|---|
|版本/运行形态|UE5.8.3 CL58210709，0.18.0插件，Cook/Pak Win64 Game|Unity2022.3.62f1c1，0.19.0包，Mono及IL2CPP WindowsPlayer|新增0.20.0适配；MIT2048上游90343eb；独立C++进程|
|玩法|随tick连续移动、交互、UE行为树|随帧连续移动、交互、本地行为树|回合棋盘滑动、合并、计分、生成方块|
|实际命令入口|公共组件MoveToLocation/Interact/Interrupt/Reconnect，经共享C ABI动作与适配契约|公共NativeAgentActor.MoveTo/Interact/Interrupt/Reconnect，经同源C#绑定/C ABI|原生command-client；NAP1/NAR1；CLI/SDK prepare/complete|
|观察/单位|Actor真实位置，UE厘米↔核心米|Transform真实位置，米|玩家棋盘/分数/合法方向/移动数；非空间|
|效果与终态|真实Actor transform/接口交互；host确认移动和取消|真实Transform/INativeAgentInteractable；host确认|真实上游规则改变棋盘；回执去重、查询、取消|
|权限/方向|player/Gamer|player/Gamer|player/Gamer；其他方向给出缺口|
|独立安装新鲜证据|N20 ue-001：40断言、runtime0|N20 unity-mono-001、unity-il2cpp-001：各42断言、runtime/worker0|3种子96步与原游戏逐步一致；原生32步及交付清洁安装32步|
|外部远程命令传输|未提供；命令通过游戏嵌入API|未提供；命令通过游戏嵌入API|可信本机stdio持续管道；无网络认证|
|未验证/未实现|渲染、导航/寻路、VR、远程传输、自动跨进程世界恢复|渲染、导航/碰撞运动、VR、远程传输、跨进程游戏恢复|GUI、多人/团队、环境管理/重置、跨进程棋盘存档、实时/VR|

三个宿主复用相同冻结核心，新增命令适配只使用已安装SDK，不编译或修改核心源文件。引擎插件在N17核心冻结后分别由N18/N19接入，本轮按原包摘要重新安装运行；未为N20重建引擎或修改既有插件。所有验证为Windows x64功能验证，UE NullRHI、Unity -nographics。空间场景具有连续tick行为；N25的60Hz时限及30分钟性能资格尚未授予。

## 本轮结果与复现

实施前条件在`runs/native-plugin/N20/cycle-001/acceptance-frozen.json`，报告在同目录`RESULT.md`和`acceptance.json`。新适配教程为`adapters/command-2048/README.md`。工具入口：

```powershell
# 每次复验必须更换attempt；此前已清理的build需先恢复或重新build。
python -B tools/native/verify_n20.py build --attempt recheck-001
python -B tools/native/verify_crossgame_commands.py --attempt recheck-001
python -B tools/native/verify_n20.py native-client --attempt recheck-001
python -B tools/native/verify_n20.py ue --attempt recheck-001
python -B tools/native/verify_n20.py unity-mono --attempt recheck-001
python -B tools/native/verify_n20.py unity-il2cpp --attempt recheck-001
python -B tools/native/verify_n20.py core-regression --attempt recheck-001
```

`python`请替换成本机有效解释器；它只运行开发评测。游戏交付运行无需Python或外部模型。31组精确DLL回归通过；三固定种子1/7/23各32步，CLI/ABI包及核对响应完全一致。命令验收覆盖重复、参数冲突、丢失回复、非幂等未知、取消、控制器会话重连、游戏重启、错误版本/类型/权限/世界/期限和损坏/超长协议。未执行的业务方向、性能/VR和长时工作仍由N21～N27分别验收。

交付包、版本/依赖摘要、原始协议和构建产物均由N20交付索引定位。未重复复制N18/N19的大型引擎游戏包；依赖指向保留的原始ZIP。独立源码Git引用标记为文件系统导入快照，不代表原始开发提交。旧失败与旧锁保持。
