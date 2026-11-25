# JOYTOOL 音频页功能规格与验收基线

> 基线日期：2026-11-24；Git 提交：`7b051179b2c7a51b3bf54adbe9060966429966f2`。审计时两个 Python 参照文件均无未提交差异。
>
> 本文只描述现行 Python 实现及为确认协议语义所读的现行固件，不复用旧 Rust，也不把 README 中已过时的协议描述当作事实源。
>
> 文中行号均绑定上述版本。`audio_record_controller.py` 指 `tools/joytool/audio_record_controller.py`，`serial_page.py` 指 `tools/joytool/serial_page.py`；固件文件在首次出现处给出完整路径。

## 1. 范围、事实源与关键结论

### 1.1 覆盖范围

本文覆盖：

- 音频页的页面结构、全部输入控件、状态字段、初始文案和回包显示；
- 音量、MIC/AEC 增益、唤醒/命令词灵敏度、音量曲线的 AT 下发；
- 局域网录音的进入、重复进入、开始、停止、退出和程序关闭；
- `0x0FEE`/`0x8FEE`、WebSocket JSON RPC、二进制 PCM、WAV 写入、指标和完整性；
- 播放 WAV 的校验、16 kHz 转换、临时 HTTP 服务、循环播放和停止；
- 串口/WebSocket 断开、线程、队列、锁、背压、超时和资源清理。

产测页的 `0x0F06` 音频回环不属于本页录音流程，不在本文展开；不得把它与 `0x0FEE` 声学测试服务混为一谈。`serial_page.py:235-241,5169-5181`

### 1.2 事实源

| 文件 | 用途 |
|---|---|
| `tools/joytool/audio_record_controller.py` | 录音、RPC、PCM、WAV、HTTP 和清理的唯一控制器实现 |
| `tools/joytool/serial_page.py` | 音频页控件、串口接线、AT 分发、UI 事件消费 |
| `tools/joytool/commands.json` | AT 监视日志的解码类型与两条预置 `0x0FEE` 帧 |
| `components/service/svc_at_uart/src/at_factory.c` | `0x0FEE` 的固定热点、关闭后重启语义 |
| `components/service/svc_at_uart/include/at_cmd_ids.h` | `0x0FEE`/`0x8FEE` 命令字 |
| `components/service/svc_audio_record/include/svc_audio_record.h` | `0x8FEE` 结果码与八字节状态布局 |
| `components/service/svc_audio_record/src/svc_audio_record.c` | WS RPC、裸 PCM、设备统计和设备端 WAV 要求 |
| `components/driver/drv_us673/include/drv_us673.h` | 录音模式、US673 输入帧和声道含义 |
| `components/driver/drv_us673/src/drv_us673_record.c` | 设备 PCM 队列与丢帧计数 |

### 1.3 RPCM 结论：当前协议不是 RPCM 封装

当前 Python 把每个 WebSocket 二进制帧直接交给 PCM 队列，不检查或剥离 `RPCM` magic，也不从二进制帧读序号；序号和缺失数来自设备 `stats` JSON。`audio_record_controller.py:735-739,789-813,1124-1155`

当前固件先把 US673 的双声道 PCM 扩成 MRNN 四声道，再以 `HTTPD_WS_TYPE_BINARY` 原样发送，没有添加 RPCM 头。`svc_audio_record.c:503-519,537-568,603-623`

因此：

- 重写不得根据旧文档实现 `RPCM + uint32 LE sequence + PCM` 解包；
- 不得把二进制前四字节当序号；
- `tools/joytool/README.md:42` 的 RPCM 描述与当前双侧源码冲突，当前源码优先；
- 设备统计里的 `upFrames` 用来显示最近零基序号，`sequenceGaps` 是缺失真值源，不是 PC 自己从 PCM 包解析序号。`audio_record_controller.py:803-810`

## 2. 页面结构与控件清单

### 2.1 页面创建和布局

- 顶层标签文案依次为 `监视`、`产测`、`音频`、`MCU 升级`、`升级`。`serial_page.py:670-689`
- 实际代码启动时只构建并显示 `debug`；`audio` 在第一次切换时由 `_ensure_view()` 构建且只建一次。`serial_page.py:639-651,653-668,699-719`
- 音频页是上下可拖动分栏：上为滚动控制区，下为显示区；垂直比例 `0.58`，上/下最小高度分别 `260`/`160`。`serial_page.py:777-789`
- 下显示区再左右分栏：左为曲线预览，右为设备回包；水平比例 `0.52`，两侧最小宽度均 `300`。`serial_page.py:791-816`
- 上控制区按顺序放五张卡：`音量`、`MIC / AEC 增益`、`唤醒 / 命令词灵敏度 (0x041E)`、`局域网录音 / WAV 播放`、`音量曲线 (0x0204)`。`serial_page.py:874-949,967-973,1102-1103,1266-1267`
- 控制区使用 `ScrollFrame`；滚轮一次滚动 `-int(event.delta / 120.0 * 3)` 个单位，并返回 `break` 防止重复滚动。`serial_page.py:818-872,883-903,951-953`

### 2.2 输入控件总表

| 卡片 | 控件逐字文案 | 类型、范围、默认值 | 触发方式与依据 |
|---|---|---|---|
| 音量 | 数值标签、`音量 0~100` | 整数滑条 `0..100`，默认 `50` | 拖动只改整数；鼠标左键松开才下发。`serial_page.py:905-928,1522-1524` |
| MIC / AEC 增益 | `MIC`、`AEC`、说明 `0~19, 4 = 0dB` | 两条整数滑条 `0..19`，默认均为 `4` | 拖动改值，任一路松手都把两路增益和当前曲线一起下发。`serial_page.py:930-940,1195-1223,1552-1567` |
| 灵敏度 | `唤醒词`、`命令词` | 两条浮点滑条 `-10.0..10.0`，步进/显示精度 `0.1`，默认均 `0.0` | 拖动只刷新偏移、实际阈值和 `待下发`；点 `下发` 才发送。`serial_page.py:955-1088` |
| 录音 | `录音模式` | 单选 `模式1  MIC_RAW + AEC_REF`=1、`模式2  MIC_RAW + AEC_OUT`=2；默认 1 | 正在录音时两项禁用，停止事件后恢复。`serial_page.py:1134-1159,1953-1981` |
| 录音 | `进入`、`开始`、`停止`、`退出` | 四个独立按钮 | 分别运行 `enter/start/stop/exit` 后台动作。`serial_page.py:1161-1178,1820-1874` |
| WAV 播放 | `选择单声道 WAV` | 文件选择按钮 | 对话框标题 `选择 PCM WAV`，过滤器名称 `WAV 音频`、模式 `*.wav`。`serial_page.py:1180-1189,1876-1896` |
| WAV 播放 | `循环` | 开关，默认关闭 | 点播放时读取当前布尔值。`serial_page.py:1117-1118,1190-1193,1898-1910` |
| WAV 播放 | `播放`、`停止` | 两个独立按钮；与录音的 `停止` 是不同回调 | 分别运行 `play`、`stop-play`。`serial_page.py:1191-1193,1898-1923` |
| 音量曲线 | `曲线类型` | 只读下拉框：`默认曲线`、`对数曲线`、`自定义曲线`；默认 `默认曲线` | 切换类型、编辑参数均重绘预览并标记 `待下发`。`serial_page.py:1263-1291,1364-1404` |
| 音量曲线 | `下发曲线` | 按钮 | 与增益松手共用 `0x0204` 完整负载，不是独立曲线命令。`serial_page.py:1283-1285,1737-1752` |
| 设备回包 | `刷新` | 按钮 | 只发 `0x0401` 查询音量；没有增益、灵敏度或曲线读回查询。`serial_page.py:1460-1471,1754-1756` |

### 2.3 曲线输入控件

- 对数曲线显示三个输入框：`最大dB`、`最小dB`、`系数K`；默认显示分别为 `-1.00`、`-30.00`、`3.00`。`serial_page.py:767-768,1308-1315`
- 自定义曲线有 11 个输入框，标签为 `v1`、`v10`、`v20`……`v100`。`serial_page.py:1317-1324`
- 自定义默认值依次为 `-30.00`、`-16.94`、`-13.01`、`-10.61`、`-9.08`、`-7.81`、`-6.78`、`-5.90`、`-5.14`、`-4.48`、`-3.88`。`serial_page.py:762-766,1320-1324`
- 默认曲线不显示参数输入，只显示 `使用模组内置默认音量表，下发后清除模组中保存的曲线`。`serial_page.py:1298-1306,1377-1393`

### 2.4 状态、指标和初始文案

