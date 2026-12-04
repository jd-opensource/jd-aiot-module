# JOYTOOL Qt6 重写 · Gate 4 收口报告

## 一句话结论

577 条基线全部有判定；`ctest` **41 个测试可执行文件全绿**（含新增 `test_shell_share`）；
`FB-480`、`FB-502` 补实现并改判通过；真机 64 条里**能验的 15 条已验（13 通过、3 条部分通过、0 失败）**，
其余 48 条逐条写明缺什么（`docs/gate4/manual-checklist.md` 第 8 节）。
另发现两处真缺陷：「关窗退出码 0xC0000374」与「`SerialPage` 缺 `shutdown()`」（后者本轮已修）。

## 门禁链条（同轮证据，2026-12-04）

| 环节 | 结果 | 证据 |
|---|---|---|
| 构建 | `构建完成：build\joytool_qt.exe` | `scripts\build.ps1`（Release + ccache，13:12 与 14:36 各一次） |
| 全量测试 | `100% tests passed out of 41` | `ctest --test-dir build`；新增 `test_shell_share`（6 用例） |
| 逐页截图 | 6 张（监视/产测/音频/MCU 升级/升级 + 云端，graphite） | `D:\tmp\gate4-final-v0.png` … `v4.png`、`gate4-final-cloud.png` |
| 打包 | `deploy.ps1` 产物可在仅 system32 的 PATH 下启动并自检 | `D:\tmp\joytool-dist`、`D:\tmp\dist-selfcheck.txt` |
| 真机 | COM44（ESP32-S3，VID 0x303A）15 条有结论 | `docs/gate4/manual-checklist.md` 第 8 节；探针产物 `D:\tmp\gate4-device-close\device-evidence.md` |
| 签字表 | 577 行连续，通过—真机 27 条 | `docs/gate4/signoff-matrix.md` |

## 证据索引（都在仓库里）

| 文件 | 用途 |
|---|---|
| `docs/feature-baseline.md` | 唯一功能契约，577 条五列 |
| `docs/gate4/signoff-matrix.md` | 577 条逐行三态 + 证据指针 + 统计 |
| `docs/gate4/manual-checklist.md` | 64 条真机必验 + **第 8 节本轮真机结论与缺项** |
| `docs/gate3-evidence/wave1.md` | 第一波独立验收（监视页 + 日志视图） |
| `docs/gate3-evidence/wave2.md` | 第二波独立验收（其余五块 + 云端 + 主题） |
| `docs/gate3-evidence/theme-audit.md` | 74 处主题残留审计（file:line + token 建议） |
| `docs/gate3-evidence/theme-final.md` | 主题终检（72 清 / 2 等价 / 0 残留，20 张截图） |
| `docs/gate3-evidence/suspected-defects.md` | 18 条疑似缺陷核对（A 复刻 12 / B 未完全复刻 5 / C 无对应 1） |
| `docs/ownership.md` | 文件所有权、core 受控扩展记录、构建坑 |
| `docs/gate3-progress.md` | 逐单元交付与证据表 |
| `tests/manual/gate4_probe.cpp` | 真机验收探针（dev-only，不进 ctest，见下方复现命令） |

## 经裁决的偏离（相对「原行为复刻」）

| 编号 | 处置 | 理由 |
|---|---|---|
| FB-040 | 修（补齐） | 掉线后临时 16k WAV 留到进程退出才删，属资源泄漏；改为掉线即删，用户可见行为不变 |
| FB-411 | 修 | 合成参数非数字经 `toDouble()` 静默变 0.0 下发会真实清零设备音量；改为中断 + 点名字段提示 |
| FB-042 | 修 | 连接失败后 `m_connecting` 未复位会让再次连接被静默拒绝，属实际功能缺陷 |
| FB-467 | 不复刻 | `qBound(1,slot,9)`，源码边界更宽但会越界取色；已在 `theme.h` 注明 |
| FB-570 | 不适用 | Qt 无 Tk「控件无 text / TclError」概念 |
| FB-471/473 | 不复刻 | Python 侧 `theme.F` 是死代码，无读取点 |

