# MCU 固件升级（OTA）说明

> [English](en/MCU_OTA.md) | 简体中文

## 1. 目的

本文档旨在明确 ESP32-S3 WiFi 模组通过 UART 将 MCU 固件下发给外部 MCU 的完整对接方案，包括协议交互流程、帧格式定义、XMODEM 传输规范及结果上报机制，为外部集成方（MCU 侧固件工程师、方案商）提供标准化的升级对接指导。

## 2. 适用范围

| 项目 | 说明 |
|------|------|
| **适用模组** | ESP32-S3 WiFi 模组（固件侧已集成 OTA + XMODEM 协议栈） |
| **适用对象** | 外部 MCU（通过 UART 与模组直连，需实现 XMODEM-CRC 接收端及 AT 帧协议） |
| **适用场景** | MCU 固件远程升级（云端下发 OTA action → 模组下载 → UART 下发至 MCU） |
| **不适用场景** | 模组自身固件升级（`type = "Firmware"`，走内部 HTTP OTA，不涉及 UART 下发） |
| **物理接口** | UART1（模组 TX: GPIO11, RX: GPIO12），默认波特率 115200，8N1，无流控；GPIO1 被拉低时上电固定使用 9600（见第 3.3 节） |
| **传输协议** | AT 帧协议（协商阶段）+ XMODEM-CRC（传输阶段），CRC16，块大小 128B 或 1024B |

## 3. 对接流程

### 3.1 总体流程

升级由云端下发的 **OTA action** 触发，分为两个阶段：

1. **AT 指令阶段**：模组与 MCU 通过自定义 AT 帧协议协商升级参数。
2. **XMODEM 阶段**：协商成功后，UART 切换为 XMODEM 传输模式，逐块推送固件。

> **重要：模组根据固件大小选择两套完全不同的 XMODEM 传输实现**（分界值 `1000000` 字节，即 1 MB，注意是十进制 100 万而非 1 MiB）：
>
> | 固件大小 | 缓存策略 | XMODEM 块大小 | 数据源 | 传输实现 |
> |----------|----------|---------------|--------|----------|
> | **< 1 MB** | 先整包下载到本地文件 `/mcu/<ver>.bin` | 128 字节（SOH）| 本地文件 | `xmodem_start()` |
> | **≥ 1 MB** | 不落盘，HTTP 边下边发（流式）| 1024 字节（STX）| HTTP 环形缓冲区 | `xmodem_serial_net_start()` |
>
> 这一分支同时决定了：块大小、块起始字符（SOH vs STX）、是否落盘、CRC32 与 MD5 的校验时机。MCU 侧接收逻辑必须**同时兼容 128 字节 SOH 块与 1024 字节 STX 块**（通过帧首字节区分），详见第 3.6 节。

```text
   云平台                模组(ESP32-S3)                    MCU
     │                        │                            │
     │  OTA action(固件信息)   │                            │
     │───────────────────────>│                            │
     │                        │  小包: 下载到 /mcu/<ver>.bin │
     │                        │        算 CRC32 后发 0x0801  │
     │                        │  大包: 直接发 0x0801(不落盘) │
     │                        │                            │
     │                        │  ① 0x0801 升级开始通知        │
     │                        │───────────────────────────>│
     │                        │  ① 0x8801 应答(仅记录日志)    │
     │                        │<───────────────────────────│
     │                        │                            │
     │                        │  ② 0x0802 请求固件参数        │
     │                        │<───────────────────────────│
     │                        │  ② 0x8802 应答(参数)+进入XMODEM│
     │                        │───────────────────────────>│
     │                        │                            │
     │                        │========= XMODEM 传输 =======│
     │                        │  <── 'C'(0x43) 请求 CRC 模式  │
     │                        │  ── SOH/STX 数据块 ──>        │
     │                        │  <── ACK / NACK ──           │
     │                        │        ...(循环)...          │
     │                        │  ── EOT ──>                  │
     │                        │  <── ACK ──                  │
     │                        │============================│
     │                        │                            │
     │  OTA 结果事件(成功/失败) │                            │
     │<───────────────────────│                            │
```

### 3.2 云端触发与模组侧处理

升级由云端下发的 **OTA action** 触发，模组在 `_action_out()` 中处理（`main/xiot_cloud/cloud.c`）。

#### OTA 服务对象模型

OTA 服务 `siid = SRV_OTA_ID (5)`，动作/事件与属性定义如下（`main/xiot_cloud/object_model.h`）：

| 名称 | ID | 说明 |
|------|-----|------|
| `SRV_OTA_ACT_UPDATE_FIRE_ID` | 1 | 升级动作（该服务仅有此一个动作） |
| `SRV_OTA_EVT_UPDATE_SUCCESS_ID` | 1 | 升级成功事件 |
| `SRV_OTA_EVT_UPDATE_FIALED_ID` | 2 | 升级失败事件（宏名原样拼写为 `FIALED`） |
| `SRV_OTA_EVT_UPDATE_PROGRESS_ID` | 3 | 升级进度事件 |

固件信息组合属性 `SRV_OTA_PROP_FIRE_INFO_ID (piid=7, combination)` 内含的子属性：

