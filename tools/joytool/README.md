# JOYTOOL · 设备调试中心

串口助手 + JOYINSIDE 连云模拟器 二合一工具。原 `serial_monitor` 与 `cloud_sim` 两个工具融合为一个应用，重做了 UI 与日志渲染引擎。

## 功能

- **串口助手**：自动识别 ESP32 原生 USB 口、断线重连、日志监视（等级过滤/搜索/仅匹配/暂停/清屏）、命令快捷发送、循环发送、编译/烧录、产测、音频控制、局域网双通道录音与 WAV 播放、MCU XModem 升级、US673 透传升级。
- **JOYINSIDE**：模拟 ESP32 连接 JOYINSIDE AI 对话云 —— 凭据管理、一键连接（getToken→register→WSS）、文字对话、打断、TTS 合成（单条/批量/试听）、有声书自动播放、对话/原始帧双栏日志。

## 运行

- 双击 `启动JOYTOOL.vbs`（无需控制台窗口，自动定位 pythonw.exe）
- 或命令行：

```powershell
cd joytool
python main.py
```

依赖：`pyserial` `requests` `websocket-client`（pygame 可选，缺失时仅无声音）。

## 局域网录音与 WAV 播放

1. 在「串口助手 → 音频」点击「进入」；设备通过`0FEE/01`固定连接热点`test1`，工具轮询联网状态，随后重试开启服务、连接`ws://<IPv4>:<port>/ws`并进入录音测试态。音频页不再输入或下发Wi-Fi名称和密码。
2. 选择模式后执行「开始、停止」可连续录多段；最终点「退出」，工具先退出 WS 测试态，再发送 `0FEE/00` 关闭服务。录音保存到程序目录 `wav\`，文件名包含时间和模式；界面显示速率、序号缺失、不完整帧、设备丢帧、WS 错误及双通道 peak/RMS/削波计数。
3. 播放接受未压缩 PCM 16bit/单声道 WAV；采样率不是 16kHz 时，工具会在 PC 端自动生成临时 16kHz 文件再播放。选择多声道或压缩 WAV 时会明确提示先转换为单声道 PCM。工具临时在 `0.0.0.0` 启动 HTTP 服务，且仅公开当前已校验文件，可选择循环播放。
4. WebSocket 控制请求含 `request_id/command/params`，只接受匹配的 `response`；录音二进制固定为 `RPCM + uint32 LE sequence + 1024字节PCM`。关闭工具时会依次尝试停止播放、停止录音、退出模式并关闭 `0FEE` 服务。

## 打包成独立 EXE（目标机器无需 Python）

双击 `build_exe.bat`（或命令行运行），用 PyInstaller 生成单文件 `dist\JOYTOOL.exe`：

```powershell
cd joytool
build_exe.bat
```

- 只在打包机器上需要 Python + 依赖；生成的 `JOYTOOL.exe` 自带运行时，可在无 Python 环境的电脑直接双击运行。
- 首次运行会在 exe 旁自动生成 `commands.json`（可编辑，退出后仍保留）、`logs\`、`credentials.json`。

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