## 已知未闭环项（交付时必须说明）

1. **关窗退出码异常（已修一处，另有一处待定位）**：
   - 已修：`SerialPage` 析构时总线比子页先死，`AudioPanel::~AudioPanel()` → `AudioRecordController::shutdown()` →
     `SerialBus::isOpen()` 踩已释放的 `Impl`（gdb 栈实证）。现改为析构里先删 `m_views` 再删总线，
     并加 `test_shell_share::destroyPageKeepsBusAliveForPanels` 守顺序。
   - 仍存：约一半概率关窗后退出码 `0xC0000374`。gdb 栈显示崩在 `MainWindow::~MainWindow`
     销毁 `QHash<QString, QWidget*> m_builtPages` 的节点字符串（堆块头损坏）；关窗时
     `HeapValidate(GetProcessHeap())` 连续 5 次均为有效，说明损坏发生在关窗之后
     （hide / quit / deleteLater 或 `~MainWindow` 内），不是运行期。
   - 复现：启动 `build\joytool_qt.exe` → 等 3 秒 → `taskkill /PID <pid>`（等同点 ×）→ 查退出码。
     HEAD `fbbabcd5` 同样复现（`0xC0000005`）。
   - 为什么没修完：本机 GCC/MinGW 没有 ASAN/UBSan 运行时（`libasan` 不存在），clang 包也不带
     sanitizer 运行库，且无管理员权限开 PageHeap；需要换带 ASAN 的构建或装 Application Verifier
     才能定位写入方。已交人裁决。
2. **`SerialPage` 原本没有 `shutdown()`**：主窗口按方法名调 `shutdown()` 但串口页没实现，
   关窗时不停监视、不释放端口；本轮已补 `SerialPage::shutdown()`（`public slots`，停循环 + 停监视）
   并加 `test_shell_share::shutdownStopsMonitor`。**仍未接**：XMODEM 第二路串口、录音会话的关窗收尾
   （缺 `XmodePanel`/`AudioPanel` 的公开关闭入口）。
3. **`test_xmode_panel` 偶发红（已修）**：原用例用固定 `QTest::qWait(60)` 等 20ms 一拍的 XMODEM 状态机，
   机器忙时只跑 1~2 拍就断言，随机红（HEAD 连跑 5 次 3 次失败）。现改为等条件：
   `completeHandshake` 等到故障按钮可点、`feedAndWait` 等到字节被读走再放一拍；改后连跑 12 次全绿。
4. **真机 48 条未实测**：全部为「缺 US673 固件/音频设备/第二路串口/云端凭据/物理拔插」，
   逐条原因见 `docs/gate4/manual-checklist.md` 8.2。
5. **播放与播书三件事（FB-435/436/437 与 389/424/432 的播半边）**：本机无可用音频设备，只证帧与分流。
6. **运行期切配色、非 200% DPI、浅色下高亮反色可读性**：本轮真机补了「运行期切 10 套配色」，
   剩余两项仍未实测（`run.ps1` 只能启动期注入 `--theme`）。

## 复现命令

```powershell
# 构建（Release，写 tools/joytool_qt/build）
& D:\Work\joyinside-esp32s3-tk\tools\joytool_qt\scripts\build.ps1
# 全量测试（41 个可执行）
$env:PATH="C:\msys64\ucrt64\bin;$env:PATH"
ctest --test-dir D:\Work\joyinside-esp32s3-tk\tools\joytool_qt\build --output-on-failure
# 逐页截图（含配色）
& ...\scripts\run.ps1 -Screenshot D:\tmp\x.png -View 0..4 -Page 0..1 -Theme graphite|ivory
# 打包（windeployqt）
& ...\scripts\deploy.ps1 -Target D:\tmp\joytool-dist
# 真机验收探针（dev-only，不进 ctest；会占用 COM44）
& ...\build\gate4_probe.exe --port COM44 --out D:\tmp\gate4-device-close
```
