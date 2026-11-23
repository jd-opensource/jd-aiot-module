# 音频管线

> [English](en/audio-pipeline.md) | 简体中文

本文说明 JoyInside ESP32-S3 固件从麦克风采集到云端上行、以及从云端下行到扬声器
输出的完整音频链路：ES7210 采集 → AFE（唤醒/VAD/降噪/AGC）→ OPUS 编码 → WSS 上行；
下行 TTS/MP3 → 解码 → 弹性缓冲/播放仲裁 → ES8311 输出。文中所有常量、函数签名、
配置字段均取自仓库现有代码，未作推测。

---

## 1. 概述

音频管线分为三层：硬件层（`main/hardware/board.c`：I2S/TDM 通道、ES7210 四麦 ADC、
ES8311 DAC+PA、音量曲线、输入增益）、处理层（`main/audio/audio.c`：采集回调、AFE 事件、
OPUS 编码、播放与提示音仲裁）、传输层（`main/joyinside/joyinside.c`：WebSocket 上行
二进制音频帧、下行 TTS 二进制帧入环形缓冲）。音频处理本身由 Espressif 的
`av_processor` 组件实现（见 2.2 节），固件只负责把 I/O 回调、
编解码参数和播放策略接到该组件上。

---

## 2. 架构与目录

```text
main/
├── audio/audio.c / audio.h       # 音频总管：初始化、采集回调、播放、提示音
├── audio/udp_sender.c / .h       # 上行音频镜像到 UDP（调试用，默认关闭）
├── hardware/board.c / board.h    # ES7210 + ES8311 + I2S 通道
├── joyinside/joyinside.c         # WSS 上行/下行、TTS 环形缓冲与播放任务
├── joyinside/audio_message.c     # 云端 JSON 协议封装（含 base64 上行旧接口）
├── mp3_stream.c / .h             # 流式 MP3 帧提取器（已编译，当前未启用）
└── opus_encodec_decodec.c / .h   # 早期独立 OPUS 编解码（未参与编译）
```

### 2.1 编译参与情况

`main/CMakeLists.txt` 的 `SRCS` 中：`audio/audio.c`、`audio/udp_sender.c`、
`hardware/board.c`、`mp3_stream.c` 参与编译；`opus_encodec_decodec.c` **被注释掉**
（`#"opus_encodec_decodec.c"`）；`recorder/udp_recorder.c` **不在 `SRCS` 列表中**
（仅 `INCLUDE_DIRS` 含 `./recorder`），同样不参与编译，详见 [调试工具](debug-tools.md)。

因此 `opus_encodec_decodec.h` 中声明的 `opus_init()`、`opus_encode_pcm()`、
`opus_decodec_frame()` 等函数在本版本中**没有实现体**，任何真实调用都会在链接阶段
报 `undefined reference`。目前仓库内对它们的引用均已注释或位于 `#if 0` 内。

### 2.2 依赖组件与来源

音频处理能力来自托管组件 `jason-mao/av_processor`：

| 项目 | 值 |
|------|-----|
| 依赖声明 | `main/idf_component.yml`：`jason-mao/av_processor: "^0.7.1"` |
| 实际版本 | `managed_components/jason-mao__av_processor/idf_component.yml` → `version: 0.7.1` |
| 组件描述 / 上游 | Audio/Video Processor module for ESP-GMF；Espressif `esp-adf` 仓库的 `components/av_processor` |
| 许可证 | 组件 `LICENSE` 为 **Espressif Modified MIT License**（`SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT`），仅允许与 Espressif 产品配合使用 |
| 头文件许可标识 | `include/audio_processor.h`、`include/av_processor_type.h` 头部标注 `SPDX-License-Identifier: Apache-2.0` |

> 注意：组件 `LICENSE` 与头文件 SPDX 标识不一致（Modified MIT 与 Apache-2.0）。
> 以组件 `LICENSE` 为准，并以 `LicenseRef-Espressif-Modified-MIT` 计入 SBOM；
> 该差异已登记在 [第三方组件清单](third-party.md) 与 `NOTICE`。

