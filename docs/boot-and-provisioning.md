# 启动与配网流程

> [English](en/boot-and-provisioning.md) | 简体中文

本文描述设备从上电到云端就绪的完整流程，包括初始化顺序、状态机流转、BLE 配网时序与常见失败点。内容基于 [`main/main.c`](../main/main.c)、[`main/ble.c`](../main/ble.c)、[`components/nimble_app/`](../components/nimble_app/)、[`components/wifi_manager/`](../components/wifi_manager/) 与 [`main/dev_info/dev_info.c`](../main/dev_info/dev_info.c) 整理。

---

## 1. 上电初始化顺序

`app_main()`（[`main.c`](../main/main.c)）中的实际执行顺序如下，顺序不可随意调整：

```text
 1.  打印 Joyinside S3 model version: <FIRM_VERSION>；主任务优先级提到 12
 2.  malloc + memset 分配 _global；notify_voice_num = -1，fisrt = 0
 3.  （#if 0 关闭）botton_init() 与 NV3002B LCD 初始化
 4.  cJSON hooks 指向 PSRAM
 5.  joyinside_kv_init()              NVS KV 存储
 6.  flash_mount_init()               SPIFFS 挂载：voice → /v，mcu → /mcu
 7.  joyinside_event_init(0)          事件总线
 8.  uart_init() / uart_handler()     UART1 与收发任务
 9.  joyinside_timer_init()           软件定时器
10.  board_init()                     板级：I2C、ES8311、ES7210、I2S
11.  read_init_info()                 读取持久化配置（全双工/连续对话/使能开关/音量曲线/麦克风增益/运行模式）
12.  CONFIG_VENDOR_DEMO 或 USE_TEST_PID 时调用 set_default_product_info()
13.  打印 Module run mode: <run_mode>
14.  board_enable_input(...) / board_enable_output(false)   输出默认关闭
15.  run_mode == 0 分支：
       audio_init(0)、wifi_manager_init()、device_timer_init()、cron_alarm_init()、
       joyinside_book_init()、set_default_vol()
16.  创建 global_timer（3 秒）、注册唤醒事件 JOYINSIDE_WAKEUP_EVENT → wake_up_process
      创建 chat_timer（周期 0，需手动 reset）
17.  joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK)     事件入队
18.  console_repl_start()                                 启动 joyinside> 控制台
19.  system_status_set(JOYINSIDE_SYSYTEM_STATUES_UNKONW)  状态置为 0xFF
20.  run_mode != 0 分支：audio_init(1)，状态置为 JOYINSIDE_SYSTEM_STATUES_NOT_WORK（0xFE），不启动业务
21.  遍历 events[] 注册事件处理函数
22.  xTaskCreatePinnedToCoreWithCaps(sys_monitor_task, 128K, PSRAM)   系统监控
23.  while (1) joyinside_event_run();                     事件循环（不返回）
```

几个容易看错的地方：

- **`board_init()` 在 `read_init_info()` 之前**：`read_init_info()` 里会调用 `board_input_set_gain()` / `board_output_set_volume_map()`，因此必须先完成板级初始化。
- **LCD 与按键驱动当前未编译**：第 3 步整块被 `#if 0` 包住，尽管 Kconfig 里有 `CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE`（`demo` 配置为 `y`），实际不会初始化 NV3002B，也不存在按键驱动。
- **`INFO_CHECK` 在第 17 步入队，但事件处理函数在第 21 步才注册、事件循环第 23 步才启动**：事件只是排队，真正处理发生在进入 `joyinside_event_run()` 之后。
- `read_init_info()` 中 `full_duplex`、`persistent_dialogue`、音量曲线、麦克风增益全部来自 KV，代码里没有厂商级默认值（`xiangshan` 只改 `CHAT_TIMEOUT`）。

### 1.1 文件系统挂载点

| 挂载点 | 分区 | 参数 | 说明 |
|--------|------|------|------|
| `/v` | `voice`（3M SPIFFS） | `max_files = 5`，`format_if_mount_failed = false` | 语音提示音资源，路径形如 `/v/d/xxx.wav`。挂载失败**不**自动格式化 |
| `/mcu` | `mcu`（1M SPIFFS） | `max_files = 3`，`format_if_mount_failed = true` | MCU 固件缓存，挂载失败自动格式化 |

