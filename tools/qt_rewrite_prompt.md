# JOYTOOL Qt6 重写 · 交接提示词（新窗口直接粘贴）

## 0. 任务
把 `D:\Work\joyinside-esp32s3-tk\tools\joytool`（Python + tkinter 第一代）用 **Qt 6 Widgets（C++17）** 重写成一个新的 Windows 桌面程序，工程目录 `D:\Work\joyinside-esp32s3-tk\tools\joytool_qt`。

唯一底线：**功能一个不能少、行为不能出错**。UI 可重新设计，但不许借"重新设计"丢功能、改语义、降低操作路径。UI 风格只要求：统一深色主题 + QSS，不追求炫技，快比好看重要。

## 1. 不可违反的约束
1. `tools/joytool` 是**只读事实源**，一个字都不许改（唯一例外：`tools/joytool/build_exe.bat` 已改成 Rust 打包入口，与你无关，别碰）。
2. `tools/joytool_rs`（Rust + nwg 第二代）**不要动**，它不是你的参照标准，只在你需要交叉验证某个协议细节时当第二证据。
3. 目标平台：Windows 11 x64，单进程单窗口；多开 = 用户启动多个实例。**不许**做单进程多窗口、共享后台、守护进程之类的设计。
4. 不使用 Qt Charts、Qt WebEngine、Qt Virtual Keyboard（GPLv3/商业授权），曲线、图表用 QPainter 自绘。
5. 发布用 LGPLv3 动态链接 + `windeployqt`，只带 Core/Gui/Widgets/Network/SerialPort，目标 30–40MB 目录。
6. 不许把令牌、密钥、密码写进源码或明文配置。
7. 不许"先量产 5000 行再编译"。按页交付，一页一闭环。

## 2. 事实源清点（2026-12-03 用 read 工具 LF 行数复核）
| 文件 | 行数 | 内容 |
|---|---|---|
| `main.py` | 906 | 主窗口、导航（`NAV_ITEMS` 只有 serial/cloud 两项，见 `main.py:58`）、主题切换、页面懒加载、状态栏 |
| `serial_page.py` | 5188 | **核心**：串口连接、日志视图、发送面板、命令表、XMODE、产测、升级/OTA 全在里面，197 个缩进方法（含嵌套共 208 个 `def`）、68 处 `command=`/`bind(`/`tk.Menu(` |
| `cloud_page.py` | 1526 | JOYINSIDE 云端页：TTS 播放、WS 会话、消息流 |
| `audio_record_controller.py` | 1675 | 录音/播放控制器 |
| `logview.py` | 832 | 日志视图：分级着色、暂停、搜索、过滤、自动滚动 |
| `theme.py` | 875 | 10 套配色、状态色、日志色、控件绘制 |
| `widgets/`（controls 957、roundrect 324、scroll_frame 153、scrollbar 161、splitter 272、tooltip 59 等） | 1928 | 手搓控件：按钮、圆角、滚动条、分栏、tooltip |
| `tools_uitest/shot.py` 778、`smoke.py` 456 | 1234 | 截图与冒烟测试脚本，可借鉴为验收手段 |

行数口径：read 工具的 LF 行数，含空行。`Get-Content | Measure-Object -Line` 对 LF 换行文件会少算（例如把 `serial_page.py` 数成 4020、`main.py` 数成 542），不能作为行号或行数依据。

**只读纪律**：先读代码再动手，任何功能点都必须能指回 Python 的 `文件:行号`；凭印象补功能一律视为错误。

## 3. 第一步必须是"功能基线清单"（Gate 1，未过不许写 UI）

产出 `tools/joytool_qt/docs/feature-baseline.md`，一行一个功能点，五列：
`编号 | 功能点 | Python 出处 file:line | 操作路径/输入 | 验收方式`

抽取方法（必须机械执行，不许凭记忆）：
1. `Select-String serial_page.py -Pattern '^\s+def '` 拿全部方法名，逐个判断它是不是一个用户可见功能，是则登记。
2. `Select-String serial_page.py -Pattern 'command=|\.bind\(|tk\.Menu\('` 拿 68 处交互点，逐个对齐到功能点。
3. 同样的方法抽 `main.py`、`cloud_page.py`、`logview.py`、`audio_record_controller.py`、`widgets/controls.py`。
4. 按下面的类别自查覆盖，缺一类就是漏：

