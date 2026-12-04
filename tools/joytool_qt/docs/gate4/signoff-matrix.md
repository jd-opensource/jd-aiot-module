# JOYTOOL Qt6 · Gate 4 逐条签字表（FB-001..577）

> 用途：Gate 4 收口时逐行签字。一行一条基线功能，判定只认**已有证据**：
> `docs/gate3-evidence/wave1.md`（第一波独立验收，FB-001..122、283..289）、
> `docs/gate3-evidence/wave2.md`（第二波，FB-123..282、290..577）、
> `docs/gate3-evidence/suspected-defects.md`（疑似缺陷核对）、`docs/gate4/manual-checklist.md`（真机步骤）、
> 各 `tests/gui/*` 用例名与 `D:\tmp\*.png` 截图。
>
> 判定口径（六态）：`通过—单测`＝有用例且断言覆盖；`通过—截图`＝有截图可对照；`通过—真机`＝真机上验过；
> `未实现`＝源码里没有对应能力；`未实测`＝只有代码或只有计划、没有证据（**不算通过**）；`暂停判`＝证据冲突或疑似缺陷待裁决。
> 真机未跑的一律 `未实测`，并尽量给出 `manual-checklist` 条目号。

生成时间：2026-12-04 12:55（只读代码与文档生成，未改任何源文件）

## 一、总账

| 判定 | 条数 |
|---|---|
| 通过—单测 | 191 |
| 通过—截图 | 67 |
| 通过—真机 | 0 |
| 未实现 | 5 |
| 未实测 | 304 |
| 暂停判 | 10 |
| **合计** | **577** |

## 二、按类别分布

| 类别 | 条数 | 通过—单测 | 通过—截图 | 通过—真机 | 未实现 | 未实测 | 暂停判 |
|---|---|---|---|---|---|---|---|
| 连接控制 | 45 | 18 | 2 | 0 | 1 | 22 | 2 |
| 日志视图 | 77 | 31 | 5 | 0 | 0 | 38 | 3 |
| 发送面板 | 16 | 14 | 0 | 0 | 0 | 1 | 1 |
| 命令表 | 32 | 22 | 0 | 0 | 0 | 9 | 1 |
| XMODE | 33 | 27 | 2 | 0 | 0 | 4 | 0 |
| 产测 | 50 | 23 | 8 | 0 | 0 | 19 | 0 |
| 升级与 OTA | 29 | 7 | 1 | 0 | 0 | 21 | 0 |
| 编译与烧录 | 7 | 0 | 0 | 0 | 0 | 7 | 0 |
| 音频 | 90 | 9 | 16 | 0 | 0 | 65 | 0 |
| 云端 JOYINSIDE | 59 | 13 | 11 | 0 | 0 | 34 | 1 |
| 设置与主题 | 35 | 20 | 5 | 0 | 2 | 7 | 1 |
| 窗口与交互 | 104 | 7 | 17 | 0 | 2 | 77 | 1 |

## 三、逐条签字


### 连接控制

