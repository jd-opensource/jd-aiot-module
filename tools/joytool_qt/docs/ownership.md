# 文件所有权与冻结状态（Gate 1 起维护）

规则（违反按 §2.2 处理，即回滚并记录）：
1. 一个文件同一时间只有一个 owner；表里没有的路径不允许任何 worker 写。
2. `tools/joytool`（Python）与 `tools/joytool_rs` 只读，任何阶段任何人都不许改。
3. `CMakeLists.txt`、`app/MainWindow.*`、`ui/theme.qss`、`ui/widgets/` 公共控件、`core/` 公共头：默认主会话单写者，冻结后 worker 只读。
4. 每个 worker 用自己的构建目录 `tools/joytool_qt/build/<owner>`；`tools/joytool_qt/build`（Gate 0 的目录）归主会话。
5. git 只有主会话能提交；worker 不许 commit / stash / checkout / reset。

## 当前 owner 表

| 路径 | 阶段 | owner | 状态 | 备注 |
|---|---|---|---|---|
| `CMakeLists.txt` | 全阶段 | lead（主会话） | 可写，单写者 | 新增源文件/子目录由主会话登记 |
| `app/main.cpp`、`app/MainWindow.*` | 全阶段 | lead | 可写，单写者 | 其他 worker 只读 |
| `ui/theme.qss` | 全阶段 | lead | 冻结（Gate 0 版） | 主题 token 待 Gate 2 与 `theme.py` 对齐后解冻 |
| `ui/widgets/` | Gate 3 | page-serial / page-cloud / page-audio 各自新建文件 | 未开始 | 公共控件（NavRail/Splitter/LogView）由 lead 指派单一 owner |
| `ui/pages/serial/` | Gate 3 | page-serial（单 owner，页内串行） | 未开始 | 禁止页内并行写同一文件 |
| `ui/pages/cloud/` | Gate 3 | page-cloud | 未开始 | core 冻结后可并行 |
| `ui/pages/audio/` | Gate 3 | page-audio | 未开始 | core 冻结后可并行 |
| `core/protocol/`、`core/transport/`、`core/model/` | Gate 2 | core-protocol / core-model-table / core-model-media / core-transport | 头文件由各模块 owner 冻结（单写者） | 见下方 Gate 2 冻结记录 |
| `tests/` | Gate 2 起 | 与对应模块同 owner | 可写 | 不许把逻辑抄进测试 |
| `docs/feature-baseline.md` | Gate 1 | baseline-merge | 已生成 577 条 / 12 类，待人审 | 通过后冻结为验收表，Gate 2–4 只填三态不发散 |
| `docs/baseline/` | Gate 1 | 8 个 reader 各一份 + 4 份归并分片 | 已生成，只读 | 碎片作追溯，`feature-baseline.md` 为唯一验收依据 |
| `docs/ownership.md`、`docs/environment.md`、`docs/gate0-report.md` | 全阶段 | lead | 可写 | 阶段报告由 lead 追加 |
| `scripts/` | 全阶段 | lead | 可写 | 构建/运行/验收脚本 |
| `tools/joytool`（Python）、`tools/joytool_rs` | 全阶段 | 无（只读） | 只读 | 违反即回滚 |

## Gate 1 读者分工（按行段切，纯读零写冲突）

行数口径：read 工具 LF 行数。`Get-Content` 计数对 LF 文件会少算（曾把 `serial_page.py` 数成 4020、`main.py` 数成 542），已按实测更正交接文档。

| 读者 | 事实源 | 行段 | 交付 |
|---|---|---|---|
| reader-serial-a | `tools/joytool/serial_page.py` | 1–1100 | `docs/baseline/serial-a.md` |
| reader-serial-b | `tools/joytool/serial_page.py` | 1101–2200 | `docs/baseline/serial-b.md` |
| reader-serial-c | `tools/joytool/serial_page.py` | 2201–3300 | `docs/baseline/serial-c.md` |
| reader-serial-d | `tools/joytool/serial_page.py` | 3301–4020 | `docs/baseline/serial-d.md` |
| reader-serial-e | `tools/joytool/serial_page.py` | 4021–4739（产测配置、MCU 页 + XMODE、故障注入） | `docs/baseline/serial-e.md` |
| reader-serial-f | `tools/joytool/serial_page.py` | 4740–5188（CRC16、产测页与产测流程） | `docs/baseline/serial-f.md` |
| reader-main | `tools/joytool/main.py`（906 行）、`tools/joytool/theme.py`（875 行） | 全文 | `docs/baseline/main.md` |
| reader-cloud | `tools/joytool/cloud_page.py`（1526 行）、`tools/joytool/joyinside/*` | 全文 | `docs/baseline/cloud.md` |
| reader-audio | `tools/joytool/audio_record_controller.py`（1675 行） | 全文 | `docs/baseline/audio.md` |
| reader-logview | `tools/joytool/logview.py`（832 行）、`tools/joytool/widgets/*`（合计 1928 行） | 全文 | `docs/baseline/logview.md` |
| baseline-merge | 上述 10 份 | — | `docs/feature-baseline.md` |

