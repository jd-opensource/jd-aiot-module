# JOYTOOL 串口监视、收发、命令表、日志、编译烧录与产测验收表

> 事实源：当前 Python 源码 `tools/joytool/serial_page.py`、`tools/joytool/logview.py`、`tools/joytool/commands.json`，以及必要的 `tools/joytool/main.py`。本表只记录这些文件中可定位的当前行为，不以 README 代替源码，也不把文末“疑似旧缺陷”擅自改成新需求。
>
> 范围：监视页、串口收发、命令表、日志文件、过滤/搜索/选择/复制、自动重连、编译/烧录、产测；音频、MCU XModem、US673 升级只在其状态影响上述功能的互斥时提及。
>
> 术语：“逻辑行”是串口按 `\n` 拆出的原始行；“折行段”是逻辑行按视口宽度显示时的片段；“MON”是工具自身提示，不是设备文本日志。

## 1. 全局常量与默认状态

| 验收项 | 当前行为、原文案或常量 | 依据 |
|---|---|---|
| 串口识别 | 自动优先选择首个 `VID=0x303A` 的端口；默认波特率 `115200`。下拉预置 `115200 / 74880 / 230400 / 460800 / 921600`，波特率框可编辑。 | `tools/joytool/serial_page.py:45-46`, `tools/joytool/serial_page.py:304-313`, `tools/joytool/serial_page.py:2166-2175` |
| 主队列节拍 | 每拍最多处理 `2000` 个事件；有事件时隔 `20ms`，无事件但有活动任务时 `100ms`，完全空闲时 `200ms`。 | `tools/joytool/serial_page.py:49`, `tools/joytool/serial_page.py:56-58`, `tools/joytool/serial_page.py:2823-2880` |
| 状态与空闲 | 全局状态栏最多每 `0.5s` 刷新；已连接但连续 `30s` 没有文本日志时提示等待；打开串口失败后每隔 `1.0s` 重试。 | `tools/joytool/serial_page.py:59-61`, `tools/joytool/serial_page.py:2862-2866` |
| 搜索 | 键入后防抖 `200ms`；搜索不区分大小写。 | `tools/joytool/serial_page.py:108-110`, `tools/joytool/serial_page.py:2936-2944`, `tools/joytool/logview.py:154-165` |
| 日志文件轮转 | 当前文件达到 `20 * 1024 * 1024` 字节后轮转，`backupCount=10`，即当前文件加最多 10 个备份。 | `tools/joytool/serial_page.py:47-48`, `tools/joytool/serial_page.py:2569-2571` |
| 日志虚拟列表 | `TICK_MS=30`，每拍最多接收 `4000` 条 pending 逻辑行；最小行高 `18px`；折行缓存 `2048` 条逻辑行；resize 防抖 `40ms`。 | `tools/joytool/logview.py:30-35`, `tools/joytool/logview.py:393-420`, `tools/joytool/logview.py:441-452`, `tools/joytool/logview.py:468-500` |
| 初始开关 | 等级 `V` 默认不选，`D/I/W/E/RAW` 默认选；自动滚动开、连接时复位关、仅匹配关；自由发送 `HEX` 开、`加\r\n` 关；编辑行默认延时 `1000ms`。 | `tools/joytool/serial_page.py:582-607` |
| 工程工具 | 固定 dot-source `C:\Espressif\tools\Microsoft.v5.5.4.PowerShell_profile.ps1`；操作名为 `编译 / 烧录 / 编译+烧录`。 | `tools/joytool/serial_page.py:199-202`, `tools/joytool/serial_page.py:3132-3138` |

## 2. 监视页布局、连接与自动重连验收表

| 编号 | 功能与交互验收点 | 原文案、异常路径与互斥 | 准确依据 |
|---|---|---|---|
| M-01 | 首屏为“监视”；顶部另有“产测 / 音频 / MCU 升级 / 升级”。监视页立即构建，其余页按需构建；循环时标签栏右端出现全局“停止循环”。 | 子页切换只隐藏/显示，不重建运行状态。 | `tools/joytool/serial_page.py:621-651`, `tools/joytool/serial_page.py:670-719` |
| M-02 | 监视页下方为设置区，上方日志区吃剩余高度；日志与发送面板水平分栏，默认比例 `0.56`，最小宽度分别 `340 / 520`。 | 发送面板默认隐藏，日志独占。 | `tools/joytool/serial_page.py:2120-2149` |
| M-03 | 设备卡有“端口 / 刷新 / 波特率 / 连接 / 连接时复位”，第二行有“工程目录 / 选择目录 / 编译 / 烧录 / 编译+烧录”，第三行有“日志文件 / 复制”。 | 日志路径框只读，但可横向滚动、拖选和复制；工程目录提示“留空使用默认工程目录”。 | `tools/joytool/serial_page.py:2151-2221` |
| M-04 | 过滤卡有“显示等级”、`V/D/I/W/E/RAW` 单字母 Chip、“搜索”、匹配数、“上 / 下”；日志卡有“日志输出 / 暂停 / 清屏 / 打开日志 / 显示发送面板 / 仅匹配 / 自动滚动”。 | 等级 Chip 悬停显示 `VERBOSE/DEBUG/INFO/WARN/ERROR/RAW`。 | `tools/joytool/serial_page.py:2223-2254`, `tools/joytool/serial_page.py:2258-2313` |
| M-05 | 启动和点“刷新”均枚举端口；存在 `0x303A` 时强制选中它，否则仅在下拉当前为空时选列表首个。 | 当前框已有非空值且列表刷新后，不主动改写该值。 | `tools/joytool/serial_page.py:610-612`, `tools/joytool/serial_page.py:2502-2511` |
| M-06 | 点“连接”先读端口和波特率；未选端口不写日志、不启动线程；波特率非整数时静默回退 `115200`。 | 未选端口：全局状态 `!! 未选择端口`。 | `tools/joytool/serial_page.py:2514-2537` |
| M-07 | 合法启动时先创建本次日志文件，再置 `active=True`、清停止标志并启动 reader；按钮立即变“断开”。 | 端口实际打开是 reader 后续异步完成；等待端口期间也处于“已启动监视”。 | `tools/joytool/serial_page.py:2520-2537`, `tools/joytool/serial_page.py:2652-2668` |
| M-08 | 打开串口使用 `timeout=0.2s`，打开前设置 `dtr=False`、`rts=False`，默认连接/断开都不主动复位。 | 勾选“连接时复位”后，每一次成功打开（包括自动重连）都会执行复位序列。 | `tools/joytool/serial_page.py:2596-2611`, `tools/joytool/serial_page.py:2657-2663` |
| M-09 | 原生 USB-Serial/JTAG 复位：DTR 始终 False，RTS 拉低/释放注释语义下各等待 `0.1s`，并重复设置 RTS 以兼容 Windows；普通 USB-UART 桥为 DTR False、RTS True，等 `0.1s`，再 RTS False，等 `0.05s`。 | 按当前端口枚举到的 VID 选择序列；目标是正常启动而不是下载模式。 | `tools/joytool/serial_page.py:2613-2641` |
| M-10 | reader 有数据时先取 `in_waiting` 并一次读完；空闲时只 `read(1)` 短阻塞，避免 `read(4096)` 等满或白等超时。 | 串口读异常：尝试 close、置 `ser=None`、退出透传解析、清透传缓冲并投 `disconnected`，随后继续重连循环。 | `tools/joytool/serial_page.py:2652-2686` |
| M-11 | 打开失败时每 `1s` 重试，可被停止标志按约 `0.1s` 粒度打断；每轮等待只提示一次，成功打开后重置该提示状态。 | 首次等待：`… 等待设备 {port} 上线 (插入/上电即自动连接)`；成功：`=== 已连接 {port} @ {baud} ===`。 | `tools/joytool/serial_page.py:2643-2649`, `tools/joytool/serial_page.py:2652-2668`, `tools/joytool/serial_page.py:2892-2905` |
| M-12 | 设备掉线/拔出后保持 `active=True`，自动等待并重连；用户点“断开”才退出重连。 | 掉线：`=== 工具已断开连接 (设备掉线/拔出), 正在等待重连… ===`。 | `tools/joytool/serial_page.py:2676-2686`, `tools/joytool/serial_page.py:2898-2905` |
| M-13 | 手动停止会取消正在运行的产测、置停止标志、最多 join reader `1.5s`、关闭串口、按钮恢复“连接”、关闭日志文件。 | 固定提示 `=== 已停止监视 ===`；串口 close 和日志 close 异常被忽略。 | `tools/joytool/serial_page.py:2539-2557` |
| M-14 | 已连接但 `30s` 无新文本行时，提示一次 `… 等待日志打印 (设备已连接, 暂无输出)`；新文本行或新连接事件重新计时。 | AT 回包和工具提示本身不重置这个计时，详见疑似缺陷 D-08。 | `tools/joytool/serial_page.py:2862-2866`, `tools/joytool/serial_page.py:2882-2905` |
| M-15 | 状态栏显示 `未连接`、`● 已连接 {port}@{baud}` 或 `◐ 等待 {port} 重连…`，并拼接 `↓ N 行 · 显示 M`、日志文件名/KB、暂停标记。主窗口全局状态栏高 `26px`、贴底横跨窗口。 | 本页未映射时不抢全局状态栏；文件大小最多每秒 stat 一次；暂停显示 `⏸ 已暂停`。 | `tools/joytool/serial_page.py:3011-3039`, `tools/joytool/main.py:630-638`, `tools/joytool/main.py:806-822` |
| M-16 | 空日志区中央显示 `尚未连接设备 · 连接后这里显示串口日志`；`logview.total==0` 时显示，有逻辑行后隐藏，清屏后再显示。 | 文案不随“已连接但无日志”或“离线加载后清空”改变。 | `tools/joytool/serial_page.py:2307-2313`, `tools/joytool/serial_page.py:3041-3056` |
| M-17 | 点“暂停”仅暂停向视图追加；串口读取、文本落盘、RX 计数和暂停缓冲继续。按钮变“继续”，恢复时批量补入缓冲。 | 暂停期间所有文本和 MON 都进入 `_paused_buffer`，不是丢弃。 | `tools/joytool/serial_page.py:2755-2761`, `tools/joytool/serial_page.py:2882-2890`, `tools/joytool/serial_page.py:2907-2915`, `tools/joytool/serial_page.py:2964-2971` |
| M-18 | “清屏”只清虚拟列表和暂停缓冲，并刷新匹配数；不断开串口、不删除日志文件、不重置 `rx_count`、不清自定义数字高亮。 | 后续串口行仍继续追加。 | `tools/joytool/serial_page.py:2973-2976`, `tools/joytool/logview.py:134-146`, `tools/joytool/logview.py:803-825` |
| M-19 | 展开发送面板时，窗口宽 `<1200px` 且导航栏可见，会先收起导航；窗口缩窄也有同样联动。 | 循环发送中禁止隐藏发送面板，日志提示 `!! 循环发送中，请先停止循环`；若展开导航会迫使它隐藏，则导航展开被取消。 | `tools/joytool/serial_page.py:2364-2394`, `tools/joytool/serial_page.py:3058-3065`, `tools/joytool/main.py:683-719` |

