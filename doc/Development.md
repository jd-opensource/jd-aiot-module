# 二次开发指南

本文档面向需要在本工程上做二次开发的工程师，按常见开发任务给出代码位置、修改步骤与示例。阅读前建议先浏览 [ARCHITECTURE.md](ARCHITECTURE.md) 了解整体架构与 [User.md](User.md) 了解构建烧录流程。

工程遵循 `rules/` 目录下的开发规范（编码风格、提交格式），修改代码前请先了解 `c-coding-style.mdc` 与 `git-commit-message.mdc`。

## 1. 核心机制回顾

二次开发前需要理解三个贯穿全工程的机制：

### 1.1 事件驱动

业务逻辑不直接互相调用，统一通过事件解耦：

- 事件 ID 定义在 `main/state_machine/event_definitions.h` 的 `system_event_id_t`
- 所有事件的分派集中在 `main/state_machine/app_event_handlers.c` 的 `system_event_handler()`（一个 case 一条状态迁移）
- 发事件用 `event_manager_post_event(事件ID, 数据, 长度, 等待时间)`
- 事件在专用 `app_event_loop`（队列 20、栈 4096）中串行执行，处理函数里不要做长阻塞操作

耗时的网络/云端任务不要直接在事件处理函数里做，用 `evloop_run(get_global_evloop(), 函数, NULL, 参数)` 投递到全局事件循环（g_evloop，4KB 栈）执行。

### 1.2 KV 存储

所有需要持久化的数据（设备信息、WiFi 凭据、证书、定时器）都走 NVS KV：

- 键名统一定义在 `components/dev_info/dev_info.h`（`KV_DEV_PID`、`KV_SSID`、`KV_DEV_CERT` 等）
- 读写接口 `set_info_by_key(key, buf, len)` / `get_info_by_key(key, buf, len)`（`dev_info` 组件提供）
- 底层实现是 `components/hal_kv_db/`（命名空间固定为 `nvs`，blob 存储）
- 二进制数据直接按字节存取（如 `timer_props` 整块读写）

### 1.3 属性读写路由

云端下发的读写请求按 SIID（服务 ID）路由：

- 模组自己处理的 SIID：1 设备信息、3 WiFi 连接性、6 定时器；SRV 5 OTA 的升级通过动作（invoke action）触发，不走普通属性读写
- 其余 SIID 转发给 MCU（通过 UART 0x0304 读 / 0x0305 写 / 0x0306 动作）

路由逻辑在 `main/uart_protocol/spec_protocol.c` 的 `protocol_prop_read()` / `protocol_prop_write()` 中（switch (info->siid) 结构）。

## 2. 常见开发任务

### 2.1 新增云端物模型属性

以新增一个由模组自身处理的属性为例（如新的设备信息项）：

1. 在 `main/xiot_cloud/object_model.h` 定义 SIID/PIID：

```c
#define XIOT_SRV_DEV_INFO               (1)
#define XIOT_PROP_XXX                   (5)      /* 新增 PIID */
```

2. 在 `main/uart_protocol/spec_protocol.c` 的 `protocol_prop_read()` 中对应 SIID 分支下增加 case：

```c
case XIOT_PROP_XXX:
    (p_result->infos + p_result->index)->did = global_did_get();
    (p_result->infos + p_result->index)->siid = info->siid;
    (p_result->infos + p_result->index)->piid = info->piid;
    (p_result->prop_result + p_result->index)->status = 0;
    (p_result->prop_result + p_result->index)->description = "OK";
    (p_result->prop_result + p_result->index)->val.type = XIOT_PROPERTY_TYPE_STRING;
    (p_result->prop_result + p_result->index)->val.s = strdup(取值函数());
    p_result->index++;
    break;
```

3. 若属性需支持云端写入，在 `protocol_prop_write()` 的对应分支处理，并调用 `device_timer_write` 风格的结果组装后通过 `xiot_property_write_result_iq_create()` 回包（参照同文件 SRV 6 分支）。
4. 若属性要主动上报，参照 `main/xiot_cloud/property_notify.c` 的 `device_info_notify()` 用 `xiot_property_notify_message_create()` 构造报文后 `xcp_client_send()`。
5. 若属性属于 MCU 管理的业务，则不写模组分支——默认分支会自动打包为 UART 属性读写转发给 MCU。

注意：SIID/PIID 必须与云平台物模型定义一致，改前先和云端配置核对。

### 2.2 新增业务事件与状态迁移

以"新增一个低电量事件"为例：

1. `main/state_machine/event_definitions.h` 的 `system_event_id_t` 中加事件 ID（放在 `SYSTEM_EVENT_MAX` 之前）：

