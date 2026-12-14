# UE Runtime 接口与验收入口

当前接续入口：[HANDOFF](../HANDOFF.md)与[最终发布说明](NATIVE_AGENT_RELEASE_V1.md)。下列N任务阶段说明保留历史时点；当前范围以标准1.2及最终发布说明为准，历史执行文件不随源码仓库提供。

活动源码与完整接入说明：[adapters/unreal/README.md](../adapters/unreal/README.md)。机器能力说明：[adapter_manifest.json](../adapters/unreal/adapter_manifest.json)。

插件版本0.18.0，复用原样N17核心0.17.0 / C ABI1.15 / 133操作；并未创建新的核心ABI。`NativeAgentRuntime`是Runtime模块，Actor组件及UE行为树任务通过共享核心的C函数表调用生命周期、动作、策略、语义观察与调试接口。`NativeAgentSampleEditor`仅包含C++地图生成和PIE自动化，不参与打包游戏运行。

N18验收条件在实现前冻结于`../runs/native-plugin/N18/cycle-001/ITERATION.md`（本机历史证据，不入库），实际结果见`../runs/native-plugin/N18/cycle-001/RESULT.md`（本机历史证据，不入库）。Windows x64 / UE5.8.3为本轮目标；其他引擎版本、渲染质量、导航、动画、VR、业务效果及N25/N26/N27不由本轮推定。重连使用排空旧执行后的新身份，不自动重发旧动作或恢复游戏世界。
