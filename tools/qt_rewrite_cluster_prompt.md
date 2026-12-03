# JOYTOOL Qt6 重写 · AI 集群作业提示词（新窗口直接粘）

> 本文件写给"新窗口里的主会话"。它不重复功能要求——功能要求见 `tools/qt_rewrite_prompt.md`（唯一功能契约）。
> 本文件只讲三件事：**前因后果（现在到哪一步了）**、**集群怎么分工才不打架**、**主会话该干什么、不该干什么**。

---

## 0. 前因后果（先看这段，别从零猜）

### 0.1 这是第三代
| 代 | 目录 | 技术 | 状态 |
|---|---|---|---|
| 第一代 | `tools/joytool` | Python + tkinter，约 9000 行 | **唯一功能事实源，只读，一个字不许改** |
| 第二代 | `tools/joytool_rs` | Rust + nwg | 未完成，**不是参照标准**，只可当协议细节的第二证据 |
| 第三代 | `tools/joytool_qt` | Qt 6 Widgets + C++17 | 本次目标 |

### 0.2 上一个窗口已经做完 Gate 0（工具链 + 空窗口）
- 提交：`90cade2d feat(joytool-qt): 搭起 Qt6 工具链并编出空窗口（Gate 0）`，分支 `S3-2-Master`。
- 工具链实测可用：MSYS2 **ucrt64** 环境，Qt **6.12.1**、GCC 16.2.0、CMake 4.5.1、Ninja 1.13.2、ccache 4.14.3。
- 构建：`tools/joytool_qt/scripts/build.ps1`；运行/截图/自检：`tools/joytool_qt/scripts/run.ps1 -Screenshot <png> -SelfCheck <txt>`。
- 已验证：窗口能起（1180x740 逻辑尺寸，本机 150% 缩放截图 1770x1110）；`QSerialPortInfo` 枚举到 `COM44 USB 串行设备`；主题 QSS 生效。
- 文档：`tools/joytool_qt/docs/environment.md`（环境与偏离说明）、`tools/joytool_qt/docs/gate0-report.md`（证据表）。

### 0.3 两处必须知道的偏离（已定，不要擅自回退）
1. **Qt 用 6.12.1，不是 6.8 LTS**：MSYS2 滚动仓库只有最新版。要严格 6.8 需 `aqtinstall` 另装一套 Qt+MinGW13，源码不用改，只换 PATH 与 `CMAKE_PREFIX_PATH`。此决定需人拍板，不要自作主张切换。
2. **用 ucrt64，不是 mingw64**：当前镜像 mingw64 仓库已无 `qt6-serialport`。编译器和 Qt 必须同环境，混用必链接失败。

### 0.4 和 ESP32 工程的关系（用户明确要求：不许影响 ESP32 编译）
- 已做到并被验证：未改系统/用户 PATH；Qt 构建目录固定在 `tools/joytool_qt/build`（**不要**用仓库根的 `build/`，那是 ESP-IDF 的构建目录）；装完环境后仓库根 `idf.py build` 仍输出 `Project build complete.`。
- 后续每个子智能体也必须遵守：只在自建构建目录里干活，不 export 全局 PATH。

### 0.5 一处更正（避免把错数字带进基线表）
交接文档 §2 原来的行数是用 `Get-Content | Measure-Object -Line` 数的，对 LF 换行文件会少算，**不能用**。2026-12-03 用 read 工具 LF 行数复核：`main.py` 906、`serial_page.py` 5188、`cloud_page.py` 1526、`audio_record_controller.py` 1675、`logview.py` 832、`theme.py` 875、`widgets/` 合计 1928、`tools_uitest/` 合计 1234（`tools/qt_rewrite_prompt.md` §2 已同步改正）。`serial_page.py` 缩进方法 197 个（含模块级共 208 个 `def`）、68 处 `command=`/`bind(`/`tk.Menu(`。
后果：Gate 1 里 `serial_page.py` 不能只切 4 段，要切 6 段：1–1100 / 1101–2200 / 2201–3300 / 3301–4020 / **4021–4739 / 4740–5188**。尾部三块是产测配置、MCU 页 + XMODE（含故障注入）、产测页与产测流程，漏掉就等于漏掉产测和 XMODE 两类功能。