实际用到的组件接口（均来自 `include/audio_processor.h`）：

```c
esp_err_t audio_manager_init(audio_manager_config_t *config);
esp_err_t audio_recorder_open(audio_recorder_config_t *config, audio_recorder_handle_t *handle);
esp_err_t audio_recorder_read_data(audio_recorder_handle_t handle, uint8_t *data, int data_size);
esp_err_t audio_feeder_open(audio_feeder_config_t *config, audio_feeder_handle_t *handle);
esp_err_t audio_feeder_start(audio_feeder_handle_t handle);
esp_err_t audio_feeder_stop(audio_feeder_handle_t handle);
esp_err_t audio_feeder_feed_data(audio_feeder_handle_t handle, uint8_t *data, int data_size);
esp_err_t audio_playback_open(audio_play_config_t *config, audio_play_handle_t *handle);
esp_err_t audio_playback_play(audio_play_handle_t handle, const char *url);
esp_err_t audio_playback_stop(audio_play_handle_t handle);
esp_err_t audio_processor_mixer_open(audio_play_handle_t playback, audio_feeder_handle_t feeder);
```

关闭类接口（`audio_recorder_close` / `audio_feeder_close` / `audio_playback_close` /
`audio_processor_mixer_close`）只在 `audio_finish()` 中使用。

> `audio_recorder_read_data()` 头文件声明返回 `esp_err_t`，但组件实现
> （`src/audio_processor.c`）实际 `return bytes_to_copy;`，即返回**本次读到的字节数**；
> 固件按字节数使用该返回值（`int len = audio_recorder_read_data(...)`）。

---

## 3. 关键数据结构

### 3.1 固件侧上下文 `audio_t`

`main/audio/audio.c` 内部结构（不对外暴露）：

```c
typedef struct audio{
    bool running;
    audio_feeder_handle_t mp3;          /* 下行 TTS/MP3 解码播放管线 */
    audio_play_handle_t prompt;         /* 本地 WAV 提示音播放器 */
    joyinside_mutex_t *audio_play_mutex;
    ringbuf_handle_t rb;
    EventGroupHandle_t event;
    audio_recorder_handle_t recorder;   /* 采集 + AFE + OPUS 编码管线 */
    uint32_t seq;
    int state;
    int http_play_len;
    bool prompt_playing;
#ifdef USE_AUDIO_AUTO_SPEED
    elastic_pcm_buffer_t *ebuffer;
#endif
    mp3_stream_t *mp3_stream;
} audio_t;
```

### 3.2 关键常量

`main/audio/audio.c`：

```c
#define PLAY_FRAME_RATE             16000
#define PLAY_FRAME_BITS             16
#define PLAY_FRAME_MS               60
#define PLAY_FRAME_CHANNEL          4
#define PLAY_FRAME_BYTES            (((PLAY_FRAME_RATE) * (PLAY_FRAME_CHANNEL)) * (PLAY_FRAME_BITS) / 8 / 1000 * PLAY_FRAME_MS)
#define DRAIN_BUF_SIZE 128          /* recorder_drain_task 读缓冲 */
```

按上式换算：`PLAY_FRAME_BYTES = 16000 × 4 × 16 ÷ 8 ÷ 1000 × 60 = 7680` 字节。
`DRAIN_BUF_SIZE = 128` 对应一帧 OPUS 码流（16 kbps × 60 ms ÷ 8 = 120 字节）。

`main/hardware/board.c`：`AUDIO_INPUT_SAMPLE_RATE` / `AUDIO_OUTPUT_SAMPLE_RATE` 均为
`16000`；`AUDIO_CODEC_DMA_DESC_NUM = 4`、`AUDIO_CODEC_DMA_FRAME_NUM = 480`；
`BOARD_INPUT_DEFAULT_GAIN = 34.0`。

`main/joyinside/joyinside.c`：`TTS_RB_SIZE (1024*1024)`（下行 TTS 环形缓冲）、
`BUF_SIZE 512`（`tts_play_task` 每次读取字节数）。

