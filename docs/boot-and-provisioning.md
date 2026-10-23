# 启动与配网流程

本文描述设备从上电到云端就绪的完整流程，包括初始化顺序、状态机流转、BLE 配网时序与常见失败点。内容基于 [`main/main.c`](../main/main.c)、[`main/ble.c`](../main/ble.c) 与 [`main/dev_info/dev_info.c`](../main/dev_info/dev_info.c) 整理。

---

## 1. 上电初始化顺序

`app_main()`（[`main.c`](../main/main.c)）中的初始化顺序不可随意调整：

```text
 1.  分配 _global 全局状态（malloc + memset）
 2.  cJSON hooks 指向 PSRAM
 3.  joyinside_kv_init()          NVS KV 存储
 4.  flash_mount_init()           SPIFFS 挂载：voice → /v，mcu → /mcu
 5.  joyinside_event_init(0)      事件总线
 6.  uart_init() / uart_handler() UART1 与收发任务
 7.  joyinside_timer_init()       软件定时器
 8.  read_init_info()             读取持久化配置（全双工/连续对话/使能开关/运行模式）
 9.  board_init()                 板级：I2C、ES8311、ES7210、I2S
10.  board_enable_input/output()  按配置使能输入，输出默认关闭
11.  audio_init()                 音频管线（run_mode 为 0 时）
12.  wifi_manager_init()          Wi-Fi
13.  device_timer_init()          设备定时器
14.  cron_alarm_init()            闹钟
15.  joyinside_book_init()        有声书
16.  set_default_vol()            默认音量
17.  创建 global_timer / chat_timer
18.  注册事件处理表 events[]
19.  sys_monitor_task            系统监控（128K 栈，PSRAM）
20.  joyinside_set_event(INFO_CHECK) 触发状态机
21.  console_repl_start()         启动 joyinside> 控制台
22.  joyinside_event_run()        进入事件循环（不返回）
```

> `CONFIG_VENDOR_DEMO` 或 `USE_TEST_PID` 时，第 8 步后会调用 `set_default_product_info()` 写入测试用设备信息。

### 1.1 文件系统挂载点

| 挂载点 | 分区 | 说明 |
|--------|------|------|
| `/v` | `voice`（3M SPIFFS） | 语音提示音资源。挂载失败**不**自动格式化 |
| `/mcu` | `mcu`（1M SPIFFS） | MCU 固件缓存。挂载失败自动格式化 |

`model` 分区（唤醒词模型）由 ESP-SR 组件自行读取，不通过 VFS 挂载。

---

## 2. 状态机

设备状态由 `system_status_t`（[`joyinside_global.h`](../main/joyinside_global.h)）表示，并通过 UART `0x0104` / `0x0107` 上报给 MCU：

| 值 | 状态 | 含义 |
|----|------|------|
| 0 | `WAIT_UART_INFO` | 等待 MCU 下发设备信息 |
| 1 | `NOT_CONFIG` | 正在 BLE 配网广播 |
| 2 | `CONFIGED_NOT_WIFI` | 正在连接 Wi-Fi |
| 3 | `CONFIGED_WIFIED_AND_INIT` | 已联网，准备初始化 |
| 4 | `CONFIGED_WIFIED_NOT_CLOUD` | 正在连接云端 |
| 5 | `CONFIGED_WIFIED_CLOUDED` | 全部就绪 |
| 0xFE | `NOT_WORK` | 非工作模式 |
| 0xFF | `UNKONW` | 未知 |

### 2.1 信息校验决定分支

`JOYINSIDE_EVENT_INFO_CHECK` 由 `joyinside_info_check()` 处理，它调用 `devinfo_check()` 依次检查以下 KV：

| 顺序 | 缺失的 KV | 返回状态 | 后续动作 |
|------|-----------|----------|----------|
| 1 | `appid` / `accessKeyID` / `accessKeySecert` / `vendorid` | `NOT_JOYINSIDE_INFO` | 等待 UART 下发 |
| 2 | `pid` | `NOT_XIOT_PID` | 等待 UART 下发 |
| 3 | `ssid` | `NOT_WIFI` | 进入 BLE 配网 |
| 4 | `config_url` | `NOT_XIOT_INFO` | 进入 BLE 配网 |
| — | 全部存在 | `SUCCESS` | 开始连接 Wi-Fi |
| — | `did` 异常 | `NOT_DID` / `UNKONW` | 关闭板级并重启 |

> `botid` 的检查在源码中被 `#if 0` 关闭：`botid` 在联网后由 `prepare_init_task` 自动申请，不再作为启动前置条件。

---

## 3. 完整流程

### 3.1 总览

