# Unity Runtime 0.19.0 接口

当前接续入口：[HANDOFF](../HANDOFF.md)与[最终发布说明](NATIVE_AGENT_RELEASE_V1.md)。下列N任务阶段说明保留历史时点；当前范围以标准1.2及最终发布说明为准，历史执行文件不随源码仓库提供。

共享核心固定0.17.0、ABI1.15、133项机器操作；C#公共绑定直接组合根目录bindings/csharp，不新增Unity专用C ABI。接入与构建见[安装文档](../adapters/unity/README.md)，机器能力描述见[适配描述](../adapters/unity/adapter_manifest.json)。

Unity主线程：Connect/Disconnect/Reconnect、MoveTo、Interact、Interrupt、SetPaused、StartLocalMove、QueueInference/ApplyInference。对象生命周期只由Unity控制；旧runtime和世界身份不转移给新场景。后台只持有复制的数字，关闭显式排空；不保留UObject/UnityEngine.Object引用或回调给原生层。

托管组件关闭/域重载与原生DLL卸载有不同所有权：Unity的插件加载器持有DLL至Editor或Player进程结束，用户更新DLL需退出Editor。不得在仍有P/Invoke或后台作业时手工卸载。稳定性和各运行后端的实际资格以`../runs/native-plugin/N19/cycle-001/acceptance.json`（本机历史证据，不入库）为准；没有实际运行证据的配置保持未验证。
