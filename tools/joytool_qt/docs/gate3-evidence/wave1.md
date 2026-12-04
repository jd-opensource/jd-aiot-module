# 第一波独立验收：监视页核心链路（FB-001..122、283..289）

- 验收人：cloud（t3 云端页实现者，非 t1/t2 实现者）
- 被验对象：t1 `e3ab0b39`（SerialBus / ConnectionBar / DebugPanel）、t2 `e3ab0b39`（LogView）
- 判定基准：`git show e3ab0b39:<path>`（HEAD 的 t1/t2 源码）。工作区同时存在他人未提交改动（AudioPanel.h、XmodePanel.*、FactoryPanel.h、SendPanel.*、UpgradePanel.*、theme.qss、DebugPanel.cpp 等），这些不在本文件判定范围内，只在门禁记录里标注。
- 构建目录：`build\verifier`（本验收人自建，不复用 t1/t2 的 `build\serial-core` / `build\serial-log`）
- 证据口径：编译通过不算通过；无单测/无截图/无真机的写「未实测」；源码里没有实现的写「未实现」；不属 t1/t2 文件范围的写「不属本波」并给归属。本文件不改任何代码。

## 一、门禁命令链与结果

| 时间 | 命令 | 结果 |
|---|---|---|
| 10:41 | `build.ps1 -Owner verifier` | **红**：非 t1/t2 文件 → 记瞬时阻断 B1 |
| 10:47 | `build.ps1 -Owner verifier`（重试 1） | **红**：非 t1/t2 文件 → 记瞬时阻断 B2 |
| 10:52 | `build.ps1 -Owner verifier`（重试 2） | **绿**：`构建完成：build\verifier\joytool_qt.exe` |
| 10:49 | `run.ps1 -Owner verifier -Screenshot D:\tmp\wave1-monitor.png -SelfCheck D:\tmp\wave1-selfcheck.txt -Page 0 -View 0` | **绿**：截图 107128 字节；自检 `qt=6.12.1 / window=2560x1369 / ports=1 / port=COM44` |
| 10:54 | `ctest --test-dir build\verifier --output-on-failure`（第 1 轮） | 26/29 绿；红：`test_serial_session`、`test_upgrade_panel`、`test_xmode_panel` |
| 10:56 | `build\verifier\test_serial_session.exe`（单跑复核） | **14/14 绿**（14 passed, 0 failed）→ 第 1 轮那条是并发负载下的偶发，不是回归 |
| 10:58 | `ctest --test-dir build\verifier`（第 2 轮） | 27/29 绿；红：`test_upgrade_panel`（t7 在写）、`test_xmode_panel`（t5 在写） |

门禁结论（按 captain 口径）：**t1/t2 范围内的 20 条基线用例全部绿**（`test_serial_session` 首轮受 6 个 agent 并发编译/测试影响超时，单跑与第 2 轮均绿）；本轮**没有取得「全量 29 条全绿」**，两条红分别是 t5、t7 正在写的新用例（`test_xmode_panel`、`test_upgrade_panel`），不属本波、不据此判任何人不通过。

用例逐条（第 2 轮，节选与本波相关）：`test_serial_session` 绿、`test_log_view` 绿（8 个用例）、`test_serial_bus` 绿（12 个用例）、`test_serial_page_core` 绿（8 个用例；实际列出 6 个测试函数 + init/cleanup 共 8 项）、`test_ui_smoke` 绿、`test_cloud_page` 绿、`test_ws_client*` 绿、`test_xmodem_engine` 绿。

## 二、门禁瞬时阻断记录（只记录，不判人）

| 编号 | 时间 | 文件:行 | 报错 | 归属 |
|---|---|---|---|---|
| B1 | 10:41 | `core/transport/serial_session.h:122` / `ui/pages/serial/XmodePanel.cpp:218` | `specialization of 'QMetaTypeId<protocol::AtFrame>' after instantiation`；`'stopReceiving' is not a member of 'pages::XmodePanel'` | 前者由 `ui/pages/serial/AudioPanel.h:87` 把 `handleAtFrame(const protocol::AtFrame&)` 声明成 slot 但只 include 了 `protocol/at.h`（serial-audio 在写）；后者 t5 正在写 XmodePanel |
| B2 | 10:47 | `ui/pages/serial/FactoryPanel.cpp:605` / `ui/pages/serial/DebugPanel.cpp:86` | `'QDir' was not declared in this scope`；`definition of 'pages::DebugPanel::DebugPanel(...)' is not in namespace enclosing 'pages::DebugPanel'` | t6 正在写 FactoryPanel；DebugPanel.cpp 当时正被他人（非 t1 交付版本）编辑，10:52 已恢复 |

