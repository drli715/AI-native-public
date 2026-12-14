# Native Agent Unity Runtime 0.19.0

目标：Windows x64，Unity 2022.3.62f1c1 中国 LTS 发行。复用精确 Native Agent 0.17.0 / C ABI1.15 / 133操作；Unity核心不要求Python或外部模型。Mono和IL2CPP的资格以本轮验收报告为准，尚未运行的配置不能视为支持。

## 组装与安装

在仓库根目录执行 `python -B tools/native/verify_unity.py stage`。该命令把 `Package/`、根目录 `bindings/csharp/*.cs` 和N17精确DLL组合为 `build/n19/Project/Packages/com.nativeagent.runtime`，不手工复制或修改一份绑定源码。DLL仅对Windows x64 Editor/Standalone启用。UPM源包中的CSharp和DLL由组装工具生成；不要直接安装未组装的Package目录。

使用 `build/n19/Project` 打开示例。Editor菜单/命令入口 `NativeAgentSample.Editor.BuildEntry.Prepare` 会生成First/Second两个场景；First包含实际验收驱动，Second用于真实场景卸载。`BuildMono` 与 `BuildIL2CPP` 分别创建独立Windows游戏。IL2CPP需要匹配Windows Build Support、MSVC及Windows SDK；保留link.xml以避免裁剪公共绑定。

请准备 Unity 2022.3.62f1。可以通过 `verify_unity.py --editor <Unity.exe>`选择实际安装路径。运行命令：

```text
python -B tools/native/verify_unity.py prepare --attempt <新编号>
python -B tools/native/verify_unity.py editor --attempt <新编号>
python -B tools/native/verify_unity.py build-mono --attempt <新编号>
python -B tools/native/verify_unity.py mono --attempt <新编号>
python -B tools/native/verify_unity.py build-il2cpp --attempt <新编号>
python -B tools/native/verify_unity.py il2cpp --attempt <新编号>
```

## 接入现有角色

给现有GameObject添加`NativeAgentActor`，手动或通过AutoConnect连接。连接只登记现有对象，不重新创建世界、不更改Transform。宿主坐标为Unity左手XYZ米；Actor移动采用游戏自己的Transform，每帧主线程更新，不声明导航/碰撞功能。具体游戏可在独立适配包内扩展其宿主执行方式。

`MoveTo`提交真实移动；`Interact`调用指定MonoBehaviour实现的`INativeAgentInteractable`，由游戏返回成功/失败。游戏确认动作结果；Native Agent持有数值身份、观察、动作和策略状态。`StartLocalMove`使用共享核心的行为树解释器，无LLM即可执行。`Interrupt`先停止实际效果再确认取消；`SetPaused`和Time.timeScale=0都会停止新动作。Reconnect释放旧句柄，以新世界/实例代次重新连接，保留游戏现状。

所有Actor API由创建该对象的Unity主线程调用。后台`BoundedInference`只执行有界CPU线性数值推理，输入与输出都是值拷贝，不保留Unity对象、托管回调或原生指针。示例权重为`2*x-y+0.5*z+1`；它只演示后台数值推理/生命周期，不授予VLM或大型模型资格。输出须核对Epoch、Entity、观察序号和120次观察的有效窗口；返回不会直接执行游戏动作。队列总在途上限8，满载明确返回false。

## 生命周期与卸载

OnDisable、OnDestroy、OnApplicationQuit、场景卸载和Editor域重载均清理runtime。Editor钩子在AssemblyReloadEvents和ExitingPlayMode调用CloseAll。关闭先终止并Join后台工作，再停止/确认动作和释放Agent、Session、Host、Runtime；失败不伪报排空。C#绑定固定缓冲区不跨调用保留地址，无反向P/Invoke、委托指针或native到托管回调。

Unity管理通过DllImport加载的模块，原生DLL在Editor存活期间保持加载。更新DLL需退出Editor；不提供在尚有调用时手工FreeLibrary的接口。受测边界是托管插件/域关闭及进程退出后Unity卸载DLL；原生LoadLibrary/FreeLibrary边界另由精确DLL回归验证。不要把禁用组件解释成已从进程卸载DLL。

本轮为功能验收，不声明N25实时/VR、N26八小时稳定性、N27发布或任意游戏业务效果。实际状态及失败记录见 `runs/native-plugin/N19/cycle-001/RESULT.md`。
