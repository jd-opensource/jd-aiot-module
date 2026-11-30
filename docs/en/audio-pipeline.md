# Audio pipeline

> English | [简体中文](../audio-pipeline.md)

This document describes the complete audio chain of the JoyInside ESP32-S3 firmware, from microphone capture to cloud uplink, and from cloud downlink to speaker output: ES7210 capture → AFE (wake word/VAD/noise suppression/AGC) → OPUS encoding → WSS uplink; downlink TTS/MP3 → decode → elastic buffer/playback arbitration → ES8311 output. All constants, function signatures and configuration fields in this document are taken from the existing repository code, with no speculation.

---

## 1. Overview

The audio pipeline is split into three layers: the hardware layer (`main/hardware/board.c`: I2S/TDM channels, ES7210 four-microphone ADC, ES8311 DAC+PA, volume curve, input gain), the processing layer (`main/audio/audio.c`: capture callback, AFE events, OPUS encoding, playback and prompt-tone arbitration), and the transport layer (`main/joyinside/joyinside.c`: WebSocket uplink of binary audio frames, downlink TTS binary frames into the ring buffer). Audio processing itself is implemented by Espressif's `av_processor` component (see section 2.2); the firmware is only responsible for wiring the I/O callbacks, codec parameters and playback policy into that component.

---

## 2. Architecture and directory layout

```text
main/
├── audio/audio.c / audio.h       # Audio manager: init, capture callback, playback, prompt tones
├── audio/udp_sender.c / .h       # Mirror uplink audio to UDP (debug only, disabled by default)
├── hardware/board.c / board.h    # ES7210 + ES8311 + I2S channels
├── joyinside/joyinside.c         # WSS uplink/downlink, TTS ring buffer and playback task
├── joyinside/audio_message.c     # Cloud JSON protocol wrapper (including legacy base64 uplink)
├── mp3_stream.c / .h             # Streaming MP3 frame extractor (compiled, currently not enabled)
└── opus_encodec_decodec.c / .h   # Early standalone OPUS codec (not part of the build)
```

### 2.1 Build participation

In `SRCS` of `main/CMakeLists.txt`: `audio/audio.c`, `audio/udp_sender.c`, `hardware/board.c` and `mp3_stream.c` are compiled; `opus_encodec_decodec.c` **is commented out** (`#"opus_encodec_decodec.c"`); `recorder/udp_recorder.c` **is not in the `SRCS` list** (only `INCLUDE_DIRS` contains `./recorder`), so it is likewise not compiled — see [Debug tools](debug-tools.md).

Therefore the functions declared in `opus_encodec_decodec.h` such as `opus_init()`, `opus_encode_pcm()` and `opus_decodec_frame()` have **no implementation body** in this version, and any real call fails at link time with `undefined reference`. All current references to them in the repository are commented out or inside `#if 0`.

### 2.2 Dependencies and their origin

The audio processing capability comes from the managed component `jason-mao/av_processor`:

| Item | Value |
|------|-------|
| Dependency declaration | `main/idf_component.yml`: `jason-mao/av_processor: "^0.7.1"` |
| Actual version | `managed_components/jason-mao__av_processor/idf_component.yml` → `version: 0.7.1` |
| Component description / upstream | Audio/Video Processor module for ESP-GMF; `components/av_processor` in Espressif's `esp-adf` repository |
| License | Component `LICENSE` is the **Espressif Modified MIT License** (`SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT`), permitted only for use with Espressif products |
| Header license identifier | `include/audio_processor.h` and `include/av_processor_type.h` are headed with `SPDX-License-Identifier: Apache-2.0` |

> Note: the component `LICENSE` and the header SPDX identifiers disagree (Modified MIT vs. Apache-2.0).
> The component `LICENSE` takes precedence, and the component is recorded in the SBOM as
> `LicenseRef-Espressif-Modified-MIT`; this discrepancy is registered in the [Third-party component list](third-party.md) and in `NOTICE`.

The component interfaces actually used (all from `include/audio_processor.h`):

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

The close-style interfaces (`audio_recorder_close` / `audio_feeder_close` / `audio_playback_close` /
`audio_processor_mixer_close`) are used only in `audio_finish()`.

