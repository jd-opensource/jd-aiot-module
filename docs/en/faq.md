# FAQ and Troubleshooting

> English | [简体中文](../faq.md)

This document organizes common questions into eight categories: **build / flashing
/ provisioning / cloud connection / audio / OTA / performance / compliance**. The
"symptom" of every entry corresponds to a log string or error code that really
exists in the repository code, so you can locate it directly in the serial log;
errors that do not appear in the code are not included.

---

## 1. Overview

| Category | Entries | Typical entry point |
|----------|---------|---------------------|
| Build | Q1 ~ Q3 | `main/CMakeLists.txt`, `main/idf_component.yml` |
| Flashing | Q4 ~ Q6 | `main/main.c`, `partitions.csv` |
| Provisioning | Q7 ~ Q11 | `main/ble.c`, `components/wifi_manager/` |
| Cloud connection | Q12 ~ Q15 | `main/joyinside/` |
| Audio | Q16 ~ Q19 | `main/audio/audio.c`, `main/hardware/board.c` |
| OTA | Q20 ~ Q21 | `main/ota/ota.c` |
| Performance | Q22 ~ Q24 | `main/task_monitor.c`, `main/lat_probe.c` |
| Compliance | Q25 ~ Q27 | `tools/compliance/`, `tools/docs/` |

Before troubleshooting, do two things: set the log level to debug (console
`log_level 1`) and confirm that the working tree has not been tampered with using
`python3 tools/compliance/check_headers.py`.

---

## 2. Architecture and Directories (Question Localization Path)

```text
main/
├── main.c                     # app_main, state machine, SPIFFS mount, joyinside> console
├── ble.c                      # BLE provisioning (saves ssid/psk to NVS)
├── joyinside/                 # WSS connection, authentication parameters, cloud message parsing
│   ├── ws_params.c            # nonce / HMAC / request id
│   ├── jwt.c                  # botid registration JWT
│   └── get_params.c           # cloud token / botid request
├── ota/ota.c                  # module's own OTA (HTTP download + MD5 + A/B partitions)
├── audio/audio.c              # audio pipeline
└── hardware/board.c           # ES7210 / ES8311 / I2S
components/
└── wifi_manager/wifi_manager.c # WiFi events, failure reason classification, reconnection
```

Log entry points: `joyinside_log_info/warn/err` (`components/joyinside_log/`); levels
0~4 are consistent with the console `log_level` parameter.

---

## 3. Key Data Structures (Enums for Troubleshooting)

### 3.1 `joyinside_err_t` (`components/joyinside_util/joyinside_err.h`)

| Value | Name | Meaning |
|-------|------|---------|
| `-1` | `JOYINSIDE_ERR_FAIL` | Generic failure |
| `0` | `JOYINSIDE_OK` / `JOYINSIDE_ERR_OK` | Success |
| `0x101` | `JOYINSIDE_ERR_NO_MEM` | Out of memory |
| `0x102` | `JOYINSIDE_ERR_INVALID_ARG` | Invalid argument |
| `0x103` | `JOYINSIDE_ERR_INVALID_STATE` | Invalid state |
| `0x105` | `JOYINSIDE_ERR_NOT_FOUND` | Resource not found |
| `0x106` | `JOYINSIDE_ERR_NOT_SUPPORTED` | Not supported |
| `0x107` | `JOYINSIDE_ERR_TIMEOUT` | Timeout |
| `0x10E` / `0x10F` | `JOYINSIDE_ERR_BUSY` / `JOYINSIDE_ERR_NOT_INIT` | Busy / not initialized |
| `0x111` | `JOYINSIDE_ERR_STORAGE` | Storage error |

### 3.2 WiFi Failure Codes (`components/wifi_manager/wifi_manager.h`)

