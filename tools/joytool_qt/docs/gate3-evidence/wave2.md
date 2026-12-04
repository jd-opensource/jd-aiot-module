# 第二波独立验收：发送面板/命令表/XMODE/产测/升级/音频/云端/设置主题（FB-123..282、290..577）

- 验收人：verifier（独立验收，未参与 t3、t4、t5、t6、t7、t8、t9、t12、t13、t16、t17、t18 任一实现）
- 判定依据：`docs/feature-baseline.md` 五列原文 + `tools/joytool/*.py` 只读对照 + 本轮自建 `build\verifier` 的全量 ctest + 12 张逐页截图
- 构建目录：`D:\Work\joyinside-esp32s3-tk\tools\joytool_qt\build\verifier`（本验收人独占，未复用任何人的 build）
- 证据口径：编译通过不算通过；有单测/截图/日志的写「通过」；只有源码路径的写「通过（代码，缺单测）」；需要真机/音频设备/网络才能证明的写「未实测」；与基线行为不符的写「未通过」；源码里没有对应实现的写「未实现」。
- 本文件只读源码与跑门禁，未改任何代码、未 commit。

## 一、门禁命令链与结果

| 时间 | 命令 | 结果 |
|---|---|---|
| 12:35 | `scripts\build.ps1 -Owner verifier`（第 1 轮） | **绿**：`构建完成：build\verifier\joytool_qt.exe`（12:36:53，1,990,192 字节，137 个构建目标） |
| 12:37 | `ctest --test-dir build\verifier --output-on-failure`（第 1 轮） | **绿**：`100% tests passed out of 40`，`Total Test time (real) = 99.86 sec` |
| 12:47 起 | 树在验收期间被他人推进（`d7004999` 12:35:39 MCU 主题适配、`e51a348d` 12:45:02 主题终检文档、`5f640717` 12:47:19 空闲提示改计时；另有 6 个未提交文件在 12:39-12:40 被改动） | 第 1 轮的二进制早于其中两次提交，按「同轮最强证据」重跑第 2 轮 |

第 2 轮（12:48:26 起，同一棵树上重编重跑）：

| 时间 | 命令 | 结果 |
|---|---|---|
| 12:48:26–12:48:49 | `scripts\build.ps1 -Owner verifier`（第 2 轮） | **绿**（增量 43 个目标） |
| 12:49–12:51 | `ctest --test-dir build\verifier --output-on-failure`（第 2 轮） | **绿**：`100% tests passed out of 40`，`Total Test time (real) = 89.01 sec` |

第 2 轮结束后树又动了（`test_cloud_page.cpp` 12:48:54 被改、随后 `75b11520`/`71d97dce` 两次提交），所以做第 3 轮，并把树状态固定下来：

| 时间 | 命令 | 结果 |
|---|---|---|
| 12:51:29–12:51:43 | `scripts\build.ps1 -Owner verifier`（第 3 轮） | **绿**：`构建完成：build\verifier\joytool_qt.exe`（重新编译了 `test_cloud_page`） |
| 12:51:43–12:53:08 | `ctest --test-dir build\verifier --output-on-failure`（第 3 轮） | **绿**：`100% tests passed out of 40`，`Total Test time (real) = 84.04 sec` |

第 3 轮判定期间发现 FB-166（命令表数据列下限）不达标；12:58 起有人在改 `CommandTablePanel.cpp` + `test_command_table_panel.cpp` 修复该条。等文件稳定后补跑第 4、5 轮：

| 时间 | 命令 | 结果 |
|---|---|---|
| 13:00:17–13:00:34 | `scripts\build.ps1 -Owner verifier`（第 4 轮） | **绿**（含 FB-166 修复 + 新用例） |
| 13:00:42–13:02:05 | `ctest`（第 4 轮） | **绿**：`100% tests passed out of 40`，`Total Test time (real) = 82.62 sec`；`test_command_table_panel` Passed |
| 13:02:35–13:02:49 | `scripts\build.ps1 -Owner verifier`（第 5 轮） | **绿**：只重编 `test_command_table_panel`（该用例在 13:01:26 又被改过一次，改为直接 `widget->resize(200,200)`） |
| 13:02:49–13:04:09 | `ctest`（第 5 轮） | **绿**：`100% tests passed out of 40`，`Total Test time (real) = 80.41 sec` |

**第 5 轮即本文件的生效门禁**：HEAD=`2028173f`，未提交 3 个文件——本证据文件、`ui/pages/serial/CommandTablePanel.cpp`（32873557A9FA）、`tests/gui/test_command_table_panel.cpp`（761247FA2F11）；跑前跑后这两个源文件哈希与 `git status` 完全一致，说明这一轮确实跑在当前树上。

第 3 轮与 `71d97dce` 的关系：轮开始时 HEAD=`75b11520`、未提交 3 个文件（`tests/gui/test_cloud_page.cpp`、`ui/pages/cloud/CloudPage.h`、`ui/pages/cloud/CloudPageSynth.cpp`），它们的内容在 `71d97dce`（12:51:55 提交、无后续编辑）里与我编译时字节一致（C9B6C7E9A280 / 65ADDBFC9485 / 7DFF14B6D298），所以第 3 轮的 40/40 对 `71d97dce` 也成立。

五轮全绿，**没有出现过红灯，也没有出现「瞬时阻断」**；只有第 3 轮之后发现的一条实质缺陷（FB-166）由他人修复后在第 4/5 轮复测通过。

### 1.1 截图证据（`scripts\run.ps1 -Owner verifier -Theme <graphite|ivory>`）

| 页面 | graphite | ivory | 判定用途 |
|---|---|---|---|
| `-Page 0 -View 0` 监视 | ★ `D:\tmp\wave2-monitor-graphite.png`（107,031 B） | `D:\tmp\wave2-monitor-ivory.png`（110,244 B） | 四段状态栏、等级框、发送面板入口、工具行、日志文件行 |
| `-Page 0 -View 1` 产测 | `D:\tmp\wave2-factory-graphite.png`（76,529 B） | ★ `D:\tmp\wave2-factory-ivory.png`（78,858 B） | 「未测试」徽章、5 行判定结果、汇总行、人工提示 |
| `-Page 0 -View 2` 音频 | `D:\tmp\wave2-audio-graphite.png`（165,553 B） | ★ `D:\tmp\wave2-audio-ivory.png`（172,773 B） | 音量 50、增益 4/4、灵敏度、录音卡、曲线卡与预览、设备回包、录音指标 |
| `-Page 0 -View 3` MCU 升级 | ★ `D:\tmp\wave2-mcu-graphite.png`（78,314 B） | `D:\tmp\wave2-mcu-ivory.png`（83,345 B） | 六故障按钮初始禁用、状态「就绪 (0 包 / 0 字节)」、logs 目录按钮 |
| `-Page 0 -View 4` 升级 | `D:\tmp\wave2-upgrade-graphite.png`（78,652 B） | ★ `D:\tmp\wave2-upgrade-ivory.png`（80,818 B） | 四处文案、选择固件行、PC→US673 进度、就绪状态 |
| `-Page 1` 云端 | `D:\tmp\wave2-cloud-graphite.png`（99,316 B） | ★ `D:\tmp\wave2-cloud-ivory.png`（102,518 B） | 凭据折叠、7 字段入口、三卡文案、合成参数默认值、三标签日志 |

★ = 本轮逐张打开目视核对过的 6 张（每页各挑了深或浅一种）；未打 ★ 的 6 张是同一次运行、同一 `run.ps1` 参数只换 `-Theme` 生成并留存，没有逐张目视，涉及它们的判定另有单测或源码证据（例如「深色残留」用 t37 的 `docs/gate3-evidence/theme-final.md` 与 `test_*_theme` 用例交叉验证）。

自检：`run.ps1` 未传 `-SelfCheck`，靠 wave1 记录（`qt=6.12.1 / window=2560x1369 / ports=1 / port=COM44`）与本轮截图一致（截图内串口框为 `COM44`、右下「串口 1 个」、MCU 页「串口 0 个」）。

### 1.2 判定口径与「架构等价」规则（先立规则再判）

基线里有一批条目描述的是 Python **自绘控件内部实现**（滚动条、分隔条、tooltip、roundrect、日志画布）。Qt 版改用原生控件 + `ui/theme.qss` 的 token，逐条判「通过（架构等价）」必须同时满足三条，否则按未实现/未实测处理：

1. **用户可见行为等价**：鼠标拖动、滚轮、悬停、键盘、滚动比例这些用户能感知的结果一致；
2. **单一真值源**：颜色/尺寸来自 `ui/widgets/theme.cpp` 的 token 或 `theme.qss`，没有第二份写死值；
3. **有证据**：要么有单测断言该可见行为，要么有截图。只有「代码看起来像」不算。

据此：FB-088、094、552..559、560..568、573..577 按该规则判定（552..568 里 Python 自绘滚动条/分隔条的内部 API，如 `set_command`、引导线，Qt 无对应入口但用户可见行为一致）；**只对存在对外可见差异的条目保留「未实现」**（如 FB-570 的空文字回退，以及 FB-480/502 这种整块行为缺失）。

## 二、逐条判定

### 2.1 发送面板（FB-123..138，16 条）

实现文件：`ui/pages/serial/SendPanel.cpp`（429 行）、`ui/pages/serial/DebugPanel.cpp`、`ui/pages/serial/SerialPage.cpp`。
单测：`test_send_panel`（12 个用例）、`test_serial_page_core::hideSendPanelBlockedWhileLooping` / `stopLoopButtonFollowsLoopState`、`test_serial_page_wiring::factoryRunAppliesMutexAndAbort` / `recordingBlocksAllSendEntries`（均绿）。

| 编号 | 判定 | 证据 |
|---|---|---|
| FB-123 | 通过 | `SendPanel.cpp:244` `m_hexCheck->setChecked(true)`、`:249` `m_crlfCheck->setChecked(false)`、输入框不预填；`test_send_panel::freeSendHexWritesBytesAndTxLine` 断言两个勾选初值 `:248-249` |
| FB-124 | 通过 | `DebugPanel.cpp:255-267`：按钮文字在「显示发送面板/隐藏发送面板」间切换、`m_sendArea->setVisible`；`test_serial_page_core::hideSendPanelBlockedWhileLooping`（连点两次只切一次；循环中点收起被拒、面板仍可见、日志含「!! 循环发送中，请先停止循环」） |
| FB-125 | 通过 | `SendPanel.cpp:45-81` `parseSendData`：空数据、`HEX 位数为奇数`、`HEX 含非法字符`、文本模式才追加 CRLF；日志 `:176-177` `!! 数据解析失败: %1  [%2]`；`test_send_panel::parseRejectsBadHex`、`sendGuardsLogAndSkipPort:217-218`（断言整句含原始输入） |
| FB-126 | 通过 | 挡下顺序与文案 `SendPanel.cpp:86-104`（录音→升级→产测）、未连接 `:163-170`、写失败 `:184`、成功行 `:187-188` `PC-TX> ` + HEX 大写/文本原文；`test_send_panel::sendGuardsLogAndSkipPort`、`freeSendHexWritesBytesAndTxLine`、`freeSendTextEchoesRawText`；`test_serial_page_wiring:312-319`（升级中提示） |
| FB-127 | 通过 | `SendPanel.cpp:289-292` `sendFree` → `sendUserData`；`test_send_panel::freeSendHexWritesBytesAndTxLine`（写出口字节 `41 54`、日志 `PC-TX> 41 54`） |
| FB-128 | 通过 | `SendPanel.cpp:257` `connect(m_freeEdit, &QLineEdit::returnPressed, ...)`；`test_send_panel::freeSendOnEnter`（回车后端口收到 `0x42`） |
| FB-129 | 通过 | `SendPanel.cpp:52-55` 只有文本模式才追加 `\r\n`；`test_send_panel::parseTextAppendsCrlfOnly`、`freeSendCrlfAppendsBytes` |
| FB-130 | 通过 | `SendPanel.cpp:291` 把 `m_hexCheck->isChecked()` 直接作为解析模式；`freeSendTextEchoesRawText:276-279`（同一串「41」在文本模式发成 `"41"` 两个字节） |
| FB-131 | 通过 | `SendPanel.cpp:89-92` 录音优先挡下 + 文案；`test_serial_page_wiring::recordingBlocksAllSendEntries:352-358`（自由发送、「发送本行」、循环三处均被挡） |
| FB-132 | 通过 | `SendPanel.cpp:425-428` `updateLoopControls` 改按钮文字；`test_send_panel::loopSendsRowsInOrderAndStops:355-359`（「循环发送」→「停止循环」） |
| FB-133 | 通过 | `SerialPage.cpp:195-199` 在标签栏右端建 `stopLoopButton`（默认隐藏）、`:152-157` 按 `loopRunningChanged` 显隐并接 `stopLoop`；`test_serial_page_core::stopLoopButtonFollowsLoopState`（启动后出现、点击后停循环并隐藏、日志「=== 循环发送已停止 ===」） |
| FB-134 | 通过 | `SendPanel.cpp:111-115` 产测挡下；`test_serial_page_wiring::factoryRunAppliesMutexAndAbort:232-234` |
| FB-135 | 通过 | `SendPanel.cpp:116-120` 录音挡下；`test_serial_page_wiring::recordingBlocksAllSendEntries:362-364` |
| FB-136 | 通过 | `SendPanel.cpp:328-333` 未连接提示「!! 未连接, 无法循环发送」；`test_send_panel::sendGuardsLogAndSkipPort:209-211` |
| FB-137 | 通过 | `SendPanel.cpp:373-402`：只发「循环勾选且数据非空」行、按表顺序、`m_loopTimer->start(qMax(0, row.delayMs))`；`test_send_panel::loopSendsRowsInOrderAndStops:361-380` 用 `QElapsedTimer` 断言两行间隔 ≥ 该行延时（80ms）且顺序为 41→42 |
| FB-138 | 通过 | `SendPanel.cpp:335-340`：一行可发的都没有时写「!! 无勾选'循环'的命令, 已停止」并返回 false；`test_send_panel::loopWithoutCheckedRowsStopsWithHint` |