> `audio_recorder_read_data()` is declared in the header as returning `esp_err_t`, but the component
> implementation (`src/audio_processor.c`) actually does `return bytes_to_copy;`, i.e. it returns
> **the number of bytes read this time**; the firmware uses that return value as a byte count
> (`int len = audio_recorder_read_data(...)`).

---

## 3. Key data structures

### 3.1 Firmware-side context `audio_t`

Internal structure of `main/audio/audio.c` (not exposed publicly):

```c
typedef struct audio{
    bool running;
    audio_feeder_handle_t mp3;          /* Downlink TTS/MP3 decode-and-play pipeline */
    audio_play_handle_t prompt;         /* Local WAV prompt-tone player */
    joyinside_mutex_t *audio_play_mutex;
    ringbuf_handle_t rb;
    EventGroupHandle_t event;
    audio_recorder_handle_t recorder;   /* Capture + AFE + OPUS encoding pipeline */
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

### 3.2 Key constants

`main/audio/audio.c`:

```c
#define PLAY_FRAME_RATE             16000
#define PLAY_FRAME_BITS             16
#define PLAY_FRAME_MS               60
#define PLAY_FRAME_CHANNEL          4
#define PLAY_FRAME_BYTES            (((PLAY_FRAME_RATE) * (PLAY_FRAME_CHANNEL)) * (PLAY_FRAME_BITS) / 8 / 1000 * PLAY_FRAME_MS)
#define DRAIN_BUF_SIZE 128          /* recorder_drain_task read buffer */
```

Evaluated from the formula above: `PLAY_FRAME_BYTES = 16000 × 4 × 16 ÷ 8 ÷ 1000 × 60 = 7680` bytes.
`DRAIN_BUF_SIZE = 128` corresponds to one frame of OPUS bitstream (16 kbps × 60 ms ÷ 8 = 120 bytes).

`main/hardware/board.c`: `AUDIO_INPUT_SAMPLE_RATE` / `AUDIO_OUTPUT_SAMPLE_RATE` are both
`16000`; `AUDIO_CODEC_DMA_DESC_NUM = 4`, `AUDIO_CODEC_DMA_FRAME_NUM = 480`;
`BOARD_INPUT_DEFAULT_GAIN = 34.0`.

`main/joyinside/joyinside.c`: `TTS_RB_SIZE (1024*1024)` (downlink TTS ring buffer),
`BUF_SIZE 512` (number of bytes `tts_play_task` reads each time).

`main/joyinside/audio_message.c` (used by the legacy base64 uplink interface): `AUDIO_FRAME_MAX (8*1024)`,
`AUDIO_MAX (AUDIO_FRAME_MAX * 3 / 4)`.

### 3.3 Board-level hardware binding

| Signal | GPIO | Description |
|------|------|------|
| `AUDIO_I2S_GPIO_MCLK` | `GPIO_NUM_16` | Master clock, `I2S_MCLK_MULTIPLE_256` |
| `AUDIO_I2S_GPIO_WS` | `GPIO_NUM_45` | Frame sync |
| `AUDIO_I2S_GPIO_BCLK` | `GPIO_NUM_9` | Bit clock |
| `AUDIO_I2S_GPIO_DIN` | `GPIO_NUM_10` | ES7210 → S3 (TDM 4 slots) |
| `AUDIO_I2S_GPIO_DOUT` | `GPIO_NUM_8` | S3 → ES8311 (STD stereo) |
| `AUDIO_CODEC_PA_PIN` | `GPIO_NUM_48` | Power amplifier enable |
| `AUDIO_CODEC_I2C_SDA_PIN` / `SCL` | `GPIO_NUM_17` / `GPIO_NUM_18` | Codec control bus |

I2S channel: `I2S_NUM_0`, `I2S_ROLE_MASTER`; TX uses **STD mode** (16 bit, stereo,
`I2S_STD_SLOT_BOTH`), RX uses **TDM mode** (slot 0~3, `i2s_tdm_slot_mask_t slot_mask =
I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3`).

ES7210 enables four microphones: `ES7210_SEL_MIC1 | ES7210_SEL_MIC2 | ES7210_SEL_MIC3 | ES7210_SEL_MIC4`.
ES8311 works in `ESP_CODEC_DEV_WORK_MODE_DAC` with `use_mclk = true`,
`hw_gain.pa_voltage = 5.0`, `hw_gain.codec_dac_voltage = 3.3` and `hw_gain.pa_gain = 0.0`.

---

## 4. API and parameters

### 4.1 Public interfaces (`main/audio/audio.h`, verbatim)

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

| Function | Actual status | Description |
|------|----------|------|
| `audio_init(int run_level)` | Implemented | The capture/playback pipelines are created only when `run_level == 0`; a non-zero value initializes just the manager and the prompt-tone player |
| `audio_finish()` | Implemented | Stops the feeder and prompt tones, closes the mixer, player and recorder, and releases resources |
| `app_audio_play_prompt_wav(const char *uri)` | Implemented | Plays a WAV from SPIFFS; `uri` looks like `file://v/d/I_here.wav` |
| `app_audio_play(uint8_t *bin, int len)` | Implemented | Feeds a downlink audio frame to the `mp3` feeder, protected by `audio_play_mutex` |
| `app_audio_play_reset()` | Implemented | Flushes the cloud TTS ring buffer and resets `mp3_stream` |
| `app_audio_record_reset()` | Implemented (empty shell) | The function body contains only a commented-out `audio_recorder_resume()` |
| `app_audio_promppt_playing_get()` | Implemented | Returns `prompt_playing`; note the typo `promppt` |
| `app_audio_play_mp3()` / `app_audio_stop_mp3()` / `app_audio_mp3_state()` / `app_audio_pcm_out_reset()` / `app_audio_mp3_feed()` | **Declaration only, no definition** | No implementation body and no call site in the repository; calling them causes a link failure |