| 区域 | 字段/标题 | 初始文案或行为 | 依据 |
|---|---|---|---|
| 录音卡 | 热点状态 | `test1 未连接` | `serial_page.py:1104` |
| 录音卡 | `设备 IP` | `--` | `serial_page.py:1105,1128-1132` |
| 录音卡 | 录音状态 | `空闲` | `serial_page.py:1108` |
| 设备回包 | `连接` | `未连接` | `serial_page.py:1106,1500-1505` |
| 设备回包 | `文件` | `--` | `serial_page.py:1109` |
| 设备回包 | `采集` | `帧 0 · PCM 0 B · 序号缺失 0 · 不完整 0` | `serial_page.py:1110-1112` |
| 设备回包 | `设备` | `等待设备状态` | `serial_page.py:1113` |
| 播放 | 文件信息 | `未选择 WAV（16bit/单声道，自动转16kHz）` | `serial_page.py:1114-1116` |
| 设备回包 | `播放` | `未播放` | `serial_page.py:1117` |
| 设备回包 | `音量`、`MIC 增益`、`AEC 增益` | 均为 `--` | `serial_page.py:1479-1494` |
| 灵敏度 | 下发状态 | `待下发` | `serial_page.py:976-982` |
| 曲线 | 下发状态 | `待下发` | `serial_page.py:1286-1291` |

右侧标题为 `设备回包`，指标小标题为 `录音指标`，指标行依次为 `连接`、`文件`、`采集`、`播放`、`设备`。只读值用禁编辑的 `Text` 展示，仍允许鼠标选择和 Ctrl+C 复制。`serial_page.py:1406-1445,1447-1519`

左下标题为 `音量曲线预览`，说明为 `横轴音量 0~100 · 纵轴 dB`。`serial_page.py:796-812`

## 3. 普通音频 AT：帧格式、音量、增益、灵敏度

### 3.1 AT 帧和通用发送边界

AT 请求帧布局固定为：

```text
41 54 00 01 | command:2B 大端 | payload_len:2B 大端 | payload | checksum
checksum = 此前所有字节之和 & 0xFF
```

响应命令字为 `request_command | 0x8000`。`_at_frame()` 生成大写、空格分隔的 HEX 文本，再经 `_tx()` 写成二进制。`serial_page.py:730-775,3270-3291`

串口 reader 在文本日志和二进制 AT 混合流中抽帧；可信帧的 payload 最大接受 `512` 字节，并校验 checksum。`serial_page.py:2693-2711,2713-2736`

通用 `_tx()` 的拒绝条件和日志为：

- US673 透传烧录中：`!! US673 串口烧录进行中, 暂停其它发送`；
- 产测中：`!! 产测进行中, 暂停其它发送`；
- 未连接：`!! 未连接, 无法发送`；
- 数据解析失败：`!! 数据解析失败: {异常}  [{原数据}]`；
- 写串口失败：`!! 发送失败: {异常}`；
- 成功记录 `PC-TX> ...`。`serial_page.py:3270-3291`

### 3.2 音量

- 设置：`0x0402`，payload 为一个无符号字节，值为当前整数音量 `0..100`；对应状态响应为 `0x8402`。`serial_page.py:733,1522-1524`
- 查询：`0x0401`，空 payload；`0x8401` 非空响应的首字节直接更新右侧音量。`serial_page.py:734,738,1754-1756,2083-2086`
- `0x8402` 不进入右侧状态队列；右侧音量由 `0x8401` 查询响应更新，不是在设置成功后直接把滑条值当作设备读回值。`serial_page.py:2788-2790`

### 3.3 MIC/AEC 增益与 `0x0204` 固定字段

`0x0204` 的固定部分使用 `struct.pack(">ffBiiiB", ...)`，全部多字节字段大端，长度 `22` 字节：`serial_page.py:735,1526-1550`

| 偏移 | 类型 | 含义 | 当前来源/默认值 |
|---:|---|---|---|
| 0 | `f32 BE` | MIC 浮点增益档位 | 当前 MIC 滑条，默认 `4.0` |
| 4 | `f32 BE` | AEC 浮点增益档位 | 当前 AEC 滑条，默认 `4.0` |
| 8 | `u8` | RMS 类型 | 固定 `1` |
| 9 | `i32 BE` | RMS P1 | 固定 `120900` |
| 13 | `i32 BE` | RMS P2 | 固定 `-168956` |
| 17 | `i32 BE` | RMS P3 | 固定 `0` |
| 21 | `u8` | 曲线类型 | 默认 0、对数 1、自定义 2 |

- 对数曲线在固定部分后追加 3 个 `i32 BE`：`max_dB×100`、`min_dB×100`、`K×100`，总 payload `34` 字节；
- 自定义曲线追加 11 个 `i32 BE` 采样点，单位均为 `dB×100`，总 payload `66` 字节；
- 默认曲线不追加参数，总 payload `22` 字节。`serial_page.py:1534-1550`

`0x8204` 非空响应首字节为 0 时，右侧 MIC/AEC 显示**当前界面值**，曲线状态改为 `已下发`；非零时两路显示 `失败`，曲线状态为 `下发失败`。这不是设备增益读回。`serial_page.py:2087-2098`

### 3.4 灵敏度

- 标题为 `唤醒 / 命令词灵敏度 (0x041E)`；说明为 `偏移 ±10, 步进 0.1, 叠加在 US673 默认阈值上`。`serial_page.py:967-974`
- 两路偏移分别四舍五入到 `0.1`；实际阈值预览为 `-4.0 + 当前偏移`，初始两行均得到 `-4.0`。完整说明格式为 `US673 默认阈值: 唤醒词 -4 / 命令词 -4  ->  实际阈值: 唤醒词 {x:.1f} / 命令词 {y:.1f}`。`serial_page.py:742-747,1039-1067`
- 点 `下发` 后，两路各乘 `10` 并取整，合法范围均为 `[-100,100]`，以两个有符号字节 `struct.pack(">bb", wakeup_01, cmd_01)` 作为 `0x041E` payload。`serial_page.py:1069-1088`
- 越界弹窗标题 `灵敏度偏移超出范围`，正文 `两路偏移都必须在 ±10 之间`，不发送。`serial_page.py:1080-1086`
- `0x841E` 非空响应首字节 0 显示 `已下发`，其他值显示 `下发失败`；没有偏移值读回。`serial_page.py:979-982,2099-2104`

## 4. 音量曲线解析、校验与预览

### 4.1 输入解析和拒绝边界

- 文本先 `strip()`，再执行 `int(round(float(text) * 100))`；非数字报 `第 {index + 1} 个参数不是数字: {text}`。`serial_page.py:1589-1597`
- 对数曲线只给最大/最小 dB 检查上限，K 不参加 dB 上限检查；自定义 11 点全部检查。`serial_page.py:1598-1603`
- dB 值必须不大于 `-1.00 dB`（内部 `-100`，对应模组最大增益 `14602`）；更小的负值没有 PC 侧下限。错误为 `参数 {value:.2f} dB 超过上限 -1.00 dB（模组最大增益 14602）`。`serial_page.py:760-761,1603-1607`
- 对数曲线要求 `最小 dB <= 最大 dB`，否则 `最小 dB 不能高于最大 dB`；K 必须非负，否则 `系数 K 不能为负数`。`serial_page.py:1608-1613`
- 自定义曲线不要求相邻采样点单调。
- 增益松手或点 `下发曲线` 时，解析错误弹窗标题均为 `音量曲线参数无效`，正文为上述错误，且不发送。`serial_page.py:1560-1567,1737-1752`

### 4.2 预览算法

预览始终显示当前待下发参数，不表示已从设备读回。`serial_page.py:1364-1367,1662-1669`

- 生成 101 个档位点，下标即音量 `0..100`；档位 0 固定按 `-70 dB` 绘图。`serial_page.py:1616-1627`
- 对数型：`max_db=params[0]/100`、`min_db=params[1]/100`、`k=params[2]/100`；档位 100 直接取 `max_db`，其余 `t=(vol-1)/99`；`k<=0` 时 `f=t`，否则 `f=ln(1+k*t)/ln(1+k)`；`db=min_db+f*(max_db-min_db)`。`serial_page.py:1628-1646`
- 自定义型在 v1/v10/.../v100 间线性插值，音量 100 直接取第 11 点。`serial_page.py:1647-1660`
- 画布初始 `430×150`，随显示区尺寸变化重绘；纵轴显示范围 `0..-70 dB`，超出只贴边；横轴刻度 `0/20/40/60/80/100`，纵轴每 10 dB 一格。`serial_page.py:1326-1350,1670-1704`
- 绘制 `上限 -1.00dB` 虚线；非法参数显示 `参数无效: {错误}`；默认曲线显示 `使用模组内置默认音量表`；自定义曲线另画 11 个采样点。`serial_page.py:1705-1735`

## 5. 录音动作调度与串口独占

### 5.1 后台动作

所有录音卡动作经 `AudioRecordController.run()` 启动独立守护线程，线程名 `joytool-audio-{name}`。动作名为 `enter`、`start`、`stop`、`exit`、`select`、`play`、`stop-play`。`audio_record_controller.py:282-324`；`serial_page.py:1820-1923`

- `_action_lock` 非阻塞获取；失败不排队，报 `上一个录音操作（{running}）还没结束，请稍候`，`running` 为空时用 `上一个动作`。`audio_record_controller.py:302-308`
- 成功取得锁后依次发 `busy(active=True, action=name)`、执行动作、发 `busy(active=False)`、释放锁；动作异常转成 `error(message=str(exc))`。`audio_record_controller.py:309-319`
- UI 主线程用 busy 事件更新 `_record_busy`，用于阻止冲突的手动 AT 和循环发送。`serial_page.py:1943-1945`