挂载成功后打印两行 `Partition <label> size: total: %d, used: %d, free: %d`，可用于确认语音资源是否与厂商匹配。

`model` 分区（唤醒词模型 `srmodels.bin`）由 ESP-SR 组件自行读取，不通过 VFS 挂载。

`CONFIG_VENDOR_MEILING` 下还会在挂载后校验 `/v/d/voice_exit_0.wav`：不存在或大小不等于内嵌数组长度（`voice_exit_0_wav_len = 124052/32*32`）时，从 `voice_exit_0_16k.h` 重写该文件。

---

## 2. 状态机

设备状态由 `system_status_t`（[`main/joyinside_global.h`](../main/joyinside_global.h)）表示，是 1 字节枚举：

| 值 | 枚举 | 含义 |
|----|------|------|
| 0 | `JOYINSIDE_SYSTEM_STATUS_WAIT_UART_INFO` | 等待 MCU 下发设备信息 |
| 1 | `JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG` | 正在 BLE 配网广播 |
| 2 | `JOYINSIDE_SYSTEM_STATUES_CONFIGED_NOT_WIFI` | 已配置，正在连接 Wi-Fi |
| 3 | `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_AND_INIT` | 已联网，正在准备初始化 |
| 4 | `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_NOT_CLOUD` | 正在连接云端 |
| 5 | `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED` | 全部就绪 |
| `0xFE` | `JOYINSIDE_SYSTEM_STATUES_NOT_WORK` | 非工作模式（`run_mode != 0`） |
| `0xFF` | `JOYINSIDE_SYSYTEM_STATUES_UNKONW` | 未知（配网超时、恢复出厂、上电初始） |

与 MCU 的同步方式：

| 方向 | 命令 | 载荷 |
|------|------|------|
| MCU → 模组 | `0x0104`（`PROTOCOL_CMD_MODEL_STATUS_REQ`） | 空，模组以 `0x8104` 回 1 字节当前状态 |
| 模组 → MCU | `0x0107`（`PROTOCOL_CMD_MODEL_STATUS_CHANGE`） | 1 字节状态；由 `system_status_set()` 在状态**发生变化**时主动发送 |

`system_status_set()` 只在状态值与当前值不同时才写 `_global->state`、打印 `System status: %d` 并发 `0x0107`，因此重复设置同一状态不会产生 UART 流量。

### 2.1 信息校验决定分支

`JOYINSIDE_EVENT_INFO_CHECK` 由 `joyinside_info_check()` 处理，它调用 `devinfo_check()` **按以下固定顺序**检查 KV（`main/dev_info/dev_info.c`）：

| 顺序 | 检查的 KV | 缺失时返回 | 枚举值 | 后续动作 |
|------|-----------|------------|--------|----------|
| 1 | `appid` | `NOT_JOYINSIDE_INFO` | 3 | 状态置 `WAIT_UART_INFO`，等待 UART 下发 |
| 2 | `accessKeyID` | `NOT_JOYINSIDE_INFO` | 3 | 同上 |
| 3 | `accessKeySecert` | `NOT_JOYINSIDE_INFO` | 3 | 同上 |
| 4 | `vendorid` | `NOT_JOYINSIDE_INFO` | 3 | 同上 |
| 5 | `ssid` | `NOT_WIFI` | 2 | 触发 `START_BLE` 进入配网 |
| 6 | `pid` | `NOT_XIOT_PID` | 4 | 状态置 `WAIT_UART_INFO`，等待 UART 下发 |
| 7 | `config_url` | `NOT_XIOT_INFO` | 5 | 触发 `START_BLE` 进入配网 |
| — | 全部存在 | `SUCCESS` | 0 | 触发 `START_WIFI_CONNECT` |
| — | `did` 异常 | `NOT_DID` | 1 | `board_enable(false)` + `esp_restart()` |
| — | 其他/默认 | `UNKONW` | 0xFF | 同上，打印 `Error in info check(%d)...` 后重启 |

注意：

- 顺序不是"先 pid 后 ssid"：**`ssid` 在 `pid` 之前**检查，因此两者都缺失时先走 `NOT_WIFI`（配网），而不是卡在 `WAIT_UART_INFO`。
- `botid` 的检查与分支在源码中被 `#if 0` 关闭：`botid` 改为联网后在 `prepare_init_task()` 中申请，不再是启动前置条件。
- `NOT_JOYINSIDE_INFO` 与 `NOT_XIOT_PID` 都会把状态置为 `WAIT_UART_INFO` 并**静默等待**，不会主动申请 BLE 配网。

