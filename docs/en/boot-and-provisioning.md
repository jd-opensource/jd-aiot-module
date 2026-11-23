# Boot and Provisioning Flow

> English | [简体中文](../boot-and-provisioning.md)

This document describes the complete flow of the device from power-on to cloud readiness, including the initialization order, state machine transitions, BLE provisioning sequence and common failure points. The content is compiled from [`main/main.c`](../../main/main.c), [`main/ble.c`](../../main/ble.c), [`components/nimble_app/`](../../components/nimble_app/), [`components/wifi_manager/`](../../components/wifi_manager/) and [`main/dev_info/dev_info.c`](../../main/dev_info/dev_info.c).

---

## 1. Power-on initialization order

The actual execution order in `app_main()` ([`main.c`](../../main/main.c)) is as follows, and the order must not be changed arbitrarily:

```text
 1.  Print Joyinside S3 model version: <FIRM_VERSION>; raise the main task priority to 12
 2.  malloc + memset to allocate _global; notify_voice_num = -1, fisrt = 0
 3.  (#if 0 disabled) botton_init() and NV3002B LCD initialization
 4.  cJSON hooks point to PSRAM
 5.  joyinside_kv_init()              NVS KV storage
 6.  flash_mount_init()               SPIFFS mounts: voice → /v, mcu → /mcu
 7.  joyinside_event_init(0)          event bus
 8.  uart_init() / uart_handler()     UART1 and the TX/RX task
 9.  joyinside_timer_init()           software timers
10.  board_init()                     board level: I2C, ES8311, ES7210, I2S
11.  read_init_info()                 read persisted configuration (full-duplex/continuous dialogue/enable switches/volume curve/microphone gain/run mode)
12.  call set_default_product_info() when CONFIG_VENDOR_DEMO or USE_TEST_PID
13.  Print Module run mode: <run_mode>
14.  board_enable_input(...) / board_enable_output(false)   output disabled by default
15.  run_mode == 0 branch:
       audio_init(0), wifi_manager_init(), device_timer_init(), cron_alarm_init(),
       joyinside_book_init(), set_default_vol()
16.  Create global_timer (3 seconds), register wake-up event JOYINSIDE_WAKEUP_EVENT → wake_up_process
       Create chat_timer (period 0, must be reset manually)
17.  joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK)     enqueue the event
18.  console_repl_start()                                 start the joyinside> console
19.  system_status_set(JOYINSIDE_SYSYTEM_STATUES_UNKONW)  set status to 0xFF
20.  run_mode != 0 branch: audio_init(1), set status to JOYINSIDE_SYSTEM_STATUES_NOT_WORK (0xFE), do not start business logic
21.  Iterate over events[] to register event handlers
22.  xTaskCreatePinnedToCoreWithCaps(sys_monitor_task, 128K, PSRAM)   system monitoring
23.  while (1) joyinside_event_run();                     event loop (never returns)
```

A few easily misread points:

- **`board_init()` comes before `read_init_info()`**: `read_init_info()` calls `board_input_set_gain()` / `board_output_set_volume_map()`, so board-level initialization must be complete first.
- **The LCD and button drivers are currently not compiled**: step 3 is entirely wrapped in `#if 0`, and although Kconfig has `CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE` (`y` in the `demo` configuration), the NV3002B is not actually initialized and there is no button driver.
- **`INFO_CHECK` is enqueued in step 17, but the event handler is registered only in step 21 and the event loop starts only in step 23**: the event is merely queued; actual handling happens after entering `joyinside_event_run()`.
- In `read_init_info()`, `full_duplex`, `persistent_dialogue`, the volume curve and the microphone gain all come from the KV; there are no vendor-level defaults in the code (`xiangshan` only changes `CHAT_TIMEOUT`).

### 1.1 Filesystem mount points

| Mount point | Partition | Parameters | Notes |
|-------------|-----------|------------|-------|
| `/v` | `voice` (3M SPIFFS) | `max_files = 5`, `format_if_mount_failed = false` | Voice prompt resources, paths like `/v/d/xxx.wav`. A mount failure does **not** trigger automatic formatting |
| `/mcu` | `mcu` (1M SPIFFS) | `max_files = 3`, `format_if_mount_failed = true` | MCU firmware cache, formatted automatically if mounting fails |