| piid | 名称 | 类型 | 对应 `xiot_ota_param_t` 字段 |
|------|------|------|------|
| 3 | `SRV_OTA_PROP_MD5_ID` | string | `md5` |
| 4 | `SRV_OTA_PROP_SHA256_ID` | string | `sha256` |
| 5 | `SRV_OTA_PROP_FIRE_VERSION_ID` | string | `version`（作为固件版本/文件名） |
| 6 | `SRV_OTA_PROP_FIRE_URL_ID` | string | `url`（下载地址） |
| 9 | `SRV_OTA_PROP_FIRE_TYPE_ID` | string | `type` |
| 10 | `SRV_OTA_PROP_FILE_SIZE_ID` | int32 | `fireware_size` |
| 11 | `SRV_OTA_PROP_DID_ID` | string | 目标设备 did（用于校验） |

> 另有 `SRV_OTA_PROP_PROGRESS_ID (2, u8)`、`SRV_OTA_PROP_CODE_ID (8, u8)`、`SRV_OTA_PROP_FIRE_INFO_ID (7, combination)` 用于结果上报与参数解析（见第 3.7 节）。

固件类型判定字符串（`strcasecmp`，大小写不敏感）：
- `"Firmware"` → 模组自身固件（`OTA_TYPE_MODULE`）；
- 其它（如 `"MCU-Firmware"`）→ 走 MCU UART 升级（`OTA_TYPE_MCU`）。

#### `_action_out` 处理步骤

1. 校验 action 的 `siid == SRV_OTA_ID`，取出 `SRV_OTA_PROP_FIRE_INFO_ID`（组合类型）与 `SRV_OTA_PROP_DID_ID`（字符串）。任一缺失，`status = -1`。
2. 校验 did 与本机 `did_get()` 一致，否则返回 `"did not match"`。
3. 调用 `xiot_check_ota_message()` 将组合属性解析进 `xiot_ota_param_t`；任一必填字段类型不符则返回 `"check ota message error"`。
4. **并发互斥**：若 `ota_active_type_get() != OTA_TYPE_NONE`（已有升级进行中），直接拒绝。模组升级与 MCU 升级不能并行。
5. 判断固件类型：
   - **模组固件**（`type == "Firmware"`）：`ota_active_type_set(OTA_TYPE_MODULE)`，调用 `ota_start()` 走 HTTP 内部升级，流程结束。
   - **MCU 固件**（其它 type）：按固件大小分两条路径（见下）。
6. **MCU 固件 —— 大包（`fireware_size >= 1000000`）**：不下载、不落盘。直接把 `xiot_ota_param_t` 拷贝到堆上，调用 `xmodem_ota_start_at_protocol(param)` 立即发送 `0x0801`（此时 `crc32` 尚为 0，校验在传输阶段用 MD5 完成，见第 3.6 节）。
7. **MCU 固件 —— 小包（`fireware_size < 1000000`）**：生成本地缓存路径 `/mcu/<version>.bin`（SPIFFS 分区）。读取 KV 中上一次的 OTA 参数（`JOYINSIDE_KV_MCU_OTA_PARAMS`，键名 `"fw_ota"`），用 `spiffs_delete_if_exist()` 删除其旧固件文件。`file_download_thread()` **异步**下载固件（独立线程），启动失败才立即返回 `"MCU firmware download failed"`。下载完成后在回调中：失败 → 上报 `OTA_STATE_FAIL` / `OTA_STATE_RESULT_DOWNLOAD_FAILED`，复位 `ota_active_type`；成功 → `joyinside_calculate_file_crc32()` 计算整包 CRC32，失败上报 `OTA_STATE_RESULT_VERFICATION_FAILED`；CRC32 完成后调用 `xmodem_ota_start_at_protocol(param)` 发送 `0x0801`。**无论大小包**，都会把本次参数写入 KV 持久化。
8. 通过 `xiot_action_result_iq_create()` 回复 action 执行结果给云端。

> **注意**：`0x0801` 的实际发送时机因大小包而不同——大包在 `_action_out` 内同步发送；小包在异步下载线程的回调里发送。MCU 侧不应假设收到云端指令后固定延时内就会收到 `0x0801`。

### 3.3 UART 物理层参数

| 项目 | 值 | 来源 |
|------|-----|------|
| 端口 | UART1（`UART_NUM_1`） | `uart_handler.c` |
| 波特率 | `CONFIG_JOYINSIDE_UART_BAUDRATE`（默认 `"115200"`）；GPIO1 为低时固定 9600 | `main/Kconfig.projbuild`、`uart_handler.c` |
| 数据位 | 8 | `UART_DATA_8_BITS` |
| 校验位 | 无 | `UART_PARITY_DISABLE` |
| 停止位 | 1 | `UART_STOP_BITS_1` |
| 流控 | 无 | `UART_HW_FLOWCTRL_DISABLE` |
| 模组 TX | **GPIO11** | `UART_TX_PIN` |
| 模组 RX | **GPIO12** | `UART_RX_PIN` |
| RX/TX 环形缓冲 | 各 1024 字节 | `uart_driver_install` |

> **备用波特率**：`uart_init()` 会读一次 GPIO1（`UART_STANDBY_BAUD_ENABLE_IO`，默认上拉）。GPIO1 为高时使用 `CONFIG_JOYINSIDE_UART_BAUDRATE`；为低时改用 `UART_STANDBY_BAUD_RATE`（9600）。采样只在上电初始化时进行一次，运行期不切换。集成时请确认 MCU 侧波特率与模组当前固件的编译配置、GPIO1 电平一致。

### 3.4 AT 帧协议格式

升级协商阶段使用统一的 AT 帧格式（`uart_send_frame()` / `on_frame_received()`）：

