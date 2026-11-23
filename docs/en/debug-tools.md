# Debug tools

> English | [简体中文](../debug-tools.md)

This document summarizes the four kinds of debugging facilities built into the firmware: the UDP dual-channel recording bypass, the end-to-end latency probe, task/memory/Socket monitoring, and the `joyinside>` console commands. It also describes the companion PC host tool `tools/recorder_tool/` and the UDP protocol. All ports, macros and function signatures are taken from the repository code.

---

## 1. Overview

| Tool | Source files | Part of the build | Use case |
|------|--------|--------------|----------|
| UDP dual-channel recording | `main/recorder/udp_recorder.c/.h` | **No** (not in `SRCS` of `CMakeLists.txt`) | Capture raw MIC and post-AFE audio to analyze audio quality and false/missed wake-ups |
| Latency probe | `main/lat_probe.c/.h` | Yes (gated by `CONFIG_TD_ENABLE_DEBUG_LOG`, off by default) | Measure wake-up→mic open (W), speech end→ASR final (X), final→first TTS packet (Y) |
| Task/Socket monitoring | `main/task_monitor.c/.h` | Yes | Observe task stack watermarks, CPU usage, LWIP socket leaks |
| Console commands | `main/main.c` | Yes | Query version, memory, WiFi status, volume, TTS and pid configuration on site |
| UDP audio mirror | `main/audio/udp_sender.c/.h` | Yes | Mirror every uplink OPUS frame to a PC (currently disabled by the switch macro) |
| PC host tool | `tools/recorder_tool/audio_tool.py` | — | Works with UDP recording: receives both audio streams and writes WAV files |

---

## 2. Architecture and directory layout

```text
main/
├── recorder/udp_recorder.c / .h    # Dual-channel UDP recording bypass (not compiled)
├── lat_probe.c / .h                # End-to-end latency probe
├── task_monitor.c / .h             # Task info, Socket statistics
├── audio/udp_sender.c / .h         # Uplink audio UDP mirror
└── main.c                          # joyinside> console (esp_console REPL)
tools/
└── recorder_tool/
    ├── audio_tool.py               # tkinter host tool (standard library only)
    ├── build_exe.bat               # PyInstaller packaging script
    └── README.md                   # Tool documentation and protocol mapping
```

### 2.1 Build participation (`main/CMakeLists.txt`)

- `task_monitor.c`, `lat_probe.c` and `audio/udp_sender.c` are explicitly listed in `SRCS`;
- `recorder/udp_recorder.c` **is not listed in `SRCS`**; only `INCLUDE_DIRS` contains `./recorder`.
  The repository also has no call sites for `udp_recorder_init()` / `udp_recorder_feed_*()`.
  Therefore **the current firmware produces no UDP recording data**; to use it you must first add the file
  to `SRCS` and call `udp_recorder_init()` in `app_main` (see 8.1).
- When `CONFIG_TD_ENABLE_DEBUG_LOG` is off, `lat_probe.c` is an entirely empty translation unit,
  and `lat_probe.h` degrades all interfaces to empty macros.

---

## 3. Key data structures

### 3.1 Recording context `recorder_ctx_t` (`udp_recorder.c`)

```c
typedef struct {
    bool inited;
    volatile bool peer_known;
    volatile bool pc_recording;
    volatile uint32_t last_hb_ms;

    int audio_sock;
    int hb_sock;
    struct sockaddr_in peer;

    RingbufHandle_t ringbuf;

    uint32_t seq_raw;
    uint32_t seq_afe;
    volatile bool wakeup_pending;

    uint8_t *raw_pkt;
    int raw_pkt_cap;
    uint8_t *afe_pkt;
    int afe_pkt_cap;
} recorder_ctx_t;
```

### 3.2 Recording packet format (8-byte header)

```c
#define PKT_HDR_SIZE          8
#define STREAM_RAW            0
#define STREAM_AFE            1
#define FLAG_WAKEUP           0x01
```

| Offset | Length | Meaning |
|------|------|------|
| `[0..3]` | 4 | `uint32` little-endian sequence number `seq` (raw / afe streams are counted independently) |
| `[4]` | 1 | `stream_id`: `0` = raw, `1` = afe |
| `[5]` | 1 | `channels`: actual channel count for raw, fixed `1` for afe |
| `[6]` | 1 | `flags`: `bit0` = this packet carries the wake-up mark (`FLAG_WAKEUP`) |
| `[7]` | 1 | Reserved, fixed 0 |
| `[8..]` | N | TDM interleaved `int16` little-endian PCM |

