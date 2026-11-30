# UART Protocol Specification
> English | [简体中文](../uart-protocol.md)

This document describes the UART communication protocol between the module and the host MCU. It is compiled from the source code under [`main/uart_protocol/`](../../main/uart_protocol/), and is intended as a reference for MCU-side integration, module firmware development, and joint debugging.

> For the complete MCU firmware upgrade (XModem OTA) integration flow, see [MCU Firmware Upgrade Guide](MCU_OTA.md). This document only describes where those command codes sit in the protocol and their packet structures.

---

## 1. Physical layer

| Item | Value | Source |
|------|-------|--------|
| Port | UART1 (`UART_NUM_1`) | `uart_handler.c` |
| Baud rate | `CONFIG_JOYINSIDE_UART_BAUDRATE` (default `"115200"`) | `main/Kconfig.projbuild` |
| Data bits | 8 | `UART_DATA_8_BITS` |
| Parity | None | `UART_PARITY_DISABLE` |
| Stop bits | 1 | `UART_STOP_BITS_1` |
| Flow control | None | `UART_HW_FLOWCTRL_DISABLE` |
| Module TX | **GPIO11** | `UART_TX_PIN` |
| Module RX | **GPIO12** | `UART_RX_PIN` |
| TX/RX buffers | 1024 bytes each | `UART_RX_BUF_SIZE` / `UART_TX_BUF_SIZE` |

`CONFIG_JOYINSIDE_UART_BAUDRATE` is a string-typed Kconfig and can be changed at build time to any legal baud rate; currently `sdkconfig.defaults` in the repository and all vendor configurations under `configs/` use `115200`. The MCU side must be updated accordingly after any change.

### 1.1 Standby baud rate pin (GPIO1)

When the module powers up and initializes the UART, it reads **GPIO1** (`UART_STANDBY_BAUD_ENABLE_IO`, internal pull-up):

| GPIO1 level | Actual baud rate |
|-----------|-----------|
| High (default) | Uses `CONFIG_JOYINSIDE_UART_BAUDRATE`, default 115200 |
| Low | Fixed switch to **9600** (`UART_STANDBY_BAUD_RATE`) |

This pin exists for compatibility with host MCUs that only support 9600 baud. Sampling happens only once in `uart_init()` and does not change at run time; the MCU side must determine its own baud rate using the same rule.

---

## 2. Frame format

All AT protocol packets (except during the XModem transfer phase) use a unified frame format:

```text
+--------+--------+---------+---------+----------+-----------+---------+----------+
| 0x41   | 0x54   | Version | Version | ActionID | ActionID  | Len(H)  | Len(L)   |
| 'A'    | 'T'    |  (H)    |  (L)    |   (H)    |   (L)     |         |          |
+--------+--------+---------+---------+----------+-----------+---------+----------+
| Payload (Len bytes)                                       | Checksum (1 byte) |
+-----------------------------------------------------------+-------------------+
```

| Field | Length | Description |
|------|------|------|
| Header | 2 | Fixed `0x41 0x54` (ASCII `"AT"`, combined as `UART_PROTOCOL_HEADER = 0x4154`) |
| Version | 2 | Big-endian, fixed `0x0001` (`UART_PROTOCOL_VERSION`) |
| ActionID | 2 | Big-endian, command code |
| Length | 2 | Big-endian, number of Payload bytes |
| Payload | N | Command data, may be empty |
| Checksum | 1 | Low 8 bits of the sum of all bytes from Header to the end of Payload (`sum & 0xFF`) |

### 2.1 Constraints

| Item | Value | Constant |
|------|-----|------|
| Minimum frame length | 9 bytes (empty payload) | `PROTOCOL_FRAME_OVERHEAD` / `MIN_PACKET_SIZE` |
| Payload upper limit | **1015 bytes** | `PROTOCOL_PAYLOAD_MAX_SIZE` |
| Single frame upper limit | **1024 bytes** | `PROTOCOL_MAX_SIZE` |
| Receive buffer | 2048 bytes | `PACKET_BUFFER_SIZE` (`2 * PROTOCOL_MAX_SIZE`) |
| Multi-byte integers | All big-endian | `READ_*_BE` / `PAYLOAD_SET_*` |

Receive-side validation rules (`on_frame_received()`):

1. The frame must be at least 9 bytes long, otherwise `ERROR_INVALID_FRAME` is returned.
2. The header must be `0x4154` and Version must be `0x0001`.
3. The frame length must exactly equal `9 + Length`; mismatches are discarded as bad frames.
4. The Payload length must not exceed 1015 bytes.
5. A checksum mismatch returns `ERROR_CHECKSUM`.

`find_complete_packet()` slides through the ring buffer looking for the frame header; if the Version following the header is not `0x0001`, the scanned bytes are discarded and resynchronization starts. If there are not enough bytes, it waits for more.

### 2.2 Command code naming convention

- The most significant bit of a request-direction command code is `0`, and the corresponding response command code sets the most significant bit (the `0x80` bit) to 1.
  Example: `0x0101` (read MAC request) → `0x8101` (read MAC response).
- Segment allocation:
  - `0x01xx` module status query / status change notification
  - `0x02xx` module control
  - `0x03xx` property model (Spec)
  - `0x04xx` voice items
  - `0x08xx` OTA
  - `0x0Fxx` factory test

---

## 3. Send/receive mechanism

The module side provides four send interfaces; the MCU side must understand the differences when integrating:

| Interface | Waits for a response | Description |
|------|--------------|------|
| `uart_protocol_send(action, rsp_action, payload, len, timeout_ms, cb, ud)` | **Waits** | Enqueues and sends `action`, waits for the MCU's `rsp_action`, with a timeout of `timeout_ms`. Used for property model read/write, OTA start, and various notifications |
| `uart_protocol_raw_send(action, payload, len)` | No | Builds and sends the frame directly. Used for responses to MCU queries (such as `0x8101`) and some notifications |
| `uart_protocol_raw_limit_send(action, payload, len, wait_limit)` | No | Same as above, but drops the message directly when the number of pending messages in the send queue exceeds `wait_limit`. Used for keepalive |
| `uart_protocol_xmodem_send(action, payload, len)` | No | Does not check XModem mode; used only for the OTA parameter response `0x8802` |

Sending and receiving use independent tasks:

- `uart_recvive_task` receives bytes, finds complete frames, validates and dispatches them; the response callback (`rsp_cb`) runs in the context of the receive task.
- `uart_send_task` takes frames one by one from a send queue of length 10 (`UART_TX_QUEUE_SIZE`) and sends them. A normal send fails in XModem mode, with `uart_protocol_xmodem_send()` being the only exception.

> **Implementation note**: In the current version `_g_uart->send_task_handle` is never assigned (`NULL` is passed when creating the send task), so the send task is not woken early when a response arrives. Every send that waits for a response occupies the full `timeout_ms` window before the next one is handled; the MCU should respond as quickly as possible to avoid queue backlog.

### 3.1 Timeout configuration for module-initiated downstream frames

| Frame | Command code | Timeout | Waits for a response |
|----|--------|------|----------|
| Time synchronization | `0x0106` | 1000 ms (`UART_PROTOCOL_DELAY_TIME`) | Yes, `0x8106` |
| Status change | `0x0107` | 1000 ms | Yes, `0x8107` |
| Keepalive | `0x0108` | — | No; dropped when the send queue is non-empty |
| Timer switch | `0x0109` | 1000 ms | Yes, `0x8109` |
| Factory reset notification | `0x010A` | 1000 ms | Yes, `0x810A` |
| Write dialogue status | `0x0407` | 1000 ms | Yes, `0x8407` |
| TTS sentence | `0x0408` | 1000 ms | Yes, `0x8408` |
| Audio enable notification | `0x040C` | 0 ms | No, equivalent to a raw send |
| Volume change notification | `0x040D` | 0 ms | No, equivalent to a raw send |
| ASR text | `0x040F` | 1000 ms | Yes, `0x840F` |
| Emotion text | `0x0412` | 1000 ms | Yes, `0x8412` |
| Wake-up notification | `0x0413` | 1000 ms | Yes, `0x8413` |
| OTA start | `0x0801` | 400 ms (`PROTOCOL_PROP_OTA_START_RSP_TIMEOUT_MS`) | Yes, `0x8801` |

> A timeout of `0` means the call returns immediately after enqueueing, without waiting for a response; this is not the same as `uart_protocol_raw_send()` (the latter does not enter the send queue at all).
>
> The business path of `0x0407`, `protocol_write_talk_status()`, uses 1000 ms; the dispatch table also contains `protocol_write_dialogue()`, whose timeout is 0, but it currently has no business call site.

---

## 4. Command code quick reference

### 4.1 Module status query (0x01xx)

| Request | Response | Name | Response payload |
|------|------|------|----------|
| `0x0101` | `0x8101` | Read MAC | ASCII string of the Bluetooth MAC, lower-case `aa:bb:cc:dd:ee:ff`, no trailing `\0` |
| `0x0102` | `0x8102` | Read time | 4-byte big-endian Unix seconds (uint32) |
| `0x0103` | `0x8103` | Read version | `FIRM_VERSION` string, at most 32 bytes, no trailing `\0` |
| `0x0104` | `0x8104` | Read module status | 1-byte system status code (see §5.1) |
| `0x0105` | `0x8105` | Read PID information | See the structure below |
| `0x010D` | `0x810D` | Read network status | See the structure below |

`0x0105` response payload (`protocol_read_pid()`):

```text
[pid:4 BE][appid:4 BE]
[accesskey_id_len:1][accesskey_id]
[accesskey_secret_len:1][accesskey_secret]
[vendor_id_len:1][vendor_id]
[feature_version:1]
[model_id:2 BE]
```

> The response contains `accesskey_secret` in plaintext; integration logs and packet capture tools must not record the full payload.

`0x010D` response payload (`protocol_net_status_req()`):

```text
[fail_code:1][rssi:1]
[ip_len:1][ip][mask_len:1][mask][gw_len:1][gw]
[ipv6_link_local_len:1=0][ipv6_global_len:1=0]
```

`fail_code` is a `wifi_fail_type_t`, and `rssi` is the return value of `wifi_manager_get_rssi()` (passed through as-is as a uint8). `0x010D` is registered in the dispatch table and the current firmware responds to it normally.

### 4.2 Module control (0x02xx)

| Request | Response | Name | Description |
|------|------|------|------|
| `0x0201` | `0x8201` | Set PID information | Writes device information; if any step of the write fails, **all device information keys are deleted** (PID, AppID, AccessKey ID/Secret, VendorID, FeatureVersion, ModelID) and `0xFF` is returned |
| `0x0202` | `0x8202` | Restart | Replies with 1 byte `0x00` first, then posts `JOYINSIDE_EVENT_REBOOT` |
| `0x0203` | `0x8203` | Factory reset | Returns `0x00` if the event is posted successfully, otherwise `0xFF`; the reset action is executed asynchronously by the event thread |
| `0x0204` | `0x8204` | Audio parameters | See the structure below; replies with 1 byte `0x00` |
| `0x0205` | `0x8205` | Module run mode | 1-byte mode value (no response if the length is not 1); returns `0x00` and triggers a restart on success, `0xFF` on failure |

`0x0201` request payload (same structure as the `0x0105` response):