```c
JOYINSIDE_WIFI_FAIL_CONNECTED = 0x0,
JOYINSIDE_WIFI_FAIL_DISCONNECT = 0x1,
JOYINSIDE_WIFI_FAIL_IP_NOT_FOUND = 0x2,
JOYINSIDE_WIFI_FAIL_WEAK_SIGNAL = 0x3,
JOYINSIDE_WIFI_FAIL_AP_NOT_FOUND,
JOYINSIDE_WIFI_FAIL_AUTH_FAILED,
JOYINSIDE_WIFI_FAIL_CONNECT_FAILED,
JOYINSIDE_WIFI_FAIL_INTERNAL = 0xFF
```

### 3.3 Device Info Check State (`main/dev_info/dev_info.h`)

```c
typedef enum {
    JOYINSIDE_INFO_STATE_SUCCESS = 0,
    JOYINSIDE_INFO_STATE_NOT_DID,
    JOYINSIDE_INFO_STATE_NOT_WIFI,
    JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO,
    JOYINSIDE_INFO_STATE_NOT_BOTID,
    JOYINSIDE_INFO_STATE_UNKONW = 0xFF,
}info_status_t;
```

When `devinfo_check()` returns `NOT_WIFI`, the device enters BLE provisioning; when
it returns `SUCCESS`, the device connects to WiFi and the cloud directly.

---

## 4. APIs and Parameters (Entry Points Needed for Troubleshooting)

| Purpose | Interface / command | Description |
|---------|---------------------|-------------|
| Check version | Console `version` | Prints `FIRM_VERSION` |
| Adjust log level | Console `log_level 0..4` | Also written to KV (`JOYINSIDE_KV_LOG_LEVEL` = `"log_l"`) |
| Check memory/tasks | Console `ps` | `print_mem()` + `print_tasks_info()` |
| Check WiFi | Console `wifi status` | ip / mask / gateway / mac / rssi |
| Connect WiFi | Console `wifi connect <ssid> [password]` | Calls `wifi_manager_connect()` directly |
| Write device triple | Console `setpid ...` | On failure it rolls back and deletes 7 KV keys |
| Trigger TTS | Console `tts <text>` | Returns `tts fail (cloud not connected?)` when the cloud is not connected |
| Factory reset | Console `reset` | Clears configuration and reboots |
| Check sockets | Automatically every 10 s | `print_socket_info()` outputs `lwip sockets: used=...` |

---

## 5. Flow (Fault Localization Decision Tree)

```mermaid
flowchart TD
    A[Device abnormal] --> B{Do logs come out}
    B -- No --> C[Check USB Serial/JTAG and the monitor port]
    B -- Yes --> D{Failed to mount ... SPIFFS present}
    D -- Yes --> E[Check partitions.csv and the voice/mcu image flashing]
    D -- No --> F{Prompted to provision / BLE configure timeout}
    F -- Yes --> G[Provisioning issues Q7-Q11]
    F -- No --> H{joyinside / SSL / auth errors}
    H -- Yes --> I[Cloud connection issues Q12-Q15]
    H -- No --> J{Audio-related errors or no audio}
    J -- Yes --> K[Audio issues Q16-Q19]
    J -- No --> L{OTA or memory/latency anomalies}
    L -- Yes --> M[OTA / performance issues Q20-Q24]
    L -- No --> N[Compliance and documentation issues Q25-Q27]
```

---

## 6. Configuration Items (Real Values)

| Configuration | Value | Location |
|---------------|-------|----------|
| BLE provisioning timeout | `CONFIG_TIMEOUT_SEC (30*60)` seconds | `main.c` `ble_config_start()` |
| voice SPIFFS mount point | `/v`, `max_files = 5`, `format_if_mount_failed = false` | `main.c` `flash_mount_init()` |
| mcu SPIFFS mount point | `/mcu`, `max_files = 3`, `format_if_mount_failed = true` | `main.c` `flash_mount_init()` |
| OTA download retry | At most 4 times, interval `4000 ms` | `ota.c` `ota_thread()` |
| Weak signal determination | `WIFI_REASON_BEACON_TIMEOUT` / `NO_AP_FOUND_IN_RSSI_THRESHOLD` → `wifi rssi <= -75` | `wifi_manager.c` |
| Default log level | KV `log_l`; the compile-time default is used when unset | `main.c` `cmd_log_level` |
| Latency probe | `CONFIG_TD_ENABLE_DEBUG_LOG` (default `n`) | `main/Kconfig.projbuild` |
| Send blocking threshold | `cost > 60000` microseconds | `audio.c` `recorder_drain_task` |

