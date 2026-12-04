# Gate 3 主题残留审计（t24）—— t17 的输入清单

> 结论：**10 套配色全部截过图；4 套浅色配色下有 3 个页面区域仍是 graphite 深色（云端页整页、监视页日志区、监视页设备卡）**。
> 共 **74 个残留站点**，其中 **36 个是静态写死（任何配色都错）**、**38 个是构造时取色一次（启动对、运行时切配色不变）**；
> 6 个页面没有订阅 `Theme::changed`，只有产测页订阅了。
> 本次审计**只读源码**：除本文件外没有新增/修改任何文件（`git status` 里本目录只多出 `?? docs/gate3-evidence/theme-audit.md`）。

---

## 0. 判定口径（t17 按这个口径改）

| 判定 | 含义 | 修法 |
| --- | --- | --- |
| **A 静态写死** | `.cpp` 里写 `#rrggbb`，与当前配色无关 | 换成 `widgets::theme::getColor("token")` 或 QSS 里的 `{{token}}` |
| **B 构造时取色一次** | 用 token 取色，但只写在构造期的 `setStyleSheet()` 里，切配色后不回填 | 抽 `applyTheme()`，构造时调一次 + `connect(Theme::changed, …)` 再调一次 |
| **C 自绘未订阅** | `paintEvent` 里每次重绘都读 token（取值正确），但没订阅 `changed()`，切配色后要等偶然重绘 | 构造时 `connect(Theme::changed, this, [this]{ update(); })` |
| **D 语义色/合规** | 颜色本身就是语义（如高亮槽 9 色、`#000000` 反色文字），或已经订阅重取 | 保留，只在文档里登记 |

行号快照：**2026-12-04 11:37**（`CloudPage.cpp` sha256 前 12 位 `01954D3D0D67`、mtime 11:36:59）。
注意：云端页正在被并行拆分（`CloudPageBook/Player/Timbres/Synth/Ui/Events.cpp`），**`CloudPage.cpp` 的行号会漂移**；
t17 请优先按表里的“当前值/对象名”锚点串重定位，行号仅作本次快照参考。
其余文件本次未被别人改（Audio 11:12、LogView 10:38、Debug 11:22、Upgrade 10:39、Xmode 11:13 的 mtime 全程未变）；
`FactoryPanel.cpp` 在 11:33 被 serial-xmode 动过，本文按 11:33 版本引用（订阅 645-646、`refreshColors()` 1297-1306）。

---

## 1. 截图与像素证据

构建：`scripts\build.ps1 -Owner theme` → `build\theme\joytool_qt.exe`（11:28:59，编译成功）。
截图命令：`scripts\run.ps1 -Owner theme -Screenshot D:\tmp\theme-<键>.png -Theme <键> -View <0..4> -Page <0|1>`。
子页映射（`app/main.cpp:107-108` → `SerialPage::selectView`）：`0 监视 / 1 产测 / 2 音频 / 3 MCU 升级 / 4 升级`；`-Page 1` 是 JOYINSIDE 云端页。

### 1.1 10 套配色首页（`-View 0 -Page 0`）

| 配色键 | 中文名 | 深浅 | 截图 |
| --- | --- | --- | --- |
| graphite | VS Code | dark | `D:\tmp\theme-graphite.png` |
| midnight | 极夜 | dark | `D:\tmp\theme-midnight.png` |
| forest | 松林 | dark | `D:\tmp\theme-forest.png` |
| espresso | 咖啡 | dark | `D:\tmp\theme-espresso.png` |
| plum | 紫夜 | dark | `D:\tmp\theme-plum.png` |
| basalt | 玄武 | dark | `D:\tmp\theme-basalt.png` |
| ivory | 象牙 | light | `D:\tmp\theme-ivory.png` |
| paper | 纸白 | light | `D:\tmp\theme-paper.png` |
| mist | 雾灰 | light | `D:\tmp\theme-mist.png` |
| sand | 沙丘 | light | `D:\tmp\theme-sand.png` |

### 1.2 graphite + ivory 逐页