---

## 3. 完整流程

### 3.1 总览

```text
上电
 │
 ├─ INFO_CHECK ──► devinfo_check()（顺序：appid→accessKeyID→accessKeySecert→vendorid→ssid→pid→config_url）
 │                    │
 │      ┌─────────────┴──────────────┐
 │      │                            │
 │   信息不全                     信息完整
 │      │                            │
 │      ▼                            ▼
 │  START_BLE                   START_WIFI_CONNECT
 │  ├─ 状态置 NOT_CONFIG(1)          │
 │  ├─ 播放 please_connect.wav       ▼
 │  ├─ 周期扫描 Wi-Fi（30s/10AP）  wifi_connect_start()
 │  └─ 广播 JD.IoT.<MAC>            ├─ wifi_manager_init()
 │      │                           ├─ joyinside_cloud_init()
 │      │                           ├─ joyinside_iot_cloud_init()
 │      │                           ├─ prox_wakeup_udp_init()
 │      │                           ├─ wifi_manager_connect(ssid, psk)
 │      │                           └─ 状态置 CONFIGED_NOT_WIFI(2)
 │      │  App 配网下发                      │
 │      └──► ssid/psk/server_url        WIFI event: GOT_IP
 │           cert_token/timestamp            │
 │              │                            ▼
 │              │                      WIFI_NET_READY → net_ready()
 │              │                      ├─ ntp_restart()
 │              │                      └─ 时间 < 1750219200 时等待
 │              │                            │
 │              │                     NTP_SYNC_SUCCESS（0x0107 同步时间给 MCU）
 │              │                            │
 │              └──────────┬─────────────────┘
 │                         ▼
 │                  PROPARE_INIT → prepare_init_task()（4K 栈任务）
 │                  ├─ request_public_config()  仅当 access_url/did/dev_cert/private_key 不全
 │                  ├─ request_dev_cert()       需要 cert_token
 │                  ├─ request_botid()          需要 accesskey/vendorid
 │                  └─ 成功后播放 net_connect_success.wav（仅首次配网 fisrt=1）
 │                         │
 │                         ▼
 │                  CONNECT_CLOUD → connect_cloud()
 │                  ├─ 状态置 CONFIGED_WIFIED_NOT_CLOUD(4)
 │                  ├─ joyinside_iot_cloud_start()   XIoT 云
 │                  └─ joyinside_cloud_connect()     AI 云
 │                         │
 │                         ▼
 │                  XIOT_CLOUD_CONNECTED → 状态置 CONFIGED_WIFIED_CLOUDED(5)
 │                         │
 │                         ▼
 │                  就绪：唤醒词 → 对话 → TTS
```

关键细节：

- `wifi_connect_start()` 在调用 `wifi_manager_connect()` **之后**才把状态置为 2（`CONFIGED_NOT_WIFI`）；若已连接或正在连接则提前返回（`wifi_manager_is_connected() || wifi_manager_is_connecting()`），不改变状态。只有 `_global->fisrt == 1`（刚完成配网）时才播放 `wifi_connecting.wav`。
- `net_ready()` 同时挂在 `WIFI_NET_READY` 与 `NTP_SYNC_SUCCESS` 两个事件上：`WIFI_NET_READY` 走 `ntp_restart()` + 时间下限校验；`NTP_SYNC_SUCCESS` 先 `protocol_write_time()` 把时间同步给 MCU，再推进到 `PROPARE_INIT`。两个分支都会检查状态，`>= CONFIGED_WIFIED_AND_INIT` 时直接返回，避免重复初始化。
- `prepare_init_task()` 用 `xTaskCreatePinnedToCoreWithCaps` 创建，栈 **4KB**（源码里 `INIT_TASK_STACK` 的 8KB 宏未被使用），堆分配走 PSRAM。
- 公有配置与证书申请各重试 `REQUESET_TRY_MAX = 5` 次；失败分别跳到 `AI_CLOUD_CONNECT_ERR` / `PROPARE_INIT`。`botid` 申请失败会打印 `Request botid error, do not request the botid, start to connect.` 并跳到 `AI_CLOUD_CONNECT_ERR`，不再继续 `CONNECT_CLOUD`。
- 只有 `XIOT_CLOUD_CONNECTED` 会把状态置为 5（`xiot_cloud_connected()` 同时调用 `protocol_req_notify_all()` 拉一次全量属性）；`AI_CLOUD_CONNECTED` 只做 `joyinside_cloud_chat_update()`。

