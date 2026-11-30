# JoyInside API Reference
> English | [简体中文](../api-reference.md)

This document collects, module by module, every public function declaration in `main/` and `components/`, as a quick reference for signatures, parameters and return values. Each entry is taken directly from the corresponding header: function names, parameter types, parameter names and return types match the headers verbatim. For semantic details and usage examples see the detailed document of each module; this document does not restate the implementation.

---

## Overview

### Scope

- **Included**: public function declarations from the 74 project-owned headers under `main/` and `components/`; 63 of them contain function declarations, all collected in this document.
- **Excluded**: the third-party components `components/cJSON`, `components/uthash`, `components/esp_cron`, `components/esp_lcd_nv3022b`, `components/sr_ringbuf`, as well as `components/xcp_client/thirdparty/` (curve25519, ed25519, socket HAL and other vendored code).
- **Headers without functions**: the following 11 headers contain only macros, enums, structs or data arrays and no function declarations — `main/state.h`, `main/version.h` (see "Version and hardware identification"), `main/voice_exit_0_16k.h` (prompt tone PCM array), `main/dev_info/dev_config.h`, `main/scheduler/utlist.h`, `main/xiot_cloud/object_model.h`, `main/uart_protocol/joyinside_common.h`, `main/uart_protocol/joyinside_format.h`, `main/joyinside/params.h`, `components/xcp_client/src/xcp_demo.h`, `components/joyinside_util/joyinside_err.h` (error codes in 12.6).
- **Conditional compilation**: when a declaration sits in an `#if`/`#if 0` branch it is collected as written in the header, and its availability is stated in that module's notes (for example the declarations in `main/lat_probe.h` depend on `CONFIG_TD_ENABLE_DEBUG_LOG`, and `bat_monitor_*` in `components/battery/battery.h` sits inside `#if 0`).

### Version and hardware identification

```c
/* main/version.h */
#define FIRM_VERSION "1.7.19"   /* firmware version */
#define HW_OEM "JD"             /* hardware OEM identifier */
#define HW_VERSION "V1"         /* hardware version */
```

Firmware version `1.7.19`, ESP-IDF v5.5.x, chip ESP32-S3 (16 MB flash, A/B OTA dual partitions).

### Documentation conventions

- Signature lines keep the original header spelling (including `()`-style declarations without parameters, such as `bool chat_status_get();`); only declarations split across lines are merged into one line.
- The description column only states semantics that can be confirmed directly from the header and implementation; parameter types and return types are not repeated in the tables.
- The `> **Note**` block in each section summarizes that module's constraints, conditional compilation and known limitations.

### Counting rules

- Function count = declarations in the headers that end with `;`, sit at top level and contain `(` (excluding `typedef` function pointers and macros).
- When the same declaration appears more than once in one header it is collected once, and the coverage table gives both the "declaration count" and the "unique function count".
- The numbers in the coverage table come from a script that compares the headers with this document in both directions; the last section gives the per-module verification result.

### How to read this document

1. Locate a section through the "Module index" first;
2. Within a section, entries are grouped by header and the tables give the full signature plus a one-sentence description;
3. When you need parameter meanings, return value semantics or usage examples, jump to the detailed document of that module (linked at the start of each chapter).

### Module index

| Chapter | Module | Headers | Public functions | Detailed document |
|------|------|---------|-----------|---------|
| 1 | Global state and dialogue control | 1 | 30 | [Main application-layer API](main.md) |
| 2 | Audio subsystem: playback, Opus codec and MP3 stream parsing | 4 | 33 | [Main application-layer API](main.md) |
| 3 | Board abstraction, LCD and device information | 3 | 28 | [Main application-layer API](main.md) |
| 4 | Task monitoring, latency probe and UDP recording (debug tools) | 3 | 16 | [Main application-layer API](main.md) |
| 5 | Timer scheduling and cron alarms | 3 | 24 | [Main application-layer API](main.md) |
| 6 | Proximity wake-up (prox_wakeup) | 6 | 26 | [Main application-layer API](main.md) |
| 7 | UART protocol and MCU OTA | 5 | 49 | [UART protocol](uart-protocol.md) · [MCU OTA](MCU_OTA.md) |
| 8 | The module's own OTA | 1 | 4 | [OTA](OTA.md) |
| 9 | XIoT property-model cloud connection (xiot_cloud) | 6 | 49 | [Joyinside cloud connection](Joyinside.md) |
| 10 | JoyInside AI channel (joyinside) | 8 | 56 | [Joyinside cloud connection](Joyinside.md) |
| 11 | Logging (joyinside_log) | 1 | 5 | [Log component](log.md) |
| 12 | Common utility library (joyinside_util) | 5 | 36 | [Utility library](util.md) |
| 13 | WiFi management (wifi_manager) | 1 | 18 | [Components API](components.md) |
| 14 | BLE provisioning and services (nimble_app) | 8 | 45 | [Components API](components.md) |
| 15 | XCP cloud client (xcp_client) | 5 | 55 | [Components API](components.md) |
| 16 | XMODEM transfer (xmodem) | 2 | 12 | [MCU OTA](MCU_OTA.md) |
| 17 | Battery monitoring (battery) | 1 | 6 | [Components API](components.md) |

Total: **63** headers and **494** function declarations (**492** unique functions after de-duplication).

---

## 1. Global state and dialogue control

`main/joyinside_global.h` exposes all dialogue/enable switches plus the system status read/write interfaces. The global instance is
`extern joyinside_global_t *_global;`. Except for `audio_tts_enable_set()`, every setter has no effect while `_global` is
uninitialized (`bool` setters return `false`, `void` setters return immediately); switches that need persistence are stored
through the `dev_info` KV interface (for the keys see the dev_info chapter of [Main application-layer API](main.md)).

Further reading: [Main application-layer API](main.md) · [Boot and provisioning flow](boot-and-provisioning.md)

### 1.1 `main/joyinside_global.h`

| Function signature | Description |
|---------|------|
| `bool chat_full_duplex_set(bool enable);` | Set full-duplex mode, written to KV (`fd`) |
| `bool chat_full_duplex_get();` | Read full-duplex mode |
| `bool chat_persistent_dialogue_set(int sec);` | Set the continuous dialogue timeout in seconds, written to KV (`pd`) |
| `int chat_persistent_dialogue_get();` | Read the continuous dialogue timeout in seconds |
| `bool chat_status_get();` | Query whether a dialogue is in progress |
| `void chat_status_set(bool chat);` | Set the dialogue state |
| `bool chat_capture_set(bool);` | Enable/disable uplink capture; a `false`→`true` edge triggers the latency probe W anchor |
| `bool chat_capture_get();` | Query whether uplink capture is enabled |
| `char *did_get();` | Get the device DID string |
| `int did_set(char *did);` | Set the device DID, returns `joyinside_err_t` (0 on success) |
| `char *cert_token_get();` | Get the cloud certificate token |
| `int cert_token_set(char *token);` | Set the certificate token, returns `joyinside_err_t` (0 on success) |
| `void cert_token_release();` | Release the certificate token memory |
| `int system_status_get();` | Read the system status (`system_status_t`) |
| `void system_status_set(int status);` | Set the system status |
| `bool audio_enable_get();` | Query the master audio switch (KV `ae`) |
| `void audio_enable_set(bool);` | Set the master audio switch and persist it |
| `bool mic_enable_get();` | Query microphone enable (KV `me`) |
| `void mic_enable_set(bool enable);` | Set microphone enable and persist it |
| `bool speaker_enable_get();` | Query speaker enable (KV `se`) |
| `void speaker_enable_set(bool enable);` | Set speaker enable and persist it |
| `void audio_tts_enable_set(bool enable);` | Set TTS enable and persist it (KV `tts_e`) |
| `bool audio_tts_enable_get();` | Query TTS enable |
| `bool voice_wakeup_get();` | Query the voice wake-up switch (KV `vw`) |
| `bool voice_wakeup_set(bool enable);` | Set the voice wake-up switch and persist it |
| `bool voice_wakeup_nearby_get();` | Query the proximity wake-up switch (KV `nw`) |
| `bool voice_wakeup_nearby_set(bool enable);` | Set the proximity wake-up switch and persist it |
| `void joyinside_set_vol(int);` | Set the volume, persist it (KV `vol`) and push it to the board output |
| `void reset_chat_wakeup_timer();` | Reset the dialogue timer to 30 seconds during a dialogue |
| `void reset_chat_timer_by_persistent();` | Reset the dialogue timer to `persistent_dialogue` seconds during a dialogue |

> Duplicate declarations in the header: `audio_tts_enable_set`, `audio_tts_enable_get`; listed only once here.

> **Note**
>
> - When `chat_capture_set()` changes from `false` to `true` it calls `lat_mark_capture_open()` to open the latency probe W anchor.

---

## 2. Audio subsystem: playback, Opus codec and MP3 stream parsing

`main/audio/audio.h` handles audio subsystem initialization, prompt tone/MP3 playback and uplink capture state reset;
`main/opus_encodec_decodec.h` wraps the Opus codec tasks and queues; `main/mp3_stream.h` is a dependency-free
MP3 frame parser (frame sync, ID3 skipping, Xing/VBRI parsing) that only splits a "byte stream → complete MP3 frames"
and does no decoding; `main/audio/udp_sender.h` is a UDP mirror sender used for debugging. For the full pipeline see the audio chapter of [Main application-layer API](main.md).

Further reading: [Main application-layer API](main.md)

### 2.1 `main/audio/audio.h`

| Function signature | Description |
|---------|------|
| `void audio_finish();` | Deinitialize the audio subsystem |
| `int audio_init(int run_level);` | Initialize the audio subsystem; `run_level` is the run level |
| `bool app_audio_play_prompt_wav(const char *uri);` | Play the prompt tone WAV at the given URI, returns whether it succeeded |
| `bool app_audio_play(uint8_t *bin, int len);` | Play a block of in-memory audio data, returns whether it succeeded |
| `bool app_audio_play_mp3(const char *uri);` | Play the MP3 at the given URI, returns whether it succeeded |
| `bool app_audio_stop_mp3();` | Stop MP3 playback |
| `audio_play_state_t app_audio_mp3_state();` | Query the MP3 playback state (`audio_play_state_t`) |
| `void app_audio_pcm_out_reset();` | Reset the PCM output buffer |
| `void app_audio_play_reset();` | Reset the playback state |
| `void app_audio_record_reset();` | Reset the recording state |
| `bool app_audio_promppt_playing_get();` | Query whether a prompt tone is playing |
| `void app_audio_mp3_feed(uint8_t *data, int len);` | Feed data into the MP3 decode channel |

### 2.2 `main/audio/udp_sender.h`

| Function signature | Description |
|---------|------|
| `int udp_sender_open(void);` | Create a UDP send fd for the default destination, returns -1 on failure |
| `int udp_sender_open_to(const char *ip, uint16_t port);` | Create a UDP send fd for the given IP/port, returns -1 on failure |
| `int udp_sender_send(const void *data, int len);` | Send data to the configured destination, returns the byte count or -1 |
| `void udp_sender_close();` | Close and release the UDP send fd |

### 2.3 `main/opus_encodec_decodec.h`

| Function signature | Description |
|---------|------|
| `QueueHandle_t opus_get_encodec_queue();` | Get the encoder output queue handle |
| `int opus_decodec_frame(uint8_t *data, int len);` | Decode one frame of Opus data |
| `void opus_decodec_reset();` | Reset the decoder |
| `int opus_encode_pcm(uint8_t *pcm, int len);` | Encode a block of PCM data |
| `int opus_encode_pcm_reset();` | Reset the encoder |
| `void opus_encodec_queue_reset();` | Flush the encoder output queue |
| `void opus_deinit();` | Deinitialize the Opus codec |
| `int opus_init();` | Initialize the Opus codec |
| `int opus_encode_start();` | Start the encode task |
| `int opus_encode_stop();` | Stop the encode task |
| `int opus_decode_start();` | Start the decode task |
| `int opus_decode_stop();` | Stop the decode task |
| `int opus_get_decode_count();` | Read the decoded frame counter |

### 2.4 `main/mp3_stream.h`