```c
SYSTEM_EVENT_BATTERY_LOW,
```

2. `main/state_machine/app_event_handlers.c` 的 `system_event_handler()` 增加分支：

```c
case SYSTEM_EVENT_BATTERY_LOW:
    set_system_status(SYSTEM_STATUS_XXX);
    /* 业务处理 */
    break;
```

3. 在同文件 `register_app_event_handlers()` 中注册：

```c
event_manager_register_handler(APP_EVENTS, SYSTEM_EVENT_BATTERY_LOW, system_event_handler, NULL);
```

4. 在业务发生处发事件：

```c
event_manager_post_event(SYSTEM_EVENT_BATTERY_LOW, NULL, 0, portMAX_DELAY);
```

`set_system_status()` 状态变化时会自动通过 UART 0x0107 通知 MCU，因此状态枚举（`main/include/global.h` 的 `system_status_t`）新增值时要评估 MCU 侧的兼容性——建议在枚举尾部追加，不要插入中间。配网过程中回传 App 的进度码是另一套枚举 `app_wifi_status_code_t`（同在 `event_definitions.h`），如需扩展配网状态码在那里加。

### 2.3 新增 UART 命令

串口协议的帧格式与既有命令字文档见对接文档（不在本工程文档范围内）。代码层面新增一条命令的步骤：

1. `main/uart_protocol/protocol.h` 定义命令字（请求 `0x0xxx`，响应 `0x8xxx`，高位段标识命令族，见文件内注释分组，如 `0x01xx` 模组状态、`0x03xx` 物模型、`0x08xx` OTA、`0x0Fxx` 产测）：

```c
#define PROTOCOL_CMD_XXX_REQ             (0x01A0)
#define PROTOCOL_CMD_XXX_RSP             (0x81A0)
```

2. `main/uart_protocol/protocol.c` 编写处理函数（收到 MCU 帧时回调）：

```c
void protocol_xxx(uint8_t *data, uint16_t len, void *user_data)
{
    /* 解析 data（payload），组响应 */
    uart_protocol_raw_send(PROTOCOL_CMD_XXX_RSP, payload, payload_len);
}
```

3. 在同文件 `protocol_msg_process_table[]` 表末尾注册：

```c
{PROTOCOL_CMD_XXX_REQ, PROTOCOL_CMD_XXX_RSP, NULL, protocol_xxx},
```

表项含义：`action_id_req` 收到该命令时查表调 `protocol_res`；`protocol_req` 列用于模组主动发起场景（通过 `protocol_request()` 调用）。

4. 需要等 MCU 应答的发送用 `uart_protocol_send()`（带超时与回调），不等应答用 `uart_protocol_raw_send()`。

### 2.4 新增 KV 存储键

1. `components/dev_info/dev_info.h` 定义键名：

```c
#define KV_XXX                 "xxx_key"
```

2. 直接调用（接口签名 `int get_info_by_key(char *key, char *buf, int len)`，返回 `HAL_OK`/错误码）：

```c
char buf[64];
set_info_by_key(KV_XXX, data, data_len);
int ret = get_info_by_key(KV_XXX, buf, sizeof(buf));
if (ret != HAL_OK) {
    /* 键不存在或读取失败 */
}
```

### 2.5 使用事件循环定时器

周期/单次延时任务用 `components/hal_log/evloop.h` 提供的 evloop 定时器：

```c
/* 周期定时（interval 毫秒，repeat 非 0 表示周期，0 表示单次），返回 timer_id */
uint64_t timer_id = evloop_timer_create(get_global_evloop(), 10000, 1, my_cb, NULL, usr_data);

/* 取消 */
evloop_timer_cancel(get_global_evloop(), timer_id);
```

回调运行在指定 evloop 的线程上下文（g_evloop 4KB 栈 / q_evloop 2KB 栈），重逻辑放 g_evloop。

### 2.6 新增组件

1. 在 `components/` 下建目录，编写 `CMakeLists.txt`：

```cmake
idf_component_register(SRCS "xxx.c"
                    INCLUDE_DIRS "."
                    REQUIRES hal_log)      # 按需声明依赖
```

2. 组件会自动被顶层工程发现（IDF 默认扫描 `components/`），无需改根 CMakeLists。
3. 头文件只暴露必要 API；组件间不要互相 include 内部头。
4. 若组件需要作为独立 git 子模块引入（如 xcp_client），在 `.gitmodules` 登记，使用者需 `git submodule update --init --recursive`。

## 3. OTA 开发说明

### 3.1 模组 OTA

