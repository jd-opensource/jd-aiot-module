# JOYTOOL Qt6 重写 · Gate 3 交接提示词（新窗口直接粘）

> 一句话：读 `tools/qt_rewrite_prompt.md`（功能契约）+ 本文件（现在到哪一步、下一步怎么干），然后从 **Gate 3 串口页第一步**开始，按「实现 → 编译 → 启动 → 截图 → 对基线打勾」闭环推进。
> 本文件不重复功能要求；功能唯一依据是 `tools/joytool_qt/docs/feature-baseline.md`（577 条）。

---

## 0. 必读（只读这几个，别整份翻代码）

| 文件 | 看什么 |
|---|---|
| `tools/joytool_qt/docs/feature-baseline.md` | 577 条 / 12 类的最终验收表，编号 FB-001..FB-577，每行带 Python `file:line` |
| `tools/joytool_qt/docs/ownership.md` | 文件所有权、Gate 0/1/2 记录、构建坑 |
| `tools/joytool_qt/docs/environment.md` | 工具链、两处偏离、已装包 |
| `tools/joytool_qt/docs/core/{protocol,model-table,model-media,transport}.md` | core 四块的公开接口与「按源码保留的行为」 |
| `tools/joytool_qt/docs/gate0-report.md` | 工具链证据（历史） |
| 本文 §4 | 已定死的技术决定，不许回退 |

---

## 1. 现在到哪一步了（别从零猜）

| 阶段 | 状态 | 提交 / 证据 |
|---|---|---|
| Gate 0 工具链 + 空窗口 | 通过 | `90cade2d`；`run.ps1` 自检 `qt=6.12.1 / window=1180x740 / ports=1 / COM44` |
| Gate 1 功能基线 | 完成，577 条 / 12 类 | `9aa97ee7`、`d108a1e4`；`docs/feature-baseline.md` |
| Gate 2 core 库 | 通过 | `0a635e68`；`ctest` **19/19、255 个用例**；GUI 回归截图 `D:\tmp\gate2-shell.png` |
| **Gate 3 按页实现** | **未开始（现在就干这个）** | 目前 `app/MainWindow` 只有两页占位符 |
| Gate 4 回归打包 | 未开始 | — |

三代关系：`tools/joytool`（Python+tkinter，**只读事实源**）→ `tools/joytool_rs`（Rust，未完成，**不动、不作标准**）→ `tools/joytool_qt`（本次目标）。

---

## 2. 已有资产（直接复用，别重复造）

**core 已完工（只读使用，不许再改接口）**
- `core/protocol/`：CIAS 帧（`buildCiasFrame`/`CiasStreamSplitter`/`hasValidCiasChecksum`）、AT 切帧（`buildAtFrame`/`parseAtFrame`/`findAtFrame`/`parseLevel`/`requestAidOf`/`AtStreamSplitter`）、`fmt_at_payload` 等价解析（`FmtKind`/`formatPayload`）、`crc16Xmodem`/`Crc16Xmodem`、回包匹配（`buildResponseSpec`）。
- `core/model/`：`CommandTable`（load/save/seed/importIni/buildRspSpec/增删改）、`paths`（appDir/resourcePath/projectRootCandidates/defaultProjectRoot/projectRootFromInput）、`settings`（产测配置/云端凭据/default*）、`LogBuffer`（定容淘汰、等级过滤、搜索、暂停、自动跟随、丢弃统计、批量取 ≤200 行）+ `parseLogLevel/levelLetter/levelLabel/levelColor`、`WavWriter/WavReader/WavInfo`、`pcm`（立体声拆分/混音/线性重采样/音量曲线/丢帧统计）。
- `core/transport/`：`BytePort`（注入端口）、`SerialSession`（三态、DTR/RTS 复位两条时序、1.0 秒重连、读回调只切帧）、`XmodemReceiver`（收发状态机、六类故障注入）、`JoyCloudClient`（fetchToken/connectWss/sessionBegin/sendCommand、心跳 15/10）、`HttpTransport`/`WsTransport` 注入接口 + `QNetworkHttpTransport`/`QWebSocketTransport`、`joy_crypto`（`joyinsideSign`/`md5Hex`/`jwtHs256`）。

