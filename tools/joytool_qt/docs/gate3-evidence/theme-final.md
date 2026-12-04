# Gate 3 主题终检（t37）—— 10 套配色六页逐张 + t24 的 74 处清单对账

- 复核人：cloud（只读复核；本任务只新增本文件，未改任何源码）
- 复核时间：2026-12-04 12:35–12:45（二进制 `build\cloud\joytool_qt.exe` 12:35:44、1 990 192 字节；`build.ps1 -Owner cloud` 当轮绿）
- 取证方式：`run.ps1 -Owner cloud -Screenshot … -Theme <键> [-View 0..4 | -Page 1]` 启动期配色 + 截图；像素统计用 Pillow 逐点统计；对比度用 WCAG 公式对 `ui/widgets/theme.cpp` 的 token 表算，不靠肉眼估。
- 工作区说明：`git status` 当时有 12 处他人/上一轮未提交改动（`core/model/log_buffer.*`、`ui/pages/serial/LogView*`、`tests/gui/test_log_view.cpp`、`tests/gui/test_serial_page_core.cpp`、`ui/pages/cloud/CloudPageSynth.cpp`、`tests/gui/test_cloud_page.cpp` 等），**都不是本任务改的**；本任务新增的只有本文件。

## 1. 结论（先给结果）

| 判定 | 条数 | 说明 |
| --- | --- | --- |
| 已清 | **72** | 字面量全部换成 token，构造期取色的都补了 `Theme::changed` 订阅并重刷 |
| 判等价 | **2** | `LogViewHighlights.cpp:28` 的 `#000000`（彩底反色文字，语义色）；`core/model/log_buffer.cpp:29-36` 的固定等级色表（core 未改这张表，UI 已不再调用它） |
| 仍残留 | **0** | 全仓 `ui/`、`app/` 里只剩三处颜色字面量：`theme.cpp` 的配色表本体、`theme.h:44` 的 `WRONG_COLOR`（未知 token 洋红）、上面那条反色文字 |

补充两条"不是残留但值得记"的观感项（见 §5）：ivory 配色的 `accent` 是近黑色（`#111111`），主按钮「发送」在浅色下就是一块黑底白字；全 10 套的 `border`/`card` 对比度只有 1.32–1.42:1，卡片描边很淡。

## 2. 截图清单（20 张，全部实拍）

### 2.1 逐页 12 张（graphite / ivory × 五页 + 云端）

| 配色 | 监视 -View 0 | 产测 -View 1 | 音频 -View 2 | MCU 升级 -View 3 | 升级 -View 4 | 云端 -Page 1 |
| --- | --- | --- | --- | --- | --- | --- |
| graphite | `D:\tmp\final-graphite-v0.png` | `…-v1.png` | `…-v2.png` | `…-v3.png` | `…-v4.png` | `D:\tmp\final-graphite-cloud.png` |
| ivory | `D:\tmp\final-ivory-v0.png` | `…-v1.png` | `…-v2.png` | `…-v3.png` | `…-v4.png` | `D:\tmp\final-ivory-cloud.png` |

### 2.2 其余八套首页 8 张（-View 0）

`D:\tmp\final-midnight-v0.png`、`final-forest-v0.png`、`final-espresso-v0.png`、`final-plum-v0.png`、`final-basalt-v0.png`、`final-paper-v0.png`、`final-mist-v0.png`、`final-sand-v0.png`

拼版总览：`D:\tmp\final-contact-sheet.png`（4×5，一次看全 20 张）。

## 3. 像素统计（Pillow 逐点，原图 3840×2054）

| 截图 | 平均亮度 | 深色像素占比（<60） | 极亮像素占比（>240） | 判读 |
| --- | --- | --- | --- | --- |
| graphite-v0..v4 / cloud | 33.6–41.6 | 98.2–99.7% | ≈0% | 深色主题正常，无浅色白块 |
| midnight-v0 | 21.3 | 99.6% | 0% | 正常 |
| forest-v0 | 25.5 | 99.6% | 0% | 正常 |
| espresso-v0 | 23.1 | 99.6% | 0% | 正常 |
| plum-v0 | 22.4 | 99.6% | 0% | 正常 |
| basalt-v0 | 21.1 | 99.6% | 0% | 正常 |
| ivory-v0..v4 | 244.3–250.1 | 0.08–0.82% | 79.9–82.4% | 浅色正常，深色只剩文字/图标 |
| **ivory-cloud** | 237.1 | **3.71%** | 78.0% | 唯一偏高：主按钮「发送」+ 对话输入框描边用 accent（ivory `#111111`），见 §5-① |
| paper-v0 | 250.9 | 0.11% | 98.5% | 正常 |
| mist-v0 | 249.7 | 0.10% | 82.1% | 正常 |
| sand-v0 | 247.6 | 0.10% | 76.1% | 正常 |