| 子页 | graphite | ivory |
| --- | --- | --- |
| 监视（View 0） | `D:\tmp\theme-graphite.png` | `D:\tmp\theme-ivory.png` |
| 产测（View 1） | `D:\tmp\theme-graphite-v1.png` | `D:\tmp\theme-ivory-v1.png` |
| 音频（View 2） | `D:\tmp\theme-graphite-v2.png` | `D:\tmp\theme-ivory-v2.png` |
| MCU 升级（View 3） | `D:\tmp\theme-graphite-v3.png` | `D:\tmp\theme-ivory-v3.png` |
| 升级（View 4） | `D:\tmp\theme-graphite-v4.png` | `D:\tmp\theme-ivory-v4.png` |
| 云端（Page 1） | `D:\tmp\theme-graphite-p1.png` | `D:\tmp\theme-ivory-p1.png` |

### 1.3 像素采样（System.Drawing 逐点取值，原图 3840×2054）

**证据 1：监视页日志区在 10 套配色下都是 `#242424`（`LogView.cpp:66` 的 `kLogBackground`）——配色无关。**

| 配色 | 日志区 (1500,800) | 页面底色 (2600,60) |
| --- | --- | --- |
| graphite | `#242424` | `#1e1e1e` |
| midnight | `#242424` | `#0e1420` |
| forest | `#242424` | `#131a16` |
| espresso | `#242424` | `#1a1512` |
| plum | `#242424` | `#16131c` |
| basalt | `#242424` | `#141414` |
| ivory | `#242424` | `#f4f2ee` |
| paper | `#242424` | `#f7f7f6` |
| mist | `#242424` | `#eef1f5` |
| sand | `#242424` | `#f5f0e6` |

**证据 2：云端页在 graphite 与 ivory 下像素完全一致（整页写死 graphite 配色）。**

| 采样点 | graphite-p1 | ivory-p1 |
| --- | --- | --- |
| 页面左侧空白 (680,1000) | `#1e1e1e` | `#1e1e1e` |
| 卡片底 (1500,200) | `#252526` | `#252526` |
| 对话日志输入区 (1500,500) | `#2d2d30` | `#2d2d30` |

**证据 3：ivory（浅色）下监视页卡片仍是深色；产测/音频/升级页卡片是浅色（合规样例）。**

| 采样点 | 值 | 来源 |
| --- | --- | --- |
| ivory 监视 日志卡片边框带 (700,1180) | `#252526` | `DebugPanel.cpp:92` |
| ivory 监视 设备卡 (2600,1180) / (1200,1173) | `#242424` | `DebugPanel.cpp:92` + 子控件 |
| ivory 监视 日志区 (1500,800) | `#242424` | `LogView.cpp:66` |
| ivory 产测 卡片 (1000,800) | `#ffffff` | `FactoryPanel.cpp`（合规） |
| ivory 音频 卡片 (1000,300) | `#ffffff` | `AudioPanel.cpp`（启动时合规） |
| ivory MCU升级 卡片 (1200,400) | `#fbfaf7` | `XmodePanel.cpp`（启动时合规） |
| ivory 升级 卡片 (1200,600) | `#ffffff` | `UpgradePanel.cpp`（启动时合规） |

---

## 2. 云端页 CloudPage.cpp（页面级 QSS 整块写死，最严重）

外因：`CloudPage::CloudPage` 在 `CloudPage.cpp:525` 调 `setStyleSheet(pageStyleSheet())`，**页面自己带一份 graphite QSS，优先级高于 `ui/theme.qss`**，整棵子树都跟着写死；而且**没有订阅 `Theme::changed`**，切配色后整页不变。
`pageStyleSheet()` 里共 **26 个颜色字面量**（`CloudPage.cpp:125-149`）。

> 定位锚点（该文件正在被并行拆分，行号会漂移，改前先 `grep -n` 这几个串）：
> `pageStyleSheet()`、`kStatusColorIdle`、`#cloudPage { background-color:`、`setStyleSheet(pageStyleSheet())`。