### 3.2 事件处理表

`events[]` 中注册的核心处理（[`main.c`](../main/main.c)）：

| 事件 | 处理函数 | 作用 |
|------|----------|------|
| `INFO_CHECK` | `joyinside_info_check` | 校验设备信息，决定进入配网还是联网 |
| `START_WIFI_CONNECT` | `wifi_connect_start` | 初始化各云模块并连接 Wi-Fi |
| `WIFI_NET_READY` | `net_ready` | 启动 NTP 并校验时间下限 |
| `NTP_SYNC_SUCCESS` | `net_ready` | 时间就绪，向 MCU 同步时间并推进状态 |
| `PROPARE_INIT` | `joyinside_prepare_init` | 创建任务拉取公有配置、设备证书、botId |
| `CONNECT_CLOUD` | `connect_cloud` | 连接 XIoT 云与 AI 云 |
| `XIOT_CLOUD_CONNECTED` / `XIOT_CLOUD_DISCONNECT` | `xiot_cloud_connected` / `xiot_cloud_disconnected` | 状态置 5 / 回退到 4 |
| `AI_CLOUD_CONNECTED` / `AI_CLOUD_DISCONNECT` / `AI_CLOUD_CONNECT_ERR` | `joyinside_cloud_connected` / `joyinside_cloud_disconnected` / `joyinside_cloud_connect_err` | AI 云会话建立与失败提示 |
| `START_BLE` / `STOP_BLE` | `ble_config_start` / `ble_config_stop` | 启停 BLE 配网与 Wi-Fi 周期扫描 |
| `STOP_WIFI` | `wifi_connect_stop` | 断开 Wi-Fi |
| `CHAT_EXIT` / `AI_CLOUD_CHAT_ASR` / `AI_CLOUD_BOOK_PLAY` / `AI_CLOUD_BOOK_STOP` | `joyinside_chat_exit` / `joyinside_chat_asr` / … | 对话与有声书流程 |
| `MODULE_PROPITES_NOIFY` | `joyinside_module_spec_notify` | 周期性上报物模型属性 |
| `REBOOT` / `RESET` | `system_reboot` / `system_reset` | 重启 / 恢复出厂 |
| `WIFI_CONNECTING` / `WIFI_CONNECTED` / `WIFI_CONNECT_FAILED` | 未注册（源码中注释掉） | Wi-Fi 状态由 `wifi_manager` 内部重连，不进入事件处理表 |

### 3.3 NTP 对时

`ntp_init()`（[`main/ntp.c`](../main/ntp.c)）配置 SNTP：

| 项目 | 值 |
|------|-----|
| 服务器 | `ntp4.aliyun.com`（启用列表仅此一个，其余国内服务器在源码中被 `#if 0` 关闭） |
| 工作模式 | `SNTP_OPMODE_POLL` |
| 时区 | `TZ=CST-8` |
| 同步周期 | 3600000 ms（1 小时） |
| 同步模式 | `SNTP_SYNC_MODE_SMOOTH` |
| 同步回调 | `settimeofday()` + 打印 `ntp time : <本地时间>` / `system time : ...` + 触发 `NTP_SYNC_SUCCESS` |

`net_ready()` 在 `WIFI_NET_READY` 分支有一道时间下限校验：系统时间早于 `1750219200`（2025-06-18 12:00:00）时打印 `Not the time, wait the ntp time.` 并返回，等待 NTP 回调再次触发事件——证书校验依赖正确时间。

---

## 4. BLE 配网

### 4.1 触发条件与副作用

`devinfo_check()` 返回 `NOT_WIFI`(2) 或 `NOT_XIOT_INFO`(5) 时触发 `START_BLE`。`ble_config_start()`：

1. 若当前状态已是 `NOT_CONFIG`(1)，直接返回，避免重复启动；
2. `wifi_scan_timer_start()`：每 **30 秒**扫描一次、最多 **10** 个 AP，供 App 的 Wi-Fi 列表命令使用；
3. 播放 `file://v/d/please_connect.wav`；
4. 读取 BT MAC（`esp_read_mac(..., ESP_MAC_BT)`）、KV `pid` 与 `model_id`；
5. 创建 **30 分钟**超时定时器 `conf_timer`；
6. `ble_start(mac, did, pid, model_id, config_timer)` 启动 NimBLE；
7. 状态置 `NOT_CONFIG`(1)，`_global->fisrt = 1`。

