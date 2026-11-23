# MCU Firmware Upgrade (OTA) Guide

> English | [简体中文](../MCU_OTA.md)

## 1. Purpose

This document specifies the complete integration scheme by which the ESP32-S3 WiFi module delivers MCU firmware to an external MCU over UART, including the protocol interaction flow, frame format definitions, XMODEM transfer specification, and result reporting mechanism. It provides external integrators (MCU-side firmware engineers and solution providers) with standardized upgrade integration guidance.

## 2. Scope

| Item | Description |
|------|------|
| **Applicable module** | ESP32-S3 WiFi module (firmware already integrates the OTA + XMODEM protocol stack) |
| **Applicable target** | External MCU (directly connected to the module over UART; must implement an XMODEM-CRC receiver and the AT frame protocol) |
| **Applicable scenario** | Remote MCU firmware upgrade (cloud delivers OTA action → module downloads → delivered to MCU over UART) |
| **Out-of-scope scenario** | The module's own firmware upgrade (`type = "Firmware"`, which uses the internal HTTP OTA and does not involve UART delivery) |
| **Physical interface** | UART1 (module TX: GPIO11, RX: GPIO12), default baud rate 115200, 8N1, no flow control; when GPIO1 is pulled low, 9600 is fixed at power-on (see section 3.3) |
| **Transfer protocol** | AT frame protocol (negotiation phase) + XMODEM-CRC (transfer phase), CRC16, block size 128B or 1024B |

## 3. Integration flow

### 3.1 Overall flow

The upgrade is triggered by an **OTA action** delivered from the cloud and is divided into two phases:

1. **AT command phase**: the module and the MCU negotiate upgrade parameters through the custom AT frame protocol.
2. **XMODEM phase**: after successful negotiation, UART switches to XMODEM transfer mode and pushes the firmware block by block.

> **Important: the module selects between two completely different XMODEM transfer implementations based on firmware size** (threshold `1000000` bytes, i.e. 1 MB — note this is decimal one million, not 1 MiB):
>
> | Firmware size | Caching strategy | XMODEM block size | Data source | Transfer implementation |
> |----------|----------|---------------|--------|----------|
> | **< 1 MB** | Download the whole package to the local file `/mcu/<ver>.bin` first | 128 bytes (SOH)| Local file | `xmodem_start()` |
> | **≥ 1 MB** | Not written to disk; HTTP streams while sending | 1024 bytes (STX)| HTTP ring buffer | `xmodem_serial_net_start()` |
>
> This branch also determines: block size, block start character (SOH vs STX), whether data is written to disk, and when CRC32 and MD5 are verified. The MCU-side receive logic must **support both 128-byte SOH blocks and 1024-byte STX blocks** (distinguished by the first byte of the frame); see section 3.6 for details.

```text
   Cloud platform    Module (ESP32-S3)                            MCU
     │                        │                                   │
     │  OTA action (fw info)  │                                   │
     │───────────────────────>│                                   │
     │                        │  small: get /mcu/<ver>.bin        │
     │                        │  compute CRC32, then send 0x0801  │
     │                        │  large: send 0x0801 (no disk)     │
     │                        │                                   │
     │                        │  ① 0x0801 upgrade start notice    │
     │                        │──────────────────────────────────>│
     │                        │  ① 0x8801 response (log only)     │
     │                        │<──────────────────────────────────│
     │                        │                                   │
     │                        │  ② 0x0802 request firmware params │
     │                        │<──────────────────────────────────│
     │                        │  ② 0x8802 params + enter XMODEM   │
     │                        │──────────────────────────────────>│
     │                        │                                   │
     │                        │  ===== XMODEM transfer =====      │
     │                        │  <── 'C'(0x43) request CRC mode   │
     │                        │  ── SOH/STX data blocks ──>       │
     │                        │  <── ACK / NACK ──                │
     │                        │        ...(loop)...               │
     │                        │  ── EOT ──>                       │
     │                        │  <── ACK ──                       │
     │                        │  ============================     │
     │                        │                                   │
     │  OTA result (ok/fail)  │                                   │
     │<───────────────────────│                                   │
```

### 3.2 Cloud trigger and module-side handling

The upgrade is triggered by an **OTA action** delivered from the cloud, which the module handles in `_action_out()` (`main/xiot_cloud/cloud.c`).

#### OTA service object model

The OTA service has `siid = SRV_OTA_ID (5)`; its actions/events and properties are defined as follows (`main/xiot_cloud/object_model.h`):

| Name | ID | Description |
|------|-----|------|
| `SRV_OTA_ACT_UPDATE_FIRE_ID` | 1 | Upgrade action (the only action of this service) |
| `SRV_OTA_EVT_UPDATE_SUCCESS_ID` | 1 | Upgrade success event |
| `SRV_OTA_EVT_UPDATE_FIALED_ID` | 2 | Upgrade failure event (macro name spelled as-is as `FIALED`) |
| `SRV_OTA_EVT_UPDATE_PROGRESS_ID` | 3 | Upgrade progress event |

Sub-properties contained in the firmware information combination property `SRV_OTA_PROP_FIRE_INFO_ID (piid=7, combination)`:

| piid | Name | Type | Corresponding `xiot_ota_param_t` field |
|------|------|------|------|
| 3 | `SRV_OTA_PROP_MD5_ID` | string | `md5` |
| 4 | `SRV_OTA_PROP_SHA256_ID` | string | `sha256` |
| 5 | `SRV_OTA_PROP_FIRE_VERSION_ID` | string | `version` (used as firmware version/file name) |
| 6 | `SRV_OTA_PROP_FIRE_URL_ID` | string | `url` (download address) |
| 9 | `SRV_OTA_PROP_FIRE_TYPE_ID` | string | `type` |
| 10 | `SRV_OTA_PROP_FILE_SIZE_ID` | int32 | `fireware_size` |
| 11 | `SRV_OTA_PROP_DID_ID` | string | Target device did (used for validation) |

> In addition, `SRV_OTA_PROP_PROGRESS_ID (2, u8)`, `SRV_OTA_PROP_CODE_ID (8, u8)`, and `SRV_OTA_PROP_FIRE_INFO_ID (7, combination)` are used for result reporting and parameter parsing (see section 3.7).

Firmware type determination strings (`strcasecmp`, case-insensitive):
- `"Firmware"` → the module's own firmware (`OTA_TYPE_MODULE`);
- Anything else (e.g. `"MCU-Firmware"`) → MCU UART upgrade (`OTA_TYPE_MCU`).

#### `_action_out` handling steps

1. Validate that the action's `siid == SRV_OTA_ID`, and take out `SRV_OTA_PROP_FIRE_INFO_ID` (combination type) and `SRV_OTA_PROP_DID_ID` (string). If either is missing, `status = -1`.
2. Validate that the did matches the local `did_get()`; otherwise return `"did not match"`.
3. Call `xiot_check_ota_message()` to parse the combination property into `xiot_ota_param_t`; if any required field has the wrong type, return `"check ota message error"`.
4. **Concurrency mutual exclusion**: if `ota_active_type_get() != OTA_TYPE_NONE` (an upgrade is already in progress), reject directly. Module upgrades and MCU upgrades cannot run in parallel.
5. Determine the firmware type:
   - **Module firmware** (`type == "Firmware"`): `ota_active_type_set(OTA_TYPE_MODULE)`, then call `ota_start()` for the internal HTTP upgrade; the flow ends here.
   - **MCU firmware** (any other type): split into two paths by firmware size (see below).
6. **MCU firmware — large package (`fireware_size >= 1000000`)**: no download and no disk write. Copy the `xiot_ota_param_t` to the heap and call `xmodem_ota_start_at_protocol(param)` to send `0x0801` immediately (`crc32` is still 0 at this point; verification is done with MD5 during the transfer phase, see section 3.6).
7. **MCU firmware — small package (`fireware_size < 1000000`)**: generate the local cache path `/mcu/<version>.bin` (SPIFFS partition). Read the previous OTA parameters from KV (`JOYINSIDE_KV_MCU_OTA_PARAMS`, key `"fw_ota"`) and delete the old firmware file with `spiffs_delete_if_exist()`. `file_download_thread()` downloads the firmware **asynchronously** (dedicated thread); only a start failure returns `"MCU firmware download failed"` immediately. After the download completes, in the callback: on failure → report `OTA_STATE_FAIL` / `OTA_STATE_RESULT_DOWNLOAD_FAILED` and reset `ota_active_type`; on success → `joyinside_calculate_file_crc32()` computes the whole-package CRC32, reporting `OTA_STATE_RESULT_VERFICATION_FAILED` on failure; once CRC32 completes, call `xmodem_ota_start_at_protocol(param)` to send `0x0801`. **Regardless of package size**, the parameters of this upgrade are written to KV for persistence.
8. Reply the action execution result to the cloud via `xiot_action_result_iq_create()`.

> **Note**: the actual sending time of `0x0801` differs by package size — for large packages it is sent synchronously inside `_action_out`; for small packages it is sent in the callback of the asynchronous download thread. The MCU side should not assume that `0x0801` will arrive within a fixed delay after receiving the cloud command.

### 3.3 UART physical layer parameters

| Item | Value | Source |
|------|-----|------|
| Port | UART1 (`UART_NUM_1`) | `uart_handler.c` |
| Baud rate | `CONFIG_JOYINSIDE_UART_BAUDRATE` (default `"115200"`); fixed at 9600 when GPIO1 is low | `main/Kconfig.projbuild`, `uart_handler.c` |
| Data bits | 8 | `UART_DATA_8_BITS` |
| Parity | None | `UART_PARITY_DISABLE` |
| Stop bits | 1 | `UART_STOP_BITS_1` |
| Flow control | None | `UART_HW_FLOWCTRL_DISABLE` |
| Module TX | **GPIO11** | `UART_TX_PIN` |
| Module RX | **GPIO12** | `UART_RX_PIN` |
| RX/TX ring buffers | 1024 bytes each | `uart_driver_install` |

> **Standby baud rate**: `uart_init()` reads GPIO1 once (`UART_STANDBY_BAUD_ENABLE_IO`, pulled up by default). When GPIO1 is high, `CONFIG_JOYINSIDE_UART_BAUDRATE` is used; when low, `UART_STANDBY_BAUD_RATE` (9600) is used instead. Sampling happens only once during power-on initialization and is not switched at runtime. During integration, confirm that the MCU-side baud rate matches the module firmware's current build configuration and the GPIO1 level.

### 3.4 AT frame protocol format

The upgrade negotiation phase uses a unified AT frame format (`uart_send_frame()` / `on_frame_received()`):