| Function signature | Description |
|---------|------|
| `mp3_stream_t *mp3_stream_init();` | Create and initialize an MP3 stream parser (heap allocated) |
| `void mp3_stream_deinit(mp3_stream_t *st);` | Free the MP3 stream parser |
| `void mp3_stream_reset(mp3_stream_t *st);` | Clear the buffer and parse state, used when switching data sources |
| `void mp3_stream_feed(mp3_stream_t *st, const uint8_t *data, size_t size, mp3_frame_cb cb_frame, mp3_vbr_cb cb_vbr, void *user);` | Feed data and call back with complete audio frames and VBR headers |

### 2.5 Key types

| Type | Description |
|------|------|
| `mp3_stream_t` | Parser state: 32 KB accumulation buffer, valid length, frame sync/VBR check/ID3 skip flags |
| `mp3_frame_info_t` | Frame information: bitrate, sample rate, padding, frame length, samples per frame, MPEG version, layer, channel mode |
| `mp3_vbr_type_t` | `VBR_NONE` / `VBR_XING` (including the CBR Info header) / `VBR_VBRI` |
| `mp3_vbr_info_t` | VBR metadata: type, total frames, total bytes (0 means not provided) |
| `mp3_frame_cb` / `mp3_vbr_cb` | Audio frame callback / VBR header callback prototypes |

> **Note**
>
> - `mp3_stream_t` contains an `MP3_ACC_BUF_SIZE` (32 KB) accumulation buffer, so `mp3_stream_init()` allocates about 32 KB of heap at once.
> - `mp3_stream_feed()` delivers frames through synchronous callbacks on the calling stack (the source calls `cb_frame` directly); do not re-enter `mp3_stream_feed()` from inside a callback.
> - `app_audio_promppt_playing_get()` keeps the original header spelling (`promppt`); the header is authoritative when calling it.

---

## 3. Board abstraction, LCD and device information

`board.h` is the board-level facade for all audio input/output: the input (microphone array) and output (speaker) devices
are provided by the concrete board implementation and upper layers access them only through `board_*`; `lcd_nv3002b.h` is the optional
driver for the NV3002B LCD; `dev_info.h` provides the KV key macros, per-key read/write of device information and the boot
information integrity check.

Further reading: [Main application-layer API](main.md) · [Multi-vendor customization](vendor-customization.md)

### 3.1 `main/hardware/board.h`

| Function signature | Description |
|---------|------|
| `board_t *get_board_instance();` | Get the board singleton pointer |
| `void *board_get_output_dev();` | Get the output device object |
| `void *board_get_input_dev();` | Get the input device object |
| `joyinside_err_t board_init();` | Initialize the board level, returns `joyinside_err_t` |
| `void board_finish();` | Deinitialize the board level |
| `int board_start();` | Start the board data stream, returns 0 on success |
| `void board_set_output_volume(int volume);` | Set the output volume |
| `void board_get_output_volume(int *volume);` | Read the output volume (pointer out-parameter) |
| `void board_enable_input(bool enable);` | Enable/disable the input device |
| `void board_enable_output(bool enable);` | Enable/disable the output device |
| `void board_enable(bool enable);` | Enable/disable input and output together |
| `bool board_is_enable();` | Query the overall board enable state |
| `bool board_input_is_enable();` | Query the input device enable state |
| `bool board_output_is_enable();` | Query the output device enable state |
| `int board_input_data(int16_t *data, int size);` | Write captured PCM data, returns the processing result |
| `int board_output_data(int16_t *data, int size);` | Write playback PCM data, returns the processing result |
| `void board_input_set_gain(float gain);` | Set the input gain (float) |
| `int board_input_get_gain();` | Read the input gain (integer) |
| `int board_output_set_volume_map(volume_map_params_t *);` | Set the output volume mapping curve |

### 3.2 `main/hardware/lcd_nv3002b.h`

| Function signature | Description |
|---------|------|
| `esp_err_t lcd_nv3002b_init(void);` | Initialize the NV3002B LCD |
| `bool lcd_nv3002b_is_ready(void);` | Query whether the LCD is ready |
| `esp_lcd_panel_handle_t lcd_nv3002b_get_panel(void);` | Get the `esp_lcd_panel_handle_t` handle |
| `esp_err_t lcd_nv3002b_clear(uint16_t rgb565_color);` | Clear the screen with an RGB565 color |
| `esp_err_t lcd_nv3002b_test_pattern(void);` | Display a test pattern |
| `esp_err_t lcd_nv3002b_show_hello(void);` | Display the Hello text |

### 3.3 `main/dev_info/dev_info.h`

| Function signature | Description |
|---------|------|
| `int get_info_by_key(char *key, char *buf, int len);` | Read device information by key into `buf` |
| `int set_info_by_key(char *key, char *buf, int len);` | Write device information by key |
| `info_status_t devinfo_check();` | Check device information integrity, returns `info_status_t` |

> **Note**
>
> - The `size` of `board_input_data()` / `board_output_data()` is a byte count and is passed through directly to `esp_codec_dev_read()` / `esp_codec_dev_write()`.
> - `board_output_set_volume_map()` supports linear, logarithmic and custom 11-point curves (`volume_map_params_t`).

---

## 4. Task monitoring, latency probe and UDP recording (debug tools)

All three modules serve joint debugging and performance analysis and are zero-intrusion for business code by default:
`task_monitor.h` samples task stack high-water marks/CPU usage and prints socket usage;
`lat_probe.h` marks end-to-end latency with a single clock (`esp_timer`), is controlled by `CONFIG_TD_ENABLE_DEBUG_LOG`, and
degrades to empty macros when that is off; `udp_recorder.h` provides a UDP-heartbeat hot switch for dual-path recording (port 3333 for control, 3334 for data).
For troubleshooting techniques see [Main application-layer API](main.md) and [Quick start](quick-start.md).

Further reading: [Main application-layer API](main.md) · [Quick start](quick-start.md)

### 4.1 `main/task_monitor.h`

| Function signature | Description |
|---------|------|
| `esp_err_t get_tasks_info(task_info_t *info_array, size_t *num_tasks);` | Collect all task information into the caller's array; `*num_tasks` carries the capacity in and the actual count out |
| `void print_tasks_info(void);` | Print details of all tasks (similar to top) |
| `void print_socket_info(void);` | Print the number of LWIP-occupied sockets and the fd list |

### 4.2 `main/lat_probe.h`

| Function signature | Description |
|---------|------|
| `uint32_t lat_now_ms(void);` | Read the monotonic clock (milliseconds) |
| `void lat_turn_begin(void);` | Start a new measurement round and clear this round's anchors |
| `uint32_t lat_get_turn_id(void);` | Read the current round id, 0 means no round has started |
| `void lat_mark_wakeup(void);` | Mark the W start: the AFE detected the wake word |
| `void lat_mark_capture_open(void);` | Mark the W end: uplink capture switches from off to on |
| `void lat_mark_vad_end(void);` | Mark the X start: the AFE decided the user stopped speaking |
| `void lat_mark_asr_final(uint32_t t_final_ms);` | Mark the X end / Y start: first ASR `IS_FINAL` received |
| `void lat_mark_tts_bin(void);` | Mark the Y end: first TTS binary frame of this round received |

### 4.3 `main/recorder/udp_recorder.h`

| Function signature | Description |
|---------|------|
| `void udp_recorder_init(void);` | Start the heartbeat listener and recording sender tasks (call once only) |
| `bool udp_recorder_is_recording(void);` | Query whether the PC has requested recording |
| `void udp_recorder_feed_raw(const int16_t *buf, int samples_per_ch, int channels);` | Feed raw MIC data (TDM interleaved int16) |
| `void udp_recorder_feed_afe(const int16_t *buf, int bytes);` | Feed AFE-processed data (single-channel int16) |
| `void udp_recorder_mark_wakeup(void);` | Mark the next AFE packet with the wake-up flag |

> **Note**
>
> - When `CONFIG_TD_ENABLE_DEBUG_LOG` is off the `lat_*` family is defined as macros (returning 0 or an empty statement), so callers need no conditional compilation; the function declarations are visible only when that option is on.
> - With recording off, `udp_recorder_feed_*()` reads one flag and returns, so it can be called directly from real-time audio tasks.

---

## 5. Timer scheduling and cron alarms

`main/scheduler/` provides two timer facilities: `device_timer.h` targets the property-model "device timer/countdown" (at most
`TIMER_PROP_MAX_NUM`=25 entries, persisted as `timer_blob`), while `timer_scheduler.h` is a general task scheduler
(supporting periodic, delayed, weekly, monthly and one-shot tasks; one-shot tasks are deleted by id). `main/cron_alarm.h` builds on
`esp_cron` to add, remove and modify cron alarm slots and control playback. For how the three relate and the full flow see
[Main application-layer API](main.md).

Further reading: [Main application-layer API](main.md)

### 5.1 `main/scheduler/device_timer.h`

| Function signature | Description |
|---------|------|
| `int device_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid);` | Set the timer property of a `piid` (timestamp, countdown, on/off, valid bit) |
| `timer_prop_t *device_get_timer(uint32_t piid);` | Get the timer property pointer of a `piid` |
| `esp_err_t device_timer_init(void);` | Initialize the device timer module |
| `int set_timer_props(void);` | Write the in-memory timer properties to KV |
| `int get_timer_props(void);` | Restore the timer properties from KV |
| `int timer_props_reset(void);` | Reset all timer properties |

### 5.2 `main/scheduler/timer_scheduler.h`

| Function signature | Description |
|---------|------|
| `void timer_scheduler_task(void *arg);` | Scheduler task main loop |
| `timer_task_t *create_oneshot_task_delay(const char *name, uint32_t delay_seconds, timer_scheduler_callback timer_cb, void *user_data);` | Create a one-shot task that runs after N seconds |
| `timer_task_t *create_oneshot_task_timestamp(const char *name, uint32_t timestamp, timer_scheduler_callback timer_cb, void *user_data);` | Create a one-shot task that runs at the given timestamp |
| `int delete_oneshot_task(uint32_t id);` | Delete a one-shot task by task id |
| `esp_err_t timer_manager_init(void);` | Initialize the timer manager |
| `esp_err_t timer_manager_init_evloop(void);` | Initialize the timer manager in event loop mode |
| `esp_err_t timer_manager_stop_evloop(void);` | Stop the timer manager running in event loop mode |

### 5.3 `main/cron_alarm.h`

| Function signature | Description |
|---------|------|
| `char *alarm_job_get_schedule(int job_index);` | Read the cron expression of the given alarm slot |
| `bool alarm_job_get_enable(int job_index);` | Read the enable state of the given alarm slot |
| `char *alarm_job_get_text(int job_index);` | Read the ring text of the given alarm slot |
| `bool alarm_job_get_used(int job_index);` | Read whether the given alarm slot is in use |
| `int alarm_job_get_mode(int job_index);` | Read the alarm mode of the given alarm slot |
| `int alarm_job_get_play_mode(int job_index);` | Read the playback mode of the given alarm slot |
| `void alarm_play_stop();` | Stop alarm playback |
| `joyinside_err_t cron_alarm_job_modify(int index, char *schedule, bool enable, bool used, uint8_t play_mode, uint8_t alarm_mode, int _alarm_text_len, char *_alarm_text);` | Create or modify the alarm in the given slot |
| `joyinside_err_t cron_alarm_init();` | Initialize the cron alarm module |
| `joyinside_err_t cron_alarm_deinit();` | Deinitialize the cron alarm module |
| `joyinside_err_t cron_alarm_file_remove_all();` | Delete all alarm persistence files |

> **Note**
>
> - Use either `timer_manager_init()` or `timer_manager_init_evloop()`; initializing twice returns `ESP_FAIL`.
> - `alarm_job_get_*()` indexes the internal `jobs[ALARM_JOB_MAX]` (24) with `job_index` directly and performs no upper-bound check, so callers must guarantee `0 <= job_index < 24`.
> - `alarm_play_stop()` does not null-check `_g_alarm` and may only be called after `cron_alarm_init()` has succeeded.

---

## 6. Proximity wake-up (prox_wakeup)

Proximity wake-up solves the arbitration problem of "several devices triggered by the wake word at the same time" and has two
implementation paths, UDP and BLE: UDP uses multicast `239.0.0.100:10086` (detection window `PROX_WAKEUP_DET_WINDOW_MS`=300 ms), BLE uses advertising
(detection window 1000 ms). Both compare "local volume/RMS + priority + device type", and the `need_wakeup` callback
decides whether this device really wakes up. `prox_wakeup_mic.h` handles multi-mic RMS computation and `rms_config.h` handles the RMS curve
parameters (linear/parabolic supported). For algorithm details see [Main application-layer API](main.md).