---

## 7. Typical Usage (Question Quick Reference)

### Build

#### Q1. Compilation reports `undefined reference to 'opus_init'` or `'udp_recorder_init'`

- **Symptom**: The link stage reports undefined symbols; the declaration is visible
  in the source but the implementation cannot be found.
- **Cause**: In `SRCS` of `main/CMakeLists.txt`, `opus_encodec_decodec.c` is
  commented out (`#"opus_encodec_decodec.c"`), and `recorder/udp_recorder.c` has
  never been listed in `SRCS`; only `INCLUDE_DIRS` contains `./recorder`, and header
  visibility ≠ participation in compilation.
- **Solution**: Do not call these interfaces; if they are really needed, add the
  corresponding `.c` to `SRCS` and run `idf.py build` again, and add documentation
  and compliance headers for the new path.

#### Q2. Compilation shows no change after modifying `configs/sdkconfig.vendor.*`

- **Symptom**: The vendor configuration was changed, but behavior does not change
  after `idf.py build`.
- **Cause**: The top-level `CMakeLists.txt` stacks `sdkconfig.defaults` +
  `sdkconfig.vendor` via `SDKCONFIG_DEFAULTS`; if `sdkconfig` already exists in the
  root directory, IDF does not re-stack the defaults.
- **Solution**: Delete `sdkconfig` and rebuild, or simply use `./build_all.sh` (the
  script deletes the old `sdkconfig` before compiling and restores the original
  `sdkconfig.vendor` / `sdkconfig` on exit).

#### Q3. Compilation cannot find managed component headers such as `audio_processor.h`

- **Symptom**: `fatal error: audio_processor.h: No such file or directory`.
- **Cause**: Dependencies declared in `main/idf_component.yml`, such as
  `jason-mao/av_processor: "^0.7.1"`, have not yet been downloaded into
  `managed_components/`.
- **Solution**: After connecting to the network, run `idf.py reconfigure` (or
  `idf.py build`) to trigger the component manager to fetch them; confirm that
  `managed_components/jason-mao__av_processor/include/` exists. In an offline
  environment, `managed_components/` must be prepared in advance.

### Flashing

#### Q4. No prompt tone at all after power-on, and the log reports `Failed to mount voice SPIFFS`

- **Symptom**: `Failed to mount voice SPIFFS (<esp_err_to_name result>)`, followed by
  failures of all `file://v/d/*.wav` playback.
- **Cause**: The `voice` partition image was not flashed together with the firmware,
  the directory pointed to by `CONFIG_VOICE_PATH` is empty, or the partition table
  has no `voice` label; note that the voice partition uses
  `format_if_mount_failed = false`, so a mount failure does not format it
  automatically.
- **Solution**: Confirm that `partitions.csv` contains `voice, data, spiffs, , 3M`;
  confirm that
  `spiffs_create_partition_image(voice ${CONFIG_VOICE_PATH} FLASH_IN_PROJECT)` has
  generated the image and perform a full-chip flash (`idf.py flash` writes it as
  well); if necessary, run `idf.py erase-flash` and flash again.

#### Q5. The log reports `Failed to mount mcu SPIFFS` and afterwards the files on the MCU side "disappear"

- **Symptom**: `Failed to mount mcu SPIFFS (...)`, after which the content under
  `/mcu` is cleared.
- **Cause**: The mcu partition is configured with `format_if_mount_failed = true`, so
  a mount failure formats the partition directly.
- **Solution**: Make sure the partition table and the image are correct before
  powering on; if `/mcu` holds MCU firmware or configuration, be sure to back it up
  first, and do not treat the mcu partition as temporary storage that can be
  recreated at will.

#### Q6. The console has no output and typed characters are not echoed

