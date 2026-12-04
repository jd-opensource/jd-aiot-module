# JOYTOOL Qt6 · Gate 4 交接提示词（新窗口粘这一行即可）

> 一句话：读本文件，在已有实现上补完 `FB-480`、`FB-502` 两条未实现，并用 **COM44 上已插的 ESP32 板子**把 `docs/gate4/manual-checklist.md` 里能验的真机项逐条验掉、把证据写回签字表；全部做完再收口提交，等人验收。

---

## 1. 现在到哪一步（别从零猜）

| 阶段 | 状态 | 证据 |
|---|---|---|
| Gate 0 工具链 | 通过 | `scripts/build.ps1`、`scripts/run.ps1` 可用；Qt 6.12.1 + MSYS2 ucrt64 |
| Gate 1 基线 | 577 条 / 12 类 | `docs/feature-baseline.md` |
| Gate 2 core 库 | 完成 | `core/protocol`、`core/model`、`core/transport`（含 ws_client 8 个 JOYINSIDE 帧） |
| Gate 3 按页实现 | 完成 | 五子页 + 云端页；`ctest` **40 个可执行文件全绿**；67 个提交（到 `15856262`） |
| 打包 | 通过 | `scripts/deploy.ps1`，46 文件 / 83 MB，PATH 仅 system32 时可运行 |
| 签字表 | 577 行连续 | `docs/gate4/signoff-matrix.md` |
| 两波独立验收 | 完成 | `docs/gate3-evidence/wave1.md`、`wave2.md`（阻断 0） |
| **当前欠账** | **3 项** | ① `FB-480`、`FB-502` 未实现 ② 真机 64 条未跑（板子刚插上，现在能跑一部分）③ 播放/播书 3 条无音频设备未实测 |

## 2. 唯一事实源（只读）

| 文件 | 用法 |
|---|---|
| `tools/joytool_qt/docs/feature-baseline.md` | 577 条唯一功能契约，每行带 Python `file:line` |
| `tools/joytool/**`（Python 一代） | 行为最终依据，**只读，禁止改** |
| `tools/joytool_rs/**` | 未完成的 Rust 版，**不动、不作标准** |
| `docs/ownership.md` | 文件所有权、core 受控扩展记录、构建坑 |
| `docs/gate4/signoff-matrix.md` | 577 条三态 + 证据指针（本阶段要回填真机结论） |
| `docs/gate4/manual-checklist.md` | 64 条真机必验：前置 / 步骤 / 预期现象 / 危险标注 |
| `docs/gate4-report.md` | 收口报告，末尾「已知未闭环项」要随本阶段更新 |
| `docs/gate3-evidence/{wave1,wave2,theme-audit,theme-final,suspected-defects}.md` | 已有验收证据，别重复造 |

## 3. 环境与命令（照抄）

```powershell
# 构建（Release + ccache，写 tools/joytool_qt/build）
& D:\Work\joyinside-esp32s3-tk\tools\joytool_qt\scripts\build.ps1

# 全量测试（基线 40 个可执行文件，一个都不许红）
$env:PATH="C:\msys64\ucrt64\bin;$env:PATH"
ctest --test-dir D:\Work\joyinside-esp32s3-tk\tools\joytool_qt\build --output-on-failure

# 跑起来 + 截图 + 自检（D:\tmp 必须先存在）
& ...\scripts\run.ps1 -Screenshot D:\tmp\x.png -SelfCheck D:\tmp\x.txt -Page 0 -View 0 -Theme graphite

# 打包（windeployqt）
& ...\scripts\deploy.ps1 -Target D:\tmp\joytool-dist
```

并行时每个人用自己的构建目录：`build.ps1 -Owner <名字>`、`run.ps1 -Owner <名字>`。

## 4. 本阶段要干的三件事（顺序别乱）

### A. 先跑一遍基线门禁（10 分钟）
`build.ps1` → `ctest`（应 40/40）→ `run.ps1` 截 `-View 0..4` 与 `-Page 1` 六张图。任一红先修再往下。

### B. 补两条未实现（不需要板子，先做）
- **FB-480**（`serial_page.py:2368-2389`、`3060`、`3065`）：窗口宽度 ≥1200 才允许「导航栏 + 发送面板」并存（阈值须大于最小宽 1180）；展开面板或把窗口缩到 1200 以下且导航可见时，自动收起导航。单测：宽度 1199 → 不允许，1200 → 允许；窗口 1180 且导航可见时展开发送面板 → 导航变收起。
- **FB-502**（`main.py:696-707`、`675-681`）：展开导航前先让串口页收起发送面板；发送面板拒绝收起（循环发送中）则放弃本次展开，并保持页面区宽度不变。注意 `_set_send_panel_visible` 失败时会往监视区写 `!! 循环发送中，请先停止循环`（`serial_page.py:2385-2387`），主窗口状态栏与展开按钮上不显示——这条别漏。
- 改完把 `docs/gate3-evidence/wave2.md` 里这两条的「未实现」改成「通过 + 证据」，并在 `signoff-matrix.md` 对应行更新判定。

### C. 用 COM44 的真机项（板子已插）
只做**这台板子 + 本仓库能验**的部分，其余如实标「未实测（缺 X）」：
- **能做**：`manual-checklist.md` 的 A 段（连接/断开/状态文案/复位波形/拔插重连）、B 段（日志收行、发送面板、命令表、DEV-RX 解码）、C 段（`idf.py build` / `flash` 三个按钮——注意仓库根就是 ESP-IDF 工程，烧录会占用串口）、D 段里不依赖产测夹具的部分、I 段里窗口与主题的可视项。
- **做不了，别硬凑**：E 音频录音/播放（缺音频设备与 US673 音频链路）、F XMODEM（需要 MCU 侧发固件）、G US673 LOTA（需要桥接固件与 boot）、H 云端（需要真实凭据与网络），以及需要恢复出厂/改音量曲线的危险项（除非操作人明确同意）。
- 每条写回：`manual-checklist` 对应条目后加「✅ 通过 / ❌ 失败 + 日期 + 证据（日志行原文 / 截图路径 / 复现步骤）」，失败的另起清单交人裁决，**不许改基线验收标准**。

