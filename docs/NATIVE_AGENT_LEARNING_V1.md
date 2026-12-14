# N14 记忆与模型更新（0.14.0 / C ABI1.12）

公共定义：`native_agent/learning.h`。应用侧扩展：`native_agent/trainer.hpp`。新增15项C ABI操作。`native_agent_host --stdio --role admin`的`operations`枚举机器参数；C++、C#、Python调用同一DLL。

## 记忆提案

应用先完成N13 `na_planner_review`，映射key、value、expected_version、provider、world、observation，赋予唯一proposal_id和来源revision，再用应用固定的rule调用`na_memory_review_proposal`。来源和revision是应用侧声明，不是模型签名；不得从模型接受权限或范围规则。HOST来源支持非LLM更新。source_mask的MiMo/Qwen/HOST位分别为1/2/4。

提交在宿主owner线程、未暂停、当前世界及观察下执行。只修改Actor的有界数值学习记忆，不修改游戏权威状态或动作权限。每键一个独立事务，不提供跨键原子性。每Actor/key最多8个提案；满后明确拒绝，不淘汰去重历史。值、来源、完整提案、前值及拒绝/撤销状态在一个N07 critical记录中提交；成功意味着持久水位确认。expected_version是整个账本版本，拒绝也增加版本，但不改变有效值。同ID同内容重复返回duplicate，同ID不同内容返回conflict；重试仍需通过当前来源/世界/观察复核。

`na_memory_revoke_proposal`按expected_version撤销当前有效提案，恢复前值或缺省。较新有效提案存在时不能撤销旧项；先撤销最新项后可继续撤销前项。拒绝不可撤销；重复撤销使用第一次撤销的expected_version。版本始终递增。`na_memory_get_review`返回当前值、账本版本和最后入账提案状态（可能为拒绝，不等于有效值来源）。完整来源账本随N07日志/检查点保存，普通memory_put禁止写内部`n14.*`键。迟到/IO错误沿用N07状态，先核对，不能假设未入账。

## 训练与包

`na_trainer_train`是同步纯计算，无网络、文件、运行时锁和回调。应用在后台线程或独立进程调用；DLL卸载前停止并join所有调用线程、释放租约及关闭上下文。最多64样本、8特征、10000epoch；learning_rate在(0,1]，L2在[0,1]。默认原生CPU线性SGD真实更新权重和bias，并记录训练数据身份、parent、Trainer来源及步数。即时策略不等待训练。

`Trainer`是应用侧C++扩展接口，不把虚函数对象跨C ABI；替换实现返回同格式数值包，注册器独立评测。不支持任意代码加载或任意大型VLM训练。`NA_ENABLE_TRAINING=OFF`可单独裁去默认Trainer而保留包管理。

模型包128字节：format_version=1，little-endian IEEE754 binary64，未用权重为0。bootstrap要求parent/trainer/steps为0；更新包要求三者非0。`na_weights_seal`校验结构和数值后计算FNV1a64：checksum字段清零，对全部128字节处理，offset=14695981039346656037、prime=1099511628211、uint64溢出。此校验和用于损坏检测，不认证作者；交付清单另保存SHA256。LLM文本不能导入为权重。

`na_weights_open`复制冻结评测集、max_mse、min_improvement。训练和评测数据身份须不同，实际划分由应用保证，不同ID本身不能证明无数据泄漏。`na_weights_register`重新计算评测MSE；相对当前激活parent改善须达到min_improvement，且满足max_mse；bootstrap只检查max_mse。不接受调用方“已通过”指标。失败返回permission_denied和实际报告，不注册、不激活。每上下文最多16版本/32租约，全局8上下文；耗尽后释放租约并关闭、新建上下文。

注册不改变活动版本。activate/rollback要求generation精确匹配，每次实际变化递增。rollback交换当前和前一版本。acquire在应用安全边界获取不可变包租约；predict始终使用该版本，新租约使用新版本。切换不原地修改进行中推理。release释放租约，close在仍有租约时返回busy。get_package可导出包。激活选择是会话内状态，跨进程激活恢复及崩溃边界属于N16。

## 运行与裁剪

运行安装包`bin/native_agent_learning_demo.exe`，工作目录保存初始/新权重、训练/评测集、请求和配置；stdout含前后MSE和回滚结果。目标是两特征线性函数，不是游戏业务分数。示例源码安装在`share/NativeAgent/examples/learning`，使用`find_package(NativeAgent)`和`NativeAgent::core`。

`NA_ENABLE_LEARNING=OFF`移除提案和本地权重实现，`NA_ENABLE_PERSISTENCE=OFF`使提案unsupported；符号保留。本地模型无需远程API、WinHTTP、Python或视觉。训练命令应使用单独连接/后台进程，避免同步计算占用游戏owner线程。

N14仅取得受控小模型及数值记忆资格，不增加本地VLM/GPU、UE/Unity/VR、N25/N26/N27资格。
