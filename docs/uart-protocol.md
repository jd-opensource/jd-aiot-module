# UART 协议规范
> [English](en/uart-protocol.md) | 简体中文

本文描述模组与主控 MCU 之间的 UART 通信协议。内容基于 [`main/uart_protocol/`](../main/uart_protocol/) 源码整理，供 MCU 侧对接、模组固件开发与联调排查时查阅。

> MCU 固件升级（XModem OTA）的完整对接流程另见 [MCU 固件升级说明](MCU_OTA.md)，本文只描述其命令字在协议中的位置与报文结构。

---

## 1. 物理层

| 项目 | 值 | 来源 |
|------|-----|------|
| 端口 | UART1（`UART_NUM_1`） | `uart_handler.c` |
| 波特率 | `CONFIG_JOYINSIDE_UART_BAUDRATE`（默认 `"115200"`） | `main/Kconfig.projbuild` |
| 数据位 | 8 | `UART_DATA_8_BITS` |
| 校验位 | 无 | `UART_PARITY_DISABLE` |
| 停止位 | 1 | `UART_STOP_BITS_1` |
| 流控 | 无 | `UART_HW_FLOWCTRL_DISABLE` |
| 模组 TX | **GPIO11** | `UART_TX_PIN` |
| 模组 RX | **GPIO12** | `UART_RX_PIN` |
| 收发缓冲 | 各 1024 字节 | `UART_RX_BUF_SIZE` / `UART_TX_BUF_SIZE` |

`CONFIG_JOYINSIDE_UART_BAUDRATE` 是字符串型 Kconfig，可在编译时改成任意合法波特率；仓库内 `sdkconfig.defaults` 与 `configs/` 下的所有厂商配置当前均为 `115200`。修改后 MCU 侧必须同步。

### 1.1 备用波特率引脚（GPIO1）

模组上电初始化 UART 时会读取 **GPIO1**（`UART_STANDBY_BAUD_ENABLE_IO`，内部上拉）：

| GPIO1 电平 | 实际波特率 |
|-----------|-----------|
| 高（默认） | 使用 `CONFIG_JOYINSIDE_UART_BAUDRATE`，默认 115200 |
| 低 | 固定切换到 **9600**（`UART_STANDBY_BAUD_RATE`） |

该引脚用于兼容仅支持 9600 波特率的主控。采样只在 `uart_init()` 中执行一次，运行期不切换，MCU 侧需按同一规则确定自身波特率。

---

## 2. 帧格式

所有 AT 协议报文（XModem 传输阶段除外）使用统一帧格式：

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
| Header | 2 | 固定 `0x41 0x54`（ASCII `"AT"`，合并为 `UART_PROTOCOL_HEADER = 0x4154`） |
| Version | 2 | 大端，固定 `0x0001`（`UART_PROTOCOL_VERSION`） |
| ActionID | 2 | 大端，命令字 |
| Length | 2 | 大端，Payload 字节数 |
| Payload | N | 命令数据，可为空 |
| Checksum | 1 | Header 到 Payload 末尾所有字节之和的低 8 位（`sum & 0xFF`） |

### 2.1 约束

| 项目 | 值 | 常量 |
|------|-----|------|
| 最小帧长 | 9 字节（空载荷） | `PROTOCOL_FRAME_OVERHEAD` / `MIN_PACKET_SIZE` |
| Payload 上限 | **1015 字节** | `PROTOCOL_PAYLOAD_MAX_SIZE` |
| 单帧上限 | **1024 字节** | `PROTOCOL_MAX_SIZE` |
| 接收缓冲 | 2048 字节 | `PACKET_BUFFER_SIZE`（`2 * PROTOCOL_MAX_SIZE`） |
| 多字节整数 | 全部大端 | `READ_*_BE` / `PAYLOAD_SET_*` |

接收侧校验规则（`on_frame_received()`）：

1. 帧长至少 9 字节，否则返回 `ERROR_INVALID_FRAME`。
2. 帧头必须为 `0x4154`，Version 必须为 `0x0001`。
3. 帧长必须严格等于 `9 + Length`，长度不一致按错帧丢弃。
4. Payload 长度不得超过 1015 字节。
5. 校验和不符返回 `ERROR_CHECKSUM`。

`find_complete_packet()` 在环形缓冲中滑动查找帧头；若帧头后的 Version 不是 `0x0001`，会丢弃已扫描字节并重新同步。数据不足时等待后续字节。

### 2.2 命令字命名约定

- 请求方向命令字最高位为 `0`，对应的应答命令字把最高位（`0x80` 位）置 1。
  例：`0x0101`（读 MAC 请求）→ `0x8101`（读 MAC 应答）。
- 段位划分：
  - `0x01xx` 模组状态查询 / 状态变化通知
  - `0x02xx` 模组控制
  - `0x03xx` 物模型（Spec）
  - `0x04xx` 语音项
  - `0x08xx` OTA
  - `0x0Fxx` 产测

---

## 3. 收发机制

模组侧提供四个发送接口，MCU 侧对接时需理解其差异：