| # | file:line | 当前值 | 判定 | 建议 token |
| --- | --- | --- | --- | --- |
| 1 | `ui/pages/cloud/CloudPage.cpp:91` | `kStatusColorIdle = "#6e6e6e"` | A | `faint` |
| 2 | `ui/pages/cloud/CloudPage.cpp:92` | `kStatusColorOk = "#4ec9b0"` | A | `ok` |
| 3 | `ui/pages/cloud/CloudPage.cpp:93` | `kStatusColorBusy = "#d7ba7d"` | A | `warn` |
| 4 | `ui/pages/cloud/CloudPage.cpp:94` | `kStatusColorError = "#f48771"` | A | `danger` |
| 5 | `ui/pages/cloud/CloudPage.cpp:128` | `#cloudPage { background-color: #1e1e1e; }` | A | `bg` |
| 6 | `ui/pages/cloud/CloudPage.cpp:130` | 四张卡 `background-color: #252526; border: 1px solid #3c3c3c;` | A | `card` / `border` |
| 7 | `ui/pages/cloud/CloudPage.cpp:131` | `#cloudCardTitle { color: #ffffff; }` | A | `text` |
| 8 | `ui/pages/cloud/CloudPage.cpp:132` | `#cloudHint,… { color: #a0a0a0; }` | A | `muted` |
| 9 | `ui/pages/cloud/CloudPage.cpp:133` | `#cloudLinkPill { color: #a0a0a0; }` | A | `muted` |
| 10 | `ui/pages/cloud/CloudPage.cpp:135` | 输入框 `bg #2d2d30; color #d4d4d4; border #3c3c3c` | A | `elevated` / `text` / `border` |
| 11 | `ui/pages/cloud/CloudPage.cpp:136` | `selection-background-color: #04395e;` | A | `select`（或 `accent_soft`） |
| 12 | `ui/pages/cloud/CloudPage.cpp:137` | 对话输入框 `border: 1px solid #1177bb;` | A | `accent` |
| 13 | `ui/pages/cloud/CloudPage.cpp:138` | 按钮 `bg #2d2d30; color #d4d4d4; border #3c3c3c` | A | `elevated` / `text` / `border` |
| 14 | `ui/pages/cloud/CloudPage.cpp:140` | `QPushButton:hover { background-color: #37373d; }` | A | `border`（或 `nav_active`） |
| 15 | `ui/pages/cloud/CloudPage.cpp:141` | `:checked { bg #04395e; color #ffffff; }` | A | `accent_soft` / `accent_text` |
| 16 | `ui/pages/cloud/CloudPage.cpp:142` | `#cloudSendButton { bg #0e639c; color #ffffff; }` | A | `accent` / `accent_fg` |
| 17 | `ui/pages/cloud/CloudPage.cpp:143` | `#cloudClearBotIdButton { bg #5a1d1d; color #f48771; }` | A | `danger_soft` / `danger` |
| 18 | `ui/pages/cloud/CloudPage.cpp:146` | `QTabBar::tab { color: #a0a0a0; }` | A | `muted` |
| 19 | `ui/pages/cloud/CloudPage.cpp:148` | `tab:selected { color: #ffffff; bg #04395e; }` | A | `accent_text` / `accent_soft` |
| 20 | `ui/pages/cloud/CloudPage.cpp:149` | `#cloudStatusBar { bg #252526; border-top #3c3c3c; }` | A | `panel` / `border` |
| 21 | `ui/pages/cloud/CloudPage.cpp:199-214` | 状态圆点按 4 个常量 `setStyleSheet("background-color: %1")` | A+B | 同上 1-4 的 4 个 token，并在 `changed()` 后按当前 tone 回填 |
| 22 | `ui/pages/cloud/CloudPage.cpp:525` | `setStyleSheet(pageStyleSheet())` 构造期调一次，无 `Theme::changed` 订阅 | B | 抽 `applyTheme()`，构造 + `changed` 各调一次；或直接删掉整块改用 `ui/theme.qss` 的 `#cloudPage/#cloudCard` 规则 |

> 备注：`CloudPage` 里**完全没有 include `widgets/theme.h`**（`ui/pages/cloud/*.cpp` 中只有注释提到 theme），是六个页面里唯一一个没接主题系统的。

---

## 3. 监视页 LogView.cpp（日志区 10 套配色恒为深色）

根因：`LogView::Impl::buildUi` 在 `LogView.cpp:253` 用 `logStyleSheet()` 给整个 LogView 挂样式，`#logText` 的底色/前景/选中色都是字面量，**覆盖了 `ui/theme.qss:206-211` 里已经写好的 `QPlainTextEdit#logText { background-color: {{terminal_bg}} }`**。
等级色还来自 `core/model/log_buffer.cpp:19-25` 的固定表，`LogView.cpp:174/464` 直接用它，10 套配色共用同一套“深色底配色”。

