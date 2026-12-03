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
| `core/protocol/`、`core/transport/`、`core/model/` | Gate 2 | core-protocol / core-transport / core-model | 接口未冻结 | 头文件冻结后写进本表 |
| `tests/` | Gate 2 起 | 与对应模块同 owner | 未开始 | 不许把逻辑抄进测试 |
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

## 阶段记录

| 阶段 | 结论 | 证据 |
|---|---|---|
| Gate 0 复验（2026-12-03 18:01） | 通过 | `scripts/build.ps1` → `ninja: no work to do.`；`run.ps1 -Screenshot -SelfCheck` 退出码 0；`D:\tmp\gate0-recheck.txt`：`qt=6.12.1 / window=1180x740 / ports=1 / port=COM44`；截图 `D:\tmp\gate0-recheck.png`（1770x1110，深色主题、导航两项、状态栏“串口 1 个”） |
| Gate 1 基线（2026-12-03 18:52） | 完成，待人审 | `docs/feature-baseline.md`：577 条、12 类、编号 FB-001..FB-577 连续、每行带 file:line；20 条待确认已核销 18 条，剩 2 条（FB-408/409 云端 pitch/emotion 是否被服务端采纳，无响应可证）；疑似缺陷 18 条；来源 10 份碎片 + 4 份归并分片 |