```text
+--------+--------+---------+---------+----------+-----------+---------+----------+
| 0x41   | 0x54   | Version | Version | ActionID | ActionID  | Len(H)  | Len(L)   |
| 'A'    | 'T'    |  (H)    |  (L)    |   (H)    |   (L)     |         |          |
+--------+--------+---------+---------+----------+-----------+---------+----------+
| Payload (Len bytes)                                       | Checksum (1 byte)  |
+-----------------------------------------------------------+-------------------+
```

| Field | Length | Description |
|------|------|------|
| Header | 2 | Fixed `0x41 0x54` ("AT") |
| Version | 2 | Big-endian, fixed `0x0001` |
| ActionID | 2 | Big-endian, command word (see table below) |
| Length | 2 | Big-endian, number of Payload bytes |
| Payload | N | Variable, command data |
| Checksum | 1 | Low 8 bits of the sum of all preceding bytes (Header..Payload) (`sum & 0xFF`) |

- **Minimum frame length = 9 bytes** (8-byte header + 1-byte checksum, when Payload is empty).
- A single frame is at most **1024 bytes** (`PROTOCOL_MAX_SIZE`), and the Payload at most **1015 bytes** (`PROTOCOL_PAYLOAD_MAX_SIZE`, i.e. `PROTOCOL_MAX_SIZE - PROTOCOL_FRAME_OVERHEAD`); the send-side frame buffer is also 1024 bytes (`uart_cmd_t.payload[PROTOCOL_MAX_SIZE]`).
- All multi-byte integer fields are **big-endian**.

#### Receive-side parsing notes (reference for MCU-side implementations)

- Search for the `0x41 0x54` frame header by sliding through the ring buffer; once found, first verify that Version is `0x0001`, otherwise discard and re-synchronize.
- Compute the whole frame length `9 + payload_len` from Length; if fewer bytes are available, wait for more; once complete, the frame length must be **strictly equal** to that value, otherwise return `ERROR_INVALID_FRAME`.
- Once the whole frame has arrived, verify the Checksum; a mismatch returns `ERROR_CHECKSUM`.
- The receive ring buffer is 2048 bytes (`PACKET_BUFFER_SIZE = 2 * PROTOCOL_MAX_SIZE`). If the parsed frame length exceeds this limit, 9 bytes are discarded and re-synchronization begins; frames whose Payload exceeds 1015 are dropped as `ERROR_INVALID_FRAME` in `on_frame_received()`.

#### OTA-related command words

| Command word | Direction | Meaning |
|--------|------|------|
| `0x0801` `PROTOCOL_CMD_WRITE_OTA_START` | Module → MCU | Upgrade start notification (carrying firmware parameters) |
| `0x8801` `PROTOCOL_CMD_WRITE_OTA_START_RSP` | MCU → Module | Upgrade start response |
| `0x0802` `PROTOCOL_CMD_READ_OTA_START` | MCU → Module | Request firmware parameters (ready to receive) |
| `0x8802` `PROTOCOL_CMD_READ_OTA_START_RSP` | Module → MCU | Firmware parameter response (the module has already switched to XMODEM mode before this frame is sent) |

### 3.5 AT phase message details

#### `0x0801` upgrade start notification (module → MCU)

Constructed by `xmodem_ota_start_at_protocol()`. Payload structure:

| Offset | Length | Field | Description |
|------|------|------|------|
| 0 | 4 | firmware_size | Big-endian uint32, total firmware bytes |
| 4 | 1 | version_len | Version string length (`strlen`, excluding `\0`) |
| 5 | version_len | version | Version string (excluding `\0`) |
| 5+n | 4 | crc32 | Big-endian uint32, whole-package CRC32 |
| 9+n | 32 | md5 | MD5 string (fixed copy of `XMODEM_OTA_MD5_MAX_LEN = 32` bytes) |

> **Details**:
> - The `crc32` field is **0 for large packages (≥1 MB)** (CRC32 has not been computed yet when a large package sends `0x0801`), and is the whole-package CRC32 for small packages. The MCU side should not rely on this field for large packages.
> - md5 is always copied as a fixed 32 bytes (the length of an MD5 hexadecimal string).
> - This frame is sent through `uart_protocol_send()`, with `rsp_action_id = 0x8801` and a response timeout of **400 ms** (`PROTOCOL_PROP_OTA_START_RSP_TIMEOUT_MS`).

#### `0x8801` upgrade start response (MCU → module)

| Offset | Length | Field | Description |
|------|------|------|------|
| 0 | 1 | result | `0x00` allows the upgrade; non-zero means busy/rejected |

> **Key detail**: after the module receives `0x8801`, `protocol_write_ota_start_rsp()` **only prints a log and frees `user_data`; it does not enter XMODEM because of it**. What actually triggers the transfer is the subsequent `0x0802` actively sent by the MCU. Therefore:
> - An MCU reply of `0x00` means it accepts this upgrade;
> - Regardless of whether result is 0, the module does not start XMODEM at this step;
> - If `0x8801` is not received within 400 ms, the module treats it as a timeout (freeing the `user_data` of this `0x0801`), but **will not** abort the subsequent `0x0802` flow because of the timeout — `0x0802` is initiated by the MCU on its own.

#### `0x0802` request firmware parameters (MCU → module)

The MCU initiates this **actively** after it is ready to receive the firmware (receive buffer allocated / Flash partition erased). Payload structure:

| Offset | Length | Field | Description |
|------|------|------|------|
| 0 | 1 | version_len | Version length |
| 1 | version_len (≤31) | version | Version string (the module copies at most 31 bytes; the content does not participate in parameter selection) |

