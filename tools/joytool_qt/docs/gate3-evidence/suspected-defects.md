# Gate 3 疑似缺陷复刻核对（t30）

> 结论：`docs/feature-baseline.md` 末尾「疑似缺陷清单」18 条逐条核对完毕——**A 已复刻 12 条 / B 未完全复刻 5 条 / C 无对应场景 1 条**。
> B 类 5 条是「后续要修的候选」，清单与差异见 §3；最需要人裁决的 3 条见 §4。
> 本轮只读代码：除本文件外未改任何文件（`git status` 里本目录只多出这一条）。

判定口径（沿用 gate3 交接 §11「按原行为复刻、只标注不修」）：

| 判定 | 含义 |
| --- | --- |
| **A 已复刻** | Qt 侧能指出与 Python 缺陷等价的代码位置（含文案/分支/常量），缺陷会照样出现 |
| **B 未完全复刻** | Qt 侧行为与 Python 缺陷不同（修好了、或换了一种错法），逐条写明差在哪、影响哪条基线 |
| **C 无对应场景** | Qt 侧根本没有触发该缺陷的机制（如无异常路径、无对应控件模型），说明原因 |

---

## 1. 逐条核对

| 编号 | Python 出处 | Qt 位置 | 判定 | 单测/说明 |
| --- | --- | --- | --- | --- |
| FB-040 | audio_record_controller.py:1640-1652 | `AudioRecordPcm.cpp:527-541`（掉线：closeSocket + stopHttp + 报离线）；`AudioRecordController.cpp:723`（临时 WAV 只在 shutdown 清） | **B** | 半复刻：HTTP 播放服务**会**停（Python 不停），临时转换文件仍残留（同 Python） |
| FB-042 | cloud_page.py:1058;1066;1090-1093;1223-1225 | `CloudPage.cpp:336`（已连接/连接中直接返回）、`348-350`、`370-375` `finishConnecting()`、`CloudPageEvents.cpp:56` | **B** | 已修：成功与断开路径都复位 `m_connecting`，不会卡成「断开后再点连接无反应」；test_cloud_page 有连接用例，未对「二次连接」专项断言 |
| FB-082 | logview.py:485-487;497;524-527 | `core/model/log_buffer.cpp:650-660`（增量跳过 MON）＋`686-701`（全量重扫计入 MON） | **A** | 注释 `log_buffer.cpp:647-648` 明写「FB-082 已标注」。test_log_view::searchShowsMatchCountAndSteps 覆盖命中计数，MON 两路径差异本身无断言 |
| FB-134 | serial_page.py:3940 | `SendPanel.cpp:297-306`（先判运行中就停止）、`109-122`（产测挡在起循环） | **B** | 已修：循环运行中点同一按钮会正常停止；产测挡板只在起循环。test_serial_page_wiring:233 覆盖「产测时无法启动」，无「运行中能否停」断言 |
| FB-175 | serial_page.py:4180-4182;4466-4475;4517-4518 | `XmodePanelFaults.cpp:76-82`（只置 `pidReboot=true`，无恢复分支、按钮文字不变） | **A** | test_xmode_panel::faultPidRebootSendsPidFramesAndDropsData 覆盖置位与丢包；「单向不可恢复」未单独断言 |
| FB-204 | serial_page.py:4028-4029 | `FactoryPanel.cpp:164-175` `loadConfig()`（缺文件/坏文件都静默空值） | **A** | 注释 `FactoryPanel.cpp:168` 引 serial_page.py:4028-4029。test_factory_panel 用自定义配置路径，坏文件静默无专项断言 |
| FB-227 | serial_page.py:5084-5089;5177;5184 | `FactoryPanelSequencer.cpp:481`（统一写「=== 产测结束: X (wifi=.. loop=..) ===」） | **A** | test_factory_panel_flow::cancelRequestsStop:324-328 断言取消后徽章 FAIL、日志 `(wifi=False loop=False)` |
| FB-299 | serial_page.py:1032;1081 | `AudioPanel.cpp:480-484`（±100 越界弹窗，文案「两路偏移都必须在 ±%1 之间」）；滑条范围见 `AudioPanelCards.cpp:210`（-100~100，步进 0.1，正好覆盖 ±10.0） | **A** | 分支同样只能靠代码改值才到；无单测（`grep 灵敏度偏移` 在 tests 无命中）→ 代码在、无单测 |
| FB-361 | audio_record_controller.py:1261-1268;221-226 | `core/model/pcm.cpp:295-300` `PcmStats::isComplete()`；`pcm.h:55-56` 队列丢弃/WS 错误默认 0 | **A** | 六条件与 Python 一致，设备未上报时默认 0 仍判完整。test_audio_panel::statsEventUpdatesMetricsAndCompleteness 覆盖统计驱动完整性；「未上报→仍判完整」未专项断言 |
| FB-364 | audio_record_controller.py:815-827 | `AudioRecordController.cpp:326-344`（completed/stopped/error → stopHttp + 转发 state，无 `play(false)`） | **A** | 代码在、无单测（tests 无 completed/stopped 释放 HTTP 的断言） |
| FB-367 | audio_record_controller.py:1319-1322;1081 | `AudioRecordController.cpp:38-62`（单声道/未压缩/16bit/采样率四条文案齐）；录制侧固定双声道见 `pcm.h:62` | **A** | 自录文件同样会被拒。代码在、无单测（`grep 播放仅支持` 在 tests 无命中） |
| FB-374 | audio_record_controller.py:1501-1505 | `AudioRecordController.cpp:637-659`（失败只 reportError + stopHttp，不发 `play(false)`） | **A** | 代码在、无单测 |
| FB-395 | cloud_page.py:1220-1222 | `CloudPageEvents.cpp:81-93`（非法 botId 只写异常行，随后无条件打印「获取 botId 成功」） | **A** | 注释 `CloudPageEvents.cpp:92` 明写「FB-395 原样复刻」。test_cloud_page:402 断言「botId 异常…不保存」；非法时同时打印成功行未断言 |
| FB-411 | cloud_page.py:838-840; joyinside_client.py:356-358 | `CloudPageSynth.cpp:311-316`（空值回退 5 / 1.0）、`174`（`toDouble()` 无校验） | **B** | 无异常路径：非数字静默变 0.0 并下发（Python 抛 ValueError 中断本次合成）。test_cloud_page::synthParamFallbacks 覆盖空值回退，非数字未断言 |
| FB-440 | serial_page.py:194 | `core/model/paths.cpp:70-82`（未命中回落 `startDir` 上两级、不提示） | **A** | test_paths_rules::defaultProjectRootFallsBackTwoLevels |
| FB-467 | theme.py:627-635 | `ui/widgets/theme.cpp:365-368`（`qBound(1, slot, 9)` 夹取） | **B** | 刻意不复刻，`theme.h:75-76` 注释写明「Python 版越界行为不复制」。test_theme.cpp:187 断言 `highlightColor(0)==highlightColor(1)`（夹取），Python slot=0 取第 9 色、slot>9 抛 IndexError |
| FB-543 | controls.py:865;907 | `ui/widgets/controls.cpp:626-645`（只画 3px 竖条与文字，无底部细线） | **A** | test_main_window::separatorAndSectionTitle:320-323 只断言文本与尺寸，未做像素级「无底线」断言 |
| FB-570 | tooltip.py:30 | 全仓 `setToolTip` 仅 3 处静态文案：`DebugPanel.cpp:178`、`LogView.cpp:347`、`SerialPage.cpp:195`；无「空文案回退控件文字」助手 | **C** | Qt 用 QWidget 静态提示，没有 Tk 的「控件无 text 选项」概念，TclError 路径不存在；FB-570 的兜底能力本身在 Qt 侧也未实现（页面都直接给文案，从未以空文案调用） |