| 接口 | 是否等待应答 | 说明 |
|------|--------------|------|
| `uart_protocol_send(action, rsp_action, payload, len, timeout_ms, cb, ud)` | **等待** | 入队后发出 `action`，等待 MCU 的 `rsp_action`，超时 `timeout_ms`。用于物模型读写、OTA 开始、各类通知 |
| `uart_protocol_raw_send(action, payload, len)` | 不等待 | 直接组帧发出。用于应答 MCU 的查询（如 `0x8101`）与部分通知 |
| `uart_protocol_raw_limit_send(action, payload, len, wait_limit)` | 不等待 | 同上，但发送队列中待发消息数大于 `wait_limit` 时直接丢弃。用于 keepalive |
| `uart_protocol_xmodem_send(action, payload, len)` | 不等待 | 不检查 XModem 模式，仅供 OTA 参数应答 `0x8802` 使用 |

收发采用独立任务：

- `uart_recvive_task` 负责收字节、找完整帧、校验并分发；应答回调（`rsp_cb`）在接收任务上下文中执行。
- `uart_send_task` 任务从长度为 10 的发送队列（`UART_TX_QUEUE_SIZE`）逐条取帧发送。普通发送在 XModem 模式下会失败，只有 `uart_protocol_xmodem_send()` 例外。

> **实现注意**：当前版本 `_g_uart->send_task_handle` 未被赋值（创建发送任务时传入 `NULL`），因此应答到达时不会提前唤醒发送任务。每一条需要等待应答的发送都会占满 `timeout_ms` 窗口后才处理下一条，MCU 应尽快应答，避免队列积压。

### 3.1 模组主动下发的超时配置

| 帧 | 命令字 | 超时 | 等待应答 |
|----|--------|------|----------|
| 时间同步 | `0x0106` | 1000 ms（`UART_PROTOCOL_DELAY_TIME`） | 是，`0x8106` |
| 状态变化 | `0x0107` | 1000 ms | 是，`0x8107` |
| Keepalive | `0x0108` | — | 否，发送队列非空即丢弃 |
| 定时器开关 | `0x0109` | 1000 ms | 是，`0x8109` |
| 恢复出厂通知 | `0x010A` | 1000 ms | 是，`0x810A` |
| 写对话状态 | `0x0407` | 1000 ms | 是，`0x8407` |
| TTS 语句 | `0x0408` | 1000 ms | 是，`0x8408` |
| 音频使能通知 | `0x040C` | 0 ms | 不等待，等价裸发 |
| 音量变化通知 | `0x040D` | 0 ms | 不等待，等价裸发 |
| ASR 文本 | `0x040F` | 1000 ms | 是，`0x840F` |
| 情绪文本 | `0x0412` | 1000 ms | 是，`0x8412` |
| 唤醒通知 | `0x0413` | 1000 ms | 是，`0x8413` |
| OTA 开始 | `0x0801` | 400 ms（`PROTOCOL_PROP_OTA_START_RSP_TIMEOUT_MS`） | 是，`0x8801` |

> 超时为 `0` 表示入队发送后立即返回，不等待应答；不等于 `uart_protocol_raw_send()`（后者完全不进入发送队列）。
>
> `0x0407` 的业务路径 `protocol_write_talk_status()` 使用 1000 ms；分发表中另有 `protocol_write_dialogue()`，其超时为 0，但当前无业务调用点。

---

## 4. 命令字速查

### 4.1 模组状态查询（0x01xx）

| 请求 | 应答 | 名称 | 应答载荷 |
|------|------|------|----------|
| `0x0101` | `0x8101` | 读 MAC | 蓝牙 MAC 的 ASCII 字符串，小写 `aa:bb:cc:dd:ee:ff`，无结尾 `\0` |
| `0x0102` | `0x8102` | 读时间 | 4 字节大端 Unix 秒（uint32） |
| `0x0103` | `0x8103` | 读版本 | `FIRM_VERSION` 字符串，最长 32 字节，无结尾 `\0` |
| `0x0104` | `0x8104` | 读模组状态 | 1 字节系统状态码（见 §5.1） |
| `0x0105` | `0x8105` | 读 PID 信息 | 见下方结构 |
| `0x010D` | `0x810D` | 读网络状态 | 见下方结构 |

`0x0105` 应答载荷（`protocol_read_pid()`）：

```text
[pid:4 BE][appid:4 BE]
[accesskey_id_len:1][accesskey_id]
[accesskey_secret_len:1][accesskey_secret]
[vendor_id_len:1][vendor_id]
[feature_version:1]
[model_id:2 BE]
```

> 应答中包含 `accesskey_secret` 明文，联调日志与抓包工具不得记录完整载荷。

`0x010D` 应答载荷（`protocol_net_status_req()`）：

```text
[fail_code:1][rssi:1]
[ip_len:1][ip][mask_len:1][mask][gw_len:1][gw]
[ipv6_link_local_len:1=0][ipv6_global_len:1=0]
```

`fail_code` 为 `wifi_fail_type_t`，`rssi` 为 `wifi_manager_get_rssi()` 返回值（按 uint8 原样透传）。`0x010D` 已注册在分发表中，当前固件会正常响应。

### 4.2 模组控制（0x02xx）