---

## 1. 目标与非目标

**目标**：把第一代 Python 版的功能一条不少地搬到 Qt6 C++，行为不出错；UI 可重做，快优先。
**非目标**：不做跨平台、不做多窗口、不做插件化、不做现代化架构改造；不为了"更优雅"重构语义。

**底线**（原文档 §1，这里再强调三条最容易违反的）：
- `tools/joytool` 只读；`tools/joytool_rs` 不动。
- 不许"先写 5000 行再编译"；一页一闭环：实现 → 编译 → 启动 → 截图 → 对基线打勾。
- 编译通过不算通过，代码看起来对不算通过。

---

## 2. 集群可行性判断（先说清楚，别把效率吹成魔法）

### 2.1 能真正并行的部分
| 阶段 | 可并行单元 | 建议并发 | 为什么能并行 |
|---|---|---|---|
| Gate 1 基线抽取 | 7 个 Python 文件各一个 reader（`serial_page.py` 太大，按行段拆成 6 个） | 8–10 | 纯读，零写冲突 |
| Gate 2 core 库 | `protocol/`、`transport/`、`model/` 按模块分 owner，每个模块内部再按文件拆 | 4–6 | 头文件先冻结，文件不相交 |
| Gate 3 页面 | `serial` / `cloud` / `audio` 三页并行；serial 页内部**串行**六步 | 3（+每页 1 个 reviewer） | 目录级所有权 |
| Gate 3 测试 | 每个页面的 controller 单测、协议向量测试 | 3–4 | 测试文件独立 |
| Gate 4 回归 | 基线表按类别切开，一人一段逐条验证 | 6–8 | 只读 + 截图，不写源码 |
| 打包验证 | windeployqt + 干净目录双击验证 | 1 | 单点操作 |

### 2.2 不能并行的部分（硬约束，违反必出事）
- `serial_page.py` 对应的一整页（4020 行 / 197 方法 / 68 交互点）**只能一个 owner 顺序做**。想在页内切六个子智能体并行写同一个 `SerialPage.cpp`，结果一定是互相覆盖。
- 共享文件**单写者**：`CMakeLists.txt`、`app/MainWindow.*`、`ui/theme.qss`、`ui/widgets/` 的公共控件、`core/` 的公共头文件。
- **构建目录单写者**：两个进程同时 `cmake --build` 同一个 build 目录，ninja 会互相踩，出现随机"文件被占用/编译失败"。每个子智能体用自己的 `-B tools/joytool_qt/build/<agent名>`。
- **git 单写者**：只有主会话 commit；子智能体不 commit/stash/checkout/reset。

### 2.3 结论
可行，但"大规模"指的是 **8 个左右并行任务、按阶段滚动**，不是 50 个智能体同时改一个工程。
效率来自三处：Gate 1 的读取扇出、Gate 2 的模块并行、Gate 4 的验证扇出。
**瓶颈会是主会话的 review 和合并**，所以主会话必须只做调度与门禁，把阅读和实现全部外包——这正是用户要的形态。

---

## 3. 角色分工

### 3.1 主会话（你）= 调度员 + 门禁 + 唯一提交者
必须做：
1. 拆任务、写每个子任务的 brief（字段见 §4），保证自包含。
2. 维护两张表：`docs/ownership.md`（文件所有权）、`docs/feature-baseline.md`（最终验收表）。
3. 跑门禁：构建、启动、截图、`ctest`、`git diff` 审查；只有你能 commit。
4. 拍板技术决策（接口冻结、模块边界、是否新增抽象），并把"需要人决定"的事项列出来问人。
5. 每阶段结束按原文档 §11 汇报，附**量化证据**（并行数、用时、勾掉条目数）。

