# AIRC_esp32c3 代码架构说明

本文档介绍 AIRC_General_esp32c3 工程（ESP32-C3 WiFi/BLE 模组固件）的整体代码架构、模块职责、关键数据流与运行机制。

## 1. 工程概述

- 芯片平台: ESP32-C3
- 开发框架: ESP-IDF（CMake 构建，顶层 `project(components)`）
- 角色定位: 作为主控 MCU 的"网络模组"，通过 UART 与 MCU 通信，向上对接京东 XIOT 云平台，并提供 BLE 配网、OTA、本地定时器等能力
- 主要能力:
  - BLE（NimBLE）配网与安全通道（GATT over TLS）
  - WiFi 连接管理（状态机 + 指数退避重连 + 扫描）
  - XIOT 云协议客户端（xcp/xiot_protocol，JSON 报文）
  - UART 私有协议（与 MCU 交互：属性/事件/语音/OTA/产测）
  - 模组 OTA 与 MCU 固件 XMODEM 升级
  - 本地定时器调度（最多 25 条）与断电保持
  - littlefs 文件系统、NVS KV 存储、统一日志与事件循环 HAL

## 2. 目录结构

```
AIRC_esp32c3/
├── CMakeLists.txt              顶层工程配置
├── partitions.csv              分区表
├── sdkconfig                   IDF 配置
├── merge.py / file_merge_to_bin.py  固件合并脚本
├── main/                       应用层
│   ├── main.c                  app_main 启动入口
│   ├── global.c / include/     全局状态与公共头
│   ├── state_machine/          事件定义 + 事件循环 + 业务事件处理
│   ├── uart_protocol/          与 MCU 的 UART 协议栈
│   ├── xiot_cloud/             云端业务（物模型、属性上报、OTA 上报）
│   ├── http_auth/              HTTP 签名鉴权与配置/证书拉取
│   ├── ota/                    模组固件 OTA
│   ├── scheduler/              定时器调度与空调定时器业务
│   └── timestamp_calc.c        时间戳换算
└── components/                 组件层
    ├── hal_log/                日志 / 事件循环 / 时间 / OS 抽象
    ├── hal_kv_db/              基于 NVS 的 KV 存储
    ├── dev_info/               设备信息 KV 键定义与读写
    ├── wifi_manager/           WiFi 连接管理器
    ├── nimble_app/             BLE 服务端 + GATT TLS 安全通道
    ├── xcp_client/             XIOT 云连接协议栈（含 cJSON）
    ├── littlefs/               littlefs 文件系统移植
    └── xmodem/                 XMODEM 传输实现
```

## 3. 分层架构

```mermaid
graph TB
    subgraph APP[应用层 main/]
        A1[main.c 启动编排]
        A2[state_machine 事件调度]
        A3[uart_protocol MCU 协议]
        A4[xiot_cloud 云业务]
        A5[http_auth 鉴权]
        A6[ota 固件升级]
        A7[scheduler 定时器]
    end
    subgraph COMP[组件层 components/]
        C1[wifi_manager]
        C2[nimble_app]
        C3[xcp_client]
        C4[dev_info]
        C5[hal_kv_db]
        C6[hal_log evloop]
        C7[littlefs]
        C8[xmodem]
    end
    subgraph IDF[ESP-IDF / FreeRTOS]
        D1[esp_wifi]
        D2[NimBLE]
        D3[mbedTLS]
        D4[NVS / SPI Flash]
        D5[esp_ota_ops / TCP-IP 协议栈]
    end

    A1 --> A2
    A2 --> C1
    A2 --> C2
    A2 --> A4
    A2 --> A5
    A4 --> C3
    A3 --> C8
    A6 --> D5
    A7 --> C5
    C1 --> D1
    C2 --> D2
    C3 --> D3
    C5 --> D4
    C7 --> D4
    C6 --> IDF
```

设计要点:

- 应用层只做业务编排，硬件与协议细节下沉到组件层。
- 组件之间通过头文件暴露的 C API 交互，不直接访问彼此内部状态。
- 跨模块通信统一走事件循环（`esp_event` 自建 loop），避免回调在中断/协议栈线程中执行耗时逻辑。

## 4. 启动流程

入口位于 [`app_main()`](main/main.c)，启动顺序如下：