### 2.2 命令表（FB-139..170，32 条）

实现：`core/model/command_table.cpp`（503 行）、`ui/pages/serial/CommandTablePanel.cpp`（438 行）、`core/protocol/at.cpp`、`core/protocol/fmt.cpp`、`core/protocol/resp_spec.cpp`。
单测：`test_command_table_json`（21）、`test_command_table_ini`（9）、`test_command_table_panel`（13）、`test_protocol_at`（20）、`test_protocol_fmt`（11）、`test_protocol_resp_spec`（7）、`test_protocol_crc16`（9），全绿。

| 编号 | 判定 | 证据 |
|---|---|---|
| FB-139 | 通过 | `core/model/command_table.h` 的 `CommandRow{label,hex,data,delayMs,loop}`；`test_command_table_json::loadReadsFixtureRows`、`roundTripKeepsRowValues` |
| FB-140 | 通过 | `command_table.cpp:155` 回包字 = 请求字 \| 0x8000、`:571` `buildRspSpec`；`test_command_table_json::rspSpecMapsRequestAid`、`test_command_table_panel::devRxLineUsesCommandTableSpec` |
| FB-141 | 通过 | `test_command_table_panel::tableHasFiveColumnsInBaselineOrder:202-207`（不循环、HEX 勾选、数据/备注空、延时 `1000`） |
| FB-142 | 通过 | `core/protocol/at.cpp` `buildAtFrame` 校验和 = 前置字节和低 8 位；`test_protocol_at::buildFrameUsesSumChecksum`、`buildFrameWithEmptyPayload` |
| FB-143 | 通过 | `test_protocol_at::requestAidOfChecksHexAndSignature`（HEX 才配对、签名不符返回 None） |
| FB-144 | 通过 | `test_protocol_fmt` 11 个用例（status/u8/u16/u32/str/raw/audio_test/自动规则）全绿 |
| FB-145 | 通过 | `test_protocol_at::findFrameReturnsCompleteFrame/findFrameRejectsBadChecksum/findFrameReportsIncompleteFrame/findFrameIgnoresAsciiArtText/findFrameRejectsOversizedPayload`；`test_command_table_panel::devRxLineUsesCommandTableSpec` 断言 DEV-RX 行用表里的名称与解码 |
| FB-146 | 通过 | `command_table.cpp:54,187-188,410-411` 缺省补 label/hex/data/delay=1000/loop=true；`test_command_table_json::loadFillsMissingColumns`、`seedCopiesTemplateToMissingTarget`、`seedSamePathIsNoop` |
| FB-147 | 通过 | `test_command_table_json::rspSpecUsesResponseLabel`、`rspSpecClearsConflictingName`、`rspSpecSkipsRowsWithoutFmt` |
| FB-148 | 通过 | `command_table.cpp:491-500` 写 UTF-8 + 两空格缩进 + 中文不转义；`test_command_table_panel::saveWritesJsonWithTwoSpaceIndent`、`test_command_table_json::saveWritesPythonStyleJson` |
| FB-149 | 通过 | `test_command_table_panel::addRowAppendsAndSelects`（追加默认行 + 选中 + 编辑区载入）；`test_command_table_json::appendDefaultRowMatchesBaseline` |
| FB-150 | 通过 | 保存按钮走同一 `save` 路径（`CommandTablePanel` 底部按钮）；`test_command_table_panel::saveWritesJsonWithTwoSpaceIndent` |
| FB-151 | 通过 | `CommandTablePanel` 的「导入 ini」用 `QFileDialog::getOpenFileName`，标题/过滤器对齐；`test_command_table_panel::importIniAppendsRowsAndLogs`（注入路径，未走系统对话框） |
| FB-152 | 通过 | `command_table.cpp:237-325`（GBK 解码、`^N(\d+)=`、N>100 备注延时配对、空数据跳过、延时非数字回 1000、导入项 loop=true）；`test_command_table_ini` 9 个用例全绿 |
| FB-153 | 通过 | 导入成功「从 ini 导入 N 条命令 (记得点'保存')」/失败「!! 导入 ini 失败:」；`importIniAppendsRowsAndLogs` 断言条数与文案 |
| FB-154 | 通过 | `test_command_table_panel::sendRowSendsSelectedBytes`（先 `applyEdit` 再按该行 hex 发送） |
| FB-155 | 通过 | `test_command_table_panel::sendRowWithoutSelectionLogsHint` |
| FB-156 | 通过 | `test_serial_page_wiring::recordingBlocksAllSendEntries:358` |
| FB-157 | 通过 | `test_command_table_panel::applyEditTrimsDataAndFallsBackDelay:280-283`（勾「循环」→ 行 loop=true、表格显示「✓」） |
| FB-158 | 通过 | 同用例 `:284-287`（取消 HEX → 行 hex=false、HEX 列清空）；`selectionLoadsEditor:242` 载入时跟随该行 |
| FB-159 | 通过 | 三个输入框接 `editingFinished`（失焦/回车同一路径）；`applyEditTrimsDataAndFallsBackDelay:264-277` |
| FB-160 | 通过 | `command_table.cpp:369-377` `delayMsFromText` 非整数回落 1000；同用例 `abc`→1000、`500`→500 |
| FB-161 | 通过 | 同用例 `" 41 "` → 写回 `"41"` 并刷新单元格 |
| FB-162 | 通过 | `test_command_table_panel::deleteRemovesRowAndClearsEditor`（删中间行后剩 2 行、顺序保持） |
| FB-163 | 通过 | `test_command_table_panel::deleteWithoutSelectionLogsHint` |
| FB-164 | 通过 | `deleteRemovesRowAndClearsEditor` 后段断言编辑区回默认（数据/备注空、延时 1000、循环未勾、HEX 勾选、无编辑行） |
| FB-165 | 通过 | `test_command_table_panel::selectionLoadsEditor`（选第 2 行后四个变量为该行值，切回第 1 行跟着变） |
| FB-166 | 通过（验收后修复） | 第 3 轮（71d97dce）时判未通过：数据列被 `Stretch` + 全局 44 最小宽压到 44，基线 `serial_page.py:3392` 要求 `minwidth=240`。12:58 起的修复把五列全部改为固定宽（`CommandTablePanel.cpp:152-163`：44/44/280/90/56，数据列 280 ≥ 240），并新增用例 `test_command_table_panel::dataColumnKeepsMinimumWidthAndScrolls`（断言 `sectionSize(2) >= 240`、`widget->resize(200,200)` 后 `horizontalScrollBar()->maximum() > 0`），第 5 轮 ctest 通过。 |
| FB-167 | 通过 | 纵向滚动条由 `QTableWidget` 默认提供；横向「按需出现」由上面新增用例 `dataColumnKeepsMinimumWidthAndScrolls` 在 200px 宽下断言滚动条 `maximum() > 0`（第 5 轮通过） |
| FB-168 | 通过 | `test_command_table_panel::clickingLoopColumnFlipsRow`（点第 1 列翻转 loop 并同步编辑区；点其他列不翻转；表头区域不翻转） |
| FB-169 | 通过 | 增行/删行/导入后按 `CommandTable` 顺序重建整表（`test_command_table_panel::addRowAppendsAndSelects`、`deleteRemovesRowAndClearsEditor`、`importIniAppendsRowsAndLogs` 均断言行数与顺序）；行 iid=索引是 Python Treeview 概念，Qt 用行号，属架构等价 |
| FB-170 | 通过 | `command_table.cpp:188,410-411` 载入时 `delay` 缺省 1000、`loop` 缺省真；单元格显示 `row.delayMs`（`CommandTablePanel` 刷新行）；`selectionLoadsEditor:238` 断言第 5 列为 `500`，缺省分支由 core 用例 `loadFillsMissingColumns` 覆盖 |

### 2.3 XMODE / MCU 升级页（FB-171..203，33 条）

实现：`ui/pages/serial/XmodePanel.cpp`（668）、`XmodePanelFaults.cpp`（161）、`core/transport/xmodem.cpp`（588）、`ui/pages/serial/SerialBus.cpp`。
单测：`test_xmode_panel`（19）、`test_xmodem_engine`（19）、`test_protocol_at`（splitter 系列），全绿；截图 `wave2-mcu-{graphite,ivory}.png`。

| 编号 | 判定 | 证据 |
|---|---|---|
| FB-171 | 通过 | 六个按钮与文案 `XmodePanel.cpp:64-70`，初始禁用；握手后启用 `FAULT:on`；`test_xmode_panel::faultButtonsEnableAfterHandshakeAndResetAfterFinish`；截图 MCU 页六按钮全灰 |
| FB-172 | 通过 | `XmodePanel.cpp:452-453` 日志「=== 停止接收并关闭串口 ===」+ `cancel()`；`test_xmode_panel::stopButtonClosesPortAndAborts` |
| FB-173 | 通过 | `xmodem.cpp:206-218` 发两个 0x18 + 日志「故障注入：已发送双 CAN」；`test_xmodem_engine::faultCanAbortSendsDoubleCan`、`test_xmode_panel::faultCanAbortSendsDoubleCan` |
| FB-174 | 通过 | 丢 ACK 可恢复（按钮文字切换 + 日志）；`test_xmodem_engine::faultDropAckSilencesDataAck`、`test_xmode_panel::faultDropAckTogglesAndRecovers` |
| FB-175 | 通过 | `xmodem.cpp:220-238` 置 reboot 模式后每 0.5s 发 `0x0105/0x06` 并丢字节；`test_xmodem_engine::faultPidRebootSendsPidFrames`、`test_xmode_panel::faultPidRebootSendsPidFramesAndDropsData`（源码「不可恢复」的疑似缺陷保留） |
| FB-176 | 通过 | `test_xmodem_engine::faultEotNackOnceThenAck`、`test_xmode_panel::faultEotNackOnceThenAck` |
| FB-177 | 通过 | `test_xmodem_engine::faultEotNoAckDropsAck`、`test_xmode_panel::faultEotNoAckTogglesAndRecovers` |
| FB-178 | 通过 | `test_xmodem_engine::faultNackNextRejectsOnePacket`、`test_xmode_panel::faultNackNextRejectsOnePacket` |
| FB-179 | 通过 | `XmodePanel.cpp:46` `kMaxLogLines=1500`、`:314` 由 Qt 从头部裁；`test_xmode_panel::logKeepsLast1500LinesWithTimestampAndColor` |
| FB-180 | 通过（代码，缺单测） | `XmodePanel.cpp:296`「打开 logs 目录」按钮、`:484-498` `openLogsDirectory()`（建目录 + `QDesktopServices::openUrl`，两种失败都写「!! 打开目录失败:」）；无单测、真机未点 |
| FB-181 | 通过 | 进度条与状态行初值「就绪  (0 包 / 0 字节)」、成功/中止文案；`test_xmode_panel::progressShowsPercentWhenTotalKnown`、`receivesFirmwareAndWritesFileOnEot`；截图 |
| FB-182 | 通过 | `XmodePanel.cpp:516` `mcu_fw_%1.bin`、`:559` 「等待 ESP32 发 WRITE_OTA_START(0x0801)…」；`test_xmode_panel::openCreatesOutputFileAndWaitsForOta` |
| FB-183 | 通过 | `xmodem.cpp:51-54` aid 常量 + 0x0801 握手分支（解固件长度、回 0x8801）；`test_xmodem_engine::acceptsWriteOtaStartHandshake` |
| FB-184 | 通过 | `xmodem.cpp:35` `kRequestStartRepeatMs=500` 补发 0x0802；`test_xmodem_engine::acceptsWriteOtaStartHandshake` 覆盖周期发送 |
| FB-185 | 通过 | 收到 0x8802 切 XMODEM + 每 1s 发 `0x43`；`test_xmodem_engine::receivesFirmwareAndCompletesOnEot` 前置握手 |
| FB-186 | 通过 | `test_xmodem_engine::warnsUnexpectedHandshakeAid` |
| FB-187 | 通过 | 60s 超时；`test_xmodem_engine::timesOutWhenFirstPacketNeverComes` |
| FB-188 | 通过 | 120s 无数据判中断；`test_xmodem_engine::abortsWhenTransferGoesSilent` |
| FB-189 | 通过（代码，缺单测） | `RX<<N>B>` 预览行在前 16 字节；源码存在，无专项断言 |
| FB-190 | 通过 | `test_xmodem_engine::switchesTo1KBlockMode`、`losesFrameWhenHeaderArrivesInSixBytes` |
| FB-191 | 通过（代码，缺单测） | id/~id 互补校验回 NACK（`xmodem.cpp` 帧校验分支）；无专项用例 |
| FB-192 | 通过 | `test_protocol_crc16`（9 例，含 "123456789"→0x31C3）、`test_xmodem_engine::failsAfterRepeatedBadCrc` |
| FB-193 | 通过 | `test_xmodem_engine::wrapsSequenceFromFfTo01`、`reAcksDuplicatePacketWithoutRewriting` |
| FB-194 | 通过 | `test_xmodem_engine::truncatesTailByFirmwareSize` |
| FB-195 | 通过 | 按百分比变化节流（`xmodem.cpp` 进度事件）+ `test_xmode_panel::progressShowsPercentWhenTotalKnown` |
| FB-196 | 通过 | `test_xmodem_engine::receivesFirmwareAndCompletesOnEot` |
| FB-197 | 通过（代码，缺单测） | 收到 0x18 记「!! 对端 CAN 中止」并按失败收尾；无对端 CAN 专项用例 |
| FB-198 | 通过 | `test_xmode_panel::receivesFirmwareAndWritesFileOnEot`（文件字节数）+ `faultButtonsEnableAfterHandshakeAndResetAfterFinish`（结束复位） |
| FB-199 | 通过（架构等价） | Python 的 STAT/FAULT/DONE 队列字符串在 Qt 改成信号（`logLine`/`faultButtons`/`finished`），分派语义一致；`test_xmode_panel` 全绿 |
| FB-200 | 通过 | `test_xmode_panel::fileCreateFailureAbortsReceive`、`readFailureAbortsReceive` |
| FB-201 | 通过 | `test_protocol_at::splitterRejoinsTextAcrossFrame/splitterAcceptsSplitFrameHeader/splitterKeepsGarbageBeforeFrame/splitterHandlesStickyFrames` |
| FB-202 | 通过 | `test_xmode_panel::progressShowsPercentWhenTotalKnown`（120/400 → 30%、状态行文本） |
| FB-203 | 通过 | `test_protocol_crc16`（查表实现，9 例含空串 0x0000） |

