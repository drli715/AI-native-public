# Veloren V07 视觉接入

本机按VISION_V07 revision26通过。权威状态见TASKS.json与当次本机验收记录；新设备须建立自己的基线并复验。

2026-11-19最终结果：vision0.3.9/qwen3.8-flash/prompt6，原生13项契约和开发40图通过；完整48进程视觉21/24（导航8、交付6、战斗7）、结构化24/24；全新独立200图精确率0.9383、召回率0.95，类别/定位/可见性/不可观察保持未知均1.00。4漏检、5误检、1解析错误及三个任务失败保留分母。联合审计、V01/V02/V03诊断回归通过；原V03正常恢复ServerShutdown失败保留，未声称根因已修复。本机报告为`runs/veloren/V07/local-132-final-joint-audit/REPORT.md`，完整历史仅留本机。用户本次不限额度授权不延续到其他任务或设备，数据/目的地范围不变。

## 范围

Windows x64、固定上游cd75076cf157d47c97bdf21c5bd7012cc4959dfc，Core0.17.0/C ABI1.15保持。本机新原生Bohakan区域、seed424242；原设备Ton资格保持原限定，不转写为本机通过。

按用户本次明确选择，图像解析只验可见对象、可见性和位置；生命/健康保持未知，由授权原生接口提供，不授予图像生命或血量资格。对象精确率≥0.90、召回率≥0.85、独立200组及每臂24例/至少20成功/每族6成功保持。

感知是明确的混合接口：图像独立识别对象和屏幕位置；自体状态以及图像落地后的允许目标信息来自授权客户端。模型输出不写回世界位置、生命、库存、存档，也不确认动作效果。

## 图像与权限

实际Client驱动Voxygen Scene和GPU截图。原始1280×720 RGB PNG、同帧授权状态、相机、几何和摘要留本机。模型输入为固定中心50%像素视区重采样1280×720，不读取目标位置/边界来决定裁剪。

Qwen只收到PNG和固定识别说明。FrameId、UID、种子、相机/边界/状态JSON、判定答案、存档、账号均不发送。key只在本机进程内存、匿名stdin管道及HTTPS认证使用，不进命令行参数、源码、日志或模型文本。外部视觉运行前由使用者明确授权自己的服务；本次授权不延续到其他任务或目的地。

宿主只接受匹配来源且5秒内的结果。过期/跨世界不能提交目标字段；公开任务地点、自体及已授权记忆驱动的移动继续，攻击/拾取/瞄准仍须新鲜图像准入。只有实际中性提案在缺新鲜场景时节流最多1秒，其间继续释放和核心帧处理；等待计入120秒墙钟，即时动作不等待HTTP。离线旧图分析使用独立OfflineProposal，永远live_action_eligible=false并报告would_expire_live。

## 组件

- adapters/veloren/vision：独立Rust库0.3.9/qwen3.8-flash，严格有界输入/响应、明确别名及已观察非身份尺寸/质量元数据规范化；缺失对象、重复/未知字段仍拒绝。固定坐标映射、来源/过期和保守记账；裁剪边界框及授权自体框内的鼠提案保守拒绝，原始预测保留，漏检仍计入召回率。后台只有拥有的数据，没有ECS/核心指针；Rust直接启动GetSystemDirectoryW中的Windows原生curl，stdin传认证头和固定请求，正常Schannel证书/TLS>=1.2、固定HTTPS/IPv4/HTTP1、0重试/重定向。父进程独立限制16KiB响应及15秒自有进程句柄期限。游戏不依赖Python；Python只用于构建、评测及故障夹具。系统curl版本与摘要进入构建收据，逐例验证。
- adapters/veloren/game/visual：前端初始化/插值导出、真实渲染与GPU采集；物品边界读取实际缓存网格/骨骼矩阵，而非零高度碰撞体。原上游目录不改。
- sdk/veloren/gamer_visual.cpp：独立V07应用策略0.3.6，冻结V04源码不改。命中后丢失视线继续搜索；原生死亡回执才允许返回。取物附近未识别时围绕公开目标作1.5单位有界观察，相机俯角1.0并跟随已授权观察的位置记忆；两臂同一二进制/ABI3/预算。
- native_life.rs：在目标实际获得观察准入后登记生命订阅，按世界和角色隔离、最多8目标，只从原生Health.is_dead跃迁保留死亡回执，不读取判定器队列或隐藏位置。未观察/缺回执/实体删除本身保持未知；V07应用生命位不传入冻结V04/Core观察接口，也不开放目标动作权限。
- tools/veloren：构建、原生世界副本、批测、效果/C++重放、字段统计和持久预算台账。