### 5.2 进入前的串口检查

只有 `进入` 显式调用 `_record_serial_ready("进入录音")`：`serial_page.py:1820-1834`

1. 必须已有主串口对象且 `connected=True`，否则弹窗标题 `进入录音`、正文 `请先在监视页连接 ESP32 串口`。`serial_page.py:1791-1794`
2. 产测、编译/烧录工具、US673 透传升级、桥接、MCU XModem 任一运行都拒绝，正文 `当前有其它串口或升级任务运行`。`serial_page.py:1795-1804`
3. 通用循环发送存在时先清标志并同步按钮；旧循环线程仍存活时最多 `join(1.0s)`，仍未退出则拒绝并提示 `循环发送线程尚未退出，请稍后重试`。`serial_page.py:1805-1817`

`开始`、`停止`、`退出`、选 WAV、播放、停止播放不重复做上述完整检查，而由 WS 状态、控制器前置条件和动作锁报错。`serial_page.py:1836-1923`

### 5.3 录音期间的其它发送

- 已持有 WS 或 `_record_busy=True` 时，自由发送和命令表单行发送都拒绝并记录 `!! 录音控制进行中，无法手动发送 AT`。`serial_page.py:3888-3920`
- 同样条件下不得启动循环发送，记录 `!! 录音控制进行中，无法启动循环发送`。`serial_page.py:3932-3958`
- 音量、增益、灵敏度、曲线仍直接走通用 `_tx()`，这些回调本身没有 `_record_busy`/WS 检查；重写不得无意间把这条现行行为改成“录音时整页所有 AT 都禁用”。`serial_page.py:1522-1524,1552-1567,1069-1088,3270-3291`

## 6. 进入流程与 AT `0x0FEE`

### 6.1 完整顺序

点击 `进入` 后，控制器执行：

```text
串口独占检查
  → 若已持有 WS：只合成一次 configure 成功 UI 事件并返回
  → wifi：正在连接 test1…，IP=--
  → 最多两轮 AT 0x0FEE payload=01
  → 严格解析 0x8FEE 八字节端点
  → wifi：test1 已连接 {ip}
  → 连接 ws://{ip}:{port}/ws
  → 启动 WS reader 与 PCM consumer
  → RPC configure
```

依据：`audio_record_controller.py:403-453,551-582,925-955`；`serial_page.py:1820-1834`

重复进入的判定仅是 `self._ws is not None`，不会重新做 AT 或设备状态切换；合成响应为 `{"ok": True, "command": "configure"}`，状态显示最终由 UI 映射为 `模式配置完成`。`audio_record_controller.py:255-265,934-945`；`serial_page.py:2033-2045`

### 6.2 AT 请求匹配

- 请求命令 `0x0FEE`，响应命令 `0x8FEE`；响应位统一为 `0x8000`。`audio_record_controller.py:35-48,349-382`；`at_cmd_ids.h:118-120`
- 开启完整帧为 `41 54 00 01 0F EE 00 01 01 95`；关闭完整帧为 `41 54 00 01 0F EE 00 01 00 94`。`tools/joytool/commands.json:323-339`
- 先注册以响应 aid 为键、容量 1 的等待队列，再发送；重复回包不覆盖首个结果，也不阻塞串口 reader。`audio_record_controller.py:327-347,361-376`
- 同一响应 aid 已有等待者时拒绝：`AT 0x0FEE 正在等待响应`；发送回调失败：`AT 0x0FEE 发送失败`；超时：`AT 0x8FEE 响应超时`。通用错误格式见 `audio_record_controller.py:366-379`
- 每次请求在成功、失败或超时后都删除等待表项。`audio_record_controller.py:380-382`
- 串口发送回调要求串口存在且已连接、不是 `_lota_running`；写失败返回 False，并分别记录 `PC-TX> ...` 或 `!! 发送失败: {异常}`。`serial_page.py:1758-1780`

### 6.3 开启超时、重试和重启保护

| 项 | 数值与行为 | 依据 |
|---|---|---|
| 单次 `0FEE=1` 应答超时 | `10.0s` | `audio_record_controller.py:38-41,419-423` |
| 轮数 | 最多 2 轮，只对 `TimeoutError` 重试 | `audio_record_controller.py:414-432` |
| 第一次超时后的间隔 | `1.5s` | `audio_record_controller.py:40-41,425-429` |
| 第二次仍超时 | `设备未响应录音服务开启请求：可能仍在重启，请等 3 秒后重试` | `audio_record_controller.py:430-432` |
| 重启保护期 | `3.0s`；每次尝试前先等剩余保护时间 | `audio_record_controller.py:42-43,384-401,414-417` |
| 保护期 UI | `设备正在重启，请稍候…`，IP=`--` | `audio_record_controller.py:393-401` |

只要收到开启响应，就在解析端点前记 `_device_enabled=True`，保证后续解析或 WS 失败路径负责关闭服务。`audio_record_controller.py:433-437`

开启或 WS 建链任一步失败：尽力以 `1.0s` 超时关闭设备服务、关闭 WS、清 endpoint、发 `connection(state=disconnected,text=连接失败)`，再抛出原始异常；清理异常不覆盖根因。`audio_record_controller.py:442-453`

### 6.4 `0x8FEE` 八字节布局与严格验收

| 字节 | 含义 | 解析/要求 |
|---|---|---|
| 0 | result | 开启端点必须为 0 |
| 1 | enabled | 开启端点必须为 1 |
| 2..5 | IPv4 | 按网络字节序转点分十进制；不得为 `0.0.0.0` |
| 6..7 | WS 端口 | 大端；不得为 0 |

`audio_record_controller.py:455-492`；固件布局由 `svc_audio_record.h:25-32` 和 `at_factory.c:442-460` 确认。

边界与文案：

- 长度不是 8：`8FEE 长度错误：{len}，应为8`；`audio_record_controller.py:465-473`
- 任一 result/enabled/IP/port 不合格：`录音服务未开启：result={result}, enabled={enabled}, {ip}:{port}`；`audio_record_controller.py:475-492`
- 端点 host 和 port 必须来自该响应；当前固件端口是 80，但 PC 不得绕过响应硬编码。`audio_record_controller.py:439-441`；`svc_audio_record.c:49-52,1474-1494`

监视日志的 `audio_test` 解码把 result 映射为 `OK/BAD_ARG/BUSY/NO_NETWORK/START_FAIL/CLEANUP_FAIL`，并输出 `result={名称}, enabled={0或1}, ws={ip}:{port}`。结果码定义分别为 0..5。`serial_page.py:365-380`；`svc_audio_record.h:14-23`

### 6.5 固定热点的责任边界

音频页不提供 SSID/密码输入，不读取产测页 WiFi 配置，也不在音频路径下发密码；`test1` 是界面和控制器的固定文案。`serial_page.py:1104,1820-1834`；`audio_record_controller.py:403-440`

固件在收到 `0FEE/01` 后自行连接固定测试热点并等待网络，再启动服务并回一次最终 `0x8FEE`；PC 不另行轮询另一个 WiFi 状态 AT。`at_factory.c:478-515,524-551`；`svc_audio_record.c:1649-1687`

## 7. WebSocket 连接与 JSON RPC

### 7.1 建链

- URL 必须为 `ws://{0x8FEE_ip}:{0x8FEE_port}/ws`；建链前发 `connection(connecting, text=url)`，成功后发 `connected`。`audio_record_controller.py:551-582`
- 使用按需导入的 `websocket-client`；`create_connection(timeout=5, enable_multithread=True)`，建链后 `settimeout(0.5)` 供 reader 短周期接收。`audio_record_controller.py:18-32,567-573`
- WS 接收线程名 `joytool-audio-ws`，为守护线程；建链后还启动 PCM 消费线程。`audio_record_controller.py:574-582`
- 固件只允许一个 WS 客户端，路径为 `/ws`；第二条不同客户端握手返回 `503 Service Unavailable`/`one client only`。`svc_audio_record.c:134-142,2397-2417`

### 7.2 请求格式

每个 RPC 请求是单个 JSON 文本帧：

```json
{
  "request_id": "32位小写UUID hex，无连字符",
  "command": "命令名",
  "params": {}
}
```

实际序列化使用 `ensure_ascii=False`、`separators=(",", ":")`，即无多余空白；`params=None` 或空值转为 `{}`。`request_id` 由 `uuid.uuid4().hex` 生成。`audio_record_controller.py:855-891`

- 未持有 WS：`WebSocket 未连接`；`audio_record_controller.py:867-870`
- 发送由 `_ws_send_lock` 串行化；默认响应超时 `5.0s`；超时为 `{command} 响应超时`；结束后删除 pending。`audio_record_controller.py:872-900`
- 响应 `ok` 非真时抛出 `error` 字段；error 为空时使用 `{command} 失败`。`audio_record_controller.py:901-904`

### 7.3 本页使用的命令