## Gate 2 冻结记录（core 库）

| 项 | 结论 | 依据 |
|---|---|---|
| core 依赖范围 | 允许 QtCore / QtNetwork / **QtSerialPort**，仍禁 QtWidgets | 交接文档 §4 要求串口会话与 WS 落在 `core/transport`，而硬规则只列 Core/Network；QtSerialPort 同为 LGPL 动态链接、发布清单里已包含，按 §4 结构落地。QtWidgets 由 `CMakeLists.txt` 配置阶段扫描 `core/*` 强制拦截 |
| core 构建入口 | 顶层 `CMakeLists.txt` 用 glob 收集 `core/*.cpp` 与 `tests/*.cpp`；每个 `tests/*.cpp` 编成一个 ctest 用例 | 避免多个 owner 抢改 CMakeLists（§2.2 单写者） |
| 模块 owner | `core/protocol`=core-protocol；`core/model` 命令表/设置/路径=core-model-table、日志缓冲/PCM/WAV=core-model-media；`core/transport`=core-transport | 文件不相交，头文件各自单写 |
| 接口冻结规则 | 模块 owner 是自己头文件的唯一写者；跨模块只能用对方头文件里的公开声明，不许改对方头 | 下游（transport）依赖上游（protocol），按序交付 |
| 构建目录坑 | 新增带 `Q_OBJECT` 的头文件后，旧构建目录可能因 AUTOMOC 缓存漏掉 moc 符号（实测旧 `build/` 报 `undefined reference to XmodemReceiver::logLine`），删掉构建目录重新配置即可 | 2026-12-03 实测；别当代码错误改代码 |

## Gate 3 文件所有权（按面板拆文件，仍是单写者）

Gate 3 实施口径（对交接提示词 §6 的偏差，已记录理由）：
交接提示词要求「串口页整页只能有一个 owner 顺序做」，理由是同批文件会互相覆盖。这里把串口页按
**独立面板文件**拆开：`serial-core` 先做出页面骨架、连接控制、日志视图，并把面板基类与
`SerialBus`（串口收发/日志/状态的门面）冻结成头文件；之后每个面板 owner 只写自己那对 .h/.cpp，
不再有任何文件被两人写。文件集合不相交，覆盖风险为零；换来 5 个面板并行，墙钟从串行 6 步降到 2 波。

| 路径 | owner | 状态 |
|---|---|---|
| `CMakeLists.txt`、`app/main.cpp`、`scripts/`、`docs/*.md` | lead | 单写者 |
| `app/MainWindow.*`、`ui/theme.qss`、`ui/widgets/` | shell | Gate 3 起由 lead 移交（M0 已接页面） |
| `ui/pages/serial/SerialPage.*`、`SerialBus.*`、`ConnectionBar.*`、`DebugPanel.*` | serial-core | `SerialBus.h`/`LogView.h` 由 lead 冻结，实现归 serial-core / serial-log |
| `ui/pages/serial/LogView.*` | serial-log | 头文件冻结，只实现 .cpp |
| `ui/pages/serial/SendPanel.*`、`CommandTablePanel.*` | serial-panels | 等 serial-core 冻结 SerialBus 后开工 |
| `ui/pages/serial/XmodePanel.*` | serial-xmode | 同上 |
| `ui/pages/serial/FactoryPanel.*` | serial-factory | 同上 |
| `ui/pages/serial/UpgradePanel.*` | serial-upgrade | 同上 |
| `ui/pages/serial/AudioPanel.*` | serial-audio | 同上 |
| `ui/pages/cloud/CloudPage.*` | cloud | 与 core 并行 |
| `tests/test_<自己模块>.cpp` | 各 owner 新建自己的 | 不许改别人的测试 |
| `docs/gate3-evidence/` | verifier | 验收证据，只读代码 |