> **Note (implementation detail / pitfall)**: in the module's `protocol_read_ota_start()`, parsing is done as `memcpy(version, &data[1], version_len < XMODEM_OTA_VERSION_MAX_LEN ? version_len : XMODEM_OTA_VERSION_MAX_LEN - 1)`, i.e. at most 31 bytes are copied (`XMODEM_OTA_VERSION_MAX_LEN = 32`). The code does **not** validate whether `version_len` exceeds this frame's Payload length: if `version_len` is set too large, buffer content after the Payload is read (the receive buffer is 1015 bytes zero-initialized, so it does not read beyond the buffer, but the data is invalid). In addition, this local `version` variable is only used for the copy and **does not participate in parameter matching** — the module unconditionally reads the most recently saved parameters from KV. The MCU side only needs to make `version_len` equal to the actual string length; the version content does not affect the module's parameter selection.

#### `0x8802` firmware parameter response (module → MCU)

In `protocol_read_ota_start()` the module fills in the verification parameters; **on success it first switches to XMODEM mode (including flushing the RX/TX buffers) and then sends this frame with `uart_protocol_xmodem_send()`** (that interface bypasses the AT send queue and mode checks):

| Offset | Length | Field | Description |
|------|------|------|------|
| 0 | 1 | result | **`0x01` success; `0x00` failure** |
| 1 | 4 | firmware_size | Big-endian uint32 |
| 5 | 1 | version_len | Version length (`strlen(version)`) |
| 6 | n | version | Version string |
| 6+n | 4 | crc32 | Big-endian uint32 |
| 10+n | 32 | md5 | MD5 string (fixed copy of 32 bytes) |

> **The result semantics are the opposite of `0x8801`**: here `0x01` means success. On failure the module returns only 1 byte with `result = 0x00` and no further fields (`send_offset = 1`).

Handling logic highlights (`protocol_read_ota_start()`):

1. Failing to read parameters from KV → reply `result = 0x00`.
2. `ota_active_type_set(OTA_TYPE_MCU)` marks entry into an MCU upgrade.
3. **CRC32 re-computation applies only to small packages**: only `if (fireware_size < 1000*1000)` is `joyinside_calculate_file_crc32()` called again; large packages are not recomputed (the value from KV is reused, usually 0, with MD5 providing the verification).
4. Enter the corresponding XMODEM mode by firmware size:
   - `>= 1000*1000` → `uart_enter_xmodem_1k_mode(url, md5)` (1K streaming over HTTP);
   - `< 1000*1000` → `uart_enter_xmodem_mode(fireware_path, fireware_size)` (128 bytes, local file).
5. Failure to enter XMODEM (e.g. failing to open the file, failing to start the thread) → reply `result = 0x00` and do not enter XMODEM.

> **Side effects of entering XMODEM**: `uart_enter_xmodem_mode` / `uart_enter_xmodem_1k_mode` first call `uart_wait_tx_done` + `uart_flush` + `uart_flush_input` to clear the RX/TX buffers, then switch the UART mode to `UART_PROTOCOL_MODE_XMODEM(_NET)`. After the switch: AT frame transmission (`uart_protocol_raw_send` / `uart_transceiver_send`) is rejected, and the receive main loop `uart_recvive_task` no longer parses AT frames, yielding to the dedicated XMODEM transfer thread.

### 3.6 XMODEM transfer phase

The module acts as the **transmitter** and the MCU as the **receiver**. **XMODEM-CRC** (CRC16) is used. The block size is determined by firmware size (see section 3.1). The CRC algorithm is CRC-16/XMODEM: polynomial `0x1021`, initial value `0x0000`, no input/output reflection, no final XOR (`xmodem_calculate_crc()`).

#### Control characters

| Name | Value | Description |
|------|-----|------|
| SOH | `0x01` | Start of a **128-byte** data block (small-package mode) |
| STX | `0x02` | Start of a **1024-byte** data block (large-package/1K mode) |
| EOT | `0x04` | End of transfer |
| ACK | `0x06` | Received correctly |
| NACK | `0x15` | Receive error; retransmission required |
| ETB | `0x17` | End of transfer block (not actively used by the current flow) |
| CAN | `0x18` | Cancel the transfer |
| CTRL_Z | `0x1A` | Padding byte (pads when the current block is short of a full block) |
| 'C' / CRC16 | `0x43` | Receiver requests CRC mode |

#### Data block format

**128-byte block (SOH, small package) = 133 bytes:**

```text
+-----+------+-----------+------------------+---------+---------+
| SOH | ID   | 255 - ID  | Data (128 bytes)  | CRC(H)  | CRC(L)  |
| 0x01|      |           |                  |         |         |
+-----+------+-----------+------------------+---------+---------+
```

**1024-byte block (STX, large package) = 1029 bytes:**

```text
+-----+------+-----------+------------------+---------+---------+
| STX | ID   | 255 - ID  | Data (1024 bytes) | CRC(H)  | CRC(L)  |
| 0x02|      |           |                  |         |         |
+-----+------+-----------+------------------+---------+---------+
```