- 连接控制：端口枚举/刷新、波特率与参数、连接、断开、复位（DTR/RTS 时序）、连接状态显示
- 日志视图：暂停/继续、清屏、自动滚动、搜索（防抖 + 命中计数 + 跳转）、等级过滤（字母 + tooltip + 颜色）、打开日志文件（多选）、复制日志路径、空状态提示、状态栏字段（行数/丢弃数/端口）
- 发送面板：显隐、自由发送、HEX/文本模式、CRLF、循环发送（逐条 delay_ms、无勾选自动停、标签栏"停止循环"按钮）、发送历史/快捷命令
- 命令表：循环/HEX/数据/备注/延时五列、单元格点击翻转、编辑区写回、增删、保存、ini 导入、fmt 解析、回包名匹配
- XMODE：发送文件、接收、进度、校验、失败重试
- 产测：流程步骤、参数、结果判定、报告
- 升级/OTA：固件选择、校验、进度、失败恢复、断点
- 音频：录音、播放、PCM/WAV 读写、采样率转换、音量/波形
- 云端 JOYINSIDE：登录/建链、WS 消息、TTS 播放、断线重连、错误提示
- 设置与主题：主题切换（10 套）、设置持久化、路径规则（`paths.py` 对应）
- 窗口与交互：导航折叠、分栏拖拽宽度、最小尺寸、快捷键、右键菜单

清单先交人审，确认后再进入实现。**这张表就是最终验收表，后面每条都必须落"通过/未通过/未实现"三态 + 证据。**

## 4. 工程结构（固定，不许自创分层）
```
tools/joytool_qt/
  CMakeLists.txt
  app/main.cpp            入口，QApplication + 主题装载
  app/MainWindow.*        左导航 + 页面栈 + 状态栏 + 分栏
  ui/pages/serial/        SerialPage（含子标签：日志/发送/命令表/XMODE/产测/升级）
  ui/pages/cloud/         CloudPage
  ui/pages/audio/         AudioPage
  ui/widgets/             LogView、NavRail、Splitter、Card、StatusBar 等自绘控件
  ui/theme.qss + theme.h  配色 token，与 Python theme.py 一一对应
  core/                   纯 C++，不含任何 QtWidgets 头
    protocol/   cias 帧、AT 帧重组、fmt 解析、校验
    transport/ 串口会话（QSerialPort 封装）、云端 WS、XMODE
    model/     命令表、设置、日志缓冲、音频 PCM/WAV
  tests/                  Qt Test：protocol / transport / model
  docs/feature-baseline.md
```
硬规则：
- `core/` 只允许依赖 QtCore/QtNetwork，**禁止** include QtWidgets；core 必须能在无窗口环境跑单测。
- 每个页面一个 Controller，页面状态只有一个写者（主线程），worker 只发信号。
- 日志、表格用虚拟化模型：`QPlainTextEdit::setMaximumBlockCount`、`QAbstractTableModel` + `QTableView`，不许自建"全量保存再重绘"。

## 5. 线程与数据流
- 串口：`QSerialPort` 放独立线程（`moveToThread`），`readyRead` 里只做有界读取和帧切分，不在读回调里做 UI 或重计算。
- 上行事件统一走信号槽（queued），日志**批量**推给 UI：16–33ms 一帧，每帧 ≤200 行；高频时丢弃可显示日志但计数必须显示（对齐 Rust 版 `events.rs` 的 dropped 计数语义）。
- 下行命令只从主线程发起，worker 不直接改 UI 状态。
- 关窗：先停 worker、关串口、flush 日志文件，再退出。

## 6. 工具链（本机现状：只有 Rust/cargo，没有 MSVC、gcc、cmake）
首选 MSYS2（一次装全，最省事）：
```
pacman -S mingw-w64-x86_64-qt6-base mingw-w64-x86_64-qt6-serialport \
          mingw-w64-x86_64-cmake mingw-w64-x86_64-ninja mingw-w64-x86_64-ccache \
          mingw-w64-x86_64-gcc
```
把 `C:\msys64\mingw64\bin` 加进 PATH（当前 PowerShell 会话内临时加即可）。
备选：`pip install aqtinstall` + `aqt install-qt windows desktop 6.8.* win64_mingw -m qtserialport`。