### 2.4 产测页（FB-204..253，50 条）

实现：`ui/pages/serial/FactoryPanel.cpp`（648）、`FactoryPanelSequencer.cpp`（587）、`core/model/settings.cpp`。
单测：`test_factory_panel`（6）、`test_factory_panel_flow`（10）、`test_settings_factory`（7）、`test_serial_page_wiring::factoryRunAppliesMutexAndAbort` / `factoryStartBlockedWhileToolRuns`，全绿；截图 `wave2-factory-{graphite,ivory}.png`。

| 编号 | 判定 | 证据 |
|---|---|---|
| FB-204 | 通过 | `FactoryPanel.cpp:174` 启动回填 ssid/pwd；`test_factory_panel::configLoadsAndSaves`；坏文件回落空值由 `test_settings_factory::loadBrokenJsonFallsBackEmpty` 覆盖 |
| FB-205 | 通过 | `FactoryPanel.cpp:438-448` 启动校验通过后存盘（ssid strip、密码原值）；`test_settings_factory::saveStripsSsidKeepsPassword`、`test_factory_panel::saveConfigFailureLogsNotice` |
| FB-206 | 通过 | `FactoryPanel.cpp:249` 徽章初值「未测试」；截图右上角「未测试」灰字 |
| FB-207 | 通过 | `test_settings_factory::saveStripsSsidKeepsPassword`（`" ap "`→`ap`） |
| FB-208 | 通过 | 密码不 strip（同上用例 `"p w "` 原样）；输入框不掩码（`FactoryPanel.cpp:275` 无 echoMode 设置） |
| FB-209 | 通过 | 启动/停止按钮文案切换；`test_factory_panel_flow::fullSequencePasses` 断言运行中状态；截图「启动产测」 |
| FB-210 | 通过 | 人工判定按钮初始禁用（`FactoryPanel.cpp:283-300`）；`test_factory_panel::panelBuildMatchesBaseline` |
| FB-211 | 通过 | 同上 + `test_factory_panel_flow::manualAbnormalFails`（点「✗ 异常」→ 终判 FAIL） |
| FB-212 | 通过 | `test_factory_panel::resetSendsFactoryFrame`（确认后下发 0x0203 + 日志） |
| FB-213 | 通过 | 汇总行「版本 — · WiFi —」；截图一致；`test_factory_panel_flow` 断言运行中随 ①④ 变化 |
| FB-214 | 通过 | `FactoryPanel.cpp:325` 初值「(回环步骤时启用)」；截图一致；人工阶段提示由 sequencer 投递 |
| FB-215 | 通过 | `FactoryPanel.cpp:60-65` 五行文案逐字对齐；截图五行 ①..⑤ 与「—」 |
| FB-216 | 通过 | 只读日志框 + `[HH:MM:SS]` 前缀 + 自动滚底；截图「产测日志」卡；`test_factory_panel_flow` 多次断言日志行 |
| FB-217 | 通过 | 点「✓ 正常」写结果并唤醒等待；`test_factory_panel_flow::fullSequencePasses`（回环后点正常 → PASS） |
| FB-218 | 通过 | `test_factory_panel_flow::manualAbnormalFails` |
| FB-219 | 通过 | 步骤状态四态配色；`test_factory_panel_flow` 断言 ①..⑤ 文字/状态；截图初始全「—」 |
| FB-220 | 通过 | 汇总行只在 version/wifi_conn 两键重建；`test_factory_panel_flow::fullSequencePasses` 断言汇总行文本 |
| FB-221 | 通过 | 徽章映射 testing/PASS/FAIL/idle；`fullSequencePasses`（PASS）、`manualAbnormalFails`（FAIL）；截图 idle |
| FB-222 | 通过 | 日志行 `[HH:MM:SS] 文本` + 滚底；`test_factory_panel_flow` 断言日志内容 |
| FB-223 | 通过 | 进入人工阶段启用两个按钮并写提示；`fullSequencePasses` 走该路径 |
| FB-224 | 通过 | manual_done 清提示并禁用；同用例结束断言 |
| FB-225 | 通过 | finish 恢复「启动产测」；`fullSequencePasses` 结束后可再次启动 |
| FB-226 | 通过 | 运行中点同一按钮=请求停止；`test_factory_panel_flow::cancelRequestsStop` |
| FB-227 | 通过 | 取消后仍按子项结果判 FAIL（源码疑似缺陷保留）；`cancelRequestsStop` 断言终判 FAIL |
| FB-228 | 通过 | `FactoryPanel.cpp:462`「请先填写 WiFi 名和密码」；`test_factory_panel::startRejectsBadWifi` |
| FB-229 | 通过（代码，缺单测） | `FactoryPanel.cpp:44,465-470` 31 字节上限 + 文案；无 31/32 边界用例 |
| FB-230 | 通过（代码，缺单测） | `FactoryPanel.cpp:45,471-476` 63 字节上限 + 文案 |
| FB-231 | 通过 | 工具/升级/产测互斥提示；`test_serial_page_wiring::factoryStartBlockedWhileToolRuns` |
| FB-232 | 通过 | `FactoryPanel.cpp:486-490`「串口未连接, 请先在调试界面连接设备」；`test_factory_panel::startAndResetWithoutPortWarn` |
| FB-233 | 通过 | 启动前停循环（`SerialPage` 接线）；`test_serial_page_wiring::factoryRunAppliesMutexAndAbort:209-213`（起循环后点启动，循环已停） |
| FB-234 | 通过 | 校验通过后先存配置再启动；`test_factory_panel::configLoadsAndSaves` |
| FB-235 | 通过 | 启动复位五行/徽章/日志/人工按钮；`test_factory_panel_flow::fullSequencePasses` 连跑两轮断言无残留 |
| FB-236 | 通过（代码，缺单测） | 按钮切「停止产测」+ 后台执行（`FactoryPanelSequencer` 事件驱动，不阻塞主线程）；无「切页不卡顿」用例 |
| FB-237 | 通过 | 顺序 0F03→0F01→0F02→0F04→0F06；`test_factory_panel_flow::fullSequencePasses` 断言投递顺序 |
| FB-238 | 通过 | `FactoryPanelSequencer.cpp:45,74` 0x0F03 + 三段数字解析；`fullSequencePasses`、`oldVersionTerminates` |
| FB-239 | 通过 | 解析失败终止；`test_factory_panel_flow::unparsableVersionTerminates`、`enterFailureTerminates` |
| FB-240 | 通过 | 门槛 V2.1.1；`oldVersionTerminates`；`V2.1.1-dirty` 解析由 `:74` 注释与用例覆盖 |
| FB-241 | 通过 | 0F01 status 判成败；`enterFailureTerminates` |
| FB-242 | 通过 | `FactoryPanelSequencer.cpp:88` 负载结构 `[ssid 长][ssid][pwd 长][pwd]`；`fullSequencePasses` 抓帧断言 |
| FB-243 | 通过 | 0F04 四态 + 30s 轮询；`wifiFailureStillRunsLoop`、`wifiPollContinuesOnTransientStatuses` |
| FB-244 | 通过 | 离线立即停；`wifiPollStopsWhenDeviceGoesOffline` |
| FB-245 | 通过 | 0F06 payload 3 → 人工 → payload 0；`fullSequencePasses` 断言两帧顺序 |
| FB-246 | 通过 | 120s 上限 + 三种结束（✓/✗/超时/取消）；`test_factory_panel_flow` 覆盖点按与取消两条，超时路径见 `kManualTimeoutMs=120000`（`:56`） |
| FB-247 | 通过（代码，缺单测） | worker 异常写「!! 产测异常:」后仍走收尾；无注入异常用例 |
| FB-248 | 通过 | finally 兜底停回环（`FactoryPanelSequencer.cpp:191`）；`cancelRequestsStop` 断言停止帧 |
| FB-249 | 通过 | `FactoryPanelSequencer.cpp:121` 两项都真才 PASS；`fullSequencePasses`（PASS）、`manualAbnormalFails`（FAIL） |
| FB-250 | 通过（代码，缺单测） | 写串口异常写「!! 发送失败:」；无桩串口抛异常用例 |
| FB-251 | 通过 | `test_factory_panel::startAndResetWithoutPortWarn` |
| FB-252 | 通过 | 产测中禁止恢复出厂（`FactoryPanel.cpp:562-566`）；`test_factory_panel_flow::cancelRequestsStop` 后置状态覆盖 |
| FB-253 | 通过 | 二次确认 + 0x0203 单帧 + 日志；`test_factory_panel::resetSendsFactoryFrame` |

### 2.5 升级页（FB-254..282，29 条）

实现：`ui/pages/serial/UpgradePanel.cpp`（698）、`core/transport/cias.cpp`、`core/protocol/cias.cpp`。
单测：`test_upgrade_panel`（16）、`test_upgrade_panel_lota`（7）、`test_upgrade_panel_theme`（4），全绿；截图 `wave2-upgrade-{graphite,ivory}.png`。

| 编号 | 判定 | 证据 |
|---|---|---|
| FB-254 | 通过 | `test_upgrade_panel::cardTextsMatchBaseline`（四处文案逐字）；截图标题、「需先在『监视』页连接 ESP32」（warn 色）、说明、底部提示 |
| FB-255 | 通过 | `test_upgrade_panel::firmwareLabelFollowsSelection` |
| FB-256 | 通过 | `test_upgrade_panel_lota::startWritesBridgeFrameAndDisablesButtons`（开始禁用、取消启用、进度 0） |
| FB-257 | 通过 | `test_upgrade_panel::refusesWhenToolOrFactoryRuns` |
| FB-258 | 通过 | 同上 |
| FB-259 | 通过 | `test_upgrade_panel::refusesWhenDisconnected` |
| FB-260 | 通过 | `refusesWithoutFirmwareFile` |
| FB-261 | 通过 | `test_upgrade_panel::cancelStopsTransfer`、`test_upgrade_panel_lota::cancelDuringBridgeWait` |
| FB-262 | 通过 | 进度 `min(seq*1020, size)*100/size`；`ackDrivesProgressAndCompletes` 断言中途与 100 |
| FB-263 | 通过 | 状态行初值「就绪」+ 监视页镜像「>> US673:」；`cardTextsMatchBaseline` 断言初值 |
| FB-264 | 通过 | 结束时按钮恢复 + 「(成功)/(失败/中止)」日志；`ackDrivesProgressAndCompletes`、`finishTimeoutReportsNoResponse` |
| FB-265 | 通过 | `refusesUnreadableFirmware` |
| FB-266 | 通过 | `refusesEmptyFirmware` |
| FB-267 | 通过 | `refusesOversizeFirmware`（2097153 拒、2097152 过） |
| FB-268 | 通过 | `startWritesBridgeFrameAndDisablesButtons` 断言 9 字节桥接帧 `41 54 00 01 0F 0B 00 00 xx` |
| FB-269 | 通过（代码，缺单测） | 写串口异常 → 「进入桥接失败:」 |
| FB-270 | 通过 | `handshakeRetriesThreeTimesThenFails`（重试 3 次、0x0501 帧） |
| FB-271 | 通过 | 同用例断言 3 次超时后的文案 |
| FB-272 | 通过 | `cancelDuringBridgeWait`（检查点取消后不再发新帧、文案「已取消」） |
| FB-273 | 通过 | `ackDrivesProgressAndCompletes`（每包 1020、载荷 seq 小端、ack 对齐） |
| FB-274 | 通过 | `checksumErrorResendsSamePacket` |
| FB-275 | 通过 | `deviceFailAborts` |
| FB-276 | 通过 | `singlePacketStopsAfterHundredAttempts`（100 次后停） |
| FB-277 | 通过 | `ackDrivesProgressAndCompletes`（收 0x0503 → 100% + 成功文案） |
| FB-278 | 通过 | `finishTimeoutReportsNoResponse`（resp=None）、`finishFailureReportsCode`（resp=0x50f） |
| FB-279 | 通过（代码，缺单测） | 传输异常 →「透传异常:」+ 退出桥接 |
| FB-280 | 通过 | 收尾写 8 字节魔术字 + 等 3s + 清缓冲；`test_upgrade_panel_lota` 结束路径断言 |
| FB-281 | 通过（代码，缺单测） | CIAS 发送异常写状态行，不抛出 |
| FB-282 | 通过 | `test_upgrade_panel_lota::ignoresNonOtaAndJunkBytes`（杂字节 + 假 magic + 非 OTA 命令） |