| 请求 | 应答 | 名称 | 说明 |
|------|------|------|------|
| `0x0201` | `0x8201` | 设置 PID 信息 | 写入设备信息；任一步写入失败会**删除全部设备信息键**（PID、AppID、AccessKey ID/Secret、VendorID、FeatureVersion、ModelID）并返回 `0xFF` |
| `0x0202` | `0x8202` | 重启 | 先回 1 字节 `0x00`，再投递 `JOYINSIDE_EVENT_REBOOT` |
| `0x0203` | `0x8203` | 恢复出厂 | 事件投递成功返回 `0x00`，否则 `0xFF`；恢复动作由事件线程异步执行 |
| `0x0204` | `0x8204` | 音频参数 | 见下方结构；应答 1 字节 `0x00` |
| `0x0205` | `0x8205` | 模组运行模式 | 1 字节模式值（长度不为 1 时不应答）；写入成功回 `0x00` 并触发重启，失败回 `0xFF` |

`0x0201` 请求载荷（与 `0x0105` 应答同构）：

```text
[pid:4 BE][appid:4 BE]
[accesskey_id_len:1][accesskey_id]
[accesskey_secret_len:1][accesskey_secret]
[vendor_id_len:1][vendor_id]
[feature_version:1]
[model_id:2 BE]
```

`0x0204` 请求载荷（`protocol_audio_params()`）：

```text
[mic_gain_x100:int32 BE]      // 0 表示不修改
[aec_params:int32 BE]         // 当前解析后未使用
[func_type:1]                 // 1 直线（RMS_FUNC_TYPE_LINEAR）/ 2 抛物线（RMS_FUNC_TYPE_PARABOLIC）
[rms_param1:int32 BE][rms_param2:int32 BE][rms_param3:int32 BE]
[speaker_type:1]              // 0 默认 / 1 对数函数 / 2 自定义
  speaker_type == 1: [max:u32 BE][min:u32 BE][k:u32 BE]
  speaker_type == 2: [db0..db10:u32 BE] × 11
```

### 4.3 物模型（0x03xx）

| 请求 | 应答 | 名称 | 方向 | 说明 |
|------|------|------|------|------|
| `0x0301` | `0x8301` | 属性变更上报 | MCU → 模组 | MCU 上报属性变化，模组转发云端；应答 1 字节结果码 |
| `0x0302` | `0x8302` | 事件触发上报 | MCU → 模组 | MCU 上报事件（含参数）；应答 1 字节结果码 |
| `0x0303` | `0x8303` | 属性通知上报 | MCU → 模组 | MCU 主动通知属性值；应答 1 字节结果码 |
| `0x0304` | `0x8304` | 属性读 | 模组 → MCU | 云端读属性，模组向 MCU 取值 |
| `0x0305` | `0x8305` | 属性写 | 模组 → MCU | 云端写属性，模组下发到 MCU |
| `0x0306` | `0x8306` | 动作调用 | 模组 → MCU | 云端调用动作 |
| `0x0307` | `0x8307` | 请求全量属性通知 | 模组 → MCU | 模组要求 MCU 上报全部属性 |

详见 §6。

### 4.4 语音项（0x04xx）

MCU 发请求、模组应答：

| 请求 | 应答 | 名称 | 请求载荷 | 应答载荷 |
|------|------|------|----------|----------|
| `0x0401` | `0x8401` | 读音量 | 空 | 1 字节音量（0–100） |
| `0x0402` | `0x8402` | 设音量 | 1 字节音量 | 1 字节：`0` 成功，非 0 失败 |
| `0x0403` | `0x8403` | 读音色 | 空 | 32 字节音色缓冲（当前实现全 0） |
| `0x0404` | `0x8404` | 设音色 | `[语速:1][音量:1][角色码长度:1][角色码]` | 1 字节：`0` 成功，`0xFF` 内存不足 |
| `0x0405` | `0x8405` | 读对话状态 | 空 | 1 字节：0 空闲，1 对话中 |
| `0x0406` | `0x8406` | 打断对话 | 空 | 空 |
| `0x0409` | `0x8409` | 麦克风使能 | 1 字节开关 | 空 |
| `0x040A` | `0x840A` | 停止音频 | 可选 1 字节提示音编号 | 空 |
| `0x040B` | `0x840B` | TTS 使能 | 1 字节开关 | 空 |
| `0x040E` | `0x840E` | 文本转语音 | 文本（长度由帧长决定） | 1 字节：`0` 成功，非 0 失败 |
| `0x0411` | `0x8411` | 文本对话 | 文本（长度由帧长决定） | 1 字节：`0` 成功，`1` 失败，`0xFF` 内存不足 |
| `0x0414` | `0x8414` | 扬声器 PA 使能 | 1 字节开关（长度不为 1 时不应答） | 1 字节：使能后的实际状态（0/1） |

模组主动下发：

