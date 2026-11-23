# Main Application Layer Interface API Usage Guide
> English | [简体中文](../main.md)

This document collects, module by module, the interface API descriptions and usage examples for **all modules** under `main/`, as a reference for application-layer development and secondary development. Function signatures are copied verbatim from `main/**/*.h` (for modules without a header, from the `.c` definitions); the firmware version corresponds to `FIRM_VERSION = "1.7.19"` in `main/version.h`.

---

## Directory Structure

```text
main/
├── main.c                       # [entry] application main entry and event loop
│   └── app_main initialization orchestration, event dispatch, console commands, timer callbacks
├── joyinside_global.c/h         # [core] global state and configuration
│   └── system state machine, dialogue state, volume/gain, KV persistence wrapper
├── state.h                      # [core] event ID enum definitions
│   └── all event numbers used by the event bus (provisioning/cloud/dialogue/system)
├── ble.c                        # [provisioning] BLE provisioning service (no separate header)
│   └── start/stop BLE, provisioning callback saves configuration
├── ntp.c                        # [network] NTP time synchronization (no separate header)
│   └── Aliyun NTP periodic sync, timezone setting, sync-success event
├── cron_alarm.c/h               # [feature] scheduled alarms
│   └── alarm job CRUD, playback control, SPIFFS persistence
├── mp3_stream.c/h               # [util] MP3 streaming parser
│   └── frame sync, ID3 skipping, VBR header parsing, frame callbacks
├── task_monitor.c/h             # [util] task monitor
│   └── task stack watermark / CPU usage statistics, socket leak investigation
├── lat_probe.c/h                # [debug] end-to-end latency probe (§19)
│   └── wakeup→mic-open (W), silence→ASR final (X), final→first TTS packet (Y) marks
├── version.h                    # [config] firmware version macros
│   └── FIRM_VERSION / HW_OEM / HW_VERSION
├── opus_encodec_decodec.c/h     # [audio] Opus codec wrapper (currently not compiled)
├── voice_exit_0_16k.h           # [resource] exit prompt tone 16 kHz PCM array
├── audio/                       # [audio] audio initialization and playback
│   ├── audio.c/h                # audio subsystem init, prompt tone/MP3 playback
│   └── udp_sender.c/h           # uplink audio UDP mirroring (default 127.0.0.1:5004)
├── dev_info/                    # [config] device info KV storage
│   ├── dev_info.c/h             # KV key macros, read/write interfaces, info completeness check
│   └── dev_config.h             # default URL for public config requests
├── hardware/                    # [hardware] board abstraction
│   ├── board.c/h                # board init, input/output devices, volume mapping
│   ├── botton.c                 # buttons (CONFIG_VENDOR_DEMO)
│   └── lcd_nv3002b.c/h          # NV3002B LCD (CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE)
├── joyinside/                   # [cloud] JoyInside AI cloud connection
│   ├── joyinside.c/h            # cloud connection main logic, dialogue control
│   ├── joyinside_book.c/h       # audiobook playback control
│   ├── audio_message.c/h        # audio message encoding/decoding
│   ├── ws_params.c/h            # WebSocket auth parameter construction
│   ├── hmac_signature.c/h       # HMAC signature
│   ├── joyinside_hmac.c/h       # HMAC-SHA256 / MD5 / hex utilities
│   ├── jwt.c/h                  # JWT token generation
│   ├── base64.c/h               # Base64 encoding/decoding
│   ├── get_params.c             # BOTID and other parameter requests (no header)
│   └── params.h                 # placeholder note only (product credentials removed)
├── ota/                         # [upgrade] module self OTA (§18)
│   └── ota.c/h                  # download, write partition, MD5 verification, reboot
├── prox_wakeup/                 # [wake] proximity wake-up
│   ├── udp/                     # UDP multicast wake-up (prox_wakeup_udp / _dev)
│   ├── mic/                     # microphone RMS wake-up (prox_wakeup_mic)
│   ├── rms_config/              # RMS threshold configuration (rms_config)
│   └── ble/                     # BLE proximity wake-up (not compiled, see below)
├── recorder/                    # [recording] UDP recording debug
│   └── udp_recorder.c/h         # recording data UDP upload (not compiled, see below)
├── scheduler/                   # [scheduling] timed task scheduling
│   ├── device_timer.c/h         # device-level timers (24 cloud timers + 1 countdown)
│   ├── timer_scheduler.c/h      # one-shot task scheduler
│   └── utlist.h                 # linked-list macros (uthash subset)
├── uart_protocol/               # [comm] UART protocol and MCU interaction
│   ├── uart_handler.c/h         # UART TX/RX and frame handling
│   ├── protocol.c/h             # command words and protocol TX/RX
│   ├── spec_protocol.c/h        # property model (spec) protocol
│   ├── xmodem_ota.c/h           # MCU passthrough upgrade (XMODEM)
│   ├── joyinside_format.h       # data type enums and result codes
│   ├── joyinside_common.h       # big-endian read/write and packing macros
│   └── Factory/uart_factory.c/h # factory test command handling
└── xiot_cloud/                  # [cloud] XIoT property-model cloud
    ├── cloud.c/h                # cloud connection main logic, property model read/write
    ├── color_request.c/h        # color/light-effect requests (gateway key removed)
    ├── public_config.c          # public config/certificate/BOTID fetch (no header)
    ├── timestamp_calc.c/h       # timestamp calculation
    ├── ota_message.c/h          # OTA event reporting
    ├── resource_download.c/h    # resource download
    ├── module_spec.c/h          # service/property model
    └── object_model.h           # siid/piid enum definitions
```

**Files not taking part in the build** (based on `SRCS` in `main/CMakeLists.txt`):

| File | Status | Description |
| --- | --- | --- |
| `main/opus_encodec_decodec.c` | Commented out (`#"opus_encodec_decodec.c"`) | The header is still included by `audio.c`, but the implementation is not compiled; Opus uplink encoding/decoding is currently unavailable |
| `main/recorder/udp_recorder.c` | Not listed in `SRCS` | Only the source and header are kept; the UDP recording bypass is not built (the recording tap described in `docs/debug-tools.md` only works after you add it to `SRCS` yourself) |
| `main/prox_wakeup/ble/*` | Not listed in `SRCS` | BLE proximity wake-up is not built; the channels actually in effect are `prox_wakeup/udp` + `prox_wakeup/mic`; symbols such as `PROX_WAKEUP_DET_WINDOW_MS` in `prox_wakeup_ble.h` never enter the firmware |

> `main/audio/audio_player/` (`pcm_mixer2`) and `main/audio/voice_player/` (`voice_player`/`vp_*`) **no longer exist** in v1.7.19: mixing and playback are now handled directly by the components `audio_processor`, `esp_ae_eq`, `elastic_pcm_buffer` and by `main/audio/audio.c`. Both directories and their APIs in older documents are historical leftovers; do not reference them again.

Section and dependency mapping of each module:

```text
main/
├── main.c               ──▶ §1  main ──────────────depends on──▶ all modules
├── joyinside_global.c/h ──▶ §2  joyinside_global ──depends on──▶ dev_info / uart_protocol / hardware / lat_probe
├── state.h              ──▶ §3  state (event IDs)
├── ble.c                ──▶ §4  ble ───────────────depends on──▶ dev_info / nimble_app
├── ntp.c                ──▶ §5  ntp ───────────────depends on──▶ joyinside_util (events)
├── dev_info/            ──▶ §6  dev_info ──────────depends on──▶ joyinside_util (KV)
├── hardware/            ──▶ §7  hardware ──────────depends on──▶ esp_codec_dev / esp_lcd
├── audio/               ──▶ §8  audio ─────────────depends on──▶ hardware / audio_processor / mp3_stream
├── joyinside/           ──▶ §9  joyinside ─────────depends on──▶ xcp_client / cJSON / lat_probe
├── xiot_cloud/          ──▶ §10 xiot_cloud ────────depends on──▶ xcp_client / cJSON / scheduler / ota
├── uart_protocol/       ──▶ §11 uart_protocol ─────depends on──▶ xmodem / xiot_protocol
├── prox_wakeup/         ──▶ §12 prox_wakeup ───────depends on──▶ audio / wifi_manager
├── scheduler/           ──▶ §13 scheduler ─────────depends on──▶ joyinside_util (NVS)
├── recorder/            ──▶ §14 recorder (debug only, not compiled)
├── cron_alarm.c/h       ──▶ §15 cron_alarm ────────depends on──▶ esp_cron / audio / SPIFFS
├── mp3_stream.c/h       ──▶ §16 mp3_stream (pure parser, no external dependencies)
├── task_monitor.c/h     ──▶ §17 task_monitor (pure statistics, no external dependencies)
├── ota/                 ──▶ §18 ota ───────────────depends on──▶ xcp_client(hal_http_download) / esp_ota_ops
└── lat_probe.c/h        ──▶ §19 lat_probe (pure instrumentation, no external dependencies)
```

> Dependency summary: `main.c` depends on all modules; `joyinside_global` depends on `dev_info`/`uart_protocol`/`hardware`/`lat_probe`; `audio` depends on `hardware`, the component `audio_processor` and `mp3_stream`; `joyinside`/`xiot_cloud` depend on the external components `xcp_client`/`cJSON`; `xiot_cloud` additionally needs `scheduler` and `ota`; `cron_alarm` depends on `esp_cron` and SPIFFS (`/v`); `ota` depends on the HTTP download of `xcp_client` and on `esp_ota_ops`; `mp3_stream`/`lat_probe`/`task_monitor` are pure utility modules with no external dependencies.

---

## 1. main — Application entry point and event loop

### 1.1 Module overview

`main.c` is the startup entry point and event hub of the whole application. It is responsible for:

- **Initialization orchestration**: initializes KV, file system, event bus, UART, timers, board, audio, WiFi, cloud connection and other subsystems in a fixed order.
- **Event dispatch**: consumes event bus events in a loop via `joyinside_event_run()` and dispatches them to the business handlers.
- **Console commands**: registers debug commands such as `version`/`ps`/`log_level`/`wifi`/`reboot`/`reset`/`vol`/`wake_up`/`tts`/`pid`.
- **Timers and monitoring**: creates the `global_timer` periodic callback and the `sys_monitor_task` system monitor task.

Key default macros (verbatim from `main/main.c`):

| Macro | Default value | Description |
| --- | --- | --- |
| `DEV_PID` | `0` | Default product PID; `0` means not built in and must be delivered at runtime |
| `APPID` | `""` | Default app ID; empty in the open-source version |
| `ACCESSKEY_ID` / `ACCESSKEY_SECRET` | `""` | Default AccessKey; empty in the open-source version |
| `VENDORID` | `""` | Default vendor ID; empty in the open-source version |
| `PLAYER_DEFAULT_VOLUME` | `80` | Default playback volume |
| `CHAT_TIMEOUT` | `(15*1000)` (ms; `2*60*1000` when `CONFIG_VENDOR_XIANGSHAN`) | Dialogue timeout |
| `BOARD_INPUT_DEFAULT_GAIN` | `34.0` | Default input gain (dB) |
| `PERSISTENET_DIALOGURE_SEC` | `15` | Continuous dialogue timeout (s) |