### 4.2 广播与设备名

设备名格式为 `JD.IoT.<蓝牙MAC>`（小写十六进制，无分隔符），由 [`ble.c`](../main/ble.c) 生成：

```c
snprintf(dev_name, sizeof(dev_name), "JD.IoT.%02x%02x%02x%02x%02x%02x", ...);
```

广播参数与载荷（[`nimble_app.c`](../components/nimble_app/nimble_app.c) `start_advertise()`）：

- 连接模式 `BLE_GAP_CONN_MODE_UND`，可发现模式 `BLE_GAP_DISC_MODE_GEN`；
- 广播间隔 `itvl_min = itvl_max = 160`（单位 0.625 ms，即 **100 ms**），`duration = BLE_HS_FOREVER`；
- 首选 MTU **247**（`ble_att_set_preferred_mtu`）；
- **广播包只放 Service Data（UUID 0xFE70），设备名放在 Scan Response**（`fields.name_is_complete = 1`），因此只做被动扫描时看不到名字。

Service Data 字段布局（`svc_dat_set()`）：

| 字段 | 长度 | 说明 |
|------|------|------|
| UUID | 2 | `0x70 0xFE`（小端，即 0xFE70） |
| 标志 1 | 1 | 固定 `0x04` |
| 标志 2 | 1 | `did` 存在时 `0x00`，否则 `0x02` |
| PID | 4 | 大端产品 ID |
| DID | 8 | 设备 ID，无则全 0 |
| MAC | 6 | 蓝牙 MAC，**逆序写入**（`mac[5]…mac[0]`） |
| Model ID | 2 | 大端型号 ID |

> 实现细节：缓冲区为 `_svc_dat[24]`，上面字段实际填充 23 字节，但下发长度用的是 `sizeof(_svc_dat)`（24），因此广播里 Service Data 末尾多一个 `0x00`。解析方按上述布局取前 23 字节即可。两个标志字节也不是"一个 Flag"，按 2 字节读取。

### 4.3 GATT 服务与加密通道

| 项目 | 值 |
|------|-----|
| 服务 UUID | `0xFE70`（`_tls_srv_uuid`） |
| 特征 1 | `0x0001`，属性 `WRITE_NO_RSP`，App → 模组（`_tls_chr_recv_cb`） |
| 特征 2 | `0x0002`，属性 `NOTIFY`，模组 → App（`_notify_handle`） |
| 加密 | 通道内数据经 `jd_gatt_tls`（TLS）处理，握手状态由 `handshake_status_recv()` 回调；`HANDSHAKE_STATUS_SUCCESS` / `HANDSHAKE_STATUS_SKIPPED` 视为握手成功 |

时序：连接 → 握手（失败累计次数由 `update_handshake_fail_time()` 记录）→ 下发配网数据（`0x11`）→ 模组回 3 字节 ACK → 断链（App 可发 `0x1D` `JD_DEV_MODEL_CMD_CLOSE_GATT_CONNECTION` 主动断开）。

### 4.4 配网数据下发（命令 `0x11`）

App 通过特征 `0x0001` 下发，`ble_wifi_config()`（[`ble_gatt_tls.c`](../components/nimble_app/ble_gatt_tls.c)）按"长度 + 值"顺序解析 5 个字段：

```text
| cmd(0x11) | msgid | ssid_len | ssid | psk_len | psk | token_len | token | server_len | server | ts_len | timestamp |
```

解析完成后立即回 3 字节 ACK `{0x00, msgid, 0x00}`，并置 `HAS_CONFIGERED` 标志，随后调用 `ble_config_cb()`（[`ble.c`](../main/ble.c)）按以下顺序落库：

| 字段 | 处理 |
|------|------|
| `server_url` | 写入 KV `config_url`；为 `NULL` 时用 `PUBLIC_CONFIG_REQUEST_DEFAULT_URL` 兜底；写失败触发 `REBOOT` |
| `cert_token` | `cert_token_set()` 保存；失败仅告警，不中断 |
| `timestamp` | 按毫秒解析后 `settimeofday()`（`tv_usec = (ts%1000)*1000`）；失败仅告警 |
| `ssid` | 写入 KV `ssid`；失败打印 `save ssid to nvs failed` 并触发 `REBOOT` |
| `psk` | 写入 KV `psk`；失败先删除 `ssid` 再触发 `REBOOT` |