`audio.c` also contains two interfaces with no header declaration that `main.c` uses via `extern`:

```c
bool app_audio_asr_prompt();           /* Plays "file://v/d/s.wav" */
bool app_audio_exit_prompt(int num);   /* Plays file://v/d/voice_exit_%d.wav when num>0 */
```

### 4.2 Key callbacks on the capture path (inside `audio.c`)

```c
static esp_err_t audio_reco_read_cb(uint8_t *data, int data_size, void *ctx);
static esp_err_t audio_player_write_cb(uint8_t *data, int data_size, void *ctx);
static void audio_recorder_event_cb(audio_recorder_handle_t recorder, void *event, void *ctx);
static void prompt_play_event_cb(audio_play_state_t state, void *ctx);
static void recorder_drain_task(void *arg);
```

- `audio_reco_read_cb`: the only data entry point; it calls `board_input_data()` to read I2S.
  On a successful read, if proximity wake-up is enabled and WiFi is connected, it calls
  `prox_wakeup_mic_update_rms((int16_t *)data, (chunk_size * PLAY_FRAME_CHANNEL), PLAY_FRAME_CHANNEL)`;
  on a failed read it zeroes the buffer with `memset` and calls `vTaskDelay(pdMS_TO_TICKS(300))`.
- `audio_player_write_cb`: hands the decoded PCM to `board_output_data()` to write to ES8311.
- `audio_reco_write_cb`: empty implementation that only emits one debug log line.

### 4.3 Uplink transmission

```c
int joyinside_ws_write_bin(unsigned char *bin, int len);   /* joyinside.c, no header declaration */
int udp_sender_send(const void *data, int len);            /* main/audio/udp_sender.h */
```

`recorder_drain_task` (priority 10, 4 KB stack, pinned to core 1, stack in PSRAM) loops:
`audio_recorder_read_data(_g_audio->recorder, audio_data, DRAIN_BUF_SIZE)` fetches one frame, and only
when `joyinside_cloud_is_connected() && chat_capture_get()` is true does it send it uplink through
`joyinside_ws_write_bin()` and then, on success, call `udp_sender_send()` to mirror a copy; when there is
no data it calls `vTaskDelay(pdMS_TO_TICKS(30))`.

> `udp_sender_send()` first checks `static bool _udp_send_enalbe`, which is initialized to `false`
> in `udp_sender.c` and **never assigned anywhere**, so this mirror send currently always returns
> `-1` (see [Debug tools](debug-tools.md)).

---

## 5. Processing flow

### 5.1 Uplink: capture → AFE → OPUS → WSS