| # | file:line | 当前值 | 判定 | 建议 token |
| --- | --- | --- | --- | --- |
| 1 | `ui/pages/serial/LogView.cpp:66` | `kLogBackground = "#242424"` | A | `terminal_bg` |
| 2 | `ui/pages/serial/LogView.cpp:67` | `kLogForeground = "#d7e8ee"` | A | `text` |
| 3 | `ui/pages/serial/LogView.cpp:68` | `kSearchBackground = "#3a3a1f"` | A | `select`（或按深浅各给一套） |
| 4 | `ui/pages/serial/LogView.cpp:70` | `kDroppedColor = "#ff8585"` | A | `danger` |
| 5 | `ui/pages/serial/LogView.cpp:72-73` | 9 个高亮槽 `#ffd54f…#64b5f6` | A | `widgets::theme::highlightColor(1..9)`（`theme.h:76` 已有按深浅两套的表） |
| 6 | `ui/pages/serial/LogView.cpp:75` | `kHighlightForeground = "#000000"` | D | 保留（彩底反色文字，语义色） |
| 7 | `ui/pages/serial/LogView.cpp:159` | `#logText { border: 1px solid #3f4448; }` | A | `border_soft` |
| 8 | `ui/pages/serial/LogView.cpp:160` | `selection-background-color: #2d6f8f; selection-color: #ffffff;` | A | `select` / `accent_fg` |
| 9 | `ui/pages/serial/LogView.cpp:161` | `#logEmptyHint { color: #9ab2bd; }` | A | `muted` |
| 10 | `ui/pages/serial/LogView.cpp:162` | `#logPausedLabel { color: #ffc06e; }` | A | `warn` |
| 11 | `ui/pages/serial/LogView.cpp:163` | `#logMatchLabel, #logCountLabel { color: #9ab2bd; }` | A | `muted` |
| 12 | `ui/pages/serial/LogView.cpp:174` | 等级复选框 `color: joytool::levelColor(level)`（深色表） | A+B | `widgets::theme::levelColor(levelLetter)` |
| 13 | `ui/pages/serial/LogView.cpp:253` | `view->setStyleSheet(logStyleSheet())` 只调一次，无 `changed` 订阅 | B | 抽出 `applyTheme()` + `Theme::changed` |
| 14 | `ui/pages/serial/LogView.cpp:402` | 淘汰计数 `color: #ff8585` | A | `getColor("danger")` |
| 15 | `ui/pages/serial/LogView.cpp:464` | 每行 `QTextCharFormat::setForeground(joytool::levelColor(...))` | A | `widgets::theme::levelColor(...)`；切配色后重建文档格式 |
| 16 | `ui/pages/serial/LogView.cpp:528` | 搜索命中 `ExtraSelection` 底色 `#3a3a1f` | A | `getColor("select")` |
| 17 | `core/model/log_buffer.cpp:19-25`（数据源，只读引用） | `#b5bcc2 / #9cc9ff / #8ae68a / #ffc06e / #ff8585 / #ededed / #f6e27a` | A | 不在本任务改 `core/`；由 LogView 换用 `widgets::theme::levelColor` 即可解除依赖 |

**对比度实测**（浅色 `#ffffff` 卡底，WCAG 公式）：

| 前景 | 比值 | 说明 |
| --- | --- | --- |
| `#ededed`（RAW 深色表） | **1.17:1** | 几乎不可见 |
| `#8ae68a`（INFO） | **1.53:1** | 远低于 4.5:1 |
| `#ffc06e`（WARN） | **1.61:1** | 同上 |
| `#ff8585`（ERROR） | **2.35:1** | 同上 |
| `#2f7d51`（`levelColor("I")` 浅色表） | **5.03:1** | 换 token 后达标 |
| `#8a6100`（`levelColor("W")`） | **5.54:1** | 达标 |
| `#b3374a`（`levelColor("E")`） | **5.90:1** | 达标 |

---

## 4. 监视页 DebugPanel.cpp（卡框写死深色，浅色下发黑）

| # | file:line | 当前值 | 判定 | 建议 token |
| --- | --- | --- | --- | --- |
| 1 | `ui/pages/serial/DebugPanel.cpp:92-93` | `QFrame#deviceCard, QFrame#logCard { background-color: #252526; border-radius: 8px; }`，构造期调一次、无 `Theme::changed` 订阅 | A+B | 改用 `widgets::Card`（`controls.cpp:573` 已按 token 自绘并订阅）或抽 `applyTheme()` 换 `card`/`border_soft` |