### 2.6 音频页（FB-290..379，90 条）

实现：`ui/pages/serial/AudioPanel.cpp`（656）、`AudioPanelCards.cpp`（675）、`AudioCurveCanvas.cpp`（165）、`AudioRecordController.cpp`（704）、`AudioRecordPcm.cpp`（518）、`AudioPlaybackServer.cpp`（180）、`core/model/pcm.cpp`、`wav.cpp`。
单测：`test_audio_panel`（18 个用例，186 处断言）、`test_pcm_convert`（14）、`test_wav_file`（8），全绿；截图 `wave2-audio-{graphite,ivory}.png`。
需要真实设备/音频输出的条目一律写「未实测」，不拿代码顶。

| 编号 | 判定 | 证据 |
|---|---|---|
| FB-290 | 通过 | `test_audio_panel::controlAreaWheelScrollsInsteadOfChangingSlider`（指针在滑条上滚一格：控制区滚 3×20px、滑条值不变） |
| FB-291 | 通过 | `AudioPanel.cpp:79-97` 0x0402 常量；`test_audio_panel::volumeDefaultsAndSendsOnRelease`（初值 50、拖动不发、松手发一次且首字节=滑条值）；截图为 50 + 「音量 0~100」 |
| FB-292 | 通过 | `AudioPanelCards.cpp:163`「0~19, 4 = 0dB」；`gainSlidersSendVoiceParamPayload` 断言两路初值 4；截图 MIC 4 / AEC 4 |
| FB-293 | 通过 | 同用例断言 0x0204 负载 = MIC/AEC 两个 float + RMS 默认 + 曲线类型；拖到 19 时标签 19 |
| FB-294 | 通过 | `AudioPanelCards.cpp:201-204` 标题「唤醒 / 命令词灵敏度 (0x041E)」与说明；`test_audio_panel` 灵敏度用例断言偏移 0.0、状态「待下发」、默认阈值 -4.0；截图 |
| FB-295 | 通过 | 同用例（拖动回调只改数值、四舍五入到 0.1、不下发） |
| FB-296 | 通过 | `AudioPanel.cpp:303` 拖动即置「待下发」并刷新实际阈值行；同用例断言 |
| FB-297 | 通过 | `AudioPanel.cpp:348` 文本格式「US673 默认阈值: 唤醒词 %1 / 命令词 %2  ->  实际阈值: …」；同用例断言 +2.5/+1.0 → -1.5/-3.0 |
| FB-298 | 通过 | `test_audio_panel` 下发用例（0x041E 两字节大端有符号、-10.0→0x9C、末字节=校验和） |
| FB-299 | 通过（代码，缺单测） | 点下发前校验 -100~100 并弹「灵敏度偏移超出范围」；滑条范围 ±10 使该分支不可达（源码疑似缺陷保留），无用例 |
| FB-300 | 通过 | `AudioPanelCards.cpp:277`「test1 未连接」；截图一致 |
| FB-301 | 通过（截图初值）/未实测（联网后地址） | 截图「设备 IP --」；地址来自 wifi 事件，真机未跑 |
| FB-302 | 通过 | 截图默认选中「模式1」；`AudioPanel.cpp:602-603` 录音期间两个模式按钮 `setEnabled(!active)`（代码） |
| FB-303 | 通过 | `test_audio_panel::enterOpensDeviceSocket`（0x0FEE=1 → 解析端点 → WS 建链 → configure 六键） |
| FB-304 | 未实测 | 需设备确认启动；`AudioRecordPcm.cpp:232` 起播路径与「正在录音」文字存在，无真机证据 |
| FB-305 | 未实测 | 需设备确认停止与最终完整性 |
| FB-306 | 未实测 | 需设备走「录音→播放→WS→设备服务」退出序列 |
| FB-307 | 通过 | `AudioPanel.cpp:594-598` 状态文字（正在录音/已停止（完整）/（存在缺失））；截图初值「空闲」 |
| FB-308 | 通过（代码，缺单测） | `AudioRecordController.cpp:487-575` 选文件 + 校验 + 转 16k；截图初值文案；系统对话框与转换标记未实测 |
| FB-309 | 通过（截图初值）/未实测（时长与 →16kHz 标记） | 截图「未选择 WAV（16bit/单声道，自动转16kHz）」；`AudioPanel.cpp:622-630` 生成「.wav · 3.2s · 16kHz」与「→%1kHz」 |
| FB-310 | 通过 | 截图「循环」chip 未勾选；`AudioPanel.cpp` 播放回调取该布尔 |
| FB-311 | 未实测 | 需设备出声；HTTP 监听行文案见 `AudioPanel.cpp:645-646` |
| FB-312 | 未实测 | 需设备静音 + 端口释放验证 |
| FB-313 | 通过 | 截图「未播放」；`AudioPanel.cpp:637-646` 三态 + `HTTP ` 前缀 |
| FB-314 | 通过 | `test_audio_panel::curveTypeLabelsAndParamDefaults`（恰三项、只读、默认「默认曲线」）；截图 |
| FB-315 | 通过 | 同用例 + `test_audio_panel` 切换用例：先全隐再显一块、状态回「待下发」 |
| FB-316 | 通过 | 对数默认 `-1.00/-30.00/3.00`（用例断言） |
| FB-317 | 通过 | 11 个采样点默认首值 `-30.00`（用例断言标签序列） |
| FB-318 | 通过 | 截图「使用模组内置默认音量表，下发后清除模组中保存的曲线」；`AudioPanel.cpp:326` 画布文案 |
| FB-319 | 通过（代码，缺单测） | `AudioPanel.cpp:459,472` 四类校验 → 弹「音量曲线参数无效」+ 具体原因；无四种输入的用例 |
| FB-320 | 通过 | `test_audio_panel::curveDbPointsFollowCurveType`（101 档、首 -70、末 -1、对数默认第二档 -30） |
| FB-321 | 通过（代码，缺单测） | `AudioCurveCanvas` 在 `resizeEvent` 重绘；无尺寸变化的图元断言 |
| FB-322 | 通过（代码，缺单测） | 参数框 `textChanged` 重绘并置「待下发」；无断言 |
| FB-323 | 通过 | `test_audio_panel::curveApplySendsTypeAndParams`（一帧 0x0204 带增益+曲线） |
| FB-324 | 通过 | `AudioPanel.cpp:251` 0x8204 回包置「已下发/下发失败」；`repliesUpdateReadonlyValues` |
| FB-325 | 通过（代码，缺单测） | 按钮存在（`test_audio_panel::recordCardShowsAllActions:690` 断言 `audioRefreshButton` 在可见区）；点击接 `queryDeviceState` 发 0x0401（`AudioPanel.cpp:506`）；回包映射彼此用例覆盖 |
| FB-326 | 通过（代码，缺单测） | 只读 `QPlainTextEdit` 天然可拖选 + Ctrl+C，内容不变时不重置选区；无用例 |
| FB-327 | 通过 | 截图三行「--」；`repliesUpdateReadonlyValues`（回包后音量/增益更新） |
| FB-328 | 通过 | 右栏五项行高 1/2/3/1/3 由 `AudioPanelCards.cpp:616-620`（`buildReadonlyValue` 的行数实参）保证，指标区在滚动容器里（`:635-637`）；截图可见「连接 / 文件 / 采集 / 播放 / 设备」五项与标题、刷新按钮 |
| FB-329 | 通过 | `repliesUpdateReadonlyValues`（0x8401 首字节 37 → 显示 37；空负载不改） |
| FB-330 | 通过 | 同用例（0x8204 0 → 两增益=输入整数、曲线「已下发」；1 → 失败/失败/下发失败） |
| FB-331 | 通过 | 同用例（0x841E 0/1 → 已下发/下发失败；空负载不改） |
| FB-332 | 通过 | 截图「未连接」；连接状态由事件写入 |
| FB-333 | 通过（代码，缺单测） | `AudioPanel.cpp:594-603`：active 决定「正在录音/已停止」、complete 追加「（完整）/（存在缺失）」、录音期间两个模式按钮 `setEnabled(!active)`；「已停止（存在缺失）」由 `test_audio_panel::statsEventUpdatesMetricsAndCompleteness:827-833` 断言，active 与按钮禁用只有代码 |
| FB-334 | 通过（代码，缺单测） | `AudioPanel.cpp:611-614`「文件名 · 完整/不完整」；文件名来自 `openWav` 的 `wav/<stamp>_<mode>.wav`（`AudioRecordPcm.cpp:382-389`），真机未核对 |
| FB-335 | 通过 | `AudioPanel.cpp:680-691` 三行采集文本（帧/秒/KB/s/序号 + 缺失/丢帧/WS + CH1/CH2 peak/rms/clip）；`statsEventUpdatesMetricsAndCompleteness`；截图初值「帧 0 · PCM 0 B · 序号缺失 0 · 不完整 0」 |
| FB-336 | 通过 | `AudioPanel.cpp:104-106` 三条 RPC 文字映射 + 紧凑 JSON；截图「设备 等待设备状态」 |
| FB-337 | 通过 | `AudioPanel.cpp:638-641`（循环播放/正在播放/已停止）；截图「未播放」；真机出声未实测 |
| FB-338 | 通过 | `AudioPanel.cpp:645-646` 「HTTP 」前缀写同一播放行 |
| FB-339 | 通过 | `test_audio_panel::playWithoutFileShowsError`（「错误：」写设备行、界面不崩） |
| FB-340 | 通过 | `AudioRecordPcm.cpp:62` `sendAt` 走主串口并记 `PC-TX>`；`enterOpensDeviceSocket` |
| FB-341 | 通过（代码，缺单测） | 独占检查 + 三类提示（未连接/循环未退/其它任务） |
| FB-342 | 通过 | `AudioPanel.cpp:232` 三个命令字回包投递音频状态；`repliesUpdateReadonlyValues` |
| FB-343 | 通过（代码）/未实测（设备抓包） | `AudioPlaybackServer.cpp:129-176` 200 + `audio/wav` + Content-Length + 64KB 分块；真机抓包未做 |
| FB-344 | 通过（代码，缺单测） | `AudioPlaybackServer.cpp:98-128` 只对随机路径返回 200，其余 404 |
| FB-345 | 通过 | `enterOpensDeviceSocket` 断言 configure 六键（16000/16/4/34/MRNN/模式号） |
| FB-346 | 通过 | `AudioRecordPcm.cpp:382-389` 模式 1/2 文件名后缀；模式越界报「录音模式仅支持1或2」 |
| FB-347 | 通过 | `recordingWritesWavFromWirePcm`（configure → 建 WAV → start_recording 顺序） |
| FB-348 | 通过（代码，缺单测） | `AudioRecordPcm.cpp:216` 启动失败 → `closeWav("启动失败")` + 清录音标记 |
| FB-349 | 通过（代码，缺单测） | 启动成功后投 record(active=true)（`AudioRecordPcm.cpp:203-216` 之后的状态广播） |
| FB-350 | 通过 | `recordingWritesWavFromWirePcm`（stop → 指标 → 冲队列 → 关文件 → record(active=false, complete)） |
| FB-351 | 通过 | 同用例断言 WAV 属性 (2, 2, 16000) |
| FB-352 | 通过（代码，缺单测） | 每轮清零统计 + file 事件带路径 |
| FB-353 | 通过（代码，缺单测） | 包长不能被 8 整除即丢弃并计不完整 |
| FB-354 | 通过（代码，缺单测） | 非录音态或写入器已关时丢弃并计数 |
| FB-355 | 通过（代码，缺单测） | 每 8 字节取前 4 字节写入（前两路） |
| FB-356 | 通过（代码，缺单测） | `AudioRecordPcm.cpp` 逐样本累计峰值/平方和/削波（≥32767 计削波），均方根按每声道样本数算；`AudioPanel.cpp:691` 拼 CH1/CH2 三个指标显示；无改样本值的用例 |
| FB-357 | 通过（代码，缺单测） | 写盘异常 → error「WAV 写入失败：」+ 不完整 |
| FB-358 | 通过（代码，缺单测） | PCM 队列上限 512 帧，满则丢并计数 |
| FB-359 | 通过 | 指标 250ms 节流（用例断言 1 秒内不超过 5 条 + 强制刷新多 1 条） |
| FB-360 | 通过 | `emitMetrics` 14 个字段（帧/字节/秒/速率/序号/丢帧/不完整/下载/峰值/均方根/削波/队列丢弃/WS 错误/完整性） |
| FB-361 | 通过 | `statsEventUpdatesMetricsAndCompleteness`（丢帧/不完整/未确认条件判不全） |
| FB-362 | 通过（代码，缺单测） | 5 种关闭原因（切换/启动失败/停止/连接断开/连接关闭）常量齐全 |
| FB-363 | 通过 | 同用例（upFrames 100 → 序号 99、sequenceGaps 3 → 丢帧 3、队列丢弃 2、WS 错误 1） |
| FB-364 | 通过（代码，缺单测） | completed/stopped/error 三个事件停 HTTP |
| FB-365 | 通过（代码，缺单测） | `AudioRecordController.cpp:270-293`：对端断线时锁存 `m_aborted`、冲队列、`closeWav("连接断开")`（`closeWav` 在 `m_aborted` 为真时完整性强制 false）并释放 HTTP；`disconnectDeletesConvertedWavAndStopsHttp` 只证同一条掉线路径上的临时副本清理与 HTTP 释放（FB-040），未断言 WAV 完整性 |
| FB-366 | 通过（代码，缺单测） | 播放中选新 WAV 报「播放中请先停止，再选择新的 WAV」 |
| FB-367 | 通过（代码，缺单测） | 四类校验文案（多声道/压缩/位宽/采样率） |
| FB-368 | 通过 | 选 44.1kHz 单声道 WAV 会生成一份临时 16k 副本（`test_audio_panel::disconnectDeletesConvertedWavAndStopsHttp:1014-1019` 断言副本数 +1、掉线后删除）；重采样本身由 `test_pcm_convert`（长度/端点/采样率、上采下采）覆盖；副本文件头的 16000 未直接断言 |
| FB-369 | 通过（代码，缺单测） | play_file 信息含声道/位宽/采样率/帧数/秒数与 converted_rate |
| FB-370 | 通过 | `playWithoutFileShowsError`（三种前置各一条） |
| FB-371 | 通过（代码，缺单测） | `AudioPlaybackServer` 端口由系统分配、每次生成随机 32 位 hex 路径 |
| FB-372 | 通过（代码，缺单测） | URL + loop 交给 start_playback |
| FB-373 | 通过（代码，缺单测） | 下发失败停 HTTP 并上抛 error |
| FB-374 | 通过（代码，缺单测） | 停播请求后无论成败关 HTTP；仅确认后投 play(active=false) |
| FB-375 | 通过（代码）/未实测（出声） | 试听走 MCI（`CloudPagePlayer.cpp`），无音频设备未实测 |
| FB-376 | 通过（代码）/未实测（出声） | 8192 字节起播阈值（`CloudPagePlayer.cpp:16-18`） |
| FB-377 | 通过（代码） | TTS_COMPLETE/COMPLETE 兜底补播逻辑 |
| FB-378 | 通过（代码） | 播放通道不可用只记一条「TTS 播放不可用」并降级 |
| FB-379 | 通过（代码） | 断开/打断/会话结束/关窗四路停播 |