## 3. 串口接收、混合流与 AT 回包验收表

### 3.1 字节流和文本行

| 编号 | 功能与协议验收点 | 异常路径/隐藏细节 | 准确依据 |
|---|---|---|---|
| R-01 | 非透传时，同一 USB 流同时拆文本日志与二进制 AT 帧；AT 签名为 `41 54 00 01`，其后是 `aid(2B BE) / plen(2B BE) / payload / checksum(1B)`。 | 总帧长 `9+plen`；`plen<=512`；checksum 为除校验字节外全部字节求和 `&0xFF`。 | `tools/joytool/serial_page.py:2693-2696`, `tools/joytool/serial_page.py:2713-2736` |
| R-02 | 用签名、长度上限、checksum 三重确认帧；checksum 不符时从下一字节继续找签名，不完整可信帧留待后续字节。 | 文本中出现 `AT` 本身不足以判帧。 | `tools/joytool/serial_page.py:2713-2736` |
| R-03 | 找到帧时，帧前文本只吐完整 `\n` 行；被帧截开的半行会保留，并与帧后文本重新拼成同一逻辑行。 | 这是防止长日志被 AT 回包腰斩成多行的必需行为。 | `tools/joytool/serial_page.py:2697-2711` |
| R-04 | 没有 AT 帧时按 `\n` 切行，末尾无换行残段留到下一轮；每行 UTF-8 `errors="replace"` 解码，去掉末尾 `\r`。 | `_flush_text_lines(..., force=True)` 虽存在，但当前 reader 路径未用 force 强吐残行。 | `tools/joytool/serial_page.py:2697-2711`, `tools/joytool/serial_page.py:2738-2756` |
| R-05 | 仅移除 SGR ANSI 色码，正则 `\x1b\[[0-9;]*m`；显示文本不附加工具时间戳。 | 当前文件日志另行加 `[HH:MM:SS.mmm]`，所以视图与文件内容不完全同形。 | `tools/joytool/serial_page.py:255-259`, `tools/joytool/serial_page.py:2755-2761` |
| R-06 | 等级依次识别行首 `[V/D/I/W/E][`、`V/D/I/W/E [`、`V/D/I/W/E (数字)`；都不匹配为 `RAW`。解析等级只决定颜色，工具不会再给显示行另加一个等级字母前缀。 | 识别均锚定行首；工具时间戳前缀会影响离线回放的等级，见 D-07。 | `tools/joytool/serial_page.py:255-259`, `tools/joytool/serial_page.py:316-327`, `tools/joytool/logview.py:648-655` |
| R-07 | 文本行在 reader 中立即写当前日志文件，再投主队列；主线程解析等级、增加 `rx_count` 并追加/暂停缓冲。 | `rx_count` 不统计 AT 回包和普通 MON；离线加载行却会累加，见 L-07。 | `tools/joytool/serial_page.py:2755-2761`, `tools/joytool/serial_page.py:2828-2830`, `tools/joytool/serial_page.py:2882-2890` |
| R-08 | 每拍主队列最多消费 `2000` 项，余量下一拍继续；虚拟列表自己的 pending 每 `30ms` 最多消化 `4000` 行，空闲时停止 after 唤醒。 | 两层缓冲均不按最大日志行数截断，原始逻辑行全量留内存。 | `tools/joytool/serial_page.py:2823-2880`, `tools/joytool/logview.py:441-500` |

### 3.2 AT 回包显示与解码

| 编号 | 功能与协议验收点 | 原文案/异常路径 | 准确依据 |
|---|---|---|---|
| A-01 | 完整 AT 帧先交给录音控制器，再按命令表响应规格解码，并生成 MON 行；产测运行时另投 `(aid,payload)`，指定音频 aid 另投音频队列。 | 显示格式：`DEV-RX> {大写空格HEX}  \| 0x{aid:04X} {可选名称} len={plen} = {可选detail}`。 | `tools/joytool/serial_page.py:2763-2790` |
| A-02 | 请求 aid 从 HEX 数据字节 `[4:6]` 取大端；必须 HEX、至少 8 字节且前缀严格 `41 54 00 01`；响应映射 aid 为请求 `aid \| 0x8000`。 | 非 AT、非法 HEX 或缺 `fmt` 的命令不进入命名响应表。 | `tools/joytool/serial_page.py:330-342`, `tools/joytool/serial_page.py:3210-3241` |
| A-03 | 名称优先 `response_label`，否则 `label`；同一响应 aid 对应不同名称时名称置空，只显示 aid；后写条目的 `fmt` 覆盖同 aid 旧值。 | `response_label` 可让多条同类命令共用名称，例如录音测试。 | `tools/joytool/serial_page.py:3210-3241`, `tools/joytool/commands.json:324-339` |
| A-04 | `str`：ASCII replace 解码并加双引号；`u8/u16/u32`：字节足够时按大端转十进制；`raw`：大写空格 HEX。 | 数字宽度不足时不报错，落到 auto 规则。 | `tools/joytool/serial_page.py:345-388` |
| A-05 | `status` 首字节：`00→OK`、`FF→FAIL`、`01→BAD_ARG`，其余 `0xXX`。 | 仅首字节参与状态映射。 | `tools/joytool/serial_page.py:363-364` |
| A-06 | `audio_test` 仅当 payload 恰好 8 字节时解析：`result={...}, enabled={b1}, ws={b2..b5点分IP}:{b6..b7大端端口}`。 | result：`0 OK / 1 BAD_ARG / 2 BUSY / 3 NO_NETWORK / 4 START_FAIL / 5 CLEANUP_FAIL`；其他长度落 auto。 | `tools/joytool/serial_page.py:365-380` |
| A-07 | auto：非空且全部字节在 `32..126` 时显示 ASCII 双引号串；长度 `1/2/4` 时显示 `0x{HEX} ({大端十进制})`；其他为大写空格 HEX。 | `plen==0` 时不追加 ` = detail`。 | `tools/joytool/serial_page.py:381-388`, `tools/joytool/serial_page.py:2780-2784` |
| A-08 | DEV-RX 属于 MON，因此写文件时带 `>>>` 且始终显示，不受等级/“仅匹配”隐藏。 | PC-TX、编译输出和工具提示同样走 MON。 | `tools/joytool/serial_page.py:2781-2784`, `tools/joytool/serial_page.py:2831-2834`, `tools/joytool/serial_page.py:2907-2915`, `tools/joytool/logview.py:483-498` |

## 4. 日志文件、离线加载、复制与状态验收表