After a successful mount, two lines of `Partition <label> size: total: %d, used: %d, free: %d` are printed, which can be used to confirm whether the voice resources match the vendor.

The `model` partition (the wake word model `srmodels.bin`) is read by the ESP-SR component itself and is not mounted through VFS.

Under `CONFIG_VENDOR_MEILING`, `/v/d/voice_exit_0.wav` is additionally verified after mounting: if it does not exist, or its size is not equal to the length of the embedded array (`voice_exit_0_wav_len = 124052/32*32`), the file is rewritten from `voice_exit_0_16k.h`.

---

## 2. State machine

The device status is represented by `system_status_t` ([`main/joyinside_global.h`](../../main/joyinside_global.h)), a 1-byte enum:

| Value | Enum | Meaning |
|-------|------|---------|
| 0 | `JOYINSIDE_SYSTEM_STATUS_WAIT_UART_INFO` | Waiting for the MCU to deliver device information |
| 1 | `JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG` | BLE provisioning advertising in progress |
| 2 | `JOYINSIDE_SYSTEM_STATUES_CONFIGED_NOT_WIFI` | Configured, connecting to Wi-Fi |
| 3 | `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_AND_INIT` | Networked, preparing initialization |
| 4 | `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_NOT_CLOUD` | Connecting to the cloud |
| 5 | `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED` | Fully ready |
| `0xFE` | `JOYINSIDE_SYSTEM_STATUES_NOT_WORK` | Non-working mode (`run_mode != 0`) |
| `0xFF` | `JOYINSIDE_SYSYTEM_STATUES_UNKONW` | Unknown (provisioning timeout, factory reset, power-on initial) |

Synchronization with the MCU:

| Direction | Command | Payload |
|-----------|---------|---------|
| MCU → module | `0x0104` (`PROTOCOL_CMD_MODEL_STATUS_REQ`) | Empty; the module replies with `0x8104` carrying the current 1-byte status |
| Module → MCU | `0x0107` (`PROTOCOL_CMD_MODEL_STATUS_CHANGE`) | 1-byte status; sent proactively by `system_status_set()` when the status **changes** |

`system_status_set()` writes `_global->state`, prints `System status: %d` and sends `0x0107` only when the status value differs from the current one, so setting the same status repeatedly generates no UART traffic.

### 2.1 Information check decides the branch

`JOYINSIDE_EVENT_INFO_CHECK` is handled by `joyinside_info_check()`, which calls `devinfo_check()` to check the KV **in the following fixed order** (`main/dev_info/dev_info.c`):

| Order | KV checked | Returned when missing | Enum value | Follow-up action |
|-------|------------|-----------------------|------------|------------------|
| 1 | `appid` | `NOT_JOYINSIDE_INFO` | 3 | Set status to `WAIT_UART_INFO`, wait for UART delivery |
| 2 | `accessKeyID` | `NOT_JOYINSIDE_INFO` | 3 | Same as above |
| 3 | `accessKeySecert` | `NOT_JOYINSIDE_INFO` | 3 | Same as above |
| 4 | `vendorid` | `NOT_JOYINSIDE_INFO` | 3 | Same as above |
| 5 | `ssid` | `NOT_WIFI` | 2 | Trigger `START_BLE` to enter provisioning |
| 6 | `pid` | `NOT_XIOT_PID` | 4 | Set status to `WAIT_UART_INFO`, wait for UART delivery |
| 7 | `config_url` | `NOT_XIOT_INFO` | 5 | Trigger `START_BLE` to enter provisioning |
| — | All present | `SUCCESS` | 0 | Trigger `START_WIFI_CONNECT` |
| — | `did` abnormal | `NOT_DID` | 1 | `board_enable(false)` + `esp_restart()` |
| — | Other/default | `UNKONW` | 0xFF | Same as above, print `Error in info check(%d)...` then restart |

Notes:

- The order is not "pid before ssid": **`ssid` is checked before `pid`**, so when both are missing the device first goes to `NOT_WIFI` (provisioning) instead of getting stuck in `WAIT_UART_INFO`.
- The check and branch for `botid` are disabled by `#if 0` in the source: `botid` is now requested in `prepare_init_task()` after networking, and is no longer a precondition at boot.
- Both `NOT_JOYINSIDE_INFO` and `NOT_XIOT_PID` set the status to `WAIT_UART_INFO` and **wait silently**; they do not proactively request BLE provisioning.

