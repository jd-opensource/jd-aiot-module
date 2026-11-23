# Module OTA (main/ota) Implementation and Usage Guide

> English | [简体中文](../OTA.md)

This document describes the OTA upgrade implementation of the module's (ESP32-S3) **own firmware**. The content follows [`main/ota/ota.h`](../../main/ota/ota.h) and [`main/ota/ota.c`](../../main/ota/ota.c), and also involves [`main/xiot_cloud/ota_message.c`](../../main/xiot_cloud/ota_message.c) (XIoT event reporting) and [`main/uart_protocol/xmodem_ota.c`](../../main/uart_protocol/xmodem_ota.c) (MCU pass-through upgrade).

> **Historical note**: In v1.7.19, `components/joyinside_ota/` has been deleted and all OTA logic now resides in `main/ota/`. If `joyinside_ota` appears in other documents or older versions, this document is authoritative.

---

## 1. Module overview

### 1.1 File composition

| File | Purpose |
|------|------|
| `main/ota/ota.h` | State enums, result codes, upgrade type enum, callback signature, and public API declarations |
| `main/ota/ota.c` | OTA task implementation: HTTP download, `esp_ota_*` partition writes, MD5 verification, progress callback, restart |
| `main/xiot_cloud/ota_message.c` | Converts OTA state into XIoT events reported to the cloud (`cloud_ota_state_report()`) |
| `main/xiot_cloud/cloud.c` | Cloud OTA action entry `_action_out()`: parameter validation, duplicate detection, dispatch to module OTA or MCU OTA |
| `main/uart_protocol/xmodem_ota.c` | MCU pass-through upgrade (shares `cloud_ota_state_report()` and the `ota_active_type_t` mutual-exclusion flag with this document) |

`main/CMakeLists.txt` compiles this module via `"ota/ota.c"` and adds `./ota/` to the header search path; the HTTP download relies on `hal_http_download()` provided by `components/xcp_client`.

### 1.2 Capability list

- Downloads the whole firmware package by URL, calling `esp_ota_write()` to write into the upgrade partition while downloading.
- Once the first chunk arrives, uses the HTTP `Content-Length` as the total firmware length to compute percentage progress.
- Resumes an interrupted download from the already-written offset (`Range`/`Content-Range`), with at most 3 retries at 4-second intervals.
- Optional MD5 verification (enabled when a 32-character hexadecimal string is passed), computed incrementally during the download.
- On success, `esp_ota_set_boot_partition()` switches the boot partition and the device restarts; on failure, the write is abandoned and the device restarts into the old firmware.
- Hands progress/results to upper layers through a callback, which `ota_message.c` converts into XIoT events.

---

## 2. Enum definitions

### 2.1 OTA state (`ota_state`)

```c
enum {
    OTA_STATE_INIT = 0,
    OTA_STATE_IN_PROGRESS,
    OTA_STATE_SUCCESS,
    OTA_STATE_FAIL,
};
```

| State | Value | Reported by `ota.c` callback | Description |
|------|-----|--------------------|------|
| `OTA_STATE_INIT` | 0 | No | Definition retained; the current implementation never reports this state |
| `OTA_STATE_IN_PROGRESS` | 1 | Yes | Downloading; `percent` is 0~99 |
| `OTA_STATE_SUCCESS` | 2 | Yes | Verification passed and the boot partition has been switched; `percent` is fixed at 100 |
| `OTA_STATE_FAIL` | 3 | Yes | Failed; `result` gives the reason code and `percent` is the last reported value |

### 2.2 Result codes (`result`, valid only for `OTA_STATE_FAIL`)

```c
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
```

| Result code | Value | Produced by `ota.c` | Trigger condition |
|--------|-----|-----------------|----------|
| `OTA_STATE_RESULT_SUCCESS` | 0 | No | `result` is always passed as 0 on success |
| `OTA_STATE_RESULT_DOWNLOAD_FAILED` | 1 | Yes | `hal_http_download()` still fails after retries, or `esp_ota_write()` fails (`_err` set to 1) |
| `OTA_STATE_RESULT_VERFICATION_FAILED` | 2 | Yes | MD5 does not match the value delivered by the cloud |
| `OTA_STATE_RESULT_UPDATE_FAILED` | 3 | No | Definition retained |
| `OTA_STATE_RESULT_WRONG_DID` | 4 | No | Definition retained (did validation is done in `cloud.c`) |
| `OTA_STATE_RESULT_WRITE_FLASH_FAILED` | 5 | Yes | `esp_ota_end()` or `esp_ota_set_boot_partition()` returns an error |
| `OTA_STATE_RESULT_VERSOIN_VERFICATION_FAILED` | 6 | Yes | The URL received by `ota_start()` is `NULL` |
| `OTA_STATE_RESULT_DUPLICATE_KEY` | 16 | No | Definition retained |
| `OTA_STATE_RESULT_RECORD_TIMEOUT` | 17 | No | Definition retained |
| `OTA_STATE_RESULT_INVAILD_PARAMS` | 241 | No | Definition retained |