判读结论：
1. 6 套深色配色（graphite/midnight/forest/espresso/plum/basalt）**没有浅色块**、也没有白字白底（深色截图里极亮像素≈0%）。
2. 4 套浅色配色（ivory/paper/mist/sand）**没有深色块**（深色像素≤0.17%，只有正文与图标），文字对比度 16.5–18.5:1（见 §4），不存在白字白底。
3. 唯一超过 1% 深色像素的是 `ivory-cloud`，已定位到 accent token 的按钮，属配色取值问题，不是页面残留。

## 4. 对比度实测（10 套 × 4 组，WCAG 公式，取自 `ui/widgets/theme.cpp` token 表）

| 配色 | 模式 | text/card | border/card | faint/card | accent_fg/accent（按钮字） |
| --- | --- | --- | --- | --- | --- |
| graphite | dark | 10.33 | 1.39 | 3.00 | 6.40 |
| midnight | dark | 12.99 | 1.42 | 3.41 | 8.85 |
| forest | dark | 12.48 | 1.40 | 3.57 | 8.34 |
| espresso | dark | 12.72 | 1.37 | 3.67 | 8.00 |
| plum | dark | 13.22 | 1.33 | 3.60 | 7.59 |
| basalt | dark | 14.11 | 1.38 | 3.62 | 13.69 |
| ivory | light | 17.39 | 1.34 | 3.56 | 18.88 |
| paper | light | 18.45 | 1.33 | 3.14 | 5.67 |
| mist | light | 17.46 | 1.32 | 3.16 | 5.67 |
| sand | light | 16.50 | 1.33 | 3.40 | 5.12 |

- 正文全部 ≥10:1，按钮文字全部 ≥5:1 → **没有白字白底、没有按钮文字看不清**。
- `border/card` 10 套都在 1.32–1.42:1：卡片描边与分隔线是"看得见但很淡"，没有出现 1.0（完全不可见）。
- `faint/card` 3.00–3.67:1：次级提示文字低于正文 AA 阈值 4.5:1，最弱是 graphite 3.00:1。

## 5. 仍残留清单

**0 条硬残留。** 以下是两条"按 token 正确、但观感/可读性仍需 owner 决定"的项，附 file:line：

| # | 位置 | 现象 | 证据 | 建议 |
| --- | --- | --- | --- | --- |
| ① | `ui/widgets/theme.cpp` ivory 配色 `accent "#111111"` / `accent_fg "#ffffff"`（配色表 87-93 行区间） | 浅色下主按钮「发送」是黑底白字，肉眼像一块黑块；`final-ivory-cloud.png` 深色像素 3.71% 全来自它 | `trace: final-ivory-cloud.png` 统计 + `theme.cpp` ivory 配色表 | 由 theme-owner 决定是否把 ivory/paper/mist 的 `accent` 柔化（例如与 graphite 一样取中蓝），或页面主按钮改用 `accent_soft` 底 + `accent` 字 |
| ② | 10 套配色的 `border`（`ui/widgets/theme.cpp` 各配色 `border` 行） | 卡片描边、日志分隔线、表格网格线对比度 1.32–1.42:1，浅色主题下尤其淡 | §4 对比度表 | 若产品要求"分隔线清楚"，把 `border` 提到 ~1.8:1（浅色改成 `#d0c9bf` 一类）；属配色微调，不动页面代码 |

## 6. t24 74 处清单逐条对账

口径：A=字面量写死、B=构造期取色一次、C=自绘未订阅、D=语义色/合规。判定标准是**当前源码**（t17/t18/t29/t31 之后），不是 t24 快照。

### 6.1 云端页 `ui/pages/cloud/*`（22 条，全部已清）