| Field | Length | Description |
|------|------|------|
| Start character | 1 | `SOH(0x01)` for small packages, `STX(0x02)` for large packages |
| ID | 1 | Block sequence number, starting at 1, **wrapping back to 0x01** after 0xFF (0 is not used) |
| ~ID | 1 | One's complement of the block sequence number; the module computes it as `0xFF - ID` |
| Data | 128 or 1024 | Firmware data; padded with `0x1A` (`CTRL_Z`) when short of a full block |
| CRC | 2 | CRC16, **big-endian** (high byte first, then low byte) |

> **Padding and whole-package alignment (important)**:
>
> - **The padding byte is `0x1A` (`CTRL_Z`), not `0xFF`**. Both data source callbacks (`xmodem_get_fireware_data()`, `xmodem_serial_net_get_data()`) pad the current block with `memset(buffer + copied, 0x1A, buffer_size - copied)`; when a file read goes past the end, the whole block is `0x1A`.
> - **Small package (128B, local file)**: `xmodem_start()` computes `ota_file_size = fireware_size + XMODEM_BLOCK_SIZE - (fireware_size % XMODEM_BLOCK_SIZE)`, where `XMODEM_BLOCK_SIZE` is **1024** (not 128). The total transfer length is therefore rounded up to a 1024 granularity, and **even when `fireware_size % 1024 == 0` an extra 1024 bytes are added**; the data is then sent as 128-byte blocks.
> - **Large package (1K, HTTP)**: when `content_len % 1024 == 0`, `padded_size = content_len`; otherwise `padded_size = content_len + 1024 - content_len % 1024` (an exact multiple does **not** add an extra block).
> - In either mode, the **total number of bytes the MCU receives is a multiple of the block size** and may exceed the real firmware size; the MCU side should truncate according to the `firmware_size` in `0x8802` and discard the extra `0x1A` padding bytes.

#### MCU-side interaction steps

1. After receiving `0x8802` (`result = 0x01`), the MCU periodically sends `'C'` (0x43) to the module, requesting to start in CRC mode.
2. After the module receives `'C'`, it starts sending data blocks one by one (SOH/128B for small packages, STX/1024B for large packages).
3. For each data block received, the MCU verifies the start character, block sequence number, sequence complement, and CRC16:
   - Reply `ACK` (0x06) when correct, and the module advances to the next block;
   - Reply `NACK` (0x15) when incorrect, and the module **retransmits the current block** (see the retry mechanism).
4. After all data blocks have been sent (`payload_pos >= payload_size`), the module sends `EOT` (0x04).
5. The MCU replies `ACK` to confirm, and the module enters `COMPLETE`, completing the transfer.

> **Module state machine details** (`xmodem_transmit_process()`):
> - In the wait-for-`'C'` stage, only the byte `0x43` is accepted; other bytes are ignored.
> - In the wait-for-ACK stage: receiving `ACK` advances; receiving `NACK` switches to retransmission; **other bytes are ignored** (logged and waiting continues) and are not misjudged as a failure.
> - Sequence wraparound: after `packet_id == 0xFF` the next one is `0x01`.

#### Timeouts and retries (module side)

| Parameter | Macro | Value |
|------|-----|-----|
| Wait for `'C'` / single-block write window | `WRITE_BLOCK_TIMEOUT` | 60000 ms |
| Wait for ACK timeout | `TRANSFER_ACK_TIMEOUT` | 6000 ms |
| Wait for EOT ACK timeout | `TRANSFER_EOT_TIMEOUT` | 10000 ms |
| Maximum retries per block | `WRITE_BLOCK_MAX_RETRIES` | 5 (macro value, see below) |

- A single block enters `WRITE_BLOCK_FAILED` after an ACK timeout or a `NACK`; `write_block_retries` is incremented and the block retransmitted. The condition is `write_block_retries > WRITE_BLOCK_MAX_RETRIES` (i.e. `> 5`), so **at most 6 retransmissions** (macro value 5) occur before entering `ABOUT_TRANSFER`.
- On entering `ABOUT_TRANSFER`, the module sends `CAN` (0x18) to abort the transfer and reports the upgrade failure to the cloud.
- An EOT response timeout (10s) also transitions to `ABOUT_TRANSFER` and aborts.

#### Data sources and integrity verification in the two modes

**Small-package mode (128B, local file)**:
- Data is provided by `xmodem_get_fireware_data()` from the local file via `lseek + read`, and the tail is padded with `0x1A` (the whole block is `0x1A` when the file read goes past the end).
- Integrity relies on the **CRC32 computed at download time / during the `0x0802` phase** (already delivered to the MCU in `0x0801`/`0x8802`).
- No MD5 verification is performed during the transfer itself; it is recommended that the MCU side perform a second whole-package check with CRC32 (or MD5).

**Large-package mode (1K, HTTP streaming)**:
- The HTTP download thread `hal_http_download` → `http_download_recv_cb` writes into a 16 KB ring buffer; the XMODEM thread `xmodem_serial_net_get_data` takes data from the buffer and computes MD5 while sending.
- `content_length` is determined by the first HTTP callback; the XMODEM thread waits at most **30s**; on timeout/error it aborts.
- HTTP failures are retried automatically, at most `XMODEM_HTTP_MAX_RETRY = 8` times with a 4000 ms interval, supporting resume (with `offset`).
- After the transfer completes, `xmodem_verify_md5_checksum()` compares the **MD5 computed while streaming** with the cloud MD5 (`strcasecmp`). Note: an MD5 mismatch only prints an error log and **does not change** `transmit_success` — as long as the XMODEM state machine reaches `COMPLETE`, the transfer is reported as successful. Whole-package correctness still ultimately depends on MCU-side verification.