> The misspellings `VERFICATION`, `VERSOIN`, and `INVAILD` in the enum names match the header file; do not correct them when referencing.

### 2.3 Upgrade type (`ota_type_t`)

```c
typedef enum {
    OTA_TYPE_NONE = 0,
    OTA_TYPE_MODULE,
    OTA_TYPE_MCU,
} ota_type_t;
```

This enum only indicates "who is currently being upgraded". It is maintained by `ota_active_type_set()` as a mutual-exclusion flag between module upgrades and MCU upgrades, and does not affect the download behavior of `ota.c`.

---

## 3. Public API

The following signatures are identical, character for character, to `main/ota/ota.h`:

```c
typedef void (*ota_cb_t)(void *usr_data, int ota_state, int result, int percent);

void ota_start(const char *url, ota_cb_t cb, char *md5, void *usr_data);

ota_type_t ota_active_type_get(void);
void ota_active_type_set(ota_type_t type);

void *ota_thread_handle_get(void);
```

### 3.1 `ota_start()`

| Item | Description |
|------|------|
| Purpose | Starts a module OTA, creating a dedicated task to perform the download and partition writes |
| Parameter `url` | Firmware download address, saved internally with `strdup`; passing `NULL` goes straight into the failure branch (result code 6) |
| Parameter `cb` | State callback, see 3.4; if `NULL` is passed, triggering the callback inside the task crashes with a null-pointer dereference, so it must be provided |
| Parameter `md5` | 32-character hexadecimal MD5 string; if `NULL` or its length is not 32, verification is skipped and `Invalid MD5 format, skipping verification` is printed |
| Parameter `usr_data` | Passed through to the callback unchanged |
| Return | No return value (`void`) |
| Single-instance constraint | If `_ota_thread` is non-NULL, a further call **returns immediately** without reporting an error |

Task creation parameters (`ota.c`): task name `"ota"`, stack 4 KB, priority **14**, `tskNO_AFFINITY`, stack memory `MALLOC_CAP_INTERNAL`.

### 3.2 `ota_active_type_get()` / `ota_active_type_set()`

Read and write the global variable `_g_ota_action_type` (initial value `OTA_TYPE_NONE`), with no locking and no task protection. `cloud.c` uses it for concurrency mutual-exclusion checks, `ota_message.c` resets it to `OTA_TYPE_NONE` when reporting success/failure, and `protocol.c` sets it to `OTA_TYPE_MCU` when negotiating an MCU upgrade.

### 3.3 `ota_thread_handle_get()`

Returns the OTA task's `TaskHandle_t` (`void *`). There are no call sites in the current code tree; it exists only for external debugging/monitoring.

### 3.4 Callback convention

```c
typedef void (*ota_cb_t)(void *usr_data, int ota_state, int result, int percent);
```

| Parameter | Meaning |
|------|------|
| `usr_data` | The pointer passed to `ota_start()` |
| `ota_state` | `OTA_STATE_IN_PROGRESS` / `OTA_STATE_SUCCESS` / `OTA_STATE_FAIL` |
| `result` | Failure reason code; always 0 for `IN_PROGRESS` and `SUCCESS` |
| `percent` | `IN_PROGRESS`: 0~99; `SUCCESS`: 100; `FAIL`: the last progress value |

Progress callback rule: a callback fires only when the integer result of `_download_size * 100 / _img_size` differs from the last reported value by **≥ 5**; when the computed value reaches 100 it is reported as **99**, so 100 only appears in `OTA_STATE_SUCCESS`.

---

## 4. HTTP download flow

### 4.1 Execution order