| 编号 | 功能与交互验收点 | 原文案/异常路径/隐藏细节 | 准确依据 |
|---|---|---|---|
| L-01 | 源码模式 `app_dir()` 为脚本目录，PyInstaller 为 exe 所在目录；日志目录是其下 `logs`，每次点“连接”创建 `serial-YYYYMMDD-HHMMSS.log`。 | 即使端口尚未打开，也已创建本次文件；重连同一 active 会话不另建文件。 | `tools/joytool/serial_page.py:288-301`, `tools/joytool/serial_page.py:2532-2536`, `tools/joytool/serial_page.py:2559-2577` |
| L-02 | 使用固定 logger 名 `serial-monitor`，先关闭并移除旧 handler，再建 UTF-8 `RotatingFileHandler`，格式仅 `%(message)s`，不向根 logger 传播。 | 手动断开或烧录前断开会释放 Windows 文件句柄。 | `tools/joytool/serial_page.py:2559-2594` |
| L-03 | 设备文本写文件为 `[HH:MM:SS.mmm] {原始行}`；MON 写为 `[HH:MM:SS.mmm] >>> {msg}`。 | 因 DEV-RX/PC-TX/编译输出均走 MON，它们在文件中均有 `>>>`；屏幕不显示时间戳和 `>>>`。 | `tools/joytool/serial_page.py:269-274`, `tools/joytool/serial_page.py:2755-2761`, `tools/joytool/serial_page.py:2907-2915` |
| L-04 | 暂停只影响屏幕，不影响文本和 MON 落盘；清屏不清文件；自动重连继续写同文件。 | 烧录前 `_stop()` 会关文件，因此烧录断开期间的子进程输出只进 MON 视图，直到结束后重连再开新文件。 | `tools/joytool/serial_page.py:2539-2557`, `tools/joytool/serial_page.py:2755-2761`, `tools/joytool/serial_page.py:2907-2915`, `tools/joytool/serial_page.py:3123-3127` |
| L-05 | 停止后日志路径输入框恢复 `未在记录日志 (连接串口后自动生成)`，但 `self.log_path` 本身保留最后路径。 | 状态栏也仍可能按这个保留路径显示最后文件名；复制行为见 L-08 与 D-12。 | `tools/joytool/serial_page.py:2579-2594`, `tools/joytool/serial_page.py:3030-3034` |
| L-06 | “打开日志”不是调用系统打开当前文件，而是可多选 `.log/.txt/任意文件` 并后台读入当前虚拟列表；允许反复加载同一文件。 | 文件对话框标题：`选择日志文件 (可多选, 可重复加载)`。 | `tools/joytool/serial_page.py:2979-2987` |
| L-07 | 离线文件按 UTF-8 replace 一次性 `read().splitlines()`；每行去末尾 `\r`、重新解析等级后投 `LOADLOG`，原文本不改、不加新时间戳。 | 加载行会增加 `rx_count`；失败继续下一文件：`!! 打开日志失败 {path}: {e}`；成功：`▤ 已读取 {basename} ({N} 行)`。加载内容本身不另写当前串口日志，成功/失败 MON 会写。 | `tools/joytool/serial_page.py:2848-2854`, `tools/joytool/serial_page.py:2989-2999` |
| L-08 | “复制”复制 `self.log_path` 到系统剪贴板并写全局状态；从未设置路径时提示 `!! 当前未在记录日志`。 | 成功状态：`已复制日志路径: {path}`；停止后仍复制最后路径，是否预期见 D-12。 | `tools/joytool/serial_page.py:3001-3009` |
| L-09 | 日志状态大小只统计当前 `log_path` 文件，按 `size/1024` 取整到 `0` 位小数显示 `KB`，不含轮转备份总量。 | 文件不存在时按 0；`os.path.getsize` 没有其他异常兜底。 | `tools/joytool/serial_page.py:3030-3034` |
| L-10 | 关窗时主窗口逐页调用 `shutdown`；串口页清循环标志、关闭录音资源、取消并关闭 XModem 第二路串口，再 `_stop()` 主串口。 | 各页面 shutdown 异常被主窗口忽略后继续销毁；编译子进程和 US673 取消的缺口见 D-14。 | `tools/joytool/serial_page.py:3067-3084`, `tools/joytool/main.py:770-792` |

## 5. 过滤、搜索、滚动、选择、复制与数字高亮验收表

| 编号 | 功能与交互验收点 | 原文案/异常路径/隐藏细节 | 准确依据 |
|---|---|---|---|
| V-01 | 等级过滤使用选中的集合；默认隐藏 V；MON 永远可见，不受等级集合影响。 | 全部等级取消时仍能看到 MON。 | `tools/joytool/serial_page.py:2315-2325`, `tools/joytool/serial_page.py:2918-2924`, `tools/joytool/logview.py:483-489`, `tools/joytool/logview.py:502-513` |
| V-02 | 搜索词在主页面先 `strip()`，再小写匹配；“仅匹配”开启且词非空时才隐藏不匹配普通行，MON 仍显示。 | 仅匹配关闭时，搜索用于匹配统计和导航，不过滤普通行。 | `tools/joytool/serial_page.py:2918-2924`, `tools/joytool/logview.py:154-172`, `tools/joytool/logview.py:502-513` |
| V-03 | 搜索输入键释放后 `200ms` 应用；每次应用都重建匹配集并把当前游标复位。只有等级或“实际用于过滤的搜索词”变化才重建可见集合、清选择并回顶部；若此前自动滚动且位于底部则保持底部。 | 仅导航模式下改搜索词不会清选择或重置滚动位置；回车直接导航不会先强制 flush 防抖，见 D-11。 | `tools/joytool/serial_page.py:2936-2958`, `tools/joytool/logview.py:154-188`, `tools/joytool/logview.py:502-528` |
| V-04 | 匹配计数按“可见逻辑行”而不是出现次数：一行含多次只计一项；上/下按方向循环，当前项移到约视口中央。 | 定位折行段用该行第一次 `.find(term)`；结果显示 `{当前1起}/{匹配行数}`，无结果显示 `0/0`。 | `tools/joytool/logview.py:174-196`, `tools/joytool/logview.py:518-528`, `tools/joytool/serial_page.py:2926-2929`, `tools/joytool/serial_page.py:2949-2958` |
| V-05 | 上/下按钮或搜索框 Enter 导航时关闭实际自动滚动，避免新日志把视图拉走。 | 只重绘当前匹配整行背景 `SEARCH_BG`，不是给每次搜索出现分别涂前景；数字高亮是另一套机制。 | `tools/joytool/serial_page.py:2242-2254`, `tools/joytool/serial_page.py:2949-2958`, `tools/joytool/logview.py:610-655` |
| V-06 | 自动滚动打开时 `set_autoscroll(True)` 立即到底；新 pending 行消化后总是跟随底部。手动滚轮/滚动条不会自动关闭此开关。 | 搜索导航是显式关闭自动滚动的例外。 | `tools/joytool/logview.py:198-201`, `tools/joytool/logview.py:468-500`, `tools/joytool/serial_page.py:2961-2962` |
| V-07 | 滚轮每次滚动 3 个折行段；PageUp/PageDown 滚动一个视口；Home/End 到顶/底；外接细滚动条支持 moveto、units 和 pages。 | 折行段不是固定等同原始逻辑行。 | `tools/joytool/logview.py:88-106`, `tools/joytool/logview.py:247-280`, `tools/joytool/logview.py:680-700` |
| V-08 | 鼠标按下获得焦点并开始字符选择，拖动支持跨折行、跨逻辑行；越出上下边时钳到当前视口首/尾，不另起自动滚动定时器。 | 双击选中 `[alnum_]` 连续词，其他字符选单字符；空行不选。 | `tools/joytool/logview.py:703-777` |
| V-09 | Ctrl+A 选择全部“当前可见”逻辑行；Ctrl+C 复制选择；复制内容按原始逻辑行以 `\n` 连接，不含等级字母、工具时间戳或屏幕折行。快捷键绑定在日志 Canvas，通常先鼠标点击使其获得焦点。 | 无实际选区时复制不改剪贴板；过滤隐藏的行不进 Ctrl+A。 | `tools/joytool/logview.py:88-106`, `tools/joytool/logview.py:723-731`, `tools/joytool/logview.py:779-801`, `tools/joytool/logview.py:827-832` |
| V-10 | 数字主键盘/小键盘 `1..9` 把当前选中文本赋给对应颜色槽；同槽同文本再次按会取消；无有效选择时按该数字清该槽；`0` 清全部九槽。 | 默认色：`1 #ffd54f, 2 #4dd0e1, 3 #81c784, 4 #ffb74d, 5 #f48fb1, 6 #b39ddb, 7 #e57373, 8 #dce775, 9 #64b5f6`，高亮文字黑色。 | `tools/joytool/logview.py:36-39`, `tools/joytool/logview.py:98-102`, `tools/joytool/logview.py:803-825` |
| V-11 | 数字高亮区分大小写并标记所有出现；可选多行文本，跨“当前可见且相邻”的逻辑行匹配：首行后缀、末行前缀、中间行全文相等。 | 这与搜索的大小写不敏感不同；清屏不会清数字高亮，0 才显式清空。 | `tools/joytool/logview.py:559-597`, `tools/joytool/logview.py:807-825`, `tools/joytool/logview.py:134-146` |
| V-12 | 显示按字符像素宽度折行，Tab 以 4 个空格测量/显示，逻辑行内嵌 `\n` 也分段；仅缓存最近 `2048` 条折行结果，选择/搜索/复制始终基于原始逻辑行。 | 原始日志全量保存，视口只画可见折行段。 | `tools/joytool/logview.py:3-23`, `tools/joytool/logview.py:283-327`, `tools/joytool/logview.py:530-557` |
| V-13 | resize 后若宽变化会清折行缓存；不在底部时尽量按原字符偏移定位顶部，自动滚动且原在底部时重新贴底。 | resize 应用延迟 `40ms`。 | `tools/joytool/logview.py:393-420` |

## 6. 自由发送、命令行发送与循环发送验收表