> 现象：ivory/paper/mist/sand 下监视页整块日志卡与底部设备卡仍是 graphite `#252526`，卡片里的 `QLineEdit` 又是浅色 `#f6f4f0`（`ui/theme.qss:172`），形成“深底浅框”的割裂感（截图 `D:\tmp\theme-ivory.png`）。

---

## 5. 音频页 AudioPanel.cpp（22 处构造期写死 + 自绘未订阅）

这些调用**取的是 token，值本身没错**，但都只在构造函数里执行一次；`AudioPanel` 没有 `connect(Theme::changed, …)`，所以在配色菜单里切配色后，标签颜色/滚动区底色不跟着变（B 类）。启动时用 `--theme` 指定的配色则是对的（截图 `theme-ivory-v2.png` 显示正常）。

| # | file:line | 作用对象 | 判定 | 建议 token（现值即此 token） |
| --- | --- | --- | --- | --- |
| 1 | `ui/pages/serial/AudioPanel.cpp:1986-1988` | `m_audioScroll` 背景 | B | `bg` |
| 2 | `ui/pages/serial/AudioPanel.cpp:2023-2025` | 音量数值标签 | B | `accent` |
| 3 | `ui/pages/serial/AudioPanel.cpp:2032-2034` | 音量说明 | B | `muted` |
| 4 | `ui/pages/serial/AudioPanel.cpp:2069-2071` | 增益说明 | B | `muted` |
| 5 | `ui/pages/serial/AudioPanel.cpp:2112-2114` | 灵敏度说明 | B | `muted` |
| 6 | `ui/pages/serial/AudioPanel.cpp:2139-2141` | `m_sensStateLabel` | B | `muted` |
| 7 | `ui/pages/serial/AudioPanel.cpp:2149-2151` | `m_sensActualLabel` | B | `muted` |
| 8 | `ui/pages/serial/AudioPanel.cpp:2191-2193` | `m_recordWifiLabel` | B | `muted` |
| 9 | `ui/pages/serial/AudioPanel.cpp:2197-2199` | 设备 IP 说明 | B | `muted` |
| 10 | `ui/pages/serial/AudioPanel.cpp:2222-2224` | 录音模式说明 | B | `muted` |
| 11 | `ui/pages/serial/AudioPanel.cpp:2263-2265` | `m_recordStateLabel` | B | `accent` |
| 12 | `ui/pages/serial/AudioPanel.cpp:2290-2292` | `m_playFileLabel` | B | `muted` |
| 13 | `ui/pages/serial/AudioPanel.cpp:2331-2333` | 曲线类型说明 | B | `muted` |
| 14 | `ui/pages/serial/AudioPanel.cpp:2349-2351` | `m_curveStateLabel` | B | `muted` |
| 15 | `ui/pages/serial/AudioPanel.cpp:2384-2386` | 默认曲线说明 | B | `muted` |
| 16 | `ui/pages/serial/AudioPanel.cpp:2449-2451` | 曲线参数名 | B | `muted` |
| 17 | `ui/pages/serial/AudioPanel.cpp:2492-2494` | 曲线预览轴说明 | B | `faint` |
| 18 | `ui/pages/serial/AudioPanel.cpp:2583-2585` | 状态行名称列 | B | `muted` |
| 19 | `ui/pages/serial/AudioPanel.cpp:2593-2595` | 状态行数值列 | B | `text` |
| 20 | `ui/pages/serial/AudioPanel.cpp:2610-2612` | 指标行名称列 | B | `muted` |
| 21 | `ui/pages/serial/AudioPanel.cpp:2636-2639` | 只读 `QPlainTextEdit` 底/字 | B | `card` / `text` |
| 22 | `ui/pages/serial/AudioPanel.cpp:2658-2660` | 滑条数值 | B | `accent` |

自绘部分（C 类）：