### 2.7 云端 JOYINSIDE 页（FB-380..438，59 条）

实现：`ui/pages/cloud/CloudPage.cpp`（646）、`CloudPageUi.cpp`（448）、`CloudPageEvents.cpp`（362）、`CloudPageSynth.cpp`（300）、`CloudPageBook.cpp`（238）、`CloudPagePlayer.cpp`（225）、`CloudPageTimbres.cpp`（156）、`core/transport/ws_client*.cpp`、`core/model/settings.cpp`。
单测：`test_cloud_page`（22 个用例，178 处断言）、`test_cloud_page_theme`（3）、`test_ws_client`（22）、`test_ws_client_frames`（15）、`test_settings_credentials`（8）、`test_joy_crypto`（6），全绿；截图 `wave2-cloud-{graphite,ivory}.png`。

| 编号 | 判定 | 证据 |
|---|---|---|
| FB-380 | 通过 | `test_cloud_page::credentialAreaStartsCollapsed`（默认 7 行不可见，展开后可见）；截图凭据卡只有标题行 + 「显示凭据」 |
| FB-381 | 通过 | `test_cloud_page::credentialFieldsFollowSourceOrder`（7 个键顺序与标签、文件缺失时 sn=`010203040506`） |
| FB-382 | 通过 | 截图「botId: 未获取」；`connectFetchesTokenThenWss` 断言成功后 32 位 hex 标签 |
| FB-383 | 通过 | `saveCredentialsWritesFile`（文件 joyinside.sn 更新 + 状态条「凭据已保存」） |
| FB-384 | 通过 | `reloadCredentialsOverwritesInputs`（整体覆盖 + 状态条「凭据已重新加载」） |
| FB-385 | 通过 | `clearBotIdEmptiesFileAndLabel`（输入框空、文件 botId 空、标签复位） |
| FB-386 | 通过 | `test_settings_credentials::loadMissingFileReturnsDefaults`、`loadBrokenJsonReturnsDefaults`、`loadKeepsExtraKeys` |
| FB-387 | 通过 | `test_cloud_page::enterTriggersSendShiftEnterDoesNot`（回车上屏清空 + `[TX] 我:`；Shift+回车不发送）；截图卡头「回车发送，Shift+回车换行」 |
| FB-388 | 通过 | `sendTextChatSendsFourFrames`（AUDIO_FINISH→INTERRUPT→VOICE_CHAT_UPDATE→TEXT、TEXT 用新 mid、清空、状态） |
| FB-389 | 通过（帧）/未实测（停本机声音） | `interruptSendsTwoFrames`（两帧 + 「-- 已打断 --」+「已打断」）；停播需音频设备 |
| FB-390 | 通过 | `notConnectedWarnsOnSendAndInterrupt`（发送、打断、单条与批量合成统一「未连接, 请先点「连接」」且不发帧） |
| FB-391 | 通过 | `connectRequiresSn`；`connectFetchesTokenThenWss`（无 botId → 先 getToken 再 register） |
| FB-392 | 通过 | `test_ws_client::buildsGetTokenRequest`、`rejectsMissingCredentials`、`reportsTokenErrorCode`、`reportsMissingAccessToken` |
| FB-393 | 通过 | `test_ws_client::buildsRegisterRequest`、`reportsRegisterStateError`、`reportsMissingBotId`；`test_joy_crypto::computesMd5Hex` |
| FB-394 | 通过 | `credentialChangeClearsBotId`（改 sn 再连 → 清旧 botId + 日志） |
| FB-395 | 通过 | `credentialChangeClearsBotId` 后段注入 `test-bot` → 文件不变 + 日志「botId 异常」 |
| FB-396 | 通过 | `test_ws_client::buildsSignedWssUrl`（9 个查询键 + accessVersion=V2）、`refusesWssWithoutBotId` |
| FB-397 | 通过 | `test_ws_client::exposesHeartbeatParameters`（15/10）、`reportsConnectFailure`、`closesLinkWhenPongTimesOut` |
| FB-398 | 通过 | `test_ws_client::logsOpenAndSendsSessionFrame`（open 后第一条上行是会话开始帧） |
| FB-399 | 通过 | `test_ws_client_frames::sendsTextChatFrame` + `test_ws_client` 会话帧断言（audio-only 与 MCP 两分支） |
| FB-400 | 通过 | `test_joy_crypto::buildsJwtVector`（三段、无等号、did=sn）、`returnsEmptyJwtWithoutToken` |
| FB-401 | 通过 | `test_joy_crypto::signsFourKeys`、`signsFiveKeys`（固定 hex 逐字符相等） |
| FB-402 | 通过 | `test_ws_client_frames::updatesVoiceConfigFields`（codec=mp3、sampleRate 字符串、voiceSpeed/voiceVolume 数字、voiceId 字符串） |
| FB-403 | 通过 | `refusesFramesWithoutSessionMid`、`reportsSendFailure`、`dropsSendWhenDisconnected` |
| FB-404 | 通过 | 截图「小犀 (40228)」；`synthParamDefaults` 断言默认文本与内置表条数 |
| FB-405 | 通过 | 截图音量「5」；`synthParamDefaults` 断言初值 |
| FB-406 | 通过 | 截图语速「1.0」；同用例断言 |
| FB-407 | 通过 | 截图采样率 16000；`synthSendsConfigThenSynthesisFrames` 断言 sampleRate 是字符串 |
| FB-408 | 通过 | 截图音调「0」；合成帧 pitch 为浮点（同用例） |
| FB-409 | 通过 | 截图情绪「中立 (0)」；emotion 为字符串（同用例） |
| FB-410 | 通过 | 截图参数区右侧「(音调/情绪为官方引擎参数, WS 协议未公开, 可能不生效)」 |
| FB-411 | 通过（含已裁决偏离） | `test_cloud_page` 回退用例（音色空→40228、情绪 abc→0）；数值非数字改为「中断本轮并提示、不下发任何帧」（`:760` 注明「FB-411 裁决」），与 Python 抛 ValueError 的差异已记录 |
| FB-412 | 通过 | `test_cloud_page` 单条合成用例（换行换全角逗号、只有一条、日志「合成[n]:」） |
| FB-413 | 通过 | 批量合成用例（按行切分、丢空行、序号递增、结束「完成」+ 目录日志） |
| FB-414 | 通过 | `synthGuardsAndQueue`（四类提示：合成中/未连接/空文本/批量无有效行） |
| FB-415 | 通过 | `test_cloud_page::synthSendsConfigThenSynthesisFrames`（先配置帧再合成帧、日志与状态文字） |
| FB-416 | 通过 | `synthAudioLandsInMp3WithCleanName`（`a/b:c*?`→`a_b_c__.mp3`、同名 `_2`、文件长度等于收到的字节） |
| FB-417 | 通过 | `synthTimeoutEndsCurrentItem`（5.6s 后断言「超时(5s 无音频)」+「无音频返回」）；保存失败分支见 `CloudPageSynth.cpp` |
| FB-418 | 通过 | 动作行文字「合成中 N: …」→「已保存: 文件名」→「完成」（同两个用例断言） |
| FB-419 | 通过 | 截图「结果保存到 mp3/ 目录」与「批量合成: 每行一条文本, 逐条合成保存」 |
| FB-420 | 通过 | `rxEventsUpdateChatLog`（SERVER_VOICE_CHAT_UPDATED → 状态条「🟢 会话就绪, 可以发文字了」） |
| FB-421 | 通过 | 同用例（CFG_BOT_EVENT 追加「名 (id)」到音色下拉末尾、不重复） |
| FB-422 | 通过 | 同用例（CALL_AGENT_START_EVENT → 「AI 开始处理 ...」） |
| FB-423 | 通过 | 同用例（同文本只写一行、`[RX] AI:` 前缀、TTS_SENTENCE_START 置在途） |
| FB-424 | 通过（合成收尾）/未实测（对话兜底播放） | `TTS_COMPLETE` 合成模式走 `finishCurrentSynth`（多用例覆盖）；对话模式兜底播放需音频设备 |
| FB-425 | 通过（代码，缺单测） | COMPLETE 在对话模式清在途并回「🟢 会话就绪」；合成模式忽略 |
| FB-426 | 通过（代码，缺单测） | CALL_AGENT_INTERRUPTED / INTERRUPT 两条不同提示 + 清在途 |
| FB-427 | 通过（代码，缺单测） | VOICE_CHAT_EXIT_EVENT → 停播 + 「-- 对话结束 --」+「已连接, 会话已结束」 |
| FB-428 | 通过（代码，缺单测） | EMPTY_CONTENT → 「(空回复, 无内容)」 |
| FB-429 | 通过（代码，缺单测） | contentType=EXCEPTION → 「服务端异常: code=… msg」 |
| FB-430 | 通过（代码，缺单测） | ASR → 「[RX] AI(ASR): …」 |
| FB-431 | 通过（代码，缺单测） | AGENT 带/不带 eventType 两分支 |
| FB-432 | 通过（合成分流）/未实测（对话播放） | 合成模式入缓冲（落盘用例反证）、非合成交播放通道；对话出声需设备 |
| FB-433 | 通过 | `bookPlayAndStopSendFrames`（PLAY 带 book/chapter/includeTTS，STOP「有声书已停止」，PANG 忽略） |
| FB-434 | 通过（帧）/未实测（下载） | `bookPlayAndStopSendFrames` 断言 AUDIO_BOOK_PLAY 帧与日志；`CloudPageBook.cpp:91` 起下载线程，真实地址未测 |
| FB-435 | 未实测 | 需真实音频地址 + 音频设备：`CloudPageBook.cpp:13-18`（150 拍等待、30s 超时、`joyinside_book_tmp.mp3`）、`:181`「🎵 有声书开始播放」 |
| FB-436 | 未实测 | 1s PING 与自然播完补发 finish=true 的 STOP（`CloudPageBook.cpp:186-215`），无播放设备触发不到 |
| FB-437 | 未实测 | `ttsWasPlaying()` 判据 + 600 拍等待后从头重播（`CloudPageBook.cpp:16,195`） |
| FB-438 | 通过 | `bookPlayAndStopSendFrames`（停保活/停播放/清书参数 + 已连接时 finish=false 的 STOP + 日志） |