1. `hal_kv_init()` — 初始化 NVS KV 存储
2. 设置日志等级为 INFO，打印 `FIRM_VERSION`（见 [`version.h`](main/version.h)）
3. `fs_init()` — 挂载 littlefs 分区（标签 `littlefs`，挂载点 `/data`），失败则重启
4. `uart_init()` — 初始化与 MCU 的串口
5. 创建两个事件循环：
   - `q_evloop`（quick，2KB 栈 / 优先级 6）：处理短平快任务
   - `g_evloop`（global，4KB 栈 / 优先级 5）：处理耗时的网络/云端任务
6. `global_init()` — 初始化全局状态与设备标识
7. `event_manager_init()` + `register_app_event_handlers()` — 建立应用事件循环并注册所有事件处理函数
8. `wifi_manager_init()` 并注册 `wifi_event_callback`
9. `uart_handler()` — 启动 UART 收发处理任务
10. `iot_cloud_init()` — 初始化云端业务上下文
11. `nimble_app_set_cb(ble_config_cb, ...)` — 注册 BLE 配网结果回调
12. `set_system_status(SYSTEM_STATUS_UNKNOW)`、`ac_timer_init()` — 初始化系统状态与空调定时器
13. 创建 60s UART keepalive 定时器
14. 抛出 `SYSTEM_EVENT_INFO_CHECK` 事件，进入业务状态机
15. 创建 10s 心跳定时器：打印堆内存信息并触发 `req_notify_all`

```mermaid
graph TB
    S1[app_main] --> S2[KV/FS/UART 初始化]
    S2 --> S3[创建 q_evloop / g_evloop]
    S3 --> S4[事件管理器 + 事件处理注册]
    S4 --> S5[wifi_manager / cloud / BLE 回调注册]
    S5 --> S6[SYSTEM_EVENT_INFO_CHECK]
    S6 --> S7{设备信息是否完整}
    S7 -->|缺 PID| S8[等待 MCU 上报信息, 10s 后重试]
    S7 -->|缺 WiFi/云信息| S9[BLE 配网]
    S7 -->|完整| S10[连接 WiFi]
    S10 --> S11[NTP 同步]
    S11 --> S12[配置/证书拉取]
    S12 --> S13[连接 XIOT 云]
```

## 5. 事件驱动模型

工程以事件驱动为核心，存在三类"循环"：

| 循环 | 创建位置 | 用途 |
| --- | --- | --- |
| 应用事件循环 `app_event_loop` | [`event_handler.c`](main/state_machine/event_handler.c) | 承载 `APP_EVENTS` 事件族，队列 20，栈 4096 |
| 全局事件循环 `g_evloop` | `main.c` | 云连接、HTTP 请求、OTA 等耗时任务及其定时器 |
| 快速事件循环 `q_evloop` | `main.c` | 短任务、通知、状态切换 |

事件定义集中在 [`event_definitions.h`](main/state_machine/event_definitions.h)，`system_event_id_t` 涵盖：

- 信息检查: `SYSTEM_EVENT_INFO_CHECK`
- WiFi: `START_WIFI_CONNECT` / `WIFI_CONNECTING` / `WIFI_CONNECTED` / `WIFI_CONNECT_FAILED` / `STOP_WIFI`
- BLE: `BLE_INIT` / `START_BLE_PROV` / `STOP_BLE_PROV` / `BLE_NETWORK_SUCCESS` / `BLE_NETWORK_TIMEOUT`
- 云与时间: `PREPARE_INIT` / `NTP_SYNC_SUCCESS` / `CONNECT_CLOUD` / `XIOT_CLOUD_CONNECTED` / `XIOT_CLOUD_DISCONNECTED`
- 系统: `REBOOT` / `RESET`

所有事件在 `system_event_handler()` 中集中分派（一个 switch 对应一条状态迁移），由 `register_app_event_handlers()` 统一注册。

系统状态机 `system_status_t`（见 [`global.h`](main/include/global.h)）：

```
WAIT_UART_INFO -> NOT_CONFIG -> CONFIGED_NOT_WIFI -> CONFIGED_WIFIED_AND_INIT
               -> CONFIGED_WIFIED_NOT_CLOUD -> CONFIGED_WIFIED_CLOUDED
```

状态变化会通过 UART 通知 MCU，并在 BLE 配网过程中以 `app_wifi_status_code_t` 状态码回传给 App。

## 6. 应用层模块（main/）

### 6.1 state_machine — 业务调度中枢