---

## 2. A 类（12 条）复核要点

- 全部能在 Qt 侧指出与 Python 缺陷等价的代码，且 4 条在源码注释里直接写了「FB-0xx 已标注 / 原样复刻」（FB-082、FB-204、FB-395，另 FB-361 在 `pcm.h:64` 标了「完整性判定（FB-361）」）。
- 有单测覆盖的 6 条：FB-082（间接）、FB-175、FB-204（间接）、FB-227、FB-361（间接）、FB-440 → 精确到用例名见上表；其余 6 条（FB-299、FB-364、FB-367、FB-374、FB-543、以及 FB-395 的「同时打印成功行」）属**代码在、无单测**。

## 3. B 类清单（5 条，后续要修的候选）

| 编号 | 差在哪 | 影响基线 | 建议（供裁决，不是本任务执行项） |
| --- | --- | --- | --- |
| FB-040 | Qt 掉线时会 `stopHttp()`（`AudioRecordPcm.cpp:531`）停掉播放 HTTP，但**不删临时转换 WAV**（只在 shutdown/析构 `AudioRecordController.cpp:723`、`90` 删） | FB-040 | 若按「原样复刻」应把 stopHttp 也去掉；若按「修好的方向」应补 `cleanupConvertedWav()`。二者选一，别停在半修 |
| FB-042 | 成功与断开路径都复位 `m_connecting`（`CloudPage.cpp:373`、`CloudPageEvents.cpp:56`），Python 只在失败路径复位 | FB-042 | 这是**已修**的疑似缺陷；需要确认「已修」是否被 gate3 §11 接受为偏离（建议接受） |
| FB-134 | `SendPanel::toggleLoop` 先判运行中就停止（`SendPanel.cpp:299-304`），产测挡板只在起循环；另有独立「停止循环」按钮（FB-133，`SerialPage.cpp:154`） | FB-134 | 场景已变（一按钮拆成起/停两处），建议按「已修 + 结构变化」记录，不做回退 |
| FB-411 | 音量/语速非数字时 `toDouble()` 得 0.0，无校验无提示，直接下发（`CloudPageSynth.cpp:174、311-316`） | FB-411 | 建议修：非数字时按源码语义「中断本次合成并提示」，而不是静默发 0 |
| FB-467 | `highlightColor` 把 slot 夹到 1..9（`theme.cpp:367`），Python slot=0 取第 9 色、>9 抛异常 | FB-467 | 已文档化的刻意偏离，建议保留 |