| # | file:line | 现状 | 判定 | 建议 |
| --- | --- | --- | --- | --- |
| 23 | `ui/pages/serial/AudioPanel.cpp:232-379`（`CurveCanvas`，取值点 265/269/316/317/336/349） | `paintEvent` 每次重绘都读 `terminal_bg/warn/muted/border_soft/accent`，**构造函数 235-248 没有订阅 `Theme::changed`** | C | 构造里 `connect(Theme::changed, this, [this]{ update(); })`（或复用 `controls.cpp:32` 的 `repaintOnThemeChange`）。注：审计后音频 owner 正在把本类拆成 `ui/pages/serial/AudioCurveCanvas.cpp`（审计时还未提交），t17 两个文件都要看 |

---

## 6. 升级页 UpgradePanel.cpp（自认“切主题不重取”）

`paintColor()` 的注释自己写明了缺陷（`UpgradePanel.cpp:75`：“切主题不重取”）。该页没有订阅 `Theme::changed`。

| # | file:line | 作用对象 | 判定 | 建议 token |
| --- | --- | --- | --- | --- |
| 0 | `ui/pages/serial/UpgradePanel.cpp:76-79` | `paintColor()` 统一入口（唯一修点） | B | 保留函数，补 `Theme::changed` → 重放 `m_stepRoles`/`m_statusLabel`/`m_fileLabel` 的 token |
| 1 | `ui/pages/serial/UpgradePanel.cpp:248` | `m_statusLabel` | B | `muted` |
| 2 | `ui/pages/serial/UpgradePanel.cpp:250` | 完成提示 | B | `faint` |
| 3 | `ui/pages/serial/UpgradePanel.cpp:270` | “需要先连接”提示 | B | `warn` |
| 4 | `ui/pages/serial/UpgradePanel.cpp:273` | 工具说明 | B | `faint` |
| 5 | `ui/pages/serial/UpgradePanel.cpp:294` | `m_fileLabel`（未选文件） | B | `muted` |
| 6 | `ui/pages/serial/UpgradePanel.cpp:323` | 进度行 `PC→US673` | B | `muted` |
| 7 | `ui/pages/serial/UpgradePanel.cpp:773` | `m_fileLabel` 回到未选态 | B | `muted` |
| 8 | `ui/pages/serial/UpgradePanel.cpp:777` | `m_fileLabel` 选中固件态 | B | `text` |

---

## 7. MCU 升级页 XmodePanel / XmodePanelFaults

| # | file:line | 当前值 | 判定 | 建议 token |
| --- | --- | --- | --- | --- |
| 1 | `ui/pages/serial/XmodePanel.cpp:693-694` | 端口状态“未打开” `color:<muted>`，按状态变化时重设，**不订阅 `Theme::changed`** | B | `muted`（补订阅） |
| 2 | `ui/pages/serial/XmodePanel.cpp:698-699` | 端口状态“已打开…” `color:<ok>` | B | `ok`（补订阅） |
| 3 | `ui/pages/serial/XmodePanelFaults.cpp:135-136` | 接收日志 `appendHtml("<span style=\"color:%1\">")`，颜色在**追加时**由 `logColor()` 取 token 后烧进 HTML | B（已写入的历史行不随配色变） | 保留追加取色，补 `Theme::changed` 后按 token 重建日志 HTML（或改用 `QTextCharFormat` + 重新上色） |

> `logColor()`（`XmodePanelFaults.cpp:26-40`）取的是 `theme::levelColor("I"/"W"/"E")` 与 `monColor()`，**取色方式正确**，只是历史行不会回填。

> 升级页表里的“0 号”是统一修点 `paintColor()`，不计入站点数；1-8 才是 8 个取色站点。

---

## 8. 逐页汇总（谁干净、谁要改）