全部写入成功后：触发 `STOP_BLE` → 播放 `config_connecting.wav` → 触发 `INFO_CHECK` → 释放配网超时定时器（`joyinside_timer_free`）。

### 4.5 配网状态查询（`0x25` → `0x26`）

App 发送 `0x25`（`JD_DEV_MODEL_CMD_CONFIGURE_STATUS_GET`，带 `msgid`），模组回 `0x26`：

```text
| 0x26 | msgid | status 高字节 | status 低字节 |
```

枚举定义（[`ble_gatt_tls.h`](../components/nimble_app/ble_gatt_tls.h)）列了 9 种状态，但**当前实现只会返回其中 3 种**：

| 值 | 含义 | 实现状态 |
|----|------|----------|
| `0x0000` | 配网成功（已收到配置且 `wifi_manager_is_connected()`） | 使用 |
| `0x0001` | 正在连接 Wi-Fi（`wifi_manager_is_connecting()`） | 使用 |
| `0xFFFF` | 未收到配置消息（默认值） | 使用 |
| `0x8001` | 连接 Wi-Fi 失败 | 代码分支被注释，不会返回 |
| `0x0002` / `0x8002` / `0x0003` / `0x8003` / `0xFFFE` | 获取证书 / 连接服务器相关 | 仅枚举定义，未使用 |

其他 GATT 命令字：`0x21` Wi-Fi 更新、`0x22` Wi-Fi 状态查询、`0x28` Wi-Fi 列表查询（返回 `0x29`）、`0x11` Wi-Fi 配置、`0x1D` 断开连接。

### 4.6 配网超时与退出

`CONFIG_TIMEOUT_SEC = 30*60`（30 分钟）。超时后 `ble_config_timeout()`：

1. 状态置 `UNKONW`（0xFF）；
2. 触发 `STOP_BLE` 停止广播并停止 Wi-Fi 扫描；
3. 停止定时器；
4. 播放 `wifi_connect_failed.wav`。

超时**不会**自动重启设备。恢复方式：控制台 `reset`（恢复出厂）或 MCU 下发 UART `0x0203`。源码里没有编译按键驱动（`botton_init()` 在 `#if 0` 中），因此不存在"长按 5 秒"的复位路径。

---

## 5. 就绪后的运行态

云端连接成功后，状态为 `CONFIGED_WIFIED_CLOUDED`(5)。此后的主要交互：

| 功能 | 说明 |
|------|------|
| 唤醒 | 本地 ESP-SR 检测唤醒词 → `JOYINSIDE_WAKEUP_EVENT` → `wake_up_process()`：先发 `0x0413` 唤醒通知，播放 `I_comeon.wav`（对话中再次唤醒则优先 `I_here2.wav`） |
| 对话 | 音频上行至 AI 云；ASR 结果经 `0x040F` 下发 MCU；TTS 经 `0x0408` 分片下发 |
| 属性上报 | `global_timer` 每 **10 秒** tick 一次（`GLOBAL_TIMER_RESET_SEC = 10`），计数到 0 时触发 `MODULE_PROPITES_NOIFY`，即约每 **60 秒**上报一次自身属性 |
| 全量属性请求 | 同一 tick 逻辑中对 MCU 发 `0x0307`，周期约 60 秒；`CONFIG_VENDOR_DEMO` 跳过该请求 |
| Keepalive | MCU 发 `0x0108`（`PROTOCOL_CMD_KEEPALIVE`），模组以 `uart_protocol_raw_limit_send()` **原样回 0x0108**；模组侧不主动发起心跳 |
| 系统监控 | `sys_monitor_task` 每 10 秒打印 `print_mem("monitor")` 与 `print_socket_info()`（任务列表统计因栈溢出风险被移除） |

---

## 6. 失败排查

按日志出现顺序排查（日志字符串均取自源码）：