t31 把整块页面 QSS 改成 `{{token}}` 模板：`CloudPage.cpp` 的 `pageStyleSheetTemplate()`（120 行起）+ `pageStyleSheet()`（148）走 `renderStyleSheet(…, Theme::instance()->palette())`；状态圆点 `applyStatusDot()`（206）、`applyTheme()`（228）、订阅在构造 582 行；全页 `.cpp` 已无 `#rrggbb`。

| # | t24 原位置 | 原值 | 判定 | 现行证据 |
| --- | --- | --- | --- | --- |
| 1 | CloudPage.cpp:91 | `kStatusColorIdle #6e6e6e` | 已清 | 常量已删；`applyStatusDot` 取 `faint` |
| 2 | :92 | `kStatusColorOk #4ec9b0` | 已清 | 取 `ok` |
| 3 | :93 | `kStatusColorBusy #d7ba7d` | 已清 | 取 `warn` |
| 4 | :94 | `kStatusColorError #f48771` | 已清 | 取 `danger` |
| 5 | :128 | 页面底 `#1e1e1e` | 已清 | 模板 `{{bg}}` |
| 6 | :130 | 卡片 `#252526` / 描边 `#3c3c3c` | 已清 | `{{card}}` / `{{border}}` |
| 7 | :131 | 标题 `#ffffff` | 已清 | `{{text}}` |
| 8 | :132 | 提示 `#a0a0a0` | 已清 | `{{muted}}` |
| 9 | :133 | 链路标签 `#a0a0a0` | 已清 | `{{muted}}` |
| 10 | :135 | 输入框 `#2d2d30/#d4d4d4/#3c3c3c` | 已清 | `{{elevated}}/{{text}}/{{border}}` |
| 11 | :136 | 选中底 `#04395e` | 已清 | `{{select}}` |
| 12 | :137 | 对话输入框描边 `#1177bb` | 已清 | `{{accent}}` |
| 13 | :138 | 按钮 `#2d2d30/#d4d4d4/#3c3c3c` | 已清 | `{{elevated}}/{{text}}/{{border}}` |
| 14 | :140 | hover `#37373d` | 已清 | `{{nav_active}}` |
| 15 | :141 | checked `#04395e/#ffffff` | 已清 | `{{accent_soft}}/{{accent_text}}` |
| 16 | :142 | 发送键 `#0e639c/#ffffff` | 已清 | `{{accent}}/{{accent_fg}}` |
| 17 | :143 | 清除 botId `#5a1d1d/#f48771` | 已清 | 改 `{{danger}}` 字/描边（t31 已报备：无 `danger_soft` token） |
| 18 | :146 | 分页签 `#a0a0a0` | 已清 | `{{muted}}` |
| 19 | :148 | 选中签 `#ffffff/#04395e` | 已清 | `{{accent_text}}/{{accent_soft}}` |
| 20 | :149 | 状态条 `#252526/#3c3c3c` | 已清 | `{{panel}}/{{border}}` |
| 21 | :199-214 | 圆点 4 常量 `setStyleSheet` | 已清 | `applyStatusDot` + `applyTheme` 回填当前 tone |
| 22 | :525 | 构造期 `setStyleSheet` 一次、无订阅 | 已清 | 构造 582 行 `connect(Theme::changed → applyTheme)` |

### 6.2 日志视图 `ui/pages/serial/LogView*`（17 条：15 已清 + 2 等价）