```text
+--------+--------+---------+---------+----------+-----------+---------+----------+
| 0x41   | 0x54   | Version | Version | ActionID | ActionID  | Len(H)  | Len(L)   |
| 'A'    | 'T'    |  (H)    |  (L)    |   (H)    |   (L)     |         |          |
+--------+--------+---------+---------+----------+-----------+---------+----------+
| Payload (Len 字节)                                        | Checksum (1 字节) |
+-----------------------------------------------------------+-------------------+
```

| 字段 | 长度 | 说明 |
|------|------|------|
| Header | 2 | 固定 `0x41 0x54`（"AT"） |
| Version | 2 | 大端，固定 `0x0001` |
| ActionID | 2 | 大端，命令字（见下表） |
| Length | 2 | 大端，Payload 字节数 |
| Payload | N | 可变，命令数据 |
| Checksum | 1 | 前面所有字节（Header..Payload）之和的低 8 位（`sum & 0xFF`） |

- **最小帧长 = 9 字节**（8 字节头 + 1 字节校验，Payload 为空时）。
- 单帧最大 **1024 字节**（`PROTOCOL_MAX_SIZE`），Payload 最大 **1015 字节**（`PROTOCOL_PAYLOAD_MAX_SIZE`，即 `PROTOCOL_MAX_SIZE - PROTOCOL_FRAME_OVERHEAD`）；发送侧帧缓冲同为 1024 字节（`uart_cmd_t.payload[PROTOCOL_MAX_SIZE]`）。
- 所有多字节整数字段均为**大端**。

#### 接收侧解析要点（供 MCU 侧对齐实现参考）

- 在环形缓冲中滑动查找 `0x41 0x54` 帧头；找到后先校验 Version 必须为 `0x0001`，否则丢弃并重新同步。
- 根据 Length 计算整帧长 `9 + payload_len`，数据不足则等待后续字节；到齐后帧长必须**严格等于**该值，否则返回 `ERROR_INVALID_FRAME`。
- 整帧到齐后校验 Checksum，不符返回 `ERROR_CHECKSUM`。
- 接收环形缓冲为 2048 字节（`PACKET_BUFFER_SIZE = 2 * PROTOCOL_MAX_SIZE`）。解析出的帧长超过该上限时丢弃 9 字节后重新同步；Payload 超过 1015 的帧在 `on_frame_received()` 中按 `ERROR_INVALID_FRAME` 丢弃。

#### OTA 相关命令字

| 命令字 | 方向 | 含义 |
|--------|------|------|
| `0x0801` `PROTOCOL_CMD_WRITE_OTA_START` | 模组 → MCU | 升级开始通知（携带固件参数） |
| `0x8801` `PROTOCOL_CMD_WRITE_OTA_START_RSP` | MCU → 模组 | 升级开始应答 |
| `0x0802` `PROTOCOL_CMD_READ_OTA_START` | MCU → 模组 | 请求固件参数（准备接收） |
| `0x8802` `PROTOCOL_CMD_READ_OTA_START_RSP` | 模组 → MCU | 固件参数应答（该帧发出前模组已切到 XMODEM 模式） |

### 3.5 AT 阶段报文详解

#### `0x0801` 升级开始通知（模组 → MCU）

由 `xmodem_ota_start_at_protocol()` 构造。Payload 结构：

| 偏移 | 长度 | 字段 | 说明 |
|------|------|------|------|
| 0 | 4 | firmware_size | 大端 uint32，固件总字节数 |
| 4 | 1 | version_len | 版本号字符串长度（`strlen`，不含 `\0`） |
| 5 | version_len | version | 版本号字符串（不含 `\0`） |
| 5+n | 4 | crc32 | 大端 uint32，整包 CRC32 |
| 9+n | 32 | md5 | MD5 字符串（固定拷贝 `XMODEM_OTA_MD5_MAX_LEN = 32` 字节） |

> **细节**：
> - `crc32` 字段对**大包（≥1MB）为 0**（大包发 `0x0801` 时尚未计算 CRC32），对小包为整包 CRC32。MCU 侧对大包不应依赖此字段。
> - md5 固定按 32 字节拷贝（MD5 十六进制串长度）。
> - 该帧通过 `uart_protocol_send()` 下发，`rsp_action_id = 0x8801`，等待应答超时 **400 ms**（`PROTOCOL_PROP_OTA_START_RSP_TIMEOUT_MS`）。

#### `0x8801` 升级开始应答（MCU → 模组）

| 偏移 | 长度 | 字段 | 说明 |
|------|------|------|------|
| 0 | 1 | result | `0x00` 允许升级；非 0 表示忙/拒绝 |

> **关键细节**：模组收到 `0x8801` 后，`protocol_write_ota_start_rsp()` **仅打印日志并释放 `user_data`，并不会因此进入 XMODEM**。真正触发传输的是后续 MCU 主动发送的 `0x0802`。因此：
> - MCU 回 `0x00` 表示接受本次升级；
> - 无论 result 是否为 0，模组都不会在这一步启动 XMODEM；
> - 若超过 400 ms 未收到 `0x8801`，模组按超时处理（释放本次 `0x0801` 的 `user_data`），但**不会**因超时中止后续 `0x0802` 流程——`0x0802` 由 MCU 自主发起。

#### `0x0802` 请求固件参数（MCU → 模组）

MCU 在准备好接收固件（分配好接收缓冲/擦好 Flash 分区）后**主动**发起。Payload 结构：