`main/joyinside/audio_message.c`（base64 上行旧接口用）：`AUDIO_FRAME_MAX (8*1024)`、
`AUDIO_MAX (AUDIO_FRAME_MAX * 3 / 4)`。

### 3.3 板级硬件绑定

| 信号 | GPIO | 说明 |
|------|------|------|
| `AUDIO_I2S_GPIO_MCLK` | `GPIO_NUM_16` | 主时钟，`I2S_MCLK_MULTIPLE_256` |
| `AUDIO_I2S_GPIO_WS` | `GPIO_NUM_45` | 帧同步 |
| `AUDIO_I2S_GPIO_BCLK` | `GPIO_NUM_9` | 位时钟 |
| `AUDIO_I2S_GPIO_DIN` | `GPIO_NUM_10` | ES7210 → S3（TDM 4 slot） |
| `AUDIO_I2S_GPIO_DOUT` | `GPIO_NUM_8` | S3 → ES8311（STD 立体声） |
| `AUDIO_CODEC_PA_PIN` | `GPIO_NUM_48` | 功放使能 |
| `AUDIO_CODEC_I2C_SDA_PIN` / `SCL` | `GPIO_NUM_17` / `GPIO_NUM_18` | 编解码器控制总线 |

I2S 通道：`I2S_NUM_0`，`I2S_ROLE_MASTER`，TX 用 **STD 模式**（16 bit、立体声、
`I2S_STD_SLOT_BOTH`），RX 用 **TDM 模式**（slot 0~3，`i2s_tdm_slot_mask_t slot_mask =
I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3`）。

ES7210 选通四路麦：`ES7210_SEL_MIC1 | ES7210_SEL_MIC2 | ES7210_SEL_MIC3 | ES7210_SEL_MIC4`。
ES8311 以 `ESP_CODEC_DEV_WORK_MODE_DAC` 工作，`use_mclk = true`，
`hw_gain.pa_voltage = 5.0`、`hw_gain.codec_dac_voltage = 3.3`、`hw_gain.pa_gain = 0.0`。

---

## 4. API 与参数

### 4.1 对外接口（`main/audio/audio.h`，逐字）

```c
void audio_finish();
int audio_init(int run_level);

bool app_audio_play_prompt_wav(const char *uri);
bool app_audio_play(uint8_t *bin, int len);
bool app_audio_play_mp3(const char *uri);
bool app_audio_stop_mp3();
audio_play_state_t app_audio_mp3_state();

void app_audio_pcm_out_reset();

void app_audio_play_reset();
void app_audio_record_reset();
bool app_audio_promppt_playing_get();

void app_audio_mp3_feed(uint8_t *data, int len);
```

| 函数 | 实际状态 | 说明 |
|------|----------|------|
| `audio_init(int run_level)` | 有实现 | `run_level == 0` 才创建采集/播放管线；非 0 只初始化 manager 与提示音播放器 |
| `audio_finish()` | 有实现 | 停止 feeder、提示音，关闭 mixer、播放器、采集器，释放资源 |
| `app_audio_play_prompt_wav(const char *uri)` | 有实现 | 播放 SPIFFS 内 WAV，`uri` 形如 `file://v/d/I_here.wav` |
| `app_audio_play(uint8_t *bin, int len)` | 有实现 | 把下行音频帧喂给 `mp3` feeder，`audio_play_mutex` 保护 |
| `app_audio_play_reset()` | 有实现 | 清空云端 TTS 环形缓冲并复位 `mp3_stream` |
| `app_audio_record_reset()` | 有实现（空壳） | 函数体内仅有被注释的 `audio_recorder_resume()` |
| `app_audio_promppt_playing_get()` | 有实现 | 返回 `prompt_playing`，拼写为 `promppt` |
| `app_audio_play_mp3()` / `app_audio_stop_mp3()` / `app_audio_mp3_state()` / `app_audio_pcm_out_reset()` / `app_audio_mp3_feed()` | **仅声明，无定义** | 仓库内无实现体、无调用点，调用会导致链接失败 |

`audio.c` 内另有两个非头文件声明、但被 `main.c` 以 `extern` 使用的接口：