- **Symptom**: `idf.py monitor` does not show the `joyinside>` prompt.
- **Cause**: The console runs over USB Serial/JTAG
  (`usb_serial_jtag_driver_install()` + `usb_serial_jtag_vfs_use_driver()`), not
  UART0; `console_repl_start()` is also created only when `run_mode == 0`.
- **Solution**: Connect through the USB port instead and select the corresponding
  `/dev/cu.usbmodem*` port; confirm that the device is not in a
  `run_mode != 0` factory-test / non-working mode (in that mode `audio_init(1)` is
  called and the REPL is not started).

### Provisioning

#### Q7. The device keeps prompting for provisioning, and `BLE configure timeout.` appears in the log

- **Symptom**: `joyinside_log_err(" BLE configure timeout.")` (note the leading space)
  and playback of `wifi_connect_failed.wav`.
- **Cause**: `ble_config_start()` created a `CONFIG_TIMEOUT_SEC (30*60)` second
  timeout timer, and provisioning was not completed within 30 minutes; at the same
  time `system_status_set(JOYINSIDE_SYSYTEM_STATUES_UNKONW)` is called.
- **Solution**: Trigger provisioning again (a `reset` followed by a reboot is the most
  reliable), and check the phone/mini-program and the device BLE advertisement; you
  can inject credentials manually with the console
  `wifi connect <ssid> [password]` to verify whether WiFi itself works.

#### Q8. WiFi cannot connect, and the log shows `AP not found` / `password error` / `wifi rssi <= -75` respectively

- **Symptom**: `Wifi disconnect , reason: %d` is immediately followed by one of the
  classification logs above.
- **Cause**: `wifi_classify_reason()` classifies by reason — `WIFI_REASON_NO_AP_FOUND`
  → `AP not found` (`JOYINSIDE_WIFI_FAIL_AP_NOT_FOUND`); `AUTH_FAIL` /
  `HANDSHAKE_TIMEOUT` / `4WAY_HANDSHAKE_TIMEOUT` → `password error`
  (`JOYINSIDE_WIFI_FAIL_AUTH_FAILED`); `BEACON_TIMEOUT` /
  `NO_AP_FOUND_IN_RSSI_THRESHOLD` → `wifi rssi <= -75`
  (`JOYINSIDE_WIFI_FAIL_WEAK_SIGNAL`); everything else falls into
  `wifi connect failed`.
- **Solution**: For `AP not found`, check the SSID and the 2.4 GHz band; for
  `password error`, re-enter the password; for a weak signal, move closer to the
  router or switch to an external antenna solution; enable the debug level when you
  need to see the raw reason.

#### Q9. WiFi is connected but keeps disconnecting, and the log reports `WIFI timer Can't find the ip, disconnect and retry connect wifi.`

- **Symptom**: The error above appears periodically, and the device cycles between
  "connected / reconnecting".
- **Cause**: The timer in `wifi_manager` still cannot obtain an IP after the
  connection timeout, so it actively disconnects and reconnects.
- **Solution**: Check whether DHCP is available (router address pool exhausted,
  static IP conflict); use `wifi status` to see whether an `ip` was obtained; if
  necessary, restart the router and try again.

#### Q10. The log reports `save ssid to nvs failed` or `save psk to nvs failed`

- **Symptom**: The provisioning flow completes, but after a reboot the device is
  still unprovisioned.
- **Cause**: `main/ble.c` failed to write to NVS (keys `ssid` / `psk`), which
  commonly happens when the NVS partition is full or the key/value length exceeds
  the limit.
- **Solution**: Run `idf.py erase-flash`, flash the whole chip again and provision
  again; also check whether large keys are read and written frequently.

#### Q11. The log shows `Get device pid in start ble configure.`

- **Symptom**: This error is printed when entering BLE provisioning, and the
  pid/model in the provisioning advertisement is 0.
- **Cause**: There is no `pid` in KV (`JOYINSIDE_KV_DEV_PID`), and
  `get_info_by_key` returns a failure.
- **Solution**: Write it with
  `setpid <pid> <appid> <accesskey_id> <accesskey_secret> <vendorid>
  [feature_version] [model_id]` and then `reboot`; when the write fails, the command
  rolls back and prints `setpid fail, rolling back`.