- 触发路径：云端下发 SRV 5 OTA 动作 → `main/xiot_cloud/cloud.c` `_action_out()` 校验 did/参数 → `ota_start(url, cloud_ota_state_report, md5, NULL)`
- 实现：`main/ota/ota.c`，独立线程 `esp_ota_begin/end` 顺序写 + 断点续传重试（最多 4 次）+ MD5 校验 + 切换启动分区 + 重启
- 进度与结果通过 `cloud_ota_state_report()` 以 SRV 5 事件上报云端
- 产物即 `merge.py` 输出的 `*_ota.bin`

### 3.2 MCU OTA

- 云端固件类型为 `MCU-Firmware` 时走该路径：先下载固件到 littlefs `/data/<版本>.bin` 并做 MD5/CRC32 校验（`main/xiot_cloud/resource_download.c`），参数存 `KV_MCU_OTA_PARAMS`
- 随后 `uart_protocol_send(0x0801)` 通知 MCU 开始升级 → MCU 通过 0x0802 拉取固件信息 → `uart_enter_xmodem_mode()` 切换串口为 XMODEM 模式分包发送（1K 块）→ 完成后退出
- MCU 固件上限约 1MB（`XMODEM_MCU_FIRMWARE_MAX_SIZE`），超过会在云端动作应答中直接拒绝
- XMODEM 传输期间串口不能收发普通协议帧，`xmodem_ota_is_running()` 可查询当前状态

## 4. 定时器开发说明

- 云端 SRV 6 PIID 10~33 为 24 条普通定时器、PIID 100 为倒计时，组合属性结构为 `{timestamp, switch, valid[, countdown]}`
- 写入路径：`cloud.c` `device_timer_write()` → `air_conditioner_set_timer()`（`main/scheduler/air_conditioner_timer.c`）落盘 `KV_TIMER_CONFIG` 并注册一次性触发任务
- 到点执行：`timer_scheduler`（`g_evloop` 上 500ms 轮询）回调 → UART 0x0109 下发开关机 → 属性变更上报云端
- `timer_scheduler.h` 中 `timer_type_t` 定义了 PERIODIC/DELAY/WEEKLY/MONTHLY/ONESHOT，但当前仅实现 ONESHOT（`calculate_next_execution()` 只处理该类型），如需周期定时需自行补全该函数
- NTP 对时成功是定时器基准可信的前提，测试定时功能前先确认日志出现 `NTP time sync success`

## 5. 调试技巧

- 提高 UART 协议日志：`main.c` 中 `hal_log_set_level(HAL_LOG_LEVEL_DEBUG)`，可看到每帧 TX/RX 的 action 与 payload
- 看事件流转：`system_event_handler()` 入口打印 `event id: %d`，对照 `event_definitions.h` 枚举值即可定位卡在哪一步
- 内存观察：连接云后每 10 秒打印 `free heap size`，关注 `minimum size` 是否持续下降（内存泄漏）
- 堆栈不足时优先把任务投到 g_evloop（4KB）而不是 q_evloop（2KB）
- 复位排查：`esp_restart()` 前一般有错误日志；上电卡在 `mount littlefs fail` 多为分区表变更后旧数据不兼容，全新擦除烧录可解决

## 6. 常见问题

**Q: 修改了 `main/` 下的源文件列表（新增 .c 文件）后链接报 undefined reference？**
A: `main/CMakeLists.txt` 的 `SRCS` 是显式列表，新增源文件必须同步登记。（当前 `main/xiot_cloud/property.c` 尚未登记，该文件是未完成的新模块，参与编译前需先补登记或移除。）

**Q: 克隆后编译报找不到 `xcp_client.h`？**
A: 子模块未拉取。执行 `git submodule update --init --recursive`。

**Q: BLE 配网广播不起来？**
A: 依次检查：KV 中是否已有 PID（无 PID 时模组在等 MCU 通过 0x0201 写入，不会广播）；`nimble_app_start()` 日志是否有 `Get device pid` 报错。

**Q: 云连不上？**
A: 看 `config_login` 阶段是否拿到证书（KV `did`/`cert`/`private_key`）；再确认 `access_url`；`xcp websocket connect fail!` 多为证书或服务器地址问题。服务器地址来自 BLE 配网下发或公有配置接口，重置方法见 `system_factory()`。

**Q: WiFi 连接失败如何区分密码错和信号弱？**
A: `wifi_manager` 状态区分 `PASSWORD_ERROR` / `SSID_NOT_EXIST` / 普通断连，日志会打印对应事件；RSSI 可通过 `wifi_manager_get_rssi()` 查询。

**Q: 定时器不触发？**
A: 先确认 NTP 已同步（无网定时不可信）；再确认写入的是有效槽位（PIID 10~33 / 100）；`timer_props` 断电保持，测试前可用恢复出厂清除。