## 4. 最需要人裁决的 3 条

1. **FB-040**：现在是「HTTP 停了、临时文件没删」的半修状态——要么按原样复刻（连 HTTP 也别停），要么补齐删临时文件。两条路都合理，必须选一条，否则证据说「已复刻」不成立。
2. **FB-411**：非数字音量/语速会被静默当成 0 下发（等于把用户填错的音量清零并请求合成），这条最可能造成用户可见的怪结果，建议直接从「复刻」改成「修」。
3. **FB-042**：Qt 已经把 `_connecting` 卡死修掉了（`CloudPage.cpp:370-375`）。这与 gate3 §11「全部按原行为复刻」冲突，需要确认是否记为「已修复的偏离」——这条影响的是判定口径，不是功能。

## 5. 限制与未验证

1. 全部结论来自静态代码核对，**没有跑 Python 一代实物**；Python 行为以基线表「现象」列 + 出处行号为据。
2. 行号快照：2026-12-04 12:0x，`CloudPage*.cpp`、`AudioPanel*.cpp` 正在被并行拆分，行号可能漂移；重定位请按上表的「文案/函数名」锚点串 `grep -n`。
3. 「代码在、无单测」的 6 条，本轮没有补测试（任务只读 + 只写本文件），需要时另派用例任务。