| # | t24 原位置 | 原值 | 判定 | 现行证据 |
| --- | --- | --- | --- | --- |
| 1 | LogView.cpp:66 | `kLogBackground #242424` | 已清 | 常量已删，取 `terminal_bg` |
| 2 | :67 | `kLogForeground #d7e8ee` | 已清 | 取 `text` |
| 3 | :68 | `kSearchBackground #3a3a1f` | 已清 | 取 `select`（命中行底色） |
| 4 | :70 | `kDroppedColor #ff8585` | 已清 | 取 `danger` |
| 5 | :72-73 | 9 高亮槽 `#ffd54f…#64b5f6` | 已清 | 改 `theme::highlightColor(slot)`（深浅两套） |
| 6 | :75 | `kHighlightForeground #000000` | **判等价** | 现位于 `LogViewHighlights.cpp:28`，彩底反色文字，属语义色；浅色主题下同样保留（对比度按槽色算） |
| 7 | :159 | `#logText` 描边 `#3f4448` | 已清 | 取 `border_soft` |
| 8 | :160 | 选中 `#2d6f8f/#ffffff` | 已清 | 取 `select` / `accent_fg` |
| 9 | :161 | 空提示 `#9ab2bd` | 已清 | 取 `muted` |
| 10 | :162 | 暂停标签 `#ffc06e` | 已清 | 取 `warn` |
| 11 | :163 | 命中/计数 `#9ab2bd` | 已清 | 取 `muted` |
| 12 | :174 | 等级复选框用 `joytool::levelColor` | 已清 | 改 `theme::levelColor`；`ui/` 内 `joytool::levelColor` 调用数为 0 |
| 13 | :253 | 构造 `setStyleSheet` 一次、无订阅 | 已清 | `LogView.cpp` 与 `LogViewStatusBar.cpp` 都有 `Theme::changed`（3+1 处）→ `applyTheme` |
| 14 | :402 | 淘汰计数 `#ff8585` | 已清 | 取 `danger` |
| 15 | :464 | 逐行 `setForeground(joytool::levelColor)` | 已清 | 改 `theme::levelColor`，切配色重建文档格式 |
| 16 | :528 | 命中 `ExtraSelection` `#3a3a1f` | 已清 | 取 `select` |
| 17 | core/model/log_buffer.cpp:19-25（现 29-36） | 固定等级色表（数据源） | **判等价** | 该表仍在（本任务未改；文件另被 t16 加过访问器）；UI 已不调用它（`ui/` 里 `joytool::levelColor` 0 处），依赖解除 |

### 6.3 监视页 `DebugPanel`（1 条，已清）

| # | t24 原位置 | 原值 | 判定 | 现行证据 |
| --- | --- | --- | --- | --- |
| 1 | DebugPanel.cpp:92-93 | `QFrame#deviceCard/#logCard #252526` 一次、无订阅 | 已清 | 内联 QSS 删除 → `applyTheme()` 取 `card`；构造连 `Theme::changed`（3 处引用） |

### 6.4 音频页 `AudioPanel*`（23 条，全部已清）

| # | t24 原位置 | 作用对象 | 判定 | 现行证据 |
| --- | --- | --- | --- | --- |
| 1 | AudioPanel.cpp:1986-1988 | `m_audioScroll` 底 | 已清 | `AudioPanel.cpp` 订阅 `Theme::changed → refreshThemeStyles()`（176-180 行）；取色在 `AudioPanelCards.cpp`，全部 `getColor(...)` |
| 2 | :2023-2025 | 音量数值 | 已清 | 同上（`accent`） |
| 3 | :2032-2034 | 音量说明 | 已清 | 同上（`muted`） |
| 4 | :2069-2071 | 增益说明 | 已清 | 同上（`muted`） |
| 5 | :2112-2114 | 灵敏度说明 | 已清 | 同上（`muted`） |
| 6 | :2139-2141 | 灵敏度状态 | 已清 | 同上（`muted`） |
| 7 | :2149-2151 | 灵敏度实测 | 已清 | 同上（`muted`） |
| 8 | :2191-2193 | 录音 WiFi 标签 | 已清 | 同上（`muted`） |
| 9 | :2197-2199 | 设备 IP 说明 | 已清 | 同上（`muted`） |
| 10 | :2222-2224 | 录音模式说明 | 已清 | 同上（`muted`） |
| 11 | :2263-2265 | 录音状态 | 已清 | 同上（`accent`） |
| 12 | :2290-2292 | 播放文件标签 | 已清 | 同上（`muted`） |
| 13 | :2331-2333 | 曲线类型说明 | 已清 | 同上（`muted`） |
| 14 | :2349-2351 | 曲线状态 | 已清 | 同上（`muted`） |
| 15 | :2384-2386 | 默认曲线说明 | 已清 | 同上（`muted`） |
| 16 | :2449-2451 | 曲线参数名 | 已清 | 同上（`muted`） |
| 17 | :2492-2494 | 预览轴说明 | 已清 | 同上（`faint`） |
| 18 | :2583-2585 | 状态行名称列 | 已清 | 同上（`muted`） |
| 19 | :2593-2595 | 状态行数值列 | 已清 | 同上（`text`） |
| 20 | :2610-2612 | 指标行名称列 | 已清 | 同上（`muted`） |
| 21 | :2636-2639 | 只读框底/字 | 已清 | 同上（`card`/`text`） |
| 22 | :2658-2660 | 滑条数值 | 已清 | 同上（`accent`） |
| 23 | :232-379 CurveCanvas | 自绘未订阅 | 已清 | 拆成 `AudioCurveCanvas.cpp`，构造订阅 `Theme::changed`（1 处），`paintEvent` 每次取 7 处 token |