### 3.3 Task information `task_info_t` (`task_monitor.h`)

```c
typedef struct {
    char name[TASK_NAME_LEN];
    int core_id;                // Core the task runs on (-1 means not pinned)
    UBaseType_t priority;
    size_t stack_total;          // Total stack (bytes)
    size_t stack_used;           // Used stack (bytes)
    size_t stack_watermark;      // Remaining watermark (bytes)
    float cpu_usage;             // CPU usage (%)
} task_info_t;
```

Here `TASK_NAME_LEN` is `configMAX_TASK_NAME_LEN`.

### 3.4 Latency anchors (`lat_probe.c`)

```c
static volatile uint32_t s_turn      = 0;
static volatile uint32_t s_t_wake    = 0;
static volatile uint32_t s_t_mic     = 0;
static volatile uint32_t s_t_vad_end = 0;
static volatile uint32_t s_t_final   = 0;
static volatile uint32_t s_t_bin0    = 0;
```

All are single-word `uint32` millisecond timestamps; writers live in the AFE event thread and the WS callback thread respectively, and with single writer/single reader no locking is needed.

---

## 4. API and parameters

### 4.1 UDP recording (`main/recorder/udp_recorder.h`, verbatim)

```c
void udp_recorder_init(void);
bool udp_recorder_is_recording(void);
void udp_recorder_feed_raw(const int16_t *buf, int samples_per_ch, int channels);
void udp_recorder_feed_afe(const int16_t *buf, int bytes);
void udp_recorder_mark_wakeup(void);
```

| Function | Description |
|------|------|
| `udp_recorder_init(void)` | Called once from `app_main`: starts the heartbeat listener and the sender task; the tasks wait for WiFi themselves; a `static bool started` prevents re-entry |
| `udp_recorder_is_recording(void)` | Checked first at the tap entry; `true` requires `inited`, `peer_known` and `pc_recording` all set, and less than `HB_TIMEOUT_MS` since the last heartbeat |
| `udp_recorder_feed_raw(const int16_t *buf, int samples_per_ch, int channels)` | Raw MIC tap, `buf` is TDM-interleaved `int16` |
| `udp_recorder_feed_afe(const int16_t *buf, int bytes)` | Post-AFE tap, single channel |
| `udp_recorder_mark_wakeup(void)` | Marks the next AFE data packet as wake-up |

### 4.2 Latency probe (`main/lat_probe.h`, verbatim)

```c
uint32_t lat_now_ms(void);
void lat_turn_begin(void);
uint32_t lat_get_turn_id(void);
void lat_mark_wakeup(void);
void lat_mark_capture_open(void);
void lat_mark_vad_end(void);
void lat_mark_asr_final(uint32_t t_final_ms);
void lat_mark_tts_bin(void);
```

Fallback definitions provided by the header when `CONFIG_TD_ENABLE_DEBUG_LOG` is not defined:

```c
#define lat_now_ms()                (0U)
#define lat_turn_begin()            do {} while (0)
#define lat_get_turn_id()           (0U)
#define lat_mark_wakeup()           do {} while (0)
#define lat_mark_capture_open()     do {} while (0)
#define lat_mark_vad_end()          do {} while (0)
#define lat_mark_asr_final(t)       do { (void)(t); } while (0)
#define lat_mark_tts_bin()          do {} while (0)
```

### 4.3 Task and Socket monitoring (`main/task_monitor.h`, verbatim)

```c
esp_err_t get_tasks_info(task_info_t *info_array, size_t *num_tasks);
void print_tasks_info(void);
void print_socket_info(void);
```

Return codes of `get_tasks_info()`:

| Return | Meaning |
|------|------|
| `ESP_OK` | Success |
| `ESP_ERR_NOT_SUPPORTED` | `CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS` or `CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID` not enabled |
| `ESP_ERR_INVALID_ARG` | `info_array` or `num_tasks` is `NULL` |
| `ESP_ERR_NO_MEM` | Allocation of the temporary `TaskStatus_t` array failed |
| `ESP_ERR_INVALID_SIZE` | Actual task count exceeds the array capacity (contents are still filled in) |
| `ESP_FAIL` | `uxTaskGetNumberOfTasks()` returned 0 |

The current implementation of `print_tasks_info()` **does not print** the table above; it calls
`esp_gmf_oal_sys_get_real_time_stats(3000, false)` directly, and the tabular printing code is kept
inside `#if 0`.

### 4.4 UDP mirror sender (`main/audio/udp_sender.h`, verbatim)