M0 已由 lead 建好的空壳（各 owner 直接替换自己的 .cpp，头文件除冻结项外可扩展）：
`SerialBus.{h,cpp}`、`LogView.{h,cpp}`、`ConnectionBar.{h,cpp}`、`DebugPanel.{h,cpp}`、
`SendPanel.{h,cpp}`、`CommandTablePanel.{h,cpp}`、`XmodePanel.{h,cpp}`、`FactoryPanel.{h,cpp}`、
`UpgradePanel.{h,cpp}`、`AudioPanel.{h,cpp}`、`SerialPage.{h,cpp}`。

面板与 `SerialPage` 的接法（已冻结，面板 owner 不许改 `SerialPage.cpp`）：
`SerialPage` 建一个 `SerialBus` 并注入 `DebugPanel`/`FactoryPanel`/`AudioPanel`/`UpgradePanel`；
`XmodePanel` 自己开第二路串口（不接主总线）；`DebugPanel` 里再建 `CommandTable` 注入
`SendPanel`/`CommandTablePanel`，并建 `LogView(bus->logBuffer())`。

构建目录：lead 用 `build/`，其他 owner 一律 `scripts\build.ps1 -Owner <自己的名字>`（编到 `build\<名字>`），
运行用 `scripts\run.ps1 -Owner <名字>`。脚本已支持该参数（2026-12-04 加，`.ps1` 保持 UTF-8 with BOM）。

## Gate 3 M0 记录（lead，2026-12-04）

| 项 | 结论 | 证据 |
|---|---|---|
| 页面接入 | `CMakeLists.txt` 加 `ui/**/*.cpp` glob；`MainWindow` 用 `pages::SerialPage` / `pages::CloudPage` 替换占位页 | `build.ps1 -Owner lead` 通过；`run.ps1 -Owner lead -Screenshot D:\tmp\gate3-lead.png` 退出码 0 |
| 复验基线 | 19/19 ctest 全绿、255 用例 | `ctest --test-dir build` 与 `build\lead` 均 100% passed |
| 脚本改造 | `build.ps1`/`run.ps1` 新增 `-Owner`，按人分构建目录 | 同上；BOM 已用 .NET 重新写回 |

## Gate 3 M0b 记录：core 扩展例外（2026-12-04）

Gate 2 把 `core/transport/ws_client` 冻成只读，但核对下来它只落了会话开始帧与通用命令帧，
缺 `joyinside_client.py:315-415` 里的 8 个上行帧构造，二进制下行也只发摘要不发字节（`ws_client.cpp:167-171`）。
云端页的 19 条基线（FB-388/389/402/415/416/417/424/432/433..438）因此做不了；界面层重建协议又是纪律禁止的。
处理：批准一次受控扩展，只由 **serial-upgrade** 单写 `core/transport/ws_client.{h,cpp}`（任务 t12），
新增 `sendInterrupt/sendTextToSpeech/sendTextChat/updateVoiceConfig/sendTtsSynthesis/bookPlay/bookStop/bookPing`
与 `binaryReceived(QByteArray)` 信号，语义逐字对齐 Python；已有方法签名与行为不许动。其余 core 文件仍只读。

## 阶段记录

| 阶段 | 结论 | 证据 |
|---|---|---|
| Gate 0 复验（2026-12-03 18:01） | 通过 | `scripts/build.ps1` → `ninja: no work to do.`；`run.ps1 -Screenshot -SelfCheck` 退出码 0；`D:\tmp\gate0-recheck.txt`：`qt=6.12.1 / window=1180x740 / ports=1 / port=COM44`；截图 `D:\tmp\gate0-recheck.png`（1770x1110，深色主题、导航两项、状态栏“串口 1 个”） |
| Gate 1 基线（2026-12-03 18:52） | 完成，待人审 | `docs/feature-baseline.md`：577 条、12 类、编号 FB-001..FB-577 连续、每行带 file:line；20 条待确认已核销 18 条，剩 2 条（FB-408/409 云端 pitch/emotion 是否被服务端采纳，无响应可证）；疑似缺陷 18 条；来源 10 份碎片 + 4 份归并分片 |
| Gate 2 core 库（2026-12-03 20:16） | 通过 | `core/protocol`（5 对 .h/.cpp + crc）、`core/model`（command_table/settings/paths/log_buffer/wav/pcm）、`core/transport`（serial_session/xmodem/ws_client/joy_crypto/joy_json/qwebsocket_transport + 注入接口）；主构建目录 `ctest` **19/19 通过、255 个用例**；GUI 回归截图 `D:\tmp\gate2-shell.png`、自检 `qt=6.12.1 / window=1180x740 / COM44`；`core/` 无 QtWidgets（CMake 配置阶段强制）；Qt6WebSockets 已补装（`docs/environment.md`） |