### D. 收口
全绿后：更新 `docs/gate4-report.md` 的欠账表与计数 → 更新 `docs/gate3-progress.md` → 一条中文 commit → 汇报「通过 X 条 / 失败 Y 条 / 仍缺 Z 条 + 证据路径」。

## 5. 板子使用注意（COM44）

- 识别特征：ESP32 原生 USB，VID `0x303A`；页面下拉会自动选中它。
- **危险步骤**：`连接时复位` 会拉 DTR/RTS 让设备重启；`烧录` 会先断开串口再 `idf.py flash`，期间别点其它按钮；`恢复出厂设置`、`改音量/改曲线` 会真实改变设备状态——先问操作人。
- 一次只让一个功能占串口（监视页连接、MCU 升级页、升级页互斥已实现，别绕过 UI 直接开端口）。
- 截图为 150% 缩放：窗口逻辑尺寸 2560×1369（最大化），报数按逻辑尺寸写。

## 6. 硬约束

1. 禁止改 `tools/joytool/**`、`tools/joytool_rs/**`；禁止改基线验收标准去迁就实现；发现基线错（file:line 对不上）→ 停手记下来交人。
2. 新增功能只许在基线 577 条之内；`FB-480/502` 之外不要顺手加东西。
3. 不许空桩、注释功能、删/跳过失败用例、伪造成绩；做不完写「未实现 + 原因 + 缺什么」。
4. 只用 Qt Widgets + qss；不许 Qt Charts / WebEngine / OpenGL / Node / Electron。
5. 中文源码 UTF-8；4 空格缩进、Allman 大括号、行宽 ≤110、函数 ≤40 行、单文件 ≤800 行（超了按职责拆 TU，公有接口不动）。
6. 颜色一律走 `ui/widgets/theme` 的 token，页面必须订阅 `Theme::changed`；`app/MainWindow.*`、`ui/theme.qss`、`CMakeLists.txt` 属主写者（一个人改，别并发）。
7. 提交前跑 `git diff --check`；每完成一条就提交一次，message 用中文，写清 t 编号与 FB 编号。

## 7. 已知坑（都实测过）

1 `.ps1` 必须 **UTF-8 with BOM**（edit 工具会吃掉 BOM，改完用 .NET 写回）。
2 读中文源码/文档用 `read`/`grep` 工具，别用 PowerShell `Get-Content`（会乱码、行号也可能偏）。
3 新增源文件后第一次 `build.ps1` 可能报 `GLOB mismatch!`，再跑一次即重新配置。
4 新增带 `Q_OBJECT` 的头后若报 `undefined reference to Xxx::signal`，删掉该构建目录重新配置（AUTOMOC 缓存）。
5 slot 参数用 `protocol::AtFrame` / `CiasFrame` 时，头文件必须能看见 `transport/serial_session.h` 里的 `Q_DECLARE_METATYPE`，否则 moc 报「先实例化后特化」。
6 界面单测放 `tests/gui/*.cpp`（自动链 `joytool_ui`、offscreen 跑），纯逻辑放 `tests/*.cpp`（只链 core）；`tests/gui` 只 glob `*.cpp`，共用头文件放同目录不会被当成用例。
7 `run.ps1 -Screenshot` 需要目标目录已存在；截图只能抓主窗口，要展开面板/点按钮后的状态，用界面单测 `grab()` 导出（先例见 `tests/gui/test_send_panel.cpp`）。
8 断言日志内容前，先 `takeVisibleBatch()` 把 `LogBuffer` 的 pending 落盘，否则 `totalCount()` 是 0（实测踩过）。
9 共享工作区多人/多 agent 同时改：只写自己清单里的文件；别人文件报错按「瞬时态」限次重试，别去改别人的文件。

## 8. Gate 4 完成定义（DoD）

1 `build.ps1` 通过、`ctest` 40 个可执行文件全绿（补完 FB-480/502 后数量只增不减）。
2 `FB-480`、`FB-502` 通过且有单测名；`wave2.md` 与 `signoff-matrix.md` 对应行已改判。
3 `manual-checklist.md` 里**能验的真机项全部有结论**，不能验的逐条写「未实测 + 缺什么」。
4 `gate4-report.md` 的欠账表更新为实际数字；`gate3-progress.md` 同步。
5 打包产物重新生成并能在仅 system32 的 PATH 下自检通过（`deploy.ps1` + 一次运行）。
6 一条中文 commit 收尾，汇报里给：通过/失败/仍缺条数 + 证据路径。

## 9. 需要人拍板的（先按默认做，别停下来等）

| 事项 | 默认做法 |
|---|---|
| 危险真机项（恢复出厂、改音量曲线、烧录） | 跳过并标「需操作人确认」，除非当轮明确授权 |
| 声卡/US673/云端凭据缺失的项 | 记「未实测（缺 X）」，不硬凑 |
| 18 条疑似缺陷里已修的 3 条（FB-040/411/042） | 保持修复，理由见 `gate4-report.md` 偏离表 |
| 颜色对比度不足（border/faint 偏低） | 保持 theme.py 原值，只记录不改 |