```c
int udp_sender_open(void);
int udp_sender_open_to(const char *ip, uint16_t port);
int udp_sender_send(const void *data, int len);
void udp_sender_close();
```

> Note: the header comment says `udp_sender_send(fd, data, len)`, but both the implementation and the
> declaration are `udp_sender_send(const void *data, int len)` (the fd is kept in a file-level static
> variable). In addition, `main/prox_wakeup/udp/prox_wakeup_udp.c` has another `static` function with
> the same name, `udp_sender_send(int fd, const uint8_t *data, size_t len)`; the two are unrelated, so do
> not confuse them when troubleshooting.

### 4.5 Console commands (`main/main.c`)

The REPL prompt is `joyinside>`, with `max_cmdline_length = 512` and `task_stack_size = 8192`,
provided on the device through USB Serial/JTAG:

| Command | Prompt | Purpose |
|------|------|------|
| `version` | — | Prints `FIRM_VERSION` |
| `ps` | — | `print_mem("monitor")` + `print_tasks_info()` |
| `log_level` | `verbose:0 debug:1 info:2 warning:3 error:4` | Sets the global log level and writes it to KV |
| `ls` | `<path>` | Walks a SPIFFS directory (`opendir`/`readdir`) |
| `pwd` | — | Prints the current directory (initially `/v`) |
| `download` | `<url> <file_path> <file_size> [md5]` | Download with length/MD5 verification |
| `wget` | `<url> [file_path]` | Simple download |
| `rm` | `<file_path> [file_path ...]` | Deletes files |
| `wifi` | `connect <ssid> [password]` / `disconnect` / `status` | WiFi control and status |
| `reboot` | — | Reboots |
| `reset` | — | Factory reset: clears configuration, then reboots |
| `vol` | `[0-100]` | Sets/queries volume |
| `wake_up` | — | Wake word test (the current implementation only prints `wake up!`) |
| `tts` | `<text>` | Requests cloud TTS |
| `pid` | — | Prints pid/appid/accesskey/feature_version/model_id |
| `setpid` | `<pid> <appid> <accesskey_id> <accesskey_secret> <vendorid> [feature_version] [model_id]` | Writes the device triple; on failure it rolls back and returns `-1` |

---

## 5. Processing flow

### 5.1 UDP recording handshake and data flow

```mermaid
sequenceDiagram
    participant PC as audio_tool.py
    participant DEV as udp_recorder (ESP32-S3)
    PC->>DEV: UDP:3333 heartbeat byte1=1 (1Hz)
    DEV-->>PC: UDP:3333 single byte 0xAA
    DEV->>DEV: record peer IP, peer_known=true, pc_recording=true
    DEV->>DEV: feed_raw / feed_afe build 8-byte header + PCM, xRingbufferSend non-blocking
    DEV-->>PC: UDP:3334 audio packets
    PC->>PC: write raw_*.wav / afe_*.wav by stream_id
    PC->>DEV: heartbeat byte1=0
    DEV->>DEV: pc_recording=false, stop packetizing
```

Timeout criterion: `(REC_NOW_MS() - last_hb_ms) >= HB_TIMEOUT_MS` (3000 ms) automatically counts as stopped recording, with no need for the PC to send an explicit stop.

### 5.2 Measurement windows of the latency probe

```mermaid
flowchart LR
    A[AFE WAKEUP_START] -->|lat_turn_begin + lat_mark_wakeup| B[W start]
    B -->|chat_capture_set true| C[lat_mark_capture_open: W end]
    C --> D[AFE VAD_END: lat_mark_vad_end]
    D -->|X start| E[ASR IS_FINAL received]
    E -->|lat_mark_asr_final: X end / Y start| F[First TTS BINARY]
    F -->|lat_mark_tts_bin: Y end| G[Log output]
```

Print formats (`joyinside_log_info` / `joyinside_log_warn`):

```text
[LAT] t%u wakeup=%u
[LAT] t%u W=%dms
[LAT] t%u vad_end=%u
[LAT] t%u X=%dms
[LAT] t%u Y=%dms
[LAT] t%u X=n/a (no vad_end anchor)
[LAT] t%u SEND_SLOW cost=%dms
```

---

## 6. Configuration items (actual values)