| 现象 | 可能原因 | 排查方式 |
|------|----------|----------|
| 卡在 `WAIT_UART_INFO` | 缺少 `appid` / `accessKeyID` / `accessKeySecert` / `vendorid` / `pid` | 查 `Get the appid info faied` 等日志；通过 UART `0x0201` 下发，或控制台 `setpid` |
| 反复进入配网但 App 搜不到 | BLE 未启动或已超时 | 查 `ble_gap_adv_start success`；确认未超过 30 分钟；注意设备名在 Scan Response 中 |
| 配网后仍反复广播 | `ssid` / `psk` 写入 NVS 失败 | 查 `save ssid to nvs failed` / `save psk to nvs failed`；NVS 分区可能已满或损坏 |
| 连不上 Wi-Fi | 凭据错误、信号弱（阈值 RSSI -75） | 查 `Start to connect wifi: <ssid>`、`Wifi connected.`、`Wifi disconnect , reason: <code>`；控制台 `wifi status` |
| 卡在状态 2（已配置未联网） | 未拿到 IP | 查 `DHCP success(ip ...)` 日志与 `WIFI_NET_READY` 事件是否出现 |
| 有 IP 但不推进 | 时间早于 2025-06-18 12:00 | 查 `Not the time, wait the ntp time.` 与 `ntp time :`；确认 `ntp4.aliyun.com` 可达 |
| 证书申请失败 | `config_url` 或 `cert_token` 缺失 | 查 `Request public config error.` / `not the dev_cert_url or token.`，重试 5 次后跳到 `PROPARE_INIT` |
| botId 申请失败 | accesskey / vendorid 错误 | 查 `Request botid error, do not request the botid, start to connect.`；此路径不会继续连接云端 |
| 云端连不上 | 证书或网络问题 | 查 `connect cloud` 相关日志；确认 XIoT 与 AI 云地址可达、证书已写入 `dev_cert` / `private_key` |

### 6.1 常用诊断命令

控制台提示符为 `joyinside>`，命令注册见 `console_register_commands()`：

```text
version                     # 打印固件版本
pid                         # 查看已写入的设备信息
setpid <pid> <appid> <ak_id> <ak_secret> <vendorid> [feature_version] [model_id]
wifi status                 # Wi-Fi 状态、IP、RSSI
wifi connect <ssid> [password]
ps                          # 内存与任务
ls [path]                   # 浏览 /v、/mcu（默认 /v）
vol [0-100]                 # 设置/读取音量
wake_up                     # 打印 wake up!（当前为空实现，不会真正触发唤醒）
tts <text>                  # 文本转语音测试
log_level 1                 # verbose:0 debug:1 info:2 warning:3 error:4
reboot / reset              # 重启 / 恢复出厂
```

### 6.2 恢复出厂

三种方式：

| 方式 | 触发 |
|------|------|
| 控制台 | `reset`（`cmd_reset()` 直接调用 `system_reset()`） |
| UART | `0x0203`（`PROTOCOL_CMD_FACTORY_RESET_REQ`） |
| 代码内事件 | `JOYINSIDE_EVENT_RESET` |

`system_reset()` 的动作顺序：发 `0x010A`（`PROTOCOL_CMD_RESET_NOTIFY_REQ`）复位通知 → 状态置 `UNKONW` → 删除下列 KV → 清空闹钟文件 → 播放 `reset.wav` → 延时 1.5 秒 → `board_enable(false)` → `esp_restart()`。

删除的 KV：`ssid`、`psk`、`botid`、`vol`、`timer_blob`、`tts_e`、`uid`、`ae`、`me`、`se`、`fd`、`pd`、`vw`、`nw`、`run_mode`、`devicetoken`、`config_url`、`access_url`。

**不会**被删除的 KV：`mic_g`（麦克风增益）与 `vol_m`（自定义音量曲线）——对应的 `joyinside_kv_del` 在源码中被注释，恢复出厂后仍沿用旧值；若怀疑这两项导致听感异常，需另行处理。

按键复位**不可用**：按键驱动未编译（`botton_init()` 在 `#if 0` 中）。恢复出厂后设备回到等待配网状态。

---

## 相关文档

- [快速开始](quick-start.md) — 环境搭建、硬件要求、控制台命令
- [UART 协议规范](uart-protocol.md) — 模组与 MCU 的命令字与载荷格式
- [构建与发布](build-and-release.md) — 固件构建、合并整包与产线烧录
- [多厂商定制](vendor-customization.md) — 厂商差异与唤醒词/语音资源配置
- [Main 应用层 API](main.md) — 事件 ID 与初始化顺序附录

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
