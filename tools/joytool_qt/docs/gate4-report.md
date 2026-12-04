# JOYTOOL Qt6 重写 · Gate 3 收口报告

## 一句话结论

三个页面（串口助手五子页 + 云端 JOYINSIDE）、577 条基线全部有判定与证据指针；
`ctest` 40 个测试可执行文件全绿；打包产物在无 Qt 环境的机器上实测可运行。
真机项（64 条）尚未执行，清单与步骤见 `docs/gate4/manual-checklist.md`。

## 门禁链条（同轮证据）

| 环节 | 结果 | 证据 |
|---|---|---|
| 构建 | `构建完成：build\joytool_qt.exe` | `scripts\build.ps1`（Release + ccache） |
| 全量测试 | `100% tests passed out of 40` | `ctest --test-dir build` |
| 逐页截图 | 12 张（graphite/ivory × 5 子页 + 云端） | `D:\tmp\final-<配色>-*.png`、`D:\tmp\wave2-*.png` |
| 打包 | 46 个文件 / 83 MB，脱离开发环境可跑 | `scripts\deploy.ps1`；`D:\tmp\joytool-dist`，PATH 仅 system32 时自检 `qt=6.12.1 / window=2560x1369 / ports=1` |
| 独立验收 | 两波、129 + 455 条判定，阻断 0 | `docs/gate3-evidence/wave1.md`、`wave2.md` |
| 签字表 | 577 行一条不少、编号连续 | `docs/gate4/signoff-matrix.md` |

## 证据索引（都在仓库里）

| 文件 | 用途 |
|---|---|
| `docs/feature-baseline.md` | 唯一功能契约，577 条五列 |
| `docs/gate4/signoff-matrix.md` | 577 条逐行三态 + 证据指针 + 统计 |
| `docs/gate4/manual-checklist.md` | 64 条真机必验（前置/步骤/预期/危险标注）+ 反向证据表 |
| `docs/gate3-evidence/wave1.md` | 第一波独立验收（监视页 + 日志视图） |
| `docs/gate3-evidence/wave2.md` | 第二波独立验收（其余五块 + 云端 + 主题），含唯一「未通过」FB-166 |
| `docs/gate3-evidence/theme-audit.md` | 74 处主题残留审计（file:line + token 建议） |
| `docs/gate3-evidence/theme-final.md` | 主题终检（72 清 / 2 等价 / 0 残留，20 张截图） |
| `docs/gate3-evidence/suspected-defects.md` | 18 条疑似缺陷核对（A 复刻 12 / B 未完全复刻 5 / C 无对应 1） |
| `docs/ownership.md` | 文件所有权、Gate 3 偏差、core 受控扩展记录 |
| `docs/gate3-progress.md` | 逐单元交付与证据表 |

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

1. **FB-166（命令表数据列最小宽 240）**：第二波验收判「未通过」，已派修复任务（t41），未验证前按未通过记账。
2. **FB-480/502（导航块与发送面板联动）**：wave2 判为整块行为缺失，未实现。
3. **真机 64 条**：无板子/无 US673 桥接固件，全部记「未实测」，步骤见 manual-checklist。
4. **播放与播书三件事（FB-435/436/437 与 389/424/432 的播半边）**：本机无可用音频设备，只证帧与分流。
5. **运行期切配色、非 200% DPI、浅色下高亮反色可读性**：未实测（`run.ps1` 只能启动期注入 `--theme`）。

## 复现命令

```powershell
# 构建（Release，写 tools/joytool_qt/build）
& D:\Work\joyinside-esp32s3-tk\tools\joytool_qt\scripts\build.ps1
# 全量测试（40 个可执行）
$env:PATH="C:\msys64\ucrt64\bin;$env:PATH"
ctest --test-dir D:\Work\joyinside-esp32s3-tk\tools\joytool_qt\build --output-on-failure
# 逐页截图（含配色）
& ...\scripts\run.ps1 -Screenshot D:\tmp\x.png -View 0..4 -Page 0..1 -Theme graphite|ivory
# 打包（windeployqt）
& ...\scripts\deploy.ps1 -Target D:\tmp\joytool-dist
```