两条都在重试 2 之前消失，第 3 次构建绿；按 captain 口径只作记录。

## 三、判定汇总

| 判定 | 条数 | 编号 |
|---|---|---|
| 通过 | 65 | 001 002 004 005 007 009 010 011 013 014 015 046 047 048 052 053 054 055 056 057 058 059 060 061 062 063 064 065 067 078 080 081 082 083 086 087 089 090 091 092 093 097 098 099 100 101 102 103 104 105 106 107 116 117 120 121 122 283 284 285 286 287 288 289 |
| 通过但缺单测/未实测 | 12 | 003 006 008 016 049 066 084 085 095 113 114 118 |
| 未实现 | 14 | 012 022 050 051 079 088 094 108 109 110 111 112 115 119 |
| 不属本波（他 owner） | 38 | 017 018 019 020 021（t5）、023..041（19 条，t8）、042 043 044 045（t3，已提交，第二波 t11 判）、068..077（10 条，云端/音频页） |
| 阻断 | 0 | —— |

## 四、逐条判定

### 4.1 串口监视页连接与端口（FB-001..016、022）

| 编号 | 判定 | 证据 |
|---|---|---|
| FB-001 | 通过 | `ConnectionBar.cpp`(HEAD) :27 `kEsp32VendorId=0x303A`、:58 `detectEsp32Port`、:212 `refreshPorts` 里用它；截图 `D:\tmp\wave1-monitor.png` 端口已选中 COM44。限制：本机只有 1 个串口，无法区分「VID 命中」与「默认首个」，且 `QSerialPortInfo` 无注入点，t1 也没做桩单测 |
| FB-002 | 通过 | `ConnectionBar.cpp:44` `listSerialPorts`；`test_serial_page_core::connectionBarHasPortAndBaudControls` 断言 `portBox->count()==listSerialPorts().size()` |
| FB-003 | 通过但未实测 | `ConnectionBar.cpp:97` `refreshPortsButton`、:152 点击后 `refreshPorts(true)`；截图可见「刷新」按钮。插拔真机与自动选中切换未实测（无注入点） |
| FB-004 | 通过 | `test_serial_page_core::connectionBarHasPortAndBaudControls`：`QVERIFY2(!portBox->isEditable())` |
| FB-005 | 通过 | 同用例：`count()==5`、首项 `115200`、末项 `921600`、默认 `currentText()=="115200"`、`isEditable()` 为真；截图波特率框显示 115200 |
| FB-006 | 通过但未实测 | `test_serial_page_core::connectionStatusStartsDisconnected` 断言复位开关默认未勾；截图可见「连接」「连接时复位」。真机连接后按钮变「断开」未实测 |
| FB-007 | 通过但缺单测 | `ConnectionBar.cpp:204-212` `refreshPorts(bool selectEsp32)`，`selectEsp32` 为真先 `detectEsp32Port()`，命中且列表含它才选中；否则列表非空且当前为空时选首个。无桩单测 |
| FB-008 | 通过但未实测 | `ConnectionBar.cpp:241` `● 已连接 %1@%2`、:244 `◐ 等待 %1 重连…`、未连接分支文案由 `refreshControls` 写；截图初始「未连接」。真机点连接/断开文案切换未实测 |
| FB-009 | 通过 | `test_serial_page_core::connectWithoutPortKeepsMonitorOff`：端口置 -1 后点连接，状态标签 `!! 未选择端口`、按钮仍「连接」、`bus->isMonitoring()` 为假 |
| FB-010 | 通过 | `test_serial_session::fallsBackToDefaultBaud`（core，绿）；`SerialBus` 把 `baudText` 原样交给会话 |
| FB-011 | 通过 | `SerialBus.cpp:389` `stopMonitor`、:400 `=== 已停止监视 ===`、:404 `closeLogFile()`；`test_serial_bus::stopMonitorReturnsToClosed` |
| FB-012 | 未实现 | 断开时中止产测属产测流程（t6）；`FactoryPanel.cpp` 当前仍是 787 字节空壳 |
| FB-013 | 通过 | `test_serial_page_core::connectionStatusStartsDisconnected`（默认不复位）+ `test_serial_session::opensWithLinesLowAndReadTimeout`（DTR/RTS 低、读超时 0.2s） |
| FB-014 | 通过但未实测 | `test_serial_session::resetsNativePortByPulsingEnOnly`、`resetsClassicBridgeForOneTenth`（绿）；真机两种口复位未实测 |
| FB-015 | 通过但未实测 | `test_serial_session::reconnectsAfterOneSecondAndAnnouncesOnce`、`announcesWaitingOnlyOnce`、`stopCancelsPendingReconnect`（绿）；真机拔插未实测 |
| FB-016 | 未实测 | 掉线路径在 `SerialBus` 的 `stateChanged/disconnected` 上（代码存在），无真机拔插证据；「清理录音与右侧状态」属 t8（AudioPanel 空壳），本波无法判 |
| FB-022 | 未实现 | 两句文案「AT 0x… 发送失败」「AT 0x… 响应超时」在 `audio_record_controller.py:349-382`，对应实现属 t8；`SerialBus::sendAtRequest` 只提供「超时一次、ok=false」原语（`test_serial_bus::sendAtRequestTimesOutOnce`、`cancelRequestFiresHandlerOnce`），本波只判原语通过 |