---

## 3. Complete flow

### 3.1 Overview

```text
Power-on
 │
 ├─ INFO_CHECK ──► devinfo_check() (order: appid→accessKeyID→accessKeySecert→vendorid→ssid→pid→config_url)
 │                    │
 │      ┌─────────────┴──────────────┐
 │      │                            │
 │  info incomplete               info complete
 │      │                            │
 │      ▼                            ▼
 │  START_BLE                   START_WIFI_CONNECT
 │  ├─ set status NOT_CONFIG(1)       │
 │  ├─ play please_connect.wav        ▼
 │  ├─ periodic Wi-Fi scan (30s/10AP)  wifi_connect_start()
 │  └─ advertise JD.IoT.<MAC>         ├─ wifi_manager_init()
 │      │                             ├─ joyinside_cloud_init()
 │      │                             ├─ joyinside_iot_cloud_init()
 │      │                             ├─ prox_wakeup_udp_init()
 │      │                             ├─ wifi_manager_connect(ssid, psk)
 │      │                             └─ set status CONFIGED_NOT_WIFI(2)
 │      │  App delivers provisioning data    │
 │      └──► ssid/psk/server_url        WIFI event: GOT_IP
 │           cert_token/timestamp            │
 │              │                            ▼
 │              │                      WIFI_NET_READY → net_ready()
 │              │                      ├─ ntp_restart()
 │              │                      └─ wait while time < 1750219200
 │              │                            │
 │              │                     NTP_SYNC_SUCCESS (0x0107 syncs time to MCU)
 │              │                            │
 │              └──────────┬─────────────────┘
 │                         ▼
 │                  PROPARE_INIT → prepare_init_task() (4K stack task)
 │                  ├─ request_public_config()  only when access_url/did/dev_cert/private_key are incomplete
 │                  ├─ request_dev_cert()       requires cert_token
 │                  ├─ request_botid()          requires accesskey/vendorid
 │                  └─ on success play net_connect_success.wav (first provisioning only, fisrt=1)
 │                         │
 │                         ▼
 │                  CONNECT_CLOUD → connect_cloud()
 │                  ├─ set status CONFIGED_WIFIED_NOT_CLOUD(4)
 │                  ├─ joyinside_iot_cloud_start()   XIoT cloud
 │                  └─ joyinside_cloud_connect()     AI cloud
 │                         │
 │                         ▼
 │                  XIOT_CLOUD_CONNECTED → set status CONFIGED_WIFIED_CLOUDED(5)
 │                         │
 │                         ▼
 │                  ready: wake word → dialogue → TTS
```

Key details:

- `wifi_connect_start()` sets the status to 2 (`CONFIGED_NOT_WIFI`) only **after** calling `wifi_manager_connect()`; if already connected or connecting it returns early (`wifi_manager_is_connected() || wifi_manager_is_connecting()`) without changing the status. `wifi_connecting.wav` is played only when `_global->fisrt == 1` (provisioning just completed).
- `net_ready()` is registered on both the `WIFI_NET_READY` and `NTP_SYNC_SUCCESS` events: `WIFI_NET_READY` runs `ntp_restart()` + the minimum-time check; `NTP_SYNC_SUCCESS` first calls `protocol_write_time()` to sync the time to the MCU, then advances to `PROPARE_INIT`. Both branches check the status and return immediately when it is `>= CONFIGED_WIFIED_AND_INIT`, avoiding repeated initialization.
- `prepare_init_task()` is created with `xTaskCreatePinnedToCoreWithCaps` and a stack of **4KB** (the 8KB macro for `INIT_TASK_STACK` in the source is unused); heap allocation goes to PSRAM.
- The public configuration and certificate requests each retry `REQUESET_TRY_MAX = 5` times; on failure they jump to `AI_CLOUD_CONNECT_ERR` / `PROPARE_INIT` respectively. A failed `botid` request prints `Request botid error, do not request the botid, start to connect.` and jumps to `AI_CLOUD_CONNECT_ERR`, without continuing to `CONNECT_CLOUD`.
- Only `XIOT_CLOUD_CONNECTED` sets the status to 5 (`xiot_cloud_connected()` also calls `protocol_req_notify_all()` to pull all properties once); `AI_CLOUD_CONNECTED` only performs `joyinside_cloud_chat_update()`.