| 命令字 | 名称 | 说明 | 等待应答 |
|--------|------|------|----------|
| `0x0106` | 时间同步 | 向 MCU 同步当前 Unix 时间（4 字节大端） | 是 |
| `0x0107` | 模组状态变化 | 系统状态码变化时通知（1 字节） | 是 |
| `0x0108` | Keepalive | 周期性保活；发送队列非空时丢弃 | 否 |
| `0x0109` | 定时器开关 | 通知 MCU 定时器触发（1 字节） | 是 |
| `0x010A` | 恢复出厂通知 | 恢复出厂前通知 MCU | 是 |
| `0x0407` | 写对话状态 | 对话状态变化通知（1 字节） | 是 |
| `0x0408` | TTS 语句 | 把 TTS 文本按 1015 字节分片下发；`audio_tts_enable_get()` 为假时不下发 | 是 |
| `0x040C` | 音频使能通知 | 音频总开关变化通知（1 字节） | 否 |
| `0x040D` | 音量变化通知 | 音量变化时通知（1 字节） | 否 |
| `0x040F` | ASR 文本 | 把识别结果按 1015 字节分片下发；同样受 `audio_tts_enable_get()` 控制 | 是 |
| `0x0412` | 情绪文本 | 下发情绪标记字符串 | 是 |
| `0x0413` | 唤醒通知 | 唤醒词命中时通知 MCU（空载荷） | 是 |

> `0x0106`–`0x0109`、`0x0407`、`0x0408` 在 `protocol_msg_process_table[]` 中注册了请求侧处理函数，可通过 `protocol_request()` 触发；`0x010A`、`0x040C`、`0x040D`、`0x040F`、`0x0412`、`0x0413` 未注册请求分发，由业务代码直接调用发送函数。

### 4.5 OTA（0x08xx）

| 命令字 | 名称 | 方向 | 说明 |
|--------|------|------|------|
| `0x0801` | `WRITE_OTA_START` | 模组 → MCU | 升级开始通知，携带固件参数 |
| `0x8801` | `WRITE_OTA_START_RSP` | MCU → 模组 | 1 字节：`0` 允许，非 0 忙/拒绝 |
| `0x0802` | `READ_OTA_START` | MCU → 模组 | 请求固件参数：`[version_len:1][version]` |
| `0x8802` | `READ_OTA_START_RSP` | 模组 → MCU | 参数应答，随后进入 XModem |

`0x0801` 载荷（`xmodem_ota_start_at_protocol()`）：

```text
[firmware_size:4 BE][version_len:1][version]
[crc32:4 BE][md5:32]
```

`0x8802` 成功载荷（`protocol_read_ota_start()`）：

```text
[result:1=0x01][firmware_size:4 BE][version_len:1][version][crc32:4 BE][md5:32]
```

失败时 `result = 0x00`，载荷仅 1 字节。

> 完整的报文结构、超时与 XModem 阶段说明见 [MCU 固件升级说明](MCU_OTA.md)。

### 4.6 产测（0x0Fxx）

| 请求 | 应答 | 名称 | 说明 |
|------|------|------|------|
| `0x0F01` | `0x8F01` | 产测初始化 | 停止 BLE、初始化并启动 Wi-Fi STA（关闭省电）；`0` 成功，`1` 失败 |
| `0x0F02` | `0x8F02` | 写入 Wi-Fi 信息 | SSID/密码（长度前缀格式）；`0` 成功，`1` 失败 |
| `0x0F03` | `0x8F03` | 读版本 | 返回 `FIRM_VERSION` 字符串，无结尾 `\0` |
| `0x0F04` | `0x8F04` | 读 Wi-Fi 状态 | 返回产测状态码（见 §5.2） |
| `0x0F05` | `0x8F05` | 快速测试 | 请求载荷为 SSID 原始字符串（不带长度前缀）；应答 1 字节 int8 RSSI，未扫描到时为 `0` |

产测 Wi-Fi 信息载荷格式：

```text
[ssid_len:1][ssid:ssid_len][psk_len:1][psk:psk_len]
```

约束：`ssid_len` 取 1–31，`psk_len` 不超过 63；载荷长度不足时返回 `1`。

> 源码未定义 `0x05xx`–`0x07xx`、`0x09xx`–`0x0Exx` 段命令；除 §9 列出的命令外，其他命令字不会命中分发表，也不会产生应答。

---

## 5. 状态码

### 5.1 系统状态码（`0x0104` / `0x0107` 返回）

定义于 [`joyinside_global.h`](../main/joyinside_global.h) 的 `system_status_t`：

| 值 | 枚举名 | 含义 |
|----|--------|------|
| 0 | `JOYINSIDE_SYSTEM_STATUS_WAIT_UART_INFO` | 等待 MCU 通过 UART 下发设备信息 |
| 1 | `JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG` | 配网信息缺失，等待 BLE 配网 |
| 2 | `JOYINSIDE_SYSTEM_STATUES_CONFIGED_NOT_WIFI` | 信息完整，正在连接 Wi-Fi |
| 3 | `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_AND_INIT` | 已联网，正在初始化 |
| 4 | `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_NOT_CLOUD` | 已联网，正在连接云端 |
| 5 | `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED` | 全部就绪 |
| 0xFE | `JOYINSIDE_SYSTEM_STATUES_NOT_WORK` | 非工作模式 |
| 0xFF | `JOYINSIDE_SYSYTEM_STATUES_UNKONW` | 未知 |