| Macro / configuration | Value | Location |
|-----------|-----|------|
| `HB_PORT` | `3333` | `udp_recorder.c` |
| `AUDIO_PORT` | `3334` | `udp_recorder.c` |
| `HB_TIMEOUT_MS` | `3000` | `udp_recorder.c` |
| `HB_RECV_BUF` | `64` | `udp_recorder.c` |
| `AUDIO_SNDBUF_BYTES` | `(64 * 1024)` | `udp_recorder.c` (`SO_SNDBUF`) |
| `RINGBUF_BYTES` | `(64 * 1024)` | `udp_recorder.c` (PSRAM ring buffer) |
| Heartbeat socket receive timeout | `300 ms` (`SO_RCVTIMEO`) | `udp_recorder.c` |
| Heartbeat reply | single byte `0xAA` | `udp_recorder.c` |
| Recording task priority | both `manager_task` / `sender_task` are `4`, `tskNO_AFFINITY`, stack in PSRAM | `udp_recorder.c` |
| `UDP_SENDER_DEFAULT_IP` | `"127.0.0.1"` | `udp_sender.c` (placeholder loopback address) |
| `UDP_SENDER_DEFAULT_PORT` | `5004` | `udp_sender.c` |
| `CONFIG_TD_ENABLE_DEBUG_LOG` | default `n` (`# CONFIG_TD_ENABLE_DEBUG_LOG is not set` in `sdkconfig.defaults`) | `main/Kconfig.projbuild` |
| `CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS` | `y` | `sdkconfig.defaults` |
| `CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID` | `y` | `sdkconfig.defaults` |
| `CONFIG_LWIP_MAX_SOCKETS` | `32` | `sdkconfig.defaults` |
| System monitoring period | `pdMS_TO_TICKS(10 * 1000)` | `main.c` `sys_monitor_task` |
| System monitoring task | stack `128 * 1024`, priority `1`, `tskNO_AFFINITY`, stack in PSRAM | `main.c` |

---

## 7. Typical usage

### 7.1 Capturing raw MIC and AFE audio

Prerequisites: the device and the PC are on the same LAN, and the PC firewall allows UDP 3333/3334.

Steps:

1. Confirm that `"recorder/udp_recorder.c"` has been added to `SRCS` of `main/CMakeLists.txt` in your
   repository version, and that `udp_recorder_init()` is called inside `app_main` (not yet wired up in the
   current version, see 8.1);
2. Add `udp_recorder_feed_raw()` inside `audio_reco_read_cb` in `audio.c`, add `udp_recorder_feed_afe()`
   where post-AFE data is available, and add `udp_recorder_mark_wakeup()` at the wake-up point;
3. Build and flash; the device connects to the network normally (no special mode and no reboot required);
4. Run the host tool on the PC:

```bash
cd tools/recorder_tool
python3 audio_tool.py
```

5. When the status shows "connected", the device heartbeat acknowledgement has been received. Click
   "Start recording", say the wake word to the device and have a normal conversation, then click
   "Stop recording";
6. The output directory then contains `raw_<timestamp>.wav` (TDM-interleaved multi-channel) and
   `afe_<timestamp>.wav` (single channel).

Packaging a standalone exe (requires `pip install pyinstaller` first):

```bash
cd tools/recorder_tool
build_exe.bat      # Produces dist\audio_tool.exe
```

The script actually executes `python -m PyInstaller --onefile --windowed --name audio_tool
--distpath dist --workpath build_pyi --specpath build_pyi audio_tool.py`.

### 7.2 Quantifying end-to-end latency

```bash
# Enable the probe, then rebuild
idf.py menuconfig        # Jingdong IoT configure -> TD_ENABLE_DEBUG_LOG
idf.py build flash monitor
```

Key points:

- The probe uses **a single local clock** (`esp_timer_get_time()`) and never compares clocks across machines;
- The X start point is the local `VAD_END`, which is later than the user actually stopping speech by
  `vad_min_noise_ms` (300 ms when the probe is enabled), so that configuration value must be stated
  together with any reported number;
- W is only defined for the "cold-start turn triggered by the wake word"; continuous-dialogue turns are
  opened by `VAD_START` and report `W=n/a (no wakeup anchor)` for that turn;
- E2E = X + Y, obtained on the script side by summing the `t%u` of the same turn;
- Turn number `t0` means no turn has been opened yet (`lat_turn_begin()` was not called), and marks from
  such a turn cannot be attributed to a turn.

If `[LAT] t%u SEND_SLOW cost=%dms` appears (threshold `cost > 60000` microseconds), it means
`joyinside_ws_write_bin()` blocked while sending and the TCP buffer is backing up, which inflates X for
that turn and must not be attributed to the cloud.

### 7.3 Memory and Socket troubleshooting