| command | params | 响应超时 | 使用位置 |
|---|---|---:|---|
| `configure` | 见第 7.4 节 | 默认 `5.0s` | 进入时一次；每次开始录音前再配置。`audio_record_controller.py:946-949,967-981` |
| `start_recording` | `{}` | 默认 `5.0s` | 本地 WAV 和 PCM consumer 准备好之后。`audio_record_controller.py:975-989` |
| `stop_recording` | `{}` | 默认 `5.0s` | 正常停止、退出时有录音则先停止。`audio_record_controller.py:991-1012,1023-1038` |
| `exit_recording` | `{}` | 默认 `5.0s` | 退出且仍持有 WS 时。`audio_record_controller.py:1032-1038` |
| `start_playback` | `{"url": "http://…", "loop": bool}` | `10.0s` | 临时 HTTP 已启动后。`audio_record_controller.py:1473-1490` |
| `stop_playback` | `{}` | 默认 `5.0s` | 停止播放按钮。`audio_record_controller.py:1492-1505` |

`_orderly_ws_cleanup()` 另行按 `stop_playback → stop_recording → exit_recording` 顺序发送，每项超时 `1.5s`、忽略单项错误并继续。`audio_record_controller.py:1582-1603`

本页的 `enter()` **不发送** `enter_recording`，而是发 `configure`；当前固件 `configure` 在未进入测试时会自动进入并暂停云业务。`audio_record_controller.py:925-955`；`svc_audio_record.c:1321-1333,1689-1709`

### 7.4 configure 固定参数

```json
{
  "sample_rate": 16000,
  "bits_per_sample": 16,
  "channels": 4,
  "mic_gain": 34,
  "channel_type": "MRNN",
  "joytool_mode": 1
}
```

`joytool_mode` 为当前模式 1 或 2，上例只是默认值；不带 `volume`。`audio_record_controller.py:906-923`

固件确认其接受格式恰为 `16000/16bit/4ch/MRNN`，`joytool_mode` 仅允许 1/2；`MRMN` 不是同义拼写，会被拒绝。`svc_audio_record.c:2130-2204`

### 7.5 响应、事件和错误

- 文本先 `json.loads`；解析失败发 `收到无效 WebSocket JSON`。`audio_record_controller.py:771-786`
- `type=="response"` 时必须同时含 `request_id`、`command`、`ok`、`state`、`error`，且 `ok` 必须是布尔；否则 `收到不完整的 WebSocket response`，且不唤醒 RPC。`audio_record_controller.py:829-844`
- 只有 `request_id` 找到 pending 且响应 `command` 与请求一致时才投递给等待者；其它响应仍可进入通用 state UI，但不能完成该 RPC。`audio_record_controller.py:845-853`
- 非 response 消息都作为 state 事件向 UI 投递；其中 `type=="event"` 且 `event` 为 `completed`、`stopped` 或 `error` 时，先关闭本地 HTTP 服务。`audio_record_controller.py:814-828`
- `state` 原样经 UI 做紧凑 JSON 序列化，不能假定它总是对象；当前固件实际发送状态字符串。`serial_page.py:2020-2032`；`svc_audio_record.c:423-442,451-461`
- 只有成功响应的 `enter_recording`、`configure`、`exit_recording` 分别把录音状态改为 `已进入录音模式`、`模式配置完成`、`已退出录音模式`；其它命令不在这里改状态。`serial_page.py:2033-2045`

### 7.6 stats 消息

以下两种形态都接受：

1. `type=="event" && event=="stats"`：整个根对象就是统计字典；
2. 其它消息中 `stats` 字段为对象：读取该子对象。

仅更新存在的 `upFrames`、`sequenceGaps`、`queueDrops`、`wsErrors`。有序号缺失时以 `int(sequenceGaps)` 覆盖 PC 的 `sequence_gaps`；有 `upFrames` 时最近序号显示为 `max(0, int(upFrames)-1)`。正在录音时还会触发一次受 250 ms 节流控制的指标发布。`audio_record_controller.py:787-813`

当前固件 stats 还含 `upBytes`、`playing`，Python 不消费这两个字段。设备 stats 非强制最多 1 秒一次，停止成功时强制发一次。`svc_audio_record.c:469-490,1742-1753`

## 8. 二进制 PCM、声道和包边界

### 8.1 线路格式

- 采样率 `16000 Hz`、每样本 `2` 字节、有符号小端 PCM；WebSocket 线路为 `4` 声道交织 MRNN。`audio_record_controller.py:49-60,906-923`
- 每个线路采样组为 `4 × 2 = 8` 字节：`CH0`、`CH1`、`CH2`、`CH3` 各 2 字节。
- 模式 1 的前两路为 MIC 原声+AEC 参考；模式 2 为 MIC 原声+AEC 输出。设备固件枚举也分别定义为 1/2。`serial_page.py:1140-1159`；`drv_us673.h:58-65`
- 当前固件从 US673 取得的一帧是 `1024` 字节双声道 PCM，扩成四声道后每个 WS 二进制帧为 `2048` 字节，后两路补零。`drv_us673.h:67-76`；`svc_audio_record.c:69-86,503-519`

### 8.2 PC 实际接受的边界

PC 不把包长固定死为 2048：

- 空 bytes 或 `len(packet) % 8 != 0`：不写 WAV，`incomplete_packets += 1`，尝试发指标；
- 非空且长度为 8 的整数倍即进入下一步；没有单包最大长度检查；
- 未在录音或 WAV writer 不存在：同样计一个不完整包，不写文件；
- 空文本 `""`/`None` 表示 WS 接收结束；空 bytes `b""` 则进入 PCM 路径并计不完整。`audio_record_controller.py:720-739,1124-1145`

### 8.3 四声道转双声道

对每个 8 字节输入组，只复制前 4 字节到输出，即保留 CH0/CH1，丢弃 CH2/CH3。输出字节数为输入的一半，再写入双声道 WAV。`audio_record_controller.py:1146-1155`

写文件使用 `writeframesraw()`；WAV writer 由 `_wav_lock` 保护，持锁后还要复查 writer 是否已关闭。写入发生 `OSError`/`wave.Error` 时计一个不完整包并发 `WAV 写入失败：{异常}`。`audio_record_controller.py:1156-1167`

## 9. 录音开始、停止与 WAV 文件

### 9.1 开始录音

顺序必须保持：

1. `mode=int(mode)`，只接受 1/2，否则 `录音模式仅支持1或2`；
2. 保存模式并发 `configure`；
3. 创建本地 WAV、清零本轮统计；
4. 设置 `_recording=True`；
5. **重新启动 PCM consumer**；
6. 请求 `start_recording`；
7. 成功后发 `record(active=True)`，UI 显示 `正在录音` 并禁用两个模式单选项。

`audio_record_controller.py:957-989`；`serial_page.py:1953-1981`

第 5 步不可省：正常停止会停掉 PCM consumer，下一轮必须重启，否则帧只积在队列里。`audio_record_controller.py:978-979`

若 `start_recording` 未确认成功：清 `_recording`、以 `flush=False` 停止并丢弃待处理 PCM、以原因 `启动失败` 关闭 WAV，再抛错；不会发“正在录音”成功事件。`audio_record_controller.py:980-988`

### 9.2 WAV 路径、命名和格式

- 根目录来自 `app_dir()`：源码运行是 `tools/joytool` 脚本目录，PyInstaller 后是 EXE 所在目录。`serial_page.py:288-294`
- 子目录固定为 `<app_dir>/wav`，需要时创建。`audio_record_controller.py:1071-1074`
- 文件名：`YYYYMMDD_HHMMSS_mmm_<模式后缀>.wav`，使用本地时间及毫秒。`audio_record_controller.py:1075-1078`
- 模式 1 后缀 `mic_raw_aec_ref`；模式 2 后缀 `mic_raw_aec_out`。`audio_record_controller.py:61-66`
- WAV 固定 `2` 声道、`16 bit`、`16000 Hz`、未压缩 PCM；实际数据为线路前两个有效声道。`audio_record_controller.py:1080-1086,1124-1155`
- 新建文件前以原因 `切换` 关闭旧 writer；创建后清零本轮所有 PC/设备质量统计并发 `file(path=...)`，UI 只显示 basename。`audio_record_controller.py:1061-1122`；`serial_page.py:1982-1984`

### 9.3 正常停止

`stop_recording()` 成功路径的精确顺序：

```text
RPC stop_recording
→ force 发布一次指标
→ PCM consumer 以 flush=True 排空并停止
→ _recording=False
→ 以原因“停止”关闭 WAV
→ record(active=False, complete=..., state=响应 state)
```

`audio_record_controller.py:991-1012`

UI 将状态显示为 `已停止（完整）` 或 `已停止（存在缺失）`，恢复模式按钮；`file_closed` 另把文件行显示为 `{basename} · 完整` 或 `{basename} · 不完整`。`serial_page.py:1953-1995`

直接停止时，如果 RPC 抛错，本方法不会执行后续 flush/关文件；错误由 `run()` 显示。`audio_record_controller.py:314-319,1000-1006`

### 9.4 关闭 WAV

`_close_wav(reason)` 在锁内摘除 writer 和路径，再关闭 writer；关闭异常计一个不完整包。只要确实有 writer，就发 `file_closed(path, reason, complete)`。`audio_record_controller.py:1270-1295`