```c
bool app_audio_asr_prompt();           /* 播放 "file://v/d/s.wav" */
bool app_audio_exit_prompt(int num);   /* num>0 时播放 file://v/d/voice_exit_%d.wav */
```

### 4.2 采集链路关键回调（`audio.c` 内部）

```c
static esp_err_t audio_reco_read_cb(uint8_t *data, int data_size, void *ctx);
static esp_err_t audio_player_write_cb(uint8_t *data, int data_size, void *ctx);
static void audio_recorder_event_cb(audio_recorder_handle_t recorder, void *event, void *ctx);
static void prompt_play_event_cb(audio_play_state_t state, void *ctx);
static void recorder_drain_task(void *arg);
```

- `audio_reco_read_cb`：唯一的数据入口，内部调用 `board_input_data()` 读 I2S；
  读成功后若邻近唤醒开启且 WiFi 已连，调用
  `prox_wakeup_mic_update_rms((int16_t *)data, (chunk_size * PLAY_FRAME_CHANNEL), PLAY_FRAME_CHANNEL)`；
  读失败则 `memset` 清零并 `vTaskDelay(pdMS_TO_TICKS(300))`。
- `audio_player_write_cb`：把解码后的 PCM 交给 `board_output_data()` 写 ES8311。
- `audio_reco_write_cb`：空实现，仅打一条 debug 日志。

### 4.3 上行发送

```c
int joyinside_ws_write_bin(unsigned char *bin, int len);   /* joyinside.c，非头文件声明 */
int udp_sender_send(const void *data, int len);            /* main/audio/udp_sender.h */
```

`recorder_drain_task`（优先级 10、栈 4 KB、固定在 core 1、栈在 PSRAM）循环：
`audio_recorder_read_data(_g_audio->recorder, audio_data, DRAIN_BUF_SIZE)` 取一帧，仅当
`joyinside_cloud_is_connected() && chat_capture_get()` 为真时经 `joyinside_ws_write_bin()`
上行、成功后调用 `udp_sender_send()` 镜像一份；无数据时 `vTaskDelay(pdMS_TO_TICKS(30))`。

> `udp_sender_send()` 内部先判断 `static bool _udp_send_enalbe`，该变量在
> `udp_sender.c` 中初始化为 `false` 且**没有任何赋值点**，因此该镜像发送当前恒返回
> `-1`（详见 [调试工具](debug-tools.md)）。

---

## 5. 处理流程

### 5.1 上行：采集 → AFE → OPUS → WSS

```mermaid
flowchart LR
    A[ES7210 4 麦 TDM] --> B[board_input_data]
    B --> C[audio_reco_read_cb]
    C --> D[prox_wakeup_mic_update_rms]
    C --> E[AFE AEC/NS/AGC/唤醒词]
    E --> F{唤醒词命中}
    F -- 是 --> G[wakeup 回调: chat_capture_set true + JOYINSIDE_WAKEUP_EVENT]
    E --> I[OPUS 编码 16kbps 60ms 单声道]
    I --> J[recorder FIFO]
    J --> K[recorder_drain_task 128B/次]
    K --> L{云端已连 且 chat_capture}
    L -- 是 --> M[joyinside_ws_write_bin 二进制帧]
    M --> N[udp_sender_send 镜像-默认禁用]
    L -- 否 --> O[丢弃该帧]
```

### 5.2 下行：WSS → 解码 → 播放

```mermaid
flowchart LR
    A[WSS BINARY 帧] --> B[rb_write 到 1MB TTS 环形缓冲]
    B --> C[tts_play_task 读 512B]
    C --> D{audio_enable 且 speaker_enable?}
    D -- 是 --> E[board_enable_output true]
    D -- 否 --> C
    E --> F[app_audio_play 加锁]
    F --> G[audio_feeder_feed_data MP3 解码]
    G --> H[audio_player_write_cb]
    H --> I[board_output_data]
    I --> J[ES8311 DAC + PA]
```

### 5.3 提示音与播放仲裁

提示音播放器 `audio_playback` 只在提示音生命周期内动锁，采集与上行不受影响：