### 3.7 Upgrade result reporting

The module reports to the cloud via `cloud_ota_state_report(usr, state, result, percent)` as OTA events (`siid = SRV_OTA_ID`); each event always carries `SRV_OTA_PROP_DID_ID` plus one result field:

| State (`ota_state`) | eiid | Field carried | Trigger condition |
|--------------------|------|----------|----------|
| `OTA_STATE_IN_PROGRESS (1)` | `SRV_OTA_EVT_UPDATE_PROGRESS_ID (3)` | `SRV_OTA_PROP_PROGRESS_ID`(u8, percentage) | During the transfer |
| `OTA_STATE_SUCCESS (2)` | `SRV_OTA_EVT_UPDATE_SUCCESS_ID (1)` | `SRV_OTA_PROP_FIRE_VERSION_ID`(string, new version) | State machine `COMPLETE` |
| `OTA_STATE_FAIL (3)` | `SRV_OTA_EVT_UPDATE_FIALED_ID (2)` | `SRV_OTA_PROP_CODE_ID`(u8, error code) | State machine `ABOUT_TRANSFER` / various failures |

Progress reporting details:
- Reported only once per **≥ 5%** change. Small packages (local file) clamp the computed value to 99 before reporting, so `IN_PROGRESS` is at most 99%; large packages (HTTP streaming) **report 100 once** as `IN_PROGRESS` when the computed value reaches 100 (followed by another 100 in `SUCCESS`), and the internal recorded value is written back as 99 to avoid duplicate reporting.
- Small packages compute the ratio from the file read pointer `lseek(...,SEEK_CUR)`; large packages compute it as `download_size / img_size`.

Failure error codes:

| Scenario | Error code |
|------|--------|
| Download failure | `OTA_STATE_RESULT_DOWNLOAD_FAILED (1)` |
| CRC32 verification failure | `OTA_STATE_RESULT_VERFICATION_FAILED (2)` |
| XMODEM transfer aborted | `OTA_STATE_RESULT_WRITE_FLASH_FAILED (5)` |

- When reporting `OTA_STATE_SUCCESS` / `OTA_STATE_FAIL`, `ota_active_type_set(OTA_TYPE_NONE)` is executed to release the OTA mutual exclusion.
- **Cleanup after the transfer thread exits**: exit XMODEM mode (`uart_exit_xmodem_mode` / `uart_exit_xmodem_net_mode`) and restore AT communication; report the success/failure event; after `vTaskDelay(pdMS_TO_TICKS(10000))`, call `reset_req_notify_all_timeout(10)` (single argument, in seconds) to trigger one full property report (about 10 seconds after the upgrade ends).

### 3.8 KV persistence, resume, and re-entry

`JOYINSIDE_KV_MCU_OTA_PARAMS` (`"fw_ota"`) stores the most recent `xiot_ota_param_t` (url/version/md5/sha256/type/fireware_path/crc32/fireware_size). Its purposes:

- **File cleanup**: before a new small-package upgrade starts, the previously recorded `.bin` cache file is deleted.
- **MCU-initiated reconnect/re-entry**: when the MCU sends `0x0802` to request firmware parameters, the module **reads the parameters back from KV** in `protocol_read_ota_start()`, rebuilds the `0x8802` response from them, and enters XMODEM. Therefore, even if the module restarts, as long as the KV parameters (and, for small packages, the firmware file) are still present, the MCU side can still re-initiate the XMODEM transfer through `0x0802`.
- **CRC32 re-computation in the `0x0802` phase**: only recomputed for small packages (`< 1MB`).

## 4. Notes

### 4.1 Compatibility requirements

1. **Support both block types**: distinguish `SOH(0x01)/128B` from `STX(0x02)/1024B` by the first frame byte; both use CRC16, big-endian, and `0x1A` padding. The receiver must handle both block sizes.
2. **Large-package CRC32 is 0**: when parsing `0x0801`, validate the firmware size/version/MD5; for large packages the CRC32 field may be 0 and **must not be used to reject the upgrade**.
3. Note that block sequence numbers wrap from `0xFF` to `0x01` (0 is not used).

### 4.2 Timing and timeouts

1. Within **400 ms** of receiving `0x0801`, respond via `0x8801` (`result = 0x00` means accept).
2. The sending time of `0x0801` differs by package size (synchronous for large packages, asynchronous callback for small packages); **do not assume a fixed delay**.
3. After receiving `0x8802`, immediately enter the XMODEM receive flow and periodically send `'C'` (0x43) to trigger the transfer.

### 4.3 Data integrity

1. **Truncate received data according to the `firmware_size` in `0x8802`** and discard the trailing `0x1A` padding bytes.
2. Small-package mode rounds up to a **1024**-byte granularity (not 128), and when `fireware_size % 1024 == 0` an extra 1024 bytes of padding are still added, so this boundary must be handled; large-package mode adds no extra block for an exact multiple.
3. It is recommended to perform a second whole-package integrity check with the CRC32 (small packages) or MD5 carried in `0x8802` before switching firmware and restarting.
4. **In large-package mode an MD5 mismatch does not change `transmit_success`**; final correctness is determined by MCU-side verification.

### 4.4 Mode switching and recovery