现行 reason 文案集合：`切换`、`启动失败`、`停止`、`连接断开`、`连接关闭`。对应调用点：`audio_record_controller.py:760,987,1006,1071,1603,1635`

## 10. 指标计算与 WAV 完整性

### 10.1 PC 计数

每成功写入一包后：

- `frames += 1`：这里的一帧指一个成功写入的 WS PCM 包，不是单个采样点；
- `pcm_bytes += 提取后的双声道字节数`，因此当前正常链路下是线路字节数的一半；
- `channel_samples += 双声道样本总数 // 2`，表示每声道样本数；
- 每声道 peak 为累计 `max(abs(sample))`；
- 每声道平方和累计 `sum(sample*sample)`；
- clip 统计 `abs(sample) >= 32767` 的样本，因此包含 `+32767` 和 `-32768`；
- 大端主机只在数值统计/转换时 byteswap，写盘 PCM 保持小端。`audio_record_controller.py:1168-1192`

### 10.2 指标事件公式和节流

普通指标距上次不足 `0.25s` 不发布；停止时 `force=True` 忽略节流。`audio_record_controller.py:1194-1210`

| 字段 | 公式/来源 |
|---|---|
| `frames` | 成功写入 PCM 包数 |
| `pcm_bytes` | 双声道写盘 PCM 字节数 |
| `seconds` | `pcm_bytes / (16000 * 2 * 2)`，即除以 `64000` |
| `rate` | `pcm_bytes / max(0.001, monotonic_now-started_at)`；是从打开 WAV 起的平均值，不是瞬时速率 |
| `sequence` | 最新 stats 的 `upFrames-1`，无 stats 时为 `None` |
| `gaps` | 最新设备 `sequenceGaps` |
| `incomplete` | PC 队列满、空包、非 8 字节对齐、非录音/无 writer、写失败/关文件失败等累计 |
| `http_bytes` | HTTP handler 已成功写给客户端的累计字节；事件携带但当前指标文本不显示 |
| `peaks/rms/clips` | 两声道峰值、RMS、削波样本数 |
| `queue_drops/ws_errors` | 设备 stats 的 `queueDrops/wsErrors` |
| `complete` | 第 10.3 节的实时完整性结论 |

依据：`audio_record_controller.py:1211-1250`；RMS 每声道为 `sqrt(channel_square_sums[ch] / channel_samples)`，无样本时为 0。

### 10.3 完整性判定

必须同时满足：

```text
frames > 0
且 _record_aborted == False
且 sequence_gaps == 0
且 incomplete_packets == 0
且 int(device_stats.queueDrops) == 0
且 int(device_stats.wsErrors) == 0
```

`audio_record_controller.py:1252-1268`

边界：完整性不要求 peak/RMS/clip 为某值，不要求 PC `frames == upFrames`，也不要求速率达到理论值；但空文件、异常断线、PC 丢包、设备丢帧或 WS 发送错误都不能标为完整。`audio_record_controller.py:1252-1268`

### 10.4 指标显示文案

最新 metrics 事件把 `采集` 行替换成三行，格式和精度固定为：`serial_page.py:1996-2019`

```text
帧 {frames} · {seconds:.2f}s · {rate/1024:.1f}KB/s · 序号 {sequence或--}
缺失 {gaps} · 不完整 {incomplete} · 设备队列丢帧 {queue_drops} · WS错误 {ws_errors}
CH1 peak/rms {peaks[0]}/{rms[0]:.1f} clip {clips[0]} · CH2 peak/rms {peaks[1]}/{rms[1]:.1f} clip {clips[1]}
```

## 11. 播放 WAV 校验与 16 kHz 转换

### 11.1 选择文件与校验

文件选择只在用户实际给出路径后启动后台动作。正在有 HTTP 服务时拒绝切换：`播放中请先停止，再选择新的 WAV`。`serial_page.py:1876-1896`；`audio_record_controller.py:1422-1437`

`validate_wav()` 用 Python `wave` 读取并返回 `channels/sample_width/sample_rate/frames/compression/seconds`；接受条件及错误为：`audio_record_controller.py:1298-1336`

| 条件 | 拒绝文案 |
|---|---|
| 必须单声道 | `播放仅支持单声道 WAV；当前文件为 {channels} 声道，请先转换为单声道` |
| `comptype == "NONE"` | `播放仅支持未压缩 PCM WAV` |
| 16 bit（sample_width=2） | `播放仅支持16bit PCM WAV；当前文件为 {sample_width*8}bit` |
| sample_rate > 0 | `WAV 采样率无效` |

时长 `seconds=frames/sample_rate`。PC 不限制文件大小或时长，也不要求非零帧；`wave.open` 自身格式异常经动作错误事件显示。`audio_record_controller.py:1308-1336`；`audio_record_controller.py:314-315`

### 11.2 源文件和播放文件的角色

- `selected_wav` 永远保存用户源文件的绝对路径；
- 源文件已为 16 kHz 时，`playback_wav=selected_wav`，HTTP 直接读原文件；
- 非 16 kHz 时，`playback_wav` 指向控制器生成的临时 16 kHz 文件；
- 成功选择后发 `play_file(path=源文件, info=...)`，转换时 `info.converted_rate=16000`。`audio_record_controller.py:1422-1451`

UI 显示 `{源文件basename} · {seconds:.1f}s · {源采样率/1000:g}kHz`，若发生转换再追加 `→16kHz`。`serial_page.py:2046-2059`

只有成功通过新文件校验后才清理上一轮临时转换文件；原用户文件永不删除。`audio_record_controller.py:1338-1356,1432-1451`

### 11.3 重采样算法

- 一次性读入全部单声道 16 bit 样本；
- 目标样本数 `output_count=round(len(samples)*16000/source_rate)`；
- 每个目标点 `position=index*source_rate`，`left=min(position//16000,last)`，`fraction=position%16000`，`right=min(left+1,last)`；
- 输出 `value=(samples[left]*(16000-fraction)+samples[right]*fraction)//16000`，即相邻样本线性插值后整数除法；
- 临时文件由 `tempfile.mkstemp(prefix="joytool_play_", suffix=".wav")` 创建；输出为单声道、16 bit、16 kHz；
- 写临时文件失败时尽力删除该临时文件并抛错。`audio_record_controller.py:1358-1420`

临时转换文件在选择下一份有效 WAV 时或程序 `shutdown()` 时删除；单纯停止播放不删除，以便继续播放同一文件。`audio_record_controller.py:1437-1451,1654-1675`

## 12. 临时 HTTP 服务与设备播放

### 12.1 播放前置条件

按代码顺序检查：

1. `_httpd` 已存在：`正在播放，请先停止`；
2. 未选择 WAV：`请先选择 WAV`；
3. 无设备 endpoint：`设备端点未知`。

然后启动 HTTP、探测本机局域网 IP、发 RPC；任一步失败都停止 HTTP 并抛错。`audio_record_controller.py:1453-1490`

未显式检查 WS 时也由 RPC 的 `WebSocket 未连接` 拒绝，并同样清掉刚启动的 HTTP。`audio_record_controller.py:867-870,1473-1489`

### 12.2 HTTP 监听和 URL

- 每轮路径为 `/` + `uuid.uuid4().hex` + `.wav`，即 32 位随机 hex 的独占路径；
- `http_bytes` 每轮清零；
- `ThreadingHTTPServer(("0.0.0.0", 0), handler)`：监听全部 IPv4 网卡、由系统分配随机端口；
- 请求处理线程和 `joytool-audio-http` 服务线程均为守护线程；
- 启动后发 `http(text="0.0.0.0:{port}", device_ip=设备IP)`，UI 暂时显示 `HTTP 0.0.0.0:{port}`。`audio_record_controller.py:1507-1535`；`serial_page.py:2073-2075`

本机 IP 通过 UDP socket `connect((device_ip, 9))` 做路由探测，不实际发送业务数据，取 `getsockname()[0]` 后关闭；地址为空或以 `127.` 开头时报 `无法确定设备可访问的电脑局域网 IPv4`。`audio_record_controller.py:1537-1558`

交给设备的地址为：

```text
http://{lan_ip}:{随机端口}/{32位随机hex}.wav
```

RPC 为 `start_playback`，params 仅 `url` 和布尔 `loop`，响应超时 `10.0s`。成功后发 `play(active=True,url,loop)`，UI 按 loop 显示 `正在播放` 或 `循环播放`。`audio_record_controller.py:1473-1490`；`serial_page.py:2060-2072`

### 12.3 HTTP GET 验收

HTTP handler 只实现当前文件的 GET：`audio_record_controller.py:69-108`

- `self.path` 必须与本轮随机路径完全一致且 `playback_wav` 非空，否则 404；带 query 也不再等于随机路径；
- 成功响应为 200，头部含 `Content-Type: audio/wav`、实际文件 `Content-Length`、`Cache-Control: no-store`；
- 每次读/写 `64*1024` 字节直到 EOF；每次成功写入后累计 `http_bytes`；
- 文件或连接发生 `OSError`/`ConnectionError` 时结束 handler，不另弹错误；
- 默认控制台访问日志被关闭；
- 没有实现 Range、HEAD 或任意文件路径浏览，不能扩展成通用文件服务器。