```text
[pid:4 BE][appid:4 BE]
[accesskey_id_len:1][accesskey_id]
[accesskey_secret_len:1][accesskey_secret]
[vendor_id_len:1][vendor_id]
[feature_version:1]
[model_id:2 BE]
```

`0x0204` request payload (`protocol_audio_params()`):

```text
[mic_gain_x100:int32 BE]      // 0 means do not modify
[aec_params:int32 BE]         // currently parsed but unused
[func_type:1]                 // 1 linear (RMS_FUNC_TYPE_LINEAR) / 2 parabolic (RMS_FUNC_TYPE_PARABOLIC)
[rms_param1:int32 BE][rms_param2:int32 BE][rms_param3:int32 BE]
[speaker_type:1]              // 0 default / 1 logarithmic function / 2 custom
  speaker_type == 1: [max:u32 BE][min:u32 BE][k:u32 BE]
  speaker_type == 2: [db0..db10:u32 BE] × 11
```

### 4.3 Property model (0x03xx)

| Request | Response | Name | Direction | Description |
|------|------|------|------|------|
| `0x0301` | `0x8301` | Property change report | MCU → module | The MCU reports a property change and the module forwards it to the cloud; the response is a 1-byte result code |
| `0x0302` | `0x8302` | Event trigger report | MCU → module | The MCU reports an event (with parameters); the response is a 1-byte result code |
| `0x0303` | `0x8303` | Property notification report | MCU → module | The MCU proactively notifies a property value; the response is a 1-byte result code |
| `0x0304` | `0x8304` | Property read | module → MCU | The cloud reads a property and the module requests the value from the MCU |
| `0x0305` | `0x8305` | Property write | module → MCU | The cloud writes a property and the module sends it downstream to the MCU |
| `0x0306` | `0x8306` | Action invoke | module → MCU | The cloud invokes an action |
| `0x0307` | `0x8307` | Request full property notification | module → MCU | The module asks the MCU to report all properties |

See §6 for details.

### 4.4 Voice items (0x04xx)

MCU sends requests, module replies:

| Request | Response | Name | Request payload | Response payload |
|------|------|------|----------|----------|
| `0x0401` | `0x8401` | Read volume | Empty | 1-byte volume (0–100) |
| `0x0402` | `0x8402` | Set volume | 1-byte volume | 1 byte: `0` success, non-zero failure |
| `0x0403` | `0x8403` | Read tone | Empty | 32-byte tone buffer (currently all zeros) |
| `0x0404` | `0x8404` | Set tone | `[speed:1][volume:1][role_code_len:1][role_code]` | 1 byte: `0` success, `0xFF` out of memory |
| `0x0405` | `0x8405` | Read dialogue status | Empty | 1 byte: 0 idle, 1 in dialogue |
| `0x0406` | `0x8406` | Interrupt dialogue | Empty | Empty |
| `0x0409` | `0x8409` | Microphone enable | 1-byte switch | Empty |
| `0x040A` | `0x840A` | Stop audio | Optional 1-byte prompt tone number | Empty |
| `0x040B` | `0x840B` | TTS enable | 1-byte switch | Empty |
| `0x040E` | `0x840E` | Text to speech | Text (length determined by the frame length) | 1 byte: `0` success, non-zero failure |
| `0x0411` | `0x8411` | Text dialogue | Text (length determined by the frame length) | 1 byte: `0` success, `1` failure, `0xFF` out of memory |
| `0x0414` | `0x8414` | Speaker PA enable | 1-byte switch (no response if the length is not 1) | 1 byte: the actual state after enabling (0/1) |

Module-initiated downstream frames:

| Command code | Name | Description | Waits for a response |
|--------|------|------|----------|
| `0x0106` | Time synchronization | Synchronizes the current Unix time to the MCU (4-byte big-endian) | Yes |
| `0x0107` | Module status change | Notifies when the system status code changes (1 byte) | Yes |
| `0x0108` | Keepalive | Periodic keepalive; dropped when the send queue is non-empty | No |
| `0x0109` | Timer switch | Notifies the MCU of a timer trigger (1 byte) | Yes |
| `0x010A` | Factory reset notification | Notifies the MCU before a factory reset | Yes |
| `0x0407` | Write dialogue status | Dialogue status change notification (1 byte) | Yes |
| `0x0408` | TTS sentence | Sends TTS text downstream in 1015-byte fragments; not sent when `audio_tts_enable_get()` is false | Yes |
| `0x040C` | Audio enable notification | Notifies a change of the master audio switch (1 byte) | No |
| `0x040D` | Volume change notification | Notifies on volume change (1 byte) | No |
| `0x040F` | ASR text | Sends recognition results downstream in 1015-byte fragments; likewise controlled by `audio_tts_enable_get()` | Yes |
| `0x0412` | Emotion text | Sends the emotion tag string downstream | Yes |
| `0x0413` | Wake-up notification | Notifies the MCU when a wake word is hit (empty payload) | Yes |

> `0x0106`–`0x0109`, `0x0407` and `0x0408` have request-side handlers registered in `protocol_msg_process_table[]` and can be triggered via `protocol_request()`; `0x010A`, `0x040C`, `0x040D`, `0x040F`, `0x0412` and `0x0413` are not registered for request dispatch and are sent by business code calling the send functions directly.

### 4.5 OTA (0x08xx)

| Command code | Name | Direction | Description |
|--------|------|------|------|
| `0x0801` | `WRITE_OTA_START` | module → MCU | Upgrade start notification, carrying firmware parameters |
| `0x8801` | `WRITE_OTA_START_RSP` | MCU → module | 1 byte: `0` allowed, non-zero busy/rejected |
| `0x0802` | `READ_OTA_START` | MCU → module | Requests firmware parameters: `[version_len:1][version]` |
| `0x8802` | `READ_OTA_START_RSP` | module → MCU | Parameter response, after which XModem starts |