| 偏移 | 长度 | 字段 | 说明 |
|------|------|------|------|
| 0 | 1 | version_len | 版本号长度 |
| 1 | version_len（≤31） | version | 版本号字符串（模组最多拷贝 31 字节，内容不参与选参） |

> **注意（实现细节/坑）**：模组 `protocol_read_ota_start()` 中按 `memcpy(version, &data[1], version_len < XMODEM_OTA_VERSION_MAX_LEN ? version_len : XMODEM_OTA_VERSION_MAX_LEN - 1)` 解析，即最多拷贝 31 字节（`XMODEM_OTA_VERSION_MAX_LEN = 32`）。代码**没有**校验 `version_len` 是否超出本帧 Payload 长度：`version_len` 填得过大时会读到 Payload 之后的缓冲内容（接收缓冲为 1015 字节零初始化，不会越出缓冲区，但读到的是无效数据）。另外该 `version` 局部变量仅用于拷贝，**并未参与参数匹配**——模组无条件读取 KV 中最近一次保存的参数。MCU 侧只需让 `version_len` 等于实际字符串长度即可，version 内容不影响模组选参。

#### `0x8802` 固件参数应答（模组 → MCU）

模组在 `protocol_read_ota_start()` 中回填校验参数，**成功时先切到 XMODEM 模式（含收发缓冲 flush），再用 `uart_protocol_xmodem_send()` 把该帧发出**（该接口绕过 AT 发送队列与模式检查）：

| 偏移 | 长度 | 字段 | 说明 |
|------|------|------|------|
| 0 | 1 | result | **`0x01` 成功；`0x00` 失败** |
| 1 | 4 | firmware_size | 大端 uint32 |
| 5 | 1 | version_len | 版本号长度（`strlen(version)`） |
| 6 | n | version | 版本号字符串 |
| 6+n | 4 | crc32 | 大端 uint32 |
| 10+n | 32 | md5 | MD5 字符串（固定拷贝 32 字节） |

> **result 语义与 `0x8801` 相反**：这里 `0x01` 才是成功。失败时模组只回 1 字节 `result = 0x00`，后面不带其它字段（`send_offset = 1`）。

处理逻辑要点（`protocol_read_ota_start()`）：

1. 从 KV 读参数失败 → 回 `result = 0x00`。
2. `ota_active_type_set(OTA_TYPE_MCU)` 标记进入 MCU 升级。
3. **CRC32 重算仅针对小包**：`if (fireware_size < 1000*1000)` 才重新 `joyinside_calculate_file_crc32()`；大包不重算（沿用 KV 中的值，通常为 0，靠 MD5 校验）。
4. 按固件大小进入对应 XMODEM 模式：
   - `>= 1000*1000` → `uart_enter_xmodem_1k_mode(url, md5)`（1K 流式，走 HTTP）；
   - `< 1000*1000` → `uart_enter_xmodem_mode(fireware_path, fireware_size)`（128 字节，本地文件）。
5. 进入 XMODEM 失败（如打开文件失败、启动线程失败）→ 回 `result = 0x00`，且不进入 XMODEM。

> **进入 XMODEM 的副作用**：`uart_enter_xmodem_mode` / `uart_enter_xmodem_1k_mode` 会先 `uart_wait_tx_done` + `uart_flush` + `uart_flush_input` 清空收发缓冲，然后把 UART 模式切到 `UART_PROTOCOL_MODE_XMODEM(_NET)`。切换后：AT 帧的发送（`uart_protocol_raw_send` / `uart_transceiver_send`）会被拒绝，接收主循环 `uart_recvive_task` 不再解析 AT 帧而是让位给独立的 XMODEM 传输线程。

### 3.6 XMODEM 传输阶段

模组作为 **发送端（Transmitter）**，MCU 作为 **接收端（Receiver）**。采用 **XMODEM-CRC**（CRC16）。块大小由固件大小决定（见第 3.1 节）。CRC 算法为 CRC-16/XMODEM：多项式 `0x1021`、初值 `0x0000`、输入输出不反射、无异或输出（`xmodem_calculate_crc()`）。

#### 控制字符

| 名称 | 值 | 说明 |
|------|-----|------|
| SOH | `0x01` | **128 字节**数据块起始（小包模式） |
| STX | `0x02` | **1024 字节**数据块起始（大包/1K 模式） |
| EOT | `0x04` | 传输结束 |
| ACK | `0x06` | 接收正确 |
| NACK | `0x15` | 接收错误，需重传 |
| ETB | `0x17` | 传输块结束（当前流程未主动使用） |
| CAN | `0x18` | 取消传输 |
| CTRL_Z | `0x1A` | 填充字节（当前块不足整块时补齐） |
| 'C' / CRC16 | `0x43` | 接收端请求 CRC 模式 |

#### 数据块格式

**128 字节块（SOH，小包）= 133 字节：**

```text
+-----+------+-----------+------------------+---------+---------+
| SOH | ID   | 255 - ID  | Data (128 字节)   | CRC(H)  | CRC(L)  |
| 0x01|      |           |                  |         |         |
+-----+------+-----------+------------------+---------+---------+
```

**1024 字节块（STX，大包）= 1029 字节：**

```text
+-----+------+-----------+------------------+---------+---------+
| STX | ID   | 255 - ID  | Data (1024 字节)  | CRC(H)  | CRC(L)  |
| 0x02|      |           |                  |         |         |
+-----+------+-----------+------------------+---------+---------+
```