Further reading: [Main application-layer API](main.md)

### 6.1 `main/prox_wakeup/udp/prox_wakeup_udp.h`

| Function signature | Description |
|---------|------|
| `int prox_wakeup_udp_init(void);` | Initialize UDP proximity wake-up (multicast receive/send) |
| `int prox_wakeup_udp_deinit(void);` | Deinitialize UDP proximity wake-up |
| `void prox_wakeup_udp_set_local_rms(int dev_type, bool net_avai, float rms);` | Set the local device type, network availability and RMS |
| `int prox_wakeup_udp_start_det_window(det_result_cb_t cb);` | Open the 300 ms detection window; the result is returned through the callback |

### 6.2 `main/prox_wakeup/udp/prox_wakeup_udp_dev.h`

| Function signature | Description |
|---------|------|
| `prox_wakeup_udp_dev_t *prox_wakeup_udp_dev_add(const char *ip_addr, uint8_t priority, int32_t rms);` | Add or update a device in the device list |
| `void prox_wakeup_udp_dev_foreach(void (*func)(prox_wakeup_udp_dev_t *dev, void *arg), void *arg);` | Walk the device list and invoke the callback |
| `void prox_wakeup_udp_dev_del_all(void);` | Clear the device list |
| `int prox_wakeup_udp_dev_get_cnt(void);` | Read the device list length |
| `int prox_wakeup_udp_dev_init(void);` | Initialize the device list |
| `int prox_wakeup_udp_dev_deinit(void);` | Deinitialize the device list |

### 6.3 `main/prox_wakeup/ble/prox_wakeup_ble.h`

| Function signature | Description |
|---------|------|
| `int prox_wakeup_ble_init(void);` | Initialize BLE proximity wake-up |
| `int prox_wakeup_ble_start(void);` | Start BLE proximity wake-up |
| `int prox_wakeup_ble_stop(void);` | Stop BLE proximity wake-up |
| `void prox_wakeup_ble_set_local_volume(int vol_unit, int dev_type, bool net_avai, float volume);` | Set the local volume unit, device type, network state and volume |
| `int prox_wakeup_ble_start_det_window(det_result_cb_t cb);` | Open the 1000 ms detection window; the result is returned through the callback |

### 6.4 `main/prox_wakeup/ble/prox_wakeup_ble_dev.h`

| Function signature | Description |
|---------|------|
| `prox_wakeup_ble_dev_t *prox_wakeup_ble_dev_add(const uint8_t *mac, uint8_t priority, float volume);` | Add or update a device in the device list (by MAC) |
| `void prox_wakeup_ble_dev_foreach(void (*func)(prox_wakeup_ble_dev_t *dev, void *arg), void *arg);` | Walk the device list and invoke the callback |
| `void prox_wakeup_ble_dev_del_all(void);` | Clear the device list |
| `int prox_wakeup_ble_dev_get_cnt(void);` | Read the device list length |

### 6.5 `main/prox_wakeup/mic/prox_wakeup_mic.h`

| Function signature | Description |
|---------|------|
| `int prox_wakeup_mic_init(void);` | Initialize microphone RMS statistics |
| `int prox_wakeup_mic_deinit(void);` | Deinitialize microphone RMS statistics |
| `void prox_wakeup_mic_update_rms(const int16_t *comb_mic_pcm, int samples, uint8_t chn_cnt);` | Update the multi-channel RMS frame by frame |
| `float prox_wakeup_mic_get_fixed_rms(void);` | Read the merged multi-channel fixed RMS |
| `void prox_wakeup_mic_set_rms_params(const prox_wakeup_rms_params *params);` | Set the RMS curve parameters |

### 6.6 `main/prox_wakeup/rms_config/rms_config.h`

| Function signature | Description |
|---------|------|
| `bool rms_config_get_init_enable_state(void);` | Query whether the RMS facility is enabled at initialization |
| `void rms_config_printf_vendor(void);` | Print the current vendor RMS configuration |

### 6.7 Key macros and types

| Name | Value/Description |
|------|---------|
| `MULTICAST_GROUP_IP` | `"239.0.0.100"` (UDP arbitration multicast address) |
| `MULTICAST_PORT` | `10086` (UDP arbitration port) |
| `PROX_WAKEUP_DET_WINDOW_MS` | `300` in the UDP header and `1000` in the BLE header; the same macro name has different definitions in the two places |
| `PROX_DEV_TYPE_S3_MODULE` / `PROX_DEV_TYPE_P2` / `PROX_DEV_TYPE_P5` | Device types; UDP additionally has `PROX_DEV_TYPE_OTHERS` |
| `prox_wakeup_udp_dev_t` / `prox_wakeup_ble_dev_t` | Device node: IP/MAC, priority, RMS or volume |
| `prox_wakeup_rms_params` | RMS curve: `fcun_type` (1 linear / 2 parabolic) + 3 parameters |

> **Note**
>
> - Arbitration compares RMS first and priority second: `prox_wakeup_udp_set_local_rms()` combines the device-type score, the network-availability bonus (`NET_AVAI_SCORE`) and a random score into the local priority, and `need_wakeup = true` is called back only when the local RMS/priority is not lower than that of every peer.
> - The device lists in `prox_wakeup_udp_dev.h` and `prox_wakeup_ble_dev.h` are maintained inside the module; `*_dev_add()` returns an internal node pointer that callers must not `free`.

---

## 7. UART protocol and MCU OTA

`main/uart_protocol/` is the private frame protocol between the module and the MCU: `protocol.h` defines the uplink/downlink command words and
the business report functions, `spec_protocol.h` is the property-model (property/event/action) semantic layer, `uart_handler.h` handles
sending/receiving, acknowledgements and xmodem mode switching, `Factory/uart_factory.h` holds the factory test commands, and `xmodem_ota.h` strings together
the "cloud firmware → local file → xmodem download to MCU" flow. For the frame format, the full command word table and the interaction sequences see
[UART protocol](uart-protocol.md) and [MCU OTA](MCU_OTA.md).

Further reading: [UART protocol](uart-protocol.md) · [MCU OTA](MCU_OTA.md)

### 7.1 `main/uart_protocol/protocol.h`

| Function signature | Description |
|---------|------|
| `void protocol_async_process(uint16_t action_id, uint8_t *payload, uint16_t payload_len, void *user_data);` | Process one protocol command asynchronously |
| `void protocol_request(uint16_t action_id, uint8_t *payload, uint16_t payload_len, void *user_data);` | Send one request frame |
| `void protocol_write_time(uint8_t *data, uint16_t len, void *user_data);` | Deliver a time synchronization |
| `void protocol_write_model_status(uint8_t *data, uint16_t len, void *user_data);` | Report the module status |
| `void protocol_read_ota_start(uint8_t *data, uint16_t len, void *user_data);` | Handle a "read OTA start" request |
| `void protocol_write_talk_status(uart_chat_status_t state);` | Report the dialogue state (`uart_chat_status_t`) |
| `void protocol_write_wakeup_status();` | Report the wake-up state |
| `void protocol_write_tts_sentence(uint8_t *data, uint16_t len, void *user_data);` | Report a TTS sentence |
| `void protocol_write_audio_enable_notify(bool mute);` | Report an audio enable/mute notification |
| `void protocol_write_vol_change_notify();` | Report a volume change notification |

### 7.2 `main/uart_protocol/spec_protocol.h`

| Function signature | Description |
|---------|------|
| `void protocol_result_release(void *user_data);` | Release the protocol result object |
| `void protocol_prop_change_rsp(uint8_t result);` | Acknowledge a property change request |
| `void protocol_prop_change(uint8_t *payload, uint16_t payload_len, void *user_data);` | Report a property change |
| `void protocol_event_notify_rsp(uint8_t result);` | Acknowledge an event notification request |
| `void protocol_event_notify(uint8_t *payload, uint16_t payload_len, void *user_data);` | Report an event |
| `void protocol_prop_notify_rsp(uint8_t result);` | Acknowledge a property notification request |
| `void protocol_prop_notify(uint8_t *payload, uint16_t payload_len, void *user_data);` | Report a property notification |
| `void protocol_req_notify_all();` | Request the MCU to report all properties |
| `void protocol_req_notify_all_resp_cb(uint8_t *payload, uint16_t payload_len, void *user_data);` | Response callback for the full report |
| `void protocol_prop_read_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data);` | Response callback for a property read |
| `void protocol_prop_read(const char *id, xiot_query_read_prop_params_t *read_prop_params);` | Read a property |
| `void protocol_prop_write_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data);` | Response callback for a property write |
| `void protocol_prop_write(const char *id, xiot_query_write_prop_params_t *write_prop_params);` | Write a property |
| `void protocol_invoke_action_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data);` | Response callback for an action invocation |
| `void protocol_invoke_action(const char *id, xiot_query_action_params_t *action_in);` | Invoke an action |

### 7.3 `main/uart_protocol/uart_handler.h`

| Function signature | Description |
|---------|------|
| `void uart_init(void);` | Initialize the UART protocol and the receive task |
| `void uart_handler(void);` | Receive UART packets and dispatch them |
| `bool uart_transceiver_send(uart_cmd_t *cmd);` | Send one command and wait for the response as needed |
| `bool uart_protocol_raw_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len);` | Send a raw frame directly (no response wait) |
| `bool uart_protocol_raw_limit_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len, int wait_limit);` | Send a raw frame with a bounded wait |
| `bool uart_protocol_send(uint16_t action_id, uint16_t rsp_action_id, uint8_t *payload, uint16_t payload_len, uint32_t timeout_ms, uart_rsp_cb_t rsp_cb, void *user_data);` | Send a command and wait for the given response |
| `bool uart_protocol_xmodem_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len);` | Send data in xmodem mode |
| `int uart_enter_xmodem_mode(char *fireware_path, size_t fireware_size);` | Enter xmodem upgrade mode with a local firmware file |
| `void uart_exit_xmodem_mode(void);` | Leave xmodem upgrade mode |
| `void uart_exit_xmodem_net_mode(void);` | Leave network xmodem mode |
| `int uart_enter_xmodem_1k_mode(char *url, char *md5);` | Enter xmodem mode with 1K blocks and network firmware |

### 7.4 `main/uart_protocol/Factory/uart_factory.h`

| Function signature | Description |
|---------|------|
| `void uart_factory_initialize(uint8_t *payload, uint16_t payload_len, void *user_data);` | Factory test initialization |
| `void uart_factory_wifi_info(uint8_t *payload, uint16_t payload_len, void *user_data);` | Factory test: write WiFi information |
| `void uart_read_version(uint8_t *payload, uint16_t payload_len, void *user_data);` | Factory test: read the version |
| `void uart_read_wifi_status(uint8_t *payload, uint16_t payload_len, void *user_data);` | Factory test: read the WiFi status |
| `void uart_factory_rapid_test_cmd(uint8_t *payload, uint16_t payload_len, void *user_data);` | Factory test rapid test command |

### 7.5 `main/uart_protocol/xmodem_ota.h`

| Function signature | Description |
|---------|------|
| `void *xmodem_get_handle_ctx(void);` | Get the xmodem handle context |
| `void *xmodem_start(char *fireware_path, size_t fireware_size);` | Start an xmodem transfer |
| `int xmodem_stop(void);` | Stop the xmodem transfer |
| `int xmodem_ota_start_at_protocol(void *user_data);` | Start an MCU OTA triggered by the protocol |
| `int xiot_check_ota_message(xiot_props_t *p, xiot_ota_param_t *param);` | Parse a cloud OTA message into `xiot_ota_param_t` |
| `int xmodem_serial_net_start(const char *url, char *md5, void *usr_data);` | Start a serial xmodem transfer with network firmware |
| `int xmodem_serial_net_stop(void);` | Stop the network xmodem transfer |
| `void xmodem_fireware_download_cb(int result, void *user_data);` | Firmware download completion callback |

### 7.6 Key types

| Type | Description |
|------|------|
| `uart_cmd_t` | One command: `action_id`, `rsp_action_id`, payload, `timeout_ms`, response callback and user data |
| `uart_protocol_mode_t` | `UART_PROTOCOL_MODE_AT` / `..._XMODEM` / `..._XMODEM_NET` |
| `error_code_t` | `ERROR_NONE` / `INVALID_FRAME` / `INVALID_ACTION` / `INVALID_DATA` / `CHECKSUM` / `SYSTEM` |
| `xiot_ota_param_t` | Cloud OTA parameters: url, version, md5, sha256, type, firmware path, crc32, size |