`0x0801` payload (`xmodem_ota_start_at_protocol()`):

```text
[firmware_size:4 BE][version_len:1][version]
[crc32:4 BE][md5:32]
```

`0x8802` success payload (`protocol_read_ota_start()`):

```text
[result:1=0x01][firmware_size:4 BE][version_len:1][version][crc32:4 BE][md5:32]
```

On failure `result = 0x00` and the payload is only 1 byte.

> For the complete packet structures, timeouts and XModem phase, see [MCU Firmware Upgrade Guide](MCU_OTA.md).

### 4.6 Factory test (0x0Fxx)

| Request | Response | Name | Description |
|------|------|------|------|
| `0x0F01` | `0x8F01` | Factory test initialization | Stops BLE, initializes and starts the Wi-Fi STA (power saving disabled); `0` success, `1` failure |
| `0x0F02` | `0x8F02` | Write Wi-Fi information | SSID/password (length-prefixed format); `0` success, `1` failure |
| `0x0F03` | `0x8F03` | Read version | Returns the `FIRM_VERSION` string, no trailing `\0` |
| `0x0F04` | `0x8F04` | Read Wi-Fi status | Returns the factory test status code (see §5.2) |
| `0x0F05` | `0x8F05` | Rapid test | The request payload is the raw SSID string (without length prefix); the response is a 1-byte int8 RSSI, `0` when not scanned |

Factory test Wi-Fi information payload format:

```text
[ssid_len:1][ssid:ssid_len][psk_len:1][psk:psk_len]
```

Constraints: `ssid_len` ranges from 1 to 31 and `psk_len` does not exceed 63; if the payload is too short, `1` is returned.

> The source code does not define command codes in the `0x05xx`–`0x07xx` or `0x09xx`–`0x0Exx` ranges; apart from the commands listed in §9, other command codes do not match the dispatch table and produce no response.

---

## 5. Status codes

### 5.1 System status codes (returned by `0x0104` / `0x0107`)

Defined by `system_status_t` in [`joyinside_global.h`](../../main/joyinside_global.h):

| Value | Enum name | Meaning |
|----|--------|------|
| 0 | `JOYINSIDE_SYSTEM_STATUS_WAIT_UART_INFO` | Waiting for the MCU to send device information over UART |
| 1 | `JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG` | Provisioning information missing, waiting for BLE provisioning |
| 2 | `JOYINSIDE_SYSTEM_STATUES_CONFIGED_NOT_WIFI` | Information complete, connecting to Wi-Fi |
| 3 | `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_AND_INIT` | Networked, initializing |
| 4 | `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_NOT_CLOUD` | Networked, connecting to the cloud |
| 5 | `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED` | Fully ready |
| 0xFE | `JOYINSIDE_SYSTEM_STATUES_NOT_WORK` | Not in working mode |
| 0xFF | `JOYINSIDE_SYSYTEM_STATUES_UNKONW` | Unknown |

> The spellings `STATUES` and `SYSYTEM` in the enum names are as they already appear in the source code and must be kept consistent when referenced.

### 5.2 Factory test Wi-Fi status codes (returned by `0x0F04`)

| Value | Enum name | Meaning |
|----|--------|------|
| 0 | `FACTORY_WIFI_CONNECTED` | Connected |
| 1 | `FACTORY_WIFI_DISCONNECTED` | Disconnected |
| 2 | `FACTORY_WIFI_CONNECTING` | Connecting |
| 3 | `FACTORY_WIFI_CONNECT_FAILED` | Connection failed |
| 4 | `FACTORY_WIFI_PASSWORD_ERROR` | Wrong password |
| 5 | `FACTORY_WIFI_SSID_NOT_EXIST` | SSID does not exist |

### 5.3 Generic error codes

Defined in [`joyinside_format.h`](../../main/uart_protocol/joyinside_format.h):

| Value | Name | Meaning |
|----|------|------|
| 0 | `UART_PROTOCOL_SUCCESS` | Success |
| 1 | `UART_PROTOCOL_WAIT_EXECUTE` | Waiting for execution |
| -1 | `UART_PROTOCOL_ERR_UNDEFINED` | Undefined error |
| -2 | `UART_PROTOCOL_ERR_INTERNAL` | Internal error |
| -3 | `UART_PROTOCOL_ERR_INVALID_ACCESSKEY` | Invalid accesskey |
| -4 | `UART_PROTOCOL_ERR_DEVICE_NOT_FOUND` | Device not found |
| -5 | `UART_PROTOCOL_ERR_UNSUPPORTED_REQ` | Unsupported request |
| -6 | `UART_PROTOCOL_ERR_TIMEOUT` | Timeout |

Result codes specific to property model reports (response payload of `0x8301`/`0x8302`/`0x8303`):

| Value | Name | Meaning |
|----|------|------|
| 0x00 | `UART_SPEC_RESULT_CODE_SUCCESS` | Success |
| 0x01 | `UART_SPEC_RESULT_CODE_FAILED` | Failure (e.g. cloud not connected) |
| 0xFF | `UART_SPEC_RESULT_CODE_UNKNOWN_ERR` | Unknown error / out of memory / send failure |

> Internally the module also uses `-7` (`"Busy"`) to mark a property result when the send queue is full; that value is not defined in `joyinside_format.h`.

---

## 6. Property model payload format

The property model layer uses **TLV** encoding: siid/piid are given first to locate a property, followed by the type byte and the value. All multi-byte integers are big-endian.

### 6.1 Property change / property notification (`0x0301`, `0x0303`, MCU → module)

```text
[count:1]
  ├─ [siid:4 BE][piid:4 BE][type:1][value...]   × count
```

`count` must be greater than 0. After the module parses the frame and forwards it to the cloud, it replies with a 1-byte result code (see §5.3).