### 3.2 Event handler table

The core handlers registered in `events[]` ([`main.c`](../../main/main.c)):

| Event | Handler | Purpose |
|-------|---------|---------|
| `INFO_CHECK` | `joyinside_info_check` | Validate device information, decide whether to enter provisioning or connect to the network |
| `START_WIFI_CONNECT` | `wifi_connect_start` | Initialize the cloud modules and connect to Wi-Fi |
| `WIFI_NET_READY` | `net_ready` | Start NTP and validate the minimum time |
| `NTP_SYNC_SUCCESS` | `net_ready` | Time ready, sync the time to the MCU and advance the status |
| `PROPARE_INIT` | `joyinside_prepare_init` | Create the task that fetches public configuration, device certificate and botId |
| `CONNECT_CLOUD` | `connect_cloud` | Connect to the XIoT cloud and the AI cloud |
| `XIOT_CLOUD_CONNECTED` / `XIOT_CLOUD_DISCONNECT` | `xiot_cloud_connected` / `xiot_cloud_disconnected` | Set status to 5 / fall back to 4 |
| `AI_CLOUD_CONNECTED` / `AI_CLOUD_DISCONNECT` / `AI_CLOUD_CONNECT_ERR` | `joyinside_cloud_connected` / `joyinside_cloud_disconnected` / `joyinside_cloud_connect_err` | AI cloud session establishment and failure prompts |
| `START_BLE` / `STOP_BLE` | `ble_config_start` / `ble_config_stop` | Start/stop BLE provisioning and the periodic Wi-Fi scan |
| `STOP_WIFI` | `wifi_connect_stop` | Disconnect Wi-Fi |
| `CHAT_EXIT` / `AI_CLOUD_CHAT_ASR` / `AI_CLOUD_BOOK_PLAY` / `AI_CLOUD_BOOK_STOP` | `joyinside_chat_exit` / `joyinside_chat_asr` / … | Dialogue and audiobook flows |
| `MODULE_PROPITES_NOIFY` | `joyinside_module_spec_notify` | Periodically report property-model properties |
| `REBOOT` / `RESET` | `system_reboot` / `system_reset` | Reboot / factory reset |
| `WIFI_CONNECTING` / `WIFI_CONNECTED` / `WIFI_CONNECT_FAILED` | Not registered (commented out in the source) | Wi-Fi status is handled by reconnection inside `wifi_manager` and does not enter the event handler table |

### 3.3 NTP time synchronization

`ntp_init()` ([`main/ntp.c`](../../main/ntp.c)) configures SNTP:

| Item | Value |
|------|-------|
| Server | `ntp4.aliyun.com` (the only entry in the enabled list; the other domestic servers are disabled by `#if 0` in the source) |
| Operating mode | `SNTP_OPMODE_POLL` |
| Time zone | `TZ=CST-8` |
| Sync period | 3600000 ms (1 hour) |
| Sync mode | `SNTP_SYNC_MODE_SMOOTH` |
| Sync callback | `settimeofday()` + print `ntp time : <local time>` / `system time : ...` + trigger `NTP_SYNC_SUCCESS` |

In the `WIFI_NET_READY` branch, `net_ready()` has a minimum-time check: when the system time is earlier than `1750219200` (2025-06-18 12:00:00) it prints `Not the time, wait the ntp time.` and returns, waiting for the NTP callback to trigger the event again — certificate validation depends on a correct time.

---

## 4. BLE provisioning

### 4.1 Trigger conditions and side effects

`START_BLE` is triggered when `devinfo_check()` returns `NOT_WIFI`(2) or `NOT_XIOT_INFO`(5). `ble_config_start()`:

1. If the current status is already `NOT_CONFIG`(1), return immediately to avoid starting twice;
2. `wifi_scan_timer_start()`: scan every **30 seconds**, up to **10** APs, for the App's Wi-Fi list command;
3. Play `file://v/d/please_connect.wav`;
4. Read the BT MAC (`esp_read_mac(..., ESP_MAC_BT)`), KV `pid` and `model_id`;
5. Create a **30-minute** timeout timer `conf_timer`;
6. `ble_start(mac, did, pid, model_id, config_timer)` starts NimBLE;
7. Set status to `NOT_CONFIG`(1), `_global->fisrt = 1`.

