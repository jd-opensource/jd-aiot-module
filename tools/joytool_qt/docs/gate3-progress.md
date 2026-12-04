# Gate 3 进度与基线勾选总表（lead 维护）

口径：一行一个交付单元；「基线」是 `docs/feature-baseline.md` 的编号区间；「证据」只写可复查的东西
（单测名、截图路径、ctest 结果、真机步骤）。没有证据的行不算通过。

## 交付单元

| 单元 | 基线区间 | owner | 状态 | 证据 |
|---|---|---|---|---|
| 串口页骨架 + SerialBus + 连接控制 + 监视页 + 编译烧录 | FB-001..016、283..287、289 | serial-core | 已交付 | `e3ab0b39`；`wave1.md` 判通过 24／未实测 5／未实现 1（012 见下） |
| 日志视图 LogView | FB-046..067、078..107、116..122 | serial-log | 已交付；050/051/066/079/115 在 t18，108..112/119 在 t16 | `e3ab0b39`；`wave1.md` 通过 41／未实测 7／未实现 13 |
| 设置与主题 + 导航 + 窗口 + 公共控件 | FB-439..470、472、494..512、513..561 等 | serial-panels | 已交付；六页主题适配在 t17 | `0baa4b8f`；`D:\tmp\g3-ivory.png` 暴露浅色残留 |
| 云端 JOYINSIDE 页（第一段 40 条） | FB-380..386、390..401、403..411、414、419..423、425..431 | cloud | 已交付 | `7f6cd2ee`；`D:\tmp\g3-cloud.png`；`test_cloud_page` 18 例 |
| MCU 升级页 XMODE + 六类故障注入 | FB-171..203 | serial-xmode | 已交付 | `21a88416`；`D:\tmp\g3-xmode.png`；`test_xmode_panel` 16 例 |
| 升级页 LOTA + CIAS 分片 | FB-254..268、270..278、280、282 | serial-upgrade | 已交付；269/281 单测不可触发、279 Qt 无对应场景 | `641c273a`；`test_upgrade_panel` 21 例；真机 OTA 未实测 |
| 发送面板 + 命令表 | FB-123..170（48 条） | serial-core（改派） | 进行中 | — |
| 产测页 + 产测流程 | FB-204..253（50 条） | serial-factory | 进行中 | — |
| 音频页 | FB-290..379（90 条） | serial-audio | 进行中 | — |
| 云端补齐 19 条 | FB-388/389/402/415/416/417/424/432/433..438 | cloud | 进行中（t13） | — |
| 跨面板互斥与断开中止 | FB-012、256/257/258/264、288 | serial-core | 排队（t21） | — |

合计 577 条，其中 2 条待确认（FB-408/409）按交接文档 §11 保留「待确认」。

## lead 已完成的准备工作

| 项 | 结论 | 证据 |
|---|---|---|
| M0 页面接入 | MainWindow 用 `pages::SerialPage` / `pages::CloudPage` | 提交 `09ce287e`，截图 `D:\tmp\gate3-lead.png` |
| M0b 接口冻结 | SerialBus / LogView / 七个面板的头文件 + 空壳 | 提交 `c8602298` |
| M0c 界面单测通路 | `ui/` 拆 `joytool_ui` 静态库，`tests/gui/*.cpp` 走 offscreen | 提交 `a8b2d7d7`，ctest 20/20 |
| M0d 取证能力 | `--page` / `--view` 逐页截图；脚本 `-Owner` 分构建目录 | 提交 `8e6054ca`，截图 `D:\tmp\gate3-view4.png` |

## 门禁记录

每收到一批交付跑一次：`build.ps1`（主构建目录）→ `ctest`（全绿，基线 20 个用例）→
`run.ps1 -Screenshot` 逐页截图 → `git diff` 复核 → 提交 → 更新本表与 `ownership.md`。

## 偏差与待办

| 项 | 处置 |
|---|---|
| `core/transport/ws_client` 缺 8 个 JOYINSIDE 上行帧 + 二进制下行字节（Gate 2 缺口） | 批准受控扩展：t12 由 serial-upgrade 单写 `ws_client.{h,cpp}`；云端 19 条由 t13 补 |
| TTS mp3 播放 | 本机没装 QtMultimedia（`C:\msys64\ucrt64\include\qt6` 下无该模块）；t13 用 Win32 `mciSendStringW` 播，失败按 Python「无 pygame」文案降级并记未实现 |
| FB-408/409（云端 pitch/emotion 是否被服务端采纳） | 按交接文档 §11 保留「待确认」，不发散 |

## Gate 4 收口（2026-12-04）

| 项 | 结论 | 证据 |
|---|---|---|
| FB-480 导航自动收起 | 已补实现并改判通过 | `metrics::SIDEBAR_SHARE_MIN_WIDTH=1200` + `canShareSidebarWidth()`；`SerialPage::canShareWithSidebar()`；`MainWindow::sidebarFitsWithSendPanel`；`test_shell_share` 3 用例；提交 `6caefb9` |
| FB-502 展开导航前让发送面板让位 | 已补实现并改判通过 | `SerialPage::setSendPanelVisible(bool)` 返回是否成功；`MainWindow::setSidebarVisible` 放不下先让位、被循环发送拒绝则放弃展开；`test_shell_share` 2 用例；提交 `6caefb9` |
| FB-481 关窗释放资源 | 由「通过（代码）」改「通过—真机」，并补上缺失的 `SerialPage::shutdown()` | `shutdown()`（public slots，停循环 + 停监视）+ `test_shell_share::shutdownStopsMonitor`；真机 M-10 端口立刻可重开 |
| 真机验收 | 64 条里 15 条有结论（13 通过 / 3 部分 / 0 失败），48 条逐条写明缺什么 | `docs/gate4/manual-checklist.md` 第 8 节；探针 `tests/manual/gate4_probe.cpp` |
| 全量测试 | 41 个可执行全绿（新增 `test_shell_share`） | `ctest --test-dir build` |
| 关窗退出码异常 | 已修一处（`SerialPage` 析构顺序 use-after-free），另一处待定位 | gdb 栈：`AudioPanel::~AudioPanel` → `AudioRecordController::shutdown` → 已释放的 `SerialBus`；剩余崩溃在 `~MainWindow` 销毁 `m_builtPages` 哈希节点，需 ASAN/Application Verifier |
| `test_xmode_panel` 偶发红 | 已修（等条件代替固定 60ms），连跑 12 次全绿 | `tests/gui/test_xmode_panel.cpp` 的 `completeHandshake`/`feedAndWait` |