| 编号 | 功能与交互验收点 | 原文案/超时/互斥/异常路径 | 准确依据 |
|---|---|---|---|
| S-01 | 自由发送区含“串口发送”、输入框、`HEX`、`加\r\n`、发送；Enter 等同点发送。命令行编辑区可“发送本行”。 | 自由发送默认 HEX；CRLF 仅作用于非 HEX 文本。 | `tools/joytool/serial_page.py:3293-3322`, `tools/joytool/serial_page.py:3357-3378` |
| S-02 | HEX 解析先删除所有空白和逗号；空数据报 `空数据`，奇数位报 `HEX 位数为奇数`，再由 `bytes.fromhex` 校验字符。 | 统一失败：`!! 数据解析失败: {e}  [{原始data}]`，不写串口。 | `tools/joytool/serial_page.py:3257-3268`, `tools/joytool/serial_page.py:3280-3284` |
| S-03 | 非 HEX 按 UTF-8 编码，可追加真实 `\r\n`；空文本没有像 HEX 一样的非空校验。 | 文本 TX 日志显示原始 `data_str`，不显示追加的 CRLF，也不显示 UTF-8 HEX。 | `tools/joytool/serial_page.py:3265-3268`, `tools/joytool/serial_page.py:3290-3291` |
| S-04 | 所有普通 `_tx` 先拒绝 US673 烧录和产测，再要求 `ser && connected`；解析成功后才 `ser.write`。 | 分别为 `!! US673 串口烧录进行中, 暂停其它发送`、`!! 产测进行中, 暂停其它发送`、`!! 未连接, 无法发送`；写异常 `!! 发送失败: {e}`。 | `tools/joytool/serial_page.py:3270-3291` |
| S-05 | HEX 成功显示 `PC-TX> {大写空格HEX}`；文本成功显示 `PC-TX> {原文本}`，均经队列成为 MON 并可落盘。 | `_tx` 返回 bool，但自由发送和单行发送 UI 不根据返回值再弹窗。 | `tools/joytool/serial_page.py:3253-3255`, `tools/joytool/serial_page.py:3285-3291` |
| S-06 | 自由发送和发送选中行在录音已连接或录音后台动作忙时额外拒绝。 | `!! 录音控制进行中，无法手动发送 AT`。 | `tools/joytool/serial_page.py:3888-3920` |
| S-07 | 发送选中行先把编辑区写回当前行；无选择时提示 `!! 未选中要发送的命令行`；单行发送不使用 `delay_ms`。 | 数据、hex 来自该命令；CRLF 开关不用于命令行。 | `tools/joytool/serial_page.py:3902-3920` |
| S-08 | 启动循环前拒绝产测、录音连接/录音忙，应用当前编辑并要求主串口已连接；启动后按钮变“停止循环”，顶部出现另一个“停止循环”。 | 分别为 `!! 产测进行中, 无法启动循环发送`、`!! 录音控制进行中，无法启动循环发送`、`!! 未连接, 无法循环发送`。 | `tools/joytool/serial_page.py:3922-3958` |
| S-09 | worker 顺序遍历实时 `self.commands`，只发送 `loop=True` 且 `data.strip()` 非空的行；每条发送后等待该行 `delay_ms`，包括一轮最后一条，然后重新遍历。 | 延时负数被钳为 0，停止等待按 `20ms` 切片；编辑命令会影响后续轮次。 | `tools/joytool/serial_page.py:3960-3978` |
| S-10 | 一轮没有任何可发送行时提示 `!! 无勾选'循环'的命令, 已停止` 并退出；正常退出投 `=== 循环发送已停止 ===` 并恢复按钮。 | `sent_any` 在调用 `_tx` 前置真，因此发送失败本身不会触发“无勾选项”停止。 | `tools/joytool/serial_page.py:3960-3978`, `tools/joytool/serial_page.py:2835-2837` |
| S-11 | 循环运行中点任一停止入口只清 Event 并立即更新控件，worker 随后退出；不能在此时隐藏发送面板。 | 顶部全局停止入口使用户切到其他子页仍能停止。 | `tools/joytool/serial_page.py:691-692`, `tools/joytool/serial_page.py:2380-2394`, `tools/joytool/serial_page.py:3922-3958` |
| S-12 | 通用 `_tx` 没有直接检查编译/烧录任务；循环启动也没有直接检查 `_tool_running` 或 `_lota_running`。 | US673 会在每条 `_tx` 处拒绝，但循环仍可保持运行；编译/烧录与发送的实际互斥缺口见 D-05。 | `tools/joytool/serial_page.py:3097-3130`, `tools/joytool/serial_page.py:3270-3279`, `tools/joytool/serial_page.py:3932-3958` |
| S-13 | 普通发送直接调用 `self.ser.write(payload)`，不检查返回的实际写入字节数，也不显式 `flush()`；通用 TX 没有独立锁或单一发送队列。 | UI 与循环 worker 都可调用 `_tx`，只能靠各入口互斥避免并发写；短写/并发风险见 D-19。 | `tools/joytool/serial_page.py:3253-3255`, `tools/joytool/serial_page.py:3270-3291`, `tools/joytool/serial_page.py:3960-3978` |

## 7. 命令表编辑、保存、INI 导入与响应表验收表

| 编号 | 功能与交互验收点 | 原文案/异常路径/隐藏细节 | 准确依据 |
|---|---|---|---|
| C-01 | 可编辑命令文件固定为 `app_dir()/commands.json`；打包 exe 旁缺文件时，从只读资源复制初始版本，源码模式源/目标相同则不复制。 | 复制异常被忽略，随后加载失败会落到空表。 | `tools/joytool/serial_page.py:3177-3201` |
| C-02 | JSON 加载失败静默设 `commands=[]`；每条缺省补 `label="" / hex=True / data="" / delay_ms=1000 / loop=True`，随后构建 AT 响应规格。 | 不在启动时弹 JSON 错误对话框。 | `tools/joytool/serial_page.py:3193-3208` |
| C-03 | Treeview 单选，列为 `循环 / HEX / 数据 / 备注 / 延时ms`；循环和 HEX 用 `✓` 显示，可直接点前两列单元格切换。 | 数据列有横向滚动，表另有纵向滚动；直接点击布尔列不会自动保存文件。 | `tools/joytool/serial_page.py:3380-3408`, `tools/joytool/serial_page.py:3799-3807`, `tools/joytool/serial_page.py:3855-3868` |
| C-04 | 选中行载入编辑区；数据/备注/延时输入框失焦或 Enter 写回；循环/HEX Chip 点击立即写回。 | 延时非整数静默回退 `1000`；数据写回时 `strip()`；负延时允许保存，循环时钳为 0。 | `tools/joytool/serial_page.py:3360-3378`, `tools/joytool/serial_page.py:3794-3797`, `tools/joytool/serial_page.py:3809-3848` |
| C-05 | 写回当前行会重建为仅 `label/hex/data/delay_ms/loop` 五键的字典。 | 这会丢弃该行的 `fmt/response_label` 等扩展键；不得在重写时无意当成“扩展键必然保留”，现状风险见 D-01。 | `tools/joytool/serial_page.py:3827-3848` |
| C-06 | “＋添加”先写回当前编辑，再追加 `空备注 / HEX=True / 空数据 / 1000ms / loop=False`，选中新行并滚动可见。 | 新增默认 loop=False 与加载缺省 loop=True 不同。 | `tools/joytool/serial_page.py:3870-3877` |
| C-07 | “✕ 删除”无确认地删除当前选中行并清编辑区、重建表格；未选择时提示 `!! 未选中要删除的命令行`。 | 删除也不自动保存。 | `tools/joytool/serial_page.py:3879-3886` |
| C-08 | “保存”先写回当前编辑，再以 UTF-8、`ensure_ascii=False`、`indent=2` 全量覆盖 commands.json，成功后重建响应规格。 | 成功：`命令已保存 ({N} 条) -> commands.json`；异常：`!! 保存命令失败: {e}`。 | `tools/joytool/serial_page.py:3243-3251` |
| C-09 | “导入 ini”按 GBK replace 解码 sscom 文件，识别 `N{n}=...` 数据与 `N{n+100}=...` 元数据，只有两边编号交集且 payload 非空才追加。 | 数据首字段大写 `H` 才为 HEX；元数据第二/第三逗号字段为备注/延时；延时全数字否则 1000；导入行 `loop=True`，追加而非替换。 | `tools/joytool/serial_page.py:3980-4013` |
| C-10 | INI 导入后只刷新表格，不自动保存；提示 `从 ini 导入 {N} 条命令 (记得点'保存')`。异常为 `!! 导入 ini 失败: {e}`。 | 导入本身也不重建 `at_rsp_spec`，保存时才重建。 | `tools/joytool/serial_page.py:4002-4015`, `tools/joytool/serial_page.py:3243-3249` |
| C-11 | 底部原文提示 `勾选「循环」列反复发`；按钮为 `＋添加 / 保存 / 导入 ini / 循环发送`。 | 循环运行后按钮文字变“停止循环”。 | `tools/joytool/serial_page.py:3324-3341`, `tools/joytool/serial_page.py:3922-3930` |

## 8. `commands.json` 全量预置命令验收表

共同规则：当前 64 条全部 `hex=true`、`delay_ms=1000`；除第 45、46 条 `loop=false` 外，其余全部 `loop=true`。`fmt` 未写即没有声明，回包走 auto；下表数据字符串保留原大小写，发送时统一输出大写 HEX。依据为每个对象的 `label/data/fmt/loop` 所在行及共同字段相邻行：`tools/joytool/commands.json:1-472`。

