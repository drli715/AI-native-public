# 2048.c 原生游戏接入

使用MIT许可的[mevdschee/2048.c](https://github.com/mevdschee/2048.c)，固定提交 `90343eb209e84fa9687d596f5d5eecfdf7d4df51`，上游版本1.0.3。`upstream/2048.c`、README、LICENSE及下载来源保持原样。`port-provenance.json`给出所有摘要和移植说明。

`2048-windows.c`提供可玩的Windows终端版：以真实控制台模式与Sleep替换Linux termios/usleep；移动、合并、计分、生成方块和结束判断的上游函数逐字节保留。启动`2048.exe`，使用W/A/S/D移动，Q后Y退出，R后Y重开；`2048.exe test`运行上游13项测试。

`rules.inc`是原源码第97～322行的连续片段；原生无渲染宿主和负载消费者调用同一组规则。为配对评测，适配层给各owner提供固定种子的独立PRNG，不依赖线程交错；随机后端的这一差异明确记录，不声称与系统rand逐局完全相同。`game.hpp`中没有游戏规则移植进Agent核心，核心通过已安装SDK访问宿主。

| 能力 | 参数／观察 | 效果 |
|---|---|---|
| `tiles.move` | direction:int0～3，对应上、左、下、右 | 实际滑动／合并后生成2或4，不能移动则明确拒绝 |
| `tiles.restart` | 无参数，当前已结束 | 显式新局并清零局内分数，不能因记忆恢复隐式调用 |
| observe／inspect | score、legal方向掩码、moves、episode、maximum、board | board为16格指数的32位十六进制文本；0为空，1为2，2为4 |

声明方向Gamer，其他方向预检不通过；权限只暴露玩家可见棋盘。NAP1／NAR1协议、NAM1适配manifest使用公共契约。`2048-host.exe --manifest`导出manifest；默认作为独立单棋盘命令进程，供恢复测试。两个owner／16棋盘的SDK负载消费者则在各owner线程直接执行游戏，记录实际棋盘／分数及跨进程记忆确认。命令进程不会从Agent记忆重建或自动重发棋盘动作。

构建及证据入口：`tools/native/prepare_2048.py`（固定源与移植）、`verify_memory_hosts.py`（编译游戏及配对负载）、`audit_2048_game.py`（真实规则与可玩版冒烟）、`verify_game_crash.py`（独立游戏进程保持运行，强杀Agent控制进程）。目录及阈值见N07逐轮记录，选择新证据目录，旧失败不覆盖。

该游戏用于N07实际游戏存储接入，不能据此声称UE／Unity／VR、最优2048策略或N27通用产品发布完成。所有游戏代码／二进制须随附`upstream/LICENSE`及来源；GCC运行库和完整发布许可证审计仍按开发标准执行。


上游目录只保留固定提交的规则、许可证与溯源所需文件；其中README原文字节不改，以保持`provenance.json`摘要可核验。原文中的[西语说明](https://github.com/mevdschee/2048.c/blob/90343eb209e84fa9687d596f5d5eecfdf7d4df51/README_es.md)和[示例截图](https://github.com/mevdschee/2048.c/blob/90343eb209e84fa9687d596f5d5eecfdf7d4df51/screenshot.png)在该固定上游查看，未随本项目收录，均不是构建依赖。