**禁止做**（用户明确要求保住主会话上下文）：
- 禁止亲手写业务代码。允许的上限是单次 ≤50 行的胶水（CMake 一行、脚本、`.gitignore`）。
- 禁止整段读 Python 源码。要看逻辑就让子智能体按 `file:line` 汇报结论。
- 禁止"我先看看这个文件"式旁白式探索；探索也是任务，派出去。
- 禁止自己给实现打通过：**任何人不能审批自己写的代码**，实现完成必须换一个 review 子智能体或人来看。

### 3.2 子智能体（worker）= 一次一个交付物
- 每个 worker 独占一份文件清单（`docs/ownership.md` 里登记），清单外一律不许写。
- 每个 worker 必须自证：构建通过（自己的 build 目录）、跑过、截图/日志、给出 `file:line` 对照。
- 发现契约有问题（比如验收命令本身跑不通）→ 停手报告，不许改验收标准、不许注释功能、不许写 stub 假通过。
- 交付格式固定：`改动文件清单 / 构建结果 / 运行证据 / 勾掉的基线编号 / 未做与原因`。

---

## 4. 子任务 brief 模板（主会话派活必须带全，少一项 worker 就会瞎猜）

```
【任务】一句话目标（动词开头，可验收）
【事实源】Python 出处 file:line（≥1 条，读不到就说明读不到，不许凭印象）
【只改】列出允许写的文件（精确到文件）
【禁改】其他所有文件；尤其 tools/joytool、tools/joytool_rs、CMakeLists.txt（除非本任务点名）
【前置】已冻结的接口/头文件路径
【验收】① 构建：<命令> ② 运行：<命令> ③ 证据：截图路径/测试名 ④ 基线编号
【交付】改动摘要 + 证据 + 未做项 + 风险
【失败处理】停手并原样报告错误首条，不许换方案硬凑
```

---

## 5. 阶段与门禁（沿用原文档，补集群约束）

### Gate 1 功能基线（先做人审，不许直接开工）
- 扇出：`serial_page.py` 按行段切 6 份（1–1100 / 1101–2200 / 2201–3300 / 3301–4020 / 4021–4739 / 4740–5188，行号以 read 工具为准），`main.py`+`theme.py`、`cloud_page.py`+`joyinside/*`、`audio_record_controller.py`、`logview.py`+`widgets/*` 各 1 份。
- 每个 worker 只做一件事：把方法名/交互点翻成功能行，五列 `编号|功能点|file:line|操作路径/输入|验收方式`。
- 汇总去重由 1 个 worker 做，主会话只审合并结果与覆盖自查表（原文档 §3 的 12 类）。
- **交人审通过后才能进 Gate 2**；基线表就是最终验收表，一行都不能丢。

### Gate 2 core 库
- 主会话先定并冻结：`core/protocol/` 的帧结构与错误码、`core/model/` 的命令表与设置模型接口、`core/transport/` 的会话接口。冻结后写进 `docs/ownership.md`。
- 并行：protocol（CIAS 帧/AT 重组/fmt 解析/校验）、transport（串口会话骨架、XMODE、WS 客户端）、model（命令表、设置、日志缓冲、PCM/WAV）、tests 各 1 owner。
- 门禁：`core/` 不许 include QtWidgets；`ctest` 全绿；主会话抽查 1 个模块的测试是否真的驱动实现（不是把逻辑抄进测试）。

### Gate 3 按页实现
- 顺序：串口页六步串行（日志 → 发送 → 命令表 → XMODE → 产测 → 升级）；云端页、音频页在 core 冻结后可与之并行。
- 每步一闭环，一步一提交；每步由不同 reviewer 复查（不许同一人既写又审）。
- 页面控件禁止自建"全量保存再重绘"；日志用 `setMaximumBlockCount` + 批量刷新（16–33ms，每帧 ≤200 行），表格用 `QAbstractTableModel` + `QTableView`。
- 串口 worker 必须在独立线程里 `moveToThread`，`readyRead` 只做有界读取与切帧，跨线程只发信号。