```text
ota_start(url, cb, md5, usr_data)
    ├── _ota_thread non-NULL → return immediately
    ├── strdup(url), strdup(md5) (32-char only), reset _err/_img_size/_download_size/_percent
    └── create "ota" task (4KB / priority 14 / internal RAM)
            └── ota_thread()
                ├── part = esp_ota_get_next_update_partition(NULL)   // assert non-NULL
                ├── esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &handle)  // assert success
                ├── hal_http_download(url, 0, -1, -1, ota_recv_cb, handle)
                │     └── ota_recv_cb(): take content_length from first chunk → esp_ota_write → md5_update → progress
                ├── download failed: at most 3 retries (interval 4000 ms,
                │     hal_http_download(url, 0, _download_size, _img_size, ...))
                ├── failure/flash write error → esp_ota_abort(handle) → result=1
                ├── success → verify_md5_checksum()
                │     ├── mismatch → esp_ota_abort(handle) → result=2
                │     └── match/skip → esp_ota_end(handle) → esp_ota_set_boot_partition(part)
                └── ret==0 → cb(SUCCESS, 0, 100) / otherwise cb(FAIL, result, _percent)
                      → vTaskDelay(3000) → board_enable(false) → esp_restart()
```

### 4.2 Receive callback `ota_recv_cb()`

- On the first callback (`_img_size == 0`), records `content_length` as the whole-package size and clears `_download_size` and `_percent`; if `_expected_md5` is already available, calls `mbedtls_md5_init()` + `mbedtls_md5_starts()` at this point.
- For each chunk, calls `esp_ota_write(handle, buf, len)`; on failure prints `esp_ota_write offset(%d) len(%d) fail`, sets `_err = 1` and returns `-1` to terminate the download (the subsequent retry condition `!_err` then no longer holds).
- When MD5 is enabled, calls `mbedtls_md5_update()` in sync; after `_download_size` is accumulated, reports progress at a 5% granularity.

### 4.3 Retry and resume

```c
int retry_cnt = 0;
while (!_err && (ret != 0) && (_img_size > 0) && (_download_size < _img_size)) {
    ++ retry_cnt;
    if (retry_cnt >= 4) break;
    vTaskDelay(pdMS_TO_TICKS(4000));
    ret = hal_http_download(_url, 0, _download_size, _img_size, ota_recv_cb, (void *)handle);
}
```

- The first request carries no offset (`offset = -1`); on retries, `_download_size` is used as the start offset and `_img_size` as the expected total length.
- When `offset >= 0`, `hal_http_download()` requires the response header to contain `Content-Range` with a start value equal to the requested offset, and requires `Content-Length + offset == size`; otherwise it returns failure directly.
- When `retry_cnt` reaches 4 the loop exits, i.e. **at most 3 retries** (4 download attempts in total).
- Once the whole package has been downloaded (`_download_size >= _img_size`), no further retries occur.
- If the very first request fails (no data received yet, `_img_size` still 0), the retry condition does not hold, so **no retry occurs** and the failure is handled as a download failure.

### 4.4 MD5 verification

- Decided in `ota_start()`: only when `md5` is non-NULL and `strlen(md5) == 32` is it `strdup`ed into `_expected_md5`; otherwise `Invalid MD5 format, skipping verification` is printed and verification is skipped.
- Verification function `verify_md5_checksum()`: if uninitialized or no expected value exists, prints `MD5 verification skipped (no expected MD5)` and returns 0 (treated as passed); otherwise, after `mbedtls_md5_finish()`, converts the digest to a lowercase hexadecimal string and compares it with `strcasecmp()` (case-insensitive).
- The log prints both `Expected MD5` and `Calculated MD5`; on mismatch it logs `MD5 verification failed` and returns -1, and the flow takes `esp_ota_abort()` + result code 2.

---

## 5. A/B partitions and switching

### 5.1 Partition table

`partitions.csv` (`CONFIG_PARTITION_TABLE_CUSTOM=y`, `CONFIG_PARTITION_TABLE_FILENAME="partitions.csv"`, table offset `0x8000`):

| Name | Type / subtype | Offset | Size |
|------|--------------|------|------|
| `nvs` | data / nvs | `0x9000` | 80 KB |
| `otadata` | data / ota | `0x1d000` | 8 KB |
| `phy_init` | data / phy | `0x1f000` | 4 KB |
| `ota_0` | app / ota_0 | `0x20000` | 4 MB |
| `ota_1` | app / ota_1 | `0x420000` | 4 MB |
| `voice` | data / spiffs | automatic | 3 MB |
| `model` | data / spiffs | automatic | 3 MB |
| `mcu` | data / spiffs | automatic | 1 MB |

