# UART 协议规范

本文描述模组与主控 MCU 之间的 UART 通信协议。内容基于 [`main/uart_protocol/`](../main/uart_protocol/) 源码整理，供 MCU 侧对接、模组固件开发与联调排查时查阅。

> MCU 固件升级（XModem OTA）的完整对接流程另见 [MCU 固件升级说明](MCU_OTA.md)，本文只描述其命令字在协议中的位置。

---

## 1. 物理层

| 项目 | 值 | 来源 |
|------|-----|------|
| 端口 | UART1（`UART_NUM_1`） | `uart_handler.c` |
| 波特率 | `CONFIG_JOYINSIDE_UART_BAUDRATE`（默认 115200，可配 921600） | sdkconfig |
| 数据位 | 8 | `UART_DATA_8_BITS` |
| 校验位 | 无 | `UART_PARITY_DISABLE` |
| 停止位 | 1 | `UART_STOP_BITS_1` |
| 流控 | 无 | `UART_HW_FLOWCTRL_DISABLE` |
| 模组 TX | **GPIO11** | `UART_TX_PIN` |
| 模组 RX | **GPIO12** | `UART_RX_PIN` |
| 收发缓冲 | 各 1024 字节 | `uart_driver_install` |

### 1.1 备用波特率引脚（GPIO1）

模组上电时会采样 **GPIO1**（`UART_STANDBY_BAUD_ENABLE_IO`，默认上拉）：

| GPIO1 电平 | 实际波特率 |
|-----------|-----------|
| 高（默认） | 使用 `CONFIG_JOYINSIDE_UART_BAUDRATE`，默认 115200 |
| 低 | 固定切换到 **9600**（`UART_STANDBY_BAUD_RATE`） |

该引脚用于兼容仅支持 9600 波特率的主控。采样只在上电初始化时进行一次，运行期不切换，MCU 侧需按同一规则确定自身波特率。

---

## 2. 帧格式

所有报文（XModem 传输阶段除外）使用统一帧格式：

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
| Header | 2 | 固定 `0x41 0x54`（ASCII "AT"） |
| Version | 2 | 大端，固定 `0x0001` |
| ActionID | 2 | 大端，命令字 |
| Length | 2 | 大端，Payload 字节数 |
| Payload | N | 命令数据，可为空 |
| Checksum | 1 | 前面所有字节之和对 256 取余（`sum & 0xFF`） |

### 2.1 约束

| 项目 | 值 | 常量 |
|------|-----|------|
| 最小帧长 | 9 字节（空载荷） | `PROTOCOL_FRAME_OVERHEAD` |
| Payload 上限 | **1015 字节** | `PROTOCOL_PAYLOAD_MAX_SIZE` |
| 单帧上限 | **1024 字节** | `PROTOCOL_MAX_SIZE` |
| 多字节整数 | 全部大端 | `READ_*_BE` / `PAYLOAD_SET_*` |

> 模组接收侧会校验帧头、Version、长度与校验和，任一不符则丢弃该帧。长度字段与实收字节数不一致时按错帧处理。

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

模组侧有三个发送接口，MCU 侧对接时需理解其差异：

| 接口 | 是否等待应答 | 说明 |
|------|--------------|------|
| `uart_protocol_send(action, rsp_action, …, timeout_ms, cb, ud)` | **等待** | 发出 `action` 后等待 MCU 的 `rsp_action`，超时 `timeout_ms` 后走超时处理。用于物模型读写与各类通知 |
| `uart_protocol_raw_send(action, …)` | 不等待 | 直接发出。用于应答 MCU 的查询（如 `0x8101`）与部分通知 |
| `uart_protocol_raw_limit_send(…, wait_limit)` | 不等待 | 同上，但发送队列积压超过阈值时直接丢弃。仅用于 keepalive |

| 帧 | 命令字 | 超时 |
|----|--------|------|
| 时间同步 | `0x0106` | 1000 ms（`UART_PROTOCOL_DELAY_TIME`） |
| 状态变化 | `0x0107` | 1000 ms |
| 恢复出厂通知 | `0x010A` | 1000 ms |
| 写对话状态 | `0x0407` | 0 ms |
| 定时器开关 | `0x0109` | 1000 ms |
| TTS 语句 | `0x0408` | 1000 ms |
| 唤醒通知 | `0x0413` | 1000 ms |
| 音频使能通知 | `0x040C` | 0 ms |
| 音量变化通知 | `0x040D` | 0 ms |
| ASR 文本 | `0x040F` | 1000 ms |
| 情绪文本 | `0x0412` | 1000 ms |

> 超时为 `0` 表示发出后不等待应答（等价于裸发）。keepalive（`0x0108`）使用 `uart_protocol_raw_limit_send`，队列积压时直接丢弃。