1. 业务调用 `app_audio_play_prompt_wav(uri)`，函数内先 `app_audio_play_reset()`
   清空云端 TTS 环形缓冲，再 `audio_playback_play()`；
2. `prompt_play_event_cb` 收到 `AUDIO_PLAY_STATE_PLAYING`：置 `prompt_playing = true`，
   并加锁 `audio_play_mutex`（此后 `app_audio_play()` 喂 TTS 会阻塞等待）；
3. 收到 `FINISHED` / `STOPPED` / `ERROR`：解锁、`board_enable_output(false)` 关功放、
   `prompt_playing = false`。

由于 `prompt_cfg.block_until_done = true` 且 `priority = 100`，提示音是最高优先级的
音频输出请求；`recorder_drain_task` 与 `audio_recorder_event_cb` 在同期间照常工作。

---

## 6. 配置项（真实取值）

### 6.1 采集 / AFE（`audio_init()` 内，`run_level == 0`）

| 配置字段 | 取值 | 出处 |
|----------|------|------|
| `mgr_cfg.mic_layout` | `"MRMM"` | `strcpy(mgr_cfg.mic_layout, "MRMM")` |
| `mgr_cfg.play_io.audio_info` | 1 声道 / 16 bit / 16000 Hz | `audio_init` |
| `recorder_task_config` | `task_core = 1`、`task_stack_in_ext = true` | `audio_init` |
| `afe_feed_task_config` | `task_stack = 128*1024`、`task_stack_in_ext = true`（`task_core` 未覆盖，取宏默认 `0`） | `audio_init` |
| `afe_fetch_task_config` | `task_stack = 32*1024`、`task_stack_in_ext = true`（`task_core` 取宏默认 `1`） | `audio_init` |
| `rcfg.afe_config.frontend_type` | `AV_PROCESSOR_FRONTEND_TYPE_AFE` | `audio_init` |
| `rcfg.afe_config.mode.afe.afe_mode` / `afe_type` | `AFE_MODE_HIGH_PERF` / `AFE_TYPE_FD` | `audio_init` |
| `algo_mask` | `AV_PROCESSOR_AFE_FLAG_AEC_ENABLE \| AV_PROCESSOR_AFE_FLAG_AI_MODE_WAKEUP \| AV_PROCESSOR_AFE_FLAG_NS_ENABLE \| AV_PROCESSOR_AFE_FLAG_AGC_ENABLE` | 生产构建 |
| `algo_mask`（追加） | 上述 4 项 `\| AV_PROCESSOR_AFE_FLAG_VAD_ENABLE` | 仅 `CONFIG_TD_ENABLE_DEBUG_LOG` |
| `vad_mode` / `vad_min_speech_ms` / `vad_min_noise_ms` | `4` / `64` / `300` | 仅 `CONFIG_TD_ENABLE_DEBUG_LOG` |
| `wakeup_end_time_ms` / `wakeup_time_ms` | `8000` / `10000` | 仅 `CONFIG_TD_ENABLE_DEBUG_LOG` |

> 基线宏 `DEFAULT_AUDIO_RECORDER_CONFIG()` 的 `afe_config` 取自
> `DEFAULT_AV_PROCESSOR_CUSTOM_CONFIG()`（`vad_min_noise_ms = 1000`，且未初始化
> `wakeup_end_time_ms` / `wakeup_time_ms`），故这两项仅调试构建下按上表赋值。

### 6.2 OPUS 编码

```c
rcfg.encoder_cfg.format = AV_PROCESSOR_FORMAT_ID_OPUS;
rcfg.encoder_cfg.params.opus.bitrate = 16000;
rcfg.encoder_cfg.params.opus.enable_vbr = false;
rcfg.encoder_cfg.params.opus.audio_info.channels = 1;
rcfg.encoder_cfg.params.opus.audio_info.frame_duration = 60;
rcfg.encoder_cfg.params.opus.audio_info.sample_bits = 16;
rcfg.encoder_cfg.params.opus.audio_info.sample_rate = 16000;
```

即：**16 kHz / 单声道 / 16 bit / 60 ms 帧 / 16 kbps CBR**。

### 6.3 下行 MP3 解码与播放器