| 字段 | 长度 | 说明 |
|------|------|------|
| 起始符 | 1 | 小包 `SOH(0x01)`，大包 `STX(0x02)` |
| ID | 1 | 块序号，从 1 开始，到 0xFF 后**回绕到 0x01**（不使用 0） |
| ~ID | 1 | 块序号的反码，模组按 `0xFF - ID` 计算 |
| Data | 128 或 1024 | 固件数据，不足整块用 `0x1A`（`CTRL_Z`）填充 |
| CRC | 2 | CRC16，**大端**（先高字节后低字节） |

> **填充与整包对齐（重要）**：
>
> - **填充字节是 `0x1A`（`CTRL_Z`），不是 `0xFF`**。两个数据源回调（`xmodem_get_fireware_data()`、`xmodem_serial_net_get_data()`）都用 `memset(buffer + copied, 0x1A, buffer_size - copied)` 补齐当前块；文件读越界时整块都是 `0x1A`。
> - **小包（128B，本地文件）**：`xmodem_start()` 计算 `ota_file_size = fireware_size + XMODEM_BLOCK_SIZE - (fireware_size % XMODEM_BLOCK_SIZE)`，这里 `XMODEM_BLOCK_SIZE` 为 **1024**（不是 128）。因此传输总长按 1024 粒度向上取整，**即使 `fireware_size % 1024 == 0` 也会多加 1024 字节**，随后按 128 字节块发送。
> - **大包（1K，HTTP）**：`content_len % 1024 == 0` 时 `padded_size = content_len`，否则 `padded_size = content_len + 1024 - content_len % 1024`（整除时**不**多加块）。
> - 无论哪种模式，MCU 收到的**总字节数都是块大小的整数倍**，可能大于真实固件大小；MCU 侧应以 `0x8802` 中的 `firmware_size` 为准截断，多出的 `0x1A` 填充字节丢弃。

#### MCU 侧交互步骤

1. 收到 `0x8802`（`result = 0x01`）后，MCU 周期性向模组发送 `'C'`（0x43），请求以 CRC 模式开始。
2. 模组收到 `'C'` 后开始逐块发送数据块（小包 SOH/128B，大包 STX/1024B）。
3. 每收到一个数据块，MCU 校验起始符、块序号、序号反码与 CRC16：
   - 正确回 `ACK`（0x06），模组推进到下一块；
   - 错误回 `NACK`（0x15），模组**重传当前块**（见重试机制）。
4. 全部数据块发送完毕后（`payload_pos >= payload_size`），模组发送 `EOT`（0x04）。
5. MCU 回 `ACK` 确认，模组进入 `COMPLETE`，传输完成。

> **模组状态机细节**（`xmodem_transmit_process()`）：
> - 等待 `'C'` 阶段只接受字节 `0x43`，其它字节忽略。
> - 等待 ACK 阶段：收到 `ACK` 推进；收到 `NACK` 转入重传；**其它字节被忽略**（打印日志后继续等），不会误判为失败。
> - 序号回绕：`packet_id == 0xFF` 后下一个是 `0x01`。

#### 超时与重试（模组侧）

| 参数 | 宏 | 值 |
|------|-----|-----|
| 等待 `'C'` / 单块写窗口 | `WRITE_BLOCK_TIMEOUT` | 60000 ms |
| 等待 ACK 超时 | `TRANSFER_ACK_TIMEOUT` | 6000 ms |
| 等待 EOT ACK 超时 | `TRANSFER_EOT_TIMEOUT` | 10000 ms |
| 单块最大重试次数 | `WRITE_BLOCK_MAX_RETRIES` | 5（宏值，见下） |

- 单块在 ACK 超时或收到 NACK 后进入 `WRITE_BLOCK_FAILED`，`write_block_retries` 自增并重传；判定条件是 `write_block_retries > WRITE_BLOCK_MAX_RETRIES`（即 `> 5`），所以**实际最多重传 6 次**（宏值 5）后才进入 `ABOUT_TRANSFER`。
- 进入 `ABOUT_TRANSFER` 时模组发送 `CAN`（0x18）中止传输，并向云端上报升级失败。
- EOT 应答超时（10s）同样转 `ABOUT_TRANSFER` 中止。

#### 两种模式的数据来源与完整性校验

**小包模式（128B，本地文件）**：
- 数据由 `xmodem_get_fireware_data()` 从本地文件 `lseek + read` 提供，尾部用 `0x1A` 填充（文件读越界时整块为 `0x1A`）。
- 完整性依赖**下载时/`0x0802` 阶段计算的 CRC32**（已在 `0x0801`/`0x8802` 中带给 MCU）。
- 传输本身不再做 MD5 校验；建议 MCU 侧用 CRC32（或 MD5）做整包二次校验。

**大包模式（1K，HTTP 流式）**：
- HTTP 下载线程 `hal_http_download` → `http_download_recv_cb` 写入 16 KB 环形缓冲区；XMODEM 线程 `xmodem_serial_net_get_data` 从缓冲区取数据边发边算 MD5。
- `content_length` 由首个 HTTP 回调确定，XMODEM 线程最多等 **30s**；超时/错误则中止。
- HTTP 失败自动重试，最多 `XMODEM_HTTP_MAX_RETRY = 8` 次，每次间隔 4000 ms，支持断点续传（带 `offset`）。
- 传输完成后 `xmodem_verify_md5_checksum()` 对**边下边算的 MD5** 与云端 MD5 比对（`strcasecmp`）。注意：MD5 不匹配仅打印错误日志，**不改变** `transmit_success`——只要 XMODEM 状态机到达 `COMPLETE` 即按成功上报。整包正确性最终仍以 MCU 侧校验为准。