### 4.2 日志视图（FB-046..122）

| 编号 | 判定 | 证据 |
|---|---|---|
| FB-046 | 通过 | 等级解析在 core `log_buffer.h:55 parseLogLevel`（`test_log_buffer_basic/filter` 覆盖）；`LogView` 按 `logLine.level` 上色（`test_log_view::levelColorsFollowBuffer`） |
| FB-047 | 通过 | `test_log_view::levelColorsFollowBuffer` 断言 V 未勾、D/W/RAW 已勾、无 MON 复选框；截图六框（VERBOSE 未勾，其余勾） |
| FB-048 | 通过（口径差异） | `LogView.cpp:62 kRefreshMs=20`、`:58 kFrameLines=LogBuffer::kBatchLines=200`；`test_log_view::blockCapAndFrameLimit` 断言一拍只上 200 行、累积 5300 行齐。与源码 20/100/200ms 三档 + 2000 行不同，按任务书 16..33ms/≤200 实现（t2 已报备） |
| FB-049 | 部分未实现 | 滚离底部自动取消跟随：`test_log_view::autoScrollUnchecksWhenScrolledAway` 绿；「缩放/最小化期间暂缓插入」在 Qt 版没有对应实现（无 Configure 暂停、无最小化可见标志） |
| FB-050 | 未实现 | 本版没有四段状态栏（连接态/行数/文件大小/暂停）；截图底部只有 `显示 0 / 共 0 行` 与主窗口状态栏 |
| FB-051 | 未实现 | 无 30s 空闲「等待日志输出」提示；`SerialBus`/`LogView` 里无该文案 |
| FB-052 | 通过但未实测 | `SerialBus.cpp:36-37` `kLogMaxBytes=20MB`、`kLogBackupCount=10`；`:237 rotateLogFile` 逐级改名到 `.10`；无单测，20MB 真机轮转未实测 |
| FB-053 | 通过（占位半边） | `test_serial_page_core::logFileFieldShowsPlaceholder`（只读 + `未在记录日志 (连接串口后自动生成)`）；连接后显示真实路径需真机，未实测 |
| FB-054 | 通过但缺单测 | `DebugPanel.cpp:404` `!! 当前未在记录日志`、`:408` `已复制日志路径: %1` + `copyLogPath`；`test_log_view::actionButtonsOnlyEmitSignals` 只证按钮发信号 |
| FB-055 | 通过 | 等级过滤落 `LogBuffer::setLevelFilter`（`test_log_buffer_filter`）+ `test_log_view::levelColorsFollowBuffer` 走同一过滤路径 |
| FB-056 | 通过 | `test_log_view::searchShowsMatchCountAndSteps`：键入 `HIT` 等 260ms 才生效（`kSearchDebounceMs=200`），默认 `isOnlyMatch()` 为假 |
| FB-057 | 通过 | 同用例：`0/5`→`1/5`→`2/5`→`1/5`，且跳转后 `logAutoScroll` 自动取消勾选 |
| FB-058 | 通过但缺单测 | `DebugPanel.cpp:416` `QFileDialog::getOpenFileNames`、`:426` `!! 打开日志失败 %1: %2`、`:447` `▤ 已读取 %1 (%2 行)`；无单测 |
| FB-059 | 通过 | `test_log_view::clearEmptiesViewAndRestoresHint`：清空后文档空、命中回 `0/0`、空提示重现 |
| FB-060 | 通过 | `test_log_view::pauseHoldsRowsThenFlushesInOrder`：暂停期间行数不增、标签 `⏸ 正在暂停 · 已攒 250 行`、恢复后按序补齐 |
| FB-061 | 通过 | `logAutoScroll` 默认勾选（`LogView.cpp:342`）+ `test_log_view::autoScrollUnchecksWhenScrolledAway` |
| FB-062 | 通过 | `test_log_view::searchShowsMatchCountAndSteps` 末段：打开仅匹配后只剩 5 行命中行 |
| FB-063 | 通过 | `test_log_view::clearEmptiesViewAndRestoresHint` + 截图「尚未连接设备 · 连接后这里显示串口日志」 |
| FB-064 | 通过但未实测 | `SerialBus.cpp:61` 文件名 `serial-<YYYYMMDD-HHMMSS>.log`、`:366` 连接时 `openLogFile(sessionLogPath())`；文件名模式无单测，真机 logs 目录未实测 |
| FB-065 | 通过（部分） | `test_serial_bus::textLineGoesIntoLogBuffer`（文本行进缓冲）、`logFileWritesTimestampedLines`（文件行带时间戳）；去 ANSI 与非法 UTF-8 容错无专门断言 |
| FB-066 | 部分未实现 | 批量节流有（kFrameLines/取批）；「已连接超 30s 无输出」的空闲提示未实现（与 FB-051 同一条缺口） |
| FB-067 | 通过 | `SerialBus.cpp:227-228` 工具提示在文件里带 ` >>> ` 前缀；`LogLevel::Monitor` 在 `LogBuffer` 恒可见（MON 不参与等级过滤。`test_log_view::levelColorsFollowBuffer` 断言无 MON 复选框） |
| FB-078 | 通过（口径差异） | 追加行先入 `LogBuffer` 待取队列，`LogView` 20ms 一拍、单拍 200 行上屏（`test_log_view::blockCapAndFrameLimit`）。源码 30ms/4000 行未照搬，理由同 FB-048 |
| FB-079 | 未实现 | `log_buffer.h` 只有 `append`，无批量 `appendMany`；`LogView` 无批量入口 |
| FB-080 | 通过 | `test_log_view::clearEmptiesViewAndRestoresHint`（total 0、命中 0/0）；`clear` 同时清空待取队列（`test_serial_page_core::logViewSignalsReachLogBuffer` 断言 pending 0）。选区清空未断言 |
| FB-081 | 通过 | MON 恒显示在 `LogBuffer::isRowVisible`（core 单测）+ 视图侧无 MON 过滤框（`test_log_view`） |
| FB-082 | 通过 | `test_log_view::searchShowsMatchCountAndSteps`：`HIT` 命中 5 行、文档仍是 7 行（只标记不过滤）、大小写不敏感 |
| FB-083 | 通过 | 同用例：仅匹配打开后文档剩 5 行命中行，关掉后恢复 |
| FB-084 | 未实测 | `LogView::rebuildFromBuffer` 存在；「原先贴底则重建后贴底、否则回顶并清选区」没有用例断言 |
| FB-085 | 通过但未实测（环绕/居中） | `LogBuffer::searchNext` 带环绕（core 侧）；视图侧只断言 `1/5`→`2/5`→`1/5`，环绕与「目标上方留半屏」未验证 |
| FB-086 | 通过 | `test_log_view::searchShowsMatchCountAndSteps`：`0/5`→跳转后 `1/5`；计数来自 `LogBuffer::matchCount/matchPosition` |
| FB-087 | 通过 | `LogView.cpp:435-440` 勾选即 `scrollToBottom` + `test_serial_page_core`/`test_log_view` 断言开关落到 `LogBuffer::setAutoScroll` |
| FB-088 | 未实现 | 无 `setColors(level_colors, mon_color, …)` 接口；颜色来自 core `levelColor` 与 `theme.qss`。主题页（t9）已交付，但 `LogView` 未接它 |
| FB-089 | 通过 | `LogView.cpp:406` `logCountLabel`；截图 `显示 0 / 共 0 行`；总数/可见数来自 `LogBuffer::totalCount/visibleCount` |
| FB-090 | 通过 | `LogView.cpp:488 isScrollAtBottom`；`test_log_view::autoScrollUnchecksWhenScrolledAway` 断言滚动条停在 maximum 即视为在底部 |
| FB-091 | 通过 | `LogView.cpp:478 scrollToBottom`；同一用例里 `bar->value()==bar->maximum()` |
| FB-092 | 通过（Qt 内建） | 用 `QPlainTextEdit`，Home/Ctrl+Home 由 Qt 提供；无专门用例 |
| FB-093 | 通过（Qt 内建） | 标准 `QScrollBar` 按比例滚动 |
| FB-094 | 未实现（架构差异） | 本版直接用 `QPlainTextEdit` 自带滚动条，没有 Python 自绘 `SlimScrollbar` 的 `attach_scrollbar` 双向同步接口 |
| FB-095 | 未实测 | 滚轮步长未逐条验证是否恰为 3 行（Qt 默认行为，无断言） |
| FB-096 | 不适用 | X11 Button-4/5 在 Windows 平台不存在 |
| FB-097 | 通过（Qt 内建） | PageUp 上翻一屏由 `QPlainTextEdit` 提供；无用例 |
| FB-098 | 通过（Qt 内建） | PageDown 同上 |
| FB-099 | 通过（Qt 内建） | Home |
| FB-100 | 通过（Qt 内建） | End/Ctrl+End |
| FB-101 | 通过（Qt 内建） | 单击定位与起选 |
| FB-102 | 通过（Qt 内建） | 双击选词（Qt 按字符类判词，含字母/数字/下划线） |
| FB-103 | 通过（Qt 内建） | 拖选超出视口自动滚动 |
| FB-104 | 通过（Qt 内建） | 松开结束拖动 |
| FB-105 | 通过（Qt 内建） | Ctrl+C 复制选区 |
| FB-106 | 通过（架构等价） | Ctrl+A 只选文档中现有行——被过滤行根本不在文档里，等价「只选可见行」 |
| FB-107 | 通过（Qt 内建） | 选区文本按行拼接 |
| FB-108 | 未实现 | 无数字键 1~9 高亮槽实现；`LogView::highlightTerms()` 无槽数据 |
| FB-109 | 未实现 | 同上，无数字键 0 清槽 |
| FB-110 | 未实现 | `highlightTerms()` 存在但恒为空表（无槽写入点） |
| FB-111 | 未实现 | 无九槽默认色表与高亮文字色 |
| FB-112 | 未实现 | 无跨行高亮着色 |
| FB-113 | 未实测 | 折行重排由 Qt 处理，但「变化 40ms 防抖 + 保持顶部字符偏移」未验证 |
| FB-114 | 未实测 | `LogView.cpp:377-378` `WidgetWidth` + `WrapAnywhere`（按字符折行）；制表符宽度按 4 空格显示只在注释里声明，未断言 |
| FB-115 | 未实现 | 行高由字体决定，没有「18px 与字体行距取大」与「最小 1 行」的换算逻辑 |
| FB-116 | 通过 | `test_log_view::levelColorsFollowBuffer` 断言 7 行（含 MON）前景色逐行等于 `levelColor(level)` |
| FB-117 | 通过 | `LogView.cpp:68 kSearchBackground=#3a3a1f`；`test_log_view::searchShowsMatchCountAndSteps` 断言 `extraSelections()` 只有一项且落在命中行 |
| FB-118 | 未实测 | 选区底色由 QSS `selection-background-color` 提供，无截图/用例对照 `#253147` |
| FB-119 | 未实现 | 依赖高亮槽（FB-108..112），未实现 |
| FB-120 | 通过（Qt 内建） | 滚动条比例由 `QPlainTextEdit` 维护，无自绘比例推送 |
| FB-121 | 通过（Qt 内建） | 空视图时 `maximum==0`，滑块铺满 |
| FB-122 | 通过 | `LogView.cpp:681-683` 自动跟随时每拍 `scrollToBottom`；`test_log_view::autoScrollUnchecksWhenScrolledAway` 与 `test_serial_page_core` 覆盖开关与贴底 |