On 16 MB Flash, `ota_0` and `ota_1` are 4 MB each and serve as A/B slots for each other; `otadata` records the current boot slot and the OTA sequence number.

### 5.2 `esp_ota_*` interfaces used

| Interface | Call site | Purpose |
|------|----------|------|
| `esp_ota_get_next_update_partition(NULL)` | `ota_thread()` entry | Gets the "next writable" partition (the other half of the current boot slot); `assert` triggers when it returns `NULL` |
| `esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &handle)` | `ota_thread()` | Initializes the target partition and creates a write handle; `OTA_WITH_SEQUENTIAL_WRITES` means sectors are erased in order as data is written (the whole region is not pre-erased); `assert` triggers when it returns an error |
| `esp_ota_write(handle, buf, len)` | `ota_recv_cb()` | Writes each chunk to flash; a failure sets `_err` and interrupts the download, with final result code 1 |
| `esp_ota_end(handle)` | After verification passes | Finishes writing and validates the image; failure → result code 5 |
| `esp_ota_set_boot_partition(part)` | After `esp_ota_end()` succeeds | Updates `otadata` so the next boot enters the new partition; failure → result code 5 |
| `esp_ota_abort(handle)` | Download failure / MD5 failure | Aborts this write; the target partition content is discarded and `otadata` remains unchanged |

Key points:

1. **Success requires all four conditions at once: "download complete + MD5 passed + `esp_ota_end()` succeeded + `esp_ota_set_boot_partition()` succeeded"**. Then the callback reports 100% and the device restarts into the new firmware.
2. There is no space or version pre-check before `esp_ota_begin()`; whether the image fits the partition is only determined by `esp_ota_end()`.
3. Writing uses sequential writes (`OTA_WITH_SEQUENTIAL_WRITES`), so overwriting an already-written offset is not supported.
4. Both `ota_0` and `ota_1` are 4 MB. The code performs no size pre-check before writing: when the firmware exceeds the partition capacity, an error usually appears during the `esp_ota_write()` stage (result code 1) or the image may be rejected by `esp_ota_end()` (result code 5); either way the upgrade is abandoned and the device restarts into the old firmware.

---

## 6. Progress and event reporting (XIoT integration)

### 6.1 Reporting entry point

`cloud_ota_state_report()` in `main/xiot_cloud/ota_message.c` is exactly the callback implementation passed to `ota_start()`:

```c
void cloud_ota_state_report(void *usr_dat, int ota_state, int result, int percent);
```

- It always builds two parameters: `args[0]` is `SRV_OTA_PROP_DID_ID` (string, from `did_get()`, falling back to the placeholder string `"@@@@@@@@"` when empty), and `args[1]` is the result field that varies with the state.
- The event message is created by `xiot_event_occurred_message_create(id, did_get(), SRV_OTA_ID, eiid, args, 2)`, sent with `xcp_client_send()`, and then `cJSON_Delete()` is called.
- `usr_dat` is currently unused; all callers pass `NULL`.

### 6.2 State-to-event mapping

| `ota_state` | `eiid` | Property carried | Value source |
|-------------|--------|----------|--------|
| `OTA_STATE_IN_PROGRESS (1)` | `SRV_OTA_EVT_UPDATE_PROGRESS_ID (3)` | `SRV_OTA_PROP_PROGRESS_ID (2)`, u8 | `percent` |
| `OTA_STATE_SUCCESS (2)` | `SRV_OTA_EVT_UPDATE_SUCCESS_ID (1)` | `SRV_OTA_PROP_FIRE_VERSION_ID (5)`, string | `g_ota_firm_ver` (the target version saved by `ac_check_ota()`; that function currently has no call site, so this may actually be `NULL`, see 8.1) |
| `OTA_STATE_FAIL (3)` | `SRV_OTA_EVT_UPDATE_FIALED_ID (2)` | `SRV_OTA_PROP_CODE_ID (8)`, u8 | `result` |
| Others | Not reported | — | `default: return` |