### 6.2 Property read request (`0x0304`, module → MCU)

```text
[count:1]
  ├─ [siid:4 BE][piid:4 BE]                     × count
```

Contains only properties that the module cannot handle locally; `SRV_DEVINFO_ID`, `SRV_WIFI_ID`, `SRV_OTA_ID`, `SRV_SPEAKER_ID`, `SRV_TIMER_ID`, `SRV_JOYINSIDE_ID`, `SRV_ALARM_ID` and `SRV_MIC_ID` are read directly by the module.

### 6.3 Property read response (`0x8304`, MCU → module)

```text
[count:1]
  ├─ [siid:4 BE][piid:4 BE][result_code:int8][type:1][value...] × count
```

When `result_code == 0`, `type`/`value` are parsed; when non-zero, the `type` byte is still present but the value is ignored, and the module maps it to a cloud error code via `result_code_parse()`.

### 6.4 Property write request (`0x0305`, module → MCU)

```text
[count:1]
  ├─ [siid:4 BE][piid:4 BE][type:1][value...]   × count
```

Only services that the module does not support writing locally are sent downstream; local services are handled directly by the module and reported separately as Change, so they never appear in this frame.

### 6.5 Property write response (`0x8305`, MCU → module)

```text
[count:1]
  ├─ [siid:4 BE][piid:4 BE][result_code:int8]   × count
```

### 6.6 Event report (`0x0302`, MCU → module)

```text
[siid:4 BE][eiid:4 BE][count:1]
  ├─ [piid:4 BE][type:1][value...]              × count
```

### 6.7 Action invoke (`0x0306`, module → MCU)

```text
[siid:4 BE][aiid:4 BE][arg_cnt:1]
  ├─ [piid:4 BE][type:1][value...]              × arg_cnt
```

### 6.8 Action response (`0x8306`, MCU → module)

```text
[siid:4 BE][aiid:4 BE][result_code:int8][arg_cnt:1]
  ├─ [piid:4 BE][type:1][value...]              × arg_cnt
```

When `arg_cnt` is 0 there are no following arguments; the `result_code` mapping rules are the same as for properties, and `1` means `WAIT EXECUTE`.

### 6.9 Type byte and value encoding

Type constants are defined in [`joyinside_format.h`](../../main/uart_protocol/joyinside_format.h):

| type | Name | Value encoding |
|------|------|--------|
| 1 | `UART_XIOT_FORMAT_BOOL` | 1 byte, 0/1 |
| 2 | `UART_XIOT_FORMAT_UINT8` | 1 byte |
| 3 | `UART_XIOT_FORMAT_UINT16` | 2 bytes big-endian |
| 4 | `UART_XIOT_FORMAT_UINT32` | 4 bytes big-endian |
| 5 | `UART_XIOT_FORMAT_INT8` | 1 byte |
| 6 | `UART_XIOT_FORMAT_INT16` | 2 bytes big-endian |
| 7 | `UART_XIOT_FORMAT_INT32` | 4 bytes big-endian |
| 8 | `UART_XIOT_FORMAT_FLOAT` | 4-byte big-endian IEEE754 (parse only; the module never sends this type downstream) |
| 9 | `UART_XIOT_FORMAT_STRING` | `[len:1][content:len]`, without `\0`; at most 255 bytes |
| 10 | `UART_XIOT_FORMAT_HEX` | The enum is defined, but neither encoding nor decoding currently handles it; should not be used |
| 11 | `UART_XIOT_FORMAT_NUMBER` | `[decimals:1][int64 big-endian:8]`, value = integer / 10^decimals |
| 12 | `UART_XIOT_FORMAT_ARRAY` | `[element count:1][element type:1][element values...]` |
| 13 | `UART_XIOT_FORMAT_COMBINATION` | `[sub-item count:1]{[piid:4 BE][type:1][value...]}` |

Additional encoding notes:

- **FLOAT downstream**: `FLOAT` properties sent by the cloud are uniformly encoded as `NUMBER` (type 11), with the number of decimal places fixed at **6** and the integer part being `value × 1e6`. The MCU side must not assume that it will receive type 8.
- **ARRAY**: An array element type cannot itself be `ARRAY`; the number of elements is 1–255. On the module side, array encoding is only used to carry multiple parameters of the same type at once (multi-value args); property values themselves are never encoded as arrays.
- **COMBINATION**: Sub-items carry only `piid`, not `siid`; at most **1 level** of nesting is allowed (`PROP_VALUE_MAX_COMB_DEPTH = 1`), and exceeding it returns an internal error or is truncated.
- **STRING**: Truncated to 255 bytes when the encoded value is too long; when decoding, `len + 1` bytes are allocated according to the length byte and `\0` is appended.

### 6.10 result_code values

The `result_code` in property write/read and action responses is an int8:

- `0`: success.
- `1`: `WAIT EXECUTE`, which the module treats as success with status 0.
- `-1`–`-6`: mapped to `UNDEFINED`, `INTERNAL`, `INVALID ACCESSKEY`, `DEVICE NO FOUND`, `UNSUPPORTED REQ` and `TIMEOUT` respectively.
- Any other non-zero value: mapped to `Undefine Error code` with status -1.

Mapping functions: `result_code_parse()` is used for properties/reads and `action_result_code_parse()` for actions.

---

## 7. Timeouts and retries