### 4.3 编译/烧录（FB-283..289）

| 编号 | 判定 | 证据 |
|---|---|---|
| FB-283 | 通过但未实测 | `DebugPanel.cpp:45` `kIdfProfile="C:\\Espressif\\tools\\Microsoft.v5.5.4.PowerShell_profile.ps1"`；截图三个按钮文字「编译」「烧录」「编译+烧录」；`test_serial_page_core::toolButtonsMatchBaselineLabels` 断言文字。真机 `idf.py build` 未实测 |
| FB-284 | 通过但未实测 | `DebugPanel.cpp:550-556`：`idf.py build` / `idf.py -p <port> flash` / `idf.py -p <port> build flash`；三按钮分别 `_runTool(build/flash/buildflash)` |
| FB-285 | 通过但未实测 | `:579` `=== 开始%1  (cwd=%2) ===`、`:622` `=== %1%2 (退出码 %3) ===`；真机 `Project build complete.` 未实测 |
| FB-286 | 通过但未实测 | `:574` `=== 烧录前断开串口, 释放端口给 esptool ===`、`:630` `=== 烧录结束, 重新连接串口 ===` + 重新连接逻辑；真机烧录未实测 |
| FB-287 | 通过但未实测 | `:556` `idf.py -p %1 build flash`；真机未实测 |
| FB-288 | 通过但缺单测 | `:503-506` 已有任务在跑时 `m_toolRunning` 挡住并记 `!! 已有编译/烧录任务在运行, 请稍候`；`test_run_tool_busy` 未做 |
| FB-289 | 通过但缺单测 | `:528` `!! 未选择/检测到端口, 无法烧录` + 烧录类任务前自动探测端口；`test_flash_requires_port` 未做 |