XModem 传输期间（`UART_PROTOCOL_MODE_XMODEM` / `_XMODEM_NET`），除 XModem 报文外的发送接口一律返回失败，避免插入普通帧破坏传输。

---

## 4. 命令字速查

### 4.1 模组状态查询（0x01xx）

| 请求 | 应答 | 名称 | 说明 |
|------|------|------|------|
| `0x0101` | `0x8101` | 读 MAC | 返回蓝牙 MAC，ASCII 格式 `aa:bb:cc:dd:ee:ff` |
| `0x0102` | `0x8102` | 读时间 | 返回 uint32 大端 Unix 秒 |
| `0x0103` | `0x8103` | 读版本 | 返回固件版本字符串（`FIRM_VERSION`） |
| `0x0104` | `0x8104` | 读模组状态 | 返回 1 字节系统状态码（见 §5.1） |
| `0x0105` | `0x8105` | 读 PID 信息 | 返回 pid/appid/accesskey/vendorid/model_id 等 |
| `0x010D` | `0x810D` | 读网络状态 | 返回 Wi-Fi 状态、RSSI、IP/掩码/网关 |

> `0x010D` 的处理函数 `protocol_net_status_req()` 已实现，但**未注册进分发表**，当前固件不会响应此命令。

### 4.2 模组控制（0x02xx）

| 请求 | 应答 | 名称 | 说明 |
|------|------|------|------|
| `0x0201` | `0x8201` | 设置 PID 信息 | 写入设备信息并触发信息校验；任一项失败则整体回滚 |
| `0x0202` | `0x8202` | 重启 | 先回应答，再触发重启 |
| `0x0203` | `0x8203` | 恢复出厂 | 先回应答，再触发恢复出厂 |
| `0x0204` | `0x8204` | 音频参数 | 下发 mic 增益、RMS 参数、音量曲线 |
| `0x0205` | `0x8205` | 模组运行模式 | 1 字节；写入成功后重启生效 |

### 4.3 物模型（0x03xx）

| 请求 | 应答 | 名称 | 方向 | 说明 |
|------|------|------|------|------|
| `0x0301` | `0x8301` | 属性变更上报 | MCU → 模组 | MCU 上报属性变化，模组转发云端 |
| `0x0302` | `0x8302` | 事件触发上报 | MCU → 模组 | MCU 上报事件（含参数） |
| `0x0303` | `0x8303` | 属性通知上报 | MCU → 模组 | MCU 主动通知属性值 |
| `0x0304` | `0x8304` | 属性读 | 模组 → MCU | 云端读属性，模组向 MCU 取值 |
| `0x0305` | `0x8305` | 属性写 | 模组 → MCU | 云端写属性，模组下发到 MCU |
| `0x0306` | `0x8306` | 动作调用 | 模组 → MCU | 云端调用动作 |
| `0x0307` | `0x8307` | 请求全量属性通知 | 模组 → MCU | 模组要求 MCU 上报全部属性 |

详见 §6。

### 4.4 语音项（0x04xx）

模组应答式（MCU 发请求）：

| 请求 | 应答 | 名称 | 说明 |
|------|------|------|------|
| `0x0401` | `0x8401` | 读音量 | 返回 1 字节音量（0–100） |
| `0x0402` | `0x8402` | 设音量 | 1 字节；非 0 值表示失败 |
| `0x0403` | `0x8403` | 读音色 | 返回 32 字节音色数据 |
| `0x0404` | `0x8404` | 设音色 | 语速/音量/角色码 |
| `0x0405` | `0x8405` | 读对话状态 | 1 字节：0 空闲，1 对话中 |
| `0x0406` | `0x8406` | 打断对话 | 中断当前 AI 对话 |
| `0x0409` | `0x8409` | 麦克风使能 | 1 字节开关 |
| `0x040A` | `0x840A` | 停止音频 | 可选 1 字节提示音编号 |
| `0x040B` | `0x840B` | TTS 使能 | 1 字节开关 |
| `0x040E` | `0x840E` | 文本转语音 | MCU 下发文本，模组请求云端 TTS |
| `0x0411` | `0x8411` | 文本对话 | MCU 下发文本作为对话输入 |
| `0x0414` | `0x8414` | 扬声器 PA 使能 | 1 字节开关 |

模组主动下行（不等待应答）：