```text
上电
 │
 ├─ INFO_CHECK ──► devinfo_check()
 │                    │
 │      ┌─────────────┴──────────────┐
 │      │                            │
 │   信息不全                     信息完整
 │      │                            │
 │      ▼                            ▼
 │  START_BLE                   START_WIFI_CONNECT
 │  （广播 JD.IoT.<MAC>）            │
 │      │                            ▼
 │      │                     wifi_connect_start()
 │      │                     ├─ joyinside_cloud_init()
 │      │                     ├─ joyinside_iot_cloud_init()
 │      │                     ├─ prox_wakeup_udp_init()
 │      │                     └─ wifi_manager_connect(ssid, psk)
 │      │                            │
 │      │  App 配网下发               ▼
 │      └──► ssid/psk/server_url  WIFI_NET_READY
 │           cert_token/timestamp      │
 │              │                      ▼
 │              │                 net_ready() → ntp_restart()
 │              │                      │
 │              │                      ▼
 │              │            NTP_SYNC_SUCCESS（同时向 MCU 同步时间）
 │              │                      │
 │              └──────────┬───────────┘
 │                         ▼
 │                  PROPARE_INIT
 │                  prepare_init_task()
 │                  ├─ request_public_config()  拉取配置
 │                  ├─ request_dev_cert()       申请设备证书
 │                  └─ request_botid()          申请 botId
 │                         │
 │                         ▼
 │                  CONNECT_CLOUD
 │                  connect_cloud()
 │                  ├─ joyinside_iot_cloud_start()   XIoT 云
 │                  └─ joyinside_cloud_connect()     AI 云
 │                         │
 │                         ▼
 │                  XIOT_CLOUD_CONNECTED / AI_CLOUD_CONNECTED
 │                  状态置为 CONFIGED_WIFIED_CLOUDED
 │                         │
 │                         ▼
 │                  就绪：唤醒词 → 对话 → TTS
```

### 3.2 事件处理表

`app_main()` 中注册的核心事件处理（[`main.c`](../main/main.c)）：

| 事件 | 处理函数 | 作用 |
|------|----------|------|
| `INFO_CHECK` | `joyinside_info_check` | 校验设备信息，决定进入配网还是联网 |
| `START_WIFI_CONNECT` | `wifi_connect_start` | 初始化各云模块并连接 Wi-Fi |
| `PROPARE_INIT` | `joyinside_prepare_init` | 拉取公有配置、设备证书、botId |
| `WIFI_NET_READY` | `net_ready` | 联网后启动 NTP 对时 |
| `NTP_SYNC_SUCCESS` | `net_ready` | 时间就绪，向 MCU 同步时间并推进状态 |
| `CONNECT_CLOUD` | `connect_cloud` | 连接 XIoT 云与 AI 云 |
| `START_BLE` / `STOP_BLE` | `ble_config_start` / `ble_config_stop` | 启停 BLE 配网 |
| `REBOOT` / `RESET` | `system_reboot` / `system_reset` | 重启 / 恢复出厂 |

### 3.3 NTP 对时

`ntp_init()` 配置 SNTP：

| 项目 | 值 |
|------|-----|
| 服务器 | `ntp4.aliyun.com`（当前启用列表仅此一个，其余国内服务器在源码中被 `#if 0` 关闭） |
| 时区 | `TZ=CST-8` |
| 同步周期 | 3600000 ms（1 小时） |
| 同步模式 | `SNTP_SYNC_MODE_SMOOTH` |

`net_ready()` 中有一道时间下限校验：系统时间早于 `1750219200`（2025-06-18 12:00:00）时会重新启动 NTP 并等待，因为证书校验依赖正确时间。

---

## 4. BLE 配网

### 4.1 触发条件

`devinfo_check()` 返回 `NOT_WIFI` 或 `NOT_XIOT_INFO` 时触发 `START_BLE`。若设备已处于 `NOT_CONFIG` 状态，`ble_config_start()` 会直接返回，避免重复启动。

### 4.2 广播与设备名

设备名格式为 `JD.IoT.<蓝牙MAC>`，由 [`ble.c`](../main/ble.c) 生成：

```c
snprintf(dev_name, sizeof(dev_name), "JD.IoT.%02x%02x%02x%02x%02x%02x", ...);
```

广播数据包含厂商自定义服务数据（UUID `0xFE70`），字段顺序：

| 字段 | 长度 | 说明 |
|------|------|------|
| UUID | 2 | `0x70 0xFE`（小端 0xFE70） |
| Flag | 1 | `0x04`；`did`与`证书` 存在时为 `0x00`，否则 `0x02` |
| PID | 4 | 大端产品 ID |
| DID | 8 | 设备 ID，无则填 0 |
| MAC | 6 | 蓝牙 MAC |
| Model ID | 2 | 大端型号 ID |

### 4.3 配网数据下发

App 通过 GATT TLS 加密通道下发配置，回调 `ble_config_cb()`（[`ble.c`](../main/ble.c)）依次处理：

| 字段 | 处理 |
|------|------|
| `server_url` | 写入 KV `config_url`；为空时用 `PUBLIC_CONFIG_REQUEST_DEFAULT_URL` 兜底 |
| `cert_token` | 调用 `cert_token_set()` 保存 |
| `timestamp` | 解析为毫秒时间戳并 `settimeofday()` |
| `ssid` | 写入 KV `ssid`；失败则触发重启 |
| `psk` | 写入 KV `psk`；失败则回滚删除 `ssid` 并重启 |