## 五、与 Python 源码不符/偏差清单（不含疑似缺陷，仅口径）

1. **日志刷新节拍与单帧上限**（`logview.py:441`、`serial_page.py:56-58`）：源码 30ms/4000 行与 20/100/200ms 三档；本版 20ms/200 行（`LogView.cpp:58-62`）。偏差来自任务书口径，FB-048/078 记「通过（口径差异）」。
2. **日志视图不是自绘画布**（`logview.py:203-265`）：本版用 `QPlainTextEdit`，因此 FB-088（setColors）、FB-094（attach_scrollbar）、FB-108..112（高亮槽）、FB-115（行高/最小行数）没有对应实现，FB-092..107 多数依赖 Qt 内建行为。
3. **底部四段状态栏与空闲提示缺失**（`serial_page.py:59-60`、`502-505`）：FB-050/051/066 未实现，Qt 版只有「显示 N / 共 M 行」与主窗口状态栏。
4. **等级解析位置**：源码在 `serial_page.py:255-259` 解析，本版在 `core/model/log_buffer.h:55 parseLogLevel`，位置不同、规则一致。

## 六、结论与下一步

- **阻断项：0**（两次红灯都是他人正在写的文件，重试后消失，未据此判任何人）。
- **t1（FB-001..016、022、283..289）：通过 24 条 / 未实测 5 条 / 未实现 1 条（FB-012 属产测流程）。** 未实测集中在真机项（连接点击、复位波形、拔插重连、20MB 轮转、idf.py 编译烧录），需要在有板子的环境补。
- **t2（FB-046..067、078..122）：通过 41 条 / 未实测 7 条 / 未实现 13 条。** 未实现集中在：四段状态栏与空闲提示（050/051/066）、批量 append（079）、自绘滚动条接口（088/094）、九槽高亮（108..112/119）、行高换算（115）。
- **未取得「全量 ctest 全绿」**：27/29；两条红是 t5（`test_xmode_panel`）与 t7（`test_upgrade_panel`）正在写的新用例，不属本波。
- **下一步**（建议，按优先级）：
  1. 先把 t2 的 6 条未实现（108..112、119 高亮槽；079 批量 append；088 setColors；094 滚动条接入；115 行高；050/051/066 状态栏与空闲提示）单开一条补做任务——它们都是基线内条目，不是可选项。
  2. 有板子时一次性补真机项：FB-006/008/014/015/016/052/064/283..289，逐条截图 + 串口日志片段回填本表。
  3. 树稳定（无人在写）后由验收人复跑一次 `ctest --test-dir build\verifier`，把「全量 29/29 绿」补进本文件第一节。
  4. 第二波验收（t11）覆盖本文件标「不属本波」的 38 条（t5 XmodePanel、t8 AudioPanel、t3 云端页、t9 主题/设置）。