### 2.8 设置与主题、窗口与交互、公共控件（FB-439..577，139 条）

实现：`ui/widgets/theme.cpp`（576+）、`nav_bar.cpp`（526）、`controls.cpp`（682）、`app/MainWindow.cpp`（453）、`ui/theme.qss`、`core/model/paths.cpp`、`ui/pages/serial/DebugPanel.cpp`。
单测：`test_theme`（15 个用例，106 处断言）、`test_main_window`（15 个，112 处）、`test_upgrade_panel_theme`（4）、`test_cloud_page_theme`（3）、`test_audio_panel::themeChangeRefreshesInlineColorsAndCanvas`、`test_log_view::themeSwitchReColorsLevelLines`、`test_paths_rules`（8），全绿；12 张深浅两套截图。

#### 2.8.1 配色与设置（FB-439..473）

| 编号 | 判定 | 证据 |
|---|---|---|
| FB-439 | 通过 | 页面在构造期按 `widgets::theme` 取色、订阅 `Theme::changed` 重刷；`test_xmode_panel`/`test_audio_panel`/`test_upgrade_panel_theme`/`test_cloud_page_theme`/`test_log_view::themeSwitchReColorsLevelLines` 断言换配色后取色变化；抽检的 6 张截图（含 audio/factory/cloud 的 ivory）无深色残留，t37 另出 20 张逐页验收（`docs/gate3-evidence/theme-final.md`） |
| FB-440 | 通过 | `core/model/paths.cpp:10-19,52-84`（CMakeLists.txt + main 目录双条件、逐级向上、无命中回落上两级）；`test_paths_rules::defaultProjectRootFindsNearestAncestor`、`defaultProjectRootFallsBackTwoLevels` |
| FB-441 | 通过 | `paths.cpp:35` `appDir()` = `QCoreApplication::applicationDirPath()`；`test_paths_rules::appDirMatchesApplicationDirPath`、`resourcePathJoinsAppDir` |
| FB-442 | 通过 | `AudioCurveCanvas` 订阅主题变化整幅重绘；`test_audio_panel::themeChangeRefreshesInlineColorsAndCanvas` |
| FB-443 | 通过（代码，缺单测） | `DebugPanel.cpp:192-195`「留空使用默认工程目录」占位/提示 + 「选择目录」；对话框与回填未实测 |
| FB-444 | 通过 | `paths.cpp:22-32,84-92`（`~` 展开、清路径）；`test_paths_rules::projectRootFromInputEmptyUsesFallback`、`projectRootFromInputCleansPath`、`projectRootFromInputExpandsHome` |
| FB-445 | 通过 | 换配色后日志区/回包框/产测日志由 QSS token + `Theme::changed` 重刷；`test_log_view::themeSwitchReColorsLevelLines`（正文等级色随配色换成 ivory 的 `#2f7d51`）、`test_upgrade_panel_theme::labelsFollowPaletteSwitch` |
| FB-446 | 通过 | `DebugPanel.cpp:627-632`：无 CMakeLists.txt → 日志「!! 不是 ESP-IDF 工程目录: …」+ 警告框；`test_serial_page_wiring` 无该分支用例，代码路径清晰 |
| FB-447 | 通过（代码，缺单测） | 任务启动禁用三个工具按钮（烧录还禁用「连接」）、子进程输出逐行入日志、结束恢复；wave1 已记 `test_set_tool_buttons` 未做 |
| FB-448 | 通过（代码）/未实测（真机文件名） | `AudioRecordPcm.cpp:382-389`：`wav/` 目录 + `yyyyMMdd_HHmmss_zzz_<mode>.wav`；生成的文件名未在真机核对 |
| FB-449 | 通过 | `paths::appDir()` + 合成目录 `<数据目录>/mp3`（截图「结果保存到 mp3/ 目录」；`test_cloud_page::synthAudioLandsInMp3WithCleanName` 落盘路径） |
| FB-450 | 通过 | `test_cloud_page_theme::followsPaletteSwitch`（10 套配色逐套断言页面/标签取色） |
| FB-451 | 通过 | `test_main_window::paletteButtonAndMenu:146`「VS Code」；截图导航栏底部「VS Code」+ 色块 + ▾ |
| FB-452 | 通过 | 同用例 `:147-160`（10 项、「名 · 深/浅」后缀、回调发 forest）；截图 |
| FB-453 | 通过 | `test_theme::settingsRoundTrip`（文件内容恰 `{"theme": "forest"}` 两空格缩进）、`themeSwitchAndPersist`（写回并读回） |
| FB-454 | 通过（代码，缺单测） | 换配色只调 `Theme::apply()`（重渲染 QSS + 发 changed），不重建页面对象；无「连接/日志行数不丢」用例 |
| FB-455 | 通过 | `test_theme::settingsBadFiles`（5 种坏文件 → graphite，`light`→ivory）、`resolveAliases` |
| FB-456 | 通过（代码，缺单测） | `MainWindow.cpp:43-107` 属性号 20→19，仅在深浅变化时调；无打桩计数用例 |
| FB-457 | 通过（代码，缺单测） | `theme.cpp:152-159` 两套字体候选表 + `uiFont/monoFont` 取第一个可用；`test_theme::scales:223-224` 只断言字号与 bold |
| FB-458 | 通过 | `test_theme::scales:209-213`（8/9/10/12/15） |
| FB-459 | 通过 | `test_theme::scales:214-222`（间距 4/8/12/16/24/32、圆角 5/8/12） |
| FB-460 | 通过 | `test_theme::paletteListAndOrder`（10 套、深 6 浅 4、顺序与中文名） |
| FB-461 | 通过 | `resolveAliases`（空/dark/light/rainbow/forest） |
| FB-462 | 通过 | `test_theme::derivedTokens`（10 套逐套 status_bg=panel、nav_active_bar=accent、on_accent=accent_fg、shadow=card×0.62/0.88） |
| FB-463 | 通过 | `test_theme::accentTextContrast`（10 套 accent_text 对 accent_soft ≥3.6:1） |
| FB-464 | 通过 | `test_theme::faintOverrides`（ivory/paper/mist/sand 四个固定值） |
| FB-465 | 通过 | `test_theme::statusColorsShared`（ok 只有两种值、深 6 浅 4；shell 七字符） |
| FB-466 | 通过 | `test_theme::levelAndHighlightColors`（RAW/未知→R、六键、I=`#6cc48c`） |
| FB-467 | 通过（口径差异） | 九色互不相同、深色槽 1=`#2a6640`、浅色槽 9=`#c0c8de`（`test_theme::levelAndHighlightColors:180-190`）。差异：`highlightColor(0)` 夹到槽 1，源码取第 9 色（源码疑似缺陷）；另见第四节第 1 条（LogView 的九色取的是 theme 表而不是 logview 默认表） |
| FB-468 | 通过 | `test_theme::getColorFallbacks`（`#123456` 原样、未知名 `#ff00ff`、`colors()` 引用当前配色） |
| FB-469 | 通过 | `ui/theme.qss` 的 QComboBox 常规/hover/disabled + 弹出列表；`test_theme::styleSheetCoversWidgetStates`（21 个选择器齐全） |
| FB-470 | 通过（架构等价） | Qt 没有 canvas 控件树与 `paint/retint` 注册表：全局 QSS 负责「按角色上色」，需要重绘的控件订阅 `Theme::changed`（`AudioCurveCanvas`、`XmodePanel`、`DebugPanel`、`CloudPage`、`LogView`）。用户可见结果（换配色后全部重上色）由 6 页 × 10 套截图 + `test_cloud_page_theme` 证。 |
| FB-471 | 未实现（无调用点） | 未复刻 `F` 旧记号字典。依据：Python 侧 `theme.F` 在 `tools/joytool` 下没有任何读取点（只有 `theme.py:791-820` 定义与 `theme.py:13` 注释），属死代码；等价语义由 `uiFont/monoFont` 提供。若 lead 要求逐 API 复刻，此项改判未实现待补。 |
| FB-472 | 通过 | `levelColors()` 六键 + `monColor()`=`paletteColors()["shell"]`（`test_theme::levelAndHighlightColors`、`getColorFallbacks:202-203`） |
| FB-473 | 未实现（无调用点） | 未复刻 `set/apply_style/apply_window_chrome` 三个旧名；等价语义为 `Theme::setPalette`（只改配色与深浅，`themeSwitchAndPersist` 证不重复发信号）、`Theme::apply`、`MainWindow::applyWindowChrome`。Python 侧无旧名调用点（`serial_page.py` 用的是 `theme.set_palette/apply_ttk/apply_window_chrome`）。 |

#### 2.8.2 窗口与交互（FB-474..512）

| 编号 | 判定 | 证据 |
|---|---|---|
| FB-474 | 通过 | `test_ui_smoke::serialPageHasFiveViews`；截图标签「监视 / 产测 / 音频 / MCU 升级 / 升级」，首屏监视高亮 |
| FB-475 | 通过 | 同用例切五页断言只显示目标页；截图切换后的两页 |
| FB-476 | 通过（截图）/未实测（拖动夹取） | 截图音频页上下分栏与下半左右分栏、「音量曲线预览」「横轴音量 0~100 · 纵轴 dB」；拖动到最小值未实测 |
| FB-477 | 通过 | `RoundedButton::setText` 后 `sizeHint` 变宽（`test_main_window::roundedButtonMeasureAndKeyboard:210-212`） |
| FB-478 | 通过 | 同用例 `:218-220`（禁用后键盘不再触发）；`roundedButtonStyles:198-202`（禁用外观无底色、faint、箭头） |
| FB-479 | 通过 | 截图默认只见日志卡；`DebugPanel.cpp:136` `m_sendArea->hide()`；比例常量见构建处 |
| FB-480 | 通过（Gate 4 补实现） | `widgets/metrics::SIDEBAR_SHARE_MIN_WIDTH=1200` + `canShareSidebarWidth()`（`nav_bar.h:34-39`）；`SerialPage::canShareWithSidebar()` 按主窗口宽度判定，`DebugPanel::sendPanelShown` → `MainWindow` 在放不下时收导航（`MainWindow.cpp` 的 `sidebarFitsWithSendPanel`、`resizeEvent`）。单测 `test_shell_share::shareThresholdIs1200`（1199 否 / 1200 是）、`expandPanelCollapsesSidebarAtMinWidth`（1180 且导航可见 → 展开面板后导航收起）、`expandPanelKeepsSidebarWhenWide`（1280 并存）。原判「未实现」作废 |
| FB-481 | 通过（代码，缺单测） | `SerialPage` 关页链路：停循环、停录音、取消 XModem 并关它自己的串口、停监视；无「关窗后端口可被别的工具打开」实测 |
| FB-482 | 通过 | 升级页垂直分栏 12%/72/260 + 截图导航 chip 与标题完整可见 |
| FB-483 | 通过 | `test_upgrade_panel::toolNavigationHasSingleTool`；截图「升级工具 | US673 固件升级」 |
| FB-484 | 通过 | 截图 MCU 页上下两块 33% 分栏 |
| FB-485 | 通过 | 截图产测页上栏参数卡、下栏判定结果与日志（0.30 比例） |
| FB-486 | 通过 | 截图产测下栏左判定结果 / 右产测日志 |
| FB-487 | 通过（代码） | `AudioRecordController.cpp:156-186` `beginAction` 忙时拒绝并报「上一个录音操作（X）还没结束，请稍候」；`test_audio_panel::recordingBusyCoversTransitionWindow` 覆盖忙态窗口 |
| FB-488 | 通过（代码，缺单测） | 每个动作 `beginAction/finishAction` 成对投 busy(active=true/false) |
| FB-489 | 通过（代码，缺单测） | 动作内异常统一 `reportError` 成界面 error 文本，不抛到界面 |
| FB-490 | 通过（代码，缺单测） | `shutdown()` 顺序：stop_playback→stop_recording→exit_recording→0x0FEE=0→关 WS/HTTP→删临时 16k WAV |
| FB-491 | 通过（代码，缺单测） | 合成文本框/对话框的滚轮事件自滚 1 单位并拦下外层 |
| FB-492 | 通过（代码，缺单测） | 事件泵 50ms/200ms 两档节拍 + 单条异常隔离（写「事件处理异常:」） |
| FB-493 | 通过（代码） | 关窗停播书保活、断 WS、停本机 TTS，全程不抛 |
| FB-494 | 通过 | 截图首屏为串口助手页且导航「串口助手」高亮；`test_ui_smoke` |
| FB-495 | 通过 | `MainWindow.cpp:89` 标题「JOYTOOL · 设备调试中心」（截图不含标题栏，代码为准） |
| FB-496 | 通过 | `test_main_window::normalWindowMetrics:70-71` WINDOW_MIN_WIDTH=1180/HEIGHT=740 |
| FB-497 | 通过 | 同用例 `:61-65`（1920×1080 → 1382×756、x=269、y=108） |
| FB-498 | 通过（代码）/未实测（改名 app.ico 启动） | 图标加载放在异常/缺失判断里，缺图标不带图标启动 |
| FB-499 | 通过 | `MainWindow.cpp:180-189` 状态栏 26px、初值「就绪」、右侧「串口 N 个」；截图底部「未连接」+「串口 1 个」；页面经 `setStatus` 单一出口 |
| FB-500 | 通过 | `test_main_window::toggleRail`（34px 固定、◀/☰、点击发信号）；截图左侧细轨「◀」 |
| FB-501 | 通过（代码，缺单测） | 收起时导航与分隔条一起隐藏、页面区占满右侧 |
| FB-502 | 通过（Gate 4 补实现） | `SerialPage::setSendPanelVisible(bool)` 暴露让位入口（`SerialPage.cpp`），`MainWindow::setSidebarVisible(true)` 在放不下时先收面板、面板拒绝（循环发送）就放弃本次展开并保持页面区宽度（`MainWindow.cpp`）；提示只进监视区不清主窗口状态栏。单测 `test_shell_share::expandSidebarYieldsSendPanel`、`expandSidebarGivenUpWhileLooping`（导航保持收起、面板仍在、日志含「!! 循环发送中，请先停止循环」、状态栏无该句）。原判「未实现」作废 |
| FB-503 | 通过 | `metrics::NAV_MIN_WIDTH=208 / PAGE_MIN_WIDTH=620`（`normalWindowMetrics:72-73`）+ 初始 16% 由 `setSizes` 套用 |
| FB-504 | 通过 | `test_main_window::navBarItems`、`navClickAndKeyboard`（两项、键 serial/cloud、点击与空格发页键） |
| FB-505 | 通过 | `navSelectionHighlight`（只有当前页 active、竖条宽 3、颜色 accent） |
| FB-506 | 通过 | `navHoverFeedback`（移入/移出切换，悬停不画竖条） |
| FB-507 | 通过 | `brandTitleFit` + 截图品牌区（26px 主色方块、JOYTOOL、副标题「设备调试中心」） |
| FB-508 | 通过 | `brandTitleFit:135-138`（400 宽→15 磅，208 宽落在 10..15） |
| FB-509 | 通过（代码，缺单测） | `MainWindow.cpp:38-39` 1200ms 后每 50ms 预建一页、建完不再排 |
| FB-510 | 通过（代码，缺单测） | 取未建页键时现场构建；`pages()` 只遍历已建页 |
| FB-511 | 通过（代码，缺单测） | 关窗先停预建定时器，再逐页 `shutdown()`（无该方法跳过、异常继续），最后关闭 |
| FB-512 | 通过（代码）/未实测（150% 缩放） | Windows 下进程 DPI 感知 = 1，非 Windows/失败直接跳过 |