| 配置字段 | 取值 |
|----------|------|
| `mp3_d_cfg.format` | `AV_PROCESSOR_FORMAT_ID_MP3` |
| `mp3_cfg.feeder_task_config` | `task_core = 1`、`task_stack = 32*1024`、`task_prio = 7`、`task_stack_in_ext = true` |
| `prompt_cfg.task_config` | `task_prio = 8`、`task_core = 1`、`task_stack_in_ext = true` |
| `prompt_cfg.block_until_done` / `priority` | `true` / `100`（`AUDIO_POLICY_PRIORITY_DEFAULT` 为 0，提示音优先级最高） |

### 6.4 弹性缓冲水位（watermark）

以下代码位于 `#ifdef USE_AUDIO_AUTO_SPEED` 内，而文件顶部是
`#undef USE_AUDIO_AUTO_SPEED`，**当前构建不编译该分支**，仅作演进参考：

```c
elastic_pcm_buffer_cfg_t e_cfg = ELASTIC_PCM_BUFFER_CFG_DEFAULT(1920);
e_cfg.capacity          = 64;
e_cfg.start_watermark   = 20;    //300ms
e_cfg.low_watermark     = 10;    //100ms
e_cfg.high_watermark    = 25;    //500ms
e_cfg.target_watermark  = 15;    //200ms
e_cfg.min_speed         = 0.95f;
e_cfg.normal_speed      = 1.00f;
e_cfg.max_speed         = 1.1f;
```

单帧 `1920` 字节 = 240 样本/通道 × 4 通道 × 2 字节 ≈ 15 ms，因此水位值是**帧数**，
注释中的毫秒数为其近似换算。同一分支中的 `pcm_output_cb` 仅在
`speaker_enable_get() && audio_enable_get()` 时输出。

### 6.5 混音

`audio_processor_mixer_open()` 与 `audio_processor_mixer_close()` 虽在
`av_processor` 中提供，但本固件的打开调用被 `#if 0` 注释（代码保留原样）。实际
"混音/仲裁"由 `audio_play_mutex`、`prompt_playing` 标志与
`board_enable_output()` 的开关组合完成：提示音播放期间独占 `audio_play_mutex`，
TTS 喂数据需等待该锁；提示音结束时关闭功放输出。

---

## 7. 典型用法

### 7.1 播放本地提示音

```c
#include "audio.h"

/* 唤醒应答；文件位于 voice 分区（挂载点 /v），路径形如 file://v/d/xxx.wav */
app_audio_play_prompt_wav("file://v/d/I_comeon.wav");

/* 判断提示音是否仍在播放，用于门控延迟探针或麦克风行为 */
bool playing = app_audio_promppt_playing_get();
```

`main/main.c` 中的实际调用点包括 `wifi_connecting.wav`、`net_connect_success.wav`、
`wifi_connect_failed.wav`、`please_connect.wav`、`reset.wav`、`I_here.wav` /
`I_here2.wav`、`I_comeon.wav`；`main/ble.c` 使用 `config_connecting.wav`。

### 7.2 播放云端下行的音频

业务侧无需直接调用 `app_audio_play()`——`joyinside.c` 的 `tts_play_task` 已经从
`_g_joyinside->rb` 取数据、按 `audio_enable_get() && speaker_enable_get()` 打开输出，
再调用 `app_audio_play((uint8_t *)buf, ret)`（每次 `rb_read` 最多 `BUF_SIZE` = 512 字节）。

### 7.3 在业务代码中打断当前播放

```c
app_audio_play_reset();                        /* 清 TTS 环形缓冲 + 复位 mp3_stream */
joyinside_cloud_chat_interrupt();              /* 通知云端打断（需已连接） */
```

`main/main.c` 的 `wake_up_process` 就是先 `app_audio_play_reset()`，再视
`chat_status_get()` 决定发送 `audio_finish` / `interrupt` 并播放提示音。

### 7.4 调整音量与输入增益

`board_set_output_volume(60)`（0-100，走 ES8311 音量曲线）、`board_input_set_gain(34.0f)`
（默认 `BOARD_INPUT_DEFAULT_GAIN`）、`board_input_get_gain()`（板未初始化时返回 34.0）。