**测试**：`tests/` 下 19 个 Qt Test 可执行、255 个用例，由 `CMakeLists.txt` 自动登记进 ctest。名字见 `ctest -N`（`test_protocol_*`、`test_log_buffer_*`、`test_serial_session`、`test_xmodem_engine`、`test_ws_client` 等）。**这 19 个是回归基线，任何一步都不许弄红。**

**UI 层现状**：`app/main.cpp`（主题装载、`--screenshot`/`--self-check` 自动验收）、`app/MainWindow.*`（左导航 + 页面栈 + 状态栏，两页占位）、`ui/theme.qss`（深色主题 token）。`ui/pages/`、`ui/widgets/` 目录还不存在，由 Gate 3 建。

---

## 3. 环境与命令（照抄）

工具链：MSYS2 **ucrt64** — Qt 6.12.1、GCC 16.2.0、CMake 4.5.1、Ninja 1.13.2、ccache 4.14.3。
已装包（pacman，全部在 `C:\msys64` 内，**没改系统/用户 PATH**）：`qt6-base`、`qt6-serialport`、`qt6-websockets`、`cmake`、`ninja`、`ccache`。

```
# 构建（Release + ccache，写 tools/joytool_qt/build）
& D:\Work\joyinside-esp32s3-tk\tools\joytool_qt\scripts\build.ps1

# 跑起来 + 自动截图 + 自检（验收用；D:\tmp 不存在会截图失败，先建）
& D:\Work\joyinside-esp32s3-tk\tools\joytool_qt\scripts\run.ps1 -Screenshot D:\tmp\x.png -SelfCheck D:\tmp\x.txt

# 测试（19 个，必须全绿）
$env:PATH="C:\msys64\ucrt64\bin;$env:PATH"
ctest --test-dir D:\Work\joyinside-esp32s3-tk\tools\joytool_qt\build --output-on-failure
```

硬约束：
- 构建目录固定 `tools/joytool_qt/build`（**不是**仓库根 `build/`，那是 ESP-IDF 的）。**每个并行智能体用自己的 `build/<agent>`**，两个进程同时编同一目录必出随机错误。
- 不许改系统/用户 PATH；不许动 `C:\Espressif`；`idf.py build` 必须仍然 `Project build complete.`。
- 本机 150% 缩放：窗口逻辑尺寸 1180x740，截图像素 1770x1110，验收看逻辑尺寸。

---

## 4. 已定死的技术决定（不许擅自回退）

1. **Qt 用 6.12.1，不是 6.8 LTS**：MSYS2 滚动仓库只有最新版；换 6.8 要另装一套 Qt+MinGW13，需人拍板。
2. **ucrt64 环境**：mingw64 仓库没有 `qt6-serialport`/`qt6-websockets`；编译器和 Qt 必须同环境。
3. **core 允许 QtCore/QtNetwork/QtSerialPort/QtWebSockets，禁 QtWidgets**：`CMakeLists.txt` 在配置阶段扫 `core/*`，出现 `QtWidgets` 直接 FATAL_ERROR。
4. **云端 WSS 用官方 `Qt6WebSockets`**（DLL 259888 字节，LGPL 动态）：交接文档 §1.5 的模块清单没列它，这是已记录偏差（`docs/environment.md`），别再手写 RFC6455。
5. **构建用 glob**：`core/*.cpp`、`tests/*.cpp` 自动收集。**加新文件不用改 CMakeLists**，但改完要重跑一次配置；页面源文件同理（见 §7）。
6. **旧实现行为即基线**：18 条疑似缺陷按原行为复刻（清单在基线表末尾），**不许顺手修**；修不修由人定。
7. **`tools/joytool` 与 `tools/joytool_rs` 一个字都不许改。**
8. **UI 可以重做**：布局/控件随意，但功能点、默认值、操作路径、文案语义不能丢；深色主题 + QSS 统一即可，快比好看重要。

---

