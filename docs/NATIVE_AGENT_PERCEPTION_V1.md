# Native Agent 0.10.0 感知入口（C ABI 1.8）

N10 提供语义帧、图像帧、增量事件及异步感知消费者接口，新增8项操作，总计68项。核心无模型、Python、D3D或外部LLM依赖。真实模型属于N12；本任务不扩展N09旧二进制的实时资格。

## 数据和生命周期

owner线程调用 `na_perception_open(runtime, host, config)` 配置Runtime共享有界入口。多宿主共享容量，数据按Agent/世界隔离。管理员在无租约或读取进行时可close，释放全部保留帧，不修改游戏。

先发布 `NA_SEMANTIC_FRAME`，包含完整 `na_observation`。成功发布经过生命周期校验并更新Agent语义基线。输入缓冲在调用期间不可修改，返回后可立即释放。

图像/事件填写同一 `observation.identity`、`observation.sequence`、`observation.permissions` 和 `base_sequence`；其余输入observation字段不作为真值接受，输出从已验证基线填充。所有帧有独立递增sequence、来源、权限和采样单调时间。基线包含宿主tick、模拟时间、UTC时间和世界代次，图像/事件继承它们。外部进程须把采样时刻转换到核心单调时钟域。

图像支持紧密排列GRAY8/RGB8/RGBA8，stride=宽度×通道数。图像/状态采样偏差最多5ms；最大2048×2048、单图4MiB。核心只接收CPU字节，不保留纹理指针或操作GPU对象。

增量事件最多8个有类型字段。`previous_event_sequence` 必须等于上次已接受事件的帧sequence；完整语义帧将前驱重置为0。缺口返回conflict，应重新获取完整状态。事件不自动合并到游戏真值。

## 异步扩展

消费者在工作线程调用 `na_perception_acquire(runtime, agent, frame, view)` 获得不可变元数据和独立租约。`na_perception_read(runtime, lease, offset, buffer, size, copied)` 复制指定范围。释放frame后已有租约继续有效，新acquire失败。

读取在准入时检查身份、世界、暂停、权限、语义序号和年龄；复制期间不持有生命周期锁。共享数据与读取pin保证并发释放/完成时内容不被释放。读取线性化于准入，已开始的memcpy不会因之后的世界变化中断。

`na_perception_complete(runtime, lease, output, completion)` 再次检查新鲜度；旧语义基线、销毁角色、暂停和过期结果被拒绝。合法租约在成功、错误或过期时均被消费；重复完成返回invalid_handle；空output取消并返回operation_cancelled。completion内的observation是带原权限身份的派生数据，不会自动覆盖宿主观察、提交动作或写入记忆。实体输出只能引用原快照内可见实体或绑定角色。

租约/读取pin令close和Runtime destroy返回busy。先停止消费者、完成或取消租约，再释放帧和关闭。世界切换或断开后仍可取消租约、释放旧帧。

```cpp
#include <native_agent/perception.hpp>
native_agent_c::Perception ingress(runtime);
ingress.open(host, ingress.defaults());
auto frame = ingress.publish(agent, semantic); // semantic来自真实宿主
auto work = ingress.acquire(agent, frame);
ingress.release(frame);
na_perception_output output{}; output.struct_size = sizeof(output);
na_perception_completion receipt{};
auto status = ingress.complete(work.lease, &output, receipt);
// 检查status，再消费派生结果。
ingress.close(host);
```

C++/C#/Python包装调用同一C ABI。直接API为可信嵌入边界；调用方持有Runtime/Agent句柄。机器协议所有原始感知操作要求environment_admin，与na_agent_observe一致。

## 资源和测量

最多32帧、32租约、每Agent4帧、存活图像8MiB。帧、租约及已准入读取共享预算；最后一个读取结束前不回收。满载返回backpressure，不静默覆盖。流元数据受Runtime Agent容量限制；失效角色的流可回收，旧帧需显式release或close。

`NA_ENABLE_VISION=OFF` 时语义/事件仍工作，图像返回unsupported。开启图像不加载模型或链接图形库。持久化可独立关闭。

stats记录发布/拒绝数、帧/租约数、存活/峰值字节、实际发布/读取拷贝字节和耗时、适配侧GPU回读次数/耗时、acquire至complete的总耗时及最大值。总耗时包括排队/读取/处理，不代表纯推理时间。reserved_bytes估计结构、流容量、存活payload和图像字节，不包含分配器开销；OS进程内存另测。GPU时间来自适配器测量。

可选 `adapters/perception/d3d11_readback.hpp` 是Windows宿主侧同步回读示例：单层非MSAA RGBA8纹理→staging→Map，记录CopyResource至Map与行拷贝耗时。同步回读可能等待GPU；引擎可另提供异步回读。核心只接收CPU字节。硬件/WARP测试分别标记，不代表UE/Unity/VR或异步GPU性能资格。

## 同源命令

`native_agent_host --stdio --role admin` 使用当前ABI POD hex；admin授予environment_admin权限。

| 操作 | 参数 |
|---|---|
| na_perception_open | runtime host config_hex |
| na_perception_close | runtime host |
| na_perception_publish | runtime agent frame_hex pixels_hex_or_dash |
| na_perception_acquire | runtime agent frame |
| na_perception_read | runtime lease offset size |
| na_perception_complete | runtime lease output_hex_or_dash |
| na_perception_release | runtime frame |
| na_perception_get_stats | runtime host |

publish专用文本帧上限8,404,992字节，可携带4MiB图像；其余请求保留65,536字节上限。无像素传 `-`；read返回字节数和hex。SDK推荐直接缓冲接口。

## 复验和边界

根目录执行 `D:/msys64/ucrt64/bin/python.exe tools/native/verify_build.py --task N10 --evidence <新目录>`，再执行 `tools/native/verify_bindings.py --evidence <构建证据目录>` 和 `tools/native/verify_perception.py --package <安装目录> --evidence <新目录>`。视觉OFF与存储OFF另建目录测试。

MIT2048独立进程测试把真实棋盘由宿主适配器精确渲染为RGBA，经过入口和确定性像素消费者核对；它不是屏幕截图或模型测试。N12、引擎/VR、N25/N26及N27仍按各自标准验收。