| # | 原文 label / 请求 aid | 原始 data | fmt / response_label | loop | 行号 |
|---:|---|---|---|---|---|
| 1 | 获取MAC / `0101` | `41 54 00 01 01 01 00 00 98` | str | ✓ | `tools/joytool/commands.json:3-8` |
| 2 | 获取时间 / `0102` | `41 54 00 01 01 02 00 00 99` | u32 | ✓ | `tools/joytool/commands.json:11-16` |
| 3 | 获取版本 / `0103` | `41 54 00 01 01 03 00 00 9A` | str | ✓ | `tools/joytool/commands.json:19-24` |
| 4 | 获取WiFi状态 / `0104` | `41 54 00 01 01 04 00 00 9B` | u8 | ✓ | `tools/joytool/commands.json:27-32` |
| 5 | 获取PID及应用信息 / `0105` | `41 54 00 01 01 05 00 00 9C` | raw | ✓ | `tools/joytool/commands.json:35-40` |
| 6 | 获取蓝牙遥控器绑定状态 / `010B` | `41 54 00 01 01 0B 00 00 A2` | 未声明 | ✓ | `tools/joytool/commands.json:43-47` |
| 7 | 获取网络信息 / `010D` | `41 54 00 01 01 0D 00 00 A4` | raw | ✓ | `tools/joytool/commands.json:50-55` |
| 8 | 设置PID及应用信息(样例) / `0201` | `41 54 00 01 02 01 00 4C 00 E1 77 03 00 00 2A 28 18 62 66 66 66 64 65 66 35 63 32 65 61 34 66 30 35 61 61 31 37 35 63 66 64 20 61 35 30 39 62 37 37 35 30 39 32 36 34 33 65 61 62 36 61 34 66 62 37 61 37 39 31 32 31 34 61 37 06 31 30 30 32 39 34 01 00 00 3E` | status | ✓ | `tools/joytool/commands.json:58-63` |
| 9 | 重启 / `0202` | `41 54 00 01 02 02 00 00 9A` | 未声明 | ✓ | `tools/joytool/commands.json:66-70` |
| 10 | 重置(恢复出厂) / `0203` | `41 54 00 01 02 03 00 00 9B` | 未声明 | ✓ | `tools/joytool/commands.json:73-77` |
| 11 | 模组工作模式-正式工作(0) / `0205` | `41 54 00 01 02 05 00 01 00 9E` | status | ✓ | `tools/joytool/commands.json:80-85` |
| 12 | 模组工作模式-非远程控制(1) / `0205` | `41 54 00 01 02 05 00 01 01 9F` | status | ✓ | `tools/joytool/commands.json:88-93` |
| 13 | 属性变化上报(示例) / `0301` | `41 54 00 01 03 01 00 0B 01 00 00 03 EE 00 00 00 01 01 01 9A` | 未声明 | ✓ | `tools/joytool/commands.json:96-100` |
| 14 | 事件触发上报(示例) / `0302` | `41 54 00 01 03 02 00 0F 00 00 03 EA 00 00 00 02 01 00 00 00 01 01 01 9D` | 未声明 | ✓ | `tools/joytool/commands.json:103-107` |
| 15 | 属性通知上报(示例) / `0303` | `41 54 00 01 03 03 00 15 02 00 00 00 01 00 00 00 01 00 05 00 00 00 02 00 00 00 02 00 0A C8` | 未声明 | ✓ | `tools/joytool/commands.json:110-114` |
| 16 | 属性读(示例) / `0304` | `41 54 00 01 03 04 00 11 02 00 00 00 01 00 00 00 01 00 00 00 02 00 00 00 02 B6` | 未声明 | ✓ | `tools/joytool/commands.json:117-121` |
| 17 | 属性写(示例) / `0305` | `41 54 00 01 03 05 00 15 02 00 00 00 01 00 00 00 01 00 05 00 00 00 02 00 00 00 02 00 0A CA` | 未声明 | ✓ | `tools/joytool/commands.json:124-128` |
| 18 | 方法调用(示例) / `0306` | `41 54 00 01 03 06 00 15 00 00 00 01 00 00 00 01 00 02 00 00 01 00 05 00 00 00 02 00 0A CA` | 未声明 | ✓ | `tools/joytool/commands.json:131-135` |
| 19 | 要求上报所有属性 / `0307` | `41 54 00 01 03 07 00 00 a0` | 未声明 | ✓ | `tools/joytool/commands.json:138-142` |
| 20 | 获取当前音量 / `0401` | `41 54 00 01 04 01 00 00 9B` | 未声明 | ✓ | `tools/joytool/commands.json:145-149` |
| 21 | 设置音量100 / `0402` | `41 54 00 01 04 02 00 01 64 01` | 未声明 | ✓ | `tools/joytool/commands.json:152-156` |
| 22 | 获取当前音色 / `0403` | `41 54 00 01 04 03 00 00 9D` | raw | ✓ | `tools/joytool/commands.json:159-164` |
| 23 | 设置音色(速10量50无角色) / `0404` | `41 54 00 01 04 04 00 03 0A 32 00 DD` | status | ✓ | `tools/joytool/commands.json:167-172` |
| 24 | 获取当前对话状态 / `0405` | `41 54 00 01 04 05 00 00 9F` | 未声明 | ✓ | `tools/joytool/commands.json:175-179` |
| 25 | 当前音频打断 / `0406` | `41 54 00 01 04 06 00 00 A0` | 未声明 | ✓ | `tools/joytool/commands.json:182-186` |
| 26 | 音频开(取消静音) / `0409` | `41 54 00 01 04 09 00 01 01 A5` | 未声明 | ✓ | `tools/joytool/commands.json:189-193` |
| 27 | 音频关(静音) / `0409` | `41 54 00 01 04 09 00 01 00 A4` | 未声明 | ✓ | `tools/joytool/commands.json:196-200` |
| 28 | 结束当前对话 / `040A` | `41 54 00 01 04 0A 00 00 A4` | 未声明 | ✓ | `tools/joytool/commands.json:203-207` |
| 29 | 流式文本输出开 / `040B` | `41 54 00 01 04 0B 00 01 01 A7` | 未声明 | ✓ | `tools/joytool/commands.json:210-214` |
| 30 | 流式文本输出关 / `040B` | `41 54 00 01 04 0B 00 01 00 A6` | 未声明 | ✓ | `tools/joytool/commands.json:217-221` |
| 31 | 文本转语音-你好 / `040E` | `41 54 00 01 04 0E 00 06 E4 BD A0 E5 A5 BD 36` | 未声明 | ✓ | `tools/joytool/commands.json:224-228` |
| 32 | 喇叭PA使能-开(1) / `0414` | `41 54 00 01 04 14 00 01 01 B0` | u8 | ✓ | `tools/joytool/commands.json:231-236` |
| 33 | 喇叭PA使能-关(0) / `0414` | `41 54 00 01 04 14 00 01 00 AF` | u8 | ✓ | `tools/joytool/commands.json:239-244` |
| 34 | 时间同步(示例) / `0106` | `41 54 00 01 01 06 00 04 68 DC 6F 00 54` | 未声明 | ✓ | `tools/joytool/commands.json:247-251` |
| 35 | 设备状态变化同步(状态4) / `0107` | `41 54 00 01 01 07 00 01 04 A3` | 未声明 | ✓ | `tools/joytool/commands.json:254-258` |
| 36 | 心跳 / `0108` | `41 54 00 01 01 08 00 00 9F` | 未声明 | ✓ | `tools/joytool/commands.json:261-265` |
| 37 | 定时器开关-开 / `0109` | `41 54 00 01 01 09 00 01 01 A2` | 未声明 | ✓ | `tools/joytool/commands.json:268-272` |
| 38 | 模组被重置 / `010A` | `41 54 00 01 01 0A 00 00 A1` | 未声明 | ✓ | `tools/joytool/commands.json:275-279` |
| 39 | 已绑定蓝牙遥控器通知 / `010C` | `41 54 00 01 01 0C 00 06 46 EC 01 E2 93 88 D9` | 未声明 | ✓ | `tools/joytool/commands.json:282-286` |
| 40 | 唤醒状态下发 / `0413` | `41 54 00 01 04 13 00 00 AD` | 未声明 | ✓ | `tools/joytool/commands.json:289-293` |
| 41 | 进入产测 / `0F01` | `41 54 00 01 0F 01 00 00 A6` | 未声明 | ✓ | `tools/joytool/commands.json:296-300` |
| 42 | 下发WiFi热点(大南山) / `0F02` | `41 54 00 01 0F 02 00 1C 12 31 37 30 35 E5 A4 A7 E5 8D 97 E5 B1 B1 5F 32 2E 34 47 08 31 32 33 34 35 36 37 38 08` | 未声明 | ✓ | `tools/joytool/commands.json:303-307` |
| 43 | 查询固件版本 / `0F03` | `41 54 00 01 0F 03 00 00 A8` | 未声明 | ✓ | `tools/joytool/commands.json:310-314` |
| 44 | 查询WiFi连接状态 / `0F04` | `41 54 00 01 0F 04 00 00 A9` | 未声明 | ✓ | `tools/joytool/commands.json:317-321` |
| 45 | 进入录音测试 / `0FEE` | `41 54 00 01 0F EE 00 01 01 95` | audio_test；`录音测试服务状态` | ✗ | `tools/joytool/commands.json:324-330` |
| 46 | 退出录音测试 / `0FEE` | `41 54 00 01 0F EE 00 01 00 94` | audio_test；`录音测试服务状态` | ✗ | `tools/joytool/commands.json:333-339` |
| 47 | 快速产测(无SSID) / `0F05` | `41 54 00 01 0F 05 00 00 AA` | 未声明 | ✓ | `tools/joytool/commands.json:342-346` |
| 48 | 快速产测(SSID=TEST) / `0F05` | `41 54 00 01 0F 05 00 04 54 45 53 54 EE` | 未声明 | ✓ | `tools/joytool/commands.json:349-353` |
| 49 | 熄屏 / `02FF` | `41 54 00 01 02 FF 00 01 01 99` | status | ✓ | `tools/joytool/commands.json:356-361` |
| 50 | 进入sleep / `02FF` | `41 54 00 01 02 FF 00 01 00 98` | status | ✓ | `tools/joytool/commands.json:364-369` |
| 51 | 播放1K / `0F06` | `41 54 00 01 0f 06 00 01 01 AD` | 未声明 | ✓ | `tools/joytool/commands.json:372-376` |
| 52 | 播放静音 / `0F06` | `41 54 00 01 0f 06 00 01 02 AE` | 未声明 | ✓ | `tools/joytool/commands.json:379-383` |
| 53 | 停止播放 / `0F06` | `41 54 00 01 0F 06 00 01 00 AC` | 未声明 | ✓ | `tools/joytool/commands.json:386-390` |
| 54 | 声音回环 / `0F06` | `41 54 00 01 0F 06 00 01 03 AF` | 未声明 | ✓ | `tools/joytool/commands.json:393-397` |
| 55 | 根据idx播放提示音 / `0F07` | `41 54 00 01 0F 07 00 02 00 02 B0` | 未声明 | ✓ | `tools/joytool/commands.json:400-404` |
| 56 | 有声书ID / `0201` | `41 54 00 01 02 01 00 4C 00 E1 77 A6 00 00 2D 95 18 62 66 66 66 64 65 66 35 63 32 65 61 34 66 30 35 61 61 31 37 35 63 66 64 20 61 35 30 39 62 37 37 35 30 39 32 36 34 33 65 61 62 36 61 34 66 62 37 61 37 39 31 32 31 34 61 37 06 31 30 30 32 39 34 01 00 00 51` | 未声明 | ✓ | `tools/joytool/commands.json:407-411` |
| 57 | 多轮对话 / `0F08` | `41 54 00 01 0F 08 00 01 01 AF` | 未声明 | ✓ | `tools/joytool/commands.json:414-418` |
| 58 | 单轮对话 / `0F08` | `41 54 00 01 0F 08 00 01 00 AE` | 未声明 | ✓ | `tools/joytool/commands.json:421-425` |
| 59 | MCU上报测试 / `0303` | `41 54 00 01 03 03 00 4A 05 00 00 00 82 00 00 00 01 09 05 30 2E 30 2E 31 00 00 00 82 00 00 00 02 09 02 56 32 00 00 00 82 00 00 00 03 09 02 4A 44 00 00 00 82 00 00 00 04 09 0C 6D 63 75 2D 66 69 72 6D 77 61 72 65 00 00 00 82 00 00 00 05 09 02 30 31 FB` | 未声明 | ✓ | `tools/joytool/commands.json:428-432` |
| 60 | MCU上报版本号 / `0303` | `41 54 00 01 03 03 00 4A 05 00 00 00 82 00 00 00 01 09 05 30 2E 30 2E 32 00 00 00 82 00 00 00 02 09 02 56 32 00 00 00 82 00 00 00 03 09 02 4A 44 00 00 00 82 00 00 00 04 09 0C 6D 63 75 2D 66 69 72 6D 77 61 72 65 00 00 00 82 00 00 00 05 09 02 30 31 FC` | 未声明 | ✓ | `tools/joytool/commands.json:435-439` |
| 61 | 音量50 / `0402` | `41 54 00 01 04 02 00 01 32 CF` | 未声明 | ✓ | `tools/joytool/commands.json:442-446` |
| 62 | 设置灵敏度偏移 唤醒0.0/命令0.0 (沿用默认阈值) / `041E` | `41 54 00 01 04 1E 00 02 00 00 BA` | status | ✓ | `tools/joytool/commands.json:449-454` |
| 63 | 设置灵敏度偏移 唤醒-0.1/命令-0.3 / `041E` | `41 54 00 01 04 1E 00 02 FF FD B6` | status | ✓ | `tools/joytool/commands.json:457-462` |
| 64 | 设置灵敏度偏移 唤醒+3.0/命令+1.9 (实际阈值 -1.0 / -2.1) / `041E` | `41 54 00 01 04 1E 00 02 1E 13 EB` | status | ✓ | `tools/joytool/commands.json:465-470` |