Before reporting `OTA_STATE_FAIL` and `OTA_STATE_SUCCESS`, `ota_active_type_set(OTA_TYPE_NONE)` is executed to release the mutual-exclusion flag.

### 6.3 Property model IDs (`main/xiot_cloud/object_model.h`)

| Name | Value | Description |
|------|-----|------|
| `SRV_OTA_ID` | 5 | OTA service siid |
| `SRV_OTA_ACT_UPDATE_FIRE_ID` | 1 | Upgrade action aiid (the only action) |
| `SRV_OTA_EVT_UPDATE_SUCCESS_ID` | 1 | Upgrade success event |
| `SRV_OTA_EVT_UPDATE_FIALED_ID` | 2 | Upgrade failure event (macro name spelled as-is) |
| `SRV_OTA_EVT_UPDATE_PROGRESS_ID` | 3 | Upgrade progress event |
| `SRV_OTA_PROP_PROGRESS_ID` | 2 | Progress percentage |
| `SRV_OTA_PROP_MD5_ID` | 3 | Firmware MD5 |
| `SRV_OTA_PROP_SHA256_ID` | 4 | Firmware SHA256 |
| `SRV_OTA_PROP_FIRE_VERSION_ID` | 5 | Target firmware version |
| `SRV_OTA_PROP_FIRE_URL_ID` | 6 | Firmware download address |
| `SRV_OTA_PROP_FIRE_INFO_ID` | 7 | Firmware information combination property |
| `SRV_OTA_PROP_CODE_ID` | 8 | Failure error code |
| `SRV_OTA_PROP_FIRE_TYPE_ID` | 9 | Firmware type string |
| `SRV_OTA_PROP_FILE_SIZE_ID` | 10 | Firmware size in bytes (int32) |
| `SRV_OTA_PROP_DID_ID` | 11 | Target device did |

Firmware type values (`strcasecmp`, case-insensitive): `"Firmware"` (`SRV_OTA_POPR_FIRMWARE_TYPE_MODEL_STRING`) means module firmware, while `"MCU-Firmware"` (`SRV_OTA_POPR_FIRMWARE_TYPE_MCU_STRING`) and any other value mean MCU firmware.

---

## 7. Failure handling and rollback semantics

### 7.1 Handling paths

| Failure point | Data written | `result` | Follow-up action |
|--------|-----------|----------|----------|
| Empty URL | `esp_ota_begin()` done but no data written | 6 | `esp_ota_abort()` is not called; restart after 3 seconds |
| Download retries exhausted / `esp_ota_write()` failed | Partially written | 1 | `esp_ota_abort()` → restart after 3 seconds |
| MD5 mismatch | Fully written | 2 | `esp_ota_abort()` → restart after 3 seconds |
| `esp_ota_end()` failed | Fully written | 5 | No `abort`; restart after 3 seconds |
| `esp_ota_set_boot_partition()` failed | Fully written and image valid | 5 | Restart after 3 seconds |

Regardless of success or failure, `vTaskDelay(pdMS_TO_TICKS(3000))` → `board_enable(false)` → `esp_restart()` is always executed. On success the restart enters the new partition; on failure `otadata` is unchanged and the device still boots the old firmware from the original partition.

### 7.2 No bootloader-level rollback

- In `sdkconfig.defaults`, both `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` and `CONFIG_APP_ROLLBACK_ENABLE` are **disabled**, and the code never calls `esp_ota_mark_app_valid_cancel_rollback()` / `esp_ota_mark_app_invalid_rollback_and_reboot()`.
- Therefore, once the new firmware has been selected by `esp_ota_set_boot_partition()`, a crash or malfunction after boot **will not automatically roll back** to the old partition: recovery is only possible by delivering the old version again from the cloud or by flashing over UART.
- In failure scenarios, "rollback" actually means: the data was never committed (`otadata` unchanged) → the old firmware keeps running.

### 7.3 Resource cleanup

The task calls `esp_restart()` directly in the success/failure branches, so the `free(_expected_md5)`, `mbedtls_md5_free()`, `free(_url)`, `_ota_thread = NULL`, and `vTaskDeleteWithCaps(NULL)` at the end of `ota.c` are in practice **never executed**; the device reclaims these resources by rebooting. If the code is later changed not to restart, the release logic must be added.

---

## 8. Actual call sites

The business call sites matched by `grep -rn "ota_" main/` are listed below (all references in `main/` other than the definitions):