- [`event_definitions.h`](main/state_machine/event_definitions.h): 事件基 `APP_EVENTS`、事件 ID、配网状态码
- [`event_handler.c`](main/state_machine/event_handler.c): 基于 `esp_event_loop_create` 的事件管理器，提供 init / register / post / get_loop / deinit
- [`app_event_handlers.c`](main/state_machine/app_event_handlers.c): 全部业务处理逻辑
  - `devinfo_check()`: 依次校验 KV 中的 PID、SSID、CONFIG_REQUEST_URL，返回 `info_status_t`
  - `joyinside_info_check()`: 按校验结果分支（信息齐全则进入 WiFi 连接；缺 WiFi/云信息则进入 BLE 配网；缺 PID 则等待 MCU 上报并 10s 后重试）
  - `wifi_connect_start()`: 关闭省电模式，从 KV 读取 ssid/psk 发起连接
  - `init_ntp()`: TZ=CST-8，配置 9 个 NTP 服务器，平滑同步，成功后抛 `NTP_SYNC_SUCCESS`
  - `xcp_connect_cb()`: 云连接成功后切到 `g_evloop` 执行 accesskey 获取、`device_info_notify`、`device_timer_notify` 等
  - `config_mode_start/stop()`: BLE 配网广播开关，超时 30 分钟（`NET_CONFIG_TIMEOUT`）
  - `system_factory()`: 恢复出厂（上报 reset、断开云端、删除云信息与 WiFi 配置、清空定时器、重启）
  - WiFi 周期扫描（30s 间隔，最多 10 个 AP）

### 6.2 uart_protocol — 与 MCU 的通信协议

帧格式：`magic(2) + version(2) + action(2) + length(2) + payload(n) + checksum(1)`，单帧上限 `PROTOCOL_MAX_SIZE = 512`，帧头尾开销 `PROTOCOL_FRAME_OVERHEAD = 9`。

- [`uart_handler.c`](main/uart_protocol/uart_handler.c): 收发任务、`uart_cmd_t`（action / rsp_action / 超时 / 回调）、AT 与 XMODEM 双模式切换（`uart_enter_xmodem_mode` / `uart_exit_xmodem_mode`）
- [`protocol.c`](main/uart_protocol/protocol.c): 命令字表
  - `0x01xx` 模组状态、`0x02xx` 模组控制
  - `0x03xx` Spec 物模型（属性变更/事件/通知/读写/invoke）
  - `0x04xx` 语音相关（音量、音色、对话状态、TTS、mic）
  - `0x08xx` OTA、`0x0Fxx` 产测；响应命令字为 `0x8xxx`
- [`spec_protocol.c`](main/uart_protocol/spec_protocol.c): Spec 结构体与 `xiot_protocol` 结构体互转，承接 prop_change / event_notify / prop_notify / prop_read / prop_write / invoke_action
- [`xmodem_ota.c`](main/uart_protocol/xmodem_ota.c): MCU 固件的 XMODEM 分发升级
- [`Factory/uart_factory.c`](main/uart_protocol/Factory/uart_factory.c): 产测指令（含定向扫描测试）
- [`joyinside_format.h`](main/uart_protocol/joyinside_format.h): 数据类型枚举 `format_t`、协议错误码 `UART_PROTOCOL_ERR_*` 与 Spec 结果码

### 6.3 xiot_cloud — 云端业务层

- [`cloud.c`](main/xiot_cloud/cloud.c): `iot_cloud_init/deinit`、`cloud_start(connect_cb)`、`cloud_disconnect`、`cloud_info_delete`、`iot_cloud_is_connected`、`device_info_notify`、`device_timer_notify`、`req_notify_all`、`cloud_ota_state_report`
- [`object_model.h`](main/xiot_cloud/object_model.h): 物模型定义
  - SRV 1 设备信息、SRV 3 WiFi 连接性、SRV 5 OTA（MD5/SHA256/URL/进度/固件类型 `Firmware` 与 `MCU-Firmware`）
  - SRV 6 定时器（PIID 10~33 共 24 条定时器 + countdown 100）
  - SRV 130 MCU 信息
- [`property_notify.c`](main/xiot_cloud/property_notify.c): 属性读写分发与上报（`device_info_notify`、`device_timer_notify`、`timer_prop_notify_set`）
- [`property.c`](main/xiot_cloud/property.c): 未完成的新模块（尚未登记进 `main/CMakeLists.txt`，未参与编译）
- [`resource_download.c`](main/xiot_cloud/resource_download.c): 资源下载到 `/data` 并做 MD5 校验，独立线程执行