Enter `ps` and `log_level 1` at the `joyinside>` prompt. `ps` first prints the three-line statistics of
`print_mem("monitor")` (internal RAM / 8-bit heap / largest contiguous block / current task stack
watermarks), then calls `print_tasks_info()` to output the GMF real-time statistics table.

`sys_monitor_task` runs `print_mem()` + `print_socket_info()` automatically every 10 seconds, and the
Socket line format is:

```text
lwip sockets: used=%d/%d (tcp=%d udp=%d other=%d), used_fds=[...]
```

Criterion: if `used` rises monotonically with uptime, fds are leaking; `used_fds` lists the concrete fds
for comparison against `CONFIG_LWIP_MAX_SOCKETS` (32).

---

## 8. Troubleshooting and caveats

### 8.1 Recording tool "connected but no data"

| Check point | Description |
|--------|------|
| Whether `udp_recorder.c` is compiled | `SRCS` of the current `main/CMakeLists.txt` does not include it; `./recorder` in `INCLUDE_DIRS` only makes its headers includable |
| Whether `udp_recorder_init()` is called | There is no call site in the repository; you must add one in `app_main` yourself |
| Whether the taps are wired up | With no call sites for `udp_recorder_feed_raw()` / `udp_recorder_feed_afe()`, no packets are produced at all |
| Heartbeat switch | If the 2nd byte of the PC heartbeat is `0`, or no heartbeat arrives for more than 3000 ms, `udp_recorder_is_recording()` returns `false` |
| Log hint | `udp_recorder: ringbuf full, drop pkt(%d)` (rate-limited to one per 2 s) means the 64 KB ring buffer is full and packets are being dropped deliberately |
| Send failure | `udp_recorder: sendto fail errno=%d`; check the PC port and firewall |
| Setup failure | `udp_recorder: hb bind fail %d` (3333 in use), `udp_recorder: sockets_init failed, recorder disabled` |

### 8.2 UDP mirror (`udp_sender`) not working

The first statement in `udp_sender_send()` is:

```c
if (!_udp_send_enalbe) {
    return -1;
}
```

`_udp_send_enalbe` is defined in `udp_sender.c` as `static bool _udp_send_enalbe = false;`, and
**nowhere in the whole file is it ever assigned `true`**, so this mirror path currently never sends.
Even with the switch enabled, the target address is the placeholder `127.0.0.1:5004` and must be changed
to the real debug host address; `wifi_manager_init()` calls `udp_sender_open()` after WiFi starts, and
`wifi_manager_stop()` calls `udp_sender_close()`.

### 8.3 Task statistics table not printed / errors returned

- `get_tasks_info()` returns `ESP_ERR_NOT_SUPPORTED` directly when
  `CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS` or `CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID` is not enabled;
- In the implementation `stack_total` is hardcoded to `8*1024` and is not the task's real stack size, so
  the stack utilization must be recalculated from the parameters used when the task was created;
- `print_tasks_info()` currently goes through `esp_gmf_oal_sys_get_real_time_stats(3000, false)`,
  which prints an extremely wide table and has a very high formatting stack cost.

### 8.4 GMF statistics must not go into a timer callback

The comment of `sys_monitor_task` in `main.c` records explicitly: putting the statistics into an
`esp_timer` callback overloaded the timer's 8 KB stack and blocked all timers; the extra-wide UTF-8 table
of `print_task` also corrupted the adjacent PSRAM heap metadata, showing up as `LoadProhibited` when
`print_mem()` walked the heap (once misdiagnosed as heap corruption). Production builds therefore keep
only the lightweight `print_mem()`, and `print_tasks_info()` is commented out.

### 8.5 Console usage caveats

- The REPL runs over USB Serial/JTAG (`usb_serial_jtag_driver_install()` +
  `usb_serial_jtag_vfs_use_driver()`), not UART0;
- `log_level` writes the level to KV (`JOYINSIDE_KV_LOG_LEVEL`), and it survives a reboot;
- If writing any field of `setpid` fails, all 7 KV keys are deleted and `-1` is returned, so they must be
  written again afterwards;
- `download` skips verification when the length of the `md5` argument is not 32 (see `file_download`).

---

## Related documents

- [Audio pipeline](audio-pipeline.md)
- [Log module](log.md)
- [Utility library](util.md)
- [Main application-layer API](main.md)
- [AI cloud connection guide](Joyinside.md)
- [Quick start](quick-start.md)
- [FAQ](faq.md)
- [Documentation index](index.md)

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