### 3.7 升级结果上报

模组通过 `cloud_ota_state_report(usr, state, result, percent)` 以 OTA 事件（`siid = SRV_OTA_ID`）向云端上报，事件固定携带 `SRV_OTA_PROP_DID_ID` + 一个结果字段：

| 状态 (`ota_state`) | eiid | 携带字段 | 触发条件 |
|--------------------|------|----------|----------|
| `OTA_STATE_IN_PROGRESS (1)` | `SRV_OTA_EVT_UPDATE_PROGRESS_ID (3)` | `SRV_OTA_PROP_PROGRESS_ID`(u8, 百分比) | 传输过程中 |
| `OTA_STATE_SUCCESS (2)` | `SRV_OTA_EVT_UPDATE_SUCCESS_ID (1)` | `SRV_OTA_PROP_FIRE_VERSION_ID`(string, 新版本) | 状态机 `COMPLETE` |
| `OTA_STATE_FAIL (3)` | `SRV_OTA_EVT_UPDATE_FIALED_ID (2)` | `SRV_OTA_PROP_CODE_ID`(u8, 错误码) | 状态机 `ABOUT_TRANSFER` / 各类失败 |

进度上报细节：
- 每变化 **≥ 5%** 才上报一次。小包（本地文件）把计算值钳到 99 后再上报，因此 `IN_PROGRESS` 最大 99%；大包（HTTP 流式）在计算值达到 100 时会以 `IN_PROGRESS` **上报一次 100**（随后 `SUCCESS` 再报 100），其内部记录值被回写为 99 以避免重复上报。
- 小包按文件读指针 `lseek(...,SEEK_CUR)` 占比计算；大包按 `download_size / img_size` 计算。

失败错误码：

| 场景 | 错误码 |
|------|--------|
| 下载失败 | `OTA_STATE_RESULT_DOWNLOAD_FAILED (1)` |
| CRC32 校验失败 | `OTA_STATE_RESULT_VERFICATION_FAILED (2)` |
| XMODEM 传输中止 | `OTA_STATE_RESULT_WRITE_FLASH_FAILED (5)` |

- `OTA_STATE_SUCCESS` / `OTA_STATE_FAIL` 上报时会 `ota_active_type_set(OTA_TYPE_NONE)` 复位，释放 OTA 互斥。
- **传输线程退出后的收尾**：退出 XMODEM 模式（`uart_exit_xmodem_mode` / `uart_exit_xmodem_net_mode`），恢复 AT 通信；上报成功/失败事件；`vTaskDelay(pdMS_TO_TICKS(10000))` 后调用 `reset_req_notify_all_timeout(10)`（单参数，单位秒）触发一次属性全量上报（约升级结束 10 秒后）。

### 3.8 KV 持久化与断点/重入

`JOYINSIDE_KV_MCU_OTA_PARAMS`（`"fw_ota"`）保存最近一次的 `xiot_ota_param_t`（url/version/md5/sha256/type/fireware_path/crc32/fireware_size）。其作用：

- **文件清理**：新的小包升级开始前，用上次记录删除旧的 `.bin` 缓存文件。
- **MCU 主动重连/重入**：MCU 发送 `0x0802` 请求固件参数时，模组在 `protocol_read_ota_start()` 中**从 KV 读回参数**，据此重建 `0x8802` 应答并进入 XMODEM。因此即使模组重启，只要 KV 参数（及小包场景下的固件文件）仍在，MCU 侧仍可通过 `0x0802` 重新拉起 XMODEM 传输。
- **`0x0802` 阶段的 CRC32 重算**：仅对小包（`< 1MB`）重算。

## 4. 注意事项

### 4.1 兼容性要求

1. **同时兼容两种块**：根据帧首字节区分 `SOH(0x01)/128B` 与 `STX(0x02)/1024B`，两者都是 CRC16、大端、`0x1A` 填充。接收端必须能处理两种块大小。
2. **大包 CRC32 为 0**：解析 `0x0801` 时校验固件大小/版本/MD5，大包场景 CRC32 字段可能为 0，**不应据此拒绝升级**。
3. 注意块序号 `0xFF` 后回绕到 `0x01`（不使用 0）。

### 4.2 时序与超时

1. 收到 `0x0801` 后应在 **400 ms 内**通过 `0x8801` 应答（`result = 0x00` 表示接受）。
2. `0x0801` 的发送时机因大小包而不同（大包同步发、小包异步回调发），**不应假设固定延时**。
3. 收到 `0x8802` 后应立即进入 XMODEM 接收流程，周期性发送 `'C'`（0x43）触发传输。

### 4.3 数据完整性

1. **以 `0x8802` 中的 `firmware_size` 为准截断**接收数据，丢弃尾部 `0x1A` 填充字节。
2. 小包模式按 **1024** 字节粒度向上取整（不是 128），`fireware_size % 1024 == 0` 时仍会多加 1024 字节填充，需处理此边界；大包模式整除时不多加块。
3. 建议用 `0x8802` 携带的 CRC32（小包）或 MD5 做整包完整性二次校验，再执行固件切换与重启。
4. **大包模式 MD5 不匹配不改变 `transmit_success`**，最终正确性以 MCU 侧校验为准。

### 4.4 模式切换与恢复