### 6.4 http_auth — 鉴权与配置拉取

- [`color_request.c`](main/http_auth/color_request.c): HMAC-SHA256 / HMAC-MD5 签名、`bytes_to_hex`、`color_default_request` 统一请求封装；配置键包括 `xiot.cert.obtain.url`、`xiot.accesspoint.cert.url` 等
- [`config_login.c`](main/http_auth/config_login.c): `config_login_prepare_evloop()`，在 `PREPARE_INIT` 阶段拉取公有配置、申请设备证书

### 6.5 ota — 模组固件升级

[`ota.c`](main/ota/ota.c) 提供 `ota_start(url, cb, md5, usr_data)`，状态与结果通过 `OTA_STATE_*` / `OTA_STATE_RESULT_*` 回调，进度同步上报云端（SRV 5）。

### 6.6 scheduler — 定时任务

- [`timer_scheduler.c`](main/scheduler/timer_scheduler.c): 通用调度器，任务链表管理（`utlist.h`）；`timer_type_t` 定义了周期 / 延时 / 每周 / 每月 / 一次性五种类型，当前仅实现一次性（ONESHOT，`calculate_next_execution()` 只处理该类型），对外提供 `create_oneshot_task_delay/timestamp` 与 `delete_oneshot_task`，运行在 `g_evloop` 秒级轮询上
- [`air_conditioner_timer.c`](main/scheduler/air_conditioner_timer.c): 定时器业务，`timer_prop_t` 含 timestamp / countdown / timer_id / piid / on_off / valid / is_countdown，最多 `TIMER_PROP_MAX_NUM = 25` 条，通过 KV 键 `timer_blob` 持久化

## 7. 组件层（components/）

### 7.1 hal_log — 基础设施

- [`hal_log.h`](components/hal_log/hal_log.h): 五级日志宏，带颜色、时间戳与 hex dump
- [`evloop.c`](components/hal_log/evloop.c): 事件循环封装，`evloop_run()` 把任务投递到指定循环执行，`evloop_timer_create/cancel()` 提供循环内定时器，`evloop_thread_create2()` 创建工作线程
- [`hal_time.c`](components/hal_log/hal_time.c): 时间获取与格式化
- [`hal_err.h`](components/hal_log/hal_err.h): 统一错误码 `HAL_OK` / `HAL_ERR_*`
- [`os_hal.h`](components/hal_log/os_hal.h) + `os_hal_freertos.c`: OS 抽象层，便于移植

### 7.2 hal_kv_db — KV 存储

基于 NVS 封装 `hal_kv_init/set/get/del`，并支持自定义分区与命名空间，是设备信息、WiFi 凭据、证书、定时器数据的统一落盘入口。

### 7.3 dev_info — 设备信息定义

[`dev_info.h`](components/dev_info/dev_info.h) 集中定义所有 KV 键：bind、ssid、passwd、did、cert、private_key、appid、vendorid、accesskeyID、accesskeysecert、pid、model_id、feature_ver、access_url、config_req_url、device_token、timer_blob、fw_ota；并提供 `set_info_by_key` / `get_info_by_key` 与 `aciga_str_to_hex` 等工具，内置默认公有配置地址 `PUBLIC_CONFIG_REQUEST_DEFAULT_URL`。

### 7.4 wifi_manager — WiFi 连接管理

[`wifi_manager.h`](components/wifi_manager/wifi_manager.h) 提供完整封装：

- 状态 `wifi_mgr_state_t`: IDLE / CONNECTING / CONNECTED / DISCONNECTED / FAILED / PASSWORD_ERROR / SSID_NOT_EXIST
- 事件 `wifi_mgr_event_t`: 含 GOT_IP、SCAN_DONE 等
- 配置 `wifi_mgr_config_t`: 自动重连 + 指数退避（上限 30s），凭据仅存 RAM（`WIFI_STORAGE_RAM`），由 KV 统一持久化
- 核心 API: init / deinit / connect / connect_with_config / disconnect / stop_wifi / get_state / is_connected / is_connecting / get_rssi / get_ip / get_netmask / get_mac
- 扫描 API: `wifi_manager_start_scan`（周期扫描）、`wifi_manager_scan_target`（阻塞式定向扫描，用于产测）、stop_scan、get_scan_result

### 7.5 nimble_app — BLE 配网与安全通道