构建与测试：
```
cmake -S tools/joytool_qt -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
cmake --build build
ctest --test-dir build --output-on-failure
```
Qt 版本固定 **6.8 LTS**（唯一维护主线里的 LTS），Qt6 无 32 位，不兼容 Qt5 API。

## 7. 分阶段交付（每阶段结束必须提交 git）
- **Gate 0 工具链验证**：空窗口能起、`QSerialPortInfo` 能枚举到真实 COM 口、能打开并收到 100 字节、能截图。编不过或没有 COM 口就停下报告，不许硬写业务。
- **Gate 1 功能基线**：`docs/feature-baseline.md` 完成并过人审。
- **Gate 2 core 库**：协议/AT/CIAS/XMODE/WAV/命令表模型 + 单测全绿，不依赖 UI。
- **Gate 3 按页实现**：顺序 = 串口页（日志 → 发送 → 命令表 → XMODE → 产测 → 升级）→ 云端 → 音频。每页一闭环：实现 → 编译 → 启动 → 截图 → 对照基线逐条打勾。
- **Gate 4 回归与打包**：基线每行填三态 + 证据；`windeployqt` 出目录；另起一个干净目录验证双击能跑（无 Qt 开发环境）。

提交信息格式：`feat(joytool-qt): 中文说明` / `fix(joytool-qt): 中文说明`。

## 8. 什么叫"功能不少、不出错"（验收定义）
- 基线清单**每一条**都有结论，缺一条即整体不通过。
- "通过"必须有证据：单元测试名、截图路径、日志片段、或真机操作步骤 + 结果。**编译通过不算通过，代码看起来对不算通过。**
- 关键路径必须真机验证（有 ESP32 板子时）：连接/断开/复位、日志暂停清屏搜索过滤、HEX/文本/CRLF/循环发送、命令表读写与 ini 导入、XMODE 收发、OTA 升级、产测流程、录音播放、云端建链与 TTS。
- 无板子时，用虚拟串口或 Rust 版做交叉验证，并在报告里**显式标注"未实测"**，不许默默当通过。
- 任何功能暂不支持，必须在基线表里写"未实现 + 原因"，不许静默降级。
- Python 版自身的行为就是基线：如果发现它像 bug（例如某种输入下丢日志、复位时序可疑），按原行为复刻，并在基线表标"疑似缺陷 + 证据"，交人决定修不修，**不许自行改语义**。

## 9. 禁止事项
- 不许改 Python 版、不许动 `joytool_rs`。
- 不许一次生成整页 UI 再编译；不许为了"跑起来"注释掉功能。
- 不许用 Qt Charts / WebEngine 等 GPL 或超重模块；不许加 Node、Electron、WebView 之类的额外运行时。
- 不许把"12 套主题/动画/圆角阴影"排到功能前面。
- 不许在没验证的平台上宣称可用（只承诺 Windows 11 x64）。

## 10. 已知坑（来自前两代实战）
- 串口读取回调里做重活会拖死 UI；日志必须节流 + 批量刷新。
- 跨线程直接改控件会随机崩，一律走信号槽。
- 中文源码统一 UTF-8；若改用 MSVC，必须加 `/utf-8`。
- Qt6 默认开高 DPI；固定像素布局要在 125%/150% 缩放下各验一次，避免控件错位。
- `COM10` 及以上端口号在部分接口上要用 `\\.\COM10` 形式，遇到打不开先怀疑这个（需实测确认）。
- 无 GPU / 远程桌面下用 Qt Widgets 的 CPU 渲染路径，不许引入 OpenGL 依赖。
- 窗口关闭顺序错了会残留线程或串口占用，导致下次打不开端口。

## 11. 每次汇报格式（不要长篇）
1. 一行结论：本次完成了什么、卡在哪。
2. 改动文件列表（路径）。
3. 验证证据：构建结果 / 测试名 / 截图路径 / 真机步骤。
4. 基线表本次勾掉哪几条（编号）。
5. 下一步一条。
未实测的必须写"未实测"。