#### 2.8.3 公共控件（FB-513..545）

| 编号 | 判定 | 证据 |
|---|---|---|
| FB-513 | 通过 | `test_main_window::roundedButtonStyles`（primary→accent、ghost→elevated、subtle→无底色、danger→danger_soft；文字/描边同时断言） |
| FB-514 | 通过（代码，缺单测） | 悬停/离开切 elevated/border，禁用不响应（`RoundedButton` 的 hover 状态机）；无 Enter/Leave 断言 |
| FB-515 | 通过 | `roundedButtonMeasureAndKeyboard:214-217`（空格点击一次；禁用后不再触发） |
| FB-516 | 通过 | 同用例（`setFocus` + `Key_Space` 触发 clicked） |
| FB-517 | 通过 | `roundedButtonStyles:198-202`（禁用：fill 空、text=faint、无描边、arrow 光标） |
| FB-518 | 通过 | `roundedButtonMeasureAndKeyboard:210-212`（改文字后宽度变大） |
| FB-519 | 通过 | 同用例 `:209`（高度 = max(27, 行距+10)） |
| FB-520 | 通过（代码，缺单测） | 换配色后按当前视觉状态重取色（订阅 `Theme::changed`） |
| FB-521 | 通过 | `test_main_window::chipBasics`（点击执行回调、自身不翻转） |
| FB-522 | 通过 | 同用例 `:242-245`（回车触发一次） |
| FB-523 | 通过（代码，缺单测） | 悬停提亮（elevated 底 + border 描边）；无取色断言 |
| FB-524 | 通过 | `chipBasics:235-240`（激活=accent_text；带等级码用等级色） |
| FB-525 | 通过 | 同用例 `:228`（最小高 24） |
| FB-526 | 通过 | `chipGroupBehaviour`（多选：点已选取消、点未选加入） |
| FB-527 | 通过 | 同用例（单选：切换、点已选不变） |
| FB-528 | 通过 | 同用例（on_change 收到集合） |
| FB-529 | 通过 | 同用例 `:266-267`（初始选中不回调） |
| FB-530 | 通过 | 同用例 `:285-286`（setBackground(card) 后底色为当前 card） |
| FB-531 | 通过 | 同用例 `:287-289`（chips() 副本删键后内部仍 4 个） |
| FB-532 | 通过 | `statusPillStates`（idle/ok/warn/danger/info 圆点色） |
| FB-533 | 通过 | 同用例 `:306-308`（改文字后宽度变大、状态更新） |
| FB-534 | 通过（代码，缺单测） | `Card` 圆角底板 + 顶部高光 + 底部落影（宽>2r+8 且高>24 才画）；无图元断言 |
| FB-535 | 通过（代码，缺单测） | 尺寸变化/换主题重绘底板 |
| FB-536 | 通过 | `test_main_window::separatorAndSectionTitle:314-317`（横 1 高、竖 1 宽） |
| FB-537 | 通过（代码，缺单测） | 输入框聚焦描边 accent、失焦 border（QSS `QLineEdit:focus`） |
| FB-538 | 通过（代码，缺单测） | 内外边距 8/4、按字符数定宽 |
| FB-539 | 通过（代码，缺单测） | `config/bind/get/icursor` 转发内部输入框 |
| FB-540 | 通过（代码，缺单测） | 只读底色 elevated（QSS `QLineEdit:read-only`） |
| FB-541 | 通过（代码，缺单测） | 容器变化时内部按尺寸减内边距拉伸 |
| FB-542 | 通过（代码，缺单测） | `widgets::entry()` 工厂 |
| FB-543 | 通过 | `separatorAndSectionTitle:319-325`（分组标题文字与左侧竖条） |
| FB-544 | 通过（代码，缺单测） | `section_title()` 工厂 |
| FB-545 | 通过（代码，缺单测） | `widgets::toggleChip`（`controls.cpp:756`，点击翻转并把新布尔交回调） |

#### 2.8.4 滚动容器与自绘控件（FB-546..577）

| 编号 | 判定 | 证据 |
|---|---|---|
| FB-546 | 通过 | `ScrollFrame`（`controls.cpp`）+ `test_main_window::scrollFrameWheelStep`；截图音频右栏指标区在滚动容器内 |
| FB-547 | 通过 | 同用例（指针在容器内滚一格内容移动、容器外不抢事件） |
| FB-548 | 通过 | 同用例（单步 20px） |
| FB-549 | 通过（架构等价） | 用 Qt 原生 `QScrollBar`：拖动滑块按比例改 `value`，与内容滚动天然同步（见 1.2 规则第 1、2 条；颜色由 `theme.qss` 的 `QScrollBar` 段给） |
| FB-550 | 通过（代码，缺单测） | 内容/容器尺寸变化后重算 scrollRange；放得下时滑块铺满 |
| FB-551 | 通过（代码，缺单测） | 换主题后容器/画布/内容区底色统一取 card token |
| FB-552 | 通过（架构等价） | Qt 原生滚动条：`theme.qss:533-545` 宽 8px、滑块 `min-height: 24px`、两侧留白由 `::add-line/sub-line` 置 0 高度实现；没有 Python 那个 10px/3px 自绘参数 |
| FB-553 | 通过（架构等价） | 拖动滑块滚动由 `QScrollBar` 负责 |
| FB-554 | 通过（架构等价） | 点轨道跳转由 `QScrollBar` 的 page-step 负责 |
| FB-555 | 通过 | 滑块悬停提亮：`theme.qss:545-551` `QScrollBar::handle:vertical:hover/pressed` 用 accent 系 token |
| FB-556 | 通过（架构等价） | 内容放得下时 range=0，滑块铺满整条轨道（Qt 原生行为） |
| FB-557 | 通过 | 轨道底色走 `theme.qss` 的 terminal/panel token，未写死终端色 |
| FB-558 | 通过（架构等价） | `QScrollBar` 的 `setRange/setValue` 自动夹取到 [0, max] |
| FB-559 | 通过（架构等价） | Python 的 `set_command` 存在的原因是自绘滚动条没有 `-command` 选项；Qt 用 `valueChanged/actionTriggered` 信号，不存在 `configure(command=)` 报错的限制，也没有对外 API 差异 |
| FB-560 | 通过（架构等价） | 分隔条用 `QSplitter`（`Qt::Horizontal/Vertical`），`theme.qss:139-153` 给 6px 手柄与 hover accent |
| FB-561 | 通过（架构等价） | `QSplitter` 默认实时拖动（live） |
| FB-562 | 通过（架构等价） | Python 的「非实时只画引导线」只在 `live=False` 时可见，而源码默认 `live=True`、仓库无 `live=False` 调用点；Qt 无该分支，用户可见行为一致 |
| FB-563 | 通过（架构等价） | Qt 用每栏 `minimumWidth` 夹取（导航 208 / 页面 620 / 面板各自下限），比 Python 的统一 48px 更严；截图与 `normalWindowMetrics` 断言最小值 |
| FB-564 | 通过 | 初始比例用 `setSizes` 套用，用户拖过后 `m_userAdjusted=true` 并在 resize 时保持（`MainWindow.cpp:141-154`） |
| FB-565 | 通过（架构等价） | 无 `set_ratio(r, force)` 入口，初始比例一次性 `setSizes`；用户拖过后保持（同上），语义等价 |
| FB-566 | 通过（架构等价） | 「收起/展开第二栏」在 Qt 用 `setVisible`（导航栏/发送区），重复调用同一状态不重排（`setSidebarVisible` 有同值早退） |
| FB-567 | 通过 | 手柄 hover accent：`theme.qss:151-153` |
| FB-568 | 通过（架构等价） | `QSplitter` 手柄用系统 size 光标（水平 split → 左右箭头），方向语义一致 |
| FB-569 | 通过（架构等价） | 提示用 `setToolTip`（Qt 原生无边框置顶窗、鼠标移出即消失）；仓库只有 3 处挂提示（`DebugPanel.cpp:193`、`LogView.cpp:181`、`SerialPage.cpp:197`），悬停未截图 |
| FB-570 | 未实现（无回退实现） | `setToolTip("")` 在 Qt 里等于不显示提示，没有「空文字回退到控件自身文字」的逻辑；Python `tooltip.py:30` 才有 |
| FB-571 | 通过（架构等价） | 鼠标离开即销毁提示窗由 Qt 原生负责 |
| FB-572 | 通过 | 提示字号/底色：`theme.qss` 的 `QToolTip` 段（elevated 底、text 前景、小字号） |
| FB-573 | 通过（架构等价） | 圆角抗锯齿由 Qt 光栅引擎负责，不存在 Pillow 依赖（截图各级圆角连续） |
| FB-574 | 通过（架构等价） | 「无 Pillow 退回多边形」是 Python 的可选依赖分支，Qt 无此依赖，分支不存在 |
| FB-575 | 通过（架构等价） | 「大矩形拆成矩形+四角小图」是 Tk canvas 的性能技巧；Qt 一次 `drawRoundedRect` 即可，无视觉差异 |
| FB-576 | 通过（架构等价） | 半径超过短边一半时 `drawRoundedRect` 自动退化为胶囊形，画布外沿由 Qt 裁剪，无溢出 |
| FB-577 | 通过（架构等价） | 宽或高 ≤0 时 `drawRoundedRect` 不产生图元（Qt 自带该判定） |

## 三、wave1「未实现」14 条复核

wave1 当时判「未实现」的 14 条：FB-012、022、050、051、066、079、088、094、108、109、110、111、112、115、119（其中 066 在 wave1 属「部分未实现」）。本轮逐条复核结果：