1. 进入/退出 XMODEM 时模组会 flush 收发缓冲（`uart_wait_tx_done` + `uart_flush` + `uart_flush_input`），MCU 侧应注意缓冲清空可能导致的丢字节。
2. XMODEM 期间 AT 帧收发被拒绝，接收主循环让位给独立传输线程。
3. 升级结束约 **10 秒**后模组发起属性全量上报，MCU 侧应能正常响应恢复后的 AT 通信。

### 4.5 `0x8801` / `0x8802` result 语义区分

- `0x8801` result：`0x00` = 成功/接受。模组仅打印日志，**不因此进入 XMODEM**。
- `0x8802` result：**`0x01` = 成功**（语义相反）。`0x00` 时只回 1 字节，不带后续字段。
- MCU 侧收到 `0x8802` 时应以 `result == 0x01` 判断是否可进入 XMODEM。

### 4.6 并发互斥

- 模组升级与 MCU 升级共用 `ota_active_type` 标记，设计上不能并行；云端新下发的 OTA action 在标记非 `OTA_TYPE_NONE` 时会被拒绝，返回 `"模组OTA中，请稍后..."` 或 `"MCU OTA中，请稍后..."`。
- **置位时机差异**：模组升级在 `_action_out()` 里立即 `ota_active_type_set(OTA_TYPE_MODULE)`；MCU 升级要等到 `protocol_read_ota_start()` 收到 MCU 的 `0x0802` 才置 `OTA_TYPE_MCU`。因此在"云端已下发 → 模组下载 → MCU 发 `0x0802`"这段窗口内，`ota_active_type_get()` 仍为 `OTA_TYPE_NONE`，理论上允许第二个 OTA action 进入。MCU 侧应尽快发起 `0x0802` 以闭合该窗口。

## 5. 附录

### 5.1 术语与缩略语

| 术语 | 全称 / 取值 | 说明 |
|------|-------------|------|
| OTA | Over-The-Air | 空中固件升级 |
| 模组 | ESP32-S3 WiFi Module | 升级发送端，负责从云端下载固件并经 UART 下发 |
| MCU | Micro Controller Unit | 外部单片机，升级接收端 |
| AT 帧 | — | 协商阶段使用的自定义帧协议（帧头 `0x41 0x54`） |
| XMODEM-CRC | — | 传输阶段协议，CRC16 校验，块大小 128B/1024B |
| 小包 | `fireware_size < 1000000`（< 1 MB） | 先落盘 `/mcu/<ver>.bin`，128 字节 SOH 块，本地文件为数据源 |
| 大包 | `fireware_size >= 1000000`（≥ 1 MB） | 不落盘，1024 字节 STX 块，HTTP 边下边发 |
| SOH / STX | `0x01` / `0x02` | 128B / 1024B 数据块起始符 |
| siid / aiid / eiid / piid | — | 云端对象模型的 服务 / 动作 / 事件 / 属性 ID |
| KV | Key-Value Store | 参数持久化存储（`JOYINSIDE_KV_MCU_OTA_PARAMS`，键 `"fw_ota"`） |

### 5.2 命令字与控制字速查

**AT 阶段命令字：**

| 命令字 | 名称 | 方向 | 关键点 |
|--------|------|------|--------|
| `0x0801` | `WRITE_OTA_START` | 模组 → MCU | 升级开始通知，携带固件参数；等待 `0x8801` 应答超时 400 ms |
| `0x8801` | `WRITE_OTA_START_RSP` | MCU → 模组 | 升级开始应答，`result=0x00` 表示接受；模组仅记录日志，不据此进入 XMODEM |
| `0x0802` | `READ_OTA_START` | MCU → 模组 | MCU 准备好后主动请求固件参数 |
| `0x8802` | `READ_OTA_START_RSP` | 模组 → MCU | 参数应答，`result=0x01` 表示成功；该帧发出前模组已切到 XMODEM 模式 |

**XMODEM 控制字符：**

| 名称 | 值 | 含义 |
|------|-----|------|
| SOH | `0x01` | 128 字节数据块起始（小包） |
| STX | `0x02` | 1024 字节数据块起始（大包） |
| EOT | `0x04` | 传输结束 |
| ACK | `0x06` | 接收正确 |
| NACK | `0x15` | 接收错误，请求重传 |
| CAN | `0x18` | 取消传输（超重试 / EOT 超时时模组发送） |
| CTRL_Z | `0x1A` | 填充字节（不足整块时补齐） |
| 'C' | `0x43` | 接收端请求 CRC 模式 |

### 5.3 状态码、错误码与超时汇总

**上报状态与事件（`siid = SRV_OTA_ID`）：**

| 状态 | 值 | eiid | 携带字段 |
|------|-----|------|----------|
| `OTA_STATE_IN_PROGRESS` | 1 | `SRV_OTA_EVT_UPDATE_PROGRESS_ID(3)` | 进度百分比（每 ≥5% 上报；小包 ≤99%，大包可能报一次 100） |
| `OTA_STATE_SUCCESS` | 2 | `SRV_OTA_EVT_UPDATE_SUCCESS_ID(1)` | 新版本号 |
| `OTA_STATE_FAIL` | 3 | `SRV_OTA_EVT_UPDATE_FIALED_ID(2)` | 错误码 |

**失败错误码：**

| 错误码 | 值 | 场景 |
|--------|-----|------|
| `OTA_STATE_RESULT_DOWNLOAD_FAILED` | 1 | 固件下载失败 |
| `OTA_STATE_RESULT_VERFICATION_FAILED` | 2 | CRC32 校验失败 |
| `OTA_STATE_RESULT_WRITE_FLASH_FAILED` | 5 | XMODEM 传输中止 |