## 9. 编译、烧录与编译+烧录验收表

| 编号 | 功能与交互验收点 | 原文案/互斥/异常路径 | 准确依据 |
|---|---|---|---|
| B-01 | 默认工程目录从源码或 exe 位置逐级向上找同时含 `CMakeLists.txt` 文件和 `main/` 目录的根；找不到回退到起点上两级。用户可填路径或“选择目录”，支持 `~` 展开。 | 手动运行前只检查所选根下 `CMakeLists.txt`，不再要求 `main/`。 | `tools/joytool/serial_page.py:186-201`, `tools/joytool/serial_page.py:3087-3095`, `tools/joytool/serial_page.py:3109-3113` |
| B-02 | 工程目录不合法时 MON 和 warning 双提示，不启动子进程。 | MON：`!! 不是 ESP-IDF 工程目录: {root}`；弹窗：`所选目录中没有 CMakeLists.txt，请重新选择工程根目录。` | `tools/joytool/serial_page.py:3109-3113` |
| B-03 | 三个操作共用互斥：已有编译/烧录、US673 串口烧录或产测运行时拒绝。 | 分别为 `!! 已有编译/烧录任务在运行, 请稍候`、`!! US673 串口烧录进行中, 请稍候`、`!! 产测进行中, 请稍候`。 | `tools/joytool/serial_page.py:3097-3108` |
| B-04 | 纯编译不要求端口；烧录/编译+烧录取端口框值，空时再自动检测 `0x303A`。 | 仍无端口：`!! 未选择/检测到端口, 无法烧录`。 | `tools/joytool/serial_page.py:3114-3118` |
| B-05 | 实际 PowerShell 命令固定为：编译 `. profile; idf.py build`；烧录 `. profile; idf.py -p {port} flash`；组合 `. profile; idf.py -p {port} build flash`。 | 通过 `powershell -NoProfile -ExecutionPolicy Bypass -Command` 启动；Windows 使用 `CREATE_NO_WINDOW`。 | `tools/joytool/serial_page.py:3132-3148` |
| B-06 | 烧录类任务若监视 active，先提示并 `_stop()` 释放端口，记录 `_tool_reconnect=True`，禁用连接按钮；纯编译不断开监视。 | 原文：`=== 烧录前断开串口, 释放端口给 esptool ===`。 | `tools/joytool/serial_page.py:3120-3130` |
| B-07 | 启动后立即禁用三个工具按钮，后台线程运行；stdout/stderr 合并，UTF-8 replace、逐行投 MON，开头带 cwd。 | `=== 开始{编译/烧录/编译+烧录}  (cwd={root}) ===`。 | `tools/joytool/serial_page.py:3120-3130`, `tools/joytool/serial_page.py:3140-3156`, `tools/joytool/serial_page.py:3167-3175` |
| B-08 | 子进程结束后按 `returncode==0` 判成功并记录实际退出码；Popen/读取异常作为“启动失败”MON，最后都投 TOOLDONE。 | `=== {label}成功 (退出码 0) ===` 或 `=== {label}失败 (退出码 {rc}) ===`；异常：`!! {label} 启动失败: {e}`。 | `tools/joytool/serial_page.py:3140-3156` |
| B-09 | TOOLDONE 恢复三个工具按钮和连接按钮；若此前因烧录断开，无论成功/失败都提示并重新 `_start()`，新建一份串口日志。 | 原文：`=== 烧录结束, 重新连接串口 ===`；失败也重连是否预期见 D-13。 | `tools/joytool/serial_page.py:3158-3165` |
| B-10 | 当前没有编译/烧录取消按钮或 worker 超时；关窗 `shutdown` 也没有保存/终止 `Popen` 句柄。 | 验收时不得把“可取消编译”当成既有功能；资源风险见 D-14。 | `tools/joytool/serial_page.py:3067-3084`, `tools/joytool/serial_page.py:3140-3156` |

## 10. 产测协议、界面与完整流程验收表

### 10.1 常量与数据布局

| 项目 | 协议常量/语义 | 依据 |
|---|---|---|
| 帧格式 | 与通用 AT 相同：`41 54 00 01 + aid BE + len BE + payload + sum&0xFF`；响应 aid 为请求 `aid \| 0x8000`。 | `tools/joytool/serial_page.py:228-235`, `tools/joytool/serial_page.py:3567-3574`, `tools/joytool/serial_page.py:5030-5040` |
| 恢复出厂 | 请求 `0x0203`，独立手动按钮；源码注释定义为“会触发重启，无回包”。 | `tools/joytool/serial_page.py:229-231`, `tools/joytool/serial_page.py:5066-5082` |
| 进入产测 | 请求 `0x0F01`，响应 `0x8F01`，payload 首字节 `0=OK`。 | `tools/joytool/serial_page.py:231`, `tools/joytool/serial_page.py:5115-5125` |
| 下发 WiFi | 请求 `0x0F02`，响应首字节 0 仅表示参数合法且已发起连接，不等于已经连上；payload=`[ssid_len][ssid UTF-8][pwd_len][pwd UTF-8]`。 | `tools/joytool/serial_page.py:232`, `tools/joytool/serial_page.py:4992-4997`, `tools/joytool/serial_page.py:5127-5136` |
| 查版本 | 请求 `0x0F03`，payload 为版本文本；工具按 UTF-8 replace 解码并 strip。 | `tools/joytool/serial_page.py:233`, `tools/joytool/serial_page.py:5096-5111` |
| 查 WiFi | 请求 `0x0F04`，状态 `0=已连 / 1=断开 / 2=连接中 / 3=失败`；0 成功，3 提前失败，其他/空响应继续到总超时。 | `tools/joytool/serial_page.py:234-238`, `tools/joytool/serial_page.py:5138-5161` |
| 音频回环 | 请求 `0x0F06`，mode `0=停 / 1=播1K / 2=静音 / 3=回环`；自动流程只使用 `3` 和 `0`，不再先播 1K。 | `tools/joytool/serial_page.py:235-241`, `tools/joytool/serial_page.py:5165-5174` |
| 参数限值 | SSID UTF-8 最多 `31` 字节，密码 UTF-8 最多 `63` 字节；长度前缀各 1 字节。 | `tools/joytool/serial_page.py:242-244`, `tools/joytool/serial_page.py:4947-4957`, `tools/joytool/serial_page.py:4992-4997` |
| 最低版本 | `FT_MIN_VERSION=(2,1,1)`，显示 `V2.1.1`；从版本字符串中取首个三段数字并做元组比较。 | `tools/joytool/serial_page.py:245-247`, `tools/joytool/serial_page.py:5000-5005`, `tools/joytool/serial_page.py:5096-5111` |
| 时序 | 单条命令回包 `3.0s`；WiFi 名义轮询间隔 `1.0s`、总窗口 `30.0s`；人工判定 `120.0s`；队列 get 和人工 Event 均以 `0.1s` 切片，取消 sleep 以 `0.05s` 切片。 | `tools/joytool/serial_page.py:248-252`, `tools/joytool/serial_page.py:5015-5028`, `tools/joytool/serial_page.py:5042-5064` |