| Interaction | Timeout | Constant |
|------|------|------|
| Property read (`0x0304`) | 1000 ms | `PROTOCOL_PROP_READ_RESULT_TIMEOUT` |
| Property write (`0x0305`) | 1000 ms | `PROTOCOL_PROP_WRITE_RESULT_TIMEOUT` |
| Action invoke (`0x0306`) | 1000 ms | `PROTOCOL_PROP_INVOKE_ACTION_TIMEOUT` |
| OTA start (`0x0801`) | 400 ms | `PROTOCOL_PROP_OTA_START_RSP_TIMEOUT_MS` |
| Module-initiated downstream (`0x0106`/`0x0107`/`0x0109`/`0x010A`/`0x0407`/`0x0408`/`0x040F`/`0x0412`/`0x0413`) | 1000 ms | `UART_PROTOCOL_DELAY_TIME` (`0x0408`/`0x040F`/`0x0412` use the literal 1000) |
| Next trigger after a successful full property notification | 3 hours | `reset_req_notify_all_timeout(3*60*60)` |
| Next trigger after a failed full property notification / after a `0x0307` response | 5 minutes | `reset_req_notify_all_timeout(5*60)` |

Retry semantics:

- The AT frame layer has **no per-frame automatic retransmission mechanism**. Each `uart_protocol_send()` sends exactly one frame and waits for one response window (retransmission during the XModem phase is handled by the XModem protocol itself).
- After the wait times out, `uart_send_task` logs `ACTION 0x%04X TIMEOUT` and releases the wait context; it does **not** automatically send an additional `"TIMEOUT"` result to the cloud. The cloud request ultimately fails by cloud-side timeout determination (or is handled separately by the business logic).
- The full property notification (`0x0307`) is triggered periodically by a timer, and the period is adjusted according to the last cloud report result: 3 hours on success, 5 minutes on failure or after an `0x8307` response is received.
- The MCU side must respond within the timeout window; for time-consuming operations it can reply `1` (`UART_PROTOCOL_WAIT_EXECUTE`) first and then report the result through a property change/event.

---

## 8. MCU-side integration checklist

- [ ] The baud rate matches the module: default 115200, 8N1, no flow control; 9600 if GPIO1 is pulled low.
- [ ] Implement frame parsing: header `0x41 0x54`, Version `0x0001`, big-endian fields, checksum being the low 8 bits of the sum of the preceding bytes.
- [ ] The checksum accumulation range is "from Header to the end of Payload", excluding the checksum byte itself.
- [ ] A single frame must not exceed 1024 bytes and the Payload must not exceed 1015 bytes.
- [ ] Reply to module requests (`0x0101` etc.) by setting the most significant bit of the command code (`0x8101`).
- [ ] Property model read/write/action invoke must be answered within 1 second, and `0x0801` within 400 ms.
- [ ] Encode property values with the TLV encoding of §6.9; note that multi-byte integers are always big-endian and that FLOAT downstream is handled as NUMBER (6 decimal places).
- [ ] `0x0108` keepalive needs no response; the `0x0107` status change and `0x0106` time synchronization need `0x8107` and `0x8106` respectively.
- [ ] Device information can be sent via `0x0201`, or written by the factory test tool or the `setpid` command; a failed `0x0201` clears all device information keys.
- [ ] Before entering XModem, the module flushes the buffers with `uart_wait_tx_done` + `uart_flush` + `uart_flush_input`; the MCU side must not rely on residual data at the moment of switching.

---

## 9. Command code to code cross-reference

### 9.1 MCU → module (received and handled by the module)

| Command code | Command macro | Handler |
|--------|--------|----------|
| `0x0101` | `PROTOCOL_CMD_RAED_MAC_REQ` | `protocol_read_mac` |
| `0x0102` | `PROTOCOL_CMD_READ_TIME_REQ` | `protocol_read_time` |
| `0x0103` | `PROTOCOL_CMD_READ_VERSION_REQ` | `protocol_read_version` |
| `0x0104` | `PROTOCOL_CMD_MODEL_STATUS_REQ` | `protocol_read_wifi_status` (the function name is a historical leftover; it actually returns the system status) |
| `0x0105` | `PROTOCOL_CMD_MODEL_PID_REQ` | `protocol_read_pid` |
| `0x010D` | `PROTOCOL_CMD_NET_STATUS_REQ` | `protocol_net_status_req` |
| `0x0201` | `PROTOCOL_CMD_SET_MODEL_PID_REQ` | `protocol_write_pid` |
| `0x0202` | `PROTOCOL_CMD_RESTART_REQ` | `protocol_restart` |
| `0x0203` | `PROTOCOL_CMD_FACTORY_RESET_REQ` | `protocol_factory_reset` |
| `0x0204` | `PROTOCOL_CMD_AUDIO_PARAMS_REQ` | `protocol_audio_params` |
| `0x0205` | `PROTOCOL_CMD_MODULE_RUN_MODE_REQ` | `protocol_module_run_mode` |
| `0x0301` | `PROTOCOL_CMD_PROP_CHANGE_REPORT` | `protocol_prop_change` |
| `0x0302` | `PROTOCOL_CMD_EVENT_TRIGGER_REPORT` | `protocol_event_notify` |
| `0x0303` | `PROTOCOL_CMD_PROP_NOTIFY_REPORT` | `protocol_prop_notify` |
| `0x0401` | `PROTOCOL_CMD_VOLUME_GET_REQ` | `protocol_read_local_volume` |
| `0x0402` | `PROTOCOL_CMD_VOLUME_SET_REQ` | `protocol_write_local_volume` |
| `0x0403` | `PROTOCOL_CMD_TONE_GET_REQ` | `protocol_read_local_tone` |
| `0x0404` | `PROTOCOL_CMD_TONE_SET_REQ` | `protocol_write_local_tone` |
| `0x0405` | `PROTOCOL_CMD_DIALOGUE_STATUS_REQ` | `protocol_read_local_dialogue` |
| `0x0406` | `PROTOCOL_CMD_AUDIO_INTERUPTION_REQ` | `protocol_inter_local_dialogue` |
| `0x0409` | `PROTOCOL_CMD_AUDIO_MIC_ENABLE_REQ` | `protocol_audio_enable` |
| `0x040A` | `PROTOCOL_CMD_AUDIO_STOP_REQ` | `protocol_audio_stop` |
| `0x040B` | `PROTOCOL_CMD_AUDIO_TTS_ENABLE_REQ` | `protocol_audio_tts_enable` |
| `0x040E` | `PROTOCOL_CMD_TEXT2SPEECH_REQ` | `protocol_text_to_speech` |
| `0x0411` | `PROTOCOL_CMD_CHAT_TEXT_REQ` | `protocol_chat_text` |
| `0x0414` | `PROTOCOL_CMD_SPEAKER_PA_ENABLE_REQ` | `protocol_speaker_pa_enable` |
| `0x0802` | `PROTOCOL_CMD_READ_OTA_START` | `protocol_read_ota_start` |
| `0x0F01` | `PROTOCOL_CMD_FACTORY_TEST_START_REQ` | `uart_factory_initialize` |
| `0x0F02` | `PROTOCOL_CMD_FACTORY_WRITE_WIFI_INFO` | `uart_factory_wifi_info` |
| `0x0F03` | `PROTOCOL_CMD_FACTORY_READ_VERSION` | `uart_read_version` |
| `0x0F04` | `PROTOCOL_CMD_FACTORY_READ_WIFI_STATUS` | `uart_read_wifi_status` |
| `0x0F05` | `PROTOCOL_CMD_FACTORY_RAPID_TEST_CMD` | `uart_factory_rapid_test_cmd` |