> 枚举名中的 `STATUES`、`SYSYTEM` 为源码中的既有拼写，引用时需保持一致。

### 5.2 产测 Wi-Fi 状态码（`0x0F04` 返回）

| 值 | 枚举名 | 含义 |
|----|--------|------|
| 0 | `FACTORY_WIFI_CONNECTED` | 已连接 |
| 1 | `FACTORY_WIFI_DISCONNECTED` | 已断开 |
| 2 | `FACTORY_WIFI_CONNECTING` | 连接中 |
| 3 | `FACTORY_WIFI_CONNECT_FAILED` | 连接失败 |
| 4 | `FACTORY_WIFI_PASSWORD_ERROR` | 密码错误 |
| 5 | `FACTORY_WIFI_SSID_NOT_EXIST` | SSID 不存在 |

### 5.3 通用错误码

定义于 [`joyinside_format.h`](../main/uart_protocol/joyinside_format.h)：

| 值 | 名称 | 含义 |
|----|------|------|
| 0 | `UART_PROTOCOL_SUCCESS` | 成功 |
| 1 | `UART_PROTOCOL_WAIT_EXECUTE` | 等待执行 |
| -1 | `UART_PROTOCOL_ERR_UNDEFINED` | 未定义错误 |
| -2 | `UART_PROTOCOL_ERR_INTERNAL` | 内部错误 |
| -3 | `UART_PROTOCOL_ERR_INVALID_ACCESSKEY` | accesskey 无效 |
| -4 | `UART_PROTOCOL_ERR_DEVICE_NOT_FOUND` | 设备未找到 |
| -5 | `UART_PROTOCOL_ERR_UNSUPPORTED_REQ` | 请求不支持 |
| -6 | `UART_PROTOCOL_ERR_TIMEOUT` | 超时 |

物模型上报专用结果码（`0x8301`/`0x8302`/`0x8303` 应答载荷）：

| 值 | 名称 | 含义 |
|----|------|------|
| 0x00 | `UART_SPEC_RESULT_CODE_SUCCESS` | 成功 |
| 0x01 | `UART_SPEC_RESULT_CODE_FAILED` | 失败（如云端未连接） |
| 0xFF | `UART_SPEC_RESULT_CODE_UNKNOWN_ERR` | 未知错误 / 内存不足 / 发送失败 |

> 模组内部还会使用 `-7`（`"Busy"`）标记发送队列满时的属性结果；该值未定义在 `joyinside_format.h` 中。

---

## 6. 物模型载荷格式

物模型层使用 **TLV** 编码：先给出 siid/piid 定位属性，再给出类型字节与值。所有多字节整数为大端。

### 6.1 属性变更 / 属性通知（`0x0301`、`0x0303`，MCU → 模组）

```text
[count:1]
  ├─ [siid:4 BE][piid:4 BE][type:1][value...]   × count
```

`count` 必须大于 0。模组解析并转发云端后，以 1 字节结果码应答（见 §5.3）。

### 6.2 属性读请求（`0x0304`，模组 → MCU）

```text
[count:1]
  ├─ [siid:4 BE][piid:4 BE]                     × count
```

只包含模组本地无法处理的属性；`SRV_DEVINFO_ID`、`SRV_WIFI_ID`、`SRV_OTA_ID`、`SRV_SPEAKER_ID`、`SRV_TIMER_ID`、`SRV_JOYINSIDE_ID`、`SRV_ALARM_ID`、`SRV_MIC_ID` 由模组直接取值。

### 6.3 属性读应答（`0x8304`，MCU → 模组）

```text
[count:1]
  ├─ [siid:4 BE][piid:4 BE][result_code:int8][type:1][value...] × count
```

`result_code == 0` 时解析 `type`/`value`；非 0 时 `type` 字节仍存在但值被忽略，模组按 `result_code_parse()` 映射为云端错误码。

### 6.4 属性写请求（`0x0305`，模组 → MCU）

```text
[count:1]
  ├─ [siid:4 BE][piid:4 BE][type:1][value...]   × count
```

只下发模组本地不支持写入的服务；本地服务由模组直接处理并另行上报 Change，不会出现在此帧中。

### 6.5 属性写应答（`0x8305`，MCU → 模组）

```text
[count:1]
  ├─ [siid:4 BE][piid:4 BE][result_code:int8]   × count
```

### 6.6 事件上报（`0x0302`，MCU → 模组）

```text
[siid:4 BE][eiid:4 BE][count:1]
  ├─ [piid:4 BE][type:1][value...]              × count
```

### 6.7 动作调用（`0x0306`，模组 → MCU）

```text
[siid:4 BE][aiid:4 BE][arg_cnt:1]
  ├─ [piid:4 BE][type:1][value...]              × arg_cnt
```

### 6.8 动作应答（`0x8306`，MCU → 模组）

```text
[siid:4 BE][aiid:4 BE][result_code:int8][arg_cnt:1]
  ├─ [piid:4 BE][type:1][value...]              × arg_cnt
```

`arg_cnt` 为 0 时无后续参数；`result_code` 映射规则与属性一致，`1` 表示 `WAIT EXECUTE`。