### 10.2 页面、启动与配置

| 编号 | 功能与交互验收点 | 原文案/异常路径/互斥 | 准确依据 |
|---|---|---|---|
| F-01 | 页面有“产测参数”、总徽章、WiFi 名/密码、`启动产测 / ✓ 正常 / ✗ 异常 / 恢复出厂设置`；下方五步判定结果和独立“产测日志”。上下 Splitter 比例 `0.30`、最小高度 `190/196`；下方左右比例 `0.36`、最小宽度 `300/360`。 | 五步：`① 固件版本 / ② 进入产测 / ③ 下发 WiFi / ④ WiFi 连接 / ⑤ 回环 (MIC+SPK)`；人工按钮初始禁用，提示 `(回环步骤时启用)`。 | `tools/joytool/serial_page.py:4747-4878` |
| F-02 | 初始徽章 `未测试`，汇总 `版本 —  ·  WiFi —`；步骤状态有 run/ok/ng/idle 并同步圆点颜色，版本/WiFi 步骤另更新汇总。 | 总徽章映射 `测试中… / PASS / FAIL / 未测试`。 | `tools/joytool/serial_page.py:4764-4817`, `tools/joytool/serial_page.py:4885-4935` |
| F-03 | 启动时从 `app_dir()/factory_config.json` 读 `wifi_ssid/wifi_password`；任何读取/解析异常均按首次运行忽略。通过校验和互斥后保存，保存失败只写 MON，产测仍继续。 | SSID 保存时 strip；密码保留原值（不清首尾空白）。 | `tools/joytool/serial_page.py:4017-4038`, `tools/joytool/serial_page.py:4947-4973` |
| F-04 | SSID 或密码为空均拒绝；SSID/密码按 UTF-8 字节数校验上限。 | `请先填写 WiFi 名和密码`、`WiFi 名超长 (UTF-8 最多 31 字节)`、`WiFi 密码超长 (最多 63 字节)`；因此当前自动产测不支持空密码开放热点。 | `tools/joytool/serial_page.py:4947-4957` |
| F-05 | 启动拒绝编译/烧录/US673 任务和未连接串口；若通用循环在跑，先清标志并最多 join `1.0s`，仍不退出则拒绝启动。 | `有编译/烧录/US673 升级任务在运行, 请稍候`、`串口未连接, 请先在调试界面连接设备`、`循环发送线程尚未退出, 请稍后重试`。 | `tools/joytool/serial_page.py:4958-4972` |
| F-06 | 正式启动会清五步和产测日志、禁用人工按钮、置 `测试中…`、设 `_factory_running=True` 并清取消标志，按钮变“停止产测”，然后起 worker。 | 运行中再点按钮只置取消并写 `=== 请求停止产测 ===`，由 worker 在检查点退出；不是同步强杀。 | `tools/joytool/serial_page.py:4942-4946`, `tools/joytool/serial_page.py:4973-4989` |
| F-07 | 产测运行时 `_tx` 禁止其他普通发送；每次查询前排空旧 `_factory_resp_queue`，发送后只等 `req_aid\|0x8000`，非期望回包丢弃并继续等。 | 发送失败/超时/取消统一返回 None；原始 AT 回包仍在监视页显示。 | `tools/joytool/serial_page.py:2785-2787`, `tools/joytool/serial_page.py:3270-3279`, `tools/joytool/serial_page.py:5007-5040` |
| F-08 | 手动“恢复出厂设置”只检查已连接且当前未产测，弹确认后直接发 `0x0203`，不等回包或重连完成。 | 确认文案：`将向设备下发恢复出厂 (0x0203), 设备会立即重启并清除配置。\n确认执行?`；成功 MON：`=== 已下发恢复出厂设置 (0203), 设备将重启 ===`；写异常弹 `发送失败: {e}`。 | `tools/joytool/serial_page.py:5066-5082` |

### 10.3 自动流程与判定

| 步骤 | 验收行为 | 失败/取消/隐藏细节 | 准确依据 |
|---|---|---|---|
| F-10 版本 | 先查询 `0F03`，步骤显示 `查询中…`；解析不到三段版本或低于 2.1.1 即终止。 | 分别为步骤 `无响应/无法解析` 或 `{ver} 不支持`，日志含 `需 ≥V2.1.1` / `低于 V2.1.1`；成功显示原版本串。 | `tools/joytool/serial_page.py:5092-5113` |
| F-11 进入 | 查询 `0F01`，响应存在且首字节 0 才显示 `OK`。 | 否则 `无响应/失败`，日志 `✗ 进入产测失败, 终止`。 | `tools/joytool/serial_page.py:5115-5125` |
| F-12 下发 WiFi | 按长度前缀编码并查询 `0F02`，首字节 0 才显示 OK；日志含 ssid，不打印密码。 | 否则 `参数错/无响应` 并终止。 | `tools/joytool/serial_page.py:5127-5136` |
| F-13 WiFi 轮询 | 进入 `连接中…`，最长 30s 循环查询 `0F04`；状态 0 标记已连接，3 记录密码/SSID 可能错误并跳出，1/2/None 继续。 | 每轮先检查 `ser && connected`，离线显示 `设备离线` 并返回；名义 30s 之外还可能包含正在进行的 3s 查询和 1s sleep。失败/超时后仍继续回环步骤。 | `tools/joytool/serial_page.py:5138-5163` |
| F-14 回环 | 查询 `0F06 payload=03` 后启用人工按钮，提示 `对 MIC 说话是否有回放? 点 正常 / 异常`；最长等待 120s。 | 当前代码不检查这条回环启动查询的返回；之后无论结果都发一次 `0F06 payload=00`，True 为正常，False/None 为 `异常/未确认`。 | `tools/joytool/serial_page.py:5042-5056`, `tools/joytool/serial_page.py:5165-5174` |
| F-15 停止与兜底 | 手动停止或断开会设置取消；finally 在仍连接时再次直发停止回环，吞掉停止写异常，然后统一结算。 | 正常人工路径会停两次（人工后一次、finally 一次）；中途取消也尽量停。 | `tools/joytool/serial_page.py:2539-2543`, `tools/joytool/serial_page.py:4942-4946`, `tools/joytool/serial_page.py:5175-5184` |
| F-16 总结算 | `PASS` 仅由 `results["wifi"] and results["loop"]` 决定；提前失败的版本/进入/下发步骤因无法到后续而使对应结果保持 False。 | 日志：`=== 产测结束: PASS/FAIL  (wifi={bool} loop={bool}) ===`；finish 恢复“启动产测”和可用状态。 | `tools/joytool/serial_page.py:5084-5089`, `tools/joytool/serial_page.py:5092-5095`, `tools/joytool/serial_page.py:4932-4935` |
| F-17 产测日志 | worker 的步骤/日志/徽章/人工按钮更新全部经主队列，在 Text 中加 `[HH:MM:SS]` 并自动 see 末尾；worker 不直接操作 Tk。 | 这个独立“产测日志”没有文件 handler；原始串口文本和 AT MON 仍按监视页规则写串口日志。 | `tools/joytool/serial_page.py:4885-4939`, `tools/joytool/serial_page.py:2755-2790` |

## 11. 跨功能互斥现状矩阵

此表用于验收“现状”，不是替旧实现补需求；空格意味着该入口没有对应显式检查。