- [`nimble_app.c`](components/nimble_app/nimble_app.c): 对外仅暴露 `nimble_app_set_cb` / `nimble_app_start` / `nimble_app_stop` / `nimble_adv_start` / `nimble_adv_stop`；设备名由 BT MAC 生成（`JD.IoT.<mac>`），广播携带 pid / model_id
- [`nimble_client.c`](components/nimble_app/nimble_client.c): BLE 客户端实现（蓝牙广播扫描，GATT 服务与读写特征、分包重组、App 指令解析在 `nimble_app.c` / `ble_gatt_tls.c` 中）
  - 开放扫描接口：`nimble_client_register_scan_handler()` 注册广播处理函数（最多 `NIMBLE_CLIENT_MAX_SCAN_HANDLERS` 个，含默认的绑定/回连处理），每条扫描结果（地址/广播数据/RSSI）依次分发，处理函数返回 `NIMBLE_SCAN_CONNECT`/`NIMBLE_SCAN_CONNECT_BIND` 时自动发起连接；`nimble_client_scan_keep_alive(true)` 开启持续扫描（连接、断开、超时后自动恢复扫描）
- [`ble_gatt_tls.c`](components/nimble_app/ble_gatt_tls.c) 与 `gatt_tls/`: 双层安全通道
  - `lower_tls.c`: 底层握手与会话密钥协商
  - `upper_tls.c`: 上层业务报文加解密
  - `hkdf_sha256.c`: 密钥派生
  - `aciga_gatt_tls.c`: 协议主体实现
- 配网结果通过 `nimble_app_cb_t` 回调返回 server_url / token / ssid / psk / timestamp，由 `ble_config_cb()` 落盘并抛出 `SYSTEM_EVENT_BLE_NETWORK_SUCCESS`

### 7.6 xcp_client — XIOT 云协议栈

git 子模块（`dev_tls` 分支，内部还嵌套 cJSON / mbedtls / ed25519 / curve25519 / socket 等子模块）。

- [`xcp_transport.c`](components/xcp_client/src/xcp_transport.c): 传输层，`dev_info_t` 描述设备证书/密钥，提供 connect / disconnect / read / write；支持 KeyPair、TLS-PSK、TLS-CRT 三种模式（当前使用 `XCP_TLS_CRT_MODE`，内置 JD XIOT ROOT CA，底层为 WSS 连接）
- [`xcp_client.c`](components/xcp_client/src/xcp_client.c): 客户端会话，`xcp_client_new/start/stop/send/send_raw`，`xcp_client_register_notify` 注册消息与连接状态回调，`xcp_client_generate_accesskey` 生成访问密钥
- [`xiot_protocol.c`](components/xcp_client/src/xiot_protocol.c): 报文编解码核心
  - 数据模型: `xiot_prop_info_t` / `xiot_prop_val_t` / `xiot_props_t` / `xiot_action_t` / `xiot_dev_summary_t`
  - 上行报文构造: property_change / property_notify / event_occurred / summary_change / child_add/remove / 各类 result_iq / ping / byebye / get_timestamp
  - 下行解析: `xiot_cloud_msg_parse()` 输出 `xiot_cloud_msg_t`，按 `XIOT_MSG_TYPE_*` 区分读写属性、调用动作、绑定解绑、RPC、透传等
- [`xcp_verify_default.c`](components/xcp_client/src/xcp_verify_default.c): 证书与签名校验默认实现
- [`netconfig.c`](components/xcp_client/src/netconfig.c): 配网辅助通道实现（`net_config_start/stop` 配合 `netconfig_cb_t` 回传 url/ssid/psk；应用层当前未调用，配网主路径为 nimble_app BLE 通道）
- `thirdparty/cJSON`: JSON 解析库

### 7.7 littlefs

littlefs 源码 + ESP32 移植层（[`esp_littlefs.c`](components/littlefs/port_esp32/esp_littlefs.c)、`littlefs_api.c`），挂载为 `/data`，用于存放下载的资源文件。

### 7.8 xmodem

[`xmodem.c`](components/xmodem/xmodem.c) 与 [`xmodem_transmitter.c`](components/xmodem/xmodem_transmitter.c) 实现 XMODEM 发送端，供 MCU 固件升级使用。

## 8. 关键数据流

### 8.1 BLE 配网