> **Note**
>
> - `PROTOCOL_MAX_SIZE` is 1024 bytes with 9 bytes of frame overhead, so the per-frame payload limit is `PROTOCOL_PAYLOAD_MAX_SIZE`.
> - `uart_protocol_send()` only hands the command to the transmit queue and the response comes back through the `rsp_cb` callback (the synchronous retry wait in the source is disabled by `#if 0`).
> - `uart_enter_xmodem_1k_mode()` uses network firmware (url + md5) and differs from the local-file `uart_enter_xmodem_mode()`.

---

## 8. The module's own OTA

`main/ota/ota.h` is the A/B partition OTA for the module's (ESP32-S3) own firmware: download → verify → write flash →
switch the boot partition, all executed in a dedicated thread, with progress reported through a callback. The cloud-triggered path lives in
`main/xiot_cloud/ota_message.h`; for MCU-side upgrades see [MCU OTA](MCU_OTA.md); the module facade is in this file, and for
background and partitions see [OTA](OTA.md).

Further reading: [OTA](OTA.md) · [MCU OTA](MCU_OTA.md)

### 8.1 `main/ota/ota.h`

| Function signature | Description |
|---------|------|
| `void ota_start(const char *url, ota_cb_t cb, char *md5, void *usr_data);` | Start the module OTA download and write, progress reported through the callback |
| `ota_type_t ota_active_type_get(void);` | Read the current OTA type (module/MCU) |
| `void ota_active_type_set(ota_type_t type);` | Set the current OTA type |
| `void *ota_thread_handle_get(void);` | Get the OTA thread handle |

### 8.2 States and types

```c
enum {
    OTA_STATE_INIT = 0,
    OTA_STATE_IN_PROGRESS,
    OTA_STATE_SUCCESS,
    OTA_STATE_FAIL,
};

enum {
    OTA_STATE_RESULT_SUCCESS = 0,
    OTA_STATE_RESULT_DOWNLOAD_FAILED,
    OTA_STATE_RESULT_VERFICATION_FAILED,
    OTA_STATE_RESULT_UPDATE_FAILED,
    OTA_STATE_RESULT_WRONG_DID,
    OTA_STATE_RESULT_WRITE_FLASH_FAILED,
    OTA_STATE_RESULT_VERSOIN_VERFICATION_FAILED,
    OTA_STATE_RESULT_DUPLICATE_KEY = 16,
    OTA_STATE_RESULT_RECORD_TIMEOUT,
    OTA_STATE_RESULT_INVAILD_PARAMS = 241,
};

typedef enum {
    OTA_TYPE_NONE = 0,
    OTA_TYPE_MODULE,
    OTA_TYPE_MCU,
} ota_type_t;

typedef void (*ota_cb_t)(void *usr_data, int ota_state, int result, int percent);
```

> **Note**
>
> - The `md5` of `ota_start()` is an optional 32-character hexadecimal string; passing `NULL` or a length other than 32 skips the MD5 check.
> - Only one OTA task is allowed at a time: when the OTA thread already exists, `ota_start()` returns immediately.
> - For the callback parameter `result` see `OTA_STATE_RESULT_*`; `percent` is the download progress percentage and reports at most 99 during the download, while the final state is given by `ota_state`.

---

## 9. XIoT property-model cloud connection (xiot_cloud)

`main/xiot_cloud/` is the XIoT (JD property model) cloud connection layer: `cloud.h` manages the connection lifecycle and the cadence of full property reports,
`module_spec.h` implements the notify/change/read/write callbacks of the services (timer, device information, WiFi, speaker, microphone, JoyInside, alarm),
`ota_message.h` handles cloud OTA properties and reports the state back, `resource_download.h` handles firmware/resource downloads, `timestamp_calc.h` computes the time synchronization offset,
and `color_request.h` covers light-effect/color requests. For property-model ids and property meanings see [Joyinside cloud connection](Joyinside.md)
and the xiot_cloud chapter of [Main application-layer API](main.md).

Further reading: [Joyinside cloud connection](Joyinside.md) · [Main application-layer API](main.md)

### 9.1 `main/xiot_cloud/cloud.h`

| Function signature | Description |
|---------|------|
| `int joyinside_iot_cloud_start();` | Start the XIoT cloud connection |
| `void joyinside_iot_cloud_disconnect();` | Disconnect the XIoT cloud connection |
| `int joyinside_iot_cloud_init();` | Initialize the XIoT cloud client |
| `void joyinside_iot_cloud_deinit();` | Deinitialize the XIoT cloud client |
| `void *get_xcp_client_ctx();` | Get the underlying xcp client context |
| `int joyinside_iot_cloud_is_connected();` | Query the cloud connection state |
| `void first_req_notfy_all_check(int sec);` | Timing of the first full report (implementation disabled by `#if 0`) |
| `void reset_req_notify_all_timeout(int32_t timeout_ms);` | Set the full-report countdown (seconds) |
| `void req_notify_all(int sec);` | Decrement the report countdown periodically and trigger a full report when it expires |
| `void req_notify_self_time_reset();` | Reset the local report timer (3 hours) |
| `void device_timer_write(const char *id, int siid, int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);` | Handle a cloud write to the timer property model |
| `void timer_prop_read(const char *id, int siid, int piid, xiot_prop_result_t *result);` | Handle a cloud read of the timer property model |
| `void device_timer_notify(void *ctx);` | Report timer properties |
| `void timer_prop_notify_set(int piid, xiot_prop_val_t *val);` | Set a timer property that is pending report |

### 9.2 `main/xiot_cloud/module_spec.h`

| Function signature | Description |
|---------|------|
| `void service_timer_notify();` | Timer service: property report |
| `void service_timer_change(int prop_count, int piids[]);` | Timer service: property change response |
| `void service_timer_read(int piid, xiot_prop_result_t *result);` | Timer service: property read response |
| `void service_timer_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);` | Timer service: property write handling |
| `void service_devinfo_notify();` | Device information service: property report |
| `void service_devinfo_read(int piid, xiot_prop_result_t *result);` | Device information service: property read response |
| `void service_wifi_notify();` | WiFi service: property report |
| `void service_wifi_read(int piid, xiot_prop_result_t *result);` | WiFi service: property read response |
| `void service_speaker_notify();` | Speaker service: property report |
| `void service_speaker_change(int prop_count, int piids[]);` | Speaker service: property change response |
| `void service_speaker_read(int piid, xiot_prop_result_t *result);` | Speaker service: property read response |
| `void service_speaker_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);` | Speaker service: property write handling |
| `void service_mic_change(int prop_count, int piids[]);` | Microphone service: property change response |
| `void service_mic_read(int piid, xiot_prop_result_t *result);` | Microphone service: property read response |
| `void service_mic_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);` | Microphone service: property write handling |
| `void service_joyinside_notify();` | JoyInside service: property report |
| `void service_joyinside_change(int prop_count, int piids[]);` | JoyInside service: property change response |
| `void service_joyinside_read(int piid, xiot_prop_result_t *result);` | JoyInside service: property read response |
| `void service_joyinside_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);` | JoyInside service: property write handling |
| `void service_alarm_notify();` | Alarm service: property report |
| `void service_alarm_change(int prop_count, int piids[]);` | Alarm service: property change response |
| `void service_alarm_read(int piid, xiot_prop_result_t *result);` | Alarm service: property read response |
| `void service_alarm_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);` | Alarm service: property write handling |
| `void module_propites_notify();` | Report all property-model properties |

### 9.3 `main/xiot_cloud/ota_message.h`

| Function signature | Description |
|---------|------|
| `void cloud_ota_state_report(void *usr_dat, int ota_state, int result, int percent);` | OTA state report callback |
| `const char *ac_check_ota(xiot_props_t *p, char *md5);` | Check cloud OTA properties and return the firmware URL |

### 9.4 `main/xiot_cloud/resource_download.h`

| Function signature | Description |
|---------|------|
| `int spiffs_delete_if_exist(const char *file_name);` | Delete an existing SPIFFS file |
| `int file_download(char *url, char *file_name, int file_size, char *md5, download_progress_cb_t cb, void *user_data);` | Download a file to SPIFFS with a progress callback |
| `int simple_file_download(char *url, char *file_path);` | Simplified download (no progress callback) |
| `int file_download_thread(char *url, char *file_path, int file_size, char *md5, download_progress_cb_t cb, void *user_data);` | Create a thread to download a file |

### 9.5 `main/xiot_cloud/timestamp_calc.h`

| Function signature | Description |
|---------|------|
| `int timestamp_calc(uint64_t receive, uint64_t transmit);` | Compute the time offset from the receive/transmit timestamps |
| `int timestamp_set(uint64_t timestamp);` | Set the system timestamp |
| `void time_sync_timer_create(void);` | Create the periodic time synchronization timer |
| `void time_sync_timer_delete(void);` | Delete the time synchronization timer |

### 9.6 `main/xiot_cloud/color_request.h`

| Function signature | Description |
|---------|------|
| `joyinside_err_t color_default_request(char *url, char *body, color_params_response_func response_func, void *user_ptr);` | Send a color/light-effect request and callback the response |

> **Note**
>
> - The `service_*` functions in `module_spec.h` are called back by the property-model framework and are normally not called directly by the application layer; `*_notify()` reports actively, `*_change()` answers property changes, `*_read()` answers read requests and `*_write()` handles write requests.
> - `first_req_notfy_all_check()` has only a declaration; the implementation sits in an `#if 0` block in `main/xiot_cloud/cloud.c`, so it cannot actually be linked.
> - The `reset_req_notify_all_timeout()` parameter is named `timeout_ms` in the header but used as seconds in the implementation.

---

## 10. JoyInside AI channel (joyinside)

`main/joyinside/` is the JoyInside AI cloud channel (WebSocket): `joyinside.h` handles the connection and dialogue control,
`audio_message.h` defines the audio message frames and the various event sends, `joyinside_book.h` is the audiobook playback/download state machine,
and `base64.h`, `joyinside_hmac.h`, `hmac_signature.h`, `jwt.h`, `ws_params.h` provide authentication and parameter construction.
For protocol messages and interaction flows see [Joyinside cloud connection](Joyinside.md).

Further reading: [Joyinside cloud connection](Joyinside.md) · [Main application-layer API](main.md)

### 10.1 `main/joyinside/joyinside.h`

| Function signature | Description |
|---------|------|
| `char *joyinside_botid_get();` | Get the bot id |
| `char *joyinside_devtoken_get();` | Get the device token |
| `char *joyinside_uid_get();` | Get the user uid |
| `int joyinside_cloud_timer_reset();` | Reset the cloud keepalive timer |
| `int joyinside_cloud_init();` | Initialize the JoyInside cloud connection |
| `void joyinside_cloud_deinit();` | Deinitialize the JoyInside cloud connection |
| `int joyinside_cloud_is_connected();` | Query the cloud connection state |
| `int joyinside_cloud_connect();` | Establish the WebSocket connection |
| `int joyinside_cloud_disconnect();` | Disconnect the WebSocket connection |
| `void joyinside_cloud_chat_interrupt();` | Interrupt the current dialogue |
| `void joyinside_cloud_chat_audio_finish();` | Notify the end of uplink audio |
| `int joyinside_cloud_chat_update();` | Update the dialogue parameters |
| `int joyinside_cloud_chat_reset();` | Reset the dialogue state |
| `int joyinside_cloud_text_to_speech(char *text);` | Request text-to-speech |
| `int joyinside_cloud_text_input(char *text);` | Send a text input (LLM channel) |

### 10.2 `main/joyinside/joyinside_book.h`