全部写入成功后：触发 `STOP_BLE` → 播放 `config_connecting.wav` → 触发 `INFO_CHECK` → 释放配网超时定时器。

### 4.4 配网状态上报

App 侧可通过 GATT 命令字 `0x26`（`JD_DEV_MODEL_CMD_CONFIGURE_STATUS`）查询配网进度，状态码定义于 [`ble_gatt_tls.h`](../components/nimble_app/ble_gatt_tls.h)：

| 值 | 含义 |
|----|------|
| `0x0000` | 配网成功 |
| `0x0001` | 正在连接 Wi-Fi |
| `0x8001` | 连接 Wi-Fi 失败 |
| `0x0002` | 正在获取证书 |
| `0x8002` | 获取证书失败 |
| `0x0003` | 正在连接服务器 |
| `0x8003` | 服务器连接失败 |
| `0xFFFE` | 未知错误 |
| `0xFFFF` | 未收到配置消息 |

### 4.5 配网超时

`ble_config_start()` 会创建一个 **30 分钟**的超时定时器（`CONFIG_TIMEOUT_SEC = 30*60`）。超时后 `ble_config_timeout()`：

1. 状态置为 `UNKONW`
2. 触发 `STOP_BLE` 停止广播
3. 停止定时器
4. 播放 `wifi_connect_failed.wav`

超时不会自动重启设备，可通过按键长按 5 秒或控制台 `reset` 命令重新开始。

---

## 5. 就绪后的运行态

云端连接成功后，状态置为 `CONFIGED_WIFIED_CLOUDED`。此后的主要交互：

| 功能 | 说明 |
|------|------|
| 唤醒 | 本地 ESP-SR 检测唤醒词 → `JOYINSIDE_WAKEUP_EVENT` → 播放应答音 → 上报 MCU（`0x0413`） |
| 对话 | 音频上行至 AI 云，ASR 结果经 `0x040F` 下发 MCU，TTS 经 `0x0408` 分片下发 |
| 属性上报 | 每 60 秒检查一次，向云端同步物模型属性 |
| 全量属性通知 | 周期性通过 `0x0307` 要求 MCU 上报全部属性 |
| Keepalive | 向 MCU 发送 `0x0108` 保活 |
| 系统监控 | `sys_monitor_task` 每 10 秒打印内存与 socket 统计 |

---

## 6. 失败排查

按日志出现顺序排查：

| 现象 | 可能原因 | 排查方式 |
|------|----------|----------|
| 卡在 `WAIT_UART_INFO` | 缺少 `appid`/`accessKeyID`/`accessKeySecert`/`vendorid`/`pid` | 通过 UART `0x0201` 下发，或控制台执行 `setpid` |
| 广播后 App 搜不到设备 | BLE 未启动或已超时 | 查日志 `NimBLE has completed startup`；确认 30 分钟未超时 |
| 配网后仍反复广播 | `ssid`/`psk` 写入 NVS 失败 | 查 `save ssid to nvs failed`；NVS 分区可能损坏 |
| 连不上 Wi-Fi | 凭据错误或信号弱 | 控制台 `wifi status` 查看状态与 RSSI |
| 卡在 `CONFIGED_NOT_WIFI` | 未收到 IP | 查 `WIFI_MGR_EVENT_GOT_IP` 是否出现 |
| 时间一直不对 | NTP 未同步 | 查 `ntp time :` 日志；确认设备早于 2025-06-18 时会等待 |
| 证书申请失败 | `config_url` 或 `cert_token` 缺失 | 查 `Request public config error` / `not the dev_cert_url or token` |
| botId 申请失败 | accesskey 信息错误 | 查 `Request botid error`；核对 `setpid` 写入值 |
| 云端连不上 | 证书或网络问题 | 查 `connect_cloud` 相关日志，确认 XIoT 与 AI 云地址可达 |

### 6.1 常用诊断命令

```text
pid                  # 查看已写入的设备信息
wifi status          # Wi-Fi 状态、IP、RSSI
ps                   # 内存与任务
log_level 1          # 切到 debug 观察协议细节
```

### 6.2 恢复出厂

三种方式：

| 方式 | 触发 |
|------|------|
| 按键 | 长按 5 秒（`CONFIG_VENDOR_DEMO` 下才编译按键驱动） |
| 控制台 | `reset` |
| UART | `0x0203` |

恢复出厂会清除配置并重启，设备回到等待配网状态。

---

## 7. 相关文档

- [快速开始](quick-start.md) — 环境搭建、硬件要求、控制台命令
- [UART 协议规范](uart-protocol.md) — 模组与 MCU 的命令字与载荷格式
- [Main 应用层 API](main.md) — 事件 ID 与初始化顺序附录