### 9.2 Module → MCU (construction and sending of requests / notifications)

| Command code | Command macro | Send function |
|--------|--------|----------|
| `0x0106` | `PROTOCOL_CMD_TIME_SYNC` | `protocol_write_time` |
| `0x0107` | `PROTOCOL_CMD_MODEL_STATUS_CHANGE` | `protocol_write_model_status` |
| `0x0108` | `PROTOCOL_CMD_KEEPALIVE` | `protocol_write_ping` |
| `0x0109` | `PROTOCOL_CMD_TIMER_SWITCH` | `protocol_write_timer_switch` |
| `0x010A` | `PROTOCOL_CMD_RESET_NOTIFY_REQ` | `protocol_reset_notify` |
| `0x0304` | `PROTOCOL_CMD_PROP_READ` | `protocol_prop_read` |
| `0x0305` | `PROTOCOL_CMD_METHOD_WEITE` | `protocol_prop_write` |
| `0x0306` | `PROTOCOL_CMD_METHOD_INVOKE_ACTION` | `protocol_invoke_action` |
| `0x0307` | `PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL` | `protocol_req_notify_all` |
| `0x0407` | `PROTOCOL_CMD_WRITE_DIALOGUE_STATUS` | `protocol_write_talk_status` / `protocol_write_dialogue` |
| `0x0408` | `PROTOCOL_CMD_TTS_SENTENCE` | `protocol_write_tts_sentence` |
| `0x040C` | `PROTOCOL_CMD_AUDIO_ENABLE_NOTIFY_REQ` | `protocol_write_audio_enable_notify` |
| `0x040D` | `PROTOCOL_CMD_VOL_CHANGE_NOTIFY_REQ` | `protocol_write_vol_change_notify` |
| `0x040F` | `PROTOCOL_CMD_ASR_TEXT_REQ` | `protocol_write_asr_text` |
| `0x0412` | `PROTOCOL_CMD_CHAT_EMOTION_REQ` | `protocol_write_emotion_text` |
| `0x0413` | `PROTOCOL_CMD_WAKEUP_REQ` | `protocol_write_wakeup_status` |
| `0x0801` | `PROTOCOL_CMD_WRITE_OTA_START` | `xmodem_ota_start_at_protocol` |

### 9.3 Responses and response handling