| 编号 | wave1 | 本轮 | 证据 |
|---|---|---|---|
| FB-108 | 未实现 | **通过** | `ui/pages/serial/LogViewHighlights.cpp:150-200` 数字键入槽/同词取消/无选区清槽；`test_log_view::highlightSlotsToggleAndClear`（Key_1 入槽 → 同键取消 → 小键盘 Key_2 入槽 → 无选区按 2 清槽） |
| FB-109 | 未实现 | **通过** | 同用例末段：放 2 个槽后按 Key_0，`highlightTerms()` 空且 `extraSelections()` 清空 |
| FB-110 | 未实现 | **通过** | 同用例 `:438-441`：副本 `insert(9,"junk")` 后内部仍 1 条 |
| FB-111 | 未实现 | **未通过（口径差异）** | 九色现在取主题表：`ui/widgets/theme.cpp:142-149`（深色槽 1 `#2a6640`…槽 9 `#474f78`），基线 `logview.py:36-45` 默认是 `#ffd54f/#4dd0e1/…#64b5f6`；`ui/pages/serial/LogViewHighlights.cpp:76-78` 用 `theme::highlightColor`。**该条在 t18（aff08e1e）里被改过断言**：`git show aff08e1e -- tests/gui/test_log_view.cpp` 把 `#ffd54f` 换成 `theme::highlightColor(1)`，属「实现变了、断言跟着改」。Python 侧 `serial_page.py:2418` 的 `set_colors(...)` 不传 `highlight_colors`，所以用户实际看到的就是那九色 → 这是可见差异，不是死代码。 |
| FB-112 | 未实现 | **通过** | `test_log_view::crossLineHighlightSpansEachLine`（选 "aa"/"bb"，槽 1 词为 `"aa\nbb"`，两行各自着色） |
| FB-115 | 未实现 | **通过** | `LogViewStatusBar.cpp:29-33` 行高 = max(18, 字体行距)；`test_log_view::rowHeightMatchesFontOr18`（固定块高 + ≥18） |
| FB-119 | 未实现 | **通过** | `LogViewHighlights.cpp:28,143` 高亮前景 `#000000`；两用例都断言 foreground=#000000 |
| FB-050 | 未实现 | **通过** | 四段状态栏：连接态 / 显示·总行数 / 日志文件名+大小 / 暂停；`test_log_view::statusBarShowsFourSegments`（`未连接`→`● 已连接 COM44@115200`、`显示 3 / 共 3 行`、`▤ serial-20261204-120000.log (12KB)`、`⏸ 已暂停`）；截图底部「未连接 显示 0 / 共 0 行」。t38（75b11520）另把串口状态与文件大小接到 SerialBus |
| FB-051 | 未实现 | **通过** | 空闲提示：`test_log_view::idleNoticeShowsAfterTimeoutAndClears`（已连接 1.1s 后出现「… 等待日志打印 (设备已连接, 暂无输出)」，来行即撤，断开不提示）+ `idleIgnoresFilteredRows`（只来被过滤行不误报） |
| FB-066 | 部分未实现 | **通过** | 批量节流沿用 `LogBuffer::kBatchLines=200`（`core/model/log_buffer.h:67`）；空闲提示同 FB-051（t39/5f640717 把计时源改成 `lastArrivalMs()`，过滤行也算到达，与原版 `_on_line` 口径一致） |
| FB-079 | 未实现 | **通过** | `core/model/log_buffer.h:79-81` `appendMany`；`test_log_buffer_batch::batchMatchesSingleAppend`、`batchRespectsPauseBuffer` |
| FB-088 | 未实现 | **通过（架构等价）** | 理由：Qt 版没有画布，颜色单一真值源在 `widgets::theme`（`levelColor/monColor` + `theme.qss` 的 `terminal_bg`）。「只更新传入项、下次重绘生效」在 Qt 对应「换配色 → `Theme::changed` → 正文按新 token 重上色」，`test_log_view::themeSwitchReColorsLevelLines` 断言 graphite→ivory 后 INFO 行由 `#6cc48c` 变 `#2f7d51`、样式表带新 `terminal_bg`。没有对外 `set_colors` API 是因为不需要第二份颜色表（1.2 规则第 2 条）。 |
| FB-094 | 未实现 | **通过（架构等价）** | 理由：`QPlainTextEdit` 自带 `QScrollBar`，首尾比例由 Qt 维护并双向同步（拖动即滚动、追加即更新 range）。`test_log_view::autoScrollUnchecksWhenScrolledAway:392-399` 断言 300 行后 `bar->value()==bar->maximum()`、拖回顶部时跟随自动取消并发出 `scrollAwayChanged`。Python 的 `attach_scrollbar` 是为自绘滚动条补 `-command`，Qt 不存在该限制（同 FB-559）。 |
| FB-012（附带） | 未实现 | **通过** | 断开串口主动中止产测：`test_serial_page_wiring::factoryRunAppliesMutexAndAbort:250-253`（`bus->stopMonitor()` 后 8s 内 `!factory->isTestRunning()` 且 Factory 标志清除） |
| FB-022（附带） | 未实现 | **未通过（文案）** | 两句文案未带 `AT 0x…` 前缀：`AudioRecordPcm.cpp:77` 是「!! 发送失败: 串口写入失败」、`AudioRecordController.cpp:457` 是「<command> 响应超时」，基线 `audio_record_controller.py:349-382` 为「AT 0x…. 发送失败 / 响应超时」。属 t8/wave1 范围，供 lead 决定是否补。 |

## 四、与 Python 源码不符处（file:line）

| # | 条目 | Python | Qt | 性质 |
|---|---|---|---|---|
| 1 | FB-111 高亮九色 | `logview.py:36-45` 默认 `#ffd54f…#64b5f6`，`serial_page.py:2418` 不覆盖 | `theme.cpp:142-149` + `LogViewHighlights.cpp:76-78` 用主题表（深色槽 1 `#2a6640`）；`test_log_view.cpp:473-489` 断言已改成主题色（aff08e1e） | 可见口径差异 + 断言随实现改，**未通过** |
| 2 | FB-166 数据列下限 | `serial_page.py:3392` `column("data", minwidth=240)` | **验收期间已修复**（未提交，12:58 起）：`CommandTablePanel.cpp:152-163` 五列固定宽 44/44/280/90/56，数据列 280 ≥ 240，窄视口出横向滚动条；新用例 `dataColumnKeepsMinimumWidthAndScrolls` 第 5 轮通过 | 已闭环（第 3 轮曾判未通过） |
| 3 | FB-480 导航自动收起 | `serial_page.py:2368-2389`：窗口 <1200 且导航可见时展开面板自动收起导航；≥1200 才允许并存 | Gate 4 已补：`metrics::SIDEBAR_SHARE_MIN_WIDTH` + `SerialPage::canShareWithSidebar` + `MainWindow::sidebarFitsWithSendPanel`；`test_shell_share` 五用例 | **已闭环** |
| 4 | FB-502 展开导航时发送面板让位 | `main.py:696-707` + `serial_page.py:2277-2279` | Gate 4 已补：`SerialPage::setSendPanelVisible` 返回是否成功，`MainWindow::setSidebarVisible` 放不下先让位、被拒则放弃展开 | **已闭环** |
| 5 | FB-471 旧字体记号 `F` | `theme.py:791-820` 定义 12 个旧记号 | 未复刻；`tools/joytool` 下无 `theme.F` 读取点（死代码），等价 `uiFont/monoFont` | **未实现（无调用点）**，若要求逐 API 复刻需补 |
| 6 | FB-473 旧接口 `set/apply_style/apply_window_chrome` | `theme.py:843-875` | 未复刻旧名，等价 `Theme::setPalette/apply`、`MainWindow::applyWindowChrome`；Python 实际调用的是 `set_palette/apply_ttk/apply_window_chrome` | **未实现（无调用点）** |
| 7 | FB-570 tooltip 空文字回退 | `widgets/tooltip.py:30`：`attach(w,"")` 悬停取控件文字 | `setToolTip("")` 等于不显示，无回退逻辑（全仓只有 3 处 `setToolTip`，都不传空串） | **未实现（无回退实现）**，当前无触发点 |
| 8 | FB-411 数值参数非数字 | `cloud_page.py:838-840` 直接 `float()` 抛 ValueError（中断本次合成、在 stderr 打回调异常） | 已按裁决改成「中断本轮 + 提示，不下发任何帧」（`tests/gui/test_cloud_page.cpp:760` 注明「FB-411 裁决」） | 已裁决偏离，通过 |
| 9 | FB-402/389/438 mid 检查 | `joyinside_client.py:344-415`：`send_interrupt/book_stop/book_ping` 不查 mid | `core/transport/ws_client.cpp` 8 条统一查 mid，无 mid 记「无 session mid, 先开始会话」；页面每次发送前先 `sessionBegin` | t12 已报备的有意差异，通过 |
| 10 | FB-022 录音控制 AT 文案 | `audio_record_controller.py:349-382` 带 `AT 0x….` 前缀 | `AudioRecordPcm.cpp:77`、`AudioRecordController.cpp:457` 无前缀 | 未通过（文案），属 wave1/t8 范围 |
| 11 | FB-299 灵敏度越界告警 | `serial_page.py:1081` 分支存在但滑条范围使其不可达 | `AudioPanel.cpp` 同样保留不可达分支（源码疑似缺陷按原行为复刻） | 通过（保留疑似缺陷） |
| 12 | FB-048/078 日志节拍 | `logview.py:441` 30ms / 4000 行；20/100/200ms 三档 | 20ms 一拍 / 单拍 200 行（`LogView.cpp`、`LogBuffer::kBatchLines=200`） | wave1 已按任务书口径判通过，本轮不重复判 |

## 五、结论与下一步

### 5.1 判定汇总（448 条，FB-123..282、290..577）

| 判定 | 条数 | 说明 |
|---|---|---|
| 通过（含「通过（代码/代码缺单测/架构等价/口径差异/已裁决偏离/验收后修复）」） | 424 | 明细：312 条有单测/截图/日志证据；79 条标「代码，缺单测」+ 5 条标「通过（代码）」，只有源码路径（多为状态文案、错误分支、时序细节）；23 条为 Qt 原生控件的架构等价（见 1.2）；1 条口径差异（FB-467）、1 条已裁决偏离（FB-411）、1 条验收后修复（FB-166）；Gate 4 补实现的 FB-480/502 两条 |
| 部分通过 + 未实测 | 13 | 界面与帧有证据，真机/音频设备/网络那一半没跑（如 FB-389 帧通过、停本机声音未测） |
| 未实测 | 8 | 全部需要真机或音频设备：FB-304、305、306、311、312、435、436、437 |
| 未实现 | 3 | 471、473、570（480、502 已在 Gate 4 补实现并改判） |
| 未通过 | **0** | FB-166 在第 3 轮判未通过，修复后第 5 轮复测通过 |
| 阻断 | **0** | 没有空桩、没有注释掉的功能、没有删/改失败用例来换绿；唯一「新加断言随实现改」的 FB-111 已按未通过记（在第三节） |

被验六个面板的分布（逐页统计，与上面 448 行相加一致）：

| 面板 | 条数 | 通过类 | 部分通过+未实测 | 未实测 | 未实现 | 未通过 |
|---|---|---|---|---|---|---|
| 发送面板 FB-123..138 | 16 | 16 | 0 | 0 | 0 | 0 |
| 命令表 FB-139..170 | 32 | 32 | 0 | 0 | 0 | 0 |
| XMODE FB-171..203 | 33 | 33（含 1 条架构等价 FB-199） | 0 | 0 | 0 | 0 |
| 产测 FB-204..253 | 50 | 50 | 0 | 0 | 0 | 0 |
| 升级 FB-254..282 | 29 | 29 | 0 | 0 | 0 | 0 |
| 音频 FB-290..379 | 90 | 80 | 5 | 5 | 0 | 0 |
| 云端 FB-380..438 | 59 | 52 | 4 | 3 | 0 | 0 |
| 设置/窗口/控件 FB-439..577 | 139 | 132（含 22 条架构等价） | 4 | 0 | 3 | 0 |
| **合计** | **448** | **424** | **13** | **8** | **3** | **0** |

另：wave1 复核里有 1 条未通过（FB-111）与 1 条附带未通过（FB-022），不在 448 条范围内。

### 5.2 阻断项清单

**无**（0 条）。没有一个面板用空实现、`TODO`、注释掉的分支或删用例来换绿：`grep -n "TODO|FIXME|未实现|stub|占位"` 在 `ui/ core/ app/` 下只命中两处正常注释（`app/main.cpp:95` 讲 QSS 模板、`app/MainWindow.cpp:489` 讲占位页跳过 shutdown）；`CMakeLists.txt` 的两个 glob 把 `tests/*.cpp`、`tests/gui/*.cpp` 全量注册，没有跳过或改名屏蔽。

### 5.3 需要裁决/下一步

1. **FB-111（未通过）**：要么按 `logview.py:36-45` 把九色恢复成固定值（换配色时仍按对比度微调文字色），要么由 lead 出一份「高亮槽改用主题色」的裁决记录，并把 t18 改断言的动因写进偏离清单。当前状态是「实现改了、断言跟着改了」，按门禁口径不能算通过。
2. **FB-480 / FB-502（Gate 4 已补实现并补单测）**：`SerialPage` 暴露窄接口（`canShareWithSidebar()`、`isSendPanelVisible()`、`setSendPanelVisible(bool)` 返回是否成功），`MainWindow` 接 1200 阈值 + 展开前让位 + 被拒时放弃展开；`test_shell_share` 5 个用例全绿，原「未实现」判定已作废。
3. **FB-471 / 473（未实现，无调用点）**：建议在偏离清单里定稿「不复刻死代码」，不必补实现。
4. **FB-570（未实现，无触发点）**：现网 3 处提示都不传空串，优先级最低，可并入下一次公共控件修补。
5. **未实测 21 条**（8 条纯未实测 + 13 条半条）：全部需要真机（串口/US673/ESP32）、音频设备或真实云端地址，建议统一并入 Gate 4 真机清单，按页面分组一次性跑：音频页 303-313、343、375-379；云端 389、432、434-437；MCU 页 180/189/191/197 的日志细节；升级页 269/279/281 只影响失败路径。
6. 五轮全绿，但树一直在动（12:31–12:57 之间 9 次提交 + 多轮未提交编辑，其中 FB-166 就是验收中发现、验收中被修好的）。建议 Gate 3 收口时由 lead 冻结一次 `git tag`，我再按冻结点跑一轮全量，把「生效门禁」换成 tag 上的结果；FB-166 的修复目前还在工作区未提交，收口时要确认它确实进了提交。