### 4.2 Advertising and device name

The device name format is `JD.IoT.<Bluetooth MAC>` (lowercase hex, no separators), generated by [`ble.c`](../../main/ble.c):

```c
snprintf(dev_name, sizeof(dev_name), "JD.IoT.%02x%02x%02x%02x%02x%02x", ...);
```

Advertising parameters and payload (`start_advertise()` in [`nimble_app.c`](../../components/nimble_app/nimble_app.c)):

- Connectable mode `BLE_GAP_CONN_MODE_UND`, discoverable mode `BLE_GAP_DISC_MODE_GEN`;
- Advertising interval `itvl_min = itvl_max = 160` (unit 0.625 ms, i.e. **100 ms**), `duration = BLE_HS_FOREVER`;
- Preferred MTU **247** (`ble_att_set_preferred_mtu`);
- **The advertising packet carries only Service Data (UUID 0xFE70); the device name is in the Scan Response** (`fields.name_is_complete = 1`), so a passive scan alone cannot see the name.

Service Data field layout (`svc_dat_set()`):

| Field | Length | Notes |
|-------|--------|-------|
| UUID | 2 | `0x70 0xFE` (little-endian, i.e. 0xFE70) |
| Flag 1 | 1 | Fixed `0x04` |
| Flag 2 | 1 | `0x00` when `did` is present, otherwise `0x02` |
| PID | 4 | Big-endian product ID |
| DID | 8 | Device ID, all 0 if absent |
| MAC | 6 | Bluetooth MAC, **written in reverse order** (`mac[5]…mac[0]`) |
| Model ID | 2 | Big-endian model ID |

> Implementation detail: the buffer is `_svc_dat[24]` and the fields above actually fill 23 bytes, but the delivered length uses `sizeof(_svc_dat)` (24), so the Service Data in the advertising packet has an extra `0x00` at the end. Parsers can simply take the first 23 bytes according to the layout above. The two flag bytes are also not "one Flag" — read them as 2 bytes.

### 4.3 GATT service and encrypted channel

| Item | Value |
|------|-------|
| Service UUID | `0xFE70` (`_tls_srv_uuid`) |
| Characteristic 1 | `0x0001`, property `WRITE_NO_RSP`, App → module (`_tls_chr_recv_cb`) |
| Characteristic 2 | `0x0002`, property `NOTIFY`, module → App (`_notify_handle`) |
| Encryption | Data inside the channel is processed by `jd_gatt_tls` (TLS); the handshake status is reported through the `handshake_status_recv()` callback; `HANDSHAKE_STATUS_SUCCESS` / `HANDSHAKE_STATUS_SKIPPED` count as a successful handshake |

Sequence: connect → handshake (cumulative failures recorded by `update_handshake_fail_time()`) → deliver provisioning data (`0x11`) → module replies with a 3-byte ACK → disconnect (the App may send `0x1D` `JD_DEV_MODEL_CMD_CLOSE_GATT_CONNECTION` to disconnect actively).

### 4.4 Provisioning data delivery (command `0x11`)

The App delivers over characteristic `0x0001`, and `ble_wifi_config()` ([`ble_gatt_tls.c`](../../components/nimble_app/ble_gatt_tls.c)) parses the 5 fields in "length + value" order:

```text
| cmd(0x11) | msgid | ssid_len | ssid | psk_len | psk | token_len | token | server_len | server | ts_len | timestamp |
```

Immediately after parsing it replies with a 3-byte ACK `{0x00, msgid, 0x00}`, sets the `HAS_CONFIGERED` flag, and then calls `ble_config_cb()` ([`ble.c`](../../main/ble.c)) which stores the values in the following order:

| Field | Handling |
|-------|----------|
| `server_url` | Written to KV `config_url`; when `NULL`, falls back to `PUBLIC_CONFIG_REQUEST_DEFAULT_URL`; a write failure triggers `REBOOT` |
| `cert_token` | Saved by `cert_token_set()`; on failure only a warning is logged, without aborting |
| `timestamp` | Parsed as milliseconds then `settimeofday()` (`tv_usec = (ts%1000)*1000`); on failure only a warning is logged |
| `ssid` | Written to KV `ssid`; on failure prints `save ssid to nvs failed` and triggers `REBOOT` |
| `psk` | Written to KV `psk`; on failure deletes `ssid` first, then triggers `REBOOT` |