| File | Function | Call |
|------|------|------|
| `main/xiot_cloud/cloud.c` | `_action_out()` | `ota_active_type_get()` for duplicate detection and rejection description; `ota_active_type_set(OTA_TYPE_MODULE)`; `ota_start(ota_param.url, cloud_ota_state_report, ota_param.md5, NULL)` |
| `main/xiot_cloud/ota_message.c` | `cloud_ota_state_report()` | `ota_active_type_set(OTA_TYPE_NONE)` on success/failure |
| `main/xiot_cloud/ota_message.c` | `ac_check_ota()` | Legacy interface that parses version/MD5/URL; **no call site in the current code tree** |
| `main/uart_protocol/protocol.c` | `protocol_read_ota_start()` | `ota_active_type_set(OTA_TYPE_MCU)` |
| `main/uart_protocol/xmodem_ota.c` | `protocol_write_ota_start_rsp()` | After receiving `0x8801`, only logs and calls `heap_caps_free(user_data)` |
| `main/uart_protocol/xmodem_ota.c` | `xmodem_file_transmit_thread()` | Progress `IN_PROGRESS`, success `SUCCESS`, abort `FAIL` + `WRITE_FLASH_FAILED` |
| `main/uart_protocol/xmodem_ota.c` | `xmodem_serial_net_xmodem_thread()` | Abort `FAIL` + `WRITE_FLASH_FAILED`, progress, success, failure (repeat report at the end) |
| `main/uart_protocol/xmodem_ota.c` | `xmodem_fireware_download_cb()` | Download failure `DOWNLOAD_FAILED` + reset type; CRC32 failure `VERFICATION_FAILED` + reset type; on success `xmodem_ota_start_at_protocol(param)` |
| `main/ota/ota.c` | `ota_start()` / `ota_thread()` | Definition and implementation; `ota_thread_handle_get()` has no call site |

### 8.1 Cloud trigger chain (module firmware)

1. `_action_out()` validates `siid == SRV_OTA_ID` and takes out `SRV_OTA_PROP_FIRE_INFO_ID` (combination) and `SRV_OTA_PROP_DID_ID` (string); if either is missing, `status = -1`.
2. When `strcmp(v_did->s, did_get())` differs, returns the description `"did not match"`.
3. `xiot_check_ota_message()` parses the combination property into `xiot_ota_param_t`; on failure returns the description `"check ota message error"`.
4. `strcasecmp(ota_param.type, "Firmware") == 0` identifies module firmware; otherwise the MCU firmware branch is taken.
5. If the mutual-exclusion check `ota_active_type_get() != OTA_TYPE_NONE` holds, the request is rejected, with descriptions `"模组OTA中，请稍后..."` ("module OTA in progress, please try again later") / `"MCU OTA中，请稍后..."` ("MCU OTA in progress, please try again later") respectively.
6. After `ota_active_type_set(OTA_TYPE_MODULE)`, calls `ota_start(ota_param.url, cloud_ota_state_report, ota_param.md5, NULL)`.

The success event from `cloud_ota_state_report` uses the file-static variable `g_ota_firm_ver` as the version number, and that variable is only written by `strdup` inside `ac_check_ota()`; the current action flow instead uses `xiot_check_ota_message()` to parse parameters, and `ac_check_ota()` has **no call site at all** in the code tree, so the version field in the success event is actually `NULL` (this defect only affects the reported content, not the upgrade itself).

---

## 9. Configuration items

### 9.1 Kconfig

There is **no dedicated Kconfig option for module OTA** in the current tree. The only compile-time configuration related to upgrades is:

| Configuration | Location | Relationship to OTA |
|------|------|--------------|
| `CONFIG_PARTITION_TABLE_CUSTOM` / `CONFIG_PARTITION_TABLE_FILENAME` / `CONFIG_PARTITION_TABLE_OFFSET` | `sdkconfig.defaults` | Determines whether the custom A/B partition table is used (`partitions.csv`, offset `0x8000`) |
| `CONFIG_PARTITION_TABLE_MD5` | `sdkconfig.defaults` | Partition table carries an MD5 checksum |
| `CONFIG_JOYINSIDE_UART_BAUDRATE` | `main/Kconfig.projbuild` | Only affects the UART baud rate of the MCU pass-through upgrade (default `"115200"`); unrelated to the module's own OTA |
| `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` / `CONFIG_APP_ROLLBACK_ENABLE` | `sdkconfig.defaults` (both disabled) | Disabled means no boot rollback, see 7.2 |