当前固件只接受 HTTP 2xx，并要求设备拿到的 WAV 是 PCM、单声道、16 kHz、byte rate 32000、block align 2、16 bit；这解释了我方非 16 kHz 源文件必须先转换。`svc_audio_record.c:702-740`

### 12.4 播放停止和事件边界

停止按钮调用 `stop_playback` RPC；仅 RPC 成功时发 `play(active=False)` 让 UI 显示 `已停止`，但无论成功或失败都在 finally 中停止本地 HTTP。`audio_record_controller.py:1492-1505`；`serial_page.py:2060-2072`

收到设备 `completed`、`stopped`、`error` 事件都会关闭 HTTP，但这些事件只走通用 state 更新，**不会单独发 `play(active=False)`**；因此当前 UI 播放文字不被这段事件处理强制复位。`audio_record_controller.py:814-828`；`serial_page.py:2020-2045,2060-2078`

## 13. 退出、关闭与断线清理

### 13.1 `0FEE=0` 的固件语义和保护

固件收到合法关闭值 0 后先回 `0x8FEE`、flush 串口 TX，再投递设备重启事件；它不是单纯关端口。`at_factory.c:463-476,524-533`

PC 因此只在 `_device_enabled=True` 时发送关闭；未开启过的普通退出/关工具不得无条件下发 `0FEE=0`。`audio_record_controller.py:243-251,494-515`

关闭前先清 `_device_enabled`，并把重启保护截止设为当前单调时间 `+3.0s`；即使本次关闭失败也不重复自动下发。关闭响应必须长度 8、`result[0]==0`、`enabled[1]==0`，否则 `录音测试服务关闭失败`；IP/port 不参与关闭校验。`audio_record_controller.py:507-518`

### 13.2 退出按钮

`exit()` 的顺序为：`audio_record_controller.py:1014-1058`

1. 正在录音则先 `stop_recording()`，异常收集后继续；
2. 仍持有 WS 则请求 `exit_recording`，异常收集后继续；
3. 以 `2.0s` 超时尝试 `_disable_device_service()`；
4. 无论设备确认与否，关闭 WS、停止 HTTP、清 endpoint、发 `connection(disconnected,text=已断开)`；
5. AT 关闭错误优先抛出；没有 AT 错误时才抛最后一个 WS 错误。

当前固件的 `exit_recording` 只停止本 WS 会话的录音和播放并保留测试隔离/HTTP 服务，真正结束测试由随后 `0FEE/00` 完成。`svc_audio_record.c:1847-1859`

### 13.3 通用 disable_service

`disable_service(require_confirm=False)` 先执行 `_orderly_ws_cleanup()`，再以 `2.0s` 超时关设备；最后总是关 WS、HTTP、清 endpoint 并发 `已断开`。仅 `require_confirm=True` 时把 AT 关闭错误重新抛出。`audio_record_controller.py:520-548`

### 13.4 WS 异常断开

WS reader 退出时以对象身份判断自己是否仍属于当前连接，旧 reader 不得清掉新连接。当前连接断开时：`audio_record_controller.py:708-769`

- 以 `WebSocket 已断开` 唤醒所有 pending RPC；
- 若是非主动断开且正在录音，锁存 `_record_aborted=True`，使截断 WAV 不能标完整；
- 清 WS/reader 引用；
- PCM consumer 以 `flush=True` 停止；
- 清 `_recording`，以 `连接断开` 关闭 WAV；
- 停止 HTTP；
- 非主动断开另发 `connection(disconnected,text=WebSocket 已断开)`。

接收异常且非主动关闭时还会发 `WebSocket 断开：{异常}`；`None` 或空文本也结束 reader。`audio_record_controller.py:720-739`

WS 异常断开流程本身不发送 `0FEE=0`，不要把它误写成已确认设备服务关闭。

### 13.5 ESP32 串口掉线

串口 reader 的 `disconnected` 事件调用 `handle_device_disconnect()`：`serial_page.py:2892-2905`

该入口：

- `_close_ws()`；
- 清 endpoint；
- 发 `wifi(text=ESP32 已离线, ip=--)`；
- 发 `connection(disconnected,text=已断开)`。`audio_record_controller.py:1640-1652`

`_close_ws()` 会设置 closing、在仍录音时标 aborted、摘除并关闭 WS、等待 reader、flush/停止 PCM consumer、清录音、以 `连接关闭` 关 WAV、以 `WebSocket 已关闭` 唤醒并清空 pending。`audio_record_controller.py:1605-1638`

**现状边界必须如实保留在审计结论中：**串口掉线入口没有调用 `_stop_http()`，而 `_close_ws()` 也不关 HTTP；该入口同样不发送 `0FEE=0`。因此不能宣称“当前 Python 串口一掉线就必定关闭 HTTP 或设备服务”。相关关闭点见 `audio_record_controller.py:1560-1579,1605-1652`

手动点击监视页 `断开` 走的是 `_stop()`；当前 `_stop()` 只停止 reader、关串口和日志，不调用 `handle_device_disconnect()` 或控制器 shutdown，不能把它与设备异常掉线的音频清理混同。`serial_page.py:2513-2518,2539-2557`

串口自动重连的 `connected` 事件只恢复串口状态，不自动重新执行音频 `enter()`；需要用户再次进入。`serial_page.py:2652-2686,2892-2902`

### 13.6 程序关闭

页面 `shutdown()` 先停通用循环并调用录音控制器 shutdown，再处理其它页面资源和串口。`serial_page.py:3067-3084`

录音控制器 `shutdown()`：`audio_record_controller.py:1654-1675`

1. 有 WS 时执行三项有序清理；
2. 设置 closing；
3. 只在本轮确实开启过设备时以 `1.0s` 超时尝试 `0FEE=0`，忽略关闭异常；
4. 关 WS；
5. 停 HTTP；
6. 删除控制器创建的临时转换 WAV。

### 13.7 HTTP 停止细节

`_stop_http()` 可重复调用：先摘除 server/thread 共享引用，再 `shutdown()`、`server_close()`，非当前线程时 `join(timeout=1.0)`。它不清 `selected_wav`/`playback_wav`，也不删除临时转换 WAV。`audio_record_controller.py:1560-1579`

## 14. 线程、锁、队列与背压

### 14.1 PC 线程和锁

| 执行体 | 名称/方式 | 职责与同步 | 依据 |
|---|---|---|---|
| 按钮动作线程 | 守护线程 `joytool-audio-{action}` | `_action_lock` 非阻塞串行化完整动作；异常转 UI error | `audio_record_controller.py:282-324` |
| WS reader | 守护线程 `joytool-audio-ws` | `recv` 超时 `0.5s`；文本走 RPC，bytes 只入 PCM 队列；连接对象身份隔离代次 | `audio_record_controller.py:551-582,708-769` |
| PCM consumer | 守护线程 `joytool-audio-pcm` | 独占 WAV 写入和电平统计；队列空且 stop 已设置才退出 | `audio_record_controller.py:626-664` |
| HTTP 服务 | 守护线程 `joytool-audio-http` + 守护请求线程 | `serve_forever` 和分块发送 | `audio_record_controller.py:1507-1535` |
| Tk 主线程 | `_drain_queue` 周期消费 | 后台不得直接操作 Tk；消费录音 UI 和音频 AT 队列 | `serial_page.py:1925-2080,2815-2880` |

锁分工：

- `_at_lock`：AT 等待表；
- `_action_lock`：完整按钮动作互斥；
- `_ws_send_lock`：多线程 JSON 发送；
- `_pending_lock`：RPC pending 表；
- `_wav_lock`：WAV writer 写入与关闭；
- `_closing`、`_pcm_stop`：连接和 PCM 线程停止信号。`audio_record_controller.py:146-181`

### 14.2 PC 队列和背压

| 队列 | 容量/投递 | 满载或结束行为 | 依据 |
|---|---|---|---|
| PCM 待处理队列 | `queue.Queue(maxsize=512)`，注释约 8 秒音频 | WS reader 用 `put_nowait`；满则丢当前包并 `incomplete_packets += 1`，不阻塞 recv | `audio_record_controller.py:45-46,175-181,610-625` |
| 每个 AT waiter | 容量 1 | 重复回包丢弃，不覆盖首包，不阻塞串口 reader | `audio_record_controller.py:327-382` |
| 每个 RPC waiter | 容量 1 | 正常匹配响应唤醒请求；连接断开/关闭时注入失败响应 | `audio_record_controller.py:584-608,855-904` |
| 录音 UI 队列 | 无界 | 主线程循环 `get_nowait` 排空；页面未建时保留 | `serial_page.py:532-540,1925-1940,2079-2080` |
| 普通音频 AT 状态队列 | 无界 | 仅 `0x8401/0x8204/0x841E` 入队；主线程排空 | `serial_page.py:529-534,2106-2117,2788-2790` |