### 6.9 类型字节与值编码

类型常量定义于 [`joyinside_format.h`](../main/uart_protocol/joyinside_format.h)：

| type | 名称 | 值编码 |
|------|------|--------|
| 1 | `UART_XIOT_FORMAT_BOOL` | 1 字节，0/1 |
| 2 | `UART_XIOT_FORMAT_UINT8` | 1 字节 |
| 3 | `UART_XIOT_FORMAT_UINT16` | 2 字节大端 |
| 4 | `UART_XIOT_FORMAT_UINT32` | 4 字节大端 |
| 5 | `UART_XIOT_FORMAT_INT8` | 1 字节 |
| 6 | `UART_XIOT_FORMAT_INT16` | 2 字节大端 |
| 7 | `UART_XIOT_FORMAT_INT32` | 4 字节大端 |
| 8 | `UART_XIOT_FORMAT_FLOAT` | 4 字节大端 IEEE754（仅解析；模组下行不发送此类型） |
| 9 | `UART_XIOT_FORMAT_STRING` | `[len:1][内容:len]`，不含 `\0`；最长 255 字节 |
| 10 | `UART_XIOT_FORMAT_HEX` | 枚举已定义，但当前编解码均未处理，不应使用 |
| 11 | `UART_XIOT_FORMAT_NUMBER` | `[小数位:1][int64 大端:8]`，值 = 整数 / 10^小数位 |
| 12 | `UART_XIOT_FORMAT_ARRAY` | `[元素数:1][元素 type:1][元素值...]` |
| 13 | `UART_XIOT_FORMAT_COMBINATION` | `[子项数:1]{[piid:4 BE][type:1][值...]}` |

编码补充说明：

- **FLOAT 下行**：云端下发的 `FLOAT` 属性统一编码为 `NUMBER`（type 11），小数位固定为 **6**，整数部分为 `value × 1e6`。MCU 侧不能假定会收到 type 8。
- **ARRAY**：数组元素类型不能再是 `ARRAY`；元素数量 1–255。模组侧数组编码仅用于一次携带多个同类型参数（多值 args），属性值本身不会编码为数组。
- **COMBINATION**：子项只有 `piid`，没有 `siid`；最多允许 **1 层**嵌套（`PROP_VALUE_MAX_COMB_DEPTH = 1`），超出返回内部错误或截断。
- **STRING**：编码超长时截断到 255 字节；解码时按长度字节分配 `len + 1` 并补 `\0`。

### 6.10 result_code 取值

属性写/读、动作应答中的 `result_code` 为 int8：

- `0`：成功。
- `1`：`WAIT EXECUTE`，模组视为成功、状态 0。
- `-1`–`-6`：分别映射为 `UNDEFINED`、`INTERNAL`、`INVALID ACCESSKEY`、`DEVICE NO FOUND`、`UNSUPPORTED REQ`、`TIMEOUT`。
- 其他非 0：映射为 `Undefine Error code`，状态 -1。

映射函数：属性/读使用 `result_code_parse()`，动作使用 `action_result_code_parse()`。

---

## 7. 超时与重试

| 交互 | 超时 | 常量 |
|------|------|------|
| 属性读（`0x0304`） | 1000 ms | `PROTOCOL_PROP_READ_RESULT_TIMEOUT` |
| 属性写（`0x0305`） | 1000 ms | `PROTOCOL_PROP_WRITE_RESULT_TIMEOUT` |
| 动作调用（`0x0306`） | 1000 ms | `PROTOCOL_PROP_INVOKE_ACTION_TIMEOUT` |
| OTA 开始（`0x0801`） | 400 ms | `PROTOCOL_PROP_OTA_START_RSP_TIMEOUT_MS` |
| 模组主动下行（`0x0106`/`0x0107`/`0x0109`/`0x010A`/`0x0407`/`0x0408`/`0x040F`/`0x0412`/`0x0413`） | 1000 ms | `UART_PROTOCOL_DELAY_TIME`（`0x0408`/`0x040F`/`0x0412` 为字面量 1000） |
| 全量属性通知成功后的下次触发 | 3 小时 | `reset_req_notify_all_timeout(3*60*60)` |
| 全量属性通知失败 / `0x0307` 应答后的下次触发 | 5 分钟 | `reset_req_notify_all_timeout(5*60)` |

重试语义：

- AT 帧层**没有逐帧自动重发机制**。每次 `uart_protocol_send()` 只发一帧，等待一个应答窗口（XModem 阶段的重传由 XModem 协议自身处理）。
- 等待超时后，`uart_send_task` 记录 `ACTION 0x%04X TIMEOUT` 日志并释放等待上下文；它**不会**自动向云端补发一条 `"TIMEOUT"` 结果。云端请求最终由云端侧超时判定失败（或由业务逻辑另行处理）。
- 全量属性通知（`0x0307`）由定时器周期触发，周期按上一次云端上报结果调整：成功 3 小时，失败或收到 `0x8307` 应答后 5 分钟。
- MCU 侧需在超时窗口内应答；对耗时操作可先回 `1`（`UART_PROTOCOL_WAIT_EXECUTE`），再通过属性变更/事件上报结果。