### Gate 4 回归与打包
- 基线表逐行填三态（通过/未通过/未实现 + 原因），每条附证据（测试名 / 截图 / 日志片段 / 真机步骤）。
- 扇出验证：按 12 类切 6–8 段，一人一段，只读不改源码；发现问题回报主会话改派修。
- `windeployqt` 出目录后，在**另起的干净目录**验证双击能跑（机器上无 Qt 开发环境变量）。

---

## 6. 集群失效模式（这些是本项目会真实踩的，不是泛泛而谈）

1. **并行改同一文件** → 后写覆盖先写，git diff 里看不出谁丢了什么。本仓库 `core.autocrlf=true`，行尾噪声大，更要小步提交、只让主会话提交。
2. **重复抽象**：三个 worker 各自写一套 `ThemeTokens`/`LogBuffer`/`SerialFrame`。对策：Gate 2 先冻头文件，主会话 review 新增类型，发现同义实现立即合并。
3. **并发构建同一目录** → ninja 随机失败，浪费一整轮排查。对策：一人一 build 目录。
4. **为了跑起来注释功能 / 写 stub 假通过** → 明令禁止，发现即回滚并记录。
5. **凭印象补功能**：没有 `file:line` 的功能行一律打回。
6. **把 Python 源码整段粘回主会话** → 上下文直接被吃光。只收结构化结论（五列表格行、错误首条、证据路径）。
7. **主会话变成 review 瓶颈**：并发限 6–8，每轮只收 1–2 个交付，收完立刻派下一批；不要一次开 20 个再等着。
8. **子智能体互相等待**：依赖关系用"前置"字段写死，没前置的立刻并行，不要串行排队。

---

## 7. 工具用法建议（本机可用）
- 大批量只读扇出（Gate 1 抽取、Gate 4 验证）用 `workflow`：脚本里 `pipeline`/`parallel` 跑，结果用 schema 收成结构化对象，主会话只读对象，不读过程。
- 需要持久角色（serial/cloud/audio/verify 各一个长期 worker）用 AgentTeams：先出计划、人工批准后再跑；注意它的计划需要人点批准，不要在创建计划的同一轮自己批。
- 单点返工用 `subagent`；要它继承上下文才用 `subagent_fork`。
- 每个 worker 的 brief 必须自包含（子智能体看不到本对话）。

---

## 8. 需要人拍板的事（不要自作主张）
1. Qt 6.12.1 保持，还是花时间换 6.8 LTS。
2. Python 版里疑似 bug 的行为：复刻（默认，原文档要求）还是顺手修——必须人定。
3. 并发上限（建议 8）与是否允许子智能体直接 commit（建议不允许）。
4. Gate 1 基线表必须人审通过才能进 Gate 2，不许自己批自己。

---

## 9. 开局动作（新窗口头 30 分钟照做）
1. 读 `tools/qt_rewrite_prompt.md`（功能契约）、`tools/joytool_qt/docs/environment.md`、`docs/gate0-report.md`。
2. 复验 Gate 0：跑 `scripts/build.ps1`，再 `run.ps1 -Screenshot <tmp> -SelfCheck <tmp>`，确认窗口能起、串口能枚举。
3. 建 `tools/joytool_qt/docs/ownership.md`：文件/目录 × owner × 冻结状态。
4. 起 Gate 1 扇出（8 个 reader），主会话只收五列表格。
5. 合并去重 → 交人审 → 人点头后才进 Gate 2。
6. 每阶段结束按原文档 §11 汇报，额外给三个数：本阶段并行任务数、墙钟用时、基线勾掉条数。

---

## 10. 汇报纪律（用户会盯这个）
- 一行结论：完成了什么、卡在哪。
- 改动文件列表（路径）。
- 证据：构建结果 / 测试名 / 截图路径 / 真机步骤。
- 基线勾掉哪几条（编号）。
- 下一步一条。
- 未实测必须写"未实测"，疑似缺陷必须写"疑似缺陷 + 证据"，不许静默降级。