| 命令字 | 名称 | 说明 |
|--------|------|------|
| `0x0106` | 时间同步 | 模组向 MCU 同步当前 Unix 时间 |
| `0x0107` | 模组状态变化 | 系统状态码变化时通知 |
| `0x0108` | Keepalive | 周期性保活，队列积压时丢弃 |
| `0x0109` | 定时器开关 | 通知 MCU 定时器触发 |
| `0x010A` | 恢复出厂通知 | 恢复出厂前通知 MCU |
| `0x0407` | 写对话状态 | 模组通知 MCU 对话状态变化 |
| `0x0408` | TTS 语句 | 模组把 TTS 文本分片下发给 MCU |
| `0x040C` | 音频使能通知 | 音频总开关变化通知 |
| `0x040D` | 音量变化通知 | 音量变化时通知 MCU |
| `0x040F` | ASR 文本 | 模组把识别结果下发给 MCU |
| `0x0412` | 情绪文本 | 模组下发情绪标记 |
| `0x0413` | 唤醒通知 | 唤醒词命中时通知 MCU |

> 上表中 `0x0106`–`0x0109`、`0x0407`、`0x0408` 注册在分发表中，以「模组发请求、MCU 应答」的形式发出（见 §3）。`0x010A`、`0x040C`、`0x040D`、`0x040F`、`0x0412`、`0x0413` 未注册在分发表中，由业务代码直接调用发送函数触发。

### 4.5 OTA（0x08xx）

| 命令字 | 名称 | 方向 |
|--------|------|------|
| `0x0801` | `WRITE_OTA_START` | 模组 → MCU 升级开始通知 |
| `0x8801` | `WRITE_OTA_START_RSP` | MCU → 模组 应答 |
| `0x0802` | `READ_OTA_START` | MCU → 模组 请求固件参数 |
| `0x8802` | `READ_OTA_START_RSP` | 模组 → MCU 参数应答，之后进入 XModem |

> 完整的报文结构、超时与 XModem 阶段说明见 [MCU 固件升级说明](MCU_OTA.md)。

### 4.6 产测（0x0Fxx）

| 请求 | 应答 | 名称 | 说明 |
|------|------|------|------|
| `0x0F01` | `0x8F01` | 产测初始化 | 停止 BLE、启动 Wi-Fi 扫描环境；0 成功 |
| `0x0F02` | `0x8F02` | 写入 Wi-Fi 信息 | SSID/密码（长度前缀格式）；0 成功 |
| `0x0F03` | `0x8F03` | 读版本 | 返回固件版本字符串 |
| `0x0F04` | `0x8F04` | 读 Wi-Fi 状态 | 返回产测状态码（见 §5.2） |
| `0x0F05` | `0x8F05` | 快速测试 | 扫描指定 SSID，返回 RSSI（int8） |

产测 Wi-Fi 信息载荷格式：

```text
[ssid_len:1][ssid:ssid_len][psk_len:1][psk:psk_len]
```

约束：`ssid_len` 取 1–31，`psk_len` 不超过 63。

---

## 5. 状态码

### 5.1 系统状态码（`0x0104` / `0x0107` 返回）

定义于 [`joyinside_global.h`](../main/joyinside_global.h) 的 `system_status_t`：

| 值 | 名称 | 含义 |
|----|------|------|
| 0 | `WAIT_UART_INFO` | 等待 MCU 通过 UART 下发设备信息 |
| 1 | `NOT_CONFIG` | 已配网信息缺失，等待 BLE 配网 |
| 2 | `CONFIGED_NOT_WIFI` | 信息完整，正在连接 Wi-Fi |
| 3 | `CONFIGED_WIFIED_AND_INIT` | 已联网，正在初始化 |
| 4 | `CONFIGED_WIFIED_NOT_CLOUD` | 已联网，正在连接云端 |
| 5 | `CONFIGED_WIFIED_CLOUDED` | 全部就绪 |
| 0xFE | `NOT_WORK` | 非工作模式 |
| 0xFF | `UNKONW` | 未知 |

### 5.2 产测 Wi-Fi 状态码（`0x0F04` 返回）

| 值 | 名称 | 含义 |
|----|------|------|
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

物模型上报专用结果码：

| 值 | 名称 | 含义 |
|----|------|------|
| 0x00 | `UART_SPEC_RESULT_CODE_SUCCESS` | 成功 |
| 0x01 | `UART_SPEC_RESULT_CODE_FAILED` | 失败 |
| 0xFF | `UART_SPEC_RESULT_CODE_UNKNOWN_ERR` | 未知错误 |

---

## 6. 物模型载荷格式

物模型层使用 **TLV** 编码：先给出 siid/piid 定位属性，再给出类型字节与值。

### 6.1 属性写 / 通知（`0x0301`、`0x0303`）

```text
[count:1]
  ├─ [siid:4 BE][piid:4 BE][type:1][value...]   × count
```

### 6.2 属性读请求（`0x0304`，模组 → MCU）

```text
[count:1]
  ├─ [siid:4 BE][piid:4 BE]                     × count
```

### 6.3 属性读应答（`0x8304`，MCU → 模组）