1. When entering/exiting XMODEM the module flushes the RX/TX buffers (`uart_wait_tx_done` + `uart_flush` + `uart_flush_input`); the MCU side should be aware that buffer clearing may cause byte loss.
2. During XMODEM, AT frame transmission and reception are rejected, and the receive main loop yields to the dedicated transfer thread.
3. About **10 seconds** after the upgrade ends, the module initiates a full property report; the MCU side should be able to respond normally to AT communication after recovery.

### 4.5 Distinguishing `0x8801` / `0x8802` result semantics

- `0x8801` result: `0x00` = success/accept. The module only prints a log and **does not enter XMODEM because of it**.
- `0x8802` result: **`0x01` = success** (the semantics are reversed). With `0x00` only 1 byte is returned, with no following fields.
- On receiving `0x8802`, the MCU side should use `result == 0x01` to decide whether it may enter XMODEM.

### 4.6 Concurrency mutual exclusion

- Module upgrades and MCU upgrades share the `ota_active_type` flag and are by design not allowed to run in parallel; a newly delivered OTA action from the cloud is rejected when the flag is not `OTA_TYPE_NONE`, returning `"模组OTA中，请稍后..."` ("module OTA in progress, please try again later") or `"MCU OTA中，请稍后..."` ("MCU OTA in progress, please try again later").
- **Difference in when the flag is set**: a module upgrade calls `ota_active_type_set(OTA_TYPE_MODULE)` immediately inside `_action_out()`; an MCU upgrade only sets `OTA_TYPE_MCU` when `protocol_read_ota_start()` receives the MCU's `0x0802`. Therefore, during the window from "cloud has delivered → module downloads → MCU sends `0x0802`", `ota_active_type_get()` is still `OTA_TYPE_NONE`, so in theory a second OTA action can enter. The MCU side should initiate `0x0802` as soon as possible to close this window.

## 5. Appendix

### 5.1 Terms and abbreviations

| Term | Full name / value | Description |
|------|-------------|------|
| OTA | Over-The-Air | Over-the-air firmware upgrade |
| Module | ESP32-S3 WiFi Module | The upgrade transmitter, responsible for downloading firmware from the cloud and delivering it over UART |
| MCU | Micro Controller Unit | The external microcontroller, the upgrade receiver |
| AT frame | — | Custom frame protocol used in the negotiation phase (frame header `0x41 0x54`) |
| XMODEM-CRC | — | Transfer-phase protocol, CRC16 verification, block size 128B/1024B |
| Small package | `fireware_size < 1000000` (< 1 MB) | Written to `/mcu/<ver>.bin` first, 128-byte SOH blocks, local file as data source |
| Large package | `fireware_size >= 1000000` (≥ 1 MB) | Not written to disk, 1024-byte STX blocks, HTTP streaming |
| SOH / STX | `0x01` / `0x02` | Start characters of 128B / 1024B data blocks |
| siid / aiid / eiid / piid | — | Service / action / event / property IDs of the cloud object model |
| KV | Key-Value Store | Parameter persistence store (`JOYINSIDE_KV_MCU_OTA_PARAMS`, key `"fw_ota"`) |

### 5.2 Command word and control character quick reference

**AT phase command words:**

| Command word | Name | Direction | Key points |
|--------|------|------|--------|
| `0x0801` | `WRITE_OTA_START` | Module → MCU | Upgrade start notification carrying firmware parameters; waits 400 ms for a `0x8801` response |
| `0x8801` | `WRITE_OTA_START_RSP` | MCU → Module | Upgrade start response; `result=0x00` means accept; the module only logs it and does not enter XMODEM because of it |
| `0x0802` | `READ_OTA_START` | MCU → Module | The MCU actively requests firmware parameters once ready |
| `0x8802` | `READ_OTA_START_RSP` | Module → MCU | Parameter response; `result=0x01` means success; the module has already switched to XMODEM mode before this frame is sent |

**XMODEM control characters:**

| Name | Value | Meaning |
|------|-----|------|
| SOH | `0x01` | Start of a 128-byte data block (small package) |
| STX | `0x02` | Start of a 1024-byte data block (large package) |
| EOT | `0x04` | End of transfer |
| ACK | `0x06` | Received correctly |
| NACK | `0x15` | Receive error; retransmission requested |
| CAN | `0x18` | Cancel the transfer (sent by the module on retry exhaustion / EOT timeout) |
| CTRL_Z | `0x1A` | Padding byte (pads when short of a full block) |
| 'C' | `0x43` | Receiver requests CRC mode |

### 5.3 Summary of state codes, error codes, and timeouts

**Reported states and events (`siid = SRV_OTA_ID`):**

| State | Value | eiid | Field carried |
|------|-----|------|----------|
| `OTA_STATE_IN_PROGRESS` | 1 | `SRV_OTA_EVT_UPDATE_PROGRESS_ID(3)` | Progress percentage (reported per ≥5%; ≤99% for small packages, large packages may report 100 once) |
| `OTA_STATE_SUCCESS` | 2 | `SRV_OTA_EVT_UPDATE_SUCCESS_ID(1)` | New version number |
| `OTA_STATE_FAIL` | 3 | `SRV_OTA_EVT_UPDATE_FIALED_ID(2)` | Error code |

**Failure error codes:**

| Error code | Value | Scenario |
|--------|-----|------|
| `OTA_STATE_RESULT_DOWNLOAD_FAILED` | 1 | Firmware download failure |
| `OTA_STATE_RESULT_VERFICATION_FAILED` | 2 | CRC32 verification failure |
| `OTA_STATE_RESULT_WRITE_FLASH_FAILED` | 5 | XMODEM transfer aborted |