### Cloud Connection

#### Q12. The log shows `Invalid authentication configuration`

- **Symptom**: This error is printed before the WSS link is set up, and the cloud
  cannot be connected.
- **Cause**: `ws_params.c` failed to generate the authentication parameters —
  accessKey/secret is missing, or `Unsupported auth version` (only V2 is supported).
- **Solution**: Use the console `pid` to check whether `accesskey_id` /
  `accesskey_sec` are empty, and complete them with `setpid` if missing; confirm that
  the authentication version configured for the product is V2.

#### Q13. The log shows `Get accesskey_id failed.` / `Get accesskey_secert failed.` / `Get botid failed.`

- **Symptom**: Consecutive errors during the `joyinside_init()` stage, followed by
  `The joyinside infomation not init.`
- **Cause**: Keys such as `accessKeyID` / `accessKeySecert` / `botid` are missing from
  KV; note that the key name of the secret is spelled `accessKeySecert` in the source.
- **Solution**: Write the triple with `setpid` and reboot; `botid` is written by the
  cloud registration flow, so if it keeps failing, check `jwt.c`
  (`did or device_token is null`) and whether the device certificate has been issued.

#### Q14. The log shows `WebSocket error event` together with `SSL err:` / `SSL mbedtls err:`

- **Symptom**: `SSL err: %d`, `SSL mbedtls err: %d`, `SSL mbedtls flags: 0x%x`
  followed by a disconnection.
- **Cause**: TLS-layer failure — the system time is not calibrated so certificate
  validity verification fails (`ntp_init()` has not completed), the certificate chain
  is incomplete, or the network is blocked by an intermediary device.
- **Solution**: Confirm that the network is up and that NTP has successfully obtained
  the time before retrying; check whether the device certificate has been written;
  use `wifi status` to confirm that DNS/gateway are reachable.

#### Q15. The log shows `The joyinside infomation not init.`

- **Symptom**: Calling a cloud interface (such as the console `tts`) reports this
  error and returns failure.
- **Cause**: `joyinside_init()` did not succeed (missing prerequisite KV, failure to
  allocate the `joyinside` handle, failure to create the WSS client), so all
  subsequent interfaces short-circuit.
- **Solution**: Complete the configuration as described in Q13; if the log also shows
  `Create joyinside websocket error.` or `OOM at alloc joyinside handler.`, fix the
  memory problem first and then retry.

### Audio

#### Q16. Saying the wake word has no effect at all, and there is no `AFE event: WAKEUP_START` in the log

- **Symptom**: No sound, no event, no AFE event log on the serial port.
- **Cause**: The wake-up capability of AFE is controlled by
  `AV_PROCESSOR_AFE_FLAG_AI_MODE_WAKEUP` in `algo_mask`; the wake word is determined
  by `select SR_WN_*` of the vendor `config` in `main/Kconfig.projbuild`, so when the
  model and the wake word do not match, it is never detected.
- **Solution**: Confirm that the current vendor configuration matches the expected
  wake word (for example, `VENDOR_DEFAULT` uses `SR_WN_WN9_NIHAODONGDONG_TTS2` and
  `VENDOR_HAOTAITAI` uses `SR_WN_WN9L_XIAO3HAO3XIAO3HAO3V1`); confirm that
  `voice_wakeup_get()` has not been turned off (KV `vw`).

#### Q17. The log reports `audio_recorder_open failed` or `audio_manager_init failed`

- **Symptom**: Aborts before `audio init success.`, and `audio_finish()` is called.
- **Cause**: The AFE model was not packed, PSRAM is insufficient, or I2S/codec is not
  ready; the `afe_feed_task_config` stack is already set to `128*1024` and lives in
  PSRAM.
- **Solution**: First confirm that `board_init()` does not report
  `i2s_new_channel error` / `es8311_codec_new return nullptr.`; then check the
  remaining PSRAM and the mount state of the `model` partition.