> The open-source version **does not embed any product credentials**: `DEV_PID`/`APPID`/`ACCESSKEY_ID`/`ACCESSKEY_SECRET`/`VENDORID` are all empty, and when `set_default_product_info()` detects that they are empty it only prints a hint and waits for delivery. Credentials must be written into NVS through the UART command `0x0201` (see [§11](#11-uart_protocol--uart-protocol-and-mcu-interaction)) or the console `setpid` (see [§1.4](#14-console-commands)).

### 1.2 API list

Apart from `app_main()`, `audio_chat_exit()`, `print_mem()` and `set_default_product_info()`, all the following functions are `static` inside `main.c` and **export no external symbols**; they are listed here so that the registration and call relationships of the event callbacks are clear.

| Function | Description | Return value |
| --- | --- | --- |
| `void app_main(void)` | Application entry; performs all initialization and enters the event loop | none |
| `void audio_chat_exit(int voice_notify)` | Triggers dialogue exit handling (`voice_notify` is the prompt tone index; `-1` means do not play) | none |
| `void print_mem(char *msg)` | Prints current heap memory usage | none |
| `void set_default_product_info(void)` | Writes the built-in default product info; empty implementation in the open-source version (log only) | none |
| `static void read_init_info(void)` | Reads full-duplex/continuous dialogue/volume/gain/log level/run mode and other configuration from NVS | none |
| `static void wake_up_process(int state, void *arg)` | `JOYINSIDE_WAKEUP_EVENT` callback; runs the wake-up flow | none |
| `static void global_timer(joyinside_timer_t *timer, void *param)` | Global periodic timer callback (3 s period) | none |
| `static void sys_monitor_task(void *param)` | System monitor task (128K stack, located in PSRAM) | none |
| `static void chat_timeout(joyinside_timer_t *timer, void *param)` | Dialogue timeout timer callback | none |

### 1.3 Usage example

```c
#include "esp_log.h"

/* The application entry is called automatically by ESP-IDF; do not call it manually */
void app_main(void)
{
    /* 1.  _global allocation + memset                          global state */
    /* 2.  cJSON_InitHooks()                                    cJSON on PSRAM */
    /* 3.  joyinside_kv_init()                                  NVS */
    /* 4.  flash_mount_init()                                   SPIFFS (/v, /mcu) */
    /* 5.  joyinside_event_init(0)                              event bus */
    /* 6.  uart_init() / uart_handler()                         UART */
    /* 7.  joyinside_timer_init()                               software timers */
    /* 8.  board_init()                                         board */
    /* 9.  read_init_info()                                     read configuration */
    /* 10. board_enable_input()/board_enable_output(false)      input/output gating */
    /* 11. audio_init() / wifi_manager_init() / device_timer_init() */
    /* 12. cron_alarm_init() / joyinside_book_init() / set_default_vol() */
    /* 13. global_timer creation, event registration, console_repl_start() */
    /* 14. sys_monitor_task creation (128K stack, PSRAM) */
    /* 15. while (1) joyinside_event_run();                     event loop (never returns) */
}

/* Button wake-up: post a wake-up event to the event bus, handled by
 * wake_up_process(int state, void *arg) registered in main.c */
void on_button_wakeup(void)
{
    joyinside_set_event(JOYINSIDE_WAKEUP_EVENT);
}
```

### 1.4 Console commands

After startup, the following commands are available through the USB Serial JTAG console (prompt `joyinside>`, command line limit 512 bytes, task stack 8192) (verbatim from `console_register_commands()`):

| Command | Description |
| --- | --- |
| `version` | Prints the firmware version |
| `ps` | Prints heap memory usage and the task list (`print_mem()` + `print_tasks_info()`) |
| `log_level <level>` | Sets the log level: `verbose:0 debug:1 info:2 warning:3 error:4`, and writes NVS `log_l` |
| `ls <path>` / `pwd` | File system browsing |
| `download <url> <file_path> <file_size> [md5]` | Download with length/MD5 verification |
| `wget <url> [file_path]` | Simple download |
| `rm <file_path> [...]` | Deletes files |
| `wifi connect <ssid> [password]` / `wifi disconnect` / `wifi status` | WiFi control |
| `reboot` / `reset` | Reboot / factory reset (clear configuration, then reboot) |
| `vol [0-100]` | Sets/queries the output volume |
| `wake_up` | Simulates the wake word |
| `tts <text>` | Plays TTS text |
| `pid` | Prints the current PID/APPID/AccessKey/VENDORID, feature_version, model_id |
| `setpid <pid> <appid> <accesskey_id> <accesskey_secret> <vendorid> [feature_version] [model_id]` | Writes product credentials; rolls back automatically if any write fails, and posts `JOYINSIDE_EVENT_INFO_CHECK` on success |

### 1.5 Notes

- After initialization, `app_main()` enters the `while (1) { joyinside_event_run(); }` event loop and **never returns**.
- The initialization order is fixed: KV → SPIFFS → event bus → UART → timers → board → `read_init_info()` → audio/WiFi; see [Appendix A](#appendix-a-initialization-order) for details.
- Audio/WiFi/timers/alarms/audiobooks are initialized and the console is started only when `run_mode == 0`; when `run_mode != 0`, only `audio_init(1)` is performed and the system status is set to `JOYINSIDE_SYSTEM_STATUES_NOT_WORK`.
- `sys_monitor_task` has a 128K stack allocated in PSRAM; stack statistics logic must take stack depth into account.
- Console commands are available only in debug firmware; production firmware should evaluate whether to trim them (especially `setpid`, which writes the AccessKey in plain text).
- The output of `setpid` and `pid` prints `accesskey_sec` in plain text; serial logs must be masked on the production line.
- Modifying the default macros (PID/APPID/VENDORID) should only be done on a **private branch**; hard-coding real credentials in the open-source version is forbidden.

---

## 2. joyinside_global — Global state and configuration

### 2.1 Module overview

`joyinside_global` maintains the **global singleton state** `_global` of the whole application; it is the state center shared by all modules:

- **System state machine** `system_status_t`: describes the full flow from waiting for UART information to cloud connection completion.
- **Dialogue state**: full-duplex, continuous dialogue, in-dialogue flag, microphone capture flag.
- **Switch configuration**: audio/microphone/speaker enable, voice wake-up, proximity wake-up, TTS enable.
- **Persistence**: configuration that must be stored (full-duplex, continuous dialogue, TTS/audio/microphone/speaker enable, voice wake-up, proximity wake-up, DID, certificate token, volume) is written to KV by the corresponding setter through `set_info_by_key` and restored by `read_init_info()` after a reboot; dialogue state, system status and capture flags live only in memory (see [§2.5](#25-notes) for details).

System status enum:

| Enum value | Description |
| --- | --- |
| `JOYINSIDE_SYSTEM_STATUS_WAIT_UART_INFO` | Waiting for APPID/ACCESSKEY/PID from UART |
| `JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG` | Not provisioned |
| `JOYINSIDE_SYSTEM_STATUES_CONFIGED_NOT_WIFI` | Provisioned but not connected to WiFi |
| `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_AND_INIT` | WiFi connected, initializing |
| `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_NOT_CLOUD` | WiFi connected, cloud not connected |
| `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED` | WiFi and cloud connected |
| `JOYINSIDE_SYSTEM_STATUES_NOT_WORK` | `0xFE` not available |
| `JOYINSIDE_SYSYTEM_STATUES_UNKONW` | `0xFF` unknown |

### 2.2 Data structures

```c
typedef struct {
    char *did;                    // device ID (lazy-load strdup)
    system_status_t state;        // system status
    char *token;                  // certificate token
    int fisrt;                    // first-time flag
    bool full_duplex;             // full-duplex mode
    int persistent_dialogue;      // continuous dialogue timeout (seconds)
    bool voice_wakeup;            // voice wake-up enable
    bool nearby_wakeup;           // proximity wake-up enable
    bool speaker_enable;          // speaker enable
    bool mic_enable;              // microphone enable
    int chat_timeout_sec;         // dialogue timeout (deprecated)
    bool audio_enable;            // master audio switch
    bool audio_tts_enable;        // TTS enable
    bool chat;                    // in-dialogue flag
    bool mic_capture;             // microphone capture flag
    joyinside_timer_t *chat_timer;// dialogue timeout timer
    int notify_voice_num;         // prompt tone index
    int run_mode;                 // run mode
} joyinside_global_t;

extern joyinside_global_t *_global;
```

### 2.3 API list

| Function | Description | Return value |
| --- | --- | --- |
| `bool chat_full_duplex_set(bool enable)` | Sets full-duplex mode (persisted) | the value after setting |
| `bool chat_full_duplex_get()` | Gets full-duplex mode | current value |
| `bool chat_persistent_dialogue_set(int sec)` | Sets the continuous dialogue timeout (persisted) | success flag |
| `int chat_persistent_dialogue_get()` | Gets the continuous dialogue timeout | seconds |
| `bool chat_status_get()` | Gets whether a dialogue is in progress | `true` when in dialogue |
| `void chat_status_set(bool chat)` | Sets the dialogue state and reports it to the property model | none |
| `bool chat_capture_set(bool)` | Sets the microphone capture flag | the value after setting |
| `bool chat_capture_get()` | Gets the microphone capture flag | current value |
| `char *did_get()` | Gets the device ID (lazy load) | DID string |
| `int did_set(char *did)` | Sets the device ID (persisted) | `0` on success |
| `char *cert_token_get()` | Gets the certificate token | token string |
| `int cert_token_set(char *token)` | Sets the certificate token | `0` on success |
| `void cert_token_release()` | Frees the token memory | none |
| `int system_status_get()` | Gets the system status | `system_status_t` |
| `void system_status_set(int status)` | Sets the system status and reports it to the property model | none |
| `bool audio_enable_get()` | Gets the master audio switch | current value |
| `void audio_enable_set(bool)` | Sets the master audio switch (controls board enable) | none |
| `bool mic_enable_get()` | Gets microphone enable | current value |
| `void mic_enable_set(bool enable)` | Sets microphone enable (controls board input) | none |
| `bool speaker_enable_get()` | Gets speaker enable | current value |
| `void speaker_enable_set(bool enable)` | Sets speaker enable (controls board output) | none |
| `void audio_tts_enable_set(bool enable)` | Sets TTS enable (persisted) | none |
| `bool audio_tts_enable_get()` | Gets TTS enable | current value |
| `bool voice_wakeup_get()` | Gets voice wake-up enable | current value |
| `bool voice_wakeup_set(bool enable)` | Sets voice wake-up enable (persisted) | the value after setting |
| `bool voice_wakeup_nearby_get()` | Gets proximity wake-up enable | current value |
| `bool voice_wakeup_nearby_set(bool enable)` | Sets proximity wake-up enable (persisted) | the value after setting |
| `void joyinside_set_vol(int)` | Sets the volume (mapped to the board output volume) | none |
| `void reset_chat_wakeup_timer()` | Resets the dialogue wake-up timer (30s) | none |
| `void reset_chat_timer_by_persistent()` | Resets the dialogue timer according to the continuous dialogue setting | none |

### 2.4 Usage example

```c
#include "joyinside_global.h"

void app_config_demo(void)
{
    /* Query the current system status */
    if (system_status_get() == JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED) {
        joyinside_log_info("cloud connected, did=%s", did_get());
    }

    /* Enable full-duplex + continuous dialogue of 20s */
    chat_full_duplex_set(true);
    chat_persistent_dialogue_set(20);

    /* Turn on microphone and speaker */
    mic_enable_set(true);
    speaker_enable_set(true);

    /* Set volume */
    joyinside_set_vol(70);

    /* Reset the timeout timer after entering a dialogue */
    chat_status_set(true);
    reset_chat_timer_by_persistent();
}
```

### 2.5 Notes

- Setters that write KV: `chat_full_duplex_set()`, `chat_persistent_dialogue_set()`, `did_set()`, `cert_token_set()`, `audio_enable_set()`, `mic_enable_set()`, `speaker_enable_set()`, `audio_tts_enable_set()`, `voice_wakeup_set()`, `voice_wakeup_nearby_set()`, `joyinside_set_vol()`. They all go through `set_info_by_key`; frequent calls cause flash writes and should be avoided on high-frequency paths.
- **Setters that do not write KV**: `chat_status_set()` only updates memory and reports via `protocol_write_talk_status()`; `system_status_set()` only updates the state and reports via `protocol_write_model_status(NULL, 0, NULL)`; `chat_capture_set()` only changes the memory flag (and, under `CONFIG_TD_ENABLE_DEBUG_LOG`, records a latency anchor).
- `system_status_set()` triggers `protocol_write_model_status()` to report the property-model status.
- `chat_status_set()` triggers `protocol_write_talk_status()` to report the dialogue status.
- `audio_enable_set()`/`mic_enable_set()`/`speaker_enable_set()` trigger `board_enable()`/`board_enable_input()`/`board_enable_output()`.
- `joyinside_set_vol()` is mapped internally to `board_set_output_volume()`.
- `did_get()` uses lazy `strdup`; the returned memory is managed by the module and **must not be freed by the caller**.
- `chat_timeout_get/set` is deprecated by `#if 0`; do not use it. Even the `JOYINSIDE_KV_CHAT_TIMEOUT` key is commented out in `dev_info.h`.
- On the `false → true` edge, `chat_capture_set()` calls `lat_mark_capture_open()` internally (when `CONFIG_TD_ENABLE_DEBUG_LOG` is enabled), which is the only instrumentation entry of the W segment in [§19](#19-lat_probe--end-to-end-latency-probe).
- `audio_tts_enable_set()`/`audio_tts_enable_get()` in `joyinside_global.h` are **declared twice**; the signatures are identical, which is a historical leftover that does not affect compilation.

---

## 3. state — Event ID enumeration

### 3.1 Module overview

`state.h` defines all event numbers used by the event bus and is the basis for decoupled communication between modules. Events are sent with `joyinside_event_send()` and dispatched uniformly by the event loop in `main.c`.

### 3.2 Event ID quick reference

| Event ID | Description |
| --- | --- |
| `JOYINSIDE_EVENT_INFO_CHECK` (1) | Triggers the device info completeness check |
| `JOYINSIDE_EVENT_START_WIFI_CONNECT` | Starts connecting to WiFi |
| `JOYINSIDE_EVENT_WIFI_CONNECTING` | WiFi connecting |
| `JOYINSIDE_EVENT_WIFI_CONNECTED` | WiFi connected |
| `JOYINSIDE_EVENT_WIFI_NET_READY` | Network ready (IP obtained) |
| `JOYINSIDE_EVENT_WIFI_DISCONNECT` | WiFi disconnected |
| `JOYINSIDE_EVENT_WIFI_CONNECT_FAILED` | WiFi connection failed |
| `JOYINSIDE_EVENT_PROPARE_INIT` | Preparing to initialize |
| `JOYINSIDE_EVENT_STOP_WIFI` | Stops WiFi |
| `JOYINSIDE_EVENT_START_BLE` | Starts BLE provisioning |
| `JOYINSIDE_EVENT_STOP_BLE` | Stops BLE provisioning |
| `JOYINSIDE_EVENT_NTP_SYNC_SUCCESS` | NTP sync succeeded |
| `JOYINSIDE_EVENT_CONNECT_CLOUD` | Starts connecting to the cloud |
| `JOYINSIDE_EVENT_XIOT_CLOUD_CONNECTED` | XIoT cloud connected |
| `JOYINSIDE_EVENT_XIOT_CLOUD_DISCONNECT` | XIoT cloud disconnected |
| `JOYINSIDE_EVENT_AI_CLOUD_CONNECTED` | AI cloud connected |
| `JOYINSIDE_EVENT_AI_CLOUD_DISCONNECT` | AI cloud disconnected |
| `JOYINSIDE_EVENT_AI_CLOUD_CONNECT_ERR` | AI cloud connection error |
| `JOYINSIDE_EVENT_AI_CLOUD_CHAT_INTERRUPT` | Dialogue interruption |
| `JOYINSIDE_EVENT_AI_CLOUD_CHAT_ASR` | ASR result received |
| `JOYINSIDE_EVENT_AI_CLOUD_CHAT_EXIT` | AI cloud dialogue exit |
| `JOYINSIDE_EVENT_AI_CLOUD_BOOK_PLAY` | Audiobook playback |
| `JOYINSIDE_EVENT_AI_CLOUD_BOOK_STOP` | Audiobook stop |
| `JOYINSIDE_EVENT_CHAT_EXIT` | Dialogue exit |
| `JOYINSIDE_EVENT_CHAT_TIMEOUT` | Dialogue timeout |
| `JOYINSIDE_EVENT_MODULE_PROPITES_NOIFY` | Module property report |
| `JOYINSIDE_EVENT_REBOOT` | Reboot the device |
| `JOYINSIDE_EVENT_RESET` | Factory reset |

### 3.3 Usage example

```c
#include "state.h"
#include "joyinside_event.h"

void on_wifi_ready(void)
{
    /* Send the event; it is handled uniformly by the event loop in main.c */
    joyinside_event_send(JOYINSIDE_EVENT_WIFI_NET_READY, NULL, 0);
}
```

### 3.4 Notes

- Event IDs are numbered consecutively starting from `1`; **new events must be appended at the end** and never inserted in the middle, otherwise compatibility is broken.
- The `#if 0` blocks in this file contain early deprecated event definitions; do not use them.
- Event handlers should be kept as short as possible to avoid blocking the event loop.

---

## 4. ble — BLE provisioning service

### 4.1 Module overview

`ble.c` encapsulates the BLE provisioning flow: it generates the device name from the MAC, starts the NimBLE service, receives the provisioning information delivered by the App (server_url/cert_token/ssid/psk/timestamp) and saves it to KV, plays the "provisioning in progress" prompt tone, and then triggers the stop-BLE and info-check events.

This module **has no separate header** (`ble.h` does not exist); `main.c` uses file-local `extern` declarations:

```c
extern void ble_stop();
extern void ble_start(unsigned char mac[6], char *did, uint32_t pid, uint16_t model_id, joyinside_timer_t *timer);
```

### 4.2 API list

| Function | Description | Return value |
| --- | --- | --- |
| `void ble_start(unsigned char mac[6], char *did, uint32_t pid, uint16_t model_id, joyinside_timer_t *timer)` | Starts BLE provisioning: device name `JD.IoT.<12-lowercase-hex MAC>`, registers the `ble_config_cb` callback, and uses `timer` as the callback `usr_data` (provisioning timeout timer) | none |
| `void ble_stop()` | Stops the BLE service (internally `nimble_app_stop()`) | none |

> Note that `ble_start()` takes `pid` as `uint32_t` and `model_id` as `uint16_t` (not strings), and the second parameter is `char *did` rather than `const char *`; this is incompatible with the `const char *pid` form used in older documents.

### 4.3 Usage example

```c
/* This module has no public header; the caller must provide its own extern declarations */
extern void ble_start(unsigned char mac[6], char *did, uint32_t pid,
                      uint16_t model_id, joyinside_timer_t *timer);

void enter_config_mode(uint8_t *mac)
{
    /* The device name looks like JD.IoT.a1b2c3d4e5f6 */
    ble_start(mac, did_get(), 0, 0, config_timer);
}

/* Internal logic of the provisioning callback ble_config_cb() (triggered by the NimBLE component):
 * 1. When server_url is empty, fall back to PUBLIC_CONFIG_REQUEST_DEFAULT_URL and write config_url
 * 2. cert_token / ssid / psk / timestamp are written to the corresponding KV; any write failure posts REBOOT
 * 3. Play "file://v/d/config_connecting.wav"
 * 4. Post JOYINSIDE_EVENT_STOP_BLE and JOYINSIDE_EVENT_INFO_CHECK
 * 5. joyinside_timer_free() releases the provisioning timeout timer
 */
```

### 4.4 Notes

- The BLE device name format is `JD.IoT.<12-digit hex MAC>`; the App identifies the device by it.
- After successful provisioning you must call `ble_stop()` to release BLE resources and avoid coexistence conflicts with WiFi; `main.c` converges on `ble_stop()` both in `ble_config_timeout()` and in the `INFO_CHECK` handling path.
- After the provisioning information is written to KV, wait for `JOYINSIDE_EVENT_INFO_CHECK` to finish the validation before continuing.
- Credentials are not delivered over BLE: APPID/AccessKey/PID must be preset through UART `0x0201` or the console `setpid`.

---

## 5. ntp — NTP time synchronization

### 5.1 Module overview

`ntp.c` implements time synchronization based on SNTP. The only server currently in effect is `ntp4.aliyun.com` (the other candidates are inside `#if 0`), the timezone is `CST-8`, the sync interval is 1 hour (`esp_sntp_set_sync_interval(3600000)`), and `SNTP_SYNC_MODE_SMOOTH` is used for smooth correction. After a successful sync it sends the `JOYINSIDE_EVENT_NTP_SYNC_SUCCESS` event.

This module **has no separate header** (`ntp.h` does not exist); `main.c` calls it through `extern` declarations of `void ntp_init();` / `void ntp_restart(void);`.

### 5.2 API list

| Function | Description | Return value |
| --- | --- | --- |
| `void ntp_init(void)` | Initializes SNTP and starts periodic synchronization | none |
| `void ntp_restart(void)` | Restarts the synchronization flow (called after a WiFi reconnect) | none |

### 5.3 Usage example

```c
/* No public header; the caller provides its own declarations */
extern void ntp_init(void);
extern void ntp_restart(void);

void on_net_ready(void)
{
    ntp_init();   /* Start time synchronization once the network is ready */
}

void on_wifi_reconnect(void)
{
    ntp_restart(); /* Restart synchronization after a WiFi reconnect */
}
```

### 5.4 Notes

- It must be called after the network is ready (`JOYINSIDE_EVENT_WIFI_NET_READY`), otherwise synchronization fails.
- The timezone is fixed to `CST-8` (UTC+8); other timezones require source changes.
- The sync-success event is a prerequisite for alarms, scheduled tasks and other features that depend on absolute time.

---

## 6. dev_info — Device info KV storage

### 6.1 Module overview

`dev_info` defines all **KV key macros** and provides unified read/write interfaces plus a device info completeness check. All configuration items (WiFi, DID, cloud parameters, volume, gain, etc.) are persisted through this module.

### 6.2 KV key quick reference

The table below is taken verbatim from `main/dev_info/dev_info.h`. The `USE_XIOT_CLOUD` section (PID through `uid`) is controlled by that macro, and the `USE_XMODEM_OTA` section (`fw_ota`) is controlled by that macro; both are currently enabled by default in the header.

| Macro | key string | Description |
| --- | --- | --- |
| `JOYINSIDE_KV_SSID` | `ssid` | WiFi SSID |
| `JOYINSIDE_KV_PSK` | `psk` | WiFi password |
| `JOYINSIDE_KV_DEV_DID` | `did` | Device ID |
| `JOYINSIDE_KV_JOYINSIDE_BOTID` | `botid` | Robot ID |
| `JOYINSIDE_KV_JOYINSIDE_APPID` | `appid` | Application ID |
| `JOYINSIDE_KV_JOYINSIDE_VENDORID` | `vendorid` | Vendor ID |
| `JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID` | `accessKeyID` | AccessKey ID |
| `JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT` | `accessKeySecert` | AccessKey Secret |
| `JOYINSIDE_KV_TIMER_CONFIG` | `timer_blob` | Scheduled task configuration |
| `JOYINSIDE_KV_JOYINSIDE_AUDIO_TTS_ENABLE` | `tts_e` | TTS enable |
| `JOYINSIDE_KV_AUDIO_ENABLE` | `ae` | Master audio switch |
| `JOYINSIDE_KV_MIC_ENABLE` | `me` | Microphone enable |
| `JOYINSIDE_KV_SPEAKER_ENABLE` | `se` | Speaker enable |
| `JOYINSIDE_KV_CHAT_FULL_DUPLEX` | `fd` | Full-duplex mode |
| `jOYINSIDE_KV_CHAT_PERSISTENT_DIALOGUE` | `pd` | Continuous dialogue (the macro name really starts with a lowercase `j`) |
| `JOYINSIDE_KV_VOICE_WAKEUP` | `vw` | Voice wake-up |
| `JOYINSIDE_KV_NEAEBY_WAKEUP` | `nw` | Proximity wake-up (the macro is spelled `NEAEBY`) |
| `JOYINSIDE_KV_DEV_MIC_GAIN` | `mic_g` | Microphone gain |
| `JOYINSIDE_KV_DEV_MIC_RMS` | `mic_r` | Microphone RMS |
| `JOYINSIDE_KV_DEV_VOL` | `vol` | Volume |
| `JOYINSIDE_KV_DEV_VOLUME_MAPS` | `vol_m` | Volume mapping |
| `JOYINSIDE_KV_LOG_LEVEL` | `log_l` | Log level |
| `JOYINSIDE_KV_DEV_RUN_MODE` | `run_mode` | Run mode |
| `JOYINSIDE_KV_DEV_PID` | `pid` | Product PID (`USE_XIOT_CLOUD`) |
| `JOYINSIDE_KV_DEV_MODEL_ID` | `model_id` | Model ID (`USE_XIOT_CLOUD`) |
| `JOYINSIDE_KV_DEV_FEATURE_VERSION` | `feature_ver` | Feature version (`USE_XIOT_CLOUD`) |
| `JOYINSIDE_KV_SERVER_URL` | `serverurl` | Server address (`USE_XIOT_CLOUD`) |
| `JOYINSIDE_KV_DEVICETOKEN` | `devicetoken` | Device token (`USE_XIOT_CLOUD`) |
| `JOYINSIDE_KV_DEV_CERT` | `dev_cert` | Device certificate (`USE_XIOT_CLOUD`) |
| `JOYINSIDE_KV_DEV_PRIVATE_KEY` | `private_key` | Device private key (`USE_XIOT_CLOUD`) |
| `JOYINSIDE_KV_CONFIG_REQUEST_URL` | `config_url` | Configuration request address (`USE_XIOT_CLOUD`) |
| `JOYINSIDE_KV_ACCESS_POINT_URL` | `access_url` | Access point address (`USE_XIOT_CLOUD`) |
| `JOYINSDIE_KV_USER_ID` | `uid` | User ID (`USE_XIOT_CLOUD`) |
| `JOYINSIDE_KV_MCU_OTA_PARAMS` | `fw_ota` | MCU OTA parameters (`USE_XMODEM_OTA`) |
| `JOYINSDIE_KV_RMS_FUNC_TYPE` | `func_type` | RMS function type |
| `JOYINSDIE_KV_RMS_PARAM1`, `JOYINSDIE_KV_RMS_PARAM2`, `JOYINSDIE_KV_RMS_PARAM3` | `param1` / `param2` / `param3` | RMS parameters (currently read/written by no code) |

> `JOYINSIDE_KV_AI_CONFIG_STR` (`ai_config_str`) from older documents **no longer exists** in the current `dev_info.h`; do not reference it again. `JOYINSIDE_KV_CHAT_TIMEOUT` (`ct`) is also commented out.

### 6.3 API list

| Function | Description | Return value |
| --- | --- | --- |
| `int get_info_by_key(char *key, char *buf, int len)` | Reads configuration by key into a buffer | `JOYINSIDE_OK` (0) on success; `JOYINSIDE_ERR_INVALID_ARG` for invalid arguments; an NVS error code when the key does not exist |
| `int set_info_by_key(char *key, char *buf, int len)` | Writes configuration by key | `JOYINSIDE_OK` on success, otherwise an error code |
| `info_status_t devinfo_check()` | Checks device info completeness (empty parameter list in the header, not `(void)`) | `info_status_t` |

Completeness states returned by `devinfo_check()` (`info_status_t`):

| Enum value | Description |
| --- | --- |
| `JOYINSIDE_INFO_STATE_SUCCESS` | `0`, information complete |
| `JOYINSIDE_INFO_STATE_NOT_DID` | DID missing |
| `JOYINSIDE_INFO_STATE_NOT_WIFI` | WiFi information missing |
| `JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO` | JoyInside information missing |
| `JOYINSIDE_INFO_STATE_NOT_XIOT_PID` | XIoT PID missing (`USE_XIOT_CLOUD`) |
| `JOYINSIDE_INFO_STATE_NOT_XIOT_INFO` | XIoT information missing (`USE_XIOT_CLOUD`) |
| `JOYINSIDE_INFO_STATE_NOT_BOTID` | BOTID missing |
| `JOYINSIDE_INFO_STATE_UNKONW` | `0xFF` unknown |

### 6.4 Usage example

```c
#include "dev_info.h"

void save_and_check(void)
{
    char vol[8] = "70";
    set_info_by_key(JOYINSIDE_KV_DEV_VOL, vol, sizeof(vol));

    char buf[64] = {0};
    if (get_info_by_key(JOYINSIDE_KV_SSID, buf, sizeof(buf)) > 0) {
        joyinside_log_info("ssid=%s", buf);
    }

    info_status_t st = devinfo_check();
    if (st != JOYINSIDE_INFO_STATE_SUCCESS) {
        joyinside_log_warn("device info incomplete: %d", st);
    }
}
```

### 6.5 Notes

- KV storage is based on NVS (the `joyinside_kv_*` wrapper); writes have a lifetime limit, so avoid high-frequency writes.
- When `devinfo_check()` returns something other than `SUCCESS`, the provisioning flow should be entered.
- key strings are case-sensitive; the case of `accessKeyID`/`accessKeySecert` and the like must match exactly.
- **The test credentials of the `TEST` build have been cleared**: `TEST_DEVICE_TOKEN`, `TEST_BOTID`, `TEST_DEV_DID`, `TEST_XCP_DEV_CRT_PEM` and `TEST_XCP_PRIV_KEY_PEM` in `dev_info.c` are all `""`; only `TEST_SERVER_URL = "test-cert-xiot-device-accesspoint.example.com:2000"` and `DEVICE_TYPE` remain. If you need a test device, fill them in on a private branch or deliver them through NVS/UART; never commit real credentials.
- `main/joyinside/params.h` now **keeps a placeholder note only**: the previously hard-coded sample APPID/AccessKey/VENDORID have been removed; credentials can only be written via UART `0x0201`, the console `setpid`, or NVS.

---

## 7. hardware — Board abstraction

### 7.1 Module overview

`hardware/board.c` provides the board abstraction layer, managing audio input/output devices, volume mapping and enable control in a unified way. Optional components include buttons (`botton.c`, `CONFIG_VENDOR_DEMO`) and the NV3002B LCD (`lcd_nv3002b.c`, `CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE`).

### 7.2 API list

| Function | Description | Return value |
| --- | --- | --- |
| `board_t *get_board_instance()` | Gets the board instance (`board_t` is an opaque type) | instance pointer |
| `void *board_get_output_dev()` | Gets the output device handle | device pointer |
| `void *board_get_input_dev()` | Gets the input device handle | device pointer |
| `joyinside_err_t board_init()` | Initializes the board (codec, I2S, GPIO) | `JOYINSIDE_OK` on success |
| `void board_finish()` | Releases board resources | none |
| `int board_start()` | Starts the board data stream | `0` on success |
| `void board_set_output_volume(int volume)` | Sets the output volume (**no return value**) | none |
| `void board_get_output_volume(int *volume)` | Gets the output volume (**out parameter**, not a return value) | none |
| `void board_enable(bool enable)` | Enables/disables the board | none |
| `void board_enable_input(bool enable)` | Enables/disables the input channel | none |
| `void board_enable_output(bool enable)` | Enables/disables the output channel | none |
| `bool board_is_enable()` | Queries the board enable state | `true` when enabled |
| `bool board_input_is_enable()` | Queries the input enable state | `true` when enabled |
| `bool board_output_is_enable()` | Queries the output enable state | `true` when enabled |
| `int board_input_data(int16_t *data, int size)` | Writes input data (recording, **int16 samples**) | number of samples written |
| `int board_output_data(int16_t *data, int size)` | Writes output data (playback, **int16 samples**) | number of samples written |
| `void board_input_set_gain(float gain)` | Sets the input gain (dB, **no return value**) | none |
| `int board_input_get_gain()` | Gets the input gain (**returns int**, not float) | gain (the dB value truncated to an integer) |
| `int board_output_set_volume_map(volume_map_params_t *)` | Sets the volume mapping curve (parameter name omitted, not `params`) | `0` on success |

Volume mapping type `voleme_map_type_t`: `VOLUME_MAP_TYPE_DEFAULT` (`0`, default linear), `VOLUME_MAP_TYPE_LOGARITHMIC_FUNCTION` (`1`, logarithmic), `VOLUME_MAP_TYPE_CUSTOM` (`2`, custom, `custome_db_value[11]`). The logarithmic mode takes the `min`/`max`/`k` members of the `logarithmic` structure as parameters.

Optional hardware (the two headers are compiled only when the corresponding `CONFIG_*` is enabled):

| Function | Condition | Description |
| --- | --- | --- |
| `void botton_init(void)` | `CONFIG_VENDOR_DEMO` | Initializes the buttons (`hardware/botton.c`, no header) |
| `esp_err_t lcd_nv3002b_init(void)` | `CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE` | Initializes the NV3002B LCD |
| `bool lcd_nv3002b_is_ready(void)` | same as above | Whether the LCD is ready |
| `esp_lcd_panel_handle_t lcd_nv3002b_get_panel(void)` | same as above | Gets the LCD panel handle |
| `esp_err_t lcd_nv3002b_clear(uint16_t rgb565_color)` | same as above | Clears the screen with the given RGB565 color |
| `esp_err_t lcd_nv3002b_test_pattern(void)` | same as above | Shows a test pattern |
| `esp_err_t lcd_nv3002b_show_hello(void)` | same as above | Shows the boot screen |

> In the current `app_main()`, the whole block containing `botton_init()` and `lcd_nv3002b_init()` is shielded by `#if 0`, so buttons/LCD are not initialized even when `CONFIG_VENDOR_DEMO` is enabled.

### 7.3 Usage example

```c
#include "board.h"

void board_demo(void)
{
    board_init();
    board_start();

    /* Set the input gain to 34.0 dB (BOARD_INPUT_DEFAULT_GAIN) */
    board_input_set_gain(34.0f);

    /* Set the volume mapping to a logarithmic curve */
    volume_map_params_t params = {
        .type = VOLUME_MAP_TYPE_LOGARITHMIC_FUNCTION,
    };
    params.logarithmic.min = 0;
    params.logarithmic.max = 100;
    params.logarithmic.k     = 2;
    board_output_set_volume_map(&params);

    board_set_output_volume(80);
    board_enable_output(true);

    /* Reading the volume back requires the out parameter */
    int vol = 0;
    board_get_output_volume(&vol);
}
```

### 7.4 Notes

- `board_init()` must be called before `audio_init()`.
- The default input gain is `34.0` dB (`BOARD_INPUT_DEFAULT_GAIN`); higher values cause clipping. `read_init_info()` overwrites this default with NVS `mic_g`.
- The volume mapping type enum is spelled `voleme_map_type_t` (a historical misspelling); keep that in mind. The enum values carry the `VOLUME_MAP_TYPE_` prefix.
- The unit of `board_input_data()`/`board_output_data()` is **int16 samples**, not bytes; passing `uint8_t *` produces compiler warnings and wrong length semantics.
- `board_input_get_gain()` returns `int`, so fractional gains (such as 34.5 dB) are truncated; store the setting yourself if you need precision.

---

## 8. audio — Audio subsystem

### 8.1 Module overview

`audio/` currently contains only two files:

- `audio.c/h`: audio subsystem initialization, uplink capture/AFE, prompt tone and MP3/TTS playback control.
- `udp_sender.c/h`: uplink audio UDP mirroring (for debugging).

> `audio/audio_player/` (`pcm_mixer2`) and `audio/voice_player/` (`voice_player`/`vp_*`) from older documents **no longer exist in v1.7.19**. Mixing, gain and the elastic buffer are now provided by the components `audio_processor`, `esp_ae_eq` and `elastic_pcm_buffer`, which `audio.c` calls directly; `opus_encodec_decodec.c` is also not in `SRCS`. Do not write code against the old APIs.

### 8.2 API list (audio.h)

| Function | Description | Return value |
| --- | --- | --- |
| `int audio_init(int run_level)` | Initializes the audio subsystem (`run_level` is the run level: `0` normal, `1` minimal) | `0` on success |
| `void audio_finish()` | Releases audio resources (empty parameter list in the header, not `(void)`) | none |
| `bool app_audio_play_prompt_wav(const char *uri)` | Plays a prompt tone (supports `file://` paths) | `true` on success |
| `bool app_audio_play(uint8_t *bin, int len)` | Plays a chunk of binary audio (PCM/online audio frames) | `true` on success |
| `bool app_audio_play_mp3(const char *uri)` | Plays an MP3 file | `true` on success |
| `bool app_audio_stop_mp3()` | Stops MP3 playback | `true` on success |
| `audio_play_state_t app_audio_mp3_state()` | Queries the MP3 playback state (the enum is defined by the component `audio_processor`) | playback state enum |
| `void app_audio_pcm_out_reset()` | Resets the PCM output buffer | none |
| `void app_audio_play_reset()` | Resets the playback channel | none |
| `void app_audio_record_reset()` | Resets the recording channel | none |
| `bool app_audio_promppt_playing_get()` | Queries whether a prompt tone is playing (the function name spells `promppt` with three `p`s) | `true` while playing |
| `void app_audio_mp3_feed(uint8_t *data, int len)` | Feeds data to the MP3 decoder | none |

The following two functions are **defined in `audio.c` but not declared in any header**; `main.c` uses them via `extern`:

| Function | Description | Return value |
| --- | --- | --- |
| `bool app_audio_asr_prompt()` | Plays the ASR recognition prompt tone | `true` on success |
| `bool app_audio_exit_prompt(int num)` | Plays the exit prompt tone by index | `true` on success |

### 8.3 API list (udp_sender.h)

| Function | Description | Return value |
| --- | --- | --- |
| `int udp_sender_open(void)` | Opens a UDP send fd to the default target | valid fd (`>= 0`); `-1` on failure |
| `int udp_sender_open_to(const char *ip, uint16_t port)` | Opens a UDP send fd to the given target (the port is `uint16_t`, not `int`) | valid fd (`>= 0`); `-1` on failure |
| `int udp_sender_send(const void *data, int len)` | Sends audio data (the first parameter is `const void *`, not `uint8_t *`) | bytes actually sent; `-1` on failure |
| `void udp_sender_close()` | Closes and releases the fd | none |

> The default target has changed to **`127.0.0.1:5004`** (`UDP_SENDER_DEFAULT_IP`/`UDP_SENDER_DEFAULT_PORT`). If you still want to point at a LAN capture machine as in older documents, call `udp_sender_open_to("192.168.x.x", 5004)` explicitly.

### 8.4 API list (opus_encodec_decodec.h — currently not compiled)

`main/opus_encodec_decodec.c` is commented out in `main/CMakeLists.txt` (`#"opus_encodec_decodec.c"`), so the symbols below **never enter the firmware**; `audio.c` still does `#include "opus_encodec_decodec.h"`, which is why the header remains. They are listed for reference only; calling them directly fails at link time.

| Function | Description | Return value |
| --- | --- | --- |
| `QueueHandle_t opus_get_encodec_queue()` | Gets the encoding queue handle | queue handle |
| `int opus_init()` | Initializes the Opus codec | `0` on success |
| `void opus_deinit()` | Deinitializes | none |
| `int opus_encode_start()` | Starts the encoder | `0` on success |
| `int opus_encode_stop()` | Stops the encoder | `0` on success |
| `int opus_decode_start()` | Starts the decoder | `0` on success |
| `int opus_decode_stop()` | Stops the decoder | `0` on success |
| `int opus_encode_pcm(uint8_t *pcm, int len)` | Encodes one PCM frame | `0` on success |
| `int opus_encode_pcm_reset()` | Resets the encoding buffer | `0` on success |
| `void opus_encodec_queue_reset()` | Clears the encoding queue | none |
| `int opus_decodec_frame(uint8_t *data, int len)` | Decodes one Opus frame | `0` on success |
| `void opus_decodec_reset()` | Resets the decoder | none |
| `int opus_get_decode_count()` | Gets the number of decoded frames | frame count |

### 8.5 Usage example

```c
#include "audio.h"
#include "udp_sender.h"

/* Play a prompt tone */
void play_prompt_demo(void)
{
    audio_init(0);
    app_audio_play_prompt_wav("file://v/d/config_connecting.wav");
}

/* Mirror uplink audio to the local capture port */
void mirror_demo(void)
{
    int fd = udp_sender_open();          /* 127.0.0.1:5004 */
    if (fd < 0) {
        return;
    }
    udp_sender_send(pcm_buf, pcm_len);
    udp_sender_close();
}
```

### 8.6 Notes

- `audio_init()` must be called after `board_init()`.
- `app_audio_mp3_feed()` is used together with `mp3_stream_feed()` ([§16](#16-mp3_stream--mp3-streaming-parser)): `mp3_stream` splits frames first, then complete frames are fed to the decoder.
- The uplink capture path requires DMA-capable memory; an oversized PSRAM buffer or cross-cache-line access easily triggers `EXCCAUSE=0x07` (Cache error); use internal RAM when necessary.
- `udp_sender` is only for uplink audio mirroring during debugging; the default target is `127.0.0.1`, and production firmware should evaluate whether to enable it.
- When `CONFIG_TD_ENABLE_DEBUG_LOG` is enabled, this module calls `lat_probe` instrumentation (see [§19](#19-lat_probe--end-to-end-latency-probe)).

---

## 9. joyinside — JoyInside AI cloud connection

### 9.1 Module overview

`joyinside/` implements the WebSocket long connection, authentication and dialogue control for the JoyInside AI cloud, including:

- `joyinside.c`: cloud connection main logic, dialogue start/end/interrupt, ASR/TTS message handling.
- `joyinside_book.c`: audiobook playback/download control.
- `audio_message.c`: audio message structure and event frame encoding/decoding.
- `ws_params.c`: WebSocket authentication parameter assembly.
- `hmac_signature.c` / `joyinside_hmac.c`: HMAC-SHA256/MD5 signatures and hex utilities.
- `jwt.c`: JWT token generation.
- `base64.c`: Base64 encoding/decoding.
- `get_params.c`: BOTID and other parameter requests (no header).
- `params.h`: placeholder note only; product credentials have been removed.

### 9.2 API list (joyinside.h)

| Function | Description | Return value |
| --- | --- | --- |
| `char *joyinside_botid_get()` | Gets BOTID from KV | string (`NULL` if absent) |
| `char *joyinside_devtoken_get()` | Gets the device token from KV | string |
| `char *joyinside_uid_get()` | Gets the user ID from KV | string |
| `int joyinside_cloud_timer_reset()` | Resets the cloud connection keepalive timer | `0` on success |
| `int joyinside_cloud_init()` | Initializes the cloud client (singleton; repeated calls fail) | `JOYINSIDE_OK` on success |
| `void joyinside_cloud_deinit()` | Deinitializes and releases resources | none |
| `int joyinside_cloud_is_connected()` | Queries the connection state | `1` when connected |
| `int joyinside_cloud_connect()` | Establishes the WebSocket connection | `JOYINSIDE_OK` on success |
| `int joyinside_cloud_disconnect()` | Disconnects | `0` on success |
| `void joyinside_cloud_chat_interrupt()` | Interrupts the current dialogue (stop playback + report) | none |
| `void joyinside_cloud_chat_audio_finish()` | Notifies that the uplink audio of this round has ended | none |
| `int joyinside_cloud_chat_update()` | Refreshes the dialogue session state | `0` on success |
| `int joyinside_cloud_chat_reset()` | Resets the dialogue context | `0` on success |
| `int joyinside_cloud_text_to_speech(char *text)` | Text-to-speech playback | `JOYINSIDE_OK` on success |
| `int joyinside_cloud_text_input(char *text)` | Text dialogue input | `JOYINSIDE_OK` on success |

> The include guard of `joyinside.h` is written as `#ifndef JOYSINDIE_CLOUD_H` (spelled `JOYSINDIE`, and the matching `#define` is missing), so this header **has no effective include guard**; including it twice still compiles (declarations only), but it is a known defect.

`get_params.c` additionally contains `int request_botid(char *acccesskey_id, char *accesskey_secert, char *did, char *vendorid)` (parameter names spelled as shown), which is not declared in any header and is called by `main.c` via `extern`.

### 9.3 API list (joyinside_book.h)

| Function | Description | Return value |
| --- | --- | --- |
| `int joyinside_book_init()` | Initializes the audiobook module | `JOYINSIDE_OK` on success |
| `int joyinside_book_finish()` | Deinitializes the audiobook module | `JOYINSIDE_OK` on success |
| `int joyinside_book_ping()` | Audiobook keepalive (`BOOK_PING_TIMEOUT = 2000` ms) | `0` on success |
| `void set_chat_timer(bool)` | Starts/stops the dialogue timeout timer according to the argument | none |
| `int audio_book_stop()` | Stops audiobook audio playback | `0` on success |
| `void joyinside_book_play_start()` | Marks "playing" | none |
| `void joyinside_book_play_stop()` | Clears "playing" | none |
| `void joyinside_book_download_start()` | Marks "downloading" | none |
| `void joyinside_book_download_stop()` | Clears "downloading" | none |
| `bool joyinside_book_is_download()` | Whether a download is in progress | `true` if yes |
| `bool joyinside_book_is_playing()` | Whether playback is in progress | `true` if yes |
| `bool joyinside_book_is_process()` | Whether the audiobook flow is in progress | `true` if yes |
| `int audio_book_play(audio_message_t *msg, char *id, char *chapter_id, char *audio_url, int total_length, int progress)` | Plays the given book/chapter | `0` on success |
| `int audio_wakeup_book_continue()` | Continues playback after a wake-up | `0` on success |
| `int audio_wakeup_book_stop()` | Interrupts playback on wake-up | `0` on success |

> `joyinside_book_play(const char *book_id)` / `joyinside_book_stop(void)` from older documents **do not exist**; the corresponding features are `audio_book_play()` and `audio_book_stop()`.

### 9.4 API list (audio_message.h)

| Function | Description | Return value |
| --- | --- | --- |
| `audio_message_t * audio_message_create(const char *uid)` | Creates an audio message handle (`mid` is a UUID; buffers live in PSRAM) | handle; `NULL` on failure |
| `int audio_message_send(void *ctx, audio_message_t *msg, const uint8_t *audio_data, size_t data_len)` | Sends an uplink audio frame | `0` on success |
| `int audio_finish_event_send(void *ctx, audio_message_t *msg)` | Sends the "audio finished" event | `0` on success |
| `int audio_init_event_send(void *ctx, audio_message_t *msg)` | Sends the "audio started" event | `0` on success |
| `int audio_ping_send(void *ctx, audio_message_t *msg)` | Sends a heartbeat | `0` on success |
| `int audio_interrupt_send(void *ctx, audio_message_t *msg)` | Sends an interrupt event | `0` on success |
| `int audio_text_input_send(void *ctx, audio_message_t *msg, char *text)` | Sends text input | `0` on success |
| `int audio_text_to_speech(void *ctx, audio_message_t *msg, char *text)` | Sends a TTS request | `0` on success |
| `void audio_message_free(audio_message_t *msg)` | Frees the message handle | none |
| `void audio_message_reset(audio_message_t *msg)` | Resets the send buffer and sequence number | none |
| `int audio_message_book_play(audio_message_t *msg, char *bookid, char *chapterid)` | Sends an audiobook play request | `0` on success |
| `int audio_message_book_stop(audio_message_t *msg, char *bookid, char *chapterid, int progress, bool finish)` | Sends an audiobook stop request | `0` on success |
| `int audio_message_book_ping(audio_message_t *msg)` | Sends an audiobook heartbeat | `0` on success |

Structure `audio_message_t`: `char mid[UUID_STRING_LEN+1]`, `char *uid`, `char *send_buffer`, `int send_buffer_len`, `int index`.

### 9.5 API list (base64 / jwt / hmac / ws_params)

| Function | Description | Return value |
| --- | --- | --- |
| `size_t joyinside_base64_encode_len(size_t input_length)` | Computes the encoded length | length (including the trailing `\0`) |
| `int joyinside_base64_encode(unsigned char *dst, size_t dlen, const unsigned char *src, size_t slen)` | Base64 encoding | `0` on success, `-1` on failure |
| `size_t joyinside_base64_decode_len(size_t input_length)` | Computes the decoded length | length |
| `int joyinside_base64_decode(unsigned char *dst, size_t dlen, const unsigned char *src, size_t slen)` | Base64 decoding | actual decoded length; `-1` on failure |
| `int xiot_jwt_calculation(const char *did, const char *device_token, char *jwt_data)` | Generates the XIoT JWT (the output buffer is allocated by the caller) | `0` on success |
| `int joyinside_cloud_signature(char *accessKeyID, char *accessKeySecret, char *accessNonce, char *accessTimestamp, char *botId, char hexdigest[33])` | Computes the cloud authentication signature (33-byte hex output) | `0` on success |
| `joyinside_err_t hmac_sha256_sign(const unsigned char *key, size_t key_len, const unsigned char *data, size_t data_len, uint8_t *output)` | HMAC-SHA256 (32-byte output) | `JOYINSIDE_OK` on success |
| `joyinside_err_t hmac_md5_sign(const unsigned char *key, size_t key_len, const unsigned char *data, size_t data_len, uint8_t *output)` | HMAC-MD5 (16-byte output) | `JOYINSIDE_OK` on success |
| `char* bytes_to_hex(const uint8_t* bytes, int length)` | Converts bytes to a hex string | string (caller frees) |
| `int md5_sum(char *data, int len, char hash[33])` | MD5 digest as hex | `0` on success |
| `char* ws_generate_auth_params(const char *accessKeyID, const char *accessKeySecret, const char *botid, const char *version, char access_sign[33])` | Generates the WebSocket authentication parameter string | string (caller frees); `NULL` on failure |

> `base64_encode`/`base64_decode`/`jwt_generate`/`hmac_sha256` from older documents do not exist; the real symbols carry the `joyinside_` prefix.

### 9.6 Usage example

```c
#include "joyinside.h"
#include "joyinside_book.h"
#include "audio_message.h"
#include "ws_params.h"

void cloud_demo(void)
{
    /* The cloud connection is event driven; a successful connection triggers JOYINSIDE_EVENT_AI_CLOUD_CONNECTED */
    joyinside_set_event(JOYINSIDE_EVENT_CONNECT_CLOUD);

    /* Audiobook: initialize first, then play by book + chapter */
    joyinside_book_init();
    audio_book_play(msg, "book_12345", "chapter_1", audio_url, total_length, progress);
}

void auth_demo(void)
{
    char sign[33] = {0};
    char *params = ws_generate_auth_params("appid", "secret", "botid", "1.0", sign);
    if (params) {
        /* Append to the wss URI, then free when done */
        heap_caps_free(params);
    }
}
```

### 9.7 Notes

- The cloud connection requires a valid timestamp (NTP already synced), device certificate and AccessKey; if any of them is empty, the connection returns `JOYINSIDE_ERR_INVALID_ARG`.
- When `JOYINSIDE_EVENT_AI_CLOUD_CHAT_INTERRUPT` is received during a dialogue, local playback must be stopped immediately.
- `ws_connect.c` is commented out in `CMakeLists.txt`, and the file **no longer exists** in v1.7.19 (the connection is handled by the component `xcp_client`).
- `ws_generate_auth_params()` / `bytes_to_hex()` return heap memory; the caller is responsible for freeing it.
- For the full authentication flow and message timing see [Joyinside.md](Joyinside.md).

---

## 10. xiot_cloud — XIoT property-model cloud

### 10.1 Module overview

`xiot_cloud/` implements the XIoT property-model cloud connection and message handling, including the cloud connection main logic (`cloud.c`), public config/certificate fetching (`public_config.c`, no header), timestamp calculation (`timestamp_calc.c`), OTA event reporting (`ota_message.c`), resource download (`resource_download.c`), color/light-effect requests (`color_request.c`), the service/property model (`module_spec.c`) and the `siid`/`piid` enums (`object_model.h`).

### 10.2 API list (cloud.h)

| Function | Description | Return value |
| --- | --- | --- |
| `int joyinside_iot_cloud_init()` | Initializes the XIoT cloud client | `JOYINSIDE_OK` on success |
| `void joyinside_iot_cloud_deinit()` | Deinitializes and releases | none |
| `int joyinside_iot_cloud_start()` | Starts the cloud connection | `JOYINSIDE_OK` on success |
| `void joyinside_iot_cloud_disconnect()` | Disconnects from the cloud | none |
| `int joyinside_iot_cloud_is_connected()` | Queries the connection state | `1` when connected |
| `void *get_xcp_client_ctx()` | Gets the underlying `xcp_client` context | context pointer |
| `void first_req_notfy_all_check(int sec)` | Delayed check of the first full property report (`sec` seconds) | none |
| `void reset_req_notify_all_timeout(int32_t timeout_ms)` | Resets the full property report timeout | none |
| `void req_notify_all(int sec)` | Requests a full property report | none |
| `void req_notify_self_time_reset()` | Resets the local report timing | none |
| `void device_timer_write(const char *id, int siid, int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)` | Timer service property write callback | none |
| `void timer_prop_read(const char *id, int siid, int piid, xiot_prop_result_t *result)` | Timer service property read callback | none |
| `void device_timer_notify(void *ctx)` | Active report of timer properties | none |
| `void timer_prop_notify_set(int piid, xiot_prop_val_t *val)` | Sets the value to report for a given `piid` | none |

### 10.3 API list (module_spec.h)

Service property read/write/report callbacks, grouped by service (`siid` per `object_model.h`: `1` devinfo, `3` wifi, `5` ota, `6` timer, `129` speaker, `144` joyinside, `147` alarm, `148` mic):

| Function | Description |
| --- | --- |
| `void service_timer_notify()` | Timer service property report |
| `void service_timer_change(int prop_count, int piids[])` | Handles timer service property changes |
| `void service_timer_read(int piid, xiot_prop_result_t *result)` | Timer service property read |
| `void service_timer_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)` | Timer service property write |
| `void service_devinfo_notify()` | Device info service report |
| `void service_devinfo_read(int piid, xiot_prop_result_t *result)` | Device info service read |
| `void service_wifi_notify()` | WiFi service report |
| `void service_wifi_read(int piid, xiot_prop_result_t *result)` | WiFi service read |
| `void service_speaker_notify()` | Speaker service report |
| `void service_speaker_change(int prop_count, int piids[])` | Handles speaker property changes |
| `void service_speaker_read(int piid, xiot_prop_result_t *result)` | Speaker service read |
| `void service_speaker_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)` | Speaker service write |
| `void service_mic_change(int prop_count, int piids[])` | Handles microphone property changes |
| `void service_mic_read(int piid, xiot_prop_result_t *result)` | Microphone service read |
| `void service_mic_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)` | Microphone service write |
| `void service_joyinside_notify()` | JoyInside service report |
| `void service_joyinside_change(int prop_count, int piids[])` | Handles JoyInside property changes |
| `void service_joyinside_read(int piid, xiot_prop_result_t *result)` | JoyInside service read |
| `void service_joyinside_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)` | JoyInside service write |
| `void service_alarm_notify()` | Alarm service report |
| `void service_alarm_change(int prop_count, int piids[])` | Handles alarm property changes |
| `void service_alarm_read(int piid, xiot_prop_result_t *result)` | Alarm service read |
| `void service_alarm_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)` | Alarm service write |
| `void module_propites_notify()` | Entry point for the all-module property report |

### 10.4 API list (color_request / ota_message / resource_download / timestamp_calc / public_config)

| Function | Description | Return value |
| --- | --- | --- |
| `joyinside_err_t color_default_request(char *url, char *body, color_params_response_func response_func, void *user_ptr)` | Color/light-effect gateway request | `JOYINSIDE_OK` on success |
| `void cloud_ota_state_report(void *usr_dat, int ota_state, int result, int percent)` | Converts OTA state into an XIoT event report | none |
| `const char *ac_check_ota(xiot_props_t *p, char *md5)` | Parses OTA from cloud properties: verifies the firmware version and fills the MD5 out parameter | firmware URL (points inside `p`, do not free); `NULL` when the version is the same or fields are missing |
| `int spiffs_delete_if_exist(const char *file_name)` | Deletes an existing SPIFFS file | `0` on success |
| `int file_download(char *url, char *file_name, int file_size, char *md5, download_progress_cb_t cb, void *user_data)` | Download with length/MD5 verification | `0` on success |
| `int simple_file_download(char *url, char *file_path)` | Simple download | `0` on success |
| `int file_download_thread(char *url, char *file_path, int file_size, char *md5, download_progress_cb_t cb, void *user_data)` | Downloads in a separate thread | `0` on success |
| `int timestamp_calc(uint64_t receive, uint64_t transmit)` | Computes the time offset from the receive/transmit instants | `0` on success |
| `int timestamp_set(uint64_t timestamp)` | Sets the timestamp directly | `0` on success |
| `void time_sync_timer_create(void)` | Creates the time sync timer | none |
| `void time_sync_timer_delete(void)` | Deletes the time sync timer | none |
| `int request_public_config(char *url, char **devcert_url)` | Fetches the public config (`public_config.c`, no header; called by `main.c` via `extern`) | `JOYINSIDE_OK` on success |
| `int request_dev_cert(char *token, char *url)` | Fetches the device certificate (same as above) | `JOYINSIDE_OK` on success |

`download_progress_cb_t` prototype: `typedef void (*download_progress_cb_t)(int result, void *user_data);`
`color_params_response_func` prototype: `typedef int (*color_params_response_func)(unsigned char *response, int len, void *user_ptr);`

### 10.5 Usage example

```c
#include "cloud.h"
#include "resource_download.h"

/* public_config.c has no header; the caller provides its own declaration */
extern int request_public_config(char *url, char **devcert_url);

void xiot_demo(void)
{
    /* 1. Fetch the public config first once the network is ready (internally writes serverurl / dev_cert and other KV) */
    request_public_config(NULL, NULL);

    /* 2. Initialize and connect to the property-model cloud */
    joyinside_iot_cloud_init();
    joyinside_iot_cloud_start();

    /* 3. After a successful connection the full property report is event driven */
    req_notify_all(5);
}
```

### 10.6 Notes

- `request_public_config()` / `request_dev_cert()` / `request_botid()` are called by `prepare_init_task()` in `main.c` (not from `read_init_info()`); older documents describe this incorrectly.
- The XIoT cloud and the AI cloud are two independent connections, each with its own connect/disconnect events.
- They depend on the external components `xcp_client` and `cJSON`.
- **The color gateway key has been removed**: `COLOR_GATEWAY_SECRET_KEY` in `main/xiot_cloud/color_request.c` is an empty string, and `color_default_request()` detects the empty key before computing the signature and returns `JOYINSIDE_ERR_INVALID_ARG` after printing `Color gateway secret is not configured; skip signing.`. That is, without configuring a key yourself, light-effect/color requests **always fail**; this is expected behavior, not a network problem.
- The same file also has a struct initializer `.secert = SECRET_KEY` (`SECRET_KEY` is never defined to a non-empty value); it has the same origin as the item above and is a leftover of the open-source trimming.

---

## 11. uart_protocol — UART protocol and MCU interaction

### 11.1 Module overview

`uart_protocol/` implements the UART communication protocol with the MCU, including TX/RX handling (`uart_handler.c/h`), command words and protocol TX/RX (`protocol.c/h`), the property model protocol (`spec_protocol.c/h`), XMODEM passthrough upgrade (`xmodem_ota.c/h`) and factory test commands (`Factory/uart_factory.c/h`); data types and result codes are in `joyinside_format.h`, and the big-endian packing macros are in `joyinside_common.h`.

Frame format: `magic(2B) + version(2B) + action_id(2B) + len(2B) + payload + checksum(1B)`, with an overhead of `PROTOCOL_FRAME_OVERHEAD = 9`, a whole-frame limit of `PROTOCOL_MAX_SIZE = 1024` and a payload limit of `1024 - 9 = 1015`.

### 11.2 API list (uart_handler.h)

| Function | Description | Return value |
| --- | --- | --- |
| `void uart_init(void)` | Initializes the UART (**no return value**) | none |
| `void uart_handler(void)` | Starts the UART receive handling task (**no parameters**) | none |
| `bool uart_transceiver_send(uart_cmd_t *cmd)` | Sends a command and waits for the response via `rsp_cb` | `true` when sent successfully |
| `bool uart_protocol_raw_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len)` | Sends a raw frame (does not wait for a response) | `true` on success |
| `bool uart_protocol_raw_limit_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len, int wait_limit)` | Raw frame send with a send-wait limit | `true` on success |
| `bool uart_protocol_send(uint16_t action_id, uint16_t rsp_action_id, uint8_t *payload, uint16_t payload_len, uint32_t timeout_ms, uart_rsp_cb_t rsp_cb, void *user_data)` | Sends a command and waits for the specified response | `true` on success |
| `bool uart_protocol_xmodem_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len)` | Frame send in XMODEM mode | `true` on success |
| `int uart_enter_xmodem_mode(char *fireware_path, size_t fireware_size)` | Enters XMODEM upgrade mode (local firmware file) | `0` on success |
| `int uart_enter_xmodem_1k_mode(char *url, char *md5)` | Enters 1K-XMODEM network upgrade mode | `0` on success |
| `void uart_exit_xmodem_mode(void)` | Exits XMODEM mode | none |
| `void uart_exit_xmodem_net_mode(void)` | Exits network XMODEM mode | none |

Command structure `uart_cmd_t`: `action_id`, `rsp_action_id`, `payload[PROTOCOL_MAX_SIZE]`, `payload_len`, `timeout_ms`, `rsp_cb`, `user_data`; response callback `typedef void (*uart_rsp_cb_t)(uint8_t *payload, uint16_t payload_len, void *user_data);`

### 11.3 API list (protocol.h)

| Function | Description |
| --- | --- |
| `void protocol_async_process(uint16_t action_id, uint8_t *payload, uint16_t payload_len, void *user_data)` | Asynchronous inbound frame dispatch |
| `void protocol_request(uint16_t action_id, uint8_t *payload, uint16_t payload_len, void *user_data)` | Active request (including response handling) |
| `void protocol_write_time(uint8_t *data, uint16_t len, void *user_data)` | Downlink time synchronization (`0x0106`) |
| `void protocol_write_model_status(uint8_t *data, uint16_t len, void *user_data)` | Module status change report (`0x0107`) |
| `void protocol_read_ota_start(uint8_t *data, uint16_t len, void *user_data)` | Reads OTA start information (`0x0802`) |
| `void protocol_write_talk_status(uart_chat_status_t state)` | Reports the dialogue status (`0x0407`) |
| `void protocol_write_wakeup_status()` | Reports the wake-up status (`0x0413`) |
| `void protocol_write_tts_sentence(uint8_t *data, uint16_t len, void *user_data)` | Delivers TTS sentences (`0x0408`) |
| `void protocol_write_audio_enable_notify(bool mute)` | Audio enable notification (`0x040c`) |
| `void protocol_write_vol_change_notify()` | Volume change notification (`0x040D`) |

Dialogue status enum `uart_chat_status_t`: `UART_CHAT_OVER`, `UART_CHAT_START`, `UART_CHAT_INPUT`, `UART_CHAT_OUTPUT`.

> `int protocol_write_model_status(int status)` and `int protocol_write_talk_status(bool talking)` from older documents are **both wrong**: the former returns `void` and takes `(uint8_t*, uint16_t, void*)`, while the latter takes a `uart_chat_status_t` enum.

### 11.4 API list (spec_protocol.h)

| Function | Description |
| --- | --- |
| `void protocol_result_release(void *user_data)` | Releases property/action results |
| `void protocol_prop_change_rsp(uint8_t result)` | Property change response (`0x8301`) |
| `void protocol_prop_change(uint8_t *payload, uint16_t payload_len, void *user_data)` | Handles property changes (`0x0301`) |
| `void protocol_event_notify_rsp(uint8_t result)` | Event report response (`0x8302`) |
| `void protocol_event_notify(uint8_t *payload, uint16_t payload_len, void *user_data)` | Handles event reports (`0x0302`) |
| `void protocol_prop_notify_rsp(uint8_t result)` | Property notification response (`0x8303`) |
| `void protocol_prop_notify(uint8_t *payload, uint16_t payload_len, void *user_data)` | Handles property notifications (`0x0303`) |
| `void protocol_req_notify_all()` | Requests a full property report (`0x0307`) |
| `void protocol_req_notify_all_resp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)` | Full property report response callback |
| `void protocol_prop_read_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)` | Property read response callback (`0x8304`) |
| `void protocol_prop_read(const char *id, xiot_query_read_prop_params_t *read_prop_params)` | Initiates a property read (`0x0304`) |
| `void protocol_prop_write_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)` | Property write response callback (`0x8305`) |
| `void protocol_prop_write(const char *id, xiot_query_write_prop_params_t *write_prop_params)` | Initiates a property write (`0x0305`) |
| `void protocol_invoke_action_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)` | Action invocation response callback (`0x8306`) |
| `void protocol_invoke_action(const char *id, xiot_query_action_params_t *action_in)` | Initiates an action invocation (`0x0306`) |

### 11.5 API list (xmodem_ota.h)

| Function | Description | Return value |
| --- | --- | --- |
| `void *xmodem_get_handle_ctx(void)` | Gets the XMODEM context | context pointer |
| `void *xmodem_start(char *fireware_path, size_t fireware_size)` | Starts the XMODEM transfer | thread/context handle |
| `int xmodem_stop(void)` | Stops the XMODEM transfer | `0` on success |
| `int xmodem_ota_start_at_protocol(void *user_data)` | MCU upgrade entry triggered by the UART protocol | `0` on success |
| `int xiot_check_ota_message(xiot_props_t *p, xiot_ota_param_t *param)` | Parses cloud OTA properties into `xiot_ota_param_t` | `0` on success |
| `int xmodem_serial_net_start(const char *url, char *md5, void *usr_data)` | Network upgrade (transfer while downloading) | `0` on success |
| `int xmodem_serial_net_stop(void)` | Stops the network upgrade | `0` on success |
| `void xmodem_fireware_download_cb(int result, void *user_data)` | Firmware download completion callback | none |

Upgrade parameter structure `xiot_ota_param_t`: `url[257]`, `version[33]`, `md5[33]`, `sha256[65]`, `type[17]`, `fireware_path[65]`, `crc32`, `fireware_size`.

### 11.6 API list (Factory/uart_factory.h)

| Function | Description |
| --- | --- |
| `void uart_factory_initialize(uint8_t *payload, uint16_t payload_len, void *user_data)` | Factory test start (`0x0F01`) |
| `void uart_factory_wifi_info(uint8_t *payload, uint16_t payload_len, void *user_data)` | Writes WiFi information (`0x0F02`) |
| `void uart_read_version(uint8_t *payload, uint16_t payload_len, void *user_data)` | Reads the version (`0x0F03`) |
| `void uart_read_wifi_status(uint8_t *payload, uint16_t payload_len, void *user_data)` | Reads the WiFi status (`0x0F04`) |
| `void uart_factory_rapid_test_cmd(uint8_t *payload, uint16_t payload_len, void *user_data)` | Rapid factory test (`0x0F05`) |

> `uart_factory_init(int)` / `uart_factory_send(int id, uint8_t *data, int len)` from older documents **do not exist**; `uart_factory` is a factory test command handler, not a "multi-UART instance manager".

### 11.7 Usage example

```c
#include "uart_handler.h"
#include "protocol.h"

void uart_demo(void)
{
    uart_init();
    uart_handler();

    /* Report the module status: note the three parameters (payload, len, user_data) and the void return */
    uint8_t payload[2] = {0};
    protocol_write_model_status(payload, sizeof(payload), NULL);

    /* Report the dialogue status: the parameter is an enum, not bool */
    protocol_write_talk_status(UART_CHAT_START);
}
```

### 11.8 Notes

- The UART protocol is used to interact with the MCU (light effects, buttons, OTA, etc.) and must match the MCU firmware protocol version; the command word table is in [uart-protocol.md](uart-protocol.md).
- `uart_init()` has no return value and `uart_handler()` takes no parameters (writing `uart_handler(void *arg)` as older documents do is wrong).
- A single frame is limited to 1024 bytes (including the 9-byte overhead); oversized data must be fragmented.
- MCU upgrades have two paths: local files go through `uart_enter_xmodem_mode()`, direct network transfer goes through `xmodem_serial_net_start()`; the parameters are stored in KV `fw_ota`, and the flow is described in [MCU_OTA.md](MCU_OTA.md).

---

## 12. prox_wakeup — Proximity wake-up

### 12.1 Module overview

`prox_wakeup/` implements **proximity wake-up** in multi-device scenarios: wake-up information is exchanged over UDP multicast, and the RMS energy decides which device answers the wake-up, so multiple devices do not respond at the same time. Currently only the UDP and MIC channels are actually compiled:

- `udp/prox_wakeup_udp.c/h`: multicast TX/RX, detection window and arbitration (multicast address `239.0.0.100:10086`, detection window `PROX_WAKEUP_DET_WINDOW_MS = 300`).
- `udp/prox_wakeup_udp_dev.c/h`: peer device list (IP / priority / RMS).
- `mic/prox_wakeup_mic.c/h`: multi-channel microphone RMS statistics.
- `rms_config/rms_config.c/h`: RMS threshold configuration (linear/parabolic fits).
- `ble/*`: BLE proximity wake-up implementation, **not listed in `SRCS` of `main/CMakeLists.txt` and currently not compiled**.

### 12.2 API list (prox_wakeup_udp.h / prox_wakeup_udp_dev.h)

| Function | Description | Return value |
| --- | --- | --- |
| `int prox_wakeup_udp_init(void)` | Initializes UDP proximity wake-up (creates the socket, joins the multicast group) | `0` on success |
| `int prox_wakeup_udp_deinit(void)` | Deinitializes | `0` on success |
| `void prox_wakeup_udp_set_local_rms(int dev_type, bool net_avai, float rms)` | Sets the local device type, network availability and RMS | none |
| `int prox_wakeup_udp_start_det_window(det_result_cb_t cb)` | Opens the detection window; `need_wakeup` is passed to the callback after arbitration inside the window | `0` on success |
| `prox_wakeup_udp_dev_t *prox_wakeup_udp_dev_add(const char *ip_addr, uint8_t priority, int32_t rms)` | Adds/updates a peer in the device list | device node pointer |
| `void prox_wakeup_udp_dev_foreach(void (*func)(prox_wakeup_udp_dev_t *dev, void *arg), void *arg)` | Iterates over the device list | none |
| `void prox_wakeup_udp_dev_del_all(void)` | Clears the device list | none |
| `int prox_wakeup_udp_dev_get_cnt(void)` | Number of devices | node count |
| `int prox_wakeup_udp_dev_init(void)` | Initializes the device list | `0` on success |
| `int prox_wakeup_udp_dev_deinit(void)` | Deinitializes the device list | `0` on success |

Callback and enums: `typedef void (*det_result_cb_t)(bool need_wakeup);`; device types `PROX_DEV_TYPE_S3_MODULE`/`PROX_DEV_TYPE_P2`/`PROX_DEV_TYPE_P5`/`PROX_DEV_TYPE_OTHERS`.

### 12.3 API list (prox_wakeup_mic.h / rms_config.h)

| Function | Description | Return value |
| --- | --- | --- |
| `int prox_wakeup_mic_init(void)` | Initializes microphone RMS statistics | `0` on success |
| `int prox_wakeup_mic_deinit(void)` | Deinitializes | `0` on success |
| `void prox_wakeup_mic_update_rms(const int16_t *comb_mic_pcm, int samples, uint8_t chn_cnt)` | Updates the multi-channel RMS on every frame | none |
| `float prox_wakeup_mic_get_fixed_rms(void)` | Gets the combined fixed RMS | RMS value |
| `void prox_wakeup_mic_set_rms_params(const prox_wakeup_rms_params *params)` | Sets the RMS fit parameters | none |
| `bool rms_config_get_init_enable_state(void)` | Gets "whether proximity wake-up is on by default" (used by `read_init_info()`) | `true` when enabled |
| `void rms_config_printf_vendor(void)` | Prints the current RMS configuration | none |

RMS parameter structure `prox_wakeup_rms_params`: `uint8_t fcun_type` (`RMS_FUNC_TYPE_LINEAR = 1` linear / `RMS_FUNC_TYPE_PARABOLIC = 2` parabolic), `int32_t param1`, `param2`, `param3`; global instance `extern prox_wakeup_rms_params rms_params_used;`.

> `prox_wakeup_udp_send(uint8_t *, int)`, `prox_wakeup_mic_rms(void)`, `rms_config_init(void)`, `rms_config_get(int *)` and `rms_config_set(int)` from older documents **do not exist**: broadcasting is done automatically by an internal task per detection window, and to read the RMS use `prox_wakeup_mic_get_fixed_rms()`.

### 12.4 The uncompiled BLE channel (prox_wakeup/ble)

The following symbols exist only in headers and **never enter the firmware**; they are listed for reference only:

| Function | Description |
| --- | --- |
| `int prox_wakeup_ble_init(void)` | Initializes BLE proximity wake-up |
| `int prox_wakeup_ble_start(void)` | Starts scanning/advertising |
| `int prox_wakeup_ble_stop(void)` | Stops scanning/advertising |
| `void prox_wakeup_ble_set_local_volume(int vol_unit, int dev_type, bool net_avai, float volume)` | Sets the local volume for arbitration (`PROX_VOL_UNIT_TYPE_10/100`) |
| `int prox_wakeup_ble_start_det_window(det_result_cb_t cb)` | Opens the detection window (`PROX_WAKEUP_DET_WINDOW_MS = 1000`) |
| `prox_wakeup_ble_dev_t *prox_wakeup_ble_dev_add(const uint8_t *mac, uint8_t priority, float volume)` | Adds a peer device |
| `void prox_wakeup_ble_dev_foreach(void (*func)(prox_wakeup_ble_dev_t *dev, void *arg), void *arg)` | Iterates over peer devices |
| `void prox_wakeup_ble_dev_del_all(void)` | Clears peer devices |
| `int prox_wakeup_ble_dev_get_cnt(void)` | Number of peer devices |

> Both `prox_wakeup_ble.h` and `prox_wakeup_udp.h` in that directory define `det_result_cb_t` and `PROX_DEV_TYPE_*`/`PROX_WAKEUP_DET_WINDOW_MS` with the same names, so the two **cannot be included at the same time**; this is also one practical reason why it was not added to `SRCS`.

### 12.5 Usage example

```c
#include "prox_wakeup_udp.h"
#include "prox_wakeup_mic.h"

static void on_det_result(bool need_wakeup)
{
    if (need_wakeup) {
        /* Local RMS is the highest; this device answers the wake-up */
    }
}

void prox_wakeup_demo(float rms)
{
    prox_wakeup_udp_init();

    /* After the wake word fires: register the local RMS first, then open a 300 ms detection window and wait for arbitration */
    prox_wakeup_udp_set_local_rms(PROX_DEV_TYPE_S3_MODULE, true, rms);
    prox_wakeup_udp_start_det_window(on_det_result);
}
```

### 12.6 Notes

- Proximity wake-up requires multiple devices on the same LAN and a router that does not block multicast (`239.0.0.100:10086`); "AP isolation" on some APs makes arbitration always end with only the local device.
- The RMS fit parameters are decided at **compile time** by vendor macros (`CONFIG_VENDOR_HUIDA_TOILET` / `CONFIG_VENDOR_HUIPU_DESK_LAMP` / `CONFIG_VENDOR_MULINSEN_TRACK_SOCKET`; everything else uses the default `param1=100000`), and can be overridden at runtime with `prox_wakeup_mic_set_rms_params()`; the four KV keys `func_type`/`param1`/`param2`/`param3` in `dev_info.h` are currently **read/written by no code**, so do not expect changing NVS to adjust the threshold.
- The default switch of proximity wake-up is likewise decided by vendor macros (`true` for the three vendors above, `false` otherwise); at runtime the switch is controlled by `voice_wakeup_nearby_set()`.
- Detection window width: `300 ms` for the UDP channel and `1000 ms` for the BLE channel (not compiled); the two cannot be mixed.
- The detailed arbitration algorithm is in [prox-wakeup.md](prox-wakeup.md).

---

## 13. scheduler — Timed task scheduling

### 13.1 Module overview

`scheduler/` contains two layers:

- `device_timer.c/h`: a device timer **facing the cloud property model**, maintaining 24 timers (`piid` 10–33) + 1 countdown (`piid` 100), with `TIMER_PROP_MAX_NUM = 25`; the configuration is persisted to NVS `timer_blob`.
- `timer_scheduler.c/h`: a **generic one-shot task scheduler**, consisting of a doubly linked list sorted by due time plus a polling task (`timer_s`), with `MAX_TIMER_TASK_COUNT = 25` and a task name limit of 32 bytes.
- `utlist.h`: the linked-list macro subset of uthash (BSD-1-Clause).

> The current scheduler implements only `TIMER_TYPE_ONESHOT`; `TIMER_TYPE_PERIODIC`/`DELAY`/`WEEKLY`/`MONTHLY` remain as enums but `calculate_next_execution()` is not implemented, so a task created with them never fires on schedule.

### 13.2 API list (device_timer.h, verbatim)

| Function | Description | Return value |
| --- | --- | --- |
| `int device_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid)` | Sets/updates a device timer or countdown | `0` on success; `-1` on failure (task creation failure, etc.) |
| `timer_prop_t *device_get_timer(uint32_t piid)` | Gets the configuration slot of the given `piid` | slot pointer; `NULL` when `piid` is outside 10–33 and not equal to 100 |
| `esp_err_t device_timer_init(void)` | Initializes the device timer and restores it from NVS | `ESP_OK` on success; `ESP_ERR_NVS_NOT_FOUND` on first power-up when `timer_blob` is absent |
| `int set_timer_props(void)` | Writes `timer_props[]` back to NVS as a whole | `0` on success |
| `int get_timer_props(void)` | Reads `timer_props[]` back from NVS | `0` on success |
| `int timer_props_reset(void)` | Clears the NVS timer configuration and `memset`s the slots | `0` on success |

Configuration structure `timer_prop_t`: `uint32_t timestamp_sec`, `uint32_t countdown_sec`, `uint32_t timer_id`, `uint32_t piid`, `bool on_off`, `bool valid`, `bool is_countdown`.

### 13.3 API list (timer_scheduler.h, verbatim)

| Function | Description | Return value |
| --- | --- | --- |
| `void timer_scheduler_task(void *arg)` | Scheduler main loop task body (the task function of `timer_s`) | none |
| `timer_task_t *create_oneshot_task_delay(const char *name, uint32_t delay_seconds, timer_scheduler_callback timer_cb, void *user_data)` | Creates a one-shot task that fires after `delay_seconds` seconds | task pointer; `NULL` on failure (name too long/over the limit) |
| `timer_task_t *create_oneshot_task_timestamp(const char *name, uint32_t timestamp, timer_scheduler_callback timer_cb, void *user_data)` | Creates a one-shot task that fires at an absolute timestamp | task pointer; `NULL` on failure |
| `int delete_oneshot_task(uint32_t id)` | Deletes a one-shot task by task ID | `0` on success |
| `esp_err_t timer_manager_init(void)` | Initializes the scheduler and starts the `timer_s` task | `ESP_OK` on success |
| `esp_err_t timer_manager_init_evloop(void)` | Initializes in evloop mode (**implementation shielded by `#ifdef EVLOOP_REPORT`, cannot be linked**) | declared as `ESP_OK`, actually fails at link time |
| `esp_err_t timer_manager_stop_evloop(void)` | Stops evloop mode (same as above, cannot be linked) | same as above |

Callback and structures: `typedef void (*timer_scheduler_callback)(void *user_data);`
`timer_task_t`: `uint32_t id`, `char name[TIMER_MAX_TASK_NAME_LEN]`, `timer_scheduler_callback callback`, `void *user_data`, `bool enable`;
`timer_scheduler_t`: `uint8_t type` + `union { struct { uint32_t timestamp; } oneshot; } config;`;
`timer_task_node_t`: `task`, `scheduler`, `last_executed`, `next_execution`, `execution_count`, `prev`, `next`.
Task types `timer_type_t`: `TIMER_TYPE_PERIODIC`, `TIMER_TYPE_DELAY`, `TIMER_TYPE_WEEKLY`, `TIMER_TYPE_MONTHLY`, `TIMER_TYPE_ONESHOT`, `TIMER_TYPE_COUNT`.

> None of `device_timer_start(int id, int period_ms, void (*cb)(void *), void *arg)`, `device_timer_stop(int id)`, `timer_scheduler_init(void)` or `timer_scheduler_add(int delay_ms, ...)` from older documents **exists**; use the tables above instead.

### 13.4 Usage example

```c
#include "timer_scheduler.h"
#include "device_timer.h"

static void on_timer(void *user_data)
{
    joyinside_log_info("timer fired");
}

void timer_demo(void)
{
    /* 1. Initialize the scheduler (internally creates the timer_s task) */
    timer_manager_init();

    /* 2. Fire once after 5 seconds (there is no "periodic" semantics; recreate the task if you need one) */
    timer_task_t *task = create_oneshot_task_delay("demo", 5, on_timer, NULL);
    if (task) {
        delete_oneshot_task(task->id);   /* Delete by id when cancellation is needed */
    }

    /* 3. Device timers must go through device_set_timer(); piid 10~33 are timers and 100 is the countdown */
    device_timer_init();
    device_set_timer(10, 0, 60, true, true);   /* piid=10, 60-second countdown */
}
```

### 13.5 Notes

- Timer callbacks run in the context of the `timer_s` task and should not block for long; a one-shot task is removed as soon as the callback returns.
- Task names with length `>= 32` are rejected (returning `NULL`); device timers all use `"timer"`.
- The device timer configuration is persisted in NVS `timer_blob`; `timer_props_reset()` only clears NVS and the in-memory slots and **does not remove tasks already created in the scheduler**, so call `delete_oneshot_task()` for each after clearing.
- `timer_id` is not persisted: deleting by ID after a reboot is only reliable within the current run.
- `device_set_timer()` does not validate the `piid` range; an invalid `piid` causes an out-of-bounds array access, so business code must only pass the values 10–33 / 100 already validated by `service_timer_write()`.
- `timer_manager_init_evloop()` / `timer_manager_stop_evloop()` have declarations but no implementation; calling them reports undefined symbols at link time.

---

## 14. recorder — UDP recording debug

### 14.1 Module overview

`recorder/udp_recorder.c` provides a **dual-path UDP recording bypass**: the raw MIC and the AFE-processed data are sent to the PC over UDP at the same time, and the PC writes them as two WAV files for comparison. It is designed as a hot-switchable tap on the AFE chain — the PC toggles recording and discovers the device with a UDP heartbeat (port `3333`), while the recording data is streamed on port `3334`; when recording is off, `feed_*` only reads a flag and returns, so the cost for the real-time audio task is almost zero.

> **This file is not listed in `SRCS` of `main/CMakeLists.txt`, so the current firmware does not contain these symbols.** Calling them directly fails at link time; if needed, add `recorder/udp_recorder.c` to `SRCS` yourself and insert the tap into the capture path in `audio.c`.

### 14.2 API list (udp_recorder.h, verbatim)

| Function | Description | Return value |
| --- | --- | --- |
| `void udp_recorder_init(void)` | Called once in `app_main()`: starts the heartbeat listener + send task (internally waits for WiFi readiness) | none |
| `bool udp_recorder_is_recording(void)` | The tap entry checks this flag first; extremely light | `true` when the PC has requested recording and the peer is known |
| `void udp_recorder_feed_raw(const int16_t *buf, int samples_per_ch, int channels)` | Raw MIC tap (called by `feed_Task`), TDM-interleaved int16 | none |
| `void udp_recorder_feed_afe(const int16_t *buf, int bytes)` | AFE-processed tap (called by `w_detect_Task`), single-channel int16 | none |
| `void udp_recorder_mark_wakeup(void)` | Called when a wake-up occurs: marks the next AFE packet as a wake-up packet | none |

### 14.3 Usage example

```c
#include "udp_recorder.h"

/* Initialize once in app_main() */
void recorder_demo(void)
{
    udp_recorder_init();     /* Internally starts the heartbeat (3333)/data (3334) tasks */
}

/* tap the data as needed in the capture callback */
void on_mic_frame(const int16_t *tdm_buf, int samples_per_ch, int channels)
{
    if (udp_recorder_is_recording()) {
        udp_recorder_feed_raw(tdm_buf, samples_per_ch, channels);
    }
}
```

### 14.4 Notes

- This module is **for debugging only**; production firmware should disable it to avoid bandwidth and privacy issues.
- It is currently not compiled (see the note in 14.1); `udp_recorder_init(const char *ip, int port)` / `udp_recorder_send(uint8_t *, int)` / `udp_recorder_deinit(void)` from older documents do not exist.
- The recording switch is driven by the PC-side heartbeat; the device side does not provide an interface to "specify the target IP directly".
- The complete capture flow and the PC-side tools are described in [debug-tools.md](debug-tools.md).

---

## 15. cron_alarm — Scheduled alarms

### 15.1 Module overview

`cron_alarm.c/h` implements alarm job management on top of the `esp_cron` component, supporting CRUD, enable control, play mode/time mode selection and persistence.

- At most `ALARM_JOB_MAX = 24` alarms.
- **Persistence uses SPIFFS, not NVS**: each alarm is stored as `/v/a/alarm_<index>.job` (`ARALRM_JOB_FILE_DIR = "/v/a"`), whose content is the `schedule` string plus binary/fixed-length records of the `enable`/`used`/`play_mode`/`time_mode`/`alarm_text` and other fields.
- The system prompt tone is `/v/a/alarm.mp3` (`ALARM_SYSTEM_VOICE`) and must be flashed together with the `/v` partition.

### 15.2 API list (cron_alarm.h, verbatim)

| Function | Description | Return value |
| --- | --- | --- |
| `joyinside_err_t cron_alarm_init()` | Initializes the alarm module and loads the job files from SPIFFS | `JOYINSIDE_OK` on success |
| `joyinside_err_t cron_alarm_deinit()` | Deinitializes | `JOYINSIDE_OK` on success |
| `char *alarm_job_get_schedule(int job_index)` | Gets the cron expression of the given alarm | string; `NULL` when not initialized |
| `bool alarm_job_get_enable(int job_index)` | Gets the enable state | `true` when enabled |
| `char *alarm_job_get_text(int job_index)` | Gets the alarm text | string; `NULL` if absent |
| `bool alarm_job_get_used(int job_index)` | Gets whether the slot is occupied | `true` when used |
| `int alarm_job_get_mode(int job_index)` | Gets the time mode (`time_mode`) | mode value; `0` when not initialized |
| `int alarm_job_get_play_mode(int job_index)` | Gets the play mode | play mode value; `0` when not initialized |
| `void alarm_play_stop()` | Stops alarm playback | none |
| `joyinside_err_t cron_alarm_job_modify(int index, char *schedule, bool enable, bool used, uint8_t play_mode, uint8_t alarm_mode, int _alarm_text_len, char *_alarm_text)` | Adds/modifies an alarm and persists it | `JOYINSIDE_OK` on success |
| `joyinside_err_t cron_alarm_file_remove_all()` | Deletes all alarm job files | `JOYINSIDE_OK` on success |

> Note that both `schedule` and `_alarm_text` of `cron_alarm_job_modify()` are **`char *` (not `const char *`)**, `play_mode`/`alarm_mode` are `uint8_t` (older documents write `int`), and `cron_alarm_init/deinit/file_remove_all` return `joyinside_err_t` rather than `int`.

### 15.3 Usage example

```c
#include "cron_alarm.h"

void alarm_demo(void)
{
    cron_alarm_init();

    /* Daily 07:30 alarm: index=0, enabled + used, play_mode=0, time_mode=0 */
    char schedule[] = "30 7 * * *";
    char text[]     = "wake up";
    cron_alarm_job_modify(0, schedule, true, true, 0, 0,
                          strlen(text), text);

    /* Query the enable state */
    if (alarm_job_get_enable(0)) {
        joyinside_log_info("alarm 0 = %s", alarm_job_get_schedule(0));
    }

    /* Stop playback */
    alarm_play_stop();
}
```

### 15.4 Notes

- Alarms depend on the absolute time synchronized by NTP; they should not fire when time is not synchronized.
- The cron expression format is the standard 5-field form (minute hour day month weekday).
- Persistence is in **SPIFFS `/v/a/alarm_<index>.job`** (not NVS `timer_blob`); all alarms are lost when the `/v` partition is re-flashed or formatted, and `cron_alarm_file_remove_all()` deletes all job files.
- When `index` is out of range (`>= 24` or `< 0`), `cron_alarm_job_modify()` returns an error directly while the query interfaces return default values.
- Playback depends on `/v/a/alarm.mp3`; when it is missing only a silent prompt is possible.
- The property mapping with the cloud alarm service (`SRV_ALARM_ID = 147`, `piid 10~33`) is described in [cron-alarm.md](cron-alarm.md).

---

## 16. mp3_stream — MP3 streaming parser

### 16.1 Module overview

`mp3_stream.c/h` implements incremental MP3 stream parsing: frame sync, ID3 tag skipping, VBR header (Xing/VBRI) parsing, and frame information output through callbacks. The buffer size is `MP3_ACC_BUF_SIZE = 32 * 1024`.

### 16.2 Data structures

```c
#define MP3_ACC_BUF_SIZE  (32 * 1024)  /* accumulated buffer size, adjust as needed */

typedef struct {
    uint8_t buf[MP3_ACC_BUF_SIZE];  /* embedded buffer, not a pointer */
    size_t  len;                    /* current valid data length */
    bool    synced;                 /* whether frame sync has been established */
    bool    vbr_checked;            /* whether the VBR header has been checked */
    bool    id3_skipped;            /* whether the leading ID3 tag has been skipped */
} mp3_stream_t;

typedef struct {
    int  bitrate;        /* kbps */
    int  samplerate;     /* Hz (note the field name is samplerate, not sample_rate) */
    int  padding;        /* 0 or 1 */
    int  frame_length;   /* total frame length (bytes) */
    int  samples;        /* samples per frame */
    int  version_index;  /* 0=MPEG1, 1=MPEG2/2.5 */
    int  layer_index;    /* 0=LayerI, 1=LayerII, 2=LayerIII */
    int  channel_mode;   /* 0=Stereo,1=JointStereo,2=DualChannel,3=Mono */
    bool is_mpeg1;
} mp3_frame_info_t;

typedef enum {
    VBR_NONE = 0,
    VBR_XING,   /* Xing(VBR) or Info(CBR, same format as Xing) */
    VBR_VBRI,   /* Fraunhofer VBRI */
} mp3_vbr_type_t;

typedef struct {
    mp3_vbr_type_t type;
    uint32_t       total_frames; /* 0 = not provided */
    uint32_t       total_bytes;  /* 0 = not provided */
} mp3_vbr_info_t;

typedef void (*mp3_frame_cb)(const uint8_t *frame, int frame_len,
                             const mp3_frame_info_t *info, void *user);
typedef void (*mp3_vbr_cb)(const mp3_vbr_info_t *vbr, void *user);
```

### 16.3 API list (mp3_stream.h, verbatim)

| Function | Description | Return value |
| --- | --- | --- |
| `mp3_stream_t *mp3_stream_init()` | Initializes the parser (**allocates internally and returns a pointer**, no out parameter) | parser pointer; `NULL` on failure |
| `void mp3_stream_deinit(mp3_stream_t *st)` | Frees the parser | none |
| `void mp3_stream_reset(mp3_stream_t *st)` | Resets the parsing state and discards leftover data (for switching data sources dynamically; must be mutually exclusive with `feed`) | none |
| `void mp3_stream_feed(mp3_stream_t *st, const uint8_t *data, size_t size, mp3_frame_cb cb_frame, mp3_vbr_cb cb_vbr, void *user)` | Feeds data and splits frames synchronously (**returns `void`, no consumed byte count**) | none |

> `int mp3_stream_init(mp3_stream_t *s)`, `int mp3_stream_feed(...)` and the `int` "consumed byte count" from older documents **are all wrong**: initialization returns `mp3_stream_t *` and takes no arguments, and `feed` returns `void`.

### 16.4 Usage example

```c
#include "mp3_stream.h"

static void on_frame(const uint8_t *frame, int frame_len,
                     const mp3_frame_info_t *info, void *user)
{
    joyinside_log_info("frame: %d Hz, %d kbps, %d bytes",
                       info->samplerate, info->bitrate, frame_len);
    /* Send frame/frame_len to the decoder (e.g. app_audio_mp3_feed(frame, frame_len)) */
}

void mp3_demo(const uint8_t *data, size_t len)
{
    mp3_stream_t *s = mp3_stream_init();   /* returns a pointer */
    if (!s) {
        return;
    }

    mp3_stream_feed(s, data, len, on_frame, NULL, NULL);  /* no return value */

    mp3_stream_reset(s);   /* switch data source: network stream <-> local file */
    mp3_stream_deinit(s);
}
```

### 16.5 Notes

- The parser is **incremental**, so incomplete data can be concatenated across multiple `feed` calls.
- Callbacks run synchronously on the `feed` call stack; `feed` must not be called reentrantly from a callback, and `mp3_stream_reset()` must also be mutually exclusive with `feed`.
- The buffer is a fixed 32 KB embedded in `mp3_stream_t`, so the object itself is large (about 32 KB); **do not put it on a task stack** — use `malloc`/static allocation or just call `mp3_stream_init()`.
- Very large ID3 tags may be truncated (the `id3_skipped` flag can be used to detect this).

---

## 17. task_monitor — Task monitor

### 17.1 Module overview

`task_monitor.c/h` provides runtime task statistics: task stack watermark, CPU usage, core binding, and LWIP socket occupancy statistics, for debugging stack overflows and fd leaks.

### 17.2 Data structures

```c
typedef struct {
    char name[TASK_NAME_LEN];
    int core_id;              // running core (-1 means not pinned)
    UBaseType_t priority;     // priority
    size_t stack_total;       // total stack (bytes)
    size_t stack_used;        // used stack (bytes)
    size_t stack_watermark;   // remaining watermark (bytes)
    float cpu_usage;          // CPU usage (%)
} task_info_t;
```

### 17.3 API list (task_monitor.h, verbatim)

| Function | Description | Return value |
| --- | --- | --- |
| `esp_err_t get_tasks_info(task_info_t *info_array, size_t *num_tasks)` | Gets the task info array (`*num_tasks` is the capacity on input and the actual count on output) | `ESP_OK` on success; `ESP_ERR_NOT_SUPPORTED` when the feature is disabled; `ESP_ERR_INVALID_SIZE` when the array is too small; `ESP_FAIL` for other errors |
| `void print_tasks_info(void)` | Prints task details (similar to `top`) | none |
| `void print_socket_info(void)` | Prints LWIP socket occupancy and the fd list | none |

### 17.4 Usage example

```c
#include "task_monitor.h"

void monitor_demo(void)
{
    task_info_t infos[32];
    size_t num = 32;
    if (get_tasks_info(infos, &num) == ESP_OK) {
        for (size_t i = 0; i < num; i++) {
            joyinside_log_info("%s: stack_watermark=%u, cpu=%.1f%%",
                               infos[i].name,
                               (unsigned)infos[i].stack_watermark,
                               infos[i].cpu_usage);
        }
    }

    print_socket_info();  /* Watch whether the socket count grows monotonically */
}
```

### 17.5 Notes

- `stack_watermark` is the **remaining** watermark; the smaller the value, the more dangerous, so it deserves attention.
- `print_socket_info()` must be called several times in a row and compared to determine whether an fd leak exists.
- This feature depends on `CONFIG_FREERTOS_USE_TRACE_FACILITY` and `CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS`; when they are disabled it returns `ESP_ERR_NOT_SUPPORTED`.
- `sys_monitor_task` in `main.c` periodically calls `print_mem("monitor")`; the console `ps` command is equivalent to `print_mem()` + `print_tasks_info()`.
- The capture script and interpretation method are in [debug-tools.md](debug-tools.md).

---

## 18. ota — Module OTA

### 18.1 Module overview

`ota/` handles OTA for the **ESP32-S3 module firmware itself**: it downloads the full firmware package by URL and calls `esp_ota_write()` while downloading, uses the HTTP `Content-Length` of the first chunk as the total length to compute progress, supports resume after interruption (up to 3 retries with a 4-second interval) and optional MD5 verification, switches the partition with `esp_ota_set_boot_partition()` and reboots on success, and abandons the write and reboots into the old firmware on failure.

- It only handles the module's own upgrade; MCU passthrough upgrades are in `uart_protocol/xmodem_ota.c` (see [§11.5](#115-api-list-xmodem_otah)).
- The upgrade source (cloud action) is in `xiot_cloud/cloud.c`, and status reporting is in `xiot_cloud/ota_message.c`.
- It is mutually exclusive with MCU upgrades through `ota_active_type_t`, so the two channels never write flash at the same time.

> Implementation details, the download flow, A/B partitions and rollback semantics **are not repeated here**; see [OTA.md](OTA.md); for the MCU side see [MCU_OTA.md](MCU_OTA.md).

### 18.2 API list (ota.h, verbatim)

| Function | Description | Return value |
| --- | --- | --- |
| `void ota_start(const char *url, ota_cb_t cb, char *md5, void *usr_data)` | Starts module OTA: downloads `url`, with progress/result delivered through `cb`; pass a 32-digit hex string as `md5` to enable verification, or `NULL` to skip it | none (runs asynchronously; the thread handle is stored inside the module) |
| `ota_type_t ota_active_type_get(void)` | Gets the upgrade type currently being executed | `ota_type_t` |
| `void ota_active_type_set(ota_type_t type)` | Sets the current upgrade type (module/MCU exclusion flag) | none |
| `void *ota_thread_handle_get(void)` | Gets the OTA thread handle (`NULL` when not running) | thread handle |

Callback signature: `typedef void (*ota_cb_t)(void *usr_data, int ota_state, int result, int percent);`

### 18.3 Enumerations

OTA state `ota_state` (the `ota_state` parameter of `ota_cb_t`):

| Enum value | Value | Description |
| --- | --- | --- |
| `OTA_STATE_INIT` | `0` | Initialization |
| `OTA_STATE_IN_PROGRESS` | `1` | Downloading/writing (`percent` is valid) |
| `OTA_STATE_SUCCESS` | `2` | Success |
| `OTA_STATE_FAIL` | `3` | Failure (`result` gives the reason) |

Result codes `OTA_STATE_RESULT_*` (the `result` parameter of `ota_cb_t`; note that the values are not contiguous):

| Enum value | Value | Description |
| --- | --- | --- |
| `OTA_STATE_RESULT_SUCCESS` | `0` | Success |
| `OTA_STATE_RESULT_DOWNLOAD_FAILED` | `1` | Download failed |
| `OTA_STATE_RESULT_VERFICATION_FAILED` | `2` | Verification failed |
| `OTA_STATE_RESULT_UPDATE_FAILED` | `3` | Upgrade failed |
| `OTA_STATE_RESULT_WRONG_DID` | `4` | DID mismatch |
| `OTA_STATE_RESULT_WRITE_FLASH_FAILED` | `5` | Flash write failed |
| `OTA_STATE_RESULT_VERSOIN_VERFICATION_FAILED` | `6` | Version verification failed (the enum is spelled `VERSOIN`) |
| `OTA_STATE_RESULT_DUPLICATE_KEY` | `16` | Duplicate task |
| `OTA_STATE_RESULT_RECORD_TIMEOUT` | `17` | Record timeout |
| `OTA_STATE_RESULT_INVAILD_PARAMS` | `241` | Invalid parameters (the enum is spelled `INVAILD`) |

Upgrade type `ota_type_t`:

| Enum value | Value | Description |
| --- | --- | --- |
| `OTA_TYPE_NONE` | `0` | No upgrade |
| `OTA_TYPE_MODULE` | `1` | Module (ESP32-S3) own firmware |
| `OTA_TYPE_MCU` | `2` | MCU firmware (via XMODEM passthrough) |

### 18.4 Usage example

```c
#include "ota.h"

static void on_ota(void *usr_data, int ota_state, int result, int percent)
{
    switch (ota_state) {
    case OTA_STATE_IN_PROGRESS:
        joyinside_log_info("ota %d%%", percent);
        break;
    case OTA_STATE_SUCCESS:
        joyinside_log_info("ota success, rebooting");
        break;
    case OTA_STATE_FAIL:
        joyinside_log_err("ota fail: result=%d", result);
        break;
    default:
        break;
    }
}

void ota_demo(const char *url)
{
    /* Module self upgrade: mutually exclusive with MCU upgrade */
    ota_active_type_set(OTA_TYPE_MODULE);
    ota_start(url, on_ota, "0123456789abcdef0123456789abcdef", NULL);
}
```

### 18.5 Notes

- `ota_start()` is **asynchronous**: it creates the OTA thread and returns immediately, and results are delivered only through the callback; to wait for completion, poll whether `ota_thread_handle_get()` is `NULL`.
- Only one OTA task is allowed at a time; repeated calls are rejected by the existing thread.
- The device **reboots automatically** after success; do not run long operations in the `OTA_STATE_SUCCESS` callback.
- Verification is enabled only when `md5` is a 32-digit hex string; any other length is treated as "no verification".
- Do not cut power during the upgrade; if interrupted, re-initiation resumes from the already written offset.

---

## 19. lat_probe — End-to-end latency probe

### 19.1 Module overview

`lat_probe.c/h` is a **pure instrumentation module**: it uses only a single local clock (`esp_timer`) throughout, depends on no cloud field and performs no cross-machine clock comparison; it only records a few anchors within the same round, and the script computes W / X / Y / E2E by subtraction.

```text
 wake word detected   mic open         user stops speaking    IS_FINAL        first TTS binary
      │         │             │                │                  │
      ├─── W ───┤             ├─────── X ──────┼──────── Y ───────┤
      │         │             │                │                  │
  WAKEUP_START  │        AFE VAD_END     d_asr_func entry   WS BINARY callback
                │
        chat_capture_set(true)
```

- **W** = the mic-open gating delay after the wake-up (proximity wake-up arbitration window + frame alignment). It **is defined only for the "wake word cold-start round"**: in continuous dialogue rounds the round is opened by VAD and the microphone is already open, so there is no `false→true` edge and W is `n/a`.
- **X** = cloud silence detection + ASR final result. Its start point is about `vad_min_noise_ms` later than the moment the user actually stops speaking (currently about 300 ms); this is inherent to AFE VAD, so that configuration value must be declared together with the number, otherwise the data is not comparable.
- **Y** = LLM first token + TTS first synthesized packet + downlink.
- **E2E** = X + Y (computed on the script side by adding the X and Y of the same round; the module itself does not compute it).
- Latency caused by business-level blocking (synchronous UART writes, `printf`, busy-waiting on `rb_write`) is **always kept** inside X / Y — it is part of the user's real waiting time and is not removed.
- The whole module is controlled by `CONFIG_TD_ENABLE_DEBUG_LOG`; when disabled, `lat_probe.c` is an empty translation unit and the header degrades every interface to an empty macro.

### 19.2 API list (lat_probe.h, verbatim)

| Function | Description | Return value |
| --- | --- | --- |
| `uint32_t lat_now_ms(void)` | Gets the current monotonic instant (ms, from `esp_timer_get_time()`) | millisecond instant |
| `void lat_turn_begin(void)` | Starts a new measurement round: round number `+1` and clears all anchors of this round | none |
| `uint32_t lat_get_turn_id(void)` | Gets the current round number (used to attribute side-channel marks such as `SEND_SLOW` to a round); `0` means no round has started | round number |
| `void lat_mark_wakeup(void)` | W start: AFE detects the wake word (must be called after `lat_turn_begin()`) | none |
| `void lat_mark_capture_open(void)` | W end: the uplink capture gate `false→true` edge, called internally by `chat_capture_set()` | none |
| `void lat_mark_vad_end(void)` | X start: AFE decides the user stopped speaking (the later trigger overrides the earlier one within a round) | none |
| `void lat_mark_asr_final(uint32_t t_final_ms)` | X end / Y start: the first ASR `IS_FINAL` of this round is received; `t_final_ms` is the local instant the caller captured where JSON parsing completed | none |
| `void lat_mark_tts_bin(void)` | Y end: the first TTS binary frame of this round arrives | none |

Macro equivalents when `CONFIG_TD_ENABLE_DEBUG_LOG` is disabled (verbatim from the header):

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

### 19.3 Instrumentation call sites (already wired in the firmware)

| Anchor | Call site |
| --- | --- |
| `lat_turn_begin()` + `lat_mark_wakeup()` | Wake word detection branch in `audio.c` |
| `lat_mark_vad_end()` | AFE `VAD_END` event in `audio.c` |
| `lat_mark_capture_open()` | Inside `chat_capture_set()` in `joyinside_global.c` (covers all paths: proximity wake-up arbitration/direct mic-open/wake-up main path/continuous dialogue re-open) |
| `lat_now_ms()` + `lat_mark_asr_final()` | Where ASR result JSON parsing completes in `joyinside.c` |
| `lat_mark_tts_bin()` | WebSocket BINARY callback in `joyinside.c` |
| `lat_get_turn_id()` | Round attribution of the SEND_SLOW side-channel mark in `audio.c` |

Logs look like `[LAT] t<turn> wakeup=<ms>`, `[LAT] t<turn> W=<ms>ms`, `[LAT] t<turn> vad_end=<ms>`.

### 19.4 Usage example

```c
#include "lat_probe.h"
#include "sdkconfig.h"

void on_wake_word_detected(void)
{
    lat_turn_begin();     /* The round must be opened first, otherwise W has no start */
    lat_mark_wakeup();    /* W start */
}

void on_asr_json_parsed(void)
{
    uint32_t t_final_ms = lat_now_ms();   /* Capture the local instant so later blocking does not pollute it */
    lat_mark_asr_final(t_final_ms);       /* X end / Y start */
}

void on_first_tts_binary(void)
{
    lat_mark_tts_bin();                   /* Y end */
}
```

### 19.5 Notes

- A whole round must start with `lat_turn_begin()`, otherwise `lat_get_turn_id()` returns `0` and the script side downgrades the sample to "not attributable to a round".
- The argument of `lat_mark_asr_final()` must be **the local instant captured by the caller where parsing completed**; do not call `lat_now_ms()` again on the spot, otherwise the parsing time is counted into X.
- Anchor writers are spread across the AFE event thread and the WS callback thread while readers sit in the same function; all are single-word `uint32_t` + `volatile`, so no locking is needed; however, **do not combine differences across threads**.
- The module is disabled by default (`CONFIG_TD_ENABLE_DEBUG_LOG=n`); production firmware should keep it disabled so logs do not occupy UART bandwidth.
- The capture script, how to declare `vad_min_noise_ms`, and the interpretation method are in [debug-tools.md](debug-tools.md).

---

## Appendix A: Initialization order

The actual initialization order inside `app_main()` (item by item against the source; do not reorder):

```text
1.  Raise the main_task priority to 12
2.  _global allocation + memset (global state)
3.  cJSON_InitHooks()             cJSON on PSRAM
4.  joyinside_kv_init()           NVS
5.  flash_mount_init()            SPIFFS mount (/v, /mcu)
6.  joyinside_event_init(0)       event bus
7.  uart_init() / uart_handler()  UART
8.  joyinside_timer_init()        software timers
9.  board_init()                  board
10. read_init_info()              read full-duplex/continuous dialogue/volume/gain/log level/run mode
11. set_default_product_info()    writes built-in credentials when CONFIG_VENDOR_DEMO or USE_TEST_PID
12. board_enable_input()/board_enable_output(false)          input/output gating
13. run_mode == 0 branch:
      audio_init(0) / wifi_manager_init() / device_timer_init()
      cron_alarm_init() / joyinside_book_init() / set_default_vol()
      global_timer creation (3s), JOYINSIDE_WAKEUP_EVENT registration, chat_timer creation
      joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK) / console_repl_start()
    otherwise: audio_init(1) + system_status_set(JOYINSIDE_SYSTEM_STATUES_NOT_WORK)
14. Register the event handler table events[]
15. sys_monitor_task creation    system monitoring (128K stack, PSRAM)
16. while (1) joyinside_event_run()    enter the event loop (never returns)
```

> `prepare_init_task()` (`request_public_config` / `request_dev_cert` / `request_botid`) is driven by the `JOYINSIDE_EVENT_PROPARE_INIT` event and is not part of the synchronous flow of `app_main()`.

## Appendix B: Event ID quick reference

See [§3.2 Event ID quick reference](#32-event-id-quick-reference).

## Appendix C: KV key quick reference

See [§6.2 KV key quick reference](#62-kv-key-quick-reference).

---

## Related documents

- [Home](index.md) — documentation navigation and version notes
- [API Reference](api-reference.md) — cross-module API index
- [Volume and audio pipeline](audio-pipeline.md) — capture and playback chain of `audio` / `board`
- [UART protocol specification](uart-protocol.md) — frame format and command word table between the module and the MCU
- [Alarms and esp_cron](cron-alarm.md) — alarm job files and property-model mapping
- [Timers and scheduler](scheduler.md) — implementation details of `device_timer` / `timer_scheduler`
- [Proximity wake-up](prox-wakeup.md) — UDP multicast arbitration algorithm and parameters
- [JoyInside cloud connection](Joyinside.md) — authentication, WebSocket and timing
- [Module OTA](OTA.md) — download, A/B partitions, rollback semantics
- [MCU OTA](MCU_OTA.md) — XMODEM passthrough upgrade flow
- [Debug tools](debug-tools.md) — recording bypass, latency probe, task/socket monitoring
- [Components module API](components.md) — `xcp_client`, `audio_processor`, and more
- [Utility library (joyinside_timer / joyinside_kv)](util.md) — event bus and KV wrapper
- [Log component](log.md) — log levels and output
- [Build and release](build-and-release.md) — firmware versions and artifacts
- [Quick start](quick-start.md) — provisioning, flashing and serial debugging

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
