# Minecraft 单人动作与通关接口

使用 Java 17、Minecraft 1.20.1、Fabric Loader 0.15.11、Fabric API 0.92.2+1.20.1。默认安装即可读取通关观察。启用 JVM 参数 `-Dnative.observation.control=true` 后，可以在本机单人生存世界向当前玩家提交原版输入。接口使用游戏目录中的文件，不监听网络端口。

## 从外部进程操作

进入世界后，从 `native-agent/observations/<session>.jsonl` 文件名获取本次会话 ID。以下命令从 Mod 模块根目录执行，把路径和 UUID 换成当前实例的值。

```powershell
$game = 'D:\Minecraft\MyInstance'
$session = '当前会话的 UUID'
python tools/control.py "$game" $session context
python tools/control.py "$game" $session send progress
python tools/control.py "$game" $session send select --args '{"slot":1}' --expect '{"kind":"selected","slot":1}'
python tools/control.py "$game" $session send move --args '{"keys":["forward"],"ticks":12}' --expect '{"kind":"moved","distance":0.3}'
python tools/control.py "$game" $session receipt 2
```

程序可直接导入 `tools/control.py` 的 `Client(game_dir, session)`。从 `context()` 取得 `binding`、`target_ref`、`screen_ref` 和槽位快照，调用 `submit(op, args, binding=..., expect=..., timeout=...)` 获得序号，再用 `receipt(seq)` 查询。命令行会自动补入当前的目标或界面引用；外部决策程序应传入作出决定时所见的引用。用 `cancel(seq)` 请求提前结束，包括释放正在按下的移动或使用键。

| op | args 与动作 |
|---|---|
| `look` | `yaw` 为 −180 至 180 度，`pitch` 为 −90 至 90 度。使用绝对朝向。 |
| `move` | `keys` 是 `forward/back/left/right/jump/sneak/sprint` 的组合，`ticks` 为 1–200。 |
| `select` | `slot` 为 0–8 的快捷栏索引。 |
| `mine` | `target_ref,ticks`。按住攻击键挖当前准星方块，达到时长、目标变化或取消时释放。 |
| `attack` | `target_ref`。攻击当前准星命中的实体或龙部位。 |
| `interact` | `target_ref`。触发一次原版右键，可放置方块、开容器、填门框或投掷物品。 |
| `use` | `target_ref,ticks`。触发原版右键，食物、盾牌和弓等连续使用动作按指定时长持有并释放。 |
| `inventory`、`close_screen`、`respawn` | 空对象。分别打开背包、关闭槽位界面或结算字幕、在死亡后请求重生。 |
| `click` | `screen_ref,sync_id,slot,button,mode`。使用界面记录的 `slot` 编号。模式支持 `pickup/quick_move/swap/throw`；左右键为 0/1，交换目标为快捷栏 0–8 或副手 40。界面记录还提供 `cursor` 中的物品。 |
| `progress` | 空对象。在服务器线程读取当前玩家和存档的通关事实，回执状态为 `observed`。 |

## 回执与恢复

每次进入世界使用新的 `native-agent/control/<session>/`。后台线程发布 `ready.json` 后，按从 1 开始的连续序号消费 `<seq>.request.json`，原子发布 `<seq>.receipt.json`。正常关闭生成 `closed.json`。一次处理一个请求，已用序号不会再次执行。客户端先写完整临时文件，再用不可覆盖的硬链接发布，支持 NTFS 等具备硬链接的本机文件系统。

```json
{"v":1,"session":"当前会话 UUID","seq":1,"binding":1,"expires_ms":1890000000000,"op":"select","args":{"slot":1},"expect":{"kind":"selected","slot":1}}
```

`expires_ms` 使用调用时的 Unix 毫秒时间加有效期，最长 30 秒。上例中的时间仅示意字段格式。重生、换维度或客户端观察缺口会重建绑定；重读客户端 `baseline.data.binding` 后提交新动作。旧绑定、旧准星、旧界面、过期请求及不适用的动作有明确原因码。取消文件为 `<seq>.cancel`，在已完成的动作之后提交取消不会撤销结果。

| 回执状态 | 含义 |
|---|---|
| `applied` | 客户端已调用原版输入；有时长的输入已结束。可以继续检查游戏效果。 |
| `confirmed` | 外部程序声明的条件在内置服务器上得到验证。回执附带 `evidence.before/after`，包含服务器 tick、维度和实测值。 |
| `rejected` | 此请求未获执行，例如旧绑定、无效目标、槽位越界或取消早于执行。 |
| `unconfirmed` | 输入已派发，但在确认前超时、取消、失去绑定或会话关闭。 |
| `observed`、`unknown` | 前者返回查询快照，后者表示处理异常，无法确定效果。 |

`expect` 可省略。支持的条件如下。

| kind | 字段与服务器判据 |
|---|---|
| `inventory_delta` | 注册物品 `item` 和非零有符号 `delta`。背包总量相对基线至少增加或减少指定数量。 |
| `block_change` | `at` 为 `hit` 或 `adjacent`。持续读取命中坐标或命中面相邻坐标，在近距离且区块已加载时比较方块注册 ID。 |
| `target_damage` | 当前准星所指生物的生命下降。龙部位使用所属龙的生命；无法再次读取目标时不推断死亡。 |
| `moved` | 玩家与基线位置的距离达到 `distance`，单位为方块。 |
| `selected` | 服务器玩家的选中快捷栏等于 `slot`。 |

服务器条件证明状态或变化已经出现；同一时间的人工操作或世界事件也可能促成变化。调用进程重启后，按原会话和序号读取既有回执。游戏崩溃或磁盘故障可能使已执行动作缺少回执，此时结果未知。不要将旧请求自动转投新会话。

## 独立通关判定

服务器的 `progress` 事件在基线和事实变化时写入观察流。玩家已取得 `minecraft:end/kill_dragon` 进度，并且此存档的原生龙战管理器确认曾击败龙时，`victory` 为真。`credits_returned_this_session` 还要求在本会话看到末地字幕、内置服务器完成存活玩家从末地返回主世界的原生重生流程，并读到主世界玩家。旧存档进入时会如实报告已有胜利。

```powershell
python tools/check_victory.py "$game/native-agent/observations/$session.jsonl" --require-new-victory --require-return
```

判定器只读取完整观察行，核对会话、来源序号和缺口。输出是否通关、首次观察到本会话胜利变化的服务器 tick，以及首次确认返回的 tick。缺少权威字段的旧版记录返回 `unknown`。只有满足要求时退出码才为 0。