After all writes succeed: trigger `STOP_BLE` → play `config_connecting.wav` → trigger `INFO_CHECK` → release the provisioning timeout timer (`joyinside_timer_free`).

### 4.5 Provisioning status query (`0x25` → `0x26`)

The App sends `0x25` (`JD_DEV_MODEL_CMD_CONFIGURE_STATUS_GET`, with `msgid`), and the module replies with `0x26`:

```text
| 0x26 | msgid | status high byte | status low byte |
```

The enum definition ([`ble_gatt_tls.h`](../../components/nimble_app/ble_gatt_tls.h)) lists 9 statuses, but **the current implementation returns only 3 of them**:

| Value | Meaning | Implementation status |
|-------|---------|-----------------------|
| `0x0000` | Provisioning succeeded (configuration received and `wifi_manager_is_connected()`) | In use |
| `0x0001` | Connecting to Wi-Fi (`wifi_manager_is_connecting()`) | In use |
| `0xFFFF` | No configuration message received (default value) | In use |
| `0x8001` | Wi-Fi connection failed | Code branch commented out, never returned |
| `0x0002` / `0x8002` / `0x0003` / `0x8003` / `0xFFFE` | Certificate acquisition / server connection related | Enum definitions only, unused |

Other GATT command bytes: `0x21` Wi-Fi update, `0x22` Wi-Fi status query, `0x28` Wi-Fi list query (returns `0x29`), `0x11` Wi-Fi configuration, `0x1D` disconnect.

### 4.6 Provisioning timeout and exit

`CONFIG_TIMEOUT_SEC = 30*60` (30 minutes). On timeout, `ble_config_timeout()`:

1. Set status to `UNKONW` (0xFF);
2. Trigger `STOP_BLE` to stop advertising and stop the Wi-Fi scan;
3. Stop the timer;
4. Play `wifi_connect_failed.wav`.

A timeout does **not** reboot the device automatically. Recovery options: the console `reset` command (factory reset) or UART `0x0203` from the MCU. No button driver is compiled in the source (`botton_init()` is inside `#if 0`), so there is no "hold for 5 seconds" reset path.

---

## 5. Runtime state after ready

After the cloud connection succeeds the status is `CONFIGED_WIFIED_CLOUDED`(5). The main interactions afterwards:

| Function | Notes |
|----------|-------|
| Wake-up | Local ESP-SR detects the wake word → `JOYINSIDE_WAKEUP_EVENT` → `wake_up_process()`: first send the `0x0413` wake-up notification, then play `I_comeon.wav` (during a conversation, a second wake-up prefers `I_here2.wav`) |
| Dialogue | Audio is uploaded to the AI cloud; the ASR result is delivered to the MCU via `0x040F`; TTS is delivered in fragments via `0x0408` |
| Property reporting | `global_timer` ticks every **10 seconds** (`GLOBAL_TIMER_RESET_SEC = 10`), and when the count reaches 0 it triggers `MODULE_PROPITES_NOIFY`, i.e. it reports its own properties roughly every **60 seconds** |
| Full property request | In the same tick logic, `0x0307` is sent to the MCU, with a period of about 60 seconds; `CONFIG_VENDOR_DEMO` skips this request |
| Keepalive | The MCU sends `0x0108` (`PROTOCOL_CMD_KEEPALIVE`), and the module replies with `0x0108` **verbatim** via `uart_protocol_raw_limit_send()`; the module side does not initiate heartbeats |
| System monitoring | `sys_monitor_task` prints `print_mem("monitor")` and `print_socket_info()` every 10 seconds (the task-list statistics were removed due to stack overflow risk) |

---

## 6. Failure troubleshooting

Troubleshoot in the order the log lines appear (all log strings are taken from the source):