Options related to `esp_https_ota` such as `CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP` do not participate in this module — `ota.c` uses `hal_http_download()` (`components/xcp_client/thirdparty/socket/hal_http.c`), not `esp_https_ota`.

### 9.2 Partition and Flash prerequisites

- 16 MB Flash, `ota_0` / `ota_1` 4 MB each, `otadata` 8 KB; if `otadata` or either app slot is missing, `esp_ota_get_next_update_partition()` returns `NULL` and `assert` triggers immediately.
- `mcu` (1 MB SPIFFS) is only used by the MCU pass-through upgrade to cache firmware; module OTA does not use it.

---

## 10. Division of labor with `MCU_OTA.md`

| Dimension | Module OTA (this document) | MCU pass-through upgrade ([MCU_OTA.md](MCU_OTA.md)) |
|------|------------------|------------------------------------------|
| Upgrade target | ESP32-S3's own firmware | External MCU firmware |
| Cloud trigger | OTA action with `type == "Firmware"` | OTA action with `type != "Firmware"` |
| Data path | HTTP → `esp_ota_write()` → flash partition | HTTP → UART (XModem) → MCU flash |
| Core implementation | `main/ota/ota.c` | `main/uart_protocol/xmodem_ota.c` + `components/xmodem/*` |
| Start marker | `ota_start()` | Module sends `0x0801`, MCU replies `0x8801`, MCU initiates `0x0802` |
| Verification | MD5 (`mbedtls`); abort on failure | CRC32 for small packages + MD5 computed during streaming for large packages; an MD5 mismatch for large packages does not change the success verdict |
| Final action | `esp_ota_set_boot_partition()` + restart | Restore AT mode, trigger a full property report after 10 seconds, no module restart |
| Result reporting | The same `cloud_ota_state_report()` | The same `cloud_ota_state_report()` |
| Mutual-exclusion flag | `OTA_TYPE_MODULE` | `OTA_TYPE_MCU` (set only when `protocol_read_ota_start()` receives `0x0802`) |

Note: the MCU upgrade path **does not go through** `ota.c`; the two only share the type enum, result codes, and reporting function in `ota.h`. Because `OTA_TYPE_MCU` on the MCU side is only set when `0x0802` arrives, during the window from "cloud has delivered → module downloads → MCU sends `0x0802`", `ota_active_type_get()` still returns `OTA_TYPE_NONE`, so in theory a second OTA action could slip in. This behavior is taken as-is in `cloud.c` / `protocol.c`; if strict mutual exclusion is required, additional locking must be added.

---

## 11. Notes

1. **Single instance**: `ota_start()` returns silently when `_ota_thread` is non-NULL; callers should check `ota_active_type_get()` first.
2. **A callback is mandatory**: `ota_start()` does not validate `cb`, and the task calls `_ota_cb(...)` directly.
3. **Progress ceiling**: download progress is only reported up to 99%; 100% appears only in the success callback.
4. **MD5 is optional**: when omitted or not 32 characters long, verification is silently skipped; in production environments it is recommended to enforce it.
5. **Restart is the only cleanup**: both success and failure restart after 3 seconds, so the callback must not perform time-consuming work or rely on subsequent cleanup code.
6. **assert risk**: when no usable OTA partition exists (`esp_ota_get_next_update_partition()` returns `NULL`) or `esp_ota_begin()` returns an error (e.g. partition erase failure, abnormal partition table), `assert(part != NULL)` / `assert(err == ESP_OK)` triggers immediately, and this also applies to release builds.
7. **Empty-URL branch**: `ota_begin()` has already executed but no `abort` is issued; recovery relies solely on the restart.
8. **No rollback**: see 7.2; always validate new firmware on canary/pilot devices.

---

## Related documents

- [MCU firmware upgrade guide](MCU_OTA.md) — UART + XModem pass-through upgrade
- [UART protocol specification](uart-protocol.md) — AT frame format and command words
- [Main application layer API](main.md) — `ota` / `xiot_cloud` / `uart_protocol` module interfaces
- [Quick start](quick-start.md) — build, flashing, and UART
- [Build and release](build-and-release.md) — partition table and firmware artifacts

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