#### Q18. The acknowledgement tone is heard after wake-up, but there is no sound afterwards (TTS does not play)

- **Symptom**: `app_audio_play_prompt_wav()` works normally, but cloud TTS has no
  output.
- **Cause**: The output is turned off by switches — both `tts_play_task` and
  `pcm_output_cb` use `audio_enable_get() && speaker_enable_get()` as the enabling
  condition; the corresponding KV keys are `ae` / `se`. In addition,
  `prompt_play_event_cb` actively calls `board_enable_output(false)` when the prompt
  tone ends.
- **Solution**: Check whether KV `ae`/`se` are true; confirm that
  `board_enable_output(true)` is executed when the first downlink packet arrives;
  if necessary, look at `lwip sockets` and `rb_bytes_filled` to decide whether the
  problem is on the playback side or the downlink side.

#### Q19. The speaker is muted after playing a prompt tone

- **Symptom**: There is no sound after the prompt tone finishes, until the next TTS
  restores it.
- **Cause**: `prompt_play_event_cb` executes `board_enable_output(false)` on
  `AUDIO_PLAY_STATE_FINISHED` / `STOPPED` / `ERROR`, which is expected behavior.
- **Solution**: If the playback path itself is fine, wait for the next TTS to restore
  automatically; if it never recovers, check whether `tts_play_task` calls
  `board_enable_output(true)` after receiving data.

### OTA

#### Q20. OTA fails and the log reports `MD5 verification failed`

- **Symptom**: The download completes but verification fails, and the log also
  prints `Expected MD5:` and `Calculated MD5:`.
- **Cause**: The MD5 delivered by the cloud does not match the actual image
  (transmission corruption, or the image itself is a different version).
- **Solution**: Verify the image size and MD5 delivered by the cloud; if the retry
  still fails, replace the upgrade package. The log then prints
  `MD5 verification failed, aborting OTA` and calls `esp_ota_abort()`.

#### Q21. The log reports `ota retry_cnt(4) max, fail`

- **Symptom**: `ota fail, retry(%d) next 4000 ms interval` appears 3 times in a row,
  then gives up.
- **Cause**: The HTTP resumable-download retry count reached the limit
  (`retry_cnt >= 4`), mostly due to an unstable network or the server not supporting
  Range resumption.
- **Solution**: Improve the network and retry; check whether the server supports
  resuming at the `_download_size` offset; also pay attention to
  `esp_ota_end err(%d)` and `esp_ota_set_boot_partition fail, ret(%d)` (failure to
  write flash or switch the boot partition, which requires checking the partition
  table and free space).

### Performance

#### Q22. `OOM at alloc ...` appears frequently in the log

- **Symptom**: For example `OOM at alloc audio message handler`,
  `OOM at alloc get info`, `OOM at alloc joyinside handler.`,
  `OOM at alloc decode buffer int PSRAM.`.
- **Cause**: Allocation of the corresponding structure failed, usually because
  internal RAM or PSRAM is insufficient; most allocations in the audio/cloud modules
  are already placed in PSRAM, so when internal RAM is tight it is more likely to run
  out on WiFi/BLE/AFE related paths.
- **Solution**: Use the console `ps` to observe internal RAM and the largest
  contiguous block; disable non-essential features (for example,
  `AV_PROCESSOR_AFE_FLAG_VAD_ENABLE` in a debug build instantiates an extra WebRTC VAD
  in internal DRAM and competes with the BLE controller); reduce the number of
  simultaneously open sockets and files.

#### Q23. The network becomes abnormal after running for a while, and `used` in `print_socket_info()` keeps growing

- **Symptom**: `used` in `lwip sockets: used=%d/%d (tcp=%d udp=%d other=%d)` rises
  monotonically.
- **Cause**: socket/fd leak; the upper limit is `CONFIG_LWIP_MAX_SOCKETS` (32).
- **Solution**: Use `used_fds=[...]` to check against business modules (WSS, UDP
  proximity wake-up, HTTP download) whether open/close are called in pairs;
  `wifi_manager_stop()` calls `udp_sender_close()`, so watch out for duplicate opens
  on the reconnection path.