```mermaid
flowchart LR
    A[ES7210 4-mic TDM] --> B[board_input_data]
    B --> C[audio_reco_read_cb]
    C --> D[prox_wakeup_mic_update_rms]
    C --> E[AFE AEC/NS/AGC/wake word]
    E --> F{Wake word hit}
    F -- yes --> G[wakeup callback: chat_capture_set true + JOYINSIDE_WAKEUP_EVENT]
    E --> I[OPUS encoding 16kbps 60ms mono]
    I --> J[recorder FIFO]
    J --> K[recorder_drain_task 128B per read]
    K --> L{Cloud connected and chat_capture}
    L -- yes --> M[joyinside_ws_write_bin binary frame]
    M --> N[udp_sender_send mirror - disabled by default]
    L -- no --> O[Drop the frame]
```

### 5.2 Downlink: WSS → decode → playback

```mermaid
flowchart LR
    A[WSS BINARY frame] --> B[rb_write to the 1MB TTS ring buffer]
    B --> C[tts_play_task reads 512B]
    C --> D{audio_enable and speaker_enable?}
    D -- yes --> E[board_enable_output true]
    D -- no --> C
    E --> F[app_audio_play takes the lock]
    F --> G[audio_feeder_feed_data MP3 decode]
    G --> H[audio_player_write_cb]
    H --> I[board_output_data]
    I --> J[ES8311 DAC + PA]
```

### 5.3 Prompt tones and playback arbitration

The prompt-tone player `audio_playback` touches the lock only during the lifetime of a prompt tone; capture and uplink are unaffected:

1. Business code calls `app_audio_play_prompt_wav(uri)`; inside, the function first calls `app_audio_play_reset()`
   to flush the cloud TTS ring buffer, then calls `audio_playback_play()`;
2. `prompt_play_event_cb` receives `AUDIO_PLAY_STATE_PLAYING`: it sets `prompt_playing = true`,
   and takes the `audio_play_mutex` lock (after that, `app_audio_play()` feeding TTS blocks and waits);
3. On `FINISHED` / `STOPPED` / `ERROR`: it releases the lock, calls `board_enable_output(false)` to turn off
   the power amplifier, and sets `prompt_playing = false`.

Because `prompt_cfg.block_until_done = true` and `priority = 100`, the prompt tone is the highest-priority
audio output request; `recorder_drain_task` and `audio_recorder_event_cb` keep working as usual during that time.

---

## 6. Configuration items (actual values)

### 6.1 Capture / AFE (inside `audio_init()`, `run_level == 0`)

| Configuration field | Value | Source |
|----------|------|------|
| `mgr_cfg.mic_layout` | `"MRMM"` | `strcpy(mgr_cfg.mic_layout, "MRMM")` |
| `mgr_cfg.play_io.audio_info` | 1 channel / 16 bit / 16000 Hz | `audio_init` |
| `recorder_task_config` | `task_core = 1`, `task_stack_in_ext = true` | `audio_init` |
| `afe_feed_task_config` | `task_stack = 128*1024`, `task_stack_in_ext = true` (`task_core` not overridden, takes the macro default `0`) | `audio_init` |
| `afe_fetch_task_config` | `task_stack = 32*1024`, `task_stack_in_ext = true` (`task_core` takes the macro default `1`) | `audio_init` |
| `rcfg.afe_config.frontend_type` | `AV_PROCESSOR_FRONTEND_TYPE_AFE` | `audio_init` |
| `rcfg.afe_config.mode.afe.afe_mode` / `afe_type` | `AFE_MODE_HIGH_PERF` / `AFE_TYPE_FD` | `audio_init` |
| `algo_mask` | `AV_PROCESSOR_AFE_FLAG_AEC_ENABLE \| AV_PROCESSOR_AFE_FLAG_AI_MODE_WAKEUP \| AV_PROCESSOR_AFE_FLAG_NS_ENABLE \| AV_PROCESSOR_AFE_FLAG_AGC_ENABLE` | Production build |
| `algo_mask` (appended) | The 4 items above `\| AV_PROCESSOR_AFE_FLAG_VAD_ENABLE` | `CONFIG_TD_ENABLE_DEBUG_LOG` only |
| `vad_mode` / `vad_min_speech_ms` / `vad_min_noise_ms` | `4` / `64` / `300` | `CONFIG_TD_ENABLE_DEBUG_LOG` only |
| `wakeup_end_time_ms` / `wakeup_time_ms` | `8000` / `10000` | `CONFIG_TD_ENABLE_DEBUG_LOG` only |