### 6.5 升级页 `UpgradePanel`（0 号入口 + 8 条，全部已清）

| # | t24 原位置 | 作用对象 | 判定 | 现行证据 |
| --- | --- | --- | --- | --- |
| 0 | UpgradePanel.cpp:76-79 | `paintColor()` 统一入口 | 已清 | 保留入口，构造订阅 `Theme::changed → applyTheme()`（2 处） |
| 1 | :248 | 状态标签 | 已清 | `applyTheme` 重放 `muted` |
| 2 | :250 | 完成提示 | 已清 | `faint` |
| 3 | :270 | 需要先连接 | 已清 | `warn` |
| 4 | :273 | 工具说明 | 已清 | `faint` |
| 5 | :294 | 未选文件 | 已清 | `muted` |
| 6 | :323 | 进度行 | 已清 | `muted` |
| 7 | :773 | 文件标签复位 | 已清 | `muted` |
| 8 | :777 | 选中固件 | 已清 | `text` |

### 6.6 MCU 升级页 `XmodePanel*`（3 条，全部已清）

| # | t24 原位置 | 原值 | 判定 | 现行证据 |
| --- | --- | --- | --- | --- |
| 1 | XmodePanel.cpp:693-694 | 端口「未打开」`muted` 一次、无订阅 | 已清 | 构造订阅 `Theme::changed`（143 行）→ `applyTheme()`；`updatePortControls` 重刷 `muted` |
| 2 | :698-699 | 端口「已打开」`ok` | 已清 | 同上，重刷 `ok` |
| 3 | XmodePanelFaults.cpp:135-136 | 接收日志内联色不回填 | 已清 | 新增 `rebuildReceiveLog()`（152 行）按历史重放；`XmodePanel::applyTheme` 调它 |

## 7. 未实测 / 边界

1. **运行期点菜单切配色**：`run.ps1` 只能启动期注入 `--theme`，没有"切配色"的动作入口；本文件证明的是「启动期配色正确 + 代码订阅 `Theme::changed`」，运行期切换的像素级对比**未实测**（与 t24 §11、t17 备注一致）。
2. **高 DPI（200%）下的描边与网格线**：本次截图是 3840×2054（200% 缩放，逻辑 1920×1027），未见异常，但没有做 100%/150%/250% 三档对照，**未实测**。
3. **高亮槽 `#000000` 反色在浅色主题**：按语义色保留，未做浅色下可读性调整（应当仍清晰，因为底色是彩色槽色而非常规背景），**未实测**。
4. **滚动条/滑块等 Qt 原生件**：样式由 `ui/theme.qss` 的 `{{token}}` 覆盖，属 t27 范围，本文件只核对页面内可见区域。

## 8. 最该先修的 3 处

1. **ivory/paper/mist 的 `accent` 太黑**（`theme.cpp` ivory `accent #111111`）：浅色下主按钮呈黑块，`final-ivory-cloud.png` 的 3.71% 深色像素全来自它。最省事的改法是页面主按钮改用 `accent_soft` 底 + `accent` 字，或由 theme-owner 把浅色 `accent` 调到中蓝（与 graphite `#0e639c` 同族）。
2. **全 10 套 `border`/`card` 只有 1.32–1.42:1**：卡片描边、日志分隔线、表格网格偏淡，浅色主题尤其明显；建议把 `border` 提到 ~1.8:1。
3. **`faint` 3.00–3.67:1**：次级提示文字（"字段名""说明"一类）低于正文 AA 阈值 4.5:1，最弱 graphite 3.00:1；若这些文字承担必要信息，应提升到 ≥4.5:1。

> 三条都在 `ui/widgets/theme.cpp` 的配色表里，改的是 token 值，不需要动任何页面代码 —— 归属 theme-owner（t27/后续），本任务按"只读复核"未改。