## 构建与运行

按CONTINUE_DEVELOPMENT.md准备固定源码、资源、MSVC/Rust和本机核心收据。每次使用新证据目录，先写任务、重点、目标、验收标准。

~~~powershell
./tools/veloren/build_visual.ps1 -Evidence '<new-build>' -PythonExe '<real-python.exe>' -SourceBaseline '<your-passed-source-baseline>'
./tools/veloren/verify_visual_contract.ps1 -Evidence '<new-contract>' -PythonExe '<real-python.exe>'
./tools/veloren/build_visual_host.ps1 -Evidence '<new-host>' -PythonExe '<real-python.exe>' -BaselineEvidence '<passed-core-baseline>'
~~~

覆盖层assets Junction指向同一已核验真实资源，不使用空资源或替代外部包。准备模式使用原生地图、公开起始地点、Character创建和正常保存；VV_PREPARE_WORLD/VV_START_SITE不是坐标编辑入口。

将当前VISION_V07.lock.json和原gamer-v04.json复制为新证据目录acceptance-lock.json/taskpack.json，记录产物摘要。凭据只在本机环境变量或未跟踪.env。

~~~powershell
python tools/veloren/run_v07.py --exe '<v07.exe>' --dll '<core.dll>' --policy '<policy.dll>' --evidence '<new-cycle>' --baseline '<closed-world>' --build-receipt '<successful-host>/host-artifacts.json' --development
python tools/veloren/check_v07_results.py --evidence '<same-cycle>' --policy '<same-policy>'
~~~

开发只用9001；正式移除--development，计划必须三族×8布局×两臂共48进程。--local-capture只允许开发，强制结构化臂/模型0，不能冒充视觉配对。

必须等构建退出0并生成摘要收据再启动。每个视觉进程启动前预留16请求。默认累计上限1024次/25元；只有任务/目的地绑定、摘要核验通过的明确本机授权才可解除，本次授权不延续到新设备或其他任务。每分配最多1024次、每例16次及每次保守预留仍保留。正常退出且唯一final_budget证明未发送的剩余额度才能释放。已发送失败和状态不明额度保留，不能退款或重用同一分配标识。

字段清单按原生元数据/视区和唯一PNG摘要先选，再请求模型；未知/漏检/错误/未执行保留在相应分母，不用JSON格式一致替代识别/业务一致。

正式字段只选模型零调用的结构化参考臂，并按摘要排除历史视觉臂和已分配模型输入。直接复制实机`visual/inputs`的Triangle预处理PNG字节，不重编码；实际输入摘要用于去重。可合并同输入/相机/核心/地图的额外零模型参考采集，不能代替完整48任务结果。导航只使用原本允许的自体/公开目标，不授予纯图像导航资格。对象任务每次提交间隔至少2秒，图像目标准入仍限5秒。

离线参考要求物理框在裁剪内至少80%且最近深度25点中至少20点可见，才记为已知；零裁剪重叠或零深度可见点才记为不可观察。跨裁剪边界但非零重叠为歧义，先于推理排除，不能因物理框含空白而误标完整可见网格。此revision26参考修正不改运行时或数值门槛；117/125原失败保留，131使用全新独立输入验证。

额度不足时，`prepare_visual_dataset.py --plan-only`只准备像素与清单，分配请求/费用均0，解析CLI拒绝执行。只能在获得足额明确授权且成功预算预留后用`activate_visual_dataset.py`认领到新的执行清单。本次无限授权只绑定本机V07授权文件和台账摘要，不重置历史次数/失败/费用，不延续到其他任务。

## 验收边界

本机已完成独立200组字段结果、误检/漏检/未知/定位/时延/过期/费用，完整每臂24例和原生效果独立判定，逐决策/瞄准C++重放、零重复/跨世界，以及受影响V01/V02/V03诊断回归。任务与字段采用相同冻结运行时；额外零模型参考采集不计入任务成功数。新的设备或运行时变更须重新完成相应验证。

旧模型漏检、格式、时钟、返回失败原样保留，新范围不追改旧报告。V07不授予全开放世界、VR、渲染FPS、8小时可靠性或全部NPC业务资格；V08～V10另验。GitHub写入仍须用户当次明确授权。