## 5. 你的目标：Gate 3（按页闭环）

**顺序（不许打乱，串口页内部串行）**：
1. 串口页第 1 步：页面骨架 + **连接控制** + **日志视图**
2. 第 2 步：发送面板
3. 第 3 步：命令表
4. 第 4 步：XMODE（含六类故障注入）
5. 第 5 步：产测（`serial_page.py:4019-5188`，含配置读写、MCU 页不在产测里别混）
6. 第 6 步：升级/OTA（LOTA 桥接 + CIAS 分片 + 进度/取消）
7. 云端 JOYINSIDE 页（依赖 core 已就绪，可与串口页并行）
8. 音频页（录音/播放/PCM/WAV/音量增益曲线）

**每一步的完成定义（缺一不算完）**：
- 实现 → `build.ps1` 通过 → `run.ps1 -Screenshot` 截图 → **对照基线表逐条打勾**（写“通过 / 未通过 / 未实现 + 原因”，每条附证据：测试名、截图路径、日志片段或真机步骤）。
- 新增逻辑要有单测（走 `ctest`）；UI 交互至少有人工验证步骤记录。
- 提交一次 git（只有主会话能提交），提交信息 `feat(joytool-qt): 中文说明`。
- 同一步的实现者与验收者不能是同一个智能体；主会话自己写的代码由别的智能体或人来看。

**Gate 3 完成后进 Gate 4**：基线 577 条逐行填三态 + 证据；`windeployqt` 出目录；在另起的干净目录（无 Qt 开发环境变量）双击验证能跑。

---

## 6. 并发与文件所有权（违反必出事故）

- **串口页整页只能有一个 owner 顺序做**（4020+ 行功能，页内并行写同一批文件必然互相覆盖）。
- **单写者**：`CMakeLists.txt`、`app/main.cpp`、`app/MainWindow.*`、`ui/theme.qss`、`ui/widgets/` 公共控件 —— 只有主会话或主会话指派的唯一 owner 能写；其他 worker 只读。
- **每个 worker 独占文件清单**（写进 `ownership.md`），清单外一律不写；**每个 worker 用自己的 `build/<agent>`**。
- **只有主会话 commit**；worker 不许 `commit/stash/checkout/reset`。
- 主会话只做四件事：拆任务写 brief、维护 `ownership.md` 与基线打勾、跑门禁（构建/启动/截图/ctest/diff）、拍板接口。**不许亲手写业务代码**（上限是单次 ≤50 行胶水：CMake 一行、脚本、`.gitignore`）。
- 并发上限 6–8；每轮只收 1–2 个交付，收完立刻派下一批。

**子任务 brief 必须自包含**（子智能体看不到主会话上下文），字段：
```
【任务】【事实源 file:line】【只改】【禁改】【前置接口】【验收：构建命令/运行命令/证据路径/基线编号】【交付】【失败处理】
```

---

## 7. 线程与 UI 硬规则（交接文档 §5，已定）

- 串口 `QSerialPort` 放独立线程（`moveToThread`），`readyRead` 里只做有界读取与切帧（`AtStreamSplitter`/`CiasStreamSplitter`），不做 UI、不做重计算，跨线程只发信号。
- 日志批量推 UI：16–33ms 一帧、每帧 ≤200 行；高频丢弃可显示日志，但**丢弃计数必须显示**（对齐 Rust 版 `events.rs` 的 dropped 语义）。
- 日志视图用 `QPlainTextEdit::setMaximumBlockCount`；表格用 `QAbstractTableModel` + `QTableView`。**禁止「全量保存再重绘」**。
- 下行命令只从主线程发起；worker 不改 UI 状态。
- 关窗：先停 worker、关串口、flush 日志文件，再退出（顺序错会残留线程/占端口）。

---

## 8. 已知坑（都实测过）