| Function signature | Description |
|---------|------|
| `int joyinside_book_ping();` | Audiobook ping keepalive |
| `void set_chat_timer(bool);` | Start/stop the dialogue timer |
| `int audio_book_stop();` | Stop audiobook playback |
| `int joyinside_cloud_is_connected();` | Query the cloud connection state |
| `int joyinside_cloud_connect();` | Establish the WebSocket connection |
| `void joyinside_book_play_start();` | Mark the audiobook as entering the playback flow |
| `void joyinside_book_play_stop();` | Mark the audiobook as leaving the playback flow |
| `void joyinside_book_download_start();` | Mark the audiobook as entering the download flow |
| `void joyinside_book_download_stop();` | Mark the audiobook as leaving the download flow |
| `bool joyinside_book_is_download();` | Query whether an audiobook download flow is in progress |
| `bool joyinside_book_is_playing();` | Query whether an audiobook playback flow is in progress |
| `int audio_book_play(audio_message_t *msg, char *id, char *chapter_id, char *audio_url, int total_length, int progress);` | Play the given book/chapter |
| `int joyinside_book_finish();` | End the audiobook session |
| `int joyinside_book_init();` | Initialize the audiobook module |
| `bool joyinside_book_is_process();` | Query whether any audiobook flow is in progress |
| `int audio_wakeup_book_continue();` | Continue audiobook playback after wake-up |
| `int audio_wakeup_book_stop();` | Stop audiobook playback after wake-up |

### 10.3 `main/joyinside/audio_message.h`

| Function signature | Description |
|---------|------|
| `audio_message_t * audio_message_create(const char *uid);` | Create an audio message handle |
| `int audio_message_send(void *ctx, audio_message_t *msg, const uint8_t *audio_data, size_t data_len);` | Send one frame of audio data |
| `int audio_finish_event_send(void *ctx, audio_message_t *msg);` | Send the audio finish event |
| `int audio_init_event_send(void *ctx, audio_message_t *msg);` | Send the audio init event |
| `int audio_ping_send(void *ctx, audio_message_t *msg);` | Send an audio ping |
| `int audio_interrupt_send(void *ctx, audio_message_t *msg);` | Send the interrupt event |
| `int audio_text_input_send(void *ctx, audio_message_t *msg, char *text);` | Send the text input event |
| `int audio_text_to_speech(void *ctx, audio_message_t *msg, char *text);` | Send a TTS request |
| `void audio_message_free(audio_message_t *msg);` | Free the audio message handle |
| `void audio_message_reset(audio_message_t *msg);` | Reset the audio message state |
| `int audio_message_book_play(audio_message_t *msg, char *bookid, char *chapterid);` | Send an audiobook play message |
| `int audio_message_book_stop(audio_message_t *msg, char *bookid, char *chapterid, int progress, bool finish);` | Send an audiobook stop message (with progress and finish flag) |
| `int audio_message_book_ping(audio_message_t *msg);` | Send an audiobook ping |

### 10.4 `main/joyinside/base64.h`

| Function signature | Description |
|---------|------|
| `size_t joyinside_base64_encode_len(size_t input_length);` | Compute the Base64-encoded length |
| `int joyinside_base64_encode(unsigned char *dst, size_t dlen, const unsigned char *src, size_t slen);` | Base64 encode, returns 0 on success |
| `size_t joyinside_base64_decode_len(size_t input_length);` | Compute the Base64-decoded length |
| `int joyinside_base64_decode(unsigned char *dst, size_t dlen, const unsigned char *src, size_t slen);` | Base64 decode, returns the actual decoded length on success |

### 10.5 `main/joyinside/hmac_signature.h`

| Function signature | Description |
|---------|------|
| `int joyinside_cloud_signature(char *accessKeyID, char *accessKeySecret, char *accessNonce, char *accessTimestamp, char *botId, char hexdigest[33]);` | Generate the cloud authentication signature |

### 10.6 `main/joyinside/joyinside_hmac.h`

| Function signature | Description |
|---------|------|
| `joyinside_err_t hmac_sha256_sign(const unsigned char *key, size_t key_len, const unsigned char *data, size_t data_len, uint8_t *output);` | Compute an HMAC-SHA256 signature |
| `joyinside_err_t hmac_md5_sign(const unsigned char *key, size_t key_len, const unsigned char *data, size_t data_len, uint8_t *output);` | Compute an HMAC-MD5 signature |
| `char* bytes_to_hex(const uint8_t* bytes, int length);` | Convert a byte array to a hexadecimal string (caller frees) |
| `int md5_sum(char *data, int len, char hash[33]);` | Compute MD5 and output a 32-character hexadecimal string |

### 10.7 `main/joyinside/jwt.h`

| Function signature | Description |
|---------|------|
| `int xiot_jwt_calculation(const char *did, const char *device_token, char *jwt_data);` | Compute the XIoT JWT |

### 10.8 `main/joyinside/ws_params.h`

| Function signature | Description |
|---------|------|
| `char* ws_generate_auth_params(const char *accessKeyID, const char *accessKeySecret, const char *botid, const char *version, char access_sign[33]);` | Generate the WebSocket authentication parameters |

> **Note**
>
> - `joyinside_cloud_is_connected()` and `joyinside_cloud_connect()` are declared twice, in `joyinside.h` and `joyinside_book.h`, so they appear in both tables 10.1 and 10.2 with identical signatures.
> - The include guard of `main/joyinside/joyinside.h` only writes `#ifndef JOYSINDIE_CLOUD_H` and lacks the matching `#define`/`#endif`.
> - The first parameter of `audio_message_*()` is the underlying client context (`void *ctx`), not an `audio_message_t`.

---

## 11. Logging (joyinside_log)

`components/joyinside_log/` provides leveled logging: the level macros `joyinside_log_verbose/debug/info/warn/err`
all go through `joyinside_log_printf()`, and the output function can be replaced with `joyinside_log_set_func()` (for example to send to UART
or a ring buffer). For levels and macro usage see [Log component](log.md).

Further reading: [Log component](log.md) · [Components API](components.md)

### 11.1 `components/joyinside_log/joyinside_log.h`

| Function signature | Description |
|---------|------|
| `int joyinside_log_get_level(void);` | Read the current log level |
| `void joyinside_log_set_level(int level);` | Set the log level (`JOYINSIDE_LOG_LEVEL_*`) |
| `void joyinside_log_set_func(joyinside_log_func_t func);` | Replace the underlying output function |
| `void joyinside_log_printf(int level, const char *fmt, ...);` | Format and output one log record at the given level |
| `void joyinside_log_printf_hex(int level, const void *buf, int len);` | Output a hexadecimal data block at the given level |

### 11.2 Log levels

| Level | Value | Convenience macro |
|------|----|--------|
| `JOYINSIDE_LOG_LEVEL_VERBOSE` | 0 | `joyinside_log_verbose(fmt, ...)` |
| `JOYINSIDE_LOG_LEVEL_DEBUG` | 1 | `joyinside_log_debug(fmt, ...)` |
| `JOYINSIDE_LOG_LEVEL_INFO` | 2 | `joyinside_log_info(fmt, ...)` |
| `JOYINSIDE_LOG_LEVEL_WARNING` | 3 | `joyinside_log_warn(fmt, ...)` |
| `JOYINSIDE_LOG_LEVEL_ERROR` | 4 | `joyinside_log_err(fmt, ...)` |

> **Note**
>
> - The default output function is `printf`; `joyinside_log_set_func(NULL)` makes subsequent log calls dereference a null pointer, so pass `printf` back to restore the default.
> - `joyinside_log_printf()` / `joyinside_log_printf_hex()` drop records whose level is below the currently configured level.

---

## 12. Common utility library (joyinside_util)

`components/joyinside_util/` is the global common utility set: error codes, event bus, KV storage, mutex, time and
timers. `joyinside_err_t` follows the same positive error-code style as `esp_err_t` (`JOYINSIDE_OK`=0,
`JOYINSIDE_ERR_FAIL`=-1, and the rest are positive values starting at `0x101`; the full enum is in 12.6). For usage and examples of each file see
[Components API](components.md); for time/timer details see [Utility library](util.md).

Further reading: [Components API](components.md) · [Utility library](util.md)

### 12.1 `components/joyinside_util/joyinside_event.h`

| Function signature | Description |
|---------|------|
| `joyinside_err_t joyinside_event_register(int eventid, joyinside_event_cb_t cb, void *data);` | Register an event callback (event id → callback + user data) |
| `joyinside_err_t joyinside_set_event(int eventid);` | Trigger an event |
| `joyinside_err_t joyinside_event_init(int new_task);` | Initialize the event bus; `new_task` decides whether to create a new task |
| `void joyinside_event_run();` | Event loop body |
| `void joyinside_event_finish();` | Finish the event loop |

### 12.2 `components/joyinside_util/joyinside_kv.h`

| Function signature | Description |
|---------|------|
| `void joyinside_kv_init(void);` | Initialize KV storage |
| `int joyinside_kv_set(const char *key, const void *val, int len);` | Write a key/value in the default namespace |
| `int joyinside_kv_get(const char *key, void *buf, int *len);` | Read a key/value from the default namespace; `*len` carries the buffer length in and the actual length out |
| `int joyinside_kv_del(const char *key);` | Delete a key from the default namespace |
| `int joyinside_kv_custom_set(const char *namespace_name, const char *key, const void *val, int len);` | Write a key/value in the given namespace |
| `int joyinside_kv_custom_get(const char *namespace_name, const char *key, void *buf, int *len);` | Read a key/value from the given namespace |
| `int joyinside_kv_custom_del(const char *namespace_name, const char *key);` | Delete a key from the given namespace |
| `int joyinside_kv_erase();` | Clear KV storage |

### 12.3 `components/joyinside_util/joyinside_mutex.h`

| Function signature | Description |
|---------|------|
| `joyinside_mutex_t *joyinside_mutex_create();` | Create a mutex |
| `void joyinside_mutex_destory(joyinside_mutex_t *mutex);` | Destroy a mutex |
| `int joyinside_mutex_lock(joyinside_mutex_t *mutex);` | Lock (blocking) |
| `int joyinside_mutex_unlock(joyinside_mutex_t *mutex);` | Unlock |
| `int joyinside_mutex_trylock(joyinside_mutex_t *mutex);` | Try to lock (non-blocking) |

### 12.4 `components/joyinside_util/joyinside_time.h`

| Function signature | Description |
|---------|------|
| `uint64_t joyinside_get_tick_ms(void);` | Read the system tick (milliseconds) |
| `uint64_t joyinside_get_timestamp_ms(void);` | Read the current timestamp (milliseconds) |
| `uint64_t joyinside_get_timestamp_sec(void);` | Read the current timestamp (seconds) |
| `void joyinside_timestamp_ms_str(char buf[32]);` | Format the current timestamp as a millisecond string |
| `void joyinside_timestamp_sec_str(char buf[32]);` | Format the current timestamp as a second string |
| `void joyinside_date_ms_str(char buf[32]);` | Format the current time as a date-time string (with milliseconds) |
| `void joyinside_date_sec_str(char buf[32]);` | Format the current time as a date-time string (without milliseconds) |
| `int joyinside_random_string(char *str, int length);` | Generate a random string of the given length |
| `int system_time_get(system_time_t *time);` | Read the local time structure, 0 means success |
| `int uuid_generate(char uuid[UUID_STRING_LEN+1]);` | Generate a 36-character UUID string, 0 means success |

### 12.5 `components/joyinside_util/joyinside_timer.h`

| Function signature | Description |
|---------|------|
| `int joyinside_timer_init();` | Initialize the timer module |
| `void joyinside_timer_deinit();` | Deinitialize the timer module |
| `int joyinside_timer_start(joyinside_timer_t *timer, uint64_t delay_ms);` | Start a timer (delay in milliseconds) |
| `void joyinside_timer_free(joyinside_timer_t *timer);` | Free a timer |
| `int joyinside_timer_stop(joyinside_timer_t *timer);` | Stop a timer |
| `int joyinside_timer_reset(joyinside_timer_t *timer, uint64_t delay_ms);` | Reset the timer delay and restart the countdown |
| `joyinside_timer_t *joyinside_timer_create(char *name, uint64_t delay_ms, joyinside_timer_timeout_fn fn, void *params);` | Create a timer (name, delay, timeout callback, parameters) |
| `void joyinside_timer_debug_check();` | Print timer debug information |

### 12.6 Error codes