> The `afe_config` of the baseline macro `DEFAULT_AUDIO_RECORDER_CONFIG()` comes from
> `DEFAULT_AV_PROCESSOR_CUSTOM_CONFIG()` (`vad_min_noise_ms = 1000`, and it does not initialize
> `wakeup_end_time_ms` / `wakeup_time_ms`), so those two items are only assigned as in the table above in debug builds.

### 6.2 OPUS encoding

```c
rcfg.encoder_cfg.format = AV_PROCESSOR_FORMAT_ID_OPUS;
rcfg.encoder_cfg.params.opus.bitrate = 16000;
rcfg.encoder_cfg.params.opus.enable_vbr = false;
rcfg.encoder_cfg.params.opus.audio_info.channels = 1;
rcfg.encoder_cfg.params.opus.audio_info.frame_duration = 60;
rcfg.encoder_cfg.params.opus.audio_info.sample_bits = 16;
rcfg.encoder_cfg.params.opus.audio_info.sample_rate = 16000;
```

That is: **16 kHz / mono / 16 bit / 60 ms frames / 16 kbps CBR**.

### 6.3 Downlink MP3 decoding and player

| Configuration field | Value |
|----------|------|
| `mp3_d_cfg.format` | `AV_PROCESSOR_FORMAT_ID_MP3` |
| `mp3_cfg.feeder_task_config` | `task_core = 1`, `task_stack = 32*1024`, `task_prio = 7`, `task_stack_in_ext = true` |
| `prompt_cfg.task_config` | `task_prio = 8`, `task_core = 1`, `task_stack_in_ext = true` |
| `prompt_cfg.block_until_done` / `priority` | `true` / `100` (`AUDIO_POLICY_PRIORITY_DEFAULT` is 0, so the prompt tone has the highest priority) |

### 6.4 Elastic buffer watermarks

The following code sits inside `#ifdef USE_AUDIO_AUTO_SPEED`, while the top of the file contains
`#undef USE_AUDIO_AUTO_SPEED`, so **this branch is not compiled in the current build** and is kept only
as an evolution reference:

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

A single frame of `1920` bytes = 240 samples/channel × 4 channels × 2 bytes ≈ 15 ms, so the watermark
values are **frame counts**, and the millisecond numbers in the comments are their approximate conversions.
`pcm_output_cb` in the same branch only outputs when
`speaker_enable_get() && audio_enable_get()`.

### 6.5 Mixing

Although `audio_processor_mixer_open()` and `audio_processor_mixer_close()` are provided by
`av_processor`, the open call in this firmware is commented out with `#if 0` (the code is left as is).
The actual "mixing/arbitration" is done by the combination of `audio_play_mutex`, the `prompt_playing`
flag and `board_enable_output()`: the prompt tone holds `audio_play_mutex` exclusively while it plays, so
TTS feeding has to wait for that lock; when the prompt tone ends, the amplifier output is turned off.

---

## 7. Typical usage

### 7.1 Playing a local prompt tone

```c
#include "audio.h"

/* Wake-up acknowledgement; the file lives in the voice partition (mount point /v),
   with a path like file://v/d/xxx.wav */
app_audio_play_prompt_wav("file://v/d/I_comeon.wav");

/* Check whether the prompt tone is still playing, e.g. to gate the latency probe
   or microphone behavior */
bool playing = app_audio_promppt_playing_get();
```

Actual call sites in `main/main.c` include `wifi_connecting.wav`, `net_connect_success.wav`,
`wifi_connect_failed.wav`, `please_connect.wav`, `reset.wav`, `I_here.wav` /
`I_here2.wav` and `I_comeon.wav`; `main/ble.c` uses `config_connecting.wav`.

### 7.2 Playing cloud downlink audio

Business code does not need to call `app_audio_play()` directly — `tts_play_task` in
`joyinside.c` already takes data from `_g_joyinside->rb`, opens the output according to
`audio_enable_get() && speaker_enable_get()`, and then calls
`app_audio_play((uint8_t *)buf, ret)` (each `rb_read` returns at most `BUF_SIZE` = 512 bytes).

### 7.3 Interrupting current playback from business code

```c
app_audio_play_reset();                        /* Flush the TTS ring buffer + reset mp3_stream */
joyinside_cloud_chat_interrupt();              /* Tell the cloud to interrupt (requires a connection) */
```