---

## 8. MCU 侧对接检查清单

- [ ] 波特率与模组一致：默认 115200、8N1、无流控；若 GPIO1 被拉低则为 9600。
- [ ] 实现帧解析：帧头 `0x41 0x54`、Version `0x0001`、大端字段、校验和为前序字节之和低 8 位。
- [ ] 校验和的累加范围是「Header 到 Payload 末尾」，不含校验字节本身。
- [ ] 单帧不超过 1024 字节，Payload 不超过 1015 字节。
- [ ] 对模组的请求（`0x0101` 等）把命令字最高位置 1 后应答（`0x8101`）。
- [ ] 物模型读/写/动作调用需在 1 秒内应答，`0x0801` 需在 400 ms 内应答。
- [ ] 属性值按 §6.9 的 TLV 编码，注意多字节整数一律大端，FLOAT 下行按 NUMBER（6 位小数）处理。
- [ ] `0x0108` keepalive 无需应答；`0x0107` 状态变化、`0x0106` 时间同步需分别回 `0x8107`、`0x8106`。
- [ ] 设备信息可通过 `0x0201` 下发，也可由产测工具或 `setpid` 命令写入；`0x0201` 失败会清空全部设备信息键。
- [ ] 进入 XModem 前，模组会 `uart_wait_tx_done` + `uart_flush` + `uart_flush_input` 清空缓冲，MCU 侧不要依赖切换瞬间的残留数据。

---

## 9. 命令字与代码对照表

### 9.1 MCU → 模组（模组接收并处理）

| 命令字 | 命令宏 | 处理函数 |
|--------|--------|----------|
| `0x0101` | `PROTOCOL_CMD_RAED_MAC_REQ` | `protocol_read_mac` |
| `0x0102` | `PROTOCOL_CMD_READ_TIME_REQ` | `protocol_read_time` |
| `0x0103` | `PROTOCOL_CMD_READ_VERSION_REQ` | `protocol_read_version` |
| `0x0104` | `PROTOCOL_CMD_MODEL_STATUS_REQ` | `protocol_read_wifi_status`（函数名为历史遗留，实际返回系统状态） |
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

### 9.2 模组 → MCU（请求 / 通知的构造与发送）

| 命令字 | 命令宏 | 发送函数 |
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

### 9.3 应答与应答处理