```text
[count:1]
  ├─ [siid:4 BE][piid:4 BE][result_code:1][type:1][value...] × count
```

### 6.4 属性写应答（`0x8305`，MCU → 模组）

```text
[count:1]
  ├─ [siid:4 BE][piid:4 BE][result_code:1]      × count
```

### 6.5 事件上报（`0x0302`）

```text
[siid:4 BE][eiid:4 BE][count:1]
  ├─ [piid:4 BE][type:1][value...]              × count
```

### 6.6 动作调用（`0x0306`，模组 → MCU）

```text
[siid:4 BE][aiid:4 BE][arg_cnt:1]
  ├─ [piid:4 BE][type:1][value...]              × arg_cnt
```

### 6.7 动作应答（`0x8306`，MCU → 模组）

```text
[siid:4 BE][aiid:4 BE][result_code:1][arg_cnt:1]
  ├─ [piid:4 BE][type:1][value...]              × arg_cnt
```

### 6.8 类型字节与值编码

类型常量定义于 [`joyinside_format.h`](../main/uart_protocol/joyinside_format.h)：

| type | 名称 | 值编码 |
|------|------|--------|
| 1 | `BOOL` | 1 字节，0/1 |
| 2 | `UINT8` | 1 字节 |
| 3 | `UINT16` | 2 字节大端 |
| 4 | `UINT32` | 4 字节大端 |
| 5 | `INT8` | 1 字节 |
| 6 | `INT16` | 2 字节大端 |
| 7 | `INT32` | 4 字节大端 |
| 8 | `FLOAT` | 4 字节大端 IEEE754 |
| 9 | `STRING` | `[len:1][内容:len]` |
| 10 | `HEX` | 与 STRING 同构（当前实现未处理） |
| 11 | `NUMBER` | `[小数位:1][int64 大端:8]`，值 = 整数 / 10^小数位 |
| 12 | `ARRAY` | `[元素数:1][元素 type:1][元素值...]` |
| 13 | `COMBINATION` | `[子项数:1]{[piid:4 BE][type:1][值...]}` |

嵌套限制：

- 数组元素类型不能再是 `ARRAY`。
- `COMBINATION` 最多允许 **1 层**嵌套（`PROP_VALUE_MAX_COMB_DEPTH = 1`），超出返回内部错误。

### 6.9 result_code 取值

属性写/读、动作应答中的 `result_code` 为 int8。0 表示成功；非 0 表示失败，模组按 `result_code_parse()` / `action_result_code_parse()` 映射为云端错误码与描述。

---

## 7. 超时与重试

| 交互 | 超时 | 常量 |
|------|------|------|
| 属性读（`0x0304`） | 1000 ms | `PROTOCOL_PROP_READ_RESULT_TIMEOUT` |
| 属性写（`0x0305`） | 1000 ms | `PROTOCOL_PROP_WRITE_RESULT_TIMEOUT` |
| 动作调用（`0x0306`） | 1000 ms | `PROTOCOL_PROP_INVOKE_ACTION_TIMEOUT` |
| 模组主动下行（`0x0106` 等） | 1000 ms | `UART_PROTOCOL_DELAY_TIME` |
| 全量属性通知重试 | 失败 5 分钟、成功 3 小时 | `reset_req_notify_all_timeout()` |

超时后模组会把 "TIMEOUT" 作为失败原因回复云端，MCU 侧需保证在超时窗口内应答。

---

## 8. MCU 侧对接检查清单

- [ ] 波特率与模组一致：默认 115200、8N1、无流控；若 GPIO1 被拉低则为 9600。
- [ ] 实现帧解析：帧头 `0x41 0x54`、Version `0x0001`、大端字段、校验和为前序字节之和低 8 位。
- [ ] 校验和的累加范围是「Header 到 Payload 末尾」，不含校验字节本身。
- [ ] 单帧不超过 1024 字节，Payload 不超过 1015 字节。
- [ ] 对模组的请求（`0x0101` 等）在同一命令字置高位后应答（`0x8101`）。
- [ ] 物模型读/写/动作调用需在 1 秒内应答，否则云端收到超时。
- [ ] 属性值按 §6.8 的 TLV 编码，注意多字节整数一律大端。
- [ ] 处理 `0x0108` keepalive 与 `0x0107` 状态变化通知（模组主动下发，无需应答）。
- [ ] 设备信息可通过 `0x0201` 下发，也可由产测工具或 `setpid` 命令写入。

---

## 9. 相关文档

- [MCU 固件升级说明](MCU_OTA.md) — XModem OTA 完整对接流程
- [快速开始](quick-start.md) — 硬件引脚与调试接口
- [Main 应用层 API](main.md) — `uart_protocol` 模块接口说明