| 页面/文件 | 残留站点 | A 静态 | B/C 运行时 | 订阅 `Theme::changed` |
| --- | --- | --- | --- | --- |
| 云端页 `ui/pages/cloud/CloudPage.cpp` | 22 | 21 | 1 | **否** |
| 监视页 `ui/pages/serial/LogView.cpp` | 17 | 14 | 3 | **否** |
| 监视页 `ui/pages/serial/DebugPanel.cpp` | 1 | 1 | （并入同一条） | **否** |
| 音频页 `ui/pages/serial/AudioPanel.cpp` | 23 | 0 | 23 | **否** |
| 升级页 `ui/pages/serial/UpgradePanel.cpp` | 8 | 0 | 8 | **否** |
| MCU 升级 `ui/pages/serial/XmodePanel.cpp` | 2 | 0 | 2 | **否** |
| MCU 升级 `ui/pages/serial/XmodePanelFaults.cpp` | 1 | 0 | 1 | **否** |
| 产测页 `ui/pages/serial/FactoryPanel.cpp` | **0** | 0 | 0 | **是**（`FactoryPanel.cpp:645-646` → `refreshColors()` 1297-1306） |
| 串口页外壳 `SerialPage.cpp` | 0 | 0 | 0 | 不需要（无自绘/无颜色） |
| 连接条 `ConnectionBar.cpp` / 发送面板 `SendPanel.cpp` / 命令表 `CommandTablePanel.cpp` | 0 | 0 | 0 | 不需要（全走 `ui/theme.qss`） |
| 应用外壳 `app/MainWindow.cpp` | 0 | 0 | 0 | 不需要（标题栏深浅已按 `mode()` 处理） |
| 公共控件 `ui/widgets/controls.cpp` / `nav_bar.cpp` | 0 | 0 | 0 | 是（构造即订阅，见 `controls.cpp:32-36`、`nav_bar.cpp:70/194/338/476/532`） |
| **合计** | **74** | **36** | **38** | 6 个页面缺失 |

计数口径：一个“站点”= 一处独立 file:line（同一个 QSS 块里的多个字面量算一行，明细见各表“当前值”列）。
74 里含 LogView 表第 17 行的 `core/model/log_buffer.cpp` 数据源引用 1 条（页面内 73 条），以及升级页“0 号”统一入口不计；
页面内 73 条按页分布：云端 22 / 监视 LogView 16 / Debug 1 / 音频 23 / 升级 8 / MCU 升级 3。

---

## 9. QSS 覆盖不到的地方（画笔 / 图表 / 文本文档 / 图标色）

`ui/theme.qss` 只能管控件级的 `background-color/color`，下面这些位置必须由 C++ 显式处理，t17 别指望改 QSS 就完事：

| 类别 | 位置 | 现状 | t17 要做 |
| --- | --- | --- | --- |
| 逐行文本色（`QTextCharFormat`） | `LogView.cpp:463-465` | 追加时把等级色烧进文档格式 | 切配色后遍历文档块重设格式，或改为 `QTextCharFormat` 用 `QPalette::Text` 动态调色板 |
| 搜索命中底色（`ExtraSelection`） | `LogView.cpp:522-535`（取色点 528） | 每次重建选中区时读 `kSearchBackground` | 换成 token；`Theme::changed` 后重建选中区 |
| HTML 内联色（`appendHtml`） | `XmodePanelFaults.cpp:135-136` | 颜色烧进 HTML span | 切配色后重刷日志框（`m_logView->clear()` + 重放文本，或存 `<level,text>` 列表重渲染） |
| 只读 `QPlainTextEdit` 内联样式 | `AudioPanel.cpp:2636-2639` | 构造期 `card/text` | 抽 `applyTheme()` + 订阅 |
| 状态圆点（自绘色块走 QSS） | `CloudPage.cpp:214`（原 212，会随拆分漂移；锚点 `m_statusDot->setStyleSheet`） | 每次状态变化用 4 个写死常量 | 换 4 个 token + 订阅后按当前 tone 回填 |
| 折线/网格/刻度（`painter`） | `AudioPanel.cpp:265/269/316/317/336/349` | 每次重绘读 token（值对），但无订阅 | 补 `connect(Theme::changed → update())` |
| 高亮 9 色槽 | `LogView.cpp:72-73` | 固定 9 色 | 用 `theme::highlightColor(slot)`，深浅两套已现成 |
| 等级色数据源 | `core/model/log_buffer.cpp:19-25` | 一份深色表给 10 套配色用 | 页面侧改用 `theme::levelColor`，不动 core（`core/` 由别人所有） |
| 公共控件画笔 | `controls.cpp:209/303/544/573/626/670`、`nav_bar.cpp:131/247/389/556` | 全部一色一 token 且构造订阅 | 已合规，保持 |

---

## 10. 给 t17 的修改顺序（按严重度，前 5 条最严重）

