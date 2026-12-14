# C ABI1.10 / Native Agent0.12.0 development package

N12按用户授权改为MiMo/Qwen双API后端，新增7项异步模型操作，当前82项公开操作。C++/C#/Python均有Models包装，详见[模型接口](../docs/NATIVE_AGENT_MODEL_V1.md)。旧75项操作、错误码和POD保持兼容。NA_ENABLE_MODELS=OFF时保留符号并返回unsupported，移除WinHTTP依赖。所有模型任务必须确认终态、释放并关闭上下文后再卸载DLL；Runtime销毁不代替模型关闭。N08/N09性能资格只绑定原DLL；历史失败和旧锁保留，N27尚未完成。

实测平台：Windows 10 x64；同一 GCC 16.1.0 DLL 被 GCC C／C++、MSVC 14.44 消费端、.NET Framework C#（编译器 4.8.9232.0）及 CPython 3.14.6 调用。其他平台、Unity Mono／IL2CPP 尚未验证。

`native/include/native_agent/c_api.h` 是兼容边界；默认 8 字节对齐、cdecl、定宽字段。配置和输出结构先设置 struct_size；输入字符串、数组、结构和输出缓冲区由调用方拥有并在调用期间保持有效。NULL／尺寸错误返回错误码；伪造地址、不可访问内存和超出实际分配的 struct_size 属于调用方错误，不能由原生库安全探测。

模型submit只同步完成有界复制，HTTPS异步执行；其他API同步返回，异常在DLL内捕获。缓冲区查询传NULL／0，返回buffer_too_small=10并给出包含NUL的required长度；短缓冲区不会越界。状态和协议说明见`docs/NATIVE_AGENT_PROTOCOL_V1.md`。动作校验只是校验，不执行游戏效果。

Runtime 注册表上限 64，每个 Runtime 槽位上限 65,536。句柄只在本次 DLL 加载周期内有效，不复用已释放身份，销毁后失效。0.8.6 的注册表锁负责准入、endpoint发布与退役；每 Runtime 独立元数据锁串行化短元数据操作，纯调度调用在注册表锁内固定endpoint和在途计数，不再获取元数据锁。pin退出原子释放。有在途记忆、调度pin、等待或运行／派发租约时，销毁返回busy；成功退役后，已准入但尚在等待元数据锁的旧调用会重新核对身份并返回invalid_handle，Entry在旧pin释放后才能复用。功能与生命周期回归不构成性能达标证据。

异步工作通过调度提交／领取／完成协议执行，不在原生 ABI 内保留用户回调。适配 SDK 的同步交换函数由调用方拥有，只在本次调用执行；QUERY／CANCEL 按 manifest 可用性形成协议请求，低层交换本身不提供逻辑去重；使用Actions接口获得动作账本语义。取消请求不表示宿主已停止。卸载前停止并 join 工作线程、结束租约、释放所有 Runtime 和调用，再卸载 DLL。不得把旧 DLL 加载周期的句柄传给重新加载的库。

源码 C++ 包装：`bindings/cpp/native_agent.hpp`；安装后：`include/native_agent/native_agent.hpp`。RAII 自动销毁，支持移动；结构校验可以直接使用 C API。内部 runtime.hpp 的 C++ 对象不跨不同编译器使用。

Python 工具绑定放在安装包 `share/NativeAgent/python`；将该目录加入 sys.path，以显式绝对路径创建 NativeLibrary，使用 with 确保释放：

```python
from native_agent import NativeLibrary, Runtime
library = NativeLibrary(r"D:\package\bin\libnative_agent.dll")
with Runtime(library, capacity=8) as runtime:
    slot = runtime.reserve()
    assert runtime.active(slot)
    runtime.release(slot)
```

C# 源码在 `share/NativeAgent/csharp/NativeAgent.cs`、`Adapter.cs`、`Lifecycle.cs`，编译时一起纳入并启用 unsafe 和 x64；DLL 放在应用受控加载目录。fixed 缓冲区按 ABI 布局保存 POD，没有将托管引用跨边界存储。用 using／Dispose 确保及时释放；Runtime 包装有锁及最终释放兜底。高级参数槽位为固定字节区，按 Parameter／ParameterSpec 布局填充；这些结构的大小和偏移在实测中逐项核对。

适配包装为 C++ `adapter.hpp`、C# `Adapter.cs` 和 Python `native_agent.adapter`，调用同一四项原生 API：preflight、add_mapping、prepare、complete。完整流程、NAM1 文件、NAP1/NAR1 消息及失效连接规则见 `adapters/README.md`。调用方传入当前授权宿主快照，结果不确定时必须核对，不自动重发。

生命周期包装为 C++ `lifecycle.hpp`、C# `Lifecycle.cs`、Python `native_agent.lifecycle`。Python／C# 保留其 Runtime 对象，C++ 包装借用 Runtime；它必须活到所有宿主交换结束。同步交换在元数据锁之外执行，SDK 保存正确 lease ID 并在异常时结束令牌，不在 DLL 保留回调。活动令牌期间销毁返回 busy=17；调用方应完成／结束令牌再关闭 Runtime。详细事件、可见实体代次、主线程和失效规则见 `docs/NATIVE_AGENT_LIFECYCLE_V1.md`。

当前候选ABI锁为 `native/abi/c-abi-v1.4.1.json`，随安装保存，`current.json` 为活动版本指针。旧1.0／1.1／1.2／1.3／1.4锁不改写，原39符号、布局和错误码0～22保留；1.4新增11个调度操作及错误码23，兼容修订1.4.1增加显式通知等待修饰，普通非阻塞调用保持。旧minor=0／1／2／3 Runtime配置继续接受。版本查询返回可用minor=4；消费者按major和最低所需minor检查。句柄是opaque uint64，不能假定整数值或把资源槽位当成游戏Agent。

记忆用法见 `docs/NATIVE_AGENT_MEMORY_V1.md`。C++ memory.hpp、C# Memory.cs、Python Memory包装同一C ABI；参数在调用期间有效。Runtime destroy遇在途记忆调用返回busy，I/O在注册锁之外执行。存储格式2按方向与完整权限级别隔离；格式1明确拒绝，未提供隐式迁移。NA_ENABLE_PERSISTENCE=OFF保留8符号并返回unsupported。

调度用法见 `docs/NATIVE_AGENT_SCHEDULER_V1.md`。编译C#时同时纳入Scheduler.cs。C++ scheduler.hpp提供原生WorkerPool，使用相同claim/check/complete协议，不在C ABI保留回调。先open再启动池，stop只请求合作停止，join在所有宿主／registry锁之外调用；工作租约未结束时close／destroy返回busy。只有实际host owner能take计划，游戏动作仍由游戏确认。公共接口候选不表示N08真实游戏／长期性能或N27发布验收已经通过。