| Name | Value |
|------|----|
| `JOYINSIDE_OK` / `JOYINSIDE_ERR_OK` | 0 |
| `JOYINSIDE_ERR_FAIL` | -1 |
| `JOYINSIDE_ERR_NO_MEM` | 0x101 |
| `JOYINSIDE_ERR_INVALID_ARG` | 0x102 |
| `JOYINSIDE_ERR_INVALID_STATE` | 0x103 |
| `JOYINSIDE_ERR_INVALID_SIZE` | 0x104 |
| `JOYINSIDE_ERR_NOT_FOUND` | 0x105 |
| `JOYINSIDE_ERR_NOT_SUPPORTED` | 0x106 |
| `JOYINSIDE_ERR_TIMEOUT` | 0x107 |
| `JOYINSIDE_ERR_INVALID_RESPONSE` | 0x108 |
| `JOYINSIDE_ERR_INVALID_CRC` | 0x109 |
| `JOYINSIDE_ERR_INVALID_VERSION` | 0x10A |
| `JOYINSIDE_ERR_INVALID_MAC` | 0x10B |
| `JOYINSIDE_ERR_NOT_FINISHED` | 0x10C |
| `JOYINSIDE_ERR_NOT_ALLOWED` | 0x10D |
| `JOYINSIDE_ERR_BUSY` | 0x10E |
| `JOYINSIDE_ERR_NOT_INIT` | 0x10F |
| `JOYINSIDE_ERR_BUFFER_TOO_SMALL` | 0x110 |
| `JOYINSIDE_ERR_STORAGE` | 0x111 |

> **Note**
>
> - The `name` parameter of `joyinside_timer_create()` is typed `char *` (not `const char *`).
> - `joyinside_mutex_destory()` keeps the original header spelling (not `destroy`); the header is authoritative when calling it.

---

## 13. WiFi management (wifi_manager)

`components/wifi_manager/` wraps the STA connection, its state machine, failure reasons and periodic cyclic scanning.
The connection state is `wifi_state_t` (`IDLE`/`CONNECTING`/`DISCONNECTED`/`FAILED`/`CONNECTED`/`GOT_IP`),
and the failure reason is returned as `wifi_fail_type_t` by `wifi_manager_fail_get()`. For the provisioning flow see
[Boot and provisioning](boot-and-provisioning.md); for module usage see [Components API](components.md).

Further reading: [Boot and provisioning](boot-and-provisioning.md) · [Components API](components.md)

### 13.1 `components/wifi_manager/wifi_manager.h`

| Function signature | Description |
|---------|------|
| `joyinside_err_t wifi_manager_init(void);` | Initialize the WiFi manager |
| `void wifi_manager_stop(void);` | Stop the WiFi manager workflow |
| `wifi_state_t wifi_manager_status_get(void);` | Read the current WiFi state |
| `wifi_fail_type_t wifi_manager_fail_get(void);` | Read the most recent failure reason |
| `void wifi_manager_deinit(void);` | Deinitialize the WiFi manager |
| `joyinside_err_t wifi_manager_connect(const char *ssid, const char *password);` | Connect to WiFi with SSID/password |
| `joyinside_err_t wifi_manager_disconnect(void);` | Disconnect WiFi |
| `int wifi_manager_is_connected(void);` | Query whether connected (state reached `JOYINSIDE_WIFI_STATE_GOT_IP`) |
| `int8_t wifi_manager_get_rssi(void);` | Read the signal strength (dBm) |
| `char *wifi_manager_get_ip(void);` | Read the local IP string |
| `char *wifi_manager_get_mask(void);` | Read the subnet mask string |
| `char *wifi_manager_get_mac(void);` | Read the MAC string |
| `char *wifi_manager_get_gw(void);` | Read the gateway string |
| `esp_err_t wifi_manager_start_scan(const wifi_mgr_scan_config_t *config);` | Start periodic cyclic scanning |
| `int wifi_scan_target(const char *target_ssid);` | Scan for the presence of the given target SSID |
| `esp_err_t wifi_manager_stop_scan(void);` | Stop cyclic scanning and free the cache |
| `esp_err_t wifi_manager_get_scan_result(const wifi_mgr_ap_info_t **ap_list, uint16_t *ap_count);` | Read the cached scan results (the caller does not free them) |
| `int wifi_manager_is_connecting();` | Query whether a connection is in progress |

### 13.2 Key types

| Type | Description |
|------|------|
| `wifi_mgr_ap_info_t` | AP information: `ssid[32]`, `rssi`, `auth_mode`, `is_open` |
| `wifi_mgr_scan_config_t` | Scan configuration: total duration, interval, elapsed scan duration, maximum AP count |
| `wifi_state_t` | Connection state machine state |
| `wifi_fail_type_t` | Failure type: no connection/disconnected/no IP/weak signal/AP not found/authentication failed/connection failed/internal error |

> **Note**
>
> - `wifi_manager_get_ip()` / `wifi_manager_get_mask()` / `wifi_manager_get_mac()` / `wifi_manager_get_gw()` return pointers to internal manager buffers whose contents are updated when the connection state changes; callers must not free them.
> - A `total_duration_ms` of 0 in `wifi_manager_start_scan()` means no time limit, and you must call `wifi_manager_stop_scan()` yourself.

---

## 14. BLE provisioning and services (nimble_app)

`components/nimble_app/` implements BLE provisioning and property-model services on top of NimBLE: `nimble_app.h` covers start/stop and the
provisioning-complete callback, `ble_gatt_tls.h` covers GATT service initialization and connection management, `ble_message.h` covers the property-model messages
(property read/write/report, events, actions) plus the provisioning messages, and `gatt_tls/` is the in-house secure transport layer (handshake, upper/lower framing,
encryption/decryption, HKDF). For the protocol format and provisioning messages see [Components API](components.md) and
[Boot and provisioning](boot-and-provisioning.md).

Further reading: [Components API](components.md) · [Boot and provisioning](boot-and-provisioning.md)

### 14.1 `components/nimble_app/nimble_app.h`

| Function signature | Description |
|---------|------|
| `void nimble_app_set_cb(nimble_app_cb_t cb, void *usr_data, int always_run);` | Register the provisioning-complete callback (`always_run` controls whether it stays resident) |
| `void nimble_app_start(const char *name, const char *did, const uint8_t *mac, uint32_t pid, uint16_t model_id);` | Start the BLE provisioning service (name, DID, MAC, PID, model id) |
| `void nimble_app_stop(void);` | Stop the BLE provisioning service |
| `void nimble_adv_start(void);` | Start BLE advertising |
| `void nimble_adv_stop(void);` | Stop BLE advertising |

### 14.2 `components/nimble_app/ble_gatt_tls.h`

| Function signature | Description |
|---------|------|
| `int gatt_tls_srv_init(void);` | Initialize the GATT TLS service |
| `void ble_gatt_tls_reset_connection(void);` | Reset the GATT TLS connection handle |
| `void start_advertise(void);` | Start advertising |
| `int nimble_server_gap_event(struct ble_gap_event *event, void *arg);` | NimBLE GAP event handling entry point |
| `void ble_server_disconnect_safe(void);` | Safely disconnect the current connection |

### 14.3 `components/nimble_app/ble_message.h`

| Function signature | Description |
|---------|------|
| `int ble_message_reset(int conn_id);` | Reset the message state of the given connection |
| `int ble_message_send_ack(uint8_t msgid, uint8_t errcode);` | Send an ACK (message id + error code) |
| `int property_notify(struct service *service);` | Report properties |
| `int property_change(struct service *service);` | Report a property change |
| `int property_read_reponse(uint8_t msgid, uint8_t siid_count, struct service *services);` | Reply to a property read request |
| `int ble_model_event(uint8_t eiid, struct service *s);` | Report an event |
| `int action_out(uint8_t msgid, uint8_t aid, uint32_t runid, int8_t status, struct service *services);` | Reply with the action execution result |
| `int ble_message_register_model_callback(property_write_request_cb write_cb, property_read_request_cb read_cb, action_in_cb action_in_cb);` | Register property-model callbacks (write/read/action) |
| `int ble_register_config_callback(reset_cb reset_cb, wifi_config_cb wifi_config_cb);` | Register provisioning callbacks (reset/WiFi configuration) |

### 14.4 `components/nimble_app/common.h`

| Function signature | Description |
|---------|------|
| `void jd_dev_model_recv(jd_peer_device_t *src, jd_peer_device_t *dst, const uint8_t *msg, size_t len);` | Entry point for received property-model messages |

### 14.5 `components/nimble_app/gatt_tls/jd_gatt_tls.h`

| Function signature | Description |
|---------|------|
| `int jd_gatt_tls_init(void);` | Initialize the GATT TLS layer |
| `int jd_gatt_tls_set_base_key(uint8_t key[KEY_LEN]);` | Set the base key |
| `int jd_gatt_tls_set_user_salt(uint8_t *user_salt, size_t user_salt_len);` | Set the user salt |
| `int jd_gatt_tls_set_oob_type(gatt_tls_oob_type_t oob_type);` | Set the OOB type |
| `int jd_gatt_tls_get_current_oob_type(void);` | Read the current OOB type |
| `int jd_gatt_tls_deinit(void);` | Deinitialize the GATT TLS layer |
| `int jd_gatt_tls_set_static_oob(const uint8_t *oob, size_t oob_len);` | Set the static OOB data |
| `int jd_gatt_tls_register_output_number_callback(output_number output_number_cb, output_stop output_stop_cb);` | Register the numeric output callbacks |
| `int jd_gatt_tls_register_output_string_callback(output_string output_string_cb, output_stop output_stop_cb);` | Register the string output callbacks |
| `int jd_gatt_tls_register_input_callback(notify_user_input input_cb);` | Register the user input notification callback |
| `int jd_gatt_tls_input_string(void *cipher_ctx, const char *str);` | Input a string passkey |
| `int jd_gatt_tls_input_number(void *cipher_ctx, uint32_t num);` | Input a numeric passkey |
| `int jd_gatt_tls_input_key_push(void *cipher_ctx);` | Input the key-press confirmation passkey |
| `int jd_gatt_tls_connect(int conn_id, const gatt_tls_ctx_t *ctx);` | Start the TLS handshake (per connection) |
| `int jd_gatt_tls_disconnect(int conn_id);` | Disconnect the TLS channel |
| `int jd_gatt_tls_send(int conn_id, const uint8_t *data, size_t len);` | Send application data over the TLS channel |
| `void jd_gatt_tls_recv(int conn_id, const uint8_t *data, size_t len);` | Receive and decrypt application data |

### 14.6 `components/nimble_app/gatt_tls/lower_tls.h`

| Function signature | Description |
|---------|------|
| `int lower_trans_open(int conn_id, int mtu, jd_service_send_cb_t send_cb);` | Open the lower-layer transport channel |
| `int lower_trans_close(int conn_id);` | Close the lower-layer transport channel |
| `int lower_trans_send(int conn_id, uint8_t *data, size_t len);` | Lower-layer framed send |
| `int lower_trans_recv(int conn_id, const uint8_t *data, size_t len);` | Lower-layer framed receive |

### 14.7 `components/nimble_app/gatt_tls/upper_tls.h`

| Function signature | Description |
|---------|------|
| `int upper_tls_encrypt(gatt_tls_cipher_t *cipher, const uint8_t *in, size_t len, uint8_t *out);` | Upper-layer data encryption (the output needs room for header and trailer) |
| `int upper_tls_decrypt(gatt_tls_cipher_t *cipher, const uint8_t *in, size_t len, uint8_t *out);` | Upper-layer data decryption |
| `void upper_trans_recv(int conn_id, const uint8_t *data, size_t len);` | Upper-layer receive and dispatch |

### 14.8 `components/nimble_app/gatt_tls/hkdf_sha256.h`

| Function signature | Description |
|---------|------|
| `int custom_hkdf_sha256(const unsigned char *salt, unsigned int salt_len, const unsigned char *ikm, unsigned int ikm_len, const unsigned char *info, unsigned int info_len, unsigned char *okm, unsigned int okm_len);` | HKDF-SHA256 key derivation |

### 14.9 Key types

| Type | Description |
|------|------|
| `nimble_app_cb_t` | Provisioning-complete callback: server_url, token, ssid, psk, timestamp, raw_param |
| `wifi_status_t` | Provisioning status reply codes: 0x0000 success, 0x0001 connecting WiFi, 0x8001 failure, 0x0002/0x8002 certificate, 0x0003/0x8003 server, 0xFFFE/0xFFFF exception |
| `gatt_tls_ctx_t` | TLS channel context: role, type, MTU, receive/send/connect/disconnect/handshake status callbacks |
| `gatt_handshake_status_t` | Handshake status: success, server-side decryption/verification failure, skip, restart, various client-side failures |
| `struct service` / `struct property` | Property-model messages: service (siid + property array) and property (piid, length, value) |