| 顺序 | 位置 | 现象 | 验收方法 |
| --- | --- | --- | --- |
| 1 | `CloudPage.cpp:125-149, 525`（26 个字面量） | 4 套浅色下整页仍是 graphite：`ivory-p1` 与 `graphite-p1` 像素完全相同（`#1e1e1e/#252526/#2d2d30`） | 改后用 `-Theme ivory -Page 1` 截图，采样 (680,1000) 应等于 `#f4f2ee`，(1500,200) 应等于 `#ffffff` |
| 2 | `LogView.cpp:66, 159-163, 253` | 10 套配色下日志区恒为 `#242424`，压过 `theme.qss:206-211` 的 `terminal_bg` | 改后采样 (1500,800)：graphite 应 `#1e1e1e`、ivory 应 `#ffffff` |
| 3 | `DebugPanel.cpp:92-93` | 浅色下日志卡/设备卡 `#252526`，卡片内输入框却是浅色 | 改后 ivory 采样 (700,1180)/(2600,1180) 应为 `#ffffff/#fbfaf7` 系 |
| 4 | `LogView.cpp:174, 464` + `core/model/log_buffer.cpp:19-25` | 等级色用深色表压在浅色底，实测对比度 1.17–2.35:1（应 ≥4.5） | 改后 `levelColor("I/W/E")` 对比度应按 `theme.cpp:136-139` 的浅色表达标（5.03/5.54/5.90） |
| 5 | `AudioPanel.cpp:1986…2658`（22 处）+ `CurveCanvas` 未订阅 | 运行时切配色后音频页标签/滚动区/图表不换色 | 新增 GUI 用例：`Theme::setPalette("ivory")` 后断言 `m_volumeValueLabel->styleSheet()` 含 ivory 的 accent（`#111111`）而不是 graphite 的 `#0e639c` |
| 6 | `UpgradePanel.cpp:76-79/248…777` | 切配色后提示文字保持旧色 | 同上，切色后断言 `m_statusLabel` 颜色 = `ivory.muted` |
| 7 | `XmodePanel.cpp:693-699`、`XmodePanelFaults.cpp:135` | 端口状态标签与历史日志行不换色 | 切色后断言 `m_portStateLabel` 颜色与日志首行 HTML 颜色 |
| 8 | `LogView.cpp:72-73, 68, 75, 160, 528` | 高亮槽/搜索命中在浅色下对比度不足 | 用 `theme::highlightColor()` 取色，肉眼比对 `-Theme sand` 截图 |

**可复用样板**：`FactoryPanel`（`FactoryPanel.cpp:645-646` + `refreshColors()` 1297-1306）已经把“构造取一次 + `changed` 后重放”做对了，其余页面照抄这个形状即可；`QSS` 里 `#logText` 的 token 规则（`ui/theme.qss:206-211`）可以直接复用，不需要另写一份。

---

## 11. 限制与未验证项

1. **运行时切换配色没有截图**：`run.ps1` 只支持启动期 `--theme`（`app/main.cpp:107` 只切页/子页，不切配色），配色菜单要人工点。B/C 类缺陷由代码静态证明（`setStyleSheet` 只在构造期调用 + 全库 `Theme::changed` 连接点只有 `controls.cpp`/`nav_bar.cpp`/`FactoryPanel.cpp` 三处，见第 8 节表），**未在运行态复现**。
2. **`CloudPage.cpp` 行号随时漂移**：审计快照 11:37（sha256 `01954D3D0D67`，apply 站点 `CloudPage.cpp:525`；`pageStyleSheet()` 块 125-149；状态常量 91-94；状态圆点 199-214），之后云端 owner 仍在拆分 `CloudPage{Synth,Ui,Events}.cpp`；t17 先 `grep -n` 文档给的锚点串再改。
3. **其余 7 套配色只截了首页**（按任务要求），逐页只做了 graphite + ivory；paper/mist/sand 的子页未逐张截图，但残留与配色无关（A 类像素恒定，见 1.3 证据 1），不影响结论。
4. **审计后仍在动的文件**：音频页 `CurveCanvas` 正在拆到 `ui/pages/serial/AudioCurveCanvas.cpp`（11:38 新建、未提交），云端页仍在拆 `CloudPage{Ui,Synth,Events}.cpp`（已拆到 11:36 版本）。这两处的行号以“锚点串”为准。
5. **本次未改任何源码**：`git status --short` 里本目录只有 `?? docs/gate3-evidence/theme-audit.md` 这一条是本任务产生的（其余 M/?? 条目属于其它并行 owner 的在写文件）。
