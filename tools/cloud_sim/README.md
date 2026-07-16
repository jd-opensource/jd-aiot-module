# JoyInside 云连接模拟器 (ESP32 掉线诊断工具)

在 **PC 上复刻 ESP32 固件连 JoyInside 云的全流程**，用来判断"有声书播放中 WebSocket 掉线"
到底是 **ESP32 端** 的问题，还是 **服务端/网络** 的问题。

> 核心思路：把"播书期近乎空闲、只跑心跳的 WS 会话"原样搬到 PC 上长时间跑。
> **如果 PC 上同样掉线 → 服务端/网络问题，不是 ESP32。** 反之则问题在设备端。

本工具与固件严格对齐（鉴权签名、JWT、URL 参数、上下行报文、心跳节奏、no-PONG 判死语义），
对照源码见 `protocol.py` / `cloud_client.py` 顶部注释。

---

## 1. 安装

```powershell
cd tools\cloud_sim
pip install -r requirements.txt
python app.py
```

依赖：`websocket-client`（WS）、`sounddevice`+`numpy`（麦克风/扬声器）、
`miniaudio`（mp3 流式解码，自带 dr_mp3，**免装 ffmpeg**）、`requests`（有声书 HTTP 拉流）。
> 缺任一音频库不影响掉线诊断，只是没声音/不能说话——启动时日志会提示哪个缺。

也可双击 **`启动模拟器.vbs`** 直接以窗口方式启动（无控制台，需先 `pip install`）。

### 打包成 exe（免装 Python 分发给别人）
双击 **`build_exe.bat`**：自动装依赖 + PyInstaller，打成单文件、无控制台的
`dist\JoyInsideCloudSim.exe`（Python 环境与依赖全打进去）。双击该 exe 即可运行，
`config.json` 与 `log\` 会生成在 exe 同目录。`requirements.txt` 是打包/装依赖所必需。

---

## 2. 填凭据（关键）

需要 5 项**每设备**凭据。最省事的获取方式：**看设备串口日志**，唤醒说话一次，日志里能读到：

| 字段 | 从哪来 |
|---|---|
| **AccessKey ID** | 一般固定，默认已填 `9bd7f169bb504ceab47abcbd`（`params.h`），如设备用别的以设备为准 |
| **AccessKey Secret** | 设备烧录/配置时写入 NVS 的密钥（KV: `accesskey_secert`） |
| **Bot ID** | 串口日志 `BotID: xxx`，或注册返回；KV: `botid` |
| **设备 DID** | 串口日志 `did is: xxx`；KV: `dev_did` |
| **Device Token** | 设备令牌，KV: `devicetoken`（用于算 JWT） |

填好点 **保存配置**（存到本地 `config.json`，已 gitignore，含密钥不入库）。下次自动带出。

- **上行编码**：默认 `pcm`（免依赖 opus 编码器；服务端两者都支持）。若服务端只认 opus，切到 `opus`
  需另装 opus 编码器（当前工具未内置，pcm 已能完整跑通对话与触发有声书）。
- **自动重连**：过夜诊断建议勾选。

---

## 3. 使用

1. **连接**：填好凭据 → 点「连接」。日志出现 `joyinside cloud connected` 和 `会话就绪 SERVER_VOICE_CHAT_UPDATED` 即成功。
2. **对话**：点「🎤 唤醒并说话」开始，对着 PC 麦说话，再点一次结束（发 `CLIENT_AUDIO_FINISH`）。
   云端 ASR 文本、TTS 字幕显示在中间框，TTS 语音由扬声器播放。
3. **触发有声书**（两种任选）：
   - **语音**：唤醒说话「播放 XXX 有声书」；
   - **文本**（更稳、免 ASR）：在「文本输入」框输入命令（如 `播放有声书`）→ 发送。
   云端回 `AUDIO_BOOK_PLAY{audioURL}` 后，工具自动 **HTTP 拉 mp3 播放** + 启动 `AUDIO_BOOK_PING`(1s) 心跳。
4. **观察掉线**：让它一直放。状态栏实时显示 `连接/重连/WS_PONG/书PING/书PANG/下行KB/就绪`。

---

## 4. 怎么判定问题在谁

播放过程中盯日志（也全量落盘到 `cloud_sim-*.log`）：

| 日志关键字 | 含义 | 指向 |
|---|---|---|
| `<WSPP> PONG recv +N ms` | 收到 WS PONG 及间隔 | 正常应 ~15s 一次 |
| `<no PONG> ... 60s无PONG判死` | 发了 PING 但 60s 没 PONG | **服务端不回 PONG** |
| `WebSocket closed: 服务端close帧` | 服务端主动优雅关闭 | **服务端主动断** |
| `TCP FIN / 连接关闭(无close帧)` | TCP 层被关，无 WS close | **网关/服务端断 TCP** |
| `TCP/TLS读错(对端断)` | 读到 EOF/复位 | **对端断连** |
| `<BPING> AUDIO_BOOK_PING sent +N ms` | 上行书心跳（应 ~1s） | 端侧心跳节奏 |
| `<BPANG> +N ms 服务端>2.5s没回应!` | 服务端书心跳应答变慢/停 | **服务端有声书会话线程卡顿** |

**判读**：
- PC 上（网络良好、CPU 空闲、无 US673/UART/PSRAM 争用）若**同样出现** no-PONG / 服务端 close / BPANG 停摆
  → 基本坐实 **服务端**在"WS 空闲+有声书会话"下会主动/被动断连，**非 ESP32 端问题**。
- PC 上**长时间稳定不掉**、只有设备掉 → 问题在设备侧（CPU/内存/UART 背压把 WS 收发饿死等，见知识库 lessons）。

建议对照跑：让工具连一路、设备连一路，同时段播同一本书，比断连时刻与断因分布。
串口日志可用仓库已有的 `tools/serial_monitor/count_disconnects.py` 统计设备侧断因。

---

## 5. 文件结构

| 文件 | 作用 |
|---|---|
| `protocol.py` | 纯数据：鉴权签名(HMAC-MD5)、JWT(HS256)、URL、各上行报文。对齐 `ws_params.c`/`hmac_signature.c`/`jwt.c`/`audio_message.c` |
| `cloud_client.py` | WS 客户端：连接/会话初始化/WS心跳看门狗/有声书心跳/掉线分类/上行。对齐 `joyinside.c`/`joyinside_book.c` |
| `audio_io.py` | 麦克风采集、mp3 流式解码播放、有声书 HTTP 断点续拉 |
| `app.py` | tkinter GUI + 线程编排 + 落盘日志 |

## 6. 已知边界

- 上行默认 PCM；未内置 opus 编码器（服务端接受 PCM，已足够复现有声书场景）。
- 文本未做 JSON 转义（与固件一致）；命令里别带 `"` `\`。
- TLS 证书默认校验；若本机根证书异常导致连不上，可在 `cloud_client.py` 的 `run_forever`
  传 `sslopt={"cert_reqs": ssl.CERT_NONE}` 临时绕过（仅诊断用）。