`wake_up_process` in `main/main.c` is exactly this: first `app_audio_play_reset()`, then, depending on
`chat_status_get()`, decide whether to send `audio_finish` / `interrupt` and play a prompt tone.

### 7.4 Adjusting volume and input gain

`board_set_output_volume(60)` (0-100, going through the ES8311 volume curve), `board_input_set_gain(34.0f)`
(default `BOARD_INPUT_DEFAULT_GAIN`), `board_input_get_gain()` (returns 34.0 when the board is not initialized).

---

## 8. Troubleshooting and caveats

| Symptom | Key log / location | Cause and handling |
|------|-----------------|-----------|
| No sound right after power-on, log stops at I2S init | `i2s_new_channel error: %d`, `i2s_channel_init_std_mode error`, `i2s_channel_init_tdm_mode error` (`board.c`) | The I2S channel is occupied or the pins conflict; TX/RX in `board.c` share `I2S_NUM_0`, so check whether another module requests it at the same time |
| Codec does not come up | `audio_codec_new_i2s_data return nullptr.`, `es8311_codec_new return nullptr.`, `audio_codec_new_i2c_ctrl es7210 return nullptr.` | Wrong I2C address or no response on the bus; ES8311/ES7210 use `ES8311_CODEC_DEFAULT_ADDR` / `ES7210_CODEC_DEFAULT_ADDR` |
| Capture pipeline creation fails | `audio_recorder_open failed: %d`, `audio_manager_init failed: %d` | The AFE model is not packaged correctly or memory is insufficient; `afe_feed_task_config.task_stack` is already 128 KB and lives in PSRAM |
| Downlink playback pipeline creation fails | `Failed to open opus feeder player`, `Failed to run audio feeder.` | Note the log text says "opus feeder", but an MP3 decoder is what is actually configured |
| Wake word does not respond | Missing AFE event logs (`AFE event: WAKEUP_START`) | Confirm `algo_mask` contains `AV_PROCESSOR_AFE_FLAG_AI_MODE_WAKEUP`; confirm the vendor wake word matches the `select SR_WN_*` in `main/Kconfig.projbuild` |
| Woken up but no uplink | `>>>>>>>> joyinside_ws_write_bin error.` (`audio.c`) | WSS has disconnected but `joyinside_cloud_is_connected()` still returns true; also check `chat_capture_get()` |
| Audio present but high latency | `[LAT] t%u SEND_SLOW cost=%dms` (debug builds only) | `cost > 60000` microseconds means the TCP send buffer is backing up, which inflates X for that turn — see [Debug tools](debug-tools.md) |
| Silent after a prompt tone | `board_enable_output(false)` | `prompt_play_event_cb` turns off the amplifier on FINISHED/STOPPED/ERROR; subsequent TTS calls `board_enable_output(true)` again |
| Capture stalls for 300 ms | `vTaskDelay(pdMS_TO_TICKS(300))` in `audio_reco_read_cb` | `board_input_data()` returned a negative value (input not enabled); check whether `board_enable_input(true)` has been called |

Other caveats:

- `audio_init()` allocates with `heap_caps_malloc(sizeof(audio_t) + PLAY_FRAME_BYTES, MALLOC_CAP_SPIRAM)`
  but only calls `memset(_g_audio, 0x00, sizeof(audio_t))`; the extra 7680 bytes are currently unused.
- `audio_init()` returns `JOYINSIDE_OK` / `JOYINSIDE_ERR_NO_MEM` / `JOYINSIDE_ERR_FAIL`
  (defined in `components/joyinside_util/joyinside_err.h`), and internal failure paths all go through
  `audio_finish()` for cleanup.
- The creation statement of `mp3_stream` is wrapped in `#if 0` (inside the `run_level == 0` branch), so it is
  never initialized currently; `app_audio_play_reset()` relies on the null-pointer guard in `mp3_stream_reset()`.
- Do not use `printf` directly for audio debug output, as it blocks real-time tasks; use `joyinside_log_debug` consistently.

---

## Related documents

- [Debug tools](debug-tools.md)
- [AI cloud connection guide](Joyinside.md)
- [Main application-layer API](main.md)
- [Boot and provisioning flow](boot-and-provisioning.md)
- [Proximity wake-up](prox-wakeup.md)
- [Third-party component list](third-party.md)
- [Open source compliance](compliance.md)
- [Documentation index](index.md)

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