> **Note**
>
> - `ble_message.h` defines a function body with no return type, `ble_property_write(void *up, void *data, int len) { }`, directly inside the header; that definition is invalid and has no prototype, and every translation unit including this header sees it.
> - Both `jd_gatt_tls.h` and `gatt_tls/upper_tls.h` define `KEY_LEN` (16 in both), so including both produces a macro redefinition warning.
> - The `nimble_server_gap_event()` parameter declared in `jd_gatt_tls.h` uses `struct ble_gap_event *`, so callers must include NimBLE's `host/ble_gap.h` first.

---

## 15. XCP cloud client (xcp_client)

`components/xcp_client/` is the underlying implementation of the XIoT cloud connection: `xcp_transport.h` establishes the certificate/TLS channel and
handles reads and writes, `xcp_client.h` provides the business client on top of it (context, URL, send/receive, notification callbacks), `xiot_protocol.h`
builds and parses property-model messages, `xcp_verify_default.h` is the default verification implementation (curve25519, ed25519,
ChaCha20-Poly1305, HKDF, etc.), and `netconfig.h` is the provisioning module facade. For message types and usage see
[Components API](components.md).

Further reading: [Components API](components.md)

### 15.1 `components/xcp_client/src/xcp_client.h`

| Function signature | Description |
|---------|------|
| `void *xcp_client_new(const char *did, const char *dev_type, const char *dev_crt, const char *dev_key);` | Create a client context (DID, device type, certificate, private key) |
| `void xcp_client_delete(void *ctx);` | Destroy a client context |
| `void xcp_client_set_url(void *ctx, const char *url, int opt_port);` | Set the server URL and port |
| `int xcp_client_start(void *ctx);` | Start the client connection |
| `void xcp_client_stop(void *ctx);` | Stop the client connection |
| `int xcp_client_get_packet_id(void *ctx, char id[21]);` | Generate a message id (21-byte buffer) |
| `int xcp_client_send_raw(void *ctx, const unsigned char *data, int len);` | Send raw data |
| `int xcp_client_send(void *ctx, cJSON *data);` | Send a cJSON message |
| `void xcp_client_register_notify(void *ctx, xcp_msg_cb_t msg_cb, xcp_connect_evt_cb_t connect_cb, void *param);` | Register the message and connection state callbacks |
| `int xcp_client_is_connected(void *ctx);` | Query the connection state |
| `void xcp_client_generate_accesskey(char *original, char *accesskey);` | Derive the accesskey from the original key |

### 15.2 `components/xcp_client/src/xcp_transport.h`

| Function signature | Description |
|---------|------|
| `void *xcp_new(const dev_info_t *dev_info);` | Create a transport-layer context |
| `void xcp_free(void *ctx);` | Free a transport-layer context |
| `int xcp_connect(void *ctx, const char *url, int opt_port, uint32_t timeout_ms);` | Establish the transport-layer connection (with timeout) |
| `void xcp_disconnect(void *ctx);` | Disconnect the transport-layer connection |
| `int xcp_write(void *ctx, const unsigned char *buf, int len, uint32_t timeout_ms);` | Write data (with timeout) |
| `int xcp_read(void *ctx, unsigned char *buf, int len, uint32_t timeout_ms);` | Read data (with timeout) |

### 15.3 `components/xcp_client/src/netconfig.h`

| Function signature | Description |
|---------|------|
| `void *net_config_start(const char *did, int productId, netconfig_cb_t cb, void *user_data);` | Start the provisioning flow |
| `void *net_config_stop(void *ctx);` | Stop the provisioning flow |

### 15.4 `components/xcp_client/src/xcp_verify_default.h`

| Function signature | Description |
|---------|------|
| `int init_message_create(char *buf, int len, unsigned int timestamp);` | Build the init message |
| `int verify_start_message_create(char *buf, int len, unsigned int timestamp, const char *publick_key);` | Build the verify-start message |
| `int verify_finish_message_create(char *buf, int len, unsigned int timestamp, const char *did, const char *dev_type, unsigned char signature[64]);` | Build the verify-finish message |
| `int xcp_tls_psk_handshake_message_create(char *buf, int len, unsigned int timestamp, const char *did, const char *dev_type, int product_id);` | Build the PSK handshake message |
| `int server_init_message_check(const char *buf, int len);` | Verify the server init message |
| `int server_verify_start_message_check(const char *buf, int len, char **server_pub_key, char **server_signature);` | Verify the server verify-start message |
| `int server_verify_finsh_check(const char *buf, int len);` | Verify the server verify-finish message |
| `void curve25519_create_key(unsigned char public_key[32], unsigned char secret_key[32]);` | Generate a curve25519 key pair |
| `void curve25519_generate_shared_key(unsigned char secret_key[32], const unsigned char server_pub_key[32], unsigned char share_key[32]);` | Compute the curve25519 shared key |
| `void hdkf_sha1_generate_verfiky(const unsigned char share_key[32], unsigned char verify_key[32]);` | Derive the verification key with HKDF-SHA1 |
| `int chacha20Poly1305_decode_signature(unsigned char verify_key[32], const unsigned char signature[80], unsigned char out_sig[64]);` | Decrypt the signature with ChaCha20-Poly1305 |
| `int ed25519_verify_signature(const unsigned char our_pk[32], const unsigned char srv_pk[32], const unsigned char srvLTPK[32], const unsigned char signature[64]);` | Verify an ed25519 signature |
| `void ed25519_generate_signature(const unsigned char our_pk[32], const unsigned char srv_pk[32], const unsigned char devLTPK[32], const unsigned char devLTSK[32], unsigned char signature[64]);` | Generate an ed25519 signature |
| `int chacha20Poly1305_encode_signature(unsigned char verify_key[32], const unsigned char signature[64], unsigned char out_sig[80]);` | Encrypt the signature with ChaCha20-Poly1305 |
| `int chacha20Poly1305_encode_did(unsigned char verify_key[32], const unsigned char *did, int len, unsigned char *out_did);` | Encrypt the DID with ChaCha20-Poly1305 |
| `int chacha20Poly1305_encode_devtype(unsigned char verify_key[32], const unsigned char *devtype, int len, unsigned char *out_devtype);` | Encrypt the device type with ChaCha20-Poly1305 |
| `void hdkf_sha1_generate_encrypt_key(const unsigned char share_key[32], unsigned char srv_to_dev[32], unsigned char dev_to_srv[32]);` | Derive the encryption keys with HKDF-SHA1 |

### 15.5 `components/xcp_client/src/xiot_protocol.h`

| Function signature | Description |
|---------|------|
| `cJSON *xiot_summary_change_message_create(const char *id, xiot_dev_summary_t *dev_summary);` | Build a summary change message |
| `cJSON *xiot_child_add_message_create(const char *id, const char *parent_did, xiot_dev_summary_t dev_summary[], int dev_summary_cnt);` | Build a child-device add message |
| `cJSON *xiot_child_remove_message_create(const char *id, const char *parent_did, const char *dev_did[], int dev_cnt);` | Build a child-device remove message |
| `cJSON *xiot_event_occurred_message_create(const char *id, const char *did, uint16_t siid, uint16_t eiid, const xiot_prop_arg_t args[], int args_cnt);` | Build an event-occurred message |
| `cJSON *xiot_property_change_message_create(const char *id, xiot_prop_info_t info[], xiot_prop_val_t vals[], int prop_cnt);` | Build a property change message |
| `cJSON *xiot_property_notify_message_create(const char *id, xiot_prop_info_t infos[], xiot_prop_val_t vals[], int prop_cnt);` | Build a property report message |
| `cJSON *xiot_action_result_iq_create(const char *id, xiot_action_result_t result[], int result_cnt);` | Build an action result IQ |
| `cJSON *xiot_property_write_result_iq_create(const char *id, xiot_prop_info_t info[], xiot_prop_result_t result[], int prop_cnt);` | Build a property write result IQ |
| `cJSON *xiot_property_read_result_iq_create(const char *id, xiot_prop_info_t info[], xiot_prop_result_t result[], int prop_cnt);` | Build a property read result IQ |
| `cJSON *xiot_get_children_result_iq_create(const char *id, xiot_dev_summary_t dev_summary[], int dev_summary_cnt);` | Build a child-device list result IQ |
| `cJSON *xiot_get_access_key_query_iq_create(const char *id);` | Build a get-accesskey query IQ |
| `cJSON *xiot_set_access_key_query_iq_create(const char *id, const char *key);` | Build a set-accesskey query IQ |
| `cJSON *xiot_get_timestamp_query_iq_create(const char *id, const char *timestamp);` | Build a timestamp query IQ |
| `cJSON *xiot_ping_iq_create(const char *id, int query);` | Build a ping IQ |
| `cJSON *xiot_byebye_iq_create(const char *id, int query);` | Build a byebye IQ |
| `cJSON *xiot_rpc_result_iq_create(const char *id, cJSON *data);` | Build an RPC result IQ |
| `xiot_cloud_msg_t *xiot_cloud_msg_parse(const char *msg, int len);` | Parse a downlink cloud message |
| `void xiot_cloud_msg_free(xiot_cloud_msg_t *msg);` | Free the parse result |
| `void xiot_action_result_release(xiot_action_result_t *result);` | Free an action result object |

### 15.6 Key macros

| Name | Description |
|------|------|
| `XCP_CONNECT_MODE` | Currently `XCP_TLS_CRT_MODE` (certificate mode); `XCP_KEY_PAIR_MODE` and `XCP_TLS_PSK_MODE` also exist |
| `XCP_CA_CRT_PEM` | Built-in CA certificate (PEM) |
| `xcp_msg_cb_t` / `xcp_connect_evt_cb_t` | Message callback / connection state callback prototypes |

> **Note**
>
> - `xcp_client_send()` serializes internally with `cJSON_PrintUnformatted()`, sends the buffer and frees it; ownership of the `cJSON *` you pass in remains with the caller.
> - The output buffer of `xcp_client_get_packet_id()` must be at least `21` bytes (`XIOT_CLOUD_MSG_ID_STRING_SIZE`).
> - The curve25519, ed25519 and socket HAL code under `components/xcp_client/thirdparty/` is third-party code and is not counted in the coverage statistics of this document.

---

## 16. XMODEM transfer (xmodem)

`components/xmodem/` implements the XMODEM (128/1K) transmit state machine and CRC utilities, reused by the MCU OTA.
`xmodem.h` provides the control characters, block size constants and CRC computation; `xmodem_transmitter.h` provides the transmitter handle and
the read/write/buffer callback registration. For the full state machine and usage see [Components API](components.md) and
[MCU OTA](MCU_OTA.md).

Further reading: [MCU OTA](MCU_OTA.md) · [Components API](components.md)

### 16.1 `components/xmodem/xmodem.h`

| Function signature | Description |
|---------|------|
| `uint8_t xmodem_calculate_crc(const uint8_t *data, const uint32_t size, uint16_t *result);` | Compute the XMODEM CRC16, returns 0 on success |
| `uint32_t joyinside_calculate_crc32(uint32_t crc, uint8_t const *buf, uint32_t len);` | Compute CRC32 (can be accumulated across segments) |
| `int joyinside_calculate_file_crc32(const char *file_path, uint32_t file_size, uint32_t *out_crc32);` | Compute the CRC32 of a file, returns 0 on failure |

### 16.2 `components/xmodem/xmodem_transmitter.h`

| Function signature | Description |
|---------|------|
| `xmodem_transmit_status_t xmodem_transmit_state(xmodem_handle_t handle);` | Read the transmitter state |
| `xmodem_handle_t xmodem_transmit_create(xmodem_type_t type, uint32_t size);` | Create a transmitter (block type, total size) |
| `void xmodem_transmit_destory(xmodem_handle_t handle);` | Destroy a transmitter |
| `int xmodem_transmit_process(xmodem_handle_t handle, uint32_t current_time);` | Drive the state machine (pass the current time) |
| `void xmodem_transmitter_set_callback_write(xmodem_handle_t handle, xmodem_transmit_write_cb_t cb);` | Set the write callback |
| `void xmodem_transmitter_set_callback_read(xmodem_handle_t handle, xmodem_transmit_read_cb_t cb);` | Set the read callback |
| `void xmodem_transmitter_set_callback_is_inbound_empty(xmodem_handle_t handle, is_inbound_empty_cb_t cb);` | Set the "receive buffer empty" query callback |
| `void xmodem_transmitter_set_callback_is_outbound_full(xmodem_handle_t handle, is_outbound_full_cb_t cb);` | Set the "send buffer full" query callback |
| `void xmodem_transmitter_set_callback_get_buffer(xmodem_handle_t handle, xmodem_transmit_get_block_cb_t cb);` | Set the per-block data fetch callback |