| 命令字 | 命令宏 | 处理函数 | 备注 |
|--------|--------|----------|------|
| `0x8101` | `PROTOCOL_CMD_RAED_MAC_RSP` | `protocol_read_mac` | 由请求处理函数直接回发 |
| `0x8102` | `PROTOCOL_CMD_READ_TIME_RSP` | `protocol_read_time` | 同上 |
| `0x8103` | `PROTOCOL_CMD_READ_VERSION_RSP` | `protocol_read_version` | 同上 |
| `0x8104` | `PROTOCOL_CMD_MODEL_STATUS_RSP` | `protocol_read_wifi_status` | 同上 |
| `0x8105` | `PROTOCOL_CMD_MODEL_PID_RSP` | `protocol_read_pid` | 同上 |
| `0x810D` | `PROTOCOL_CMD_NET_STATUS_RSP` | `protocol_net_status_req` | 同上 |
| `0x8201` | `PROTOCOL_CMD_SET_MODEL_PID_RSP` | `protocol_write_pid` | 同上 |
| `0x8202` | `PROTOCOL_CMD_RESTART_RSP` | `protocol_restart` | 同上 |
| `0x8203` | `PROTOCOL_CMD_FACTORY_RESET_RSP` | `protocol_factory_reset` | 同上 |
| `0x8204` | `PROTOCOL_CMD_AUDIO_PARAMS_RSP` | `protocol_audio_params` | 同上 |
| `0x8205` | `PROTOCOL_CMD_MODULE_RUN_MODE_RSP` | `protocol_module_run_mode` | 同上 |
| `0x8301` | `PROTOCOL_CMD_PROP_CHANGE_REPORT_RSP` | `protocol_prop_change_rsp` | 收到 `0x0301` 后应答 |
| `0x8302` | `PROTOCOL_CMD_EVENT_TRIGGER_REPORT_RSP` | `protocol_event_notify_rsp` | 收到 `0x0302` 后应答 |
| `0x8303` | `PROTOCOL_CMD_PROP_NOTIFY_REPORT_RSP` | `protocol_prop_notify_rsp` | 收到 `0x0303` 后应答 |
| `0x8401` | `PROTOCOL_CMD_VOLUME_GET_RSP` | `protocol_read_local_volume` | 由请求处理函数直接回发 |
| `0x8402` | `PROTOCOL_CMD_VOLUME_SET_RSP` | `protocol_write_local_volume` | 同上 |
| `0x8403` | `PROTOCOL_CMD_TONE_GET_RSP` | `protocol_read_local_tone` | 同上 |
| `0x8404` | `PROTOCOL_CMD_TONE_SET_RSP` | `protocol_write_local_tone` | 同上 |
| `0x8405` | `PROTOCOL_CMD_DIALOGUE_STATUS_RSP` | `protocol_read_local_dialogue` | 同上 |
| `0x8406` | `PROTOCOL_CMD_AUDIO_INTERUPTION_RSP` | `protocol_inter_local_dialogue` | 同上 |
| `0x8409` | `PROTOCOL_CMD_AUDIO_MIC_ENABLE_RSP` | `protocol_audio_enable` | 同上 |
| `0x840A` | `PROTOCOL_CMD_AUDIO_STOP_RSP` | `protocol_audio_stop` | 同上 |
| `0x840B` | `PROTOCOL_CMD_AUDIO_TTS_ENABLE_RSP` | `protocol_audio_tts_enable` | 同上 |
| `0x840E` | `PROTOCOL_CMD_TEXT2SPEECH_RSP` | `protocol_text_to_speech` | 同上 |
| `0x8411` | `PROTOCOL_CMD_CHAT_TEXT_RSP` | `protocol_chat_text` | 同上 |
| `0x8414` | `PROTOCOL_CMD_SPEAKER_PA_ENABLE_RSP` | `protocol_speaker_pa_enable` | 同上 |
| `0x8801` | `PROTOCOL_CMD_WRITE_OTA_START_RSP` | `protocol_write_ota_start_rsp` | `xmodem_ota.c` 中的回调 |
| `0x8802` | `PROTOCOL_CMD_READ_OTA_START_RSP` | `protocol_read_ota_start` | 由 `uart_protocol_xmodem_send()` 回发 |
| `0x8F01` | `PROTOCOL_CMD_FACTORY_TEST_START_RSP` | `uart_factory_initialize_rsp`（static） | 由请求处理函数直接回发 |
| `0x8F02` | `PROTOCOL_CMD_FACTORY_WRITE_WIFI_INFO_RSP` | `uart_factory_write_wifi_info_rsp`（static） | 同上 |
| `0x8F03` | `PROTOCOL_CMD_FACTORY_READ_VERSION_RSP` | `uart_factory_read_version_rsp`（static） | 同上 |
| `0x8F04` | `PROTOCOL_CMD_FACTORY_READ_WIFI_STATUS_RSP` | `uart_factory_read_wifi_status_rsp`（static） | 同上 |
| `0x8F05` | `PROTOCOL_CMD_FACTORY_RAPID_TEST_CMD_RSP` | `uart_factory_rapid_test_cmd_rsp`（static） | 同上 |
| `0x8304` | `PROTOCOL_CMD_PROP_READ_RSP` | `protocol_prop_read_rsp_cb` | MCU 对 `0x0304` 的应答 |
| `0x8305` | `PROTOCOL_CMD_METHOD_WRITE_RSP` | `protocol_prop_write_rsp_cb` | MCU 对 `0x0305` 的应答 |
| `0x8306` | `PROTOCOL_CMD_METHOD_INVOKE_ACTION_RSP` | `protocol_invoke_action_rsp_cb` | MCU 对 `0x0306` 的应答 |
| `0x8307` | `PROTOCOL_CMD_REQ_PROP_NOTIFY_ALL_RSP` | `protocol_req_notify_all_resp_cb` | MCU 对 `0x0307` 的应答 |
| `0x8106` | `PROTOCOL_CMD_TIME_SYNC_RSP` | — | MCU 应答模组时间同步 |
| `0x8107` | `PROTOCOL_CMD_MODEL_STATUS_CHANGE_RSP` | — | MCU 应答状态变化 |
| `0x8108` | `PROTOCOL_CMD_KEEPALIVE_RSP` | — | 模组不等待 |
| `0x8109` | `PROTOCOL_CMD_TIMER_SWITCH_RSP` | — | MCU 应答定时器开关 |
| `0x810A` | `PROTOCOL_CMD_RESET_NOTIFY_RSP` | — | MCU 应答恢复出厂通知 |
| `0x8407` | `PROTOCOL_CMD_WRITE_DIALOGUE_STATUS_RSP` | — | MCU 应答对话状态 |
| `0x8408` | `PROTOCOL_CMD_TTS_SENTENCE_RSP` | — | MCU 应答 TTS 分片 |
| `0x840C` | `PROTOCOL_CMD_AUDIO_ENABLE_NOTIFY_RES` | — | 模组不等待 |
| `0x840D` | `PROTOCOL_CMD_VOL_CHANGE_NOTIFY_RSP` | — | 模组不等待 |
| `0x840F` | `PROTOCOL_CMD_ASR_TEXT_RSP` | — | MCU 应答 ASR 分片 |
| `0x8412` | `PROTOCOL_CMD_CHAT_EMOTION_RSP` | — | MCU 应答情绪文本 |
| `0x8413` | `PROTOCOL_CMD_WAKEUP_RSP` | — | MCU 应答唤醒通知 |

---

## 10. 相关文档

- [MCU 固件升级说明](MCU_OTA.md) — XModem OTA 完整对接流程、0x0801/0x0802 报文细节
- [快速开始](quick-start.md) — 硬件引脚与调试接口
- [Main 应用层 API](main.md) — `uart_protocol` 模块接口说明
- [JoyInside 云连接模块](Joyinside.md) — 云端消息如何映射到 UART 命令

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