**关键超时与重试参数：**

| 参数 | 值 | 适用阶段 |
|------|-----|----------|
| `0x8801` 应答超时 | 400 ms | AT 阶段 |
| `WRITE_BLOCK_TIMEOUT`（等 `'C'` / 单块写窗口） | 60000 ms | XMODEM |
| `TRANSFER_ACK_TIMEOUT`（等 ACK） | 6000 ms | XMODEM |
| `TRANSFER_EOT_TIMEOUT`（等 EOT ACK） | 10000 ms | XMODEM |
| `WRITE_BLOCK_MAX_RETRIES`（单块最大重试宏值，实际重传 6 次） | 5 | XMODEM |
| HTTP `content_length` 等待 | 30 s | 大包 |
| `XMODEM_HTTP_MAX_RETRY`（HTTP 重试，间隔 4000 ms） | 8 次 | 大包 |
| 升级结束后属性全量上报延时 | 10 s | 收尾 |

### 5.4 MCU 侧对接检查清单

- [ ] UART 参数与模组一致：波特率默认 115200（`CONFIG_JOYINSIDE_UART_BAUDRATE`，各 vendor 配置均为 115200），若 GPIO1 被拉低则为 9600；8N1、无流控。
- [ ] 实现 AT 帧解析：帧头 `0x41 0x54`、Version=`0x0001`、大端字段、校验和为前序字节之和低 8 位。
- [ ] 单帧不超过 1024 字节、Payload 不超过 1015 字节。
- [ ] 收到 `0x0801` 在 400 ms 内回 `0x8801`（`result=0x00` 接受）。
- [ ] 准备好接收缓冲/擦好 Flash 后主动发送 `0x0802`。
- [ ] 收到 `0x8802` 且 `result==0x01` 后周期性发送 `'C'`（0x43）启动 XMODEM。
- [ ] 同时兼容 128B(SOH) 与 1024B(STX) 两种块，均为 CRC16 + 大端 + `0x1A` 填充。
- [ ] 校验块起始符、块序号、序号反码、CRC16，正确回 ACK、错误回 NACK。
- [ ] 处理块序号 `0xFF → 0x01` 回绕。
- [ ] 按 `0x8802` 的 `firmware_size` 截断，丢弃尾部 `0x1A` 填充。
- [ ] 整包二次校验：小包用 CRC32（或 MD5），大包用 MD5。
- [ ] 校验通过后再执行固件切换与重启。

## 6. 常见问题（FAQ）

**Q1：收到云端 OTA 指令后，多久会收到 `0x0801`？**
不固定。大包在 `_action_out` 内同步发送，小包在异步下载线程回调里发送。MCU 侧不应假设固定延时。

**Q2：`0x8801` 和 `0x8802` 的 result 语义为什么不同？**
`0x8801` 的 `result=0x00` 表示接受；`0x8802` 的 `result=0x01` 才表示成功，语义相反，切勿混用。

**Q3：`0x0801` 中的 CRC32 字段为 0 正常吗？**
大包（≥1MB）场景正常——发送 `0x0801` 时尚未计算 CRC32，完整性靠 MD5 保证。MCU 侧不应据此拒绝升级。

**Q4：为什么收到的总字节数比 `firmware_size` 大？**
XMODEM 按块大小向上取整、尾部用 `0x1A`（`CTRL_Z`）填充，不是 `0xFF`。请以 `0x8802` 的 `firmware_size` 为准截断。注意小包按 1024 字节粒度取整，`firmware_size % 1024 == 0` 时仍会多加 1024 字节填充；大包整除时不多加块。

**Q5：大包模式模组报告成功，但 MD5 不匹配怎么办？**
模组大包场景下 MD5 不匹配仅打印日志、不改变成功判定，只要 XMODEM 到达 `COMPLETE` 即按成功上报。整包正确性最终以 MCU 侧校验为准，务必自行校验后再切换固件。

**Q6：模组中途重启，升级还能继续吗？**
可以。只要 KV 参数（及小包场景下的 `.bin` 文件）仍在，MCU 重新发送 `0x0802` 即可让模组从 KV 重建 `0x8802` 应答并重新拉起 XMODEM 传输。

**Q7：进入/退出 XMODEM 时为何会丢字节？**
模组切换模式时会 `uart_wait_tx_done` + `uart_flush` + `uart_flush_input` 清空收发缓冲。MCU 侧应注意此时缓冲被清空，避免在切换瞬间依赖残留数据。

## 7. 修订历史

| 版本 | 日期 | 修订人 | 说明 |
|------|------|--------|------|
| v1.0 | 2026-07-10 | zhaoxing | 首次发布：按标准规范整理升级流程，补充术语、速查表、检查清单与 FAQ |
| v1.1 | 2026-11-23 | 文档组 | 按 v1.7.19 源码校订：填充字节 `0xFF`→`0x1A`、帧/Payload 上限、物模型宏名、`0x0802` 解析、`reset_req_notify_all_timeout()` 签名、GPIO1 备用波特率、重试次数 |

---

## 相关文档

- [模组 OTA 实现说明](OTA.md) — 模组（ESP32-S3）自身固件升级
- [UART 协议规范](uart-protocol.md) — AT 帧格式与命令字
- [快速开始](quick-start.md) — 构建、烧录与串口
- [Main 应用层 API](main.md) — `uart_protocol` / `xiot_cloud` 模块接口
- [构建与发布](build-and-release.md) — 分区表与固件产物

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*