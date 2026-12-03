# Gate 0 报告：工具链验证 + 空窗口

日期：2026-12-03　分支：`S3-2-Master`

## 交付物
- 工程骨架：`tools/joytool_qt/`（CMakeLists.txt、app/main.cpp、app/MainWindow.*、ui/theme.qss、scripts/）
- 截图：`docs/gate0-shell.png`（1180x740 逻辑尺寸，150% 缩放下 1770x1110）
- 自检报告：`tools/joytool_qt/build/gate0-selfcheck.txt`（构建产物，不入库）
- 环境说明：`docs/environment.md`

## 验证项
| 项 | 结果 | 证据 |
|---|---|---|
| 工具链可用 | 通过 | Qt 6.12.1 / GCC 16.2.0 / CMake 4.5.1 / Ninja 1.13.2，编译日志 `[7/7] Linking CXX executable joytool_qt.exe` |
| 空窗口能起 | 通过 | 截图 `docs/gate0-shell.png`；自检 `window=1180x740` |
| 主题生效 | 通过 | 截图取色：导航区 `#252526`、页面区 `#1E1E1E`、选中行 `#04395E`、状态栏 `#252526`，与 `ui/theme.qss` 一致 |
| QSerialPortInfo 枚举真实串口 | 通过 | 自检 `ports=1 / port=COM44 desc=USB 串行设备` |
| 能截图 | 通过 | `--screenshot` 退出码 0，图片 18.7KB |
| 打开串口并收 100 字节 | **未做** | 需要板子在跑；本轮按用户要求只到「环境 + 空窗口」 |
| ESP32 工程不受影响 | 通过 | 装完环境后在仓库根 `idf.py build` → `Project build complete.`；IDF 的 cmake/ninja 仍解析到 `C:\Espressif\tools` |

## 未做/未确认
- 「打开串口收 100 字节」这一项 Gate 0 尚未验证，需占用 COM44 实测；会干扰正在跑的串口监视器，留到下一步单独做。
- 本机缩放 150%，125% 与 100% 缩放下未验证布局（交接文档要求三个比例都验，放在各页实现阶段做）。

## 回滚方式
删除 `tools/joytool_qt/` 即可，未改仓库其他文件、未改系统环境。