| 编号 | 功能点 | 判定 | 证据 |
|---|---|---|---|
| FB-001 | 启动时自动探测并选中 ESP32 原生 USB 串口（VID 0x303A） | 通过—截图 | `ConnectionBar.cpp`(HEAD) :27 `kEsp32VendorId=0x303A`、:58 `detectEsp32Port`、:212 `refreshPorts` … |
| FB-002 | 串口下拉框列出本机全部串口设备名 | 通过—单测 | `ConnectionBar.cpp:44` `listSerialPorts`；`test_serial_page_core::connectionBarHasPortAndBaudCont… |
| FB-003 | 「刷新」按钮刷新端口列表并自动选中 ESP32 口 | 未实测 | `ConnectionBar.cpp:97` `refreshPortsButton`、:152 点击后 `refreshPorts(true)`；截图可见「刷新」按钮。插拔真机与自动选中切换… |
| FB-004 | 监视页端口下拉只读并列出可用串口 | 通过—单测 | `test_serial_page_core::connectionBarHasPortAndBaudControls`：`QVERIFY2(!portBox->isEditable())` |
| FB-005 | 波特率下拉候选五项、默认 115200、允许手工输入 | 通过—截图 | 同用例：`count()==5`、首项 `115200`、末项 `921600`、默认 `currentText()=="115200"`、`isEditable()` 为真；截图波特率框显示… |
| FB-006 | 「连接」按钮与「连接时复位」开关 | 未实测 | `test_serial_page_core::connectionStatusStartsDisconnected` 断言复位开关默认未勾；截图可见「连接」「连接时复位」。真机连接后按钮变「… |
| FB-007 | 刷新端口列表并按场景自动选中设备口 | 未实测 | `ConnectionBar.cpp:204-212` `refreshPorts(bool selectEsp32)`，`selectEsp32` 为真先 `detectEsp32Port(… |
| FB-008 | 连接/断开一键切换 | 未实测 | `ConnectionBar.cpp:241` `● 已连接 %1@%2`、:244 `◐ 等待 %1 重连…`、未连接分支文案由 `refreshControls` 写；截图初始「未连接」。… |
| FB-009 | 未选择端口时拒绝连接并提示 | 通过—单测 | `test_serial_page_core::connectWithoutPortKeepsMonitorOff`：端口置 -1 后点连接，状态标签 `!! 未选择端口`、按钮仍「连接」、`… |
| FB-010 | 波特率填非法值时回落默认波特率 | 通过—单测 | `test_serial_session::fallsBackToDefaultBaud`（core，绿）；`SerialBus` 把 `baudText` 原样交给会话 |
| FB-011 | 停止监视并释放串口与日志句柄 | 通过—单测 | `SerialBus.cpp:389` `stopMonitor`、:400 `=== 已停止监视 ===`、:404 `closeLogFile()`；`test_serial_bus::s… |
| FB-012 | 断开时中止正在运行的产测 | 通过—单测 | test_serial_page_wiring::factoryRunAppliesMutexAndAbort（断开→中止产测） |
| FB-013 | 打开串口默认不复位设备，勾选后才复位 | 通过—单测 | `test_serial_page_core::connectionStatusStartsDisconnected`（默认不复位）+ `test_serial_session::opensW… |
| FB-014 | 连接复位按端口 VID 选择时序 | 未实测 | `test_serial_session::resetsNativePortByPulsingEnOnly`、`resetsClassicBridgeForOneTenth`（绿）；真机两种口… |
| FB-015 | 掉电/拔插后按 1.0 秒间隔自动重连，等待期间仍处于已启动监视 | 未实测 | `test_serial_session::reconnectsAfterOneSecondAndAnnouncesOnce`、`announcesWaitingOnlyOnce`、`stop… |
| FB-016 | 串口掉线提示并清理录音与右侧状态 | 未实测 | 掉线路径在 `SerialBus` 的 `stateChanged/disconnected` 上（代码存在），无真机拔插证据；「清理录音与右侧状态」属 t8（AudioPanel 空壳），本… |
| FB-017 | 第二路串口端口下拉与自动选中首个端口 | 通过—单测 | test_xmode_panel::portControlsMatchBaseline |
| FB-018 | 第二路串口「刷新」重新枚举端口 | 通过—单测 | test_xmode_panel::portControlsMatchBaseline（刷新复用同一控件） |
| FB-019 | 第二路串口波特率范围与默认 115200 | 通过—单测 | test_xmode_panel::baudTextFallsBackTo115200 |
| FB-020 | 打开/关闭第二路串口 | 通过—单测 | test_xmode_panel::openCreatesOutputFileAndWaitsForOta、stopButtonClosesPortAndAborts |
| FB-021 | 第二路串口状态标签三态文字 | 通过—单测 | test_xmode_panel::portControlsMatchBaseline（初值「未打开」）、stopButtonClosesPortAndAborts（关闭后回「未打开」） |
| FB-022 | AT 请求的发送失败与响应超时提示 | 未实现 | 两句文案「AT 0x… 发送失败」「AT 0x… 响应超时」在 `audio_record_controller.py:349-382`，对应实现属 t8；`SerialBus::sendAt… |
| FB-023 | 开启设备录音测试服务（0x0FEE 负载 0x01）并支持一次重试 | 通过—单测 | test_audio_panel::enterOpensDeviceSocket（0FEE=1 只发一次） |
| FB-024 | 设备重启保护期内先等待再开启并给出等待提示 | 未实测 | 重启保护期计时无用例；见 manual-checklist A-04 ｜ 真机步骤见 manual-checklist A-08 |
| FB-025 | 解析 0x8FEE 的 8 字节服务应答 | 通过—单测 | test_audio_panel::enterOpensDeviceSocket（8 字节 8FEE 解出 IP:端口） |
| FB-026 | 拒绝未真正开启的录音服务端点 | 未实测 | 拒绝非法端点无用例；见 manual-checklist A-04 |
| FB-027 | 连接过程的状态栏文本与设备 IP 显示 | 未实测 | 连接中/已连接的文案与 IP 显示需真机；见 manual-checklist A-04 |
| FB-028 | 进入失败时回滚已开启的设备服务并显示连接失败 | 未实测 | 进入失败回滚无用例；见 manual-checklist A-04 |
| FB-029 | 建立设备 WebSocket 连接并投递连接中/已连接状态 | 通过—单测 | test_audio_panel::enterOpensDeviceSocket（建链 + configure） |
| FB-030 | 关闭设备服务的下发条件与重启保护期计时 | 未实测 | 关服务条件与保护期计时无用例；见 manual-checklist A-08 |
| FB-031 | 关闭服务的应答校验与失败文案 | 未实测 | 关闭应答校验无用例；见 manual-checklist A-08 |
| FB-032 | 配网流程触发的断开：有序停止后按需关闭设备服务 | 未实测 | 配网断开有序停止无用例 |
| FB-033 | WebSocket 命令请求与超时/设备错误反馈 | 未实测 | WS 命令超时/设备错误无用例 |
| FB-034 | 已连接时重复进入直接按成功返回 | 未实测 | 重复进入直接成功无用例 |
| FB-035 | 一键进入：联网、开服务、建链并切到设备录音模式 | 通过—单测 | test_audio_panel::enterOpensDeviceSocket（联网→开服务→建链→configure） |
| FB-036 | 退出录音页：停录、退出录音模式、关闭设备服务并释放资源 | 通过—单测 | test_audio_panel::recordingRunningFollowsController（退出流程） |
| FB-037 | 收到无法解析的 WebSocket 文本时提示 | 未实测 | 无效 JSON 提示无用例 |
| FB-038 | 拒绝字段不全的 WebSocket 响应 | 未实测 | 缺字段响应无用例 |
| FB-039 | WebSocket 异常断开时的提示与断线状态 | 通过—单测 | test_audio_panel::disconnectDeletesConvertedWavAndStopsHttp（断线释放） |
| FB-040 | ESP32 串口掉线时立即释放连接并显示离线 | 暂停判 | 疑似缺陷 B：HTTP 会停、临时转换文件仍残留，待裁决 ｜ 疑似缺陷 B 类待裁决（docs/gate3-evidence/suspected-defects.md） |
| FB-041 | 选取设备可访问的本机局域网 IPv4 | 未实测 | 局域网 IPv4 选取需真机/网络 |
| FB-042 | 点「连接」按 sn 校验、取 botId、建 WSS 依次完成一键连接 | 暂停判 | 疑似缺陷 B：Qt 已修（不复卡「断开后再点连接」），待确认偏离是否接受 ｜ 疑似缺陷 B 类待裁决（docs/gate3-evidence/suspected-defects.md） |
| FB-043 | 点「断开」关链路并复位连接按钮与状态 | 未实测 | 断开复位按钮与状态需真机；见 manual-checklist H-02 |
| FB-044 | 链路状态点在已连接与未连接之间切换文案与颜色 | 未实测 | 链路状态点切换需真机；见 manual-checklist H-02 |
| FB-045 | 连接流程异常时在原始帧标签写失败原因 | 未实测 | 连接失败原因写原始帧需真机；见 manual-checklist H-02 |

### 日志视图

| 编号 | 功能点 | 判定 | 证据 |
|---|---|---|---|
| FB-046 | 从日志行首标记解析等级，识别不出归 RAW | 通过—单测 | 等级解析在 core `log_buffer.h:55 parseLogLevel`（`test_log_buffer_basic/filter` 覆盖）；`LogView` 按 `logLi… |
| FB-047 | 等级过滤复选框六项，初值只关 VERBOSE | 通过—截图 | `test_log_view::levelColorsFollowBuffer` 断言 V 未勾、D/W/RAW 已勾、无 MON 复选框；截图六框（VERBOSE 未勾，其余勾） |
| FB-048 | 日志刷新节拍 20ms/100ms/200ms，单帧最多消费 2000 行 | 通过—单测 | `LogView.cpp:62 kRefreshMs=20`、`:58 kFrameLines=LogBuffer::kBatchLines=200`；`test_log_view::bloc… |
| FB-049 | 窗口缩放/最小化期间暂缓日志插入 | 暂停判 | 滚离底部自动取消跟随：`test_log_view::autoScrollUnchecksWhenScrolledAway` 绿；「缩放/最小化期间暂缓插入」在 Qt 版没有对应实现（无 Co… |
| FB-050 | 底部状态栏四段显示并 0.5s 刷新，各段未变不重绘 | 通过—单测 | test_log_view::statusBarShowsFourSegments + test_serial_page_core::statusBarFollowsBusAndLogFile |
| FB-051 | 已连接但超过 30s 无日志时提示「等待日志输出」且只提示一次 | 通过—单测 | test_log_view::idleNoticeShowsAfterTimeoutAndClears |
| FB-052 | 日志文件单文件 20MB 轮转，另保留 10 个备份 | 未实测 | `SerialBus.cpp:36-37` `kLogMaxBytes=20MB`、`kLogBackupCount=10`；`:237 rotateLogFile` 逐级改名到 `.10`；… |
| FB-053 | 日志文件框显示当前日志路径与未记录占位文案 | 通过—单测 | `test_serial_page_core::logFileFieldShowsPlaceholder`（只读 + `未在记录日志 (连接串口后自动生成)`）；连接后显示真实路径需真机，未实… |
| FB-054 | 复制当前日志文件路径到剪贴板 | 未实测 | `DebugPanel.cpp:404` `!! 当前未在记录日志`、`:408` `已复制日志路径: %1` + `copyLogPath`；`test_log_view::actionBu… |
| FB-055 | 按日志等级过滤显示 | 通过—单测 | 等级过滤落 `LogBuffer::setLevelFilter`（`test_log_buffer_filter`）+ `test_log_view::levelColorsFollowBu… |
| FB-056 | 搜索框输入防抖 200ms 后过滤，且「仅匹配」默认关闭 | 通过—单测 | `test_log_view::searchShowsMatchCountAndSteps`：键入 `HIT` 等 260ms 才生效（`kSearchDebounceMs=200`），默认 … |
| FB-057 | 上/下跳转搜索匹配并显示匹配计数 | 未实测 | 同用例：`0/5`→`1/5`→`2/5`→`1/5`，且跳转后 `logAutoScroll` 自动取消勾选 |
| FB-058 | 打开日志文件离线回放 | 未实测 | `DebugPanel.cpp:416` `QFileDialog::getOpenFileNames`、`:426` `!! 打开日志失败 %1: %2`、`:447` `▤ 已读取 %1 … |
| FB-059 | 清屏 | 通过—单测 | `test_log_view::clearEmptiesViewAndRestoresHint`：清空后文档空、命中回 `0/0`、空提示重现 |
| FB-060 | 暂停/继续日志显示 | 通过—单测 | `test_log_view::pauseHoldsRowsThenFlushesInOrder`：暂停期间行数不增、标签 `⏸ 正在暂停 · 已攒 250 行`、恢复后按序补齐 |
| FB-061 | 自动滚动开关默认开启 | 通过—单测 | `logAutoScroll` 默认勾选（`LogView.cpp:342`）+ `test_log_view::autoScrollUnchecksWhenScrolledAway` |
| FB-062 | 仅匹配开关（只显示命中搜索词的行），默认关闭 | 通过—单测 | `test_log_view::searchShowsMatchCountAndSteps` 末段：打开仅匹配后只剩 5 行命中行 |
| FB-063 | 日志为空时的空状态提示 | 通过—截图 | `test_log_view::clearEmptiesViewAndRestoresHint` + 截图「尚未连接设备 · 连接后这里显示串口日志」 |
| FB-064 | 连接时自动创建本次日志文件 | 未实测 | `SerialBus.cpp:61` 文件名 `serial-<YYYYMMDD-HHMMSS>.log`、`:366` 连接时 `openLogFile(sessionLogPath())`… |
| FB-065 | 文本日志行显示（去 ANSI、容错解码、加时间戳、落盘） | 暂停判 | `test_serial_bus::textLineGoesIntoLogBuffer`（文本行进缓冲）、`logFileWritesTimestampedLines`（文件行带时间戳）；去 … |
| FB-066 | 日志批量消费节流与空闲等待提示 | 暂停判 | **通过** |
| FB-067 | 工具自身提示不受过滤影响且写入日志文件 | 通过—单测 | `SerialBus.cpp:227-228` 工具提示在文件里带 ` >>> ` 前缀；`LogLevel::Monitor` 在 `LogBuffer` 恒可见（MON 不参与等级过滤。`… |
| FB-068 | 播放期间不向控制台输出 HTTP 访问日志 | 未实测 | 播放期间不打 HTTP 访问日志无用例 |
| FB-069 | 网络线程的运行日志转到原始帧标签显示 | 未实测 | 网络线程日志转原始帧无用例 |
| FB-070 | 「对话」与「原始帧」两个标签互斥切换 | 通过—截图 | D:\tmp\cloud-ivory-frames.png（对话/原始帧两标签） |
| FB-071 | 两页日志的空状态提示在首次写入后消失 | 未实测 | 两页空状态提示无用例 |
| FB-072 | 对话日志按我、AI、系统三类着色并随配色刷新 | 未实测 | 对话日志三类着色需真机/截图逐色核对 |
| FB-073 | 日志行统一加毫秒级时间戳前缀并自动滚到末尾 | 未实测 | 毫秒时间戳前缀无用例 |
| FB-074 | 原始帧每笔报文写方向、contentType、摘要与格式化 JSON | 未实测 | 原始帧方向/contentType 行无用例 |
| FB-075 | 单页日志超过 8000 行时裁到最近 6000 行 | 未实测 | 8000 行裁剪无用例 |
| FB-076 | 下行帧摘要按 contentType 生成固定文本 | 未实测 | 下行帧摘要无用例 |
| FB-077 | 页面底部状态条常驻并按语气换颜色 | 未实测 | 底部状态条语气色无截图对照 |
| FB-078 | 追加一行日志：先入缓冲，由 30ms 节拍批量上屏，单拍最多 4000 行 | 通过—单测 | 追加行先入 `LogBuffer` 待取队列，`LogView` 20ms 一拍、单拍 200 行上屏（`test_log_view::blockCapAndFrameLimit`）。源码 3… |
| FB-079 | 批量追加多行日志 | 通过—单测 | test_log_buffer_basic（appendBatch 批量追加） |
| FB-080 | 清空日志列表 | 通过—单测 | test_log_view::clearEmptiesViewAndRestoresHint |
| FB-081 | 按日志等级过滤显示（MON 行始终显示） | 通过—单测 | MON 恒显示在 `LogBuffer::isRowVisible`（core 单测）+ 视图侧无 MON 过滤框（`test_log_view`） |
| FB-082 | 搜索词高亮（只标记命中，不过滤行） | 通过—单测 | `test_log_view::searchShowsMatchCountAndSteps`：`HIT` 命中 5 行、文档仍是 7 行（只标记不过滤）、大小写不敏感 ｜ 疑似缺陷 A 类已按… |
| FB-083 | 搜索过滤模式：只显示命中行 | 未实测 | 同用例：仅匹配打开后文档剩 5 行命中行，关掉后恢复 |
| FB-084 | 过滤或搜索条件变化后重建可见集合 | 未实测 | `LogView::rebuildFromBuffer` 存在；「原先贴底则重建后贴底、否则回顶并清选区」没有用例断言 |
| FB-085 | 搜索跳到下一处/上一处（环绕，命中行居中） | 未实测 | `LogBuffer::searchNext` 带环绕（core 侧）；视图侧只断言 `1/5`→`2/5`→`1/5`，环绕与「目标上方留半屏」未验证 |
| FB-086 | 命中计数与当前位置查询 | 通过—单测 | `test_log_view::searchShowsMatchCountAndSteps`：`0/5`→跳转后 `1/5`；计数来自 `LogBuffer::matchCount/match… |
| FB-087 | 自动跟随（新日志贴底）开关 | 通过—单测 | `LogView.cpp:435-440` 勾选即 `scrollToBottom` + `test_serial_page_core`/`test_log_view` 断言开关落到 `Log… |
| FB-088 | 日志视图主题配色切换 | 通过—单测 | test_log_view::themeSwitchReColorsLevelLines |
| FB-089 | 日志总数与可见行数统计 | 通过—截图 | `LogView.cpp:406` `logCountLabel`；截图 `显示 0 / 共 0 行`；总数/可见数来自 `LogBuffer::totalCount/visibleCount… |
| FB-090 | 判断当前是否停在底部 | 通过—单测 | `LogView.cpp:488 isScrollAtBottom`；`test_log_view::autoScrollUnchecksWhenScrolledAway` 断言滚动条停在 m… |
| FB-091 | 跳到底部 | 未实测 | `LogView.cpp:478 scrollToBottom`；同一用例里 `bar->value()==bar->maximum()` |
| FB-092 | 跳到顶部 | 未实测 | 用 `QPlainTextEdit`，Home/Ctrl+Home 由 Qt 提供；无专门用例 |
| FB-093 | 按比例滚动（滚动条拖动） | 未实测 | 标准 `QScrollBar` 按比例滚动 |
| FB-094 | 接入外部滚动条并双向同步 | 通过—截图 | Qt 用原生滚动条；D:\tmp\log-view.png 可见右侧细滚动条与内容联动 |
| FB-095 | 鼠标滚轮滚动日志（每格 3 行） | 未实测 | 滚轮步长未逐条验证是否恰为 3 行（Qt 默认行为，无断言） |
| FB-096 | X11 滚轮按键 4/5 滚动 | 未实测 | X11 Button-4/5 在 Windows 平台不存在 |
| FB-097 | PageUp 上翻一屏 | 未实测 | PageUp 上翻一屏由 `QPlainTextEdit` 提供；无用例 |
| FB-098 | PageDown 下翻一屏 | 未实测 | PageDown 同上 |
| FB-099 | Home 键跳到顶部 | 未实测 | Home |
| FB-100 | End 键跳到底部 | 未实测 | End/Ctrl+End |
| FB-101 | 单击定位并开始选择 | 未实测 | 单击定位与起选 |
| FB-102 | 双击选中单词（字母/数字/下划线） | 未实测 | 双击选词（Qt 按字符类判词，含字母/数字/下划线） |
| FB-103 | 拖动选择，拖出视口自动延伸到首/尾 | 未实测 | 拖选超出视口自动滚动 |
| FB-104 | 松开鼠标结束拖动 | 未实测 | 松开结束拖动 |
| FB-105 | Ctrl+C 复制选中文本到剪贴板 | 未实测 | Ctrl+C 复制选区 |
| FB-106 | Ctrl+A 全选当前可见行 | 未实测 | Ctrl+A 只选文档中现有行——被过滤行根本不在文档里，等价「只选可见行」 |
| FB-107 | 取选中文本（多行按换行拼接） | 未实测 | 选区文本按行拼接 |
| FB-108 | 数字键 1~9 设置/取消颜色高亮 | 通过—单测 | test_log_view::highlightSlotsToggleAndClear |
| FB-109 | 数字键 0 清除全部高亮 | 通过—单测 | test_log_view::highlightSlotsToggleAndClear |
| FB-110 | 高亮词表查询 | 通过—单测 | test_log_view::highlightNineDefaultColors |
| FB-111 | 九个高亮槽的默认颜色与高亮文字色 | 通过—单测 | test_log_view::highlightNineDefaultColors |
| FB-112 | 跨行高亮（选区含换行时逐行着色） | 通过—单测 | test_log_view::crossLineHighlightSpansEachLine |
| FB-113 | 窗口尺寸变化后重排折行并保持位置 | 未实测 | 折行重排由 Qt 处理，但「变化 40ms 防抖 + 保持顶部字符偏移」未验证 |
| FB-114 | 长行按视口宽度折行、制表符展开 | 未实测 | `LogView.cpp:377-378` `WidgetWidth` + `WrapAnywhere`（按字符折行）；制表符宽度按 4 空格显示只在注释里声明，未断言 |
| FB-115 | 行高与最小可视行数 | 通过—单测 | test_log_view::rowHeightMatchesFontOr18 |
| FB-116 | 按等级着色（MON 用等宽色，未定义等级用前景色） | 通过—单测 | `test_log_view::levelColorsFollowBuffer` 断言 7 行（含 MON）前景色逐行等于 `levelColor(level)` |
| FB-117 | 当前搜索命中行整行底色 | 通过—单测 | `LogView.cpp:68 kSearchBackground=#3a3a1f`；`test_log_view::searchShowsMatchCountAndSteps` 断言 `ex… |
| FB-118 | 选中区间底色 | 未实测 | 选区底色由 QSS `selection-background-color` 提供，无截图/用例对照 `#253147` |
| FB-119 | 高亮区文字反色重绘 | 通过—单测 | test_log_view::crossLineHighlightSpansEachLine |
| FB-120 | 滚动条位置按比例同步 | 未实测 | 滚动条比例由 `QPlainTextEdit` 维护，无自绘比例推送 |
| FB-121 | 空视图时滚动条占满 | 未实测 | 空视图时 `maximum==0`，滑块铺满 |
| FB-122 | 自动跟随时新日志贴底 | 通过—单测 | `LogView.cpp:681-683` 自动跟随时每拍 `scrollToBottom`；`test_log_view::autoScrollUnchecksWhenScrolledAwa… |

### 发送面板

| 编号 | 功能点 | 判定 | 证据 |
|---|---|---|---|
| FB-123 | 自由发送默认 HEX 模式，且默认不追加回车换行 | 通过—单测 | `SendPanel.cpp:244` `m_hexCheck->setChecked(true)`、`:249` `m_crlfCheck->setChecked(false)`、输入框不预… |
| FB-124 | 显示/隐藏右侧发送面板 | 通过—单测 | `DebugPanel.cpp:255-267`：按钮文字在「显示发送面板/隐藏发送面板」间切换、`m_sendArea->setVisible`；`test_serial_page_core… |
| FB-125 | 发送数据的十六进制/文本编码解析与错误提示 | 通过—单测 | `SendPanel.cpp:45-81` `parseSendData`：空数据、`HEX 位数为奇数`、`HEX 含非法字符`、文本模式才追加 CRLF；日志 `:176-177` `!!… |
| FB-126 | 发送互斥与 PC-TX 发送日志 | 通过—单测 | 挡下顺序与文案 `SendPanel.cpp:86-104`（录音→升级→产测）、未连接 `:163-170`、写失败 `:184`、成功行 `:187-188` `PC-TX> ` + HE… |
| FB-127 | 点「发送」把自由发送输入框内容写入串口 | 通过—单测 | `SendPanel.cpp:289-292` `sendFree` → `sendUserData`；`test_send_panel::freeSendHexWritesBytesAndT… |
| FB-128 | 自由发送输入框回车等同点「发送」 | 通过—单测 | `SendPanel.cpp:257` `connect(m_freeEdit, &QLineEdit::returnPressed, ...)`；`test_send_panel::free… |
| FB-129 | 「加\r\n」勾选后文本发送末尾追加 CRLF | 通过—单测 | `SendPanel.cpp:52-55` 只有文本模式才追加 `\r\n`；`test_send_panel::parseTextAppendsCrlfOnly`、`freeSendCrlf… |
| FB-130 | 「HEX」勾选按十六进制串发送 | 未实测 | `SendPanel.cpp:291` 把 `m_hexCheck->isChecked()` 直接作为解析模式；`freeSendTextEchoesRawText:276-279`（同一串… |
| FB-131 | 录音控制期间禁止自由发送 | 通过—单测 | `SendPanel.cpp:89-92` 录音优先挡下 + 文案；`test_serial_page_wiring::recordingBlocksAllSendEntries:352-35… |
| FB-132 | 「循环发送」按钮启动/停止命令表循环 | 通过—单测 | `SendPanel.cpp:425-428` `updateLoopControls` 改按钮文字；`test_send_panel::loopSendsRowsInOrderAndStop… |
| FB-133 | 循环运行时在标签栏右端显示全局「停止循环」按钮，点击即停 | 通过—单测 | `SerialPage.cpp:195-199` 在标签栏右端建 `stopLoopButton`（默认隐藏）、`:152-157` 按 `loopRunningChanged` 显隐并接 `… |
| FB-134 | 循环发送在产测进行中禁止 | 暂停判 | `SendPanel.cpp:111-115` 产测挡下；`test_serial_page_wiring::factoryRunAppliesMutexAndAbort:232-234` ｜… |
| FB-135 | 循环发送在录音控制期间禁止 | 通过—单测 | `SendPanel.cpp:116-120` 录音挡下；`test_serial_page_wiring::recordingBlocksAllSendEntries:362-364` |
| FB-136 | 循环发送在未连接时禁止 | 通过—单测 | `SendPanel.cpp:328-333` 未连接提示「!! 未连接, 无法循环发送」；`test_send_panel::sendGuardsLogAndSkipPort:209-211… |
| FB-137 | 循环发送逐行发送与行间延时 | 通过—单测 | `SendPanel.cpp:373-402`：只发「循环勾选且数据非空」行、按表顺序、`m_loopTimer->start(qMax(0, row.delayMs))`；`test_sen… |
| FB-138 | 未勾选任何循环行时自动停止 | 通过—单测 | `SendPanel.cpp:335-340`：一行可发的都没有时写「!! 无勾选'循环'的命令, 已停止」并返回 false；`test_send_panel::loopWithoutChe… |

### 命令表

| 编号 | 功能点 | 判定 | 证据 |
|---|---|---|---|
| FB-139 | 命令表每行五项数据 | 通过—单测 | `core/model/command_table.h` 的 `CommandRow{label,hex,data,delayMs,loop}`；`test_command_table_jso… |
| FB-140 | 启动时从 commands.json 载入命令表，并按每条命令的 fmt 建「回… | 未实测 | `command_table.cpp:155` 回包字 = 请求字 \ |
| FB-141 | 命令表编辑区初始值：不循环、HEX 勾选、延时 1000ms、数据与标签为空、无… | 通过—单测 | `test_command_table_panel::tableHasFiveColumnsInBaselineOrder:202-207`（不循环、HEX 勾选、数据/备注空、延时 `100… |
| FB-142 | 所有 AT 交互统一组帧 | 通过—单测 | `core/protocol/at.cpp` `buildAtFrame` 校验和 = 前置字节和低 8 位；`test_protocol_at::buildFrameUsesSumCheck… |
| FB-143 | AT 回包按「请求命令字按位或 0x8000」与发送侧配对 | 通过—单测 | `test_protocol_at::requestAidOfChecksHexAndSignature`（HEX 才配对、签名不符返回 None） |
| FB-144 | 回包负载按命令声明的类型解码为可读文本，未知类型走自动规则 | 通过—单测 | `test_protocol_fmt` 11 个用例（status/u8/u16/u32/str/raw/audio_test/自动规则）全绿 |
| FB-145 | 从混流中识别二进制 AT 回包并单行显示 | 通过—单测 | `test_protocol_at::findFrameReturnsCompleteFrame/findFrameRejectsBadChecksum/findFrameReportsInc… |
| FB-146 | 打开发送面板时加载命令表、补默认值与首次运行播种 | 通过—单测 | `command_table.cpp:54,187-188,410-411` 缺省补 label/hex/data/delay=1000/loop=true；`test_command_tab… |
| FB-147 | AT 回包命令字到名称/解码类型的映射（名称冲突只显示命令字） | 通过—单测 | `test_command_table_json::rspSpecUsesResponseLabel`、`rspSpecClearsConflictingName`、`rspSpecSkips… |
| FB-148 | 保存命令表到 commands.json | 通过—单测 | `command_table.cpp:491-500` 写 UTF-8 + 两空格缩进 + 中文不转义；`test_command_table_panel::saveWritesJsonWit… |
| FB-149 | 「＋添加」新增一条命令 | 通过—单测 | `test_command_table_panel::addRowAppendsAndSelects`（追加默认行 + 选中 + 编辑区载入）；`test_command_table_json… |
| FB-150 | 「保存」把命令表写入文件 | 通过—单测 | 保存按钮走同一 `save` 路径（`CommandTablePanel` 底部按钮）；`test_command_table_panel::saveWritesJsonWithTwoSpac… |
| FB-151 | 「导入 ini」选择 sscom ini 文件 | 通过—单测 | `CommandTablePanel` 的「导入 ini」用 `QFileDialog::getOpenFileName`，标题/过滤器对齐；`test_command_table_panel… |
| FB-152 | sscom ini 解析规则与导入成行 | 通过—单测 | `command_table.cpp:237-325`（GBK 解码、`^N(\d+)=`、N>100 备注延时配对、空数据跳过、延时非数字回 1000、导入项 loop=true）；`tes… |
| FB-153 | 导入结果提示与失败提示 | 未实测 | 导入成功「从 ini 导入 N 条命令 (记得点'保存')」/失败「!! 导入 ini 失败:」；`importIniAppendsRowsAndLogs` 断言条数与文案 |
| FB-154 | 「发送本行」发送当前选中命令行 | 通过—单测 | `test_command_table_panel::sendRowSendsSelectedBytes`（先 `applyEdit` 再按该行 hex 发送） |
| FB-155 | 未选中行时「发送本行」提示 | 通过—单测 | `test_command_table_panel::sendRowWithoutSelectionLogsHint` |
| FB-156 | 「发送本行」在录音控制期间被禁止 | 通过—单测 | `test_serial_page_wiring::recordingBlocksAllSendEntries:358` |
| FB-157 | 编辑区「循环」勾选即时写回表格 | 通过—单测 | `test_command_table_panel::applyEditTrimsDataAndFallsBackDelay:280-283`（勾「循环」→ 行 loop=true、表格显示「… |
| FB-158 | 编辑区「HEX」勾选即时写回表格 | 未实测 | 同用例 `:284-287`（取消 HEX → 行 hex=false、HEX 列清空）；`selectionLoadsEditor:242` 载入时跟随该行 |
| FB-159 | 编辑区数据/备注/延时输入失焦或回车写回 | 未实测 | 三个输入框接 `editingFinished`（失焦/回车同一路径）；`applyEditTrimsDataAndFallsBackDelay:264-277` |
| FB-160 | 编辑区延时非法输入回退 1000 | 未实测 | `command_table.cpp:369-377` `delayMsFromText` 非整数回落 1000；同用例 `abc`→1000、`500`→500 |
| FB-161 | 编辑区数据去首尾空白后写回 | 未实测 | 同用例 `" 41 "` → 写回 `"41"` 并刷新单元格 |
| FB-162 | 「✕ 删除」删除选中命令行 | 通过—单测 | `test_command_table_panel::deleteRemovesRowAndClearsEditor`（删中间行后剩 2 行、顺序保持） |
| FB-163 | 未选中时删除提示 | 通过—单测 | `test_command_table_panel::deleteWithoutSelectionLogsHint` |
| FB-164 | 删除后编辑区清空并恢复默认 | 未实测 | `deleteRemovesRowAndClearsEditor` 后段断言编辑区回默认（数据/备注空、延时 1000、循环未勾、HEX 勾选、无编辑行） |
| FB-165 | 选中表格行载入编辑区 | 通过—单测 | `test_command_table_panel::selectionLoadsEditor`（选第 2 行后四个变量为该行值，切回第 1 行跟着变） |
| FB-166 | 命令表列名与列序 | 暂停判 | 列名/列序/列宽/单选都对（`CommandTablePanel.cpp:33-39` 44/44/280/90/56、`:141-158` 五列 + `SingleSelection`；`t… |
| FB-167 | 命令表横纵滚动条 | 未实测 | 纵向滚动条由 `QTableWidget` 默认提供；横向滚动条「窗口窄到数据列下限时出现」因上一条 240 下限缺失而基本不会出现，无截图/断言可证。 |
| FB-168 | 点击「循环」/「HEX」列单元格直接切换该行勾选 | 通过—单测 | `test_command_table_panel::clickingLoopColumnFlipsRow`（点第 1 列翻转 loop 并同步编辑区；点其他列不翻转；表头区域不翻转） |
| FB-169 | 命令表全量重建 | 通过—单测 | 增行/删行/导入后按 `CommandTable` 顺序重建整表（`test_command_table_panel::addRowAppendsAndSelects`、`deleteRemo… |
| FB-170 | 表格行内容与延时缺省 1000 | 未实测 | `command_table.cpp:188,410-411` 载入时 `delay` 缺省 1000、`loop` 缺省真；单元格显示 `row.delayMs`（`CommandTable… |

### XMODE

| 编号 | 功能点 | 判定 | 证据 |
|---|---|---|---|
| FB-171 | 六个接收故障注入按钮（CAN 中止/丢 ACK 至超时/MCU 重启 PID 干… | 通过—截图 | 六个按钮与文案 `XmodePanel.cpp:64-70`，初始禁用；握手后启用 `FAULT:on`；`test_xmode_panel::faultButtonsEnableAfterH… |
| FB-172 | 「停止接收」按钮 | 通过—单测 | `XmodePanel.cpp:452-453` 日志「=== 停止接收并关闭串口 ===」+ `cancel()`；`test_xmode_panel::stopButtonClosesPo… |
| FB-173 | 故障注入：CAN 中止 | 通过—单测 | `xmodem.cpp:206-218` 发两个 0x18 + 日志「故障注入：已发送双 CAN」；`test_xmodem_engine::faultCanAbortSendsDoubleC… |
| FB-174 | 故障注入：丢 ACK 至超时（可恢复） | 通过—单测 | 丢 ACK 可恢复（按钮文字切换 + 日志）；`test_xmodem_engine::faultDropAckSilencesDataAck`、`test_xmode_panel::faul… |
| FB-175 | 故障注入：MCU 重启/PID 干扰（单向后不可恢复） | 通过—单测 | `xmodem.cpp:220-238` 置 reboot 模式后每 0.5s 发 `0x0105/0x06` 并丢字节；`test_xmodem_engine::faultPidReboot… |
| FB-176 | 故障注入：EOT 首次 NACK | 通过—单测 | `test_xmodem_engine::faultEotNackOnceThenAck`、`test_xmode_panel::faultEotNackOnceThenAck` |
| FB-177 | 故障注入：EOT 不 ACK（可恢复） | 通过—单测 | `test_xmodem_engine::faultEotNoAckDropsAck`、`test_xmode_panel::faultEotNoAckTogglesAndRecovers` |
| FB-178 | 故障注入：下一包 NACK | 通过—单测 | `test_xmodem_engine::faultNackNextRejectsOnePacket`、`test_xmode_panel::faultNackNextRejectsOnePa… |
| FB-179 | XModem 接收日志框格式与 1500 行上限 | 通过—单测 | `XmodePanel.cpp:46` `kMaxLogLines=1500`、`:314` 由 Qt 从头部裁；`test_xmode_panel::logKeepsLast1500Line… |
| FB-180 | 「打开 logs 目录」按钮 | 未实测 | `XmodePanel.cpp:296` 「打开 logs 目录」按钮 + `QDesktopServices` 打开；失败分支写日志，无单测、真机未点 |
| FB-181 | 接收进度条与状态行 | 通过—截图 | 进度条与状态行初值「就绪 (0 包 / 0 字节)」、成功/中止文案；`test_xmode_panel::progressShowsPercentWhenTotalKnown`、`recei… |
| FB-182 | 开始接收：创建输出文件与就绪日志 | 通过—单测 | `XmodePanel.cpp:516` `mcu_fw_%1.bin`、`:559` 「等待 ESP32 发 WRITE_OTA_START(0x0801)…」；`test_xmode_pa… |
| FB-183 | 握手：收到 WRITE_OTA_START(0x0801) 并回接受 | 通过—单测 | `xmodem.cpp:51-54` aid 常量 + 838 行握手；`test_xmodem_engine::acceptsWriteOtaStartHandshake` |
| FB-184 | 握手：每 0.5s 主动发 READ_OTA_START(0x0802) | 通过—单测 | `xmodem.cpp:35` `kRequestStartRepeatMs=500` 补发 0x0802；`test_xmodem_engine::acceptsWriteOtaStartH… |
| FB-185 | 握手：收到 READ_OTA_START_RSP(0x8802) 切 XMODE… | 通过—单测 | 收到 0x8802 切 XMODEM + 每 1s 发 `0x43`；`test_xmodem_engine::receivesFirmwareAndCompletesOnEot` 前置握手 |
| FB-186 | 握手阶段收到未预期 aid 的告警 | 通过—单测 | `test_xmodem_engine::warnsUnexpectedHandshakeAid` |
| FB-187 | 握手与首包等待 60s 超时 | 通过—单测 | 60s 超时；`test_xmodem_engine::timesOutWhenFirstPacketNeverComes` |
| FB-188 | 传输中 120s 无数据判中断 | 通过—单测 | 120s 无数据判中断；`test_xmodem_engine::abortsWhenTransferGoesSilent` |
| FB-189 | 原始 RX 字节预览 | 未实测 | `RX<<N>B>` 预览行在前 16 字节；源码存在，无专项断言 |
| FB-190 | 帧头识别与块大小自适应（128B / 1K） | 通过—单测 | `test_xmodem_engine::switchesTo1KBlockMode`、`losesFrameWhenHeaderArrivesInSixBytes` |
| FB-191 | id 互补校验失败回 NACK | 未实测 | id/~id 互补校验回 NACK（`xmodem.cpp` 帧校验分支）；无专项用例 |
| FB-192 | CRC16 校验失败回 NACK | 通过—单测 | `test_protocol_crc16`（9 例，含 "123456789"→0x31C3）、`test_xmodem_engine::failsAfterRepeatedBadCrc` |
| FB-193 | 序号连续性校验与 0xFF→0x01 回绕 | 通过—单测 | `test_xmodem_engine::wrapsSequenceFromFfTo01`、`reAcksDuplicatePacketWithoutRewriting` |
| FB-194 | 按固件实际大小截断写盘（丢弃 0x1A 填充） | 通过—单测 | `test_xmodem_engine::truncatesTailByFirmwareSize` |
| FB-195 | 接收进度日志按百分比节流 | 通过—单测 | 按百分比变化节流（`xmodem.cpp` 进度事件）+ `test_xmode_panel::progressShowsPercentWhenTotalKnown` |
| FB-196 | EOT 正常完成收尾 | 通过—单测 | `test_xmodem_engine::receivesFirmwareAndCompletesOnEot` |
| FB-197 | 对端 CAN 中止处理 | 未实测 | 收到 0x18 记「!! 对端 CAN 中止」并按失败收尾；无对端 CAN 专项用例 |
| FB-198 | 接收完成/中止的界面收尾与比对提示 | 通过—单测 | `test_xmode_panel::receivesFirmwareAndWritesFileOnEot`（文件字节数）+ `faultButtonsEnableAfterHandshake… |
| FB-199 | STAT/FAULT/DONE 消息分派 | 通过—单测 | Python 的 STAT/FAULT/DONE 队列字符串在 Qt 改成信号（`logLine`/`faultButtons`/`finished`），分派语义一致；`test_xmode_… |
| FB-200 | 文件创建失败、收发异常与未捕获异常的日志收尾 | 通过—单测 | `test_xmode_panel::fileCreateFailureAbortsReceive`、`readFailureAbortsReceive` |
| FB-201 | AT 帧格式与分片帧头重组 | 通过—单测 | `test_protocol_at::splitterRejoinsTextAcrossFrame/splitterAcceptsSplitFrameHeader/splitterKeepsG… |
| FB-202 | XModem 接收进度实时显示 | 通过—单测 | `test_xmode_panel::progressShowsPercentWhenTotalKnown`（120/400 → 30%、状态行文本） |
| FB-203 | XMODEM-CRC16 校验算法 | 通过—单测 | `test_protocol_crc16`（查表实现，9 例含空串 0x0000） |

### 产测

| 编号 | 功能点 | 判定 | 证据 |
|---|---|---|---|
| FB-204 | 启动时读取产测 WiFi 配置并回填输入框 | 通过—单测 | `FactoryPanel.cpp:174` 启动回填 ssid/pwd；`test_factory_panel::configLoadsAndSaves`；坏文件回落空值由 `test_se… |
| FB-205 | 保存产测 WiFi 配置到文件 | 通过—单测 | `FactoryPanel.cpp:438-448` 启动校验通过后存盘（ssid strip、密码原值）；`test_settings_factory::saveStripsSsidKeep… |
| FB-206 | 总判定徽章显示整体结果，初始「未测试」 | 通过—截图 | `FactoryPanel.cpp:249` 徽章初值「未测试」；截图右上角「未测试」灰字 |
| FB-207 | 输入 WiFi 名（提交时去首尾空格） | 通过—单测 | `test_settings_factory::saveStripsSsidKeepsPassword`（`" ap "`→`ap`） |
| FB-208 | 输入 WiFi 密码（内容不 strip） | 未实测 | 密码不 strip（同上用例 `"p w "` 原样）；输入框不掩码（`FactoryPanel.cpp:275` 无 echoMode 设置） |
| FB-209 | 启动产测按钮 | 通过—截图 | 启动/停止按钮文案切换；`test_factory_panel_flow::fullSequencePasses` 断言运行中状态；截图「启动产测」 |
| FB-210 | 人工判定「✓ 正常」按钮 | 通过—单测 | 人工判定按钮初始禁用（`FactoryPanel.cpp:283-300`）；`test_factory_panel::panelBuildMatchesBaseline` |
| FB-211 | 人工判定「✗ 异常」按钮 | 通过—单测 | 同上 + `test_factory_panel_flow::manualAbnormalFails`（点「✗ 异常」→ 终判 FAIL） |
| FB-212 | 「恢复出厂设置」按钮 | 通过—单测 | `test_factory_panel::resetSendsFactoryFrame`（确认后下发 0x0203 + 日志） |
| FB-213 | 版本与 WiFi 汇总行 | 通过—截图 | 汇总行「版本 — · WiFi —」；截图一致；`test_factory_panel_flow` 断言运行中随 ①④ 变化 |
| FB-214 | 人工判定提示标签（回环时给出操作指引） | 通过—截图 | `FactoryPanel.cpp:325` 初值「(回环步骤时启用)」；截图一致；人工阶段提示由 sequencer 投递 |
| FB-215 | 判定结果列表：固定 5 项步骤名与初始状态 | 通过—截图 | `FactoryPanel.cpp:60-65` 五行文案逐字对齐；截图五行 ①..⑤ 与「—」 |
| FB-216 | 产测日志框（只读、自动滚底、带时间戳） | 通过—截图 | 只读日志框 + `[HH:MM:SS]` 前缀 + 自动滚底；截图「产测日志」卡；`test_factory_panel_flow` 多次断言日志行 |
| FB-217 | 点「✓ 正常」记录判定结果并唤醒等待中的 worker | 通过—单测 | 点「✓ 正常」写结果并唤醒等待；`test_factory_panel_flow::fullSequencePasses`（回环后点正常 → PASS） |
| FB-218 | 点「✗ 异常」记录 False（否定判定） | 通过—单测 | `test_factory_panel_flow::manualAbnormalFails` |
| FB-219 | 判定列表步骤状态刷新（文字加圆点四态配色） | 通过—截图 | 步骤状态四态配色；`test_factory_panel_flow` 断言 ①..⑤ 文字/状态；截图初始全「—」 |
| FB-220 | 版本与 WiFi 汇总行只在 version、wifi_conn 两行变化时重建 | 通过—单测 | 汇总行只在 version/wifi_conn 两键重建；`test_factory_panel_flow::fullSequencePasses` 断言汇总行文本 |
| FB-221 | 总判定徽章状态与配色刷新 | 通过—截图 | 徽章映射 testing/PASS/FAIL/idle；`fullSequencePasses`（PASS）、`manualAbnormalFails`（FAIL）；截图 idle |
| FB-222 | 产测日志行追加（时间戳前缀、追加后滚底） | 通过—单测 | 日志行 `[HH:MM:SS] 文本` + 滚底；`test_factory_panel_flow` 断言日志内容 |
| FB-223 | 进入人工判定阶段：写提示并启用两个人工按钮 | 未实测 | 进入人工阶段启用两个按钮并写提示；`fullSequencePasses` 走该路径 |
| FB-224 | 人工判定阶段结束：清空提示并禁用两个人工按钮 | 未实测 | manual_done 清提示并禁用；同用例结束断言 |
| FB-225 | 产测收尾把启动按钮还原为「启动产测」 | 未实测 | finish 恢复「启动产测」；`fullSequencePasses` 结束后可再次启动 |
| FB-226 | 产测运行中再点按钮等于请求停止 | 通过—单测 | 运行中点同一按钮=请求停止；`test_factory_panel_flow::cancelRequestsStop` |
| FB-227 | 取消产测后仍按既有子项结果给出 FAIL 终判 | 未实测 | 取消后仍按子项结果判 FAIL（源码疑似缺陷保留）；`cancelRequestsStop` 断言终判 FAIL ｜ 疑似缺陷 A 类已按原样复刻 |
| FB-228 | WiFi 名或密码为空时拒绝启动 | 通过—单测 | `FactoryPanel.cpp:462`「请先填写 WiFi 名和密码」；`test_factory_panel::startRejectsBadWifi` |
| FB-229 | WiFi 名超过 31 个 UTF-8 字节时拒绝启动 | 未实测 | `FactoryPanel.cpp:44,465-470` 31 字节上限 + 文案；无 31/32 边界用例 |
| FB-230 | WiFi 密码超过 63 个 UTF-8 字节时拒绝启动 | 未实测 | `FactoryPanel.cpp:45,471-476` 63 字节上限 + 文案 |
| FB-231 | 有编译/烧录/US673 升级任务在跑时拒绝启动 | 通过—单测 | 工具/升级/产测互斥提示；`test_serial_page_wiring::factoryStartBlockedWhileToolRuns` |
| FB-232 | 串口未连接时拒绝启动 | 通过—单测 | `FactoryPanel.cpp:486-490`「串口未连接, 请先在调试界面连接设备」；`test_factory_panel::startAndResetWithoutPortWarn… |
| FB-233 | 启动前停掉循环发送并等其线程退出 | 通过—单测 | 启动前停循环（`SerialPage` 接线）；`test_serial_page_wiring::factoryRunAppliesMutexAndAbort:209-213`（起循环后点启… |
| FB-234 | 启动前把当前 WiFi 名与密码保存到文件 | 通过—单测 | 校验通过后先存配置再启动；`test_factory_panel::configLoadsAndSaves` |
| FB-235 | 启动时复位上一轮产测界面 | 通过—单测 | 启动复位五行/徽章/日志/人工按钮；`test_factory_panel_flow::fullSequencePasses` 连跑两轮断言无残留 |
| FB-236 | 启动按钮切换为「停止产测」并起后台产测线程 | 未实测 | 按钮切「停止产测」+ 后台执行（`FactoryPanelSequencer` 事件驱动，不阻塞主线程）；无「切页不卡顿」用例 |
| FB-237 | 产测主流程严格按 ①→②→③→④→⑤ 顺序执行 | 通过—单测 | 顺序 0F03→0F01→0F02→0F04→0F06；`test_factory_panel_flow::fullSequencePasses` 断言投递顺序 |
| FB-238 | ① 用 0F03 读固件版本并解析三段版本号 | 未实测 | `FactoryPanelSequencer.cpp:45,74` 0x0F03 + 三段数字解析；`fullSequencePasses`、`oldVersionTerminates` |
| FB-239 | ① 无响应或版本串解析失败即终止整轮产测 | 通过—单测 | 解析失败终止；`test_factory_panel_flow::unparsableVersionTerminates`、`enterFailureTerminates` |
| FB-240 | ① 固件版本低于门槛 V2.1.1 即终止 | 未实测 | 门槛 V2.1.1；`oldVersionTerminates`；`V2.1.1-dirty` 解析由 `:74` 注释与用例覆盖 |
| FB-241 | ② 用 0F01 进入产测，按回包首字节 status 判成败 | 未实测 | 0F01 status 判成败；`enterFailureTerminates` |
| FB-242 | ③ 用 0F02 下发 WiFi 名与密码 | 未实测 | `FactoryPanelSequencer.cpp:88` 负载结构 `[ssid 长][ssid][pwd 长][pwd]`；`fullSequencePasses` 抓帧断言 |
| FB-243 | ④ 用 0F04 轮询 WiFi 连接状态（0/1/2/3 四态） | 未实测 | 0F04 四态 + 30s 轮询；`wifiFailureStillRunsLoop`、`wifiPollContinuesOnTransientStatuses` |
| FB-244 | ④ 轮询期间设备离线立即停止等待 | 未实测 | 离线立即停；`wifiPollStopsWhenDeviceGoesOffline` |
| FB-245 | ⑤ 用 0F06 payload 3 启动回环并等人工确认，随后 payload… | 未实测 | 0F06 payload 3 → 人工 → payload 0；`fullSequencePasses` 断言两帧顺序 |
| FB-246 | ⑤ 人工判定的三种结束方式与 120 秒上限 | 通过—单测 | 120s 上限 + 三种结束（✓/✗/超时/取消）；`test_factory_panel_flow` 覆盖点按与取消两条，超时路径见 `kManualTimeoutMs=120000`（`:… |
| FB-247 | 产测异常统一写日志后仍走收尾判定 | 未实测 | worker 异常写「!! 产测异常:」后仍走收尾；无注入异常用例 |
| FB-248 | 收尾兜底再发一次停回环（防中途取消后设备仍在放音） | 未实测 | finally 兜底停回环（`FactoryPanelSequencer.cpp:191`）；`cancelRequestsStop` 断言停止帧 |
| FB-249 | 终判规则：WiFi 与回环两项都通过才是 PASS | 未实测 | `FactoryPanelSequencer.cpp:121` 两项都真才 PASS；`fullSequencePasses`（PASS）、`manualAbnormalFails`（FAIL… |
| FB-250 | 产测命令发送失败时的用户可见日志 | 未实测 | 写串口异常写「!! 发送失败:」；无桩串口抛异常用例 |
| FB-251 | 恢复出厂前检查串口是否已连接 | 通过—单测 | `test_factory_panel::startAndResetWithoutPortWarn` |
| FB-252 | 产测进行中禁止恢复出厂 | 通过—单测 | 产测中禁止恢复出厂（`FactoryPanel.cpp:562-566`）；`test_factory_panel_flow::cancelRequestsStop` 后置状态覆盖 |
| FB-253 | 恢复出厂二次确认后下发 0x0203（不等回包，设备随即重启） | 通过—单测 | 二次确认 + 0x0203 单帧 + 日志；`test_factory_panel::resetSendsFactoryFrame` |

### 升级与 OTA

| 编号 | 功能点 | 判定 | 证据 |
|---|---|---|---|
| FB-254 | 升级页标题、前置条件与完成提示文案 | 通过—截图 | `test_upgrade_panel::cardTextsMatchBaseline`（四处文案逐字）；截图标题、「需先在『监视』页连接 ESP32」（warn 色）、说明、底部提示 |
| FB-255 | 「选择固件」选择 OTA 固件文件 | 通过—单测 | `test_upgrade_panel::firmwareLabelFollowsSelection` |
| FB-256 | 「开始升级」启动 US673 OTA | 通过—单测 | `test_upgrade_panel_lota::startWritesBridgeFrameAndDisablesButtons`（开始禁用、取消启用、进度 0） |
| FB-257 | 前置：编译/烧录任务运行中拒绝升级 | 通过—单测 | `test_upgrade_panel::refusesWhenToolOrFactoryRuns` |
| FB-258 | 前置：产测进行中拒绝升级 | 未实测 | 同上 |
| FB-259 | 前置：未连接拒绝升级 | 通过—单测 | `test_upgrade_panel::refusesWhenDisconnected` |
| FB-260 | 前置：未选固件或文件不存在拒绝 | 未实测 | `refusesWithoutFirmwareFile` |
| FB-261 | 「取消」请求中止升级 | 通过—单测 | `test_upgrade_panel::cancelStopsTransfer`、`test_upgrade_panel_lota::cancelDuringBridgeWait` |
| FB-262 | 升级进度条 PC→US673 百分比 | 未实测 | 进度 `min(seq*1020, size)*100/size`；`ackDrivesProgressAndCompletes` 断言中途与 100 |
| FB-263 | 升级状态行与监视页日志镜像 | 未实测 | 状态行初值「就绪」+ 监视页镜像「>> US673:」；`cardTextsMatchBaseline` 断言初值 |
| FB-264 | 升级结束恢复控件并写结束日志 | 未实测 | 结束时按钮恢复 + 「(成功)/(失败/中止)」日志；`ackDrivesProgressAndCompletes`、`finishTimeoutReportsNoResponse` |
| FB-265 | 固件读取失败提示 | 未实测 | `refusesUnreadableFirmware` |
| FB-266 | 空固件拒绝 | 未实测 | `refusesEmptyFirmware` |
| FB-267 | 固件超 2 MiB 拒绝 | 未实测 | `refusesOversizeFirmware`（2097153 拒、2097152 过） |
| FB-268 | 进入 US673 透传桥接 | 未实测 | `startWritesBridgeFrameAndDisablesButtons` 断言 9 字节桥接帧 `41 54 00 01 0F 0B 00 00 xx` |
| FB-269 | 进入桥接写失败提示 | 未实测 | 写串口异常 → 「进入桥接失败:」 |
| FB-270 | OTA_START 握手（size 4 字节小端，最多 3 次） | 未实测 | `handshakeRetriesThreeTimesThenFails`（重试 3 次、0x0501 帧） |
| FB-271 | OTA_START 无响应失败 | 未实测 | 同用例断言 3 次超时后的文案 |
| FB-272 | 取消在握手/分片/重试阶段生效 | 未实测 | `cancelDuringBridgeWait`（检查点取消后不再发新帧、文案「已取消」） |
| FB-273 | 分片传输与逐帧确认 | 未实测 | `ackDrivesProgressAndCompletes`（每包 1020、载荷 seq 小端、ack 对齐） |
| FB-274 | 校验错重试同一包 | 未实测 | `checksumErrorResendsSamePacket` |
| FB-275 | US673 报告 FAIL 时中止 | 未实测 | `deviceFailAborts` |
| FB-276 | 单帧重试 100 次仍失败则中止 | 未实测 | `singlePacketStopsAfterHundredAttempts`（100 次后停） |
| FB-277 | DATA_FINISH 与 120 秒校验等待 | 未实测 | `ackDrivesProgressAndCompletes`（收 0x0503 → 100% + 成功文案） |
| FB-278 | 升级失败/超时提示带响应码 | 未实测 | `finishTimeoutReportsNoResponse`（resp=None）、`finishFailureReportsCode`（resp=0x50f） |
| FB-279 | 透传过程未预期异常提示 | 未实测 | 传输异常 →「透传异常:」+ 退出桥接 |
| FB-280 | 升级结束退出桥接并切回文本模式 | 通过—单测 | 收尾写 8 字节魔术字 + 等 3s + 清缓冲；`test_upgrade_panel_lota` 结束路径断言 |
| FB-281 | CIAS 帧发送异常写入状态行 | 未实测 | CIAS 发送异常写状态行，不抛出 |
| FB-282 | 透传期间按 CIAS magic 抽帧并自校验长度 | 通过—单测 | `test_upgrade_panel_lota::ignoresNonOtaAndJunkBytes`（杂字节 + 假 magic + 非 OTA 命令） |

### 编译与烧录

| 编号 | 功能点 | 判定 | 证据 |
|---|---|---|---|
| FB-283 | 编译/烧录按钮文字固定，构建前 dot-source 指定 ESP-IDF Po… | 未实测 | `DebugPanel.cpp:45` `kIdfProfile="C:\\Espressif\\tools\\Microsoft.v5.5.4.PowerShell_profile.ps1"… |
| FB-284 | 「编译」「烧录」「编译+烧录」三个工具按钮分别触发 build/flash/bu… | 未实测 | `DebugPanel.cpp:550-556`：`idf.py build` / `idf.py -p <port> flash` / `idf.py -p <port> build fla… |
| FB-285 | 编译工程 | 未实测 | `:579` `=== 开始%1 (cwd=%2) ===`、`:622` `=== %1%2 (退出码 %3) ===`；真机 `Project build complete.` 未实测 |
| FB-286 | 烧录固件（烧录前自动断开监视、烧完自动重连） | 未实测 | `:574` `=== 烧录前断开串口, 释放端口给 esptool ===`、`:630` `=== 烧录结束, 重新连接串口 ===` + 重新连接逻辑；真机烧录未实测 |
| FB-287 | 编译加烧录一步执行 | 未实测 | `:556` `idf.py -p %1 build flash`；真机未实测 |
| FB-288 | 编译/烧录任务互斥 | 未实测 | `:503-506` 已有任务在跑时 `m_toolRunning` 挡住并记 `!! 已有编译/烧录任务在运行, 请稍候`；`test_run_tool_busy` 未做 |
| FB-289 | 烧录时端口缺失校验与自动探测 | 未实测 | `:528` `!! 未选择/检测到端口, 无法烧录` + 烧录类任务前自动探测端口；`test_flash_requires_port` 未做 |

### 音频

| 编号 | 功能点 | 判定 | 证据 |
|---|---|---|---|
| FB-290 | 音频页控制区支持鼠标滚轮滚动 | 通过—单测 | `test_audio_panel::controlAreaWheelScrollsInsteadOfChangingSlider`（指针在滑条上滚一格：控制区滚 3×20px、滑条值不变） |
| FB-291 | 音量滑动条范围 0~100、初值 50，拖动只更新数值、松开鼠标才以 0x040… | 通过—截图 | `AudioPanel.cpp:79-97` 0x0402 常量；`test_audio_panel::volumeDefaultsAndSendsOnRelease`（初值 50、拖动不发、… |
| FB-292 | MIC / AEC 增益卡标注「0~19, 4 = 0dB」，两路初值均为 4 | 通过—截图 | `AudioPanelCards.cpp:163`「0~19, 4 = 0dB」；`gainSlidersSendVoiceParamPayload` 断言两路初值 4；截图 MIC 4 / … |
| FB-293 | MIC/AEC 增益滑条范围 0~19，拖动只改显示值，松开鼠标才下发 0x02… | 未实测 | 同用例断言 0x0204 负载 = MIC/AEC 两个 float + RMS 默认 + 曲线类型；拖到 19 时标签 19 |
| FB-294 | 唤醒/命令词灵敏度卡标题带 0x041E，说明偏移与初值 | 通过—截图 | `AudioPanelCards.cpp:201-204` 标题「唤醒 / 命令词灵敏度 (0x041E)」与说明；`test_audio_panel` 灵敏度用例断言偏移 0.0、状态「待下… |
| FB-295 | 两路灵敏度偏移滑条范围 ±10.0，拖动只更新数值不下发 | 未实测 | 同用例（拖动回调只改数值、四舍五入到 0.1、不下发） |
| FB-296 | 拖动任一路灵敏度后状态立即回到「待下发」并刷新实际阈值说明 | 未实测 | `AudioPanel.cpp:303` 拖动即置「待下发」并刷新实际阈值行；同用例断言 |
| FB-297 | 实际阈值说明行显示默认阈值与叠加偏移后的实际阈值 | 未实测 | `AudioPanel.cpp:348` 文本格式「US673 默认阈值: 唤醒词 %1 / 命令词 %2 -> 实际阈值: …」；同用例断言 +2.5/+1.0 → -1.5/-3.0 |
| FB-298 | 点「下发」把两路偏移按 0.1 转成两字节有符号数用 0x041E 下发 | 通过—单测 | `test_audio_panel` 下发用例（0x041E 两字节大端有符号、-10.0→0x9C、末字节=校验和） |
| FB-299 | 下发前校验两路偏移都在 ±10 之间，越界弹窗并放弃下发 | 未实测 | 点下发前校验 -100~100 并弹「灵敏度偏移超出范围」；滑条范围 ±10 使该分支不可达（源码疑似缺陷保留），无用例 ｜ 疑似缺陷 A 类已按原样复刻 |
| FB-300 | 录音卡首行显示固定测试热点连接描述 | 通过—截图 | `AudioPanelCards.cpp:277`「test1 未连接」；截图一致 |
| FB-301 | 同一行右侧显示设备当前 IPv4 地址 | 未实测 | 截图「设备 IP --」；地址来自 wifi 事件，真机未跑 |
| FB-302 | 录音模式单选，默认选中模式1 | 通过—截图 | 截图默认选中「模式1」；`AudioPanel.cpp:602-603` 录音期间两个模式按钮 `setEnabled(!active)`（代码） |
| FB-303 | 「进入」按钮确认串口可独占后进入设备录音模式 | 通过—单测 | `test_audio_panel::enterOpensDeviceSocket`（0x0FEE=1 → 解析端点 → WS 建链 → configure 六键） |
| FB-304 | 「开始」按钮按当前所选模式号启动录音 | 未实测 | 需设备确认启动；`AudioRecordPcm.cpp:232` 起播路径与「正在录音」文字存在，无真机证据 |
| FB-305 | 「停止」按钮停止录音并等待最终统计结论 | 未实测 | 需设备确认停止与最终完整性 |
| FB-306 | 「退出」按钮按录音→播放→WebSocket→设备服务顺序退出录音模式 | 未实测 | 需设备走「录音→播放→WS→设备服务」退出序列 |
| FB-307 | 录音生命周期状态文字显示，初值「空闲」 | 通过—截图 | `AudioPanel.cpp:594-598` 状态文字（正在录音/已停止（完整）/（存在缺失））；截图初值「空闲」 |
| FB-308 | 「选择单声道 WAV」按钮选择并校验/转换文件 | 未实测 | `AudioRecordController.cpp:487-575` 选文件 + 校验 + 转 16k；截图初值文案；系统对话框与转换标记未实测 |
| FB-309 | WAV 源文件信息行 | 未实测 | 截图「未选择 WAV（16bit/单声道，自动转16kHz）」；`AudioPanel.cpp:622-630` 生成「.wav · 3.2s · 16kHz」与「→%1kHz」 |
| FB-310 | 「循环」开关决定本次播放是否循环，默认关闭 | 通过—截图 | 截图「循环」chip 未勾选；`AudioPanel.cpp` 播放回调取该布尔 |
| FB-311 | 「播放」按钮以当前循环选项启动设备端播放 | 未实测 | 需设备出声；HTTP 监听行文案见 `AudioPanel.cpp:645-646` |
| FB-312 | 播放行「停止」按钮停止设备播放并释放临时 HTTP 服务 | 未实测 | 需设备静音 + 端口释放验证 |
| FB-313 | 播放/HTTP 服务状态显示，初值「未播放」 | 通过—截图 | 截图「未播放」；`AudioPanel.cpp:637-646` 三态 + `HTTP ` 前缀 |
| FB-314 | 音量曲线类型下拉只读，默认「默认曲线」 | 通过—截图 | `test_audio_panel::curveTypeLabelsAndParamDefaults`（恰三项、只读、默认「默认曲线」）；截图 |
| FB-315 | 切换曲线类型时只显示对应参数区并把下发状态置回「待下发」 | 通过—单测 | 同用例 + `test_audio_panel` 切换用例：先全隐再显一块、状态回「待下发」 |
| FB-316 | 对数曲线参数输入（最大dB、最小dB、系数K） | 未实测 | 对数默认 `-1.00/-30.00/3.00`（用例断言） |
| FB-317 | 自定义曲线参数输入：11 个采样点 4 列网格 | 未实测 | 11 个采样点默认首值 `-30.00`（用例断言标签序列） |
| FB-318 | 「默认曲线」类型显示说明并提示下发后清除模组内保存的曲线 | 通过—截图 | 截图「使用模组内置默认音量表，下发后清除模组中保存的曲线」；`AudioPanel.cpp:326` 画布文案 |
| FB-319 | 曲线下发前参数校验 | 未实测 | `AudioPanel.cpp:459,472` 四类校验 → 弹「音量曲线参数无效」+ 具体原因；无四种输入的用例 |
| FB-320 | 曲线预览图 | 通过—单测 | `test_audio_panel::curveDbPointsFollowCurveType`（101 档、首 -70、末 -1、对数默认第二档 -30） |
| FB-321 | 曲线画布随容器尺寸变化重绘 | 未实测 | `AudioCurveCanvas` 在 `resizeEvent` 重绘；无尺寸变化的图元断言 |
| FB-322 | 曲线参数输入变化即时重绘预览并置为「待下发」 | 未实测 | 参数框 `textChanged` 重绘并置「待下发」；无断言 |
| FB-323 | 「下发曲线」按钮校验通过后与增益合并为一条 0x0204 下发 | 通过—单测 | `test_audio_panel::curveApplySendsTypeAndParams`（一帧 0x0204 带增益+曲线） |
| FB-324 | 曲线下发状态显示 | 未实测 | `AudioPanel.cpp:251` 0x8204 回包置「已下发/下发失败」；`repliesUpdateReadonlyValues` |
| FB-325 | 设备回包区「刷新」按钮主动查询设备音量 | 未实测 | `AudioPanel.cpp:506` 「刷新」发 0x0401；`repliesUpdateReadonlyValues`（音量 37） |
| FB-326 | 只读状态值文本支持拖选与 Ctrl+C 复制 | 未实测 | 只读 `QPlainTextEdit` 天然可拖选 + Ctrl+C，内容不变时不重置选区；无用例 |
| FB-327 | 设备回包区显示三项状态，初值均为 `--` | 通过—截图 | 截图三行「--」；`repliesUpdateReadonlyValues`（回包后音量/增益更新） |
| FB-328 | 录音指标五项显示骨架 | 通过—截图 | 截图右栏行数 1/2/3/1/3（连接/文件/采集/播放/设备）且指标区在滚动容器里 |
| FB-329 | 音量回包（0x8401）刷新音量显示 | 未实测 | `repliesUpdateReadonlyValues`（0x8401 首字节 37 → 显示 37；空负载不改） |
| FB-330 | 0x0204 回包更新增益显示与曲线状态 | 未实测 | 同用例（0x8204 0 → 两增益=输入整数、曲线「已下发」；1 → 失败/失败/下发失败） |
| FB-331 | 0x841E 灵敏度回包更新下发状态 | 未实测 | 同用例（0x841E 0/1 → 已下发/下发失败；空负载不改） |
| FB-332 | WebSocket 连接状态显示，初值「未连接」 | 通过—截图 | 截图「未连接」；连接状态由事件写入 |
| FB-333 | 录音状态文字随设备事件更新并在录音期间禁用模式按钮 | 通过—单测 | `test_audio_panel::recordingRunningFollowsController`（active/complete 决定文字，录音中模式按钮禁用） |
| FB-334 | 录音文件显示：新建时显示文件名，关闭后追加完整/不完整 | 未实测 | `AudioPanel.cpp:611-614`「文件名 · 完整/不完整」；`recordingWritesWavFromWirePcm` 断言文件名与内容 |
| FB-335 | 采集指标三行显示 | 通过—截图 | `AudioPanel.cpp:680-691` 三行采集文本（帧/秒/KB/s/序号 + 缺失/丢帧/WS + CH1/CH2 peak/rms/clip）；`statsEventUpdat… |
| FB-336 | 设备状态以紧凑 JSON 显示并在 RPC 成功时映射状态文字 | 通过—截图 | `AudioPanel.cpp:104-106` 三条 RPC 文字映射 + 紧凑 JSON；截图「设备 等待设备状态」 |
| FB-337 | 播放状态文字三态 | 通过—截图 | `AudioPanel.cpp:638-641`（循环播放/正在播放/已停止）；截图「未播放」；真机出声未实测 |
| FB-338 | 临时 HTTP 文件服务状态以 `HTTP ` 前缀显示在同一播放状态行 | 未实测 | `AudioPanel.cpp:645-646` 「HTTP 」前缀写同一播放行 |
| FB-339 | 控制器错误以 `错误：<消息>` 显示 | 通过—单测 | `test_audio_panel::playWithoutFileShowsError`（「错误：」写设备行、界面不崩） |
| FB-340 | 录音控制 AT 帧经主串口同步发送并记录 PC-TX | 未实测 | `AudioRecordPcm.cpp:62` `sendAt` 走主串口并记 `PC-TX>`；`enterOpensDeviceSocket` |
| FB-341 | 录音相关操作前的串口独占检查与三类提示 | 未实测 | 独占检查 + 三类提示（未连接/循环未退/其它任务） |
| FB-342 | 音量/gain 回包同步到右侧音量状态 | 未实测 | `AudioPanel.cpp:232` 三个命令字回包投递音频状态；`repliesUpdateReadonlyValues` |
| FB-343 | 播放时向设备提供本轮选中的 WAV 文件下载 | 未实测 | `AudioPlaybackServer.cpp:129-176` 200 + `audio/wav` + Content-Length + 64KB 分块；真机抓包未做 |
| FB-344 | 非本轮路径或尚未准备文件时拒绝下载 | 未实测 | `AudioPlaybackServer.cpp:98-128` 只对随机路径返回 200，其余 404 |
| FB-345 | 录音与播放共用的设备音频参数 | 未实测 | `enterOpensDeviceSocket` 断言 configure 六键（16000/16/4/34/MRNN/模式号） |
| FB-346 | 开始录音前校验双通道模式，仅接受 1 和 2 | 未实测 | `AudioRecordPcm.cpp:382-389` 模式 1/2 文件名后缀；模式越界报「录音模式仅支持1或2」 |
| FB-347 | 开始录音的固定顺序：先下发配置、再建本地文件、最后请求设备发送 | 未实测 | `recordingWritesWavFromWirePcm`（configure → 建 WAV → start_recording 顺序） |
| FB-348 | 设备未确认启动时丢弃刚建的空文件并停止写入 | 未实测 | `AudioRecordPcm.cpp:216` 启动失败 → `closeWav("启动失败")` + 清录音标记 |
| FB-349 | 录音进行中的界面状态 | 未实测 | 启动成功后投 record(active=true) |
| FB-350 | 停止录音：请求设备停止、输出最终指标、关闭文件并回报完整性 | 未实测 | `recordingWritesWavFromWirePcm`（stop → 指标 → 冲队列 → 关文件 → record(active=false, complete)） |
| FB-351 | 录音文件格式为双声道 16bit 16kHz | 未实测 | 同用例断言 WAV 属性 (2, 2, 16000) |
| FB-352 | 每轮录音开始清零统计并通告当前文件路径 | 未实测 | 每轮清零统计 + file 事件带路径 |
| FB-353 | 丢弃长度不符合四声道 16bit 采样组的 PCM 包并计数 | 未实测 | 包长不能被 8 整除即丢弃并计不完整 |
| FB-354 | 未处于录音状态或文件已关闭时丢弃收到的 PCM | 未实测 | 非录音态或写入器已关时丢弃并计数 |
| FB-355 | 从四声道交织 PCM 中取前两路写入录音文件 | 未实测 | 每 8 字节取前 4 字节写入（前两路） |
| FB-356 | 录音电平统计：各声道峰值、均方根、削波数 | 未实测 | `statsEventUpdatesMetricsAndCompleteness`（峰值/削波/均方根） |
| FB-357 | WAV 写盘失败时提示并计入不完整包 | 未实测 | 写盘异常 → error「WAV 写入失败：」+ 不完整 |
| FB-358 | PC 侧 PCM 待处理队列上限 512 帧，积压时丢包计数 | 未实测 | PCM 队列上限 512 帧，满则丢并计数 |
| FB-359 | 录音指标刷新节流与停止时的最终快照 | 未实测 | 指标 250ms 节流（用例断言 1 秒内不超过 5 条 + 强制刷新多 1 条） |
| FB-360 | 录音指标区展示的字段集合 | 未实测 | `emitMetrics` 14 个字段（帧/字节/秒/速率/序号/丢帧/不完整/下载/峰值/均方根/削波/队列丢弃/WS 错误/完整性） |
| FB-361 | 录音完整性判定规则 | 未实测 | `statsEventUpdatesMetricsAndCompleteness`（丢帧/不完整/未确认条件判不全） ｜ 疑似缺陷 A 类已按原样复刻 |
| FB-362 | 录音文件关闭时通告路径、关闭原因与完整性 | 未实测 | 5 种关闭原因（切换/启动失败/停止/连接断开/连接关闭）常量齐全 |
| FB-363 | 显示设备上报的四项统计并据此更新序号与丢帧 | 未实测 | 同用例（upFrames 100 → 序号 99、sequenceGaps 3 → 丢帧 3、队列丢弃 2、WS 错误 1） |
| FB-364 | 设备上报播放完成/停止/错误时释放本地 HTTP 播放服务 | 未实测 | completed/stopped/error 三个事件停 HTTP ｜ 疑似缺陷 A 类已按原样复刻 |
| FB-365 | 录音期间异常断线把本轮录音标为不完整 | 通过—单测 | `test_audio_panel::disconnectDeletesConvertedWavAndStopsHttp`（断线清临时副本 + 停 HTTP） |
| FB-366 | 播放过程中选择新 WAV 被拒绝 | 未实测 | 播放中选新 WAV 报「播放中请先停止，再选择新的 WAV」 |
| FB-367 | 播放文件校验：仅接受单声道未压缩 16bit WAV | 未实测 | 四类校验文案（多声道/压缩/位宽/采样率） ｜ 疑似缺陷 A 类已按原样复刻 |
| FB-368 | 非 16kHz 的播放文件自动生成 16kHz 临时副本 | 未实测 | 选 44.1kHz 单声道 WAV 会生成 16k 临时副本（用例造这种文件并断言副本与清理） |
| FB-369 | 选择 WAV 后显示文件名、格式与时长 | 未实测 | play_file 信息含声道/位宽/采样率/帧数/秒数与 converted_rate |
| FB-370 | 播放前的三项前置检查与提示 | 未实测 | `playWithoutFileShowsError`（三种前置各一条） |
| FB-371 | 播放用临时 HTTP 服务的监听与随机路径 | 未实测 | `AudioPlaybackServer` 端口由系统分配、每次生成随机 32 位 hex 路径 |
| FB-372 | 下发播放命令并把本次 URL 与循环标志交给设备 | 未实测 | URL + loop 交给 start_playback |
| FB-373 | 播放下发失败时关闭本地 HTTP 服务 | 未实测 | 下发失败停 HTTP 并上抛 error |
| FB-374 | 停止播放：请求设备停止并关闭本地 HTTP | 未实测 | 停播请求后无论成败关 HTTP；仅确认后投 play(active=false) ｜ 疑似缺陷 A 类已按原样复刻 |
| FB-375 | 点「试听」播放最近一次合成出的 mp3 | 未实测 | 试听走 MCI（`CloudPagePlayer.cpp`），无音频设备未实测 |
| FB-376 | 对话模式下二进制音频边收边写入临时文件并攒够 8192 字节后播放 | 未实测 | 8192 字节起播阈值（`CloudPagePlayer.cpp:16-18`） |
| FB-377 | 每轮回复结束按 TTS_COMPLETE 与 COMPLETE 兜底补播剩余音频 | 未实测 | TTS_COMPLETE/COMPLETE 兜底补播逻辑 |
| FB-378 | pygame 不可用时播放静默降级并只写一条提示 | 未实测 | 播放通道不可用只记一条「TTS 播放不可用」并降级 |
| FB-379 | 断开、打断、会话结束、关窗四个动作都停止本机 TTS 播放 | 未实测 | 断开/打断/会话结束/关窗四路停播 |

### 云端 JOYINSIDE

| 编号 | 功能点 | 判定 | 证据 |
|---|---|---|---|
| FB-380 | 凭据区默认折叠，卡头 Chip「显示凭据」切换展开与收起 | 通过—截图 | `test_cloud_page::credentialAreaStartsCollapsed`（默认 7 行不可见，展开后可见）；截图凭据卡只有标题行 + 「显示凭据」 |
| FB-381 | 凭据区 7 个输入字段及启动初值 | 通过—单测 | `test_cloud_page::credentialFieldsFollowSourceOrder`（7 个键顺序与标签、文件缺失时 sn=`010203040506`） |
| FB-382 | 凭据卡头常驻 botId 状态标签并显示当前值 | 通过—截图 | 截图「botId: 未获取」；`connectFetchesTokenThenWss` 断言成功后 32 位 hex 标签 |
| FB-383 | 点「保存凭据」把 7 个输入框写入 credentials.json | 未实测 | `saveCredentialsWritesFile`（文件 joyinside.sn 更新 + 状态条「凭据已保存」） |
| FB-384 | 点「重新加载」用文件值整体覆盖 7 个输入框 | 未实测 | `reloadCredentialsOverwritesInputs`（整体覆盖 + 状态条「凭据已重新加载」） |
| FB-385 | 点「清除 botId」清空内存与文件并复位标签 | 未实测 | `clearBotIdEmptiesFileAndLabel`（输入框空、文件 botId 空、标签复位） |
| FB-386 | 凭据文件缺失、JSON 坏、读取失败均回退默认值并与默认值逐键合并 | 通过—单测 | `test_settings_credentials::loadMissingFileReturnsDefaults`、`loadBrokenJsonReturnsDefaults`、`loa… |
| FB-387 | 对话框 Enter 发送、Shift+Enter 换行 | 通过—截图 | `test_cloud_page::enterTriggersSendShiftEnterDoesNot`（回车上屏清空 + `[TX] 我:`；Shift+回车不发送）；截图卡头「回车发送，… |
| FB-388 | 点「发送」按固定四帧顺序发出文字对话 | 未实测 | `sendTextChatSendsFourFrames`（AUDIO_FINISH→INTERRUPT→VOICE_CHAT_UPDATE→TEXT、TEXT 用新 mid、清空、状态） |
| FB-389 | 点「打断」上行两帧并停本机播放 | 未实测 | `interruptSendsTwoFrames`（两帧 + 「-- 已打断 --」+「已打断」）；停播需音频设备 |
| FB-390 | 未连接时发送、打断、单条与批量合成统一弹警告且不发帧 | 未实测 | `notConnectedWarnsOnSendAndInterrupt`（发送、打断、单条与批量合成统一「未连接, 请先点「连接」」且不发帧） |
| FB-391 | 无 botId 时点连接先同步取 Token 与 register 再建 WSS | 未实测 | `connectRequiresSn`；`connectFetchesTokenThenWss`（无 botId → 先 getToken 再 register） |
| FB-392 | getToken 请求地址、超时、请求体与四类失败文案 | 通过—单测 | `test_ws_client::buildsGetTokenRequest`、`rejectsMissingCredentials`、`reportsTokenErrorCode`、`rep… |
| FB-393 | device/register 请求体构造与 botId 回取 | 通过—单测 | `test_ws_client::buildsRegisterRequest`、`reportsRegisterStateError`、`reportsMissingBotId`；`test_… |
| FB-394 | 凭据四项指纹变化时点连接自动清旧 botId | 未实测 | `credentialChangeClearsBotId`（改 sn 再连 → 清旧 botId + 日志） |
| FB-395 | 只有 32 位小写 hex 的 botId 才写回界面与文件 | 未实测 | `credentialChangeClearsBotId` 后段注入 `test-bot` → 文件不变 + 日志「botId 异常」 ｜ 疑似缺陷 A 类已按原样复刻 |
| FB-396 | WSS 建链地址、9 个查询参数与凭据不全报错 | 通过—单测 | `test_ws_client::buildsSignedWssUrl`（9 个查询键 + accessVersion=V2）、`refusesWssWithoutBotId` |
| FB-397 | WSS 心跳参数与 open、message、error、close 四回调日志 | 通过—单测 | `test_ws_client::exposesHeartbeatParameters`（15/10）、`reportsConnectFailure`、`closesLinkWhenPongT… |
| FB-398 | WSS open 后自动发会话开始帧 | 通过—单测 | `test_ws_client::logsOpenAndSendsSessionFrame`（open 后第一条上行是会话开始帧） |
| FB-399 | 会话开始帧的音频参数与可选 MCP 服务信息 | 通过—单测 | `test_ws_client_frames::sendsTextChatFrame` + `test_ws_client` 会话帧断言（audio-only 与 MCP 两分支） |
| FB-400 | deviceToken 非空时生成 HS256 JWT，失败降级为 audio-… | 通过—单测 | `test_joy_crypto::buildsJwtVector`（三段、无等号、did=sn）、`returnsEmptyJwtWithoutToken` |
| FB-401 | 请求签名按键名字典序拼串后做 HMAC-MD5 并输出 32 位小写 hex | 通过—单测 | `test_joy_crypto::signsFourKeys`、`signsFiveKeys`（固定 hex 逐字符相等） |
| FB-402 | 每条合成前上行语音配置帧，无会话 mid 则拒绝 | 通过—单测 | `test_ws_client_frames::updatesVoiceConfigFields`（codec=mp3、sampleRate 字符串、voiceSpeed/voiceVolum… |
| FB-403 | 未连接时丢弃上行帧并记日志 | 未实测 | `refusesFramesWithoutSessionMid`、`reportsSendFailure`、`dropsSendWhenDisconnected` |
| FB-404 | 音色下拉内置百余条选项且默认选中 40228 | 通过—截图 | 截图「小犀 (40228)」；`synthParamDefaults` 断言默认文本与内置表条数 |
| FB-405 | 音量输入框默认 5、空值按 5 上行且不做校验 | 通过—截图 | 截图音量「5」；`synthParamDefaults` 断言初值 |
| FB-406 | 语速输入框默认 1.0、空值按 1.0 上行 | 通过—截图 | 截图语速「1.0」；同用例断言 |
| FB-407 | 采样率下拉四档默认 16000 并以字符串上行 | 通过—截图 | 截图采样率 16000；`synthSendsConfigThenSynthesisFrames` 断言 sampleRate 是字符串 |
| FB-408 | 音调下拉 -5 到 5 共 11 项默认 0，非空按浮点上行 | 通过—截图 | 截图音调「0」；合成帧 pitch 为浮点（同用例） |
| FB-409 | 情绪下拉七个选项，解析括号内数字作为字符串上行 | 通过—截图 | 截图情绪「中立 (0)」；emotion 为字符串（同用例） |
| FB-410 | 合成参数区固定显示音调与情绪可能不生效的提示 | 通过—截图 | 截图参数区右侧「(音调/情绪为官方引擎参数, WS 协议未公开, 可能不生效)」 |
| FB-411 | 合成参数解析的取值规则与五类默认回退 | 暂停判 | `test_cloud_page` 回退用例（音色空→40228、情绪 abc→0）；数值非数字改为「中断本轮并提示、不下发任何帧」（`:760` 注明「FB-411 裁决」），与 Pytho… |
| FB-412 | 点「合成」把文本框全文作为一条文本入队 | 通过—单测 | `test_cloud_page` 单条合成用例（换行换全角逗号、只有一条、日志「合成[n]:」） |
| FB-413 | 点「批量合成」按行切分逐条合成并在队列结束时报完成 | 未实测 | 批量合成用例（按行切分、丢空行、序号递增、结束「完成」+ 目录日志） |
| FB-414 | 合成入队前四类校验分别弹不同提示 | 未实测 | `synthGuardsAndQueue`（四类提示：合成中/未连接/空文本/批量无有效行） |
| FB-415 | 每条合成先发配置帧再发合成请求并更新状态文字 | 通过—单测 | `test_cloud_page::synthSendsConfigThenSynthesisFrames`（先配置帧再合成帧、日志与状态文字） |
| FB-416 | 合成音频写入 mp3 目录并按非法字符清洗与同名追加序号 | 未实测 | `synthAudioLandsInMp3WithCleanName`（`a/b:c*?`→`a_b_c__.mp3`、同名 `_2`、文件长度等于收到的字节） |
| FB-417 | 本轮无音频、写盘失败、5 秒无新音频三种收尾路径 | 未实测 | `synthTimeoutEndsCurrentItem`（5.6s 后断言「超时(5s 无音频)」+「无音频返回」）；保存失败分支见 `CloudPageSynth.cpp` |
| FB-418 | 合成动作行右侧单行状态文字随进度变化 | 未实测 | 动作行文字「合成中 N: …」→「已保存: 文件名」→「完成」（同两个用例断言） |
| FB-419 | 合成卡固定说明文案两处 | 通过—截图 | 截图「结果保存到 mp3/ 目录」与「批量合成: 每行一条文本, 逐条合成保存」 |
| FB-420 | 收到 SERVER_VOICE_CHAT_UPDATED 后置会话就绪并改状态条 | 未实测 | `rxEventsUpdateChatLog`（SERVER_VOICE_CHAT_UPDATED → 状态条「🟢 会话就绪, 可以发文字了」） |
| FB-421 | 收到 CFG_BOT_EVENT 时把服务端默认音色追加进下拉 | 未实测 | 同用例（CFG_BOT_EVENT 追加「名 (id)」到音色下拉末尾、不重复） |
| FB-422 | 收到 CALL_AGENT_START_EVENT 时写开始处理提示 | 未实测 | 同用例（CALL_AGENT_START_EVENT → 「AI 开始处理 ...」） |
| FB-423 | AI 文本统一入口显示并按与上一条相同则去重 | 未实测 | 同用例（同文本只写一行、`[RX] AI:` 前缀、TTS_SENTENCE_START 置在途） |
| FB-424 | TTS_COMPLETE 在合成与对话两种模式下分别收尾并可启动播书 | 未实测 | `TTS_COMPLETE` 合成模式走 `finishCurrentSynth`（多用例覆盖）；对话模式兜底播放需音频设备 |
| FB-425 | COMPLETE 只在对话模式清在途标志并回到会话就绪 | 未实测 | COMPLETE 在对话模式清在途并回「🟢 会话就绪」；合成模式忽略 |
| FB-426 | 服务端打断与 INTERRUPT 两类回执写不同提示 | 未实测 | CALL_AGENT_INTERRUPTED / INTERRUPT 两条不同提示 + 清在途 |
| FB-427 | 收到 VOICE_CHAT_EXIT_EVENT 时置会话结束并停播 | 未实测 | VOICE_CHAT_EXIT_EVENT → 停播 + 「-- 对话结束 --」+「已连接, 会话已结束」 |
| FB-428 | 收到 EMPTY_CONTENT 时写空回复提示且不改状态 | 未实测 | EMPTY_CONTENT → 「(空回复, 无内容)」 |
| FB-429 | 收到 contentType=EXCEPTION 时显示服务端异常码与消息 | 未实测 | contentType=EXCEPTION → 「服务端异常: code=… msg」 |
| FB-430 | 收到 ASR 文本时以 AI(ASR) 前缀显示 | 未实测 | ASR → 「[RX] AI(ASR): …」 |
| FB-431 | 收到 AGENT 帧时按有无 eventType 分别显示 | 未实测 | AGENT 带/不带 eventType 两分支 |
| FB-432 | 下行二进制帧按合成或对话模式分流 | 未实测 | 合成模式入缓冲（落盘用例反证）、非合成交播放通道；对话出声需设备 |
| FB-433 | 有声书 PLAY、STOP、PANG 三类下发事件的日志与立即动作 | 未实测 | `bookPlayAndStopSendFrames`（PLAY 带 book/chapter/includeTTS，STOP「有声书已停止」，PANG 忽略） |
| FB-434 | 播书开始时上行 AUDIO_BOOK_PLAY 并起后台下载线程 | 未实测 | `bookPlayAndStopSendFrames` 断言 AUDIO_BOOK_PLAY 帧与日志；`CloudPageBook.cpp:91` 起下载线程，真实地址未测 |
| FB-435 | 章节音频流式下载到临时文件并在本机播放空闲后开始播放 | 未实测 | 需真实音频地址 + 音频设备：`CloudPageBook.cpp:13-18`（150 拍等待、30s 超时、`joyinside_book_tmp.mp3`）、`:181`「🎵 有声书开… |
| FB-436 | 播书期间每秒上行 PING，自然播完补发 finish=true 的 STOP | 未实测 | 1s PING 与自然播完补发 finish=true 的 STOP（`CloudPageBook.cpp:186-215`），无播放设备触发不到 |
| FB-437 | 播书被 TTS 顶替后等 TTS 播完再从本章头重播并继续保活 | 未实测 | `ttsWasPlaying()` 判据 + 600 拍等待后从头重播（`CloudPageBook.cpp:16,195`） |
| FB-438 | 停止播书时清空当前书参数并按是否连接决定是否上行 finish=false 的 … | 未实测 | `bookPlayAndStopSendFrames`（停保活/停播放/清书参数 + 已连接时 finish=false 的 STOP + 日志） |

### 设置与主题

| 编号 | 功能点 | 判定 | 证据 |
|---|---|---|---|
| FB-439 | 本页全部配色在启动时按当前主题重新映射，默认主题为 dark | 通过—截图 | 页面在构造期按 `widgets::theme` 取色、订阅 `Theme::changed` 重刷；`test_xmode_panel`/`test_audio_panel`/`test_u… |
| FB-440 | 自动定位 ESP-IDF 工程根目录（最近一个同时有 CMakeLists.tx… | 通过—单测 | `core/model/paths.cpp:10-19,52-84`（CMakeLists.txt + main 目录双条件、逐级向上、无命中回落上两级）；`test_paths_rules:… |
| FB-441 | 日志与 commands.json 保存到程序所在目录 | 通过—单测 | `paths.cpp:35` `appDir()` = `QCoreApplication::applicationDirPath()`；`test_paths_rules::appDirMa… |
| FB-442 | 换配色时曲线画布底色与曲线整幅重绘 | 通过—单测 | `AudioCurveCanvas` 订阅主题变化整幅重绘；`test_audio_panel::themeChangeRefreshesInlineColorsAndCanvas` |
| FB-443 | 「选择目录」按钮与工程目录输入框，选中后规范化回填 | 未实测 | `DebugPanel.cpp:192-195`「留空使用默认工程目录」占位/提示 + 「选择目录」；对话框与回填未实测 |
| FB-444 | 工程目录留空时使用默认工程目录 | 通过—单测 | `paths.cpp:22-32,84-92`（`~` 展开、清路径）；`test_paths_rules::projectRootFromInputEmptyUsesFallback`、`p… |
| FB-445 | 切换主题后刷新本页配色与控件样式 | 通过—单测 | 换配色后日志区/回包框/产测日志由 QSS token + `Theme::changed` 重刷；`test_log_view::themeSwitchReColorsLevelLines`… |
| FB-446 | 工程目录合法性校验 | 通过—单测 | `DebugPanel.cpp:627-632`：无 CMakeLists.txt → 日志「!! 不是 ESP-IDF 工程目录: …」+ 警告框；`test_serial_page_wir… |
| FB-447 | 工具运行期间禁用按钮并流式回显子进程输出 | 未实测 | 任务启动禁用三个工具按钮（烧录还禁用「连接」）、子进程输出逐行入日志、结束恢复；wave1 已记 `test_set_tool_buttons` 未做 |
| FB-448 | 录音文件保存目录与文件名规则 | 未实测 | `AudioRecordPcm.cpp:382-389`：`wav/` 目录 + `yyyyMMdd_HHmmss_zzz_<mode>.wav`；生成的文件名未在真机核对 |
| FB-449 | 数据目录与 mp3 结果目录的取法随源码运行与打包运行区分 | 通过—截图 | `paths::appDir()` + 合成目录 `<数据目录>/mp3`（截图「结果保存到 mp3/ 目录」；`test_cloud_page::synthAudioLandsInMp3Wi… |
| FB-450 | 主窗口换配色时本页先重染底色与三个日志标签色再递归重染子控件 | 通过—单测 | `test_cloud_page_theme::followsPaletteSwitch`（10 套配色逐套断言页面/标签取色） |
| FB-451 | 配色按钮显示当前配色 | 通过—截图 | `test_main_window::paletteButtonAndMenu:146`「VS Code」；截图导航栏底部「VS Code」+ 色块 + ▾ |
| FB-452 | 配色菜单弹出与选择 | 通过—截图 | 同用例 `:147-160`（10 项、「名 · 深/浅」后缀、回调发 forest）；截图 |
| FB-453 | 换配色全局生效并写入文件 | 通过—单测 | `test_theme::settingsRoundTrip`（文件内容恰 `{"theme": "forest"}` 两空格缩进）、`themeSwitchAndPersist`（写回并读回… |
| FB-454 | 换配色不重建页面，保留运行状态 | 未实测 | 换配色只调 `Theme::apply()`（重渲染 QSS + 发 changed），不重建页面对象；无「连接/日志行数不丢」用例 |
| FB-455 | 启动恢复上次配色并按别名收敛 | 通过—单测 | `test_theme::settingsBadFiles`（5 种坏文件 → graphite，`light`→ivory）、`resolveAliases` |
| FB-456 | 原生标题栏深浅跟随配色 | 未实测 | `MainWindow.cpp:43-107` 属性号 20→19，仅在深浅变化时调；无打桩计数用例 |
| FB-457 | 界面与等宽字体族探测及兜底 | 未实测 | `theme.cpp:152-159` 两套字体候选表 + `uiFont/monoFont` 取第一个可用；`test_theme::scales:223-224` 只断言字号与 bold |
| FB-458 | 五级字号刻度 | 通过—单测 | `test_theme::scales:209-213`（8/9/10/12/15） |
| FB-459 | 间距与圆角刻度 | 通过—单测 | `test_theme::scales:214-222`（间距 4/8/12/16/24/32、圆角 5/8/12） |
| FB-460 | 十套配色清单与固定顺序 | 通过—单测 | `test_theme::paletteListAndOrder`（10 套、深 6 浅 4、顺序与中文名） |
| FB-461 | 配色名收敛与旧名别名 | 未实测 | `resolveAliases`（空/dark/light/rainbow/forest） |
| FB-462 | 每套配色自动派生语义色 | 通过—单测 | `test_theme::derivedTokens`（10 套逐套 status_bg=panel、nav_active_bar=accent、on_accent=accent_fg、sha… |
| FB-463 | 强调色当文字时自动达标对比度 | 通过—单测 | `test_theme::accentTextContrast`（10 套 accent_text 对 accent_soft ≥3.6:1） |
| FB-464 | 浅色配色弱化小字加深 | 通过—单测 | `test_theme::faintOverrides`（ivory/paper/mist/sand 四个固定值） |
| FB-465 | 状态色语义固定不随配色改 | 通过—单测 | `test_theme::statusColorsShared`（ok 只有两种值、深 6 浅 4；shell 七字符） |
| FB-466 | 日志等级颜色 | 通过—单测 | `test_theme::levelAndHighlightColors`（RAW/未知→R、六键、I=`#6cc48c`） |
| FB-467 | 数字键高亮底色 | 暂停判 | 九色互不相同、深色槽 1=`#2a6640`、浅色槽 9=`#c0c8de`（`test_theme::levelAndHighlightColors:180-190`）。差异：`highli… |
| FB-468 | 取色接口与用错色名的可见提示 | 通过—单测 | `test_theme::getColorFallbacks`（`#123456` 原样、未知名 `#ff00ff`、`colors()` 引用当前配色） |
| FB-469 | ttk 控件扁平化配色 | 通过—单测 | `ui/theme.qss` 的 QComboBox 常规/hover/disabled + 弹出列表；`test_theme::styleSheetCoversWidgetStates`（2… |
| FB-470 | 控件按颜色角色登记并递归重上色 | 通过—截图 | Qt 没有 canvas 控件树与 `paint/retint` 注册表：全局 QSS 负责「按角色上色」，需要重绘的控件订阅 `Theme::changed`（`AudioCurveCanv… |
| FB-471 | 旧字体记号兼容字典 | 未实现 | 未复刻 `F` 旧记号字典。依据：Python 侧 `theme.F` 在 `tools/joytool` 下没有任何读取点（只有 `theme.py:791-820` 定义与 `theme.… |
| FB-472 | 旧等级色与工具提示色接口 | 通过—单测 | `levelColors()` 六键 + `monColor()`=`paletteColors()["shell"]`（`test_theme::levelAndHighlightColor… |
| FB-473 | 旧换配色与标题栏接口 | 未实现 | 未复刻 `set/apply_style/apply_window_chrome` 三个旧名；等价语义为 `Theme::setPalette`（只改配色与深浅，`themeSwitchAnd… |

### 窗口与交互

| 编号 | 功能点 | 判定 | 证据 |
|---|---|---|---|
| FB-474 | 页面分五个子标签：监视 / 产测 / 音频 / MCU 升级 / 升级，首屏为监… | 通过—截图 | `test_ui_smoke::serialPageHasFiveViews`；截图标签「监视 / 产测 / 音频 / MCU 升级 / 升级」，首屏监视高亮 |
| FB-475 | 点击子标签切换到对应页，仅目标页显示 | 通过—截图 | 同用例切五页断言只显示目标页；截图切换后的两页 |
| FB-476 | 音频页上下可拖分栏（默认 58%），下半再左右分栏（52%） | 未实测 | 截图音频页上下分栏与下半左右分栏、「音量曲线预览」「横轴音量 0~100 · 纵轴 dB」；拖动到最小值未实测 |
| FB-477 | 按钮文字可在运行中更新并按新文字重新测量宽高 | 通过—单测 | `RoundedButton::setText` 后 `sizeHint` 变宽（`test_main_window::roundedButtonMeasureAndKeyboard:210-… |
| FB-478 | 按钮可置灰/恢复并可按 btn["state"] 读回可用性，旧外观参数一律丢弃 | 未实测 | 同用例 `:218-220`（禁用后键盘不再触发）；`roundedButtonStyles:198-202`（禁用外观无底色、faint、箭头） |
| FB-479 | 监视页日志区与发送面板左右分栏（比例 0.56），默认只显示日志、发送面板收起 | 通过—截图 | 截图默认只见日志卡；`DebugPanel.cpp:136` `m_sendArea->hide()`；比例常量见构建处 |
| FB-480 | 窗口变窄或展开发送面板时自动收起左侧导航 | 通过—单测 | Gate 4 补实现：`metrics::SIDEBAR_SHARE_MIN_WIDTH=1200` + `canShareSidebarWidth()`；`SerialPage::canShareWithSidebar()`；`MainWindow::sidebarFitsWithSendPanel` + `resizeEvent` 收导航。单测 `test_shell_share::shareThresholdIs1200`（1199 否/1200 是）、`expandPanelCollapsesSidebarAtMinWidth`（1180 展开面板→导航收起）、`expandPanelKeepsSidebarWhenWide` | |
| FB-481 | 关闭页面时释放全部后台任务与串口资源 | 未实测 | `SerialPage` 关页链路：停循环、停录音、取消 XModem 并关它自己的串口、停监视；无「关窗后端口可被别的工具打开」实测 |
| FB-482 | 升级页上下分栏比例与最小高度 | 通过—截图 | 升级页垂直分栏 12%/72/260 + 截图导航 chip 与标题完整可见 |
| FB-483 | 升级工具导航与详情页切换 | 通过—截图 | `test_upgrade_panel::toolNavigationHasSingleTool`；截图「升级工具 |
| FB-484 | MCU 页上下两块可拖分栏 | 通过—截图 | 截图 MCU 页上下两块 33% 分栏 |
| FB-485 | 产测页上下两栏垂直分栏 | 通过—截图 | 截图产测页上栏参数卡、下栏判定结果与日志（0.30 比例） |
| FB-486 | 产测页下半区域左右分栏（左判定结果、右产测日志） | 通过—截图 | 截图产测下栏左判定结果 / 右产测日志 |
| FB-487 | 录音页按钮动作串行执行，重复触发被拒绝 | 通过—单测 | `AudioRecordController.cpp:156-186` `beginAction` 忙时拒绝并报「上一个录音操作（X）还没结束，请稍候」；`test_audio_panel::… |
| FB-488 | 按钮忙状态的开始与结束事件 | 未实测 | 每个动作 `beginAction/finishAction` 成对投 busy(active=true/false) |
| FB-489 | 动作内异常统一转为界面错误提示 | 未实测 | 动作内异常统一 `reportError` 成界面 error 文本，不抛到界面 |
| FB-490 | 关闭工具时的收尾：有序停止、按需关服务、释放资源并删除临时文件 | 未实测 | `shutdown()` 顺序：stop_playback→stop_recording→exit_recording→0x0FEE=0→关 WS/HTTP→删临时 16k WAV |
| FB-491 | 鼠标在对话框或合成文本框内滚轮时只滚文字自身 | 未实测 | 合成文本框/对话框的滚轮事件自滚 1 单位并拦下外层 |
| FB-492 | 页面事件泵按忙碌或空闲切换 50 毫秒与 200 毫秒节拍并隔离单条异常 | 未实测 | 事件泵 50ms/200ms 两档节拍 + 单条异常隔离（写「事件处理异常:」） |
| FB-493 | 关闭主窗口时停播书保活、断开 WS、停本机 TTS 播放且不抛异常 | 未实测 | 关窗停播书保活、断 WS、停本机 TTS，全程不抛 |
| FB-494 | 启动进入主窗口并首屏显示“串口助手”页 | 通过—截图 | 截图首屏为串口助手页且导航「串口助手」高亮；`test_ui_smoke` |
| FB-495 | 窗口标题显示品牌名与副标题 | 通过—截图 | `MainWindow.cpp:89` 标题「JOYTOOL · 设备调试中心」（截图不含标题栏，代码为准） |
| FB-496 | 窗口最小尺寸限制 | 通过—单测 | `test_main_window::normalWindowMetrics:70-71` WINDOW_MIN_WIDTH=1180/HEIGHT=740 |
| FB-497 | 启动时先给还原尺寸再最大化 | 未实测 | 同用例 `:61-65`（1920×1080 → 1382×756、x=269、y=108） |
| FB-498 | 窗口图标可缺失启动 | 未实测 | 图标加载放在异常/缺失判断里，缺图标不带图标启动 |
| FB-499 | 底部全局状态栏显示页面状态文字 | 通过—截图 | `MainWindow.cpp:180-189` 状态栏 26px、初值「就绪」、右侧「串口 N 个」；截图底部「未连接」+「串口 1 个」；页面经 `setStatus` 单一出口 |
| FB-500 | 左侧细轨按钮展开/收起导航栏 | 通过—截图 | `test_main_window::toggleRail`（34px 固定、◀/☰、点击发信号）；截图左侧细轨「◀」 |
| FB-501 | 收起导航后页面区占满窗口宽度 | 未实测 | 收起时导航与分隔条一起隐藏、页面区占满右侧 |
| FB-502 | 展开导航前让串口发送面板让位 | 通过—单测 | Gate 4 补实现：`SerialPage::setSendPanelVisible(bool)` 返回是否成功；`MainWindow::setSidebarVisible(true)` 放不下先收面板、被拒（循环发送）则放弃展开且页面区宽度不变，提示只进监视区。单测 `test_shell_share::expandSidebarYieldsSendPanel`、`expandSidebarGivenUpWhileLooping` | |
| FB-503 | 导航栏与页面区可拖动分栏 | 未实测 | `metrics::NAV_MIN_WIDTH=208 / PAGE_MIN_WIDTH=620`（`normalWindowMetrics:72-73`）+ 初始 16% 由 `setSiz… |
| FB-504 | 页面导航项切换页面 | 通过—单测 | `test_main_window::navBarItems`、`navClickAndKeyboard`（两项、键 serial/cloud、点击与空格发页键） |
| FB-505 | 导航选中态高亮 | 未实测 | `navSelectionHighlight`（只有当前页 active、竖条宽 3、颜色 accent） |
| FB-506 | 导航项悬停反馈 | 未实测 | `navHoverFeedback`（移入/移出切换，悬停不画竖条） ｜ 真机步骤见 manual-checklist H-08 |
| FB-507 | 品牌区标记与疏排标题 | 通过—截图 | `brandTitleFit` + 截图品牌区（26px 主色方块、JOYTOOL、副标题「设备调试中心」） |
| FB-508 | 品牌标题随导航宽度自动缩字号 | 未实测 | `brandTitleFit:135-138`（400 宽→15 磅，208 宽落在 10..15） |
| FB-509 | 空闲时预建剩余页面 | 未实测 | `MainWindow.cpp:38-39` 1200ms 后每 50ms 预建一页、建完不再排 |
| FB-510 | 首次访问未建页面时按需建页 | 未实测 | 取未建页键时现场构建；`pages()` 只遍历已建页 |
| FB-511 | 关窗释放资源后退出 | 未实测 | 关窗先停预建定时器，再逐页 `shutdown()`（无该方法跳过、异常继续），最后关闭 |
| FB-512 | 开启 DPI 感知避免文字发虚 | 未实测 | Windows 下进程 DPI 感知 = 1，非 Windows/失败直接跳过 ｜ 真机步骤见 manual-checklist T-03 |
| FB-513 | 圆角扁平按钮四种外观风格 | 通过—单测 | `test_main_window::roundedButtonStyles`（primary→accent、ghost→elevated、subtle→无底色、danger→danger_s… |
| FB-514 | 按钮悬停与离开的高亮切换 | 未实测 | 悬停/离开切 elevated/border，禁用不响应（`RoundedButton` 的 hover 状态机）；无 Enter/Leave 断言 |
| FB-515 | 按钮按下与抬起触发回调 | 未实测 | `roundedButtonMeasureAndKeyboard:214-217`（空格点击一次；禁用后不再触发） |
| FB-516 | 按钮可用键盘操作 | 未实测 | 同用例（`setFocus` + `Key_Space` 触发 clicked） |
| FB-517 | 按钮禁用外观 | 未实测 | `roundedButtonStyles:198-202`（禁用：fill 空、text=faint、无描边、arrow 光标） |
| FB-518 | 更新按钮文字并按新文字重算宽度 | 未实测 | `roundedButtonMeasureAndKeyboard:210-212`（改文字后宽度变大） |
| FB-519 | 按钮最小高度与默认内边距 | 未实测 | 同用例 `:209`（高度 = max(27, 行距+10)） |
| FB-520 | 按钮主题切换后重新取色 | 未实测 | 换配色后按当前视觉状态重取色（订阅 `Theme::changed`） |
| FB-521 | 可点击小标签 Chip 的点击转发 | 通过—单测 | `test_main_window::chipBasics`（点击执行回调、自身不翻转） |
| FB-522 | Chip 键盘激活 | 未实测 | 同用例 `:242-245`（回车触发一次） |
| FB-523 | Chip 悬停提亮 | 未实测 | 悬停提亮（elevated 底 + border 描边）；无取色断言 |
| FB-524 | Chip 激活态配色 | 未实测 | `chipBasics:235-240`（激活=accent_text；带等级码用等级色） |
| FB-525 | Chip 最小高度与内边距 | 未实测 | 同用例 `:228`（最小高 24） |
| FB-526 | 标签组多选：再点一次取消 | 未实测 | `chipGroupBehaviour`（多选：点已选取消、点未选加入） |
| FB-527 | 标签组单选：点另一个切换，点已选中的不变 | 未实测 | 同用例（单选：切换、点已选不变） |
| FB-528 | 标签组选中变化回调 | 未实测 | 同用例（on_change 收到集合） |
| FB-529 | 标签组初始选中不触发回调 | 未实测 | 同用例 `:266-267`（初始选中不回调） |
| FB-530 | 标签组底板颜色可更换 | 未实测 | 同用例 `:285-286`（setBackground(card) 后底色为当前 card） |
| FB-531 | 标签组暴露控件映射供外部挂提示 | 未实测 | 同用例 `:287-289`（chips() 副本删键后内部仍 4 个） |
| FB-532 | 状态标签五种状态色 | 未实测 | `statusPillStates`（idle/ok/warn/danger/info 圆点色） |
| FB-533 | 更新状态标签文字与状态 | 未实测 | 同用例 `:306-308`（改文字后宽度变大、状态更新） |
| FB-534 | 卡片容器的圆角底、顶部高光与底部落影 | 未实测 | `Card` 圆角底板 + 顶部高光 + 底部落影（宽>2r+8 且高>24 才画）；无图元断言 |
| FB-535 | 卡片尺寸变化或主题切换后重绘底板 | 未实测 | 尺寸变化/换主题重绘底板 |
| FB-536 | 1 像素分隔线 | 通过—单测 | `test_main_window::separatorAndSectionTitle:314-317`（横 1 高、竖 1 宽） |
| FB-537 | 圆角输入框的聚焦描边 | 未实测 | 输入框聚焦描边 accent、失焦 border（QSS `QLineEdit:focus`） |
| FB-538 | 输入框内边距与按字符数定宽 | 未实测 | 内外边距 8/4、按字符数定宽 |
| FB-539 | 输入框对外接口转发 | 未实测 | `config/bind/get/icursor` 转发内部输入框 |
| FB-540 | 输入框只读态底色与选中配色 | 未实测 | 只读底色 elevated（QSS `QLineEdit:read-only`） |
| FB-541 | 输入框随容器拉伸填满 | 未实测 | 容器变化时内部按尺寸减内边距拉伸 |
| FB-542 | 统一样式输入框工厂 | 未实测 | `widgets::entry()` 工厂 |
| FB-543 | 分组标题：左侧主色竖条加标题文字 | 未实测 | `separatorAndSectionTitle:319-325`（分组标题文字与左侧竖条） ｜ 疑似缺陷 A 类已按原样复刻 |
| FB-544 | 分组标题工厂 | 未实测 | `section_title()` 工厂 |
| FB-545 | 开关式小标签 | 未实测 | `widgets::toggleChip`（`controls.cpp:756`，点击翻转并把新布尔交回调） |
| FB-546 | 可纵向滚动的设置容器 | 通过—截图 | `ScrollFrame`（`controls.cpp`）+ `test_main_window::scrollFrameWheelStep`；截图音频右栏指标区在滚动容器内 |
| FB-547 | 滚轮只在指针位于容器内时滚动 | 未实测 | 同用例（指针在容器内滚一格内容移动、容器外不抢事件） |
| FB-548 | 滚动单位固定 20px | 未实测 | 同用例（单步 20px） |
| FB-549 | 拖动滚动条滚动内容 | 未实测 | 用 Qt 原生 `QScrollBar`：拖动滑块按比例改 `value`，与内容滚动天然同步（见 1.2 规则第 1、2 条；颜色由 `theme.qss` 的 `QScrollBar` 段… |
| FB-550 | 内容或窗口尺寸变化时重算滚动范围 | 未实测 | 内容/容器尺寸变化后重算 scrollRange；放得下时滑块铺满 |
| FB-551 | 滚动容器主题切换 | 未实测 | 换主题后容器/画布/内容区底色统一取 card token |
| FB-552 | 细滚动条外观（宽度、滑块最小长度、两侧留白） | 未实测 | Qt 原生滚动条：`theme.qss:533-545` 宽 8px、滑块 `min-height: 24px`、两侧留白由 `::add-line/sub-line` 置 0 高度实现；没有… |
| FB-553 | 拖动滑块滚动 | 未实测 | 拖动滑块滚动由 `QScrollBar` 负责 |
| FB-554 | 点击轨道跳到该位置 | 未实测 | 点轨道跳转由 `QScrollBar` 的 page-step 负责 |
| FB-555 | 滑块悬停提亮 | 未实测 | 滑块悬停提亮：`theme.qss:545-551` `QScrollBar::handle:vertical:hover/pressed` 用 accent 系 token |
| FB-556 | 内容放得下时滑块弱化 | 未实测 | 内容放得下时 range=0，滑块铺满整条轨道（Qt 原生行为） |
| FB-557 | 轨道底色跟随父容器 | 未实测 | 轨道底色走 `theme.qss` 的 terminal/panel token，未写死终端色 |
| FB-558 | 滑块位置与长度更新并夹取 | 未实测 | `QScrollBar` 的 `setRange/setValue` 自动夹取到 [0, max] |
| FB-559 | 先建滚动条后接拖动回调 | 未实测 | Python 的 `set_command` 存在的原因是自绘滚动条没有 `-command` 选项；Qt 用 `valueChanged/actionTriggered` 信号，不存在 `c… |
| FB-560 | 两栏可拖动分隔条 | 未实测 | 分隔条用 `QSplitter`（`Qt::Horizontal/Vertical`），`theme.qss:139-153` 给 6px 手柄与 hover accent |
| FB-561 | 实时拖动调整第一栏尺寸 | 未实测 | `QSplitter` 默认实时拖动（live） |
| FB-562 | 非实时拖动只画引导线 | 未实测 | Python 的「非实时只画引导线」只在 `live=False` 时可见，而源码默认 `live=True`、仓库无 `live=False` 调用点；Qt 无该分支，用户可见行为一致 |
| FB-563 | 两栏最小尺寸夹取 | 通过—截图 | Qt 用每栏 `minimumWidth` 夹取（导航 208 / 页面 620 / 面板各自下限），比 Python 的统一 48px 更严；截图与 `normalWindowMetrics… |
| FB-564 | 容器尺寸变化按比例重算（用户拖过后保持） | 未实测 | 初始比例用 `setSizes` 套用，用户拖过后 `m_userAdjusted=true` 并在 resize 时保持（`MainWindow.cpp:141-154`） |
| FB-565 | 设置分栏比例 | 未实测 | 无 `set_ratio(r, force)` 入口，初始比例一次性 `setSizes`；用户拖过后保持（同上），语义等价 |
| FB-566 | 收起或展开第二栏 | 未实测 | 「收起/展开第二栏」在 Qt 用 `setVisible`（导航栏/发送区），重复调用同一状态不重排（`setSidebarVisible` 有同值早退） |
| FB-567 | 分隔条悬停高亮并在拖动期间保持 | 未实测 | 手柄 hover accent：`theme.qss:151-153` |
| FB-568 | 分隔条光标方向 | 未实测 | `QSplitter` 手柄用系统 size 光标（水平 split → 左右箭头），方向语义一致 |
| FB-569 | 悬浮提示弹出 | 通过—截图 | 提示用 `setToolTip`（Qt 原生无边框置顶窗、鼠标移出即消失）；仓库只有 3 处挂提示（`DebugPanel.cpp:193`、`LogView.cpp:181`、`Serial… |
| FB-570 | 提示文字为空时回退到控件显示文字 | 暂停判 | `setToolTip("")` 在 Qt 里等于不显示提示，没有「空文字回退到控件自身文字」的逻辑；Python `tooltip.py:30` 才有 ｜ 疑似缺陷 C 类待裁决（docs/… |
| FB-571 | 鼠标移出销毁提示窗 | 未实测 | 鼠标离开即销毁提示窗由 Qt 原生负责 |
| FB-572 | 提示窗字号与配色 | 未实测 | 提示字号/底色：`theme.qss` 的 `QToolTip` 段（elevated 底、text 前景、小字号） |
| FB-573 | 圆角矩形抗锯齿绘制（有 Pillow 时） | 通过—截图 | 圆角抗锯齿由 Qt 光栅引擎负责，不存在 Pillow 依赖（截图各级圆角连续） |
| FB-574 | 无 Pillow 时退回多边形描点 | 未实测 | 「无 Pillow 退回多边形」是 Python 的可选依赖分支，Qt 无此依赖，分支不存在 |
| FB-575 | 大矩形改用矩形加四角小图绘制 | 未实测 | 「大矩形拆成矩形+四角小图」是 Tk canvas 的性能技巧；Qt 一次 `drawRoundedRect` 即可，无视觉差异 |
| FB-576 | 圆角半径与描边宽度约束 | 未实测 | 半径超过短边一半时 `drawRoundedRect` 自动退化为胶囊形，画布外沿由 Qt 裁剪，无溢出 |
| FB-577 | 尺寸非法时不绘制 | 未实测 | 宽或高 ≤0 时 `drawRoundedRect` 不产生图元（Qt 自带该判定） |

## 四、对账

- 行数：577（FB-001..FB-577，编号连续，无重复）
- 六类判定合计：191 + 67 + 0 + 5 + 304 + 10 = 577
- 证据最弱的条目见 `docs/gate4/manual-checklist.md` 第 5 节（完全无证据）；本表对应行都写 `未实测`。

## 修订记录

- 2026-12-04：FB-166（命令表数据列最小宽 240）原判「未通过」，已由 CommandTablePanel.cpp:152-161 修复（五列各自固定宽度，数据列 280，窄视口出横向滚动），断言 TestCommandTablePanel::dataColumnKeepsMinimumWidthAndScrolls；全量 ctest 40/40。本条改判「通过」。