1. **增量构建报 `undefined reference to Xxx::signal`**：新增带 `Q_OBJECT` 的头文件后旧构建目录的 AUTOMOC 缓存会漏 moc 符号 → **删掉该构建目录重新配置**，别改代码。
2. `D:\tmp` 不存在时 `run.ps1 -Screenshot` 退出码 2（截图保存失败），不是程序 bug。
3. `.ps1` 必须 UTF-8 **with BOM**（PowerShell 5.1 按 ANSI 解析会把中文注释解析坏）。
4. `Get-Content`/`Measure-Object -Line` 数行对 LF 文件会少算 → 行号只认 `read` 工具的 LF 计数（曾把 `serial_page.py` 数成 4020，实际 5188）。
5. 表格单元格里的原文竖线写 `&#124;`，否则 Markdown 破列；文档校验用脚本断言列数与编号连续性。
6. `COM10` 及以上端口打不开先怀疑 `\\.\COM10` 形式（未实测，遇到再说）。
7. 无 GPU/远程桌面：不引 OpenGL 依赖，走 Qt Widgets CPU 渲染。
8. 中文源码统一 UTF-8；换行跟随同目录既有文件（仓库 `core.autocrlf=true`）。
9. 源码量口径：`serial_page.py` 5188 行 / `main.py` 906 / `theme.py` 875 / `cloud_page.py` 1526 / `audio_record_controller.py` 1675 / `logview.py` 832 / `widgets` 合计 1928。

---

## 9. 禁止

- 禁止改 Python 版与 `joytool_rs`；禁止"先写 5000 行再编译"；禁止为跑起来注释功能或写空桩假通过。
- 禁止用 Qt Charts / WebEngine / VirtualKeyboard；禁止加 Node/Electron/WebView 运行时。
- 禁止把令牌、密钥、密码写进源码或明文配置（只走环境变量/用户输入）。
- 禁止自己给自己打通过；禁止修改基线表的验收标准来迁就实现；发现基线错（含 file:line 对不上、功能描述与源码不符）→ **停手报告，由主会话改基线并留证据**。
- 禁止把 Python 源码整段粘回主会话上下文（只收五列表格行、错误首条、证据路径）。

---

## 10. 汇报格式（每个闭环一次）

一行结论（完成了什么、卡在哪）+ 改动文件 + 证据（构建结果/测试名/截图路径/真机步骤）+ 基线勾掉哪几条（编号）+ 下一步一条。
每阶段额外给三个数：**并行任务数、墙钟用时、基线勾掉条数**。未实测必须写"未实测"。

---

## 11. 需要人拍板（先按默认做，别自己改）

| 事项 | 默认做法 |
|---|---|
| Qt 6.12.1 保持还是换 6.8 LTS | 保持 6.12.1 |
| 18 条疑似缺陷修不修 | 全部按原行为复刻，只标注 |
| 日志每批行数：core 现为 200，源码是 2000（`serial_page.py:49`）/4000（`logview.py:30`） | 先按 200 + 丢弃计数，Gate 4 实测再定 |
| JSON 键顺序：Qt 按 key 排序，Python 按插入序 | 字段名/缩进/编码对齐，键序差异写进文档 |
| 2 条待确认（FB-408/409：云端 pitch/emotion 是否被服务端采纳） | 保留 `（待确认）`，不发散 |

---

## 12. 开局动作（前 30 分钟照做）

1. 读 §0 的六个文件（基线表只看目录、覆盖自查、待确认/疑似缺陷清单即可，577 行不用通读）。
2. 复验基线：`build.ps1` → `ctest`（应 19/19、255 用例全绿）→ `run.ps1 -Screenshot` 截图能起。
3. 在 `ownership.md` 里登记 Gate 3 的文件所有权：`ui/pages/serial/`、`ui/widgets/`、`ui/pages/cloud/`、`ui/pages/audio/` 各一个 owner；页面源码的 CMake 接入方式（在 `CMakeLists.txt` 加 `ui/pages/**/*.cpp` 的 glob 或显式列表，由主会话一次改完）。
4. 派 Gate 3 第一步（串口页骨架 + 连接控制 + 日志视图），brief 按 §6 模板；同时可派云端页的只读调研（不写码），为第 7 步铺路。
5. 第一步交付后跑门禁、截图、打勾、提交，再派第二步。