---

## 8. 排查与注意事项

| 现象 | 关键日志 / 位置 | 原因与处理 |
|------|-----------------|-----------|
| 上电即无声，日志停在 I2S 初始化 | `i2s_new_channel error: %d`、`i2s_channel_init_std_mode error`、`i2s_channel_init_tdm_mode error`（`board.c`） | I2S 通道被占用或引脚冲突；`board.c` 中 TX/RX 共用 `I2S_NUM_0`，检查是否有其他模块同时申请 |
| 编解码器未起来 | `audio_codec_new_i2s_data return nullptr.`、`es8311_codec_new return nullptr.`、`audio_codec_new_i2c_ctrl es7210 return nullptr.` | I2C 地址错误或总线无应答；ES8311/ES7210 使用 `ES8311_CODEC_DEFAULT_ADDR` / `ES7210_CODEC_DEFAULT_ADDR` |
| 采集管线创建失败 | `audio_recorder_open failed: %d`、`audio_manager_init failed: %d` | AFE 模型未正确打包或内存不足；`afe_feed_task_config.task_stack` 已开到 128 KB 且位于 PSRAM |
| 下行播放管线创建失败 | `Failed to open opus feeder player`、`Failed to run audio feeder.` | 注意日志文案写的是 "opus feeder"，实际配置的是 MP3 解码器 |
| 唤醒词无反应 | AFE 事件日志缺失（`AFE event: WAKEUP_START`） | 确认 `algo_mask` 含 `AV_PROCESSOR_AFE_FLAG_AI_MODE_WAKEUP`；确认厂商唤醒词与 `main/Kconfig.projbuild` 中 `select SR_WN_*` 一致 |
| 唤醒但不上行 | `>>>>>>>> joyinside_ws_write_bin error.`（`audio.c`） | WSS 已断开但 `joyinside_cloud_is_connected()` 仍为真；同时检查 `chat_capture_get()` |
| 有声音但时延大 | `[LAT] t%u SEND_SLOW cost=%dms`（仅调试构建） | `cost > 60000` 微秒说明 TCP 发送缓冲积压，该轮 X 偏大，详见 [调试工具](debug-tools.md) |
| 播放提示音后静音 | `board_enable_output(false)` | `prompt_play_event_cb` 在 FINISHED/STOPPED/ERROR 关闭功放；后续 TTS 会重新 `board_enable_output(true)` |
| 采集卡顿 300 ms | `audio_reco_read_cb` 中 `vTaskDelay(pdMS_TO_TICKS(300))` | `board_input_data()` 返回负值（输入未使能），检查 `board_enable_input(true)` 是否被调用 |

其它注意事项：

- `audio_init()` 用 `heap_caps_malloc(sizeof(audio_t) + PLAY_FRAME_BYTES, MALLOC_CAP_SPIRAM)`
  申请，但只 `memset(_g_audio, 0x00, sizeof(audio_t))`；多申请的 7680 字节当前未被使用。
- `audio_init()` 返回 `JOYINSIDE_OK` / `JOYINSIDE_ERR_NO_MEM` / `JOYINSIDE_ERR_FAIL`
  （定义见 `components/joyinside_util/joyinside_err.h`），内部失败路径统一走
  `audio_finish()` 回收。
- `mp3_stream` 的创建语句被 `#if 0` 包裹（`run_level == 0` 分支内），当前不会初始化，
  `app_audio_play_reset()` 依赖 `mp3_stream_reset()` 的空指针保护。
- 不要直接 `printf` 音频调试信息，否则会阻塞实时任务；统一用 `joyinside_log_debug`。

---

## 相关文档

- [调试工具](debug-tools.md)
- [AI 云连接指南](Joyinside.md)
- [Main 应用层 API](main.md)
- [启动与配网流程](boot-and-provisioning.md)
- [就近唤醒](prox-wakeup.md)
- [第三方组件清单](third-party.md)
- [开源合规说明](compliance.md)
- [文档导航](index.md)

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
