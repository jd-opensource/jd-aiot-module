# JOYTOOL · 设备调试中心

串口助手 + JOYINSIDE 连云模拟器 二合一工具。原 `serial_monitor` 与 `cloud_sim` 两个工具融合为一个应用，重做了 UI 与日志渲染引擎。

## 功能

- **串口助手**：自动识别 ESP32 原生 USB 口、断线重连、日志监视（等级过滤/搜索/仅匹配/暂停/清屏）、命令快捷发送、循环发送、编译/烧录、产测、音频控制、MCU XModem 升级、US673 透传升级。
- **JOYINSIDE**：模拟 ESP32 连接 JOYINSIDE AI 对话云 —— 凭据管理、一键连接（getToken→register→WSS）、文字对话、打断、TTS 合成（单条/批量/试听）、有声书自动播放、对话/原始帧双栏日志。

## 运行

- 双击 `启动JOYTOOL.vbs`（无需控制台窗口，自动定位 pythonw.exe）
- 或命令行：

```powershell
cd joytool
python main.py
```

依赖：`pyserial` `requests` `websocket-client`（pygame 可选，缺失时仅无声音）。

## 打包成独立 EXE（目标机器无需 Python）

双击 `build_exe.bat`（或命令行运行），用 PyInstaller 生成单文件 `dist\JOYTOOL.exe`：

```powershell
cd joytool
build_exe.bat
```

- 只在打包机器上需要 Python + 依赖；生成的 `JOYTOOL.exe` 自带运行时，可在无 Python 环境的电脑直接双击运行。
- 首次运行会在 exe 旁自动生成 `commands.json`（可编辑持久）、`logs\`、`credentials.json`。

## 性能

日志显示用自研 `VirtualLogView`（Canvas 虚拟列表）：数据全量存内存，只渲染视口可见行，追加/滚动/过滤只触达 O(可见行数)。

实测（`serial-20260813-150733.log` 反复加载 162 次 ≈ 100 万行）：

| 操作 | 耗时 |
|---|---|
| 追加 100 万行 | 0.03s |
| 消化入列表 | 0.21s |
| 滚动单帧重绘 | ~5ms |
| 全文搜索 | 0.15s |

## 目录结构

```
joytool/
  main.py           主窗口 + 侧边栏导航 + 状态栏 + 主题切换
  theme.py          深色(默认)/浅色主题 + ttk 样式
  logview.py        VirtualLogView 虚拟日志列表 (性能核心)
  serial_page.py    串口助手页 (监视/产测/音频/MCU/升级 五个子标签)
  cloud_page.py     JOYINSIDE 连云模拟页
  joyinside/        crypto / config / joyinside_client (协议复刻)
  commands.json     命令快捷发送表
```

## 打开日志 (离线回放 / 性能压测)

串口助手页「监视」标签 → 点「打开日志」，可多选、可反复加载同一 `.log` 文件凑百万行验证不卡。