```mermaid
graph TB
    B1[信息不全触发 BLE_INIT] --> B2[nimble_app_start 广播 JD.IoT.mac]
    B2 --> B3[App 连接并建立 GATT TLS 通道]
    B3 --> B4[App 下发 url/token/ssid/psk/timestamp]
    B4 --> B5[ble_config_cb 写入 KV]
    B5 --> B6[BLE_NETWORK_SUCCESS]
    B6 --> B7[START_WIFI_CONNECT]
    B7 --> B8[配网状态码经 BLE 回传 App]
```

配网窗口 30 分钟超时后自动停止广播（`BLE_NETWORK_TIMEOUT`）。

### 8.2 云端属性下发到 MCU

```mermaid
graph TB
    P1[xcp_client 收到 JSON 报文] --> P2[xiot_cloud_msg_parse]
    P2 --> P3[property.c 按 siid/piid 分发]
    P3 --> P4[spec_protocol 转换为 Spec 结构]
    P4 --> P5[uart_protocol 0x03xx 下发 MCU]
    P5 --> P6[MCU 响应 0x83xx]
    P6 --> P7[构造 result_iq 回复云端]
```

MCU 主动上报属性/事件时方向相反：UART 上行 → `spec_protocol` 转换 → `property_notify` → `xiot_property_change_message_create` → 云端。

### 8.3 OTA

- 模组 OTA: 云端下发 SRV 5 属性（URL、MD5/SHA256、固件类型 `Firmware`）→ `ota_start()` 独立线程用 `hal_http_download` 下载（支持断点续传重试）写入 `esp_ota_begin/end` 目标分区 → 进度与结果通过 `cloud_ota_state_report` 上报 → MD5 校验通过后切换启动分区并重启
- MCU OTA: 固件类型为 `MCU-Firmware` 时，先下载到 `/data` 并校验 MD5，再通过 `uart_enter_xmodem_mode()` 切换串口模式，用 XMODEM 分包发送给 MCU，完成后退出 XMODEM 模式

### 8.4 定时器

云端写入 SRV 6 的 PIID 10~33 定时器属性（或 PIID 100 倒计时）→ `air_conditioner_timer` 解析为 `timer_prop_t` 并落盘 `timer_blob` → `timer_scheduler` 注册到 `g_evloop` 定时器 → 到点后通过 UART 下发开关机指令，并回传属性变更。NTP 同步成功是定时器生效的前提。

## 9. 存储与分区

[`partitions.csv`](partitions.csv):

| 分区 | 类型 | 大小 | 用途 |
| --- | --- | --- | --- |
| nvs | data/nvs | 80K | KV 存储（设备信息、WiFi 凭据、证书、定时器） |
| otadata | data/ota | 8K | OTA 状态 |
| phy_init | data/phy | 4K | RF 校准数据 |
| ota_0 | app/ota_0 | 1728K | 固件分区 A |
| ota_1 | app/ota_1 | 1728K | 固件分区 B |
| littlefs | data/nvs | 512K | 文件系统 `/data` |

## 10. 构建与烧录

```bash
idf.py set-target esp32c3
idf.py build
idf.py -p COMx flash monitor
```

- 顶层 [`CMakeLists.txt`](CMakeLists.txt) 在非 RELEASE 构建时使用 `-g -O0`，并定义宏 `USE_ESP32`、关闭 `-Wformat` 告警
- [`main/CMakeLists.txt`](main/CMakeLists.txt) 显式列出各子目录源文件与 include 路径
- `merge.py` / `file_merge_to_bin.py` 用于将 bootloader、分区表、应用及文件系统镜像合并为单个烧录文件

## 11. 扩展指引

- 新增云端属性/事件: 在 [`object_model.h`](main/xiot_cloud/object_model.h) 增加 SIID/PIID 定义 → 在 `property.c` 增加读写分支 → 在 `spec_protocol.c` 增加与 UART Spec 的映射
- 新增 UART 命令: 在 [`protocol.h`](main/uart_protocol/protocol.h) 增加命令字（请求 `0x0xxx`，响应 `0x8xxx`）→ 在 `protocol.c` 注册处理函数
- 新增业务状态迁移: 在 [`event_definitions.h`](main/state_machine/event_definitions.h) 增加事件 ID→ 在 `system_event_handler()` 增加分支 → 在 `register_app_event_handlers()` 注册
- 新增组件: 在 `components/` 下建目录并编写 `CMakeLists.txt`，通过 `REQUIRES` 声明依赖，头文件只暴露必要 API