### 16.3 Key constants

| Name | Value |
|------|----|
| `XMODEM_BLOCK_SIZE` / `XMODEM_1K_BLOCK_SIZE` | 1024 |
| `XMODEM_128_BLOCK_SIZE` | 128 |
| Control characters | `SOH`=0x01, `STX`=0x02, `EOT`=0x04, `ACK`=0x06, `NACK`=0x15, `ETB`=0x17, `CAN`=0x18, `CTRL_Z`=0x1A, `CRC16`=0x43 |

> **Note**
>
> - The `size` of `xmodem_transmit_create()` is the total byte count, and `xmodem_transmit_process()` must be called externally at a fixed cadence.
> - The `write_status` of the write callback is an out-parameter used to return the underlying write status.

---

## 17. Battery monitoring (battery)

`components/battery/battery.h` provides the battery voltage sampling interface. Note that the header keeps the old
`bat_monitor_*` handle-style API inside `#if 0`; what actually compiles are the three functions `battery_init()` / `battery_calc()` /
`battery_finish()`. For usage see [Components API](components.md).

Further reading: [Components API](components.md)

### 17.1 `components/battery/battery.h`

| Function signature | Description |
|---------|------|
| `bat_monitor_handle_t bat_monitor_create(const bat_monitor_config_t *config);` | Create a battery monitor instance (`#if 0`, not compiled) |
| `void bat_monitor_set_event_cb(bat_monitor_handle_t handle, bat_monitor_event_cb_t event_cb, void *user_data);` | Set the battery event callback (`#if 0`, not compiled) |
| `void bat_monitor_destroy(bat_monitor_handle_t handle);` | Destroy a battery monitor instance (`#if 0`, not compiled) |
| `int battery_init();` | Initialize battery sampling |
| `float battery_calc();` | Sample and convert the battery voltage/level |
| `void battery_finish();` | Deinitialize battery sampling |

> **Note**
>
> - `bat_monitor_create()` / `bat_monitor_set_event_cb()` / `bat_monitor_destroy()` sit in an `#if 0` branch and are not compiled, so calling them fails to link; the matching `bat_monitor_handle_t`, `bat_monitor_event_t` and `bat_monitor_config_t` are likewise defined only inside `#if 0`.

---

## 18. API coverage verification table

The "collected" count comes from a script that compares every signature in each header one by one with the body of this document; any missing signature makes that entry smaller than the "public functions" count.

### 18.1 Summary by module

| Module | Headers | Public functions | Collected | Coverage |
|------|---------|-----------|--------|--------|
| Global state and dialogue control (chapter 1) | 1 | 30 | 30 | 100% |
| Audio subsystem: playback, Opus codec and MP3 stream parsing (chapter 2) | 4 | 33 | 33 | 100% |
| Board abstraction, LCD and device information (chapter 3) | 3 | 28 | 28 | 100% |
| Task monitoring, latency probe and UDP recording (debug tools) (chapter 4) | 3 | 16 | 16 | 100% |
| Timer scheduling and cron alarms (chapter 5) | 3 | 24 | 24 | 100% |
| Proximity wake-up (prox_wakeup) (chapter 6) | 6 | 26 | 26 | 100% |
| UART protocol and MCU OTA (chapter 7) | 5 | 49 | 49 | 100% |
| The module's own OTA (chapter 8) | 1 | 4 | 4 | 100% |
| XIoT property-model cloud connection (xiot_cloud) (chapter 9) | 6 | 49 | 49 | 100% |
| JoyInside AI channel (joyinside) (chapter 10) | 8 | 56 | 56 | 100% |
| Logging (joyinside_log) (chapter 11) | 1 | 5 | 5 | 100% |
| Common utility library (joyinside_util) (chapter 12) | 5 | 36 | 36 | 100% |
| WiFi management (wifi_manager) (chapter 13) | 1 | 18 | 18 | 100% |
| BLE provisioning and services (nimble_app) (chapter 14) | 8 | 45 | 45 | 100% |
| XCP cloud client (xcp_client) (chapter 15) | 5 | 55 | 55 | 100% |
| XMODEM transfer (xmodem) (chapter 16) | 2 | 12 | 12 | 100% |
| Battery monitoring (battery) (chapter 17) | 1 | 6 | 6 | 100% |
| **Total** | **63** | **492** | **492** | **100%** |

### 18.2 Details by header

| Chapter | Header | Declarations | Unique functions | Collected | Coverage |
|------|--------|--------|-----------|--------|--------|
| 1 | `main/joyinside_global.h` | 32 | 30 | 30 | 100% |
| 2 | `main/audio/audio.h` | 12 | 12 | 12 | 100% |
| 2 | `main/audio/udp_sender.h` | 4 | 4 | 4 | 100% |
| 2 | `main/opus_encodec_decodec.h` | 13 | 13 | 13 | 100% |
| 2 | `main/mp3_stream.h` | 4 | 4 | 4 | 100% |
| 3 | `main/hardware/board.h` | 19 | 19 | 19 | 100% |
| 3 | `main/hardware/lcd_nv3002b.h` | 6 | 6 | 6 | 100% |
| 3 | `main/dev_info/dev_info.h` | 3 | 3 | 3 | 100% |
| 4 | `main/task_monitor.h` | 3 | 3 | 3 | 100% |
| 4 | `main/lat_probe.h` | 8 | 8 | 8 | 100% |
| 4 | `main/recorder/udp_recorder.h` | 5 | 5 | 5 | 100% |
| 5 | `main/scheduler/device_timer.h` | 6 | 6 | 6 | 100% |
| 5 | `main/scheduler/timer_scheduler.h` | 7 | 7 | 7 | 100% |
| 5 | `main/cron_alarm.h` | 11 | 11 | 11 | 100% |
| 6 | `main/prox_wakeup/udp/prox_wakeup_udp.h` | 4 | 4 | 4 | 100% |
| 6 | `main/prox_wakeup/udp/prox_wakeup_udp_dev.h` | 6 | 6 | 6 | 100% |
| 6 | `main/prox_wakeup/ble/prox_wakeup_ble.h` | 5 | 5 | 5 | 100% |
| 6 | `main/prox_wakeup/ble/prox_wakeup_ble_dev.h` | 4 | 4 | 4 | 100% |
| 6 | `main/prox_wakeup/mic/prox_wakeup_mic.h` | 5 | 5 | 5 | 100% |
| 6 | `main/prox_wakeup/rms_config/rms_config.h` | 2 | 2 | 2 | 100% |
| 7 | `main/uart_protocol/protocol.h` | 10 | 10 | 10 | 100% |
| 7 | `main/uart_protocol/spec_protocol.h` | 15 | 15 | 15 | 100% |
| 7 | `main/uart_protocol/uart_handler.h` | 11 | 11 | 11 | 100% |
| 7 | `main/uart_protocol/Factory/uart_factory.h` | 5 | 5 | 5 | 100% |
| 7 | `main/uart_protocol/xmodem_ota.h` | 8 | 8 | 8 | 100% |
| 8 | `main/ota/ota.h` | 4 | 4 | 4 | 100% |
| 9 | `main/xiot_cloud/cloud.h` | 14 | 14 | 14 | 100% |
| 9 | `main/xiot_cloud/module_spec.h` | 24 | 24 | 24 | 100% |
| 9 | `main/xiot_cloud/ota_message.h` | 2 | 2 | 2 | 100% |
| 9 | `main/xiot_cloud/resource_download.h` | 4 | 4 | 4 | 100% |
| 9 | `main/xiot_cloud/timestamp_calc.h` | 4 | 4 | 4 | 100% |
| 9 | `main/xiot_cloud/color_request.h` | 1 | 1 | 1 | 100% |
| 10 | `main/joyinside/joyinside.h` | 15 | 15 | 15 | 100% |
| 10 | `main/joyinside/joyinside_book.h` | 17 | 17 | 17 | 100% |
| 10 | `main/joyinside/audio_message.h` | 13 | 13 | 13 | 100% |
| 10 | `main/joyinside/base64.h` | 4 | 4 | 4 | 100% |
| 10 | `main/joyinside/hmac_signature.h` | 1 | 1 | 1 | 100% |
| 10 | `main/joyinside/joyinside_hmac.h` | 4 | 4 | 4 | 100% |
| 10 | `main/joyinside/jwt.h` | 1 | 1 | 1 | 100% |
| 10 | `main/joyinside/ws_params.h` | 1 | 1 | 1 | 100% |
| 11 | `components/joyinside_log/joyinside_log.h` | 5 | 5 | 5 | 100% |
| 12 | `components/joyinside_util/joyinside_event.h` | 5 | 5 | 5 | 100% |
| 12 | `components/joyinside_util/joyinside_kv.h` | 8 | 8 | 8 | 100% |
| 12 | `components/joyinside_util/joyinside_mutex.h` | 5 | 5 | 5 | 100% |
| 12 | `components/joyinside_util/joyinside_time.h` | 10 | 10 | 10 | 100% |
| 12 | `components/joyinside_util/joyinside_timer.h` | 8 | 8 | 8 | 100% |
| 13 | `components/wifi_manager/wifi_manager.h` | 18 | 18 | 18 | 100% |
| 14 | `components/nimble_app/nimble_app.h` | 5 | 5 | 5 | 100% |
| 14 | `components/nimble_app/ble_gatt_tls.h` | 5 | 5 | 5 | 100% |
| 14 | `components/nimble_app/ble_message.h` | 9 | 9 | 9 | 100% |
| 14 | `components/nimble_app/common.h` | 1 | 1 | 1 | 100% |
| 14 | `components/nimble_app/gatt_tls/jd_gatt_tls.h` | 17 | 17 | 17 | 100% |
| 14 | `components/nimble_app/gatt_tls/lower_tls.h` | 4 | 4 | 4 | 100% |
| 14 | `components/nimble_app/gatt_tls/upper_tls.h` | 3 | 3 | 3 | 100% |
| 14 | `components/nimble_app/gatt_tls/hkdf_sha256.h` | 1 | 1 | 1 | 100% |
| 15 | `components/xcp_client/src/xcp_client.h` | 11 | 11 | 11 | 100% |
| 15 | `components/xcp_client/src/xcp_transport.h` | 6 | 6 | 6 | 100% |
| 15 | `components/xcp_client/src/netconfig.h` | 2 | 2 | 2 | 100% |
| 15 | `components/xcp_client/src/xcp_verify_default.h` | 17 | 17 | 17 | 100% |
| 15 | `components/xcp_client/src/xiot_protocol.h` | 19 | 19 | 19 | 100% |
| 16 | `components/xmodem/xmodem.h` | 3 | 3 | 3 | 100% |
| 16 | `components/xmodem/xmodem_transmitter.h` | 9 | 9 | 9 | 100% |
| 17 | `components/battery/battery.h` | 6 | 6 | 6 | 100% |

| Summary | Headers | Declarations | Unique functions | Collected | Coverage |
|------|--------|--------|-----------|--------|--------|
| main/ + components/ | 63 | 494 | 492 | 492 | 100% |

### 18.3 Counting notes

- For the exclusion list and counting rules see "Overview → Scope".
- `components/xcp_client/thirdparty/` contains 17 headers and 148 declarations, all third-party implementations, and is not included in this table.
- In `main/joyinside_global.h`, `audio_tts_enable_set()` / `audio_tts_enable_get()` are each declared twice, and `main/joyinside/joyinside_book.h` declares `joyinside_cloud_is_connected()` and `joyinside_cloud_connect()` twice.

---

## Related documents

- [Main application-layer API](main.md) — detailed description and examples for each module in `main/`
- [Components API](components.md) — detailed description and examples for each module in `components/`
- [Joyinside cloud connection](Joyinside.md) — the WebSocket channel and AI dialogue protocol
- [UART protocol](uart-protocol.md) — frame format and command words between the module and the MCU
- [MCU OTA](MCU_OTA.md) — delivering MCU firmware over XMODEM
- [OTA](OTA.md) — the module's own A/B partition upgrade
- [Log component](log.md) / [Utility library](util.md)
- [Quick start](quick-start.md) · [Build and release](build-and-release.md)

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
