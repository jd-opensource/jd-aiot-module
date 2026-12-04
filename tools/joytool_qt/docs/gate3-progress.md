# Gate 3 进度与基线勾选总表（lead 维护）

口径：一行一个交付单元；「基线」是 `docs/feature-baseline.md` 的编号区间；「证据」只写可复查的东西
（单测名、截图路径、ctest 结果、真机步骤）。没有证据的行不算通过。

## 交付单元

| 单元 | 基线区间 | owner | 状态 | 证据 |
|---|---|---|---|---|
| 串口页骨架 + SerialBus + 连接控制 + 监视页 + 编译烧录 | FB-001..016、283..287、289（45 条通过；012/288 待集成；017..045 属别的页） | serial-core | 已交付并提交 | `e3ab0b39`；ctest 27/27；`D:\tmp\gate3-debug.png`；`test_serial_bus` 12 例、`test_serial_page_core` 8 例 |
| 日志视图 LogView | FB-046..122 | serial-log | 已交付并提交；缺 FB-108..112、119（t16 在补） | `e3ab0b39`；`test_log_view` 8 例；`D:\tmp\log-view.png` |
| 发送面板 + 命令表 | FB-123..170（48 条） | serial-core（改派，原 serial-panels 去做 t9） | 进行中 | — |
| 产测页 + 产测流程 | FB-204..253（50 条） | serial-factory | 进行中 | — |
| MCU 升级页 XMODE + 六类故障注入 | FB-171..203（33 条） | serial-xmode | 进行中 | — |
| 升级页 LOTA + CIAS 分片 | FB-254..282（29 条） | serial-upgrade | 进行中 | — |
| 音频页 | FB-290..379（90 条） | serial-audio | 进行中 | — |
| 云端 JOYINSIDE 页 | FB-380..438（59 条） | cloud | 进行中（40 条本波，19 条等 t13） | — |
| 设置与主题 + 窗口与交互 + 公共控件 | FB-439..577（139 条） | serial-panels（轮转） | 进行中 | — |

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