| Command code | Command macro | Handler | Notes |
|--------|--------|----------|------|
| `0x8101` | `PROTOCOL_CMD_RAED_MAC_RSP` | `protocol_read_mac` | Sent back directly by the request handler |
| `0x8102` | `PROTOCOL_CMD_READ_TIME_RSP` | `protocol_read_time` | Same as above |
| `0x8103` | `PROTOCOL_CMD_READ_VERSION_RSP` | `protocol_read_version` | Same as above |
| `0x8104` | `PROTOCOL_CMD_MODEL_STATUS_RSP` | `protocol_read_wifi_status` | Same as above |
| `0x8105` | `PROTOCOL_CMD_MODEL_PID_RSP` | `protocol_read_pid` | Same as above |
| `0x810D` | `PROTOCOL_CMD_NET_STATUS_RSP` | `protocol_net_status_req` | Same as above |
| `0x8201` | `PROTOCOL_CMD_SET_MODEL_PID_RSP` | `protocol_write_pid` | Same as above |
| `0x8202` | `PROTOCOL_CMD_RESTART_RSP` | `protocol_restart` | Same as above |
| `0x8203` | `PROTOCOL_CMD_FACTORY_RESET_RSP` | `protocol_factory_reset` | Same as above |
| `0x8204` | `PROTOCOL_CMD_AUDIO_PARAMS_RSP` | `protocol_audio_params` | Same as above |
| `0x8205` | `PROTOCOL_CMD_MODULE_RUN_MODE_RSP` | `protocol_module_run_mode` | Same as above |
| `0x8301` | `PROTOCOL_CMD_PROP_CHANGE_REPORT_RSP` | `protocol_prop_change_rsp` | Replies after receiving `0x0301` |
| `0x8302` | `PROTOCOL_CMD_EVENT_TRIGGER_REPORT_RSP` | `protocol_event_notify_rsp` | Replies after receiving `0x0302` |
| `0x8303` | `PROTOCOL_CMD_PROP_NOTIFY_REPORT_RSP` | `protocol_prop_notify_rsp` | Replies after receiving `0x0303` |
| `0x8401` | `PROTOCOL_CMD_VOLUME_GET_RSP` | `protocol_read_local_volume` | Sent back directly by the request handler |
| `0x8402` | `PROTOCOL_CMD_VOLUME_SET_RSP` | `protocol_write_local_volume` | Same as above |
| `0x8403` | `PROTOCOL_CMD_TONE_GET_RSP` | `protocol_read_local_tone` | Same as above |
| `0x8404` | `PROTOCOL_CMD_TONE_SET_RSP` | `protocol_write_local_tone` | Same as above |
| `0x8405` | `PROTOCOL_CMD_DIALOGUE_STATUS_RSP` | `protocol_read_local_dialogue` | Same as above |
| `0x8406` | `PROTOCOL_CMD_AUDIO_INTERUPTION_RSP` | `protocol_inter_local_dialogue` | Same as above |
| `0x8409` | `PROTOCOL_CMD_AUDIO_MIC_ENABLE_RSP` | `protocol_audio_enable` | Same as above |
| `0x840A` | `PROTOCOL_CMD_AUDIO_STOP_RSP` | `protocol_audio_stop` | Same as above |
| `0x840B` | `PROTOCOL_CMD_AUDIO_TTS_ENABLE_RSP` | `protocol_audio_tts_enable` | Same as above |
| `0x840E` | `PROTOCOL_CMD_TEXT2SPEECH_RSP` | `protocol_text_to_speech` | Same as above |
| `0x8411` | `PROTOCOL_CMD_CHAT_TEXT_RSP` | `protocol_chat_text` | Same as above |
| `0x8414` | `PROTOCOL_CMD_SPEAKER_PA_ENABLE_RSP` | `protocol_speaker_pa_enable` | Same as above |
| `0x8801` | `PROTOCOL_CMD_WRITE_OTA_START_RSP` | `protocol_write_ota_start_rsp` | Callback in `xmodem_ota.c` |
| `0x8802` | `PROTOCOL_CMD_READ_OTA_START_RSP` | `protocol_read_ota_start` | Sent back by `uart_protocol_xmodem_send()` |
| `0x8F01` | `PROTOCOL_CMD_FACTORY_TEST_START_RSP` | `uart_factory_initialize_rsp` (static) | Sent back directly by the request handler |
| `0x8F02` | `PROTOCOL_CMD_FACTORY_WRITE_WIFI_INFO_RSP` | `uart_factory_write_wifi_info_rsp` (static) | Same as above |
| `0x8F03` | `PROTOCOL_CMD_FACTORY_READ_VERSION_RSP` | `uart_factory_read_version_rsp` (static) | Same as above |
| `0x8F04` | `PROTOCOL_CMD_FACTORY_READ_WIFI_STATUS_RSP` | `uart_factory_read_wifi_status_rsp` (static) | Same as above |
| `0x8F05` | `PROTOCOL_CMD_FACTORY_RAPID_TEST_CMD_RSP` | `uart_factory_rapid_test_cmd_rsp` (static) | Same as above |
| `0x8304` | `PROTOCOL_CMD_PROP_READ_RSP` | `protocol_prop_read_rsp_cb` | The MCU's response to `0x0304` |
| `0x8305` | `PROTOCOL_CMD_METHOD_WRITE_RSP` | `protocol_prop_write_rsp_cb` | The MCU's response to `0x0305` |
| `0x8306` | `PROTOCOL_CMD_METHOD_INVOKE_ACTION_RSP` | `protocol_invoke_action_rsp_cb` | The MCU's response to `0x0306` |
| `0x8307` | `PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL_RSP` | `protocol_req_notify_all_resp_cb` | The MCU's response to `0x0307` |
| `0x8106` | `PROTOCOL_CMD_TIME_SYNC_RSP` | — | The MCU replies to the module time synchronization |
| `0x8107` | `PROTOCOL_CMD_MODEL_STATUS_CHANGE_RSP` | — | The MCU replies to the status change |
| `0x8108` | `PROTOCOL_CMD_KEEPALIVE_RSP` | — | The module does not wait |
| `0x8109` | `PROTOCOL_CMD_TIMER_SWITCH_RSP` | — | The MCU replies to the timer switch |
| `0x810A` | `PROTOCOL_CMD_RESET_NOTIFY_RSP` | — | The MCU replies to the factory reset notification |
| `0x8407` | `PROTOCOL_CMD_WRITE_DIALOGUE_STATUS_RSP` | — | The MCU replies to the dialogue status |
| `0x8408` | `PROTOCOL_CMD_TTS_SENTENCE_RSP` | — | The MCU replies to a TTS fragment |
| `0x840C` | `PROTOCOL_CMD_AUDIO_ENABLE_NOTIFY_RES` | — | The module does not wait |
| `0x840D` | `PROTOCOL_CMD_VOL_CHANGE_NOTIFY_RSP` | — | The module does not wait |
| `0x840F` | `PROTOCOL_CMD_ASR_TEXT_RSP` | — | The MCU replies to an ASR fragment |
| `0x8412` | `PROTOCOL_CMD_CHAT_EMOTION_RSP` | — | The MCU replies to the emotion text |
| `0x8413` | `PROTOCOL_CMD_WAKEUP_RSP` | — | The MCU replies to the wake-up notification |

---

## 10. Related documents

- [MCU Firmware Upgrade Guide](MCU_OTA.md) — complete XModem OTA integration flow and 0x0801/0x0802 packet details
- [Quick Start](quick-start.md) — hardware pins and debug interfaces
- [Main application layer API](main.md) — interface description of the `uart_protocol` module
- [JoyInside cloud connection module](Joyinside.md) — how cloud messages map to UART commands

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