PCM 背压设计必须是“WS reader 快速入队，独立线程落盘/统计”；不得把 WAV 写入或 RMS 循环放回 WS reader。队列满宁可计不完整并丢当前包，也不能无限阻塞设备 TCP 接收。`audio_record_controller.py:610-644`

PCM consumer 每轮 `get(timeout=0.1)`；`_start_pcm_worker()` 先以 `flush=False` 停旧线程并清旧帧，再新建 stop Event 和线程。`audio_record_controller.py:626-706`

`_stop_pcm_worker(flush=True)` 让已入队帧处理完后退出；`flush=False` 先清队列。两者都设置 stop、非当前线程时最多 `join(5.0s)`，随后把线程引用清空并再次清队列；join 超时没有另抛错误。`audio_record_controller.py:682-706`

### 14.3 WS/HTTP/reader 退出等待

| 操作 | 上限 |
|---|---:|
| WS `create_connection` | 5s |
| WS `recv` | 0.5s/次，超时继续 |
| PCM 队列空等 | 0.1s/次 |
| PCM consumer join | 5.0s |
| WS reader join | 1.0s |
| HTTP 服务线程 join | 1.0s |
| 通用循环发送线程进入前 join | 1.0s |

依据：`audio_record_controller.py:567-573,639-644,682-706,1577-1579,1629-1632`；`serial_page.py:1810-1817`

### 14.4 UI 刷新节拍

主队列每 tick 最多处理 `2000` 项；活跃间隔 `20ms`，有活动但无新主队列项时 `100ms`，完全关闭/空闲时 `200ms`。录音 UI 队列和普通音频 AT 队列随后各自排空，不受主队列 2000 项上限约束。`serial_page.py:49-58,2815-2880`

### 14.5 设备侧对照值（用于联调，不替代 PC 验收）

- 设备 PCM 队列 `192` 帧；CIAS RX 在非录音、空数据或输入不等于 1024 字节时直接丢弃，队列满零等待投递失败并累计 `queue_drops`。`drv_us673_record.c:25-28,716-743`
- 设备录音 sender 每 `20ms` 等一帧，停止后排空上限当前为 `3200ms`；worker 停止等待 `3500ms`。`svc_audio_record.c:59-76,570-625`
- 设备 stats 普通节流为 `1s`；WS 发送失败累计 `wsErrors`，发送成功才累计 `upFrames/upBytes`。`svc_audio_record.c:371-395,469-490,560-568`
- 播放端读块 `1024` 字节，播放环预读门限 `64KiB`，门限等待 `5000ms`；这些是当前固件值，不得用旧经验中的数字替代。`svc_audio_record.c:59-84,793-829`

## 15. 统一错误与状态文案表

实现和验收应逐字匹配下列来自控制器的文案；动态字段按括号替换：

| 场景 | 文案 | 依据 |
|---|---|---|
| 动作冲突 | `上一个录音操作（{running}）还没结束，请稍候` | `audio_record_controller.py:302-308` |
| 开启二次超时 | `设备未响应录音服务开启请求：可能仍在重启，请等 3 秒后重试` | `audio_record_controller.py:430-432` |
| 端点长度 | `8FEE 长度错误：{len}，应为8` | `audio_record_controller.py:465-467` |
| 端点不可用 | `录音服务未开启：result={result}, enabled={enabled}, {ip}:{port}` | `audio_record_controller.py:487-491` |
| 关闭失败 | `录音测试服务关闭失败` | `audio_record_controller.py:515-518` |
| WS 接收异常 | `WebSocket 断开：{异常}` | `audio_record_controller.py:727-731` |
| 非法 JSON | `收到无效 WebSocket JSON` | `audio_record_controller.py:781-786` |
| 不完整 response | `收到不完整的 WebSocket response` | `audio_record_controller.py:829-844` |
| 无 WS | `WebSocket 未连接` | `audio_record_controller.py:867-870` |
| RPC 超时 | `{command} 响应超时` | `audio_record_controller.py:892-897` |
| RPC 失败 | 设备 `error`，空时为 `{command} 失败` | `audio_record_controller.py:901-904` |
| 非法录音模式 | `录音模式仅支持1或2` | `audio_record_controller.py:967-971` |
| WAV 写入 | `WAV 写入失败：{异常}` | `audio_record_controller.py:1163-1167` |
| 播放中选文件 | `播放中请先停止，再选择新的 WAV` | `audio_record_controller.py:1432-1435` |
| 重复播放 | `正在播放，请先停止` | `audio_record_controller.py:1463-1466` |
| 未选 WAV | `请先选择 WAV` | `audio_record_controller.py:1467-1469` |
| 无端点 | `设备端点未知` | `audio_record_controller.py:1470-1472` |
| 本机 IP 不可用 | `无法确定设备可访问的电脑局域网 IPv4` | `audio_record_controller.py:1555-1557` |

控制器 `error` 事件最终在设备区显示 `错误：{message}`；没有 message 时显示 `错误：未知错误`。`serial_page.py:2076-2078`

WiFi/连接相关动态文案为：`正在连接 test1…`、`test1 已连接 {ip}`、`设备正在重启，请稍候…`、`ESP32 已离线`、WS URL、`连接失败`、`WebSocket 已断开`、`已断开`。`audio_record_controller.py:398-440,452,564-582,768-769,1648-1652`

## 16. 可打勾验收清单

以下每项都必须以当前源码行为为准；标注“现状边界”的项是为了防止审计/重写误报已具备能力，不代表建议新增功能。

### 16.1 页面和控件

- [ ] A01：音频标签只在第一次进入时构建一次；上下/左右分栏比例与最小尺寸符合第 2.1 节。`serial_page.py:649-668,777-816`
- [ ] A02：五张控制卡顺序、标题和第 2.2 节全部输入控件均存在，无缺失。`serial_page.py:874-949`
- [ ] A03：音量 0..100 默认 50，拖动不发送、松手发送；MIC/AEC 0..19 默认 4 且松手发送。`serial_page.py:905-940,1195-1223`
- [ ] A04：灵敏度两路 ±10.0、0.1 精度、默认 0，拖动只标待下发，点下发才发。`serial_page.py:955-1088`
- [ ] A05：录音模式两种文案和值 1/2 完全一致，默认模式 1，录音时禁用模式切换。`serial_page.py:1134-1159,1953-1981`
- [ ] A06：进入/开始/停止/退出、选择 WAV/循环/播放/停止均为独立控件并接正确动作。`serial_page.py:1161-1193,1820-1923`
- [ ] A07：曲线三类、默认参数、11 个自定义点和预览文案齐全。`serial_page.py:754-768,1225-1404`
- [ ] A08：设备回包与录音指标全部字段、初始文案、只读可复制行为符合第 2.4 节。`serial_page.py:1406-1519`

### 16.2 普通音频 AT 和曲线

- [ ] B01：AT 帧头、命令/长度大端、sum8 校验、响应置 `0x8000` 均正确。`serial_page.py:730-775`
- [ ] B02：音量设置 `0402` 为 1 字节，刷新只查 `0401`，右侧仅由 `8401` 更新。`serial_page.py:1522-1524,1754-1756,2083-2086`
- [ ] B03：`0204` 固定 22 字节布局、默认 RMS 值和大端浮点/整数完全正确；对数/自定义总长为 34/66。`serial_page.py:749-752,1526-1550`
- [ ] B04：增益与曲线共用一次 `0204`；`8204` 成功/失败状态及右侧显示规则一致。`serial_page.py:1552-1567,1737-1752,2087-2098`
- [ ] B05：灵敏度以两个 s8、0.1 单位下发，±100 原始值边界正确，无伪读回。`serial_page.py:1069-1088,2099-2104`
- [ ] B06：曲线数字转换、-1.00 dB 上限、min/max/K 校验和全部错误文案一致。`serial_page.py:1569-1614`
- [ ] B07：预览的 101 点、对数/线性插值、0/-70 显示边界和刻度正确。`serial_page.py:1616-1735`
- [ ] B08：通用发送在升级、产测、未连接、解析失败、写失败时返回 False 并给对应日志。`serial_page.py:3270-3291`

### 16.3 动作、串口与进入

- [ ] C01：所有录音动作后台执行，动作锁非阻塞且冲突不排队，busy/error 成对行为正确。`audio_record_controller.py:282-324`
- [ ] C02：进入前检查串口连接及五类冲突任务，能停止旧循环并最多等 1 秒。`serial_page.py:1782-1818`
- [ ] C03：录音连接/busy 时手动 AT 和循环发送被阻止；普通音频滑条不被额外误禁用。`serial_page.py:3888-3958,1522-1567`
- [ ] C04：进入严格按 `0FEE/01 → 8FEE → /ws → configure`；重复持有 WS 时不重复推进设备。`audio_record_controller.py:403-453,925-955`
- [ ] C05：开启两轮、每轮 10 秒、首轮后间隔 1.5 秒；只对超时重试。`audio_record_controller.py:414-432`
- [ ] C06：8FEE 必须恰好 8 字节，并拒绝 result≠0、enabled≠1、0.0.0.0、port=0。`audio_record_controller.py:455-492`
- [ ] C07：AT waiter 先注册后发送、容量 1、结束删除；串口回包由 reader 投递，不阻塞 reader。`audio_record_controller.py:327-382`；`serial_page.py:2763-2790`
- [ ] C08：音频页没有 SSID/密码控件或密码下发；热点固定显示 test1。`audio_record_controller.py:403-440`；`serial_page.py:1102-1132`
- [ ] C09：进入失败后清理、清 endpoint、显示连接失败并保留原始错误。`audio_record_controller.py:442-453`