| 操作入口 | 显式前置/互斥 | 未在该入口直接拦截的相关状态 | 依据 |
|---|---|---|---|
| 普通 `_tx` | US673、产测、未连接、解析失败、写失败 | 编译/烧录；录音由自由/单行/循环外层拦截 | `tools/joytool/serial_page.py:3270-3291`, `tools/joytool/serial_page.py:3888-3958` |
| 循环启动 | 产测、录音连接/忙、未连接 | 编译/烧录、US673 启动状态本身 | `tools/joytool/serial_page.py:3932-3958` |
| 编译/烧录 | 编译/烧录、US673、产测；烧录释放主口 | 通用循环、录音连接/忙 | `tools/joytool/serial_page.py:3097-3130` |
| 产测启动 | 编译/烧录/US673、未连接；主动停止并等待通用循环 | 录音连接/忙 | `tools/joytool/serial_page.py:4942-4989` |
| 恢复出厂按钮 | 已连接、当前非产测、用户确认 | 编译/烧录、US673、通用循环、录音连接/忙 | `tools/joytool/serial_page.py:5066-5082` |
| 隐藏发送面板 | 循环时必须保留停止入口 | — | `tools/joytool/serial_page.py:2380-2394` |
| 断开主串口 | 取消产测、停止 reader 并关口 | 不直接清通用循环标志，不终止编译子进程 | `tools/joytool/serial_page.py:2539-2557`, `tools/joytool/serial_page.py:3067-3084` |

## 12. 疑似旧缺陷（只记录，不擅自改需求）

| 编号 | 疑似问题与影响 | 证据 |
|---|---|---|
| D-01 | **编辑/发送/保存当前命令会丢扩展解码字段。** `_apply_edit()` 把当前行替换成只有五键的新 dict；`fmt`、`response_label` 被移除。“发送本行”和启动循环也会先调用它，因此不是只有显式编辑才触发；随后保存还会重建响应表，使命名/格式化能力真正消失。 | `tools/joytool/serial_page.py:3827-3848`, `tools/joytool/serial_page.py:3902-3920`, `tools/joytool/serial_page.py:3951-3952`, `tools/joytool/serial_page.py:3243-3249` |
| D-02 | **数据或 HEX 修改后，响应映射可能暂时仍按旧 aid/fmt。** `_apply_edit()` 和直接点 HEX 都不调用 `_build_rsp_spec()`，只有加载和保存调用；因此当前会话可能先用旧解析，保存后才切换，且若撞上 D-01 则扩展格式直接丢失。 | `tools/joytool/serial_page.py:3210-3241`, `tools/joytool/serial_page.py:3243-3249`, `tools/joytool/serial_page.py:3827-3848`, `tools/joytool/serial_page.py:3855-3868` |
| D-03 | **回环启动失败仍可人工“正常”，理论上可让总产测 PASS。** `_factory_query(FT_AUDIO,...LOOP)` 的返回值未检查；WiFi 已成功时，人工 True 会令 `loop=True`，最终只看 wifi+loop。 | `tools/joytool/serial_page.py:5165-5174`, `tools/joytool/serial_page.py:5084-5089` |
| D-04 | **恢复出厂与产测启动的任务互斥不一致。** 恢复出厂不检查编译/烧录、US673、循环或录音状态；尤其在透传桥接中可能把 AT 字节写入非 AT 数据流。产测启动也未检查录音连接/忙，存在同 aid 回包被两个消费者同时看到的风险。 | `tools/joytool/serial_page.py:5066-5082`, `tools/joytool/serial_page.py:4958-4972`, `tools/joytool/serial_page.py:2763-2790` |
| D-05 | **编译/烧录没有与通用发送形成闭环互斥。** 可在循环中启动烧录；`_stop()` 不清 loop_flag，断口期间循环持续得到“未连接”，烧后自动重连又恢复发送。也可在编译/烧录运行时手动 `_tx`。 | `tools/joytool/serial_page.py:3097-3130`, `tools/joytool/serial_page.py:3270-3291`, `tools/joytool/serial_page.py:2539-2557`, `tools/joytool/serial_page.py:3158-3165`, `tools/joytool/serial_page.py:3960-3978` |
| D-06 | **离线日志加载线程直接触碰 Tk。** `_open_log_file` 明确创建后台线程，但 `_load_log_files` 的成功/失败都直接 `_emit_monitor()`；后者会 `logview.append()`，与其余路径“worker 只投队列、主线程碰 Tk”的约定不一致。 | `tools/joytool/serial_page.py:2979-2999`, `tools/joytool/serial_page.py:2907-2915`, `tools/joytool/logview.py:111-132` |
| D-07 | **工具自己的落盘日志重新加载后，原设备等级可能全部变 RAW。** 文件行以 `[HH:MM:SS.mmm]` 开头，而 `parse_level` 三种正则都锚定原始设备行首；离线加载直接在带时间戳的整行上调用 `parse_level`。 | `tools/joytool/serial_page.py:255-259`, `tools/joytool/serial_page.py:2755-2761`, `tools/joytool/serial_page.py:2992-2998` |
| D-08 | **只收发二进制 AT 时可能误报“等待日志打印”。** `last_activity` 和 `idle_notified` 只在文本 `_on_line` 或 connected 事件更新，AT `_emit_at_frame` 不更新；同时 RX 行数也不计 AT。 | `tools/joytool/serial_page.py:2763-2790`, `tools/joytool/serial_page.py:2862-2866`, `tools/joytool/serial_page.py:2882-2905` |
| D-09 | **搜索匹配总数可能不随新日志即时刷新。** 新 LINE 只 append，`_update_match_label()` 在过滤应用和搜索导航处调用，没有在新行/LOADLOG 后统一调用；虚拟列表内部匹配集已更新，但标签可保持旧分母。 | `tools/joytool/serial_page.py:2828-2854`, `tools/joytool/serial_page.py:2882-2890`, `tools/joytool/serial_page.py:2918-2929`, `tools/joytool/logview.py:483-498` |
| D-10 | **MON 的搜索导航统计前后不一致。** 新增 MON 在 `_consume_pending` 中直接 visible 后 `continue`，不会加入 `_search_matches`；但重建过滤时 `_rebuild_matches` 会扫描全部 visible，包括 MON。同一条 MON 是否可导航取决于之后有没有重建过滤。 | `tools/joytool/logview.py:483-498`, `tools/joytool/logview.py:518-528` |
| D-11 | **搜索导航的开关显示与 Enter 时序有两个疑点。** 导航只把 `autoscroll_var` 设 False，Chip 没有变量 trace，视觉选中态可能仍显示开；搜索框 Enter 直接导航而不先执行 pending 的 200ms 防抖，可能先使用旧搜索词匹配集。 | `tools/joytool/serial_page.py:2242-2247`, `tools/joytool/serial_page.py:2341-2361`, `tools/joytool/serial_page.py:2936-2958` |
| D-12 | **“当前正在记录路径”的复制语义在停止后不一致。** `_close_logfile()` 将输入框显示为未记录，却不清 `self.log_path`；“复制”仍复制最后路径，状态栏也仍可能显示该文件。 | `tools/joytool/serial_page.py:2579-2594`, `tools/joytool/serial_page.py:3001-3009`, `tools/joytool/serial_page.py:3030-3034` |
| D-13 | **烧录失败也自动重连。** TOOLDONE 不区分子进程退出码，只要此前断开就 `_start()`；这可能是有意恢复监视，也可能掩盖失败后需要保持现场的需求，当前只标疑似。 | `tools/joytool/serial_page.py:3149-3165` |
| D-14 | **关窗资源释放未覆盖编译子进程和 US673 取消。** `SerialPage.shutdown()` 没有 `_lota_cancel.set()`，也没有终止/等待 `Popen`；主窗口随后 destroy。后台 daemon 线程和外部子进程的最后行为缺少显式保证。 | `tools/joytool/serial_page.py:3067-3084`, `tools/joytool/serial_page.py:3140-3156`, `tools/joytool/main.py:770-792` |
| D-15 | **连接前创建日志文件的异常没有 UI 兜底。** `_start()` 在 active/reader 设置前直接 `_open_logfile()`，其中 `os.makedirs` 和 `RotatingFileHandler` 的权限/磁盘异常未捕获，可能从按钮回调抛错而不是显示“打开日志失败”。 | `tools/joytool/serial_page.py:2520-2537`, `tools/joytool/serial_page.py:2559-2575` |
| D-16 | **停止或掉线时末尾无换行残行会丢。** reader 的 `buf` 是局部变量，退出循环/读异常重连没有 force flush；正常文本只在遇到 `\n` 时落盘和入队。 | `tools/joytool/serial_page.py:2652-2711`, `tools/joytool/serial_page.py:2738-2753` |
| D-17 | **新一轮产测开始时版本/WiFi 汇总可能短暂保留上一轮。** 启动重置了五步 label 和圆点，却没有同步重置 `_ft_summ`；它只在 version/wifi_conn 新事件到来时更新。 | `tools/joytool/serial_page.py:4906-4911`, `tools/joytool/serial_page.py:4973-4989` |
| D-18 | **直接运行 `serial_page.py` 的入口疑似无效。** 文件末尾调用 `SerialMonitor().mainloop()`，而本文件定义的是 `SerialPage`；正常入口应由 `main.py` 创建 `SerialPage`。 | `tools/joytool/serial_page.py:472-484`, `tools/joytool/serial_page.py:5187-5188`, `tools/joytool/main.py:615-620` |
| D-19 | **普通 TX 未检测短写，也没有单写者串行化。** `ser.write(payload)` 的返回字节数被忽略，UI 与循环线程可直达同一串口；一旦互斥漏项或驱动短写，日志仍可能记为完整 `PC-TX`，实际设备收到的字节无法由这段代码证明完整。 | `tools/joytool/serial_page.py:3270-3291`, `tools/joytool/serial_page.py:3888-3978`, `tools/joytool/serial_page.py:5007-5013` |

---

**验收使用说明**：第 1～11 节是当前 Python 行为的逐项基准；第 12 节是需要产品/维护者确认的疑点。重写实现若选择修复这些疑点，应把行为差异单独列为已确认变更，不要把“疑似”直接当成旧需求。