| Symptom | Possible cause | How to check |
|---------|----------------|--------------|
| Stuck in `WAIT_UART_INFO` | Missing `appid` / `accessKeyID` / `accessKeySecert` / `vendorid` / `pid` | Check for logs such as `Get the appid info faied`; deliver via UART `0x0201`, or use the console `setpid` |
| Repeatedly enters provisioning but the App cannot find the device | BLE not started or already timed out | Check `ble_gap_adv_start success`; confirm the 30 minutes have not elapsed; note that the device name is in the Scan Response |
| Keeps advertising after provisioning | `ssid` / `psk` failed to write to NVS | Check `save ssid to nvs failed` / `save psk to nvs failed`; the NVS partition may be full or corrupted |
| Cannot connect to Wi-Fi | Wrong credentials, weak signal (RSSI threshold -75) | Check `Start to connect wifi: <ssid>`, `Wifi connected.`, `Wifi disconnect , reason: <code>`; console `wifi status` |
| Stuck in status 2 (configured, not networked) | No IP obtained | Check the `DHCP success(ip ...)` log and whether the `WIFI_NET_READY` event appears |
| Has an IP but does not advance | Time earlier than 2025-06-18 12:00 | Check `Not the time, wait the ntp time.` and `ntp time :`; confirm `ntp4.aliyun.com` is reachable |
| Certificate request fails | `config_url` or `cert_token` missing | Check `Request public config error.` / `not the dev_cert_url or token.`; after 5 retries it jumps to `PROPARE_INIT` |
| botId request fails | Wrong accesskey / vendorid | Check `Request botid error, do not request the botid, start to connect.`; this path does not continue to connect to the cloud |
| Cannot connect to the cloud | Certificate or network problem | Check the logs related to `connect cloud`; confirm the XIoT and AI cloud addresses are reachable and the certificates have been written to `dev_cert` / `private_key` |

### 6.1 Common diagnostic commands

The console prompt is `joyinside>`; command registration is in `console_register_commands()`:

```text
version                     # print the firmware version
pid                         # show the device information written so far
setpid <pid> <appid> <ak_id> <ak_secret> <vendorid> [feature_version] [model_id]
wifi status                 # Wi-Fi status, IP, RSSI
wifi connect <ssid> [password]
ps                          # memory and tasks
ls [path]                   # browse /v, /mcu (default /v)
vol [0-100]                 # set/read the volume
wake_up                     # prints wake up! (currently a stub, does not really trigger wake-up)
tts <text>                  # text-to-speech test
log_level 1                 # verbose:0 debug:1 info:2 warning:3 error:4
reboot / reset              # reboot / factory reset
```

### 6.2 Factory reset

Three ways:

| Method | Trigger |
|--------|---------|
| Console | `reset` (`cmd_reset()` calls `system_reset()` directly) |
| UART | `0x0203` (`PROTOCOL_CMD_FACTORY_RESET_REQ`) |
| In-code event | `JOYINSIDE_EVENT_RESET` |

The action order of `system_reset()`: send the `0x010A` (`PROTOCOL_CMD_RESET_NOTIFY_REQ`) reset notification → set status to `UNKONW` → delete the KVs listed below → clear the alarm file → play `reset.wav` → delay 1.5 seconds → `board_enable(false)` → `esp_restart()`.

KVs deleted: `ssid`, `psk`, `botid`, `vol`, `timer_blob`, `tts_e`, `uid`, `ae`, `me`, `se`, `fd`, `pd`, `vw`, `nw`, `run_mode`, `devicetoken`, `config_url`, `access_url`.

KVs **not** deleted: `mic_g` (microphone gain) and `vol_m` (custom volume curve) — the corresponding `joyinside_kv_del` calls are commented out in the source, so the old values remain in effect after a factory reset; if you suspect these two cause abnormal audio, handle them separately.

Button reset is **unavailable**: the button driver is not compiled (`botton_init()` is inside `#if 0`). After a factory reset the device returns to waiting for provisioning.

---

## Related documents

- [Quick Start](quick-start.md) — environment setup, hardware requirements, console commands
- [UART Protocol Specification](uart-protocol.md) — command bytes and payload formats between the module and the MCU
- [Build and release](build-and-release.md) — firmware builds, merged images and production-line flashing
- [Multi-vendor customization](vendor-customization.md) — vendor differences and wake word / voice resource configuration
- [Main application-layer API](main.md) — appendix of event IDs and the initialization order

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