### 16.4 WS RPC 与裸 PCM

- [ ] D01：WS URL、5 秒建链、0.5 秒 recv、守护 reader/PCM 线程行为正确。`audio_record_controller.py:551-582`
- [ ] D02：RPC 为紧凑 JSON，含 32 位 request_id/command/params，发送有锁，结束清 pending。`audio_record_controller.py:855-904`
- [ ] D03：response 五字段和布尔 ok 校验完整；只有 request_id+command 双匹配才唤醒。`audio_record_controller.py:771-853`
- [ ] D04：configure 六项参数为 16000/16/4/mic_gain34/MRNN/mode1或2，不带 volume。`audio_record_controller.py:906-923`
- [ ] D05：进入只发 configure 而不多发 enter_recording；start/stop/exit/playback 命令名和超时符合第 7.3 节。`audio_record_controller.py:925-1058,1453-1505`
- [ ] D06：stats 两种形态均可读，sequence 来自 upFrames-1，gaps 来自设备 sequenceGaps。`audio_record_controller.py:787-813`
- [ ] D07：二进制直接是四声道小端裸 PCM；没有 RPCM magic 剥离或包内序号解析。`audio_record_controller.py:735-739,1124-1155`；`svc_audio_record.c:503-568`
- [ ] D08：空包和非 8 字节对齐包计不完整；不错误地把“仅 2048 字节”写成 PC 通用包长校验。`audio_record_controller.py:1124-1145`
- [ ] D09：每组 8 字节只保留 CH0/CH1 四字节，输出恰为输入一半，写文件和统计都用该双声道数据。`audio_record_controller.py:1146-1192`
- [ ] D10：非 response 的 completed/stopped/error 会关 HTTP；其它事件和响应仍更新设备状态。`audio_record_controller.py:771-853`

### 16.5 WAV 录制、指标与完整性

- [ ] E01：开始顺序包含 configure→开 WAV→recording=True→重启 PCM consumer→start RPC。`audio_record_controller.py:957-989`
- [ ] E02：开始失败会丢弃待处理 PCM 并以“启动失败”关 WAV，不发布录音成功。`audio_record_controller.py:980-988`
- [ ] E03：保存目录、毫秒文件名、两种后缀和 16k/16bit/双声道 WAV 头正确。`audio_record_controller.py:61-66,1061-1086`；`serial_page.py:288-294`
- [ ] E04：正常停止按 RPC→force 指标→flush PCM→清 recording→关 WAV→完整性事件的顺序。`audio_record_controller.py:991-1012`
- [ ] E05：peak/RMS/clip、frames/pcm_bytes/channel_samples 的口径符合第 10.1/10.2 节，clip 阈值为 32767。`audio_record_controller.py:1168-1250`
- [ ] E06：普通指标 250ms 节流，停止强制一次；seconds 除以 64000，rate 为全程平均。`audio_record_controller.py:1194-1250`
- [ ] E07：完整性六项条件缺一不可，异常断线会标 aborted，空 WAV 不会标完整。`audio_record_controller.py:749-760,1252-1268`
- [ ] E08：指标三行文本、序号占位、文件完整/不完整后缀和录音状态括号文案一致。`serial_page.py:1953-2019`
- [ ] E09：WAV 写入/关闭有锁，失败计不完整并给规定错误；file_closed 携带原因和完整性。`audio_record_controller.py:1156-1167,1270-1295`
- [ ] E10：连续多轮录音时每轮重建 PCM consumer 并清零统计，不沿用上一轮 WAV writer。`audio_record_controller.py:978-979,1061-1122`

### 16.6 WAV 选择、转换与 HTTP 播放

- [ ] F01：仅接受未压缩 PCM、单声道、16 bit、正采样率；四条拒绝文案逐字一致。`audio_record_controller.py:1298-1336`
- [ ] F02：源路径与 playback 路径分离；非 16k 才转换；源文件永不删除。`audio_record_controller.py:1338-1356,1422-1451`
- [ ] F03：重采样目标数量、线性插值、大小端处理、临时文件前缀/后缀和输出 WAV 参数一致。`audio_record_controller.py:1358-1420`
- [ ] F04：选择成功显示源时长和源采样率，转换时追加 `→16kHz`；播放中禁止换文件。`audio_record_controller.py:1432-1451`；`serial_page.py:2046-2059`
- [ ] F05：播放三项前置检查、10 秒 start_playback 超时、失败关 HTTP 均实现。`audio_record_controller.py:1453-1490`
- [ ] F06：HTTP 绑定 0.0.0.0 随机端口、每轮随机 32hex `.wav` 路径、http_bytes 清零。`audio_record_controller.py:1507-1535`
- [ ] F07：UDP 路由探测用设备 IP 端口 9 且不发送业务数据；空/127 地址拒绝。`audio_record_controller.py:1537-1558`
- [ ] F08：GET 仅允许当前精确路径，200 头三项正确，64KiB 分块，404/断连行为正确，无任意文件访问。`audio_record_controller.py:69-121`
- [ ] F09：loop 转布尔并放入 RPC，播放状态正确区分正在播放/循环播放/已停止。`audio_record_controller.py:1479-1490,1492-1505`；`serial_page.py:2060-2072`
- [ ] F10：停止播放无论 RPC 成败都关 HTTP；临时转换文件只在新选择和 shutdown 时清理。`audio_record_controller.py:1338-1356,1492-1505,1654-1675`

### 16.7 停止、断线、队列与清理

- [ ] G01：只有本轮确实开启服务才发 `0FEE/00`；关闭响应严格校验 result=0/enabled=0。`audio_record_controller.py:494-518`
- [ ] G02：发起关闭时设置 3 秒设备重启保护，下一次进入前等待；不会把普通关闭误变成无条件重启设备。`audio_record_controller.py:384-401,507-515`；`at_factory.c:463-476`
- [ ] G03：退出先停录音、再 exit_recording、再 2 秒 AT 关闭，最终本地清理，错误优先级符合第 13.2 节。`audio_record_controller.py:1014-1058`
- [ ] G04：有序清理按 stop_playback/stop_recording/exit_recording，每项 1.5 秒且失败继续。`audio_record_controller.py:1582-1603`
- [ ] G05：WS 断线只清自己代次，唤醒 pending、flush PCM、关 WAV/HTTP；录音中断不能标完整。`audio_record_controller.py:708-769`
- [ ] G06：串口掉线会关 WS、清 endpoint、显示 ESP32 已离线/已断开；pending 不悬挂。`audio_record_controller.py:1605-1652`；`serial_page.py:2892-2905`
- [ ] G07（现状边界）：不得声称串口掉线入口还会主动关 HTTP 或发 `0FEE/00`；当前源码没有这些调用。`audio_record_controller.py:1605-1652`
- [ ] G08：程序 shutdown 尽力有序清理和关闭服务，最终关 WS/HTTP 并删临时 WAV。`audio_record_controller.py:1654-1675`；`serial_page.py:3067-3084`
- [ ] G09：PCM 队列容量 512、WS reader 非阻塞入队、满则计不完整；落盘/RMS 只在独立 consumer。`audio_record_controller.py:45-46,610-664`
- [ ] G10：PCM flush/discard、0.1 秒取队列、5 秒 join、WS/HTTP 1 秒 join 和清残留队列行为正确。`audio_record_controller.py:626-706,1560-1579,1605-1638`
- [ ] G11：AT/RPC waiter 容量 1；UI 队列为无界且只由 Tk 主线程消费；普通 AT 状态仅三项入队。`audio_record_controller.py:327-382,855-904`；`serial_page.py:1925-2117,2788-2790`
- [ ] G12：所有规定错误均进入 UI 设备区并带 `错误：` 前缀；连接/录音/文件/播放状态不被无关事件误改。`serial_page.py:1925-2080`

## 17. 联调时必须分开的证据

- AT 成功只看匹配 `0x8FEE` 的八字节内容和 result/enabled/IP/port，不以串口仍有日志代替服务就绪。`audio_record_controller.py:455-492`
- RPC 成功只看同 request_id、同 command、完整 response 且 `ok=True`，不以任意 event 代替。`audio_record_controller.py:829-904`
- 文件“已创建”“正在写入”“正常停止”“完整”是不同结论；完整必须满足第 10.3 节全部条件。`audio_record_controller.py:1061-1122,1252-1295`
- 设备 queueDrops/wsErrors 与 PC incomplete 是不同层级证据，不能相互替代。`audio_record_controller.py:610-625,795-813,1234-1250`
- HTTP 服务已监听、RPC 已接受、设备已下载、设备已播放/完成也是不同状态；当前 Python 只统计 HTTP 写出的字节，并不由此单独证明设备播放成功。`audio_record_controller.py:69-108,1473-1490`