#### Q24. The latency probe reports `[LAT] t%u SEND_SLOW cost=%dms`

- **Symptom**: This warning appears in a debug build, and the X of this round is
  noticeably larger.
- **Cause**: `joyinside_ws_write_bin()` takes `> 60000` microseconds to write,
  indicating TCP send buffer backlog (bufferbloat): the blocking is on the send side,
  not on the cloud side.
- **Solution**: This round of data cannot be attributed to the cloud; check the
  uplink bandwidth, AP load and RSSI, and if necessary reduce concurrency or improve
  the network quality and re-test.

### Compliance

#### Q25. The compliance check script reports a missing SPDX header or sensitive content

- **Symptom**: `python3 tools/compliance/check_headers.py` outputs
  `[SPDX 版权头] n 项失败` or `[敏感/禁用内容] n 项失败`, with exit code 1.
- **Cause**: A new file does not carry
  `SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.` and
  `SPDX-License-Identifier: GPL-2.0-only`; or the file contains an internal
  domain/address or "All rights reserved".
- **Solution**: Run `python3 tools/compliance/add_license_headers.py` to fill them in
  automatically (`--dry-run` can be used to preview); replace sensitive addresses
  with public ones or delete them; third-party code should be located inside
  `THIRD_PARTY_DIRS` of the script.

#### Q26. The compliance check reports `NOTICE 未列明第三方组件`

- **Symptom**: `[NOTICE 覆盖] n 项失败`, pointing out that a component does not
  appear in `NOTICE`.
- **Cause**: A third-party component was added or upgraded without updating
  `NOTICE`.
- **Solution**: Add the component name, version, license and upstream address to
  `NOTICE`, and update `docs/third-party.md`, `docs/en/third-party.md` and
  `LICENSES/` accordingly.

#### Q27. The documentation check reports dead links or a missing English mirror

- **Symptom**: `check_links.py` outputs `xxx.md: 死链 -> target`;
  `check_bilingual.py` outputs `缺少英文镜像: docs/en/xxx.md`.
- **Cause**: The link target file does not exist (commonly when a `docs/en/` file
  that has not yet been generated is linked in advance), or a Chinese document lacks
  a same-named English mirror, the code block counts do not match, or Chinese body
  text remains in the English mirror.
- **Solution**: Link only to files that really exist in the repository; complete the
  English mirror and keep the code block counts equal; the language switch line at
  the top of the Chinese and English documents must be present. After fixing, run
  both scripts again until they pass.

---

## 8. Troubleshooting and Notes

- **Look at the categorized log first before acting**: the five keyword groups
  `Failed to mount`, `WiFi disconnect , reason:`, `WebSocket error event`,
  `AFE event` and `ota` are enough to cover the vast majority of field issues.
- **Do not keep debug enabled for long just for troubleshooting**: `log_level 0/1`
  significantly increases serial and interrupt overhead, and real-time audio tasks are
  very sensitive to `printf`.
- **Trade-off between `reset` and `erase-flash`**: `reset` only clears the KV
  configuration; a corrupted partition image requires `idf.py erase-flash` and a
  full-chip reflash, otherwise SPIFFS-related problems will recur.
- **When reporting a problem, please attach**: the `version` output, the vendor
  configuration file name (`configs/sdkconfig.vendor.*`), the ESP-IDF version,
  reproduction steps and the complete serial log (wrapped in a code block), and state
  whether a debug build was used.
- **Do not open a public Issue for security vulnerabilities**; report them privately
  following the [Security Policy](../../SECURITY.md).

---

## Related documents

- [Quick Start](quick-start.md)
- [Boot and Provisioning Flow](boot-and-provisioning.md)
- [AI Cloud Connection Guide](Joyinside.md)
- [Audio Pipeline](audio-pipeline.md)
- [Debug Tools](debug-tools.md)
- [Module OTA](OTA.md)
- [Development Guide](development.md)
- [Open-Source Compliance](compliance.md)
- [Documentation Index](index.md)

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
