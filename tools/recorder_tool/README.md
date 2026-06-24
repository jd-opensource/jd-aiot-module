# recorder_tool — ESP32 双路录音（原始 MIC + AFE 后）

业务照常运行下，把设备的 **原始多通道 MIC** 和 **AFE 处理后单通道** 两路声音经 WiFi UDP 录到电脑，
用于分析音频质量、误唤醒/漏唤醒。设备是 AI 唤醒，AFE 流里带唤醒标记。

## 运行

两种方式任选其一：

- **免安装 exe（推荐发给别人）**：直接双击 `dist/audio_tool.exe`，无需安装 Python。
- **源码运行**：`python audio_tool.py`（需 Python 3.7+，仅标准库，GUI 用 tkinter）。

PC 与 ESP32 同一局域网，放行 UDP 3333/3334（或关防火墙）。

## 打包 exe

改完 `audio_tool.py` 后，双击 `build_exe.bat` 即可重新打包（需先 `pip install pyinstaller`）。
产物为 `dist/audio_tool.exe`，单文件、自带 Python 环境，拷给别人即可运行。

## 使用

1. 设备正常上电、连上 WiFi（无需进入特殊模式、无需重启）。
2. 运行本工具，状态显示 **● 已连接** 表示已发现设备（收到设备心跳确认）。
3. 点 **● 开始录音** → 对设备说唤醒词、正常对话 → 点 **■ 停止录音**。
4. 在保存目录得到：
   - `raw_<时间戳>.wav` — 原始多通道 MIC（TDM 交错，含麦克风 + AEC 参考回采）
   - `afe_<时间戳>.wav` — AFE 处理后单通道（AEC/AGC 后）

   唤醒位置直接从录音里能听出来，不再单独导出标记文件。

## 协议（与固件 `main/recorder/udp_recorder.c` 对齐）

| 端口 | 方向 | 用途 |
|------|------|------|
| 3333 | PC→ESP 广播 | 心跳（1Hz）：byte1=录音开关；ESP 回 1 字节 `0xAA` |
| 3334 | ESP→PC 单播 | 两路音频流 |

音频包头（8 字节）：`[0..3] seq LE` `[4] stream_id(0=raw,1=afe)` `[5] channels` `[6] flags(bit0=唤醒)` `[7] 保留`，其后为 TDM 交错 int16 LE PCM。

> 说明：raw 多通道单帧可能 >1472B 触发 IP 分片，局域网下可接受；若实测丢包严重，再在固件发送端按 ≤1024B 分段。