**Key timeout and retry parameters:**

| Parameter | Value | Applicable phase |
|------|-----|----------|
| `0x8801` response timeout | 400 ms | AT phase |
| `WRITE_BLOCK_TIMEOUT` (wait for `'C'` / single-block write window) | 60000 ms | XMODEM |
| `TRANSFER_ACK_TIMEOUT` (wait for ACK) | 6000 ms | XMODEM |
| `TRANSFER_EOT_TIMEOUT` (wait for EOT ACK) | 10000 ms | XMODEM |
| `WRITE_BLOCK_MAX_RETRIES` (macro value for max retries per block; 6 actual retransmissions) | 5 | XMODEM |
| HTTP `content_length` wait | 30 s | Large package |
| `XMODEM_HTTP_MAX_RETRY` (HTTP retries, interval 4000 ms) | 8 times | Large package |
| Full property report delay after the upgrade ends | 10 s | Cleanup |

### 5.4 MCU-side integration checklist

- [ ] UART parameters match the module: default baud rate 115200 (`CONFIG_JOYINSIDE_UART_BAUDRATE`; every vendor configuration uses 115200), or 9600 if GPIO1 is pulled low; 8N1, no flow control.
- [ ] Implement AT frame parsing: frame header `0x41 0x54`, Version=`0x0001`, big-endian fields, checksum equal to the low 8 bits of the sum of preceding bytes.
- [ ] A single frame must not exceed 1024 bytes and the Payload must not exceed 1015 bytes.
- [ ] Within 400 ms of receiving `0x0801`, reply `0x8801` (`result=0x00` to accept).
- [ ] After the receive buffer is ready / Flash erased, actively send `0x0802`.
- [ ] After receiving `0x8802` with `result==0x01`, periodically send `'C'` (0x43) to start XMODEM.
- [ ] Support both 128B(SOH) and 1024B(STX) blocks, both CRC16 + big-endian + `0x1A` padding.
- [ ] Verify the block start character, block sequence number, sequence complement, and CRC16; reply ACK when correct and NACK when incorrect.
- [ ] Handle block sequence wraparound `0xFF → 0x01`.
- [ ] Truncate according to `firmware_size` from `0x8802` and discard trailing `0x1A` padding.
- [ ] Second whole-package verification: CRC32 (or MD5) for small packages, MD5 for large packages.
- [ ] Switch firmware and restart only after verification passes.

## 6. FAQ

**Q1: How long after receiving the cloud OTA command will `0x0801` arrive?**
It is not fixed. For large packages it is sent synchronously inside `_action_out`; for small packages it is sent in the asynchronous download thread callback. The MCU side should not assume a fixed delay.

**Q2: Why do the result semantics of `0x8801` and `0x8802` differ?**
For `0x8801`, `result=0x00` means accept; for `0x8802`, only `result=0x01` means success. The semantics are reversed, so never mix them up.

**Q3: Is it normal for the CRC32 field in `0x0801` to be 0?**
It is normal for large packages (≥1 MB) — CRC32 has not yet been computed when `0x0801` is sent, and integrity is guaranteed by MD5. The MCU side should not reject the upgrade because of this.

**Q4: Why is the total number of bytes received larger than `firmware_size`?**
XMODEM rounds up to the block size and pads the tail with `0x1A` (`CTRL_Z`), not `0xFF`. Truncate according to the `firmware_size` in `0x8802`. Note that small packages round up to a 1024-byte granularity, so when `firmware_size % 1024 == 0` an extra 1024 bytes of padding are still added; large packages add no extra block for an exact multiple.

**Q5: In large-package mode the module reports success but the MD5 does not match — what should be done?**
For large packages, an MD5 mismatch only prints a log and does not change the success verdict; as long as XMODEM reaches `COMPLETE`, it is reported as successful. Whole-package correctness ultimately depends on MCU-side verification, so always verify it yourself before switching firmware.

**Q6: If the module restarts midway, can the upgrade continue?**
Yes. As long as the KV parameters (and, for small packages, the `.bin` file) are still present, the MCU can resend `0x0802` to have the module rebuild the `0x8802` response from KV and re-initiate the XMODEM transfer.

**Q7: Why are bytes lost when entering/exiting XMODEM?**
When switching modes the module clears the RX/TX buffers with `uart_wait_tx_done` + `uart_flush` + `uart_flush_input`. The MCU side should be aware that the buffers are cleared at that moment and avoid relying on residual data during the switch.

## 7. Revision history

| Version | Date | Revised by | Description |
|------|------|--------|------|
| v1.0 | 2026-07-10 | zhaoxing | First release: organized the upgrade flow per the standard specification; added terminology, quick-reference tables, checklist, and FAQ |
| v1.1 | 2026-11-23 | Documentation team | Revised against the v1.7.19 source: padding byte `0xFF`→`0x1A`, frame/Payload limits, property model macro names, `0x0802` parsing, `reset_req_notify_all_timeout()` signature, GPIO1 standby baud rate, retry counts |

---

## Related documents

- [Module OTA implementation guide](OTA.md) — firmware upgrade of the module (ESP32-S3) itself
- [UART protocol specification](uart-protocol.md) — AT frame format and command words
- [Quick start](quick-start.md) — build, flashing, and UART
- [Main application layer API](main.md) — `uart_protocol` / `xiot_cloud` module interfaces
- [Build and release](build-and-release.md) — partition table and firmware artifacts

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
