# Joyinside Demo 重构代码评审报告 (v2)

> 评审日期: 2026-07-27  
> 评审范围: 基于 temp_code 完全重构的 joyinside_demo 项目  
> 评审入口: `app_main.c` → `app_service_register()` 8 个服务注册  
> 评审目标: 重构质量、架构一致性、目录结构合理性、**设计缺陷深度识别**

---

## 一、项目总览

### 1.1 平台与框架

- **目标芯片**: ESP32-S3 (双核 SMP, FreeRTOS)
- **开发框架**: ESP-IDF
- **项目性质**: 嵌入式 IoT 语音交互设备 — AI 对话 + IoT 物联双云并行
- **外部协处理器**: US673 语音芯片 (CIAS 协议, UART2 1Mbps)

### 1.2 启动流程

```
app_main()
  ├── board_power_on()           // GPIO8 DCDC 使能
  ├── app_runtime_init()         // KV + 事件总线 + 定时器 + 内存审计
  ├── flash_mount_init()         // voice + mcu SPIFFS 分区挂载
  ├── app_service_register() ×8  // 按序注册 8 个服务
  └── app_runtime_run()          // init_all → start_all → event_run (不返回)
```

### 1.3 服务注册清单

| # | 服务 | 职责 |
|---|------|------|
| 1 | `app_system` | 系统状态机 + 启动编排链 + 恢复出厂 |
| 2 | `svc_dev_info` | NVS KV 类型化访问器 + 设备配置检查 |
| 3 | `svc_wifi` | Wi-Fi 连接管理 + SNTP 同步 |
| 4 | `svc_ble` | BLE 配网 (NimBLE + GATT-TLS) |
| 5 | `svc_at_uart` | AT 协议枢纽 + DI 回调路由 |
| 6 | `svc_audio` | US673 驱动桥接 + factory_ops + LOTA |
| 7 | `svc_ai_cloud` | AI 对话云 (WebSocket 全链路) |
| 8 | `svc_iot_cloud` | IoT 物联云 (XCP 全链路) |

---

## 二、架构评审

### 2.1 架构模式: 微内核 + 事件总线

重构采用了**服务注册 + 事件总线 + 统一生命周期**的微内核架构，核心设计:

- **服务注册表** (`app_service_t`): 静态数组，最大 16 条目，统一 `init/start/stop/deinit` 四阶段生命周期
- **事件总线** (`app_event`): FreeRTOS 队列 (深度 16) + 发布/订阅 (最大 32 订阅)，单任务分发
- **DI seam**: 通过回调注册实现跨域依赖注入 (如 `svc_at_uart` 的 4 组回调注册)
- **内存分层**: `app_mem` 按 internal/PSRAM/DMA 三层分配 + resident 池审计
- **任务工厂**: `app_task_spec_t` 统一任务创建规范 + `app_task_prio.h` 集中调度参数

**评价**: 架构模式清晰、一致性强。相比 temp_code 的 flat 调用链 + 全局函数跳转，重构后的模块边界和服务契约明确，事件驱动解耦彻底。DI seam 设计让跨域调用可追溯、可测试。

### 2.2 架构亮点

1. **注释质量极高**: 每个头文件都有完整的设计说明、线程安全分析、与 temp_code 对照注释、lesson 引用。这是本次重构最突出的质量特征。
2. **并发设计精巧**: volatile 无锁标志 + 单任务归属 + 所有权代数 (lesson#1/#19 等) + 互斥锁保护热路径
3. **分层清晰**: 核心框架 → 服务层 → 驱动层 → 工具层，依赖方向单一
4. **契约冻结**: 模块间接口通过头文件契约冻结 (frozen contract)，内部实现可独立演化
5. **temp_code 对照**: 每个模块注释均标注与 temp_code 参考文件的映射关系，可追溯性强

### 2.3 架构缺陷 (设计级)

以下缺陷不是代码级瑕疵，而是架构决策层面的问题，影响范围远大于单文件 bug。

---

**D1. 事件总线无法携带 payload — 最核心的设计缺陷**

`app_event_post()` 签名仅接受事件 ID：

```c
esp_err_t app_event_post(app_event_id_t id);  // 无 data/len 参数
```

handler 回调也无法接收事件携带的数据：

```c
typedef void (*app_event_handler_t)(int event_id, void *ctx);  // ctx 是订阅时静态注册的，不是事件数据
```

**影响**：

- 所有需要传递上下文的事件，handler 必须通过全局函数间接获取状态。例如：
  - `APP_EVT_SYS_STATE_CHANGED` → handler 调用 `app_system_get_state()` 获取新状态
  - `APP_EVT_VOLUME_CHANGED` → handler 读取 KV 获取音量值
  - `APP_EVT_CLOUD_ERROR` → handler 查询错误码
- 这破坏了事件总线"自包含消息"的设计原则，handler 与发布者之间通过**全局函数耦合**，而非通过**事件数据解耦**
- 未来新增事件若需要携带数据（如 IoT 属性变更需传递 siid/piid），要么加全局函数（增加耦合），要么改造 API

**改进方向**：

```c
// 建议: 事件结构体封装
typedef struct {
    app_event_id_t id;
    void *data;      // 可选 payload
    size_t len;      // payload 长度
} app_event_t;

esp_err_t app_event_post(const app_event_t *evt);
typedef void (*app_event_handler_t)(const app_event_t *evt, void *ctx);
```

---

**D2. 双日志系统并存 — joyinside_log 与 ESP_LOG 混用**

项目存在两套独立的日志系统并行运行：

| 维度 | joyinside_log | ESP_LOG |
|------|---------------|---------|
| 使用量 | 269 处 | 493 处 |
| 级别定义 | 0=V, 1=D, 2=I, 3=W, 4=E | 1=E, 2=W, 3=I, 4=D, 5=V |
| 输出函数 | `printf`（可重定向） | `esp_log_write`（UART/USB/vsprintf） |
| 颜色码 | 自定义 ANSI | ESP-IDF 标准 ANSI |
| 时间戳 | 自定义格式 | ESP-IDF 标准格式 |
| 配置方式 | `joyinside_log_set_level()` 运行时 | menuconfig 编译期 |
| 栈缓冲区 | 512 字节 | 无（直接格式化输出） |

**影响**：

- 运行时终端输出两种不同格式的日志混杂，时间戳格式不一致、颜色码不一致，调试时难以快速定位
- 级别数字映射不同（joyinside: INFO=2, ESP: INFO=3），无法用同一套过滤规则统一控制
- 269 处 joyinside_log 调用分布在 joyinside_util / wifi_manager / joyinside_ota 等旧层，493 处 ESP_LOG 分布在新重构层，两套系统使用的模块边界清晰——但这恰好说明**旧层未统一到新架构**

**改进方向**：joyinside_log 底层桥接到 ESP_LOG（`joyinside_log_set_func(esp_log_write)` 或类似），保留 joyinside_log 宏接口不变，但输出统一到 ESP-IDF 日志管道。这样既不破坏旧层 API，又统一了运行时输出。

---

**D3. 双事件系统并存 — app_event 与 joyinside_event 重叠**

`app_event`（新）与 `joyinside_event`（旧）功能高度重叠但独立运行：

| 维度 | app_event (新) | joyinside_event (旧) |
|------|----------------|----------------------|
| 存储模型 | 固定数组 (32 容量) | 链表 (无上限) |
| 订阅模型 | 一事件多订阅者 | 一事件一订阅者 |
| payload | 无 | 无（同样仅传 int） |
| 内存分配 | 未分配（静态数组） | `malloc`（非 app_mem） |
| 错误码 | `esp_err_t` | `joyinside_err_t` |
| 队列深度 | 16 硬编码 | 16 硬编码 |
| 拼写 | 正确 | `JOYINSIDE_EVENT_UNKONW` |

joyinside_event 仅被 joyinside_util 内部使用（timer 等旧模块），但作为公开头文件仍然存在，意味着任何新模块都可能错误地使用旧事件系统。

**影响**：这是重构不完整的直接证据。两套事件系统并行意味着事件无法跨系统传递，使用旧系统的模块无法与 app_event 解耦的服务交互。

**改进方向**：将 joyinside_event 内部使用迁移到 app_event，删除 joyinside_event 公开头文件。

---

**D4. 双错误码体系 — esp_err_t 与 joyinside_err_t 并存**

新重构层统一使用 `esp_err_t`（ESP-IDF 标准），但旧层（joyinside_util / wifi_manager 等）仍使用 `joyinside_err_t`：

| 维度 | esp_err_t | joyinside_err_t |
|------|-----------|-----------------|
| 类型 | `int32_t`（高位编码） | `enum`（正负值混合） |
| 基址 | 0x0 / ESP_ERR_* | 0x100+ / 0x3000+ |
| 范围覆盖 | ~80 标准码 + 自定义 | 20+ 自定义码 |
| 可互操作 | 不兼容 | 不兼容 |

wifi_manager 返回 `joyinside_err_t`，但 svc_wifi 调用者期望 `esp_err_t`——两个错误码空间无法直接比较或传递，必须手动映射。

**改进方向**：wifi_manager 等旧层接口改为返回 `esp_err_t`，joyinside_err_t 仅作为内部过渡保留。

---

**D5. 服务初始化失败继续执行 — 无中止策略**

```c
esp_err_t app_service_init_all(void) {
    for (size_t i = 0; i < s_count; i++) {
        esp_err_t err = s_services[i].init(s_services[i].ctx);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Init '%s' failed: %s", ...);
            result = ESP_FAIL;  // 仅记录，不中止
        }
    }
    return result;
}
```

服务按序注册：app_system → dev_info → wifi → ble → at_uart → audio → ai_cloud → iot_cloud。如果 wifi init 失败但仍继续，后续 ai_cloud / iot_cloud 依赖 Wi-Fi 连接，其 start() 必然失败或空转。

**影响**：级联失败风险——一个底层服务 init 失败会导致依赖它的所有上层服务空转，浪费资源和时间。

**改进方向**：至少对关键依赖链服务（wifi / at_uart）增加中止策略——失败时标记后续依赖服务 skip，或返回错误让 app_runtime 决策。

---

**D6. malloc 绕过 app_mem 分层策略**

项目定义了 `app_mem` 三层分配策略（internal/PSRAM/DMA），新重构层全部使用 app_mem。但旧层（joyinside_util）8 处使用 `malloc`：

- `joyinside_event.c`: 链表节点 malloc + 结构体 malloc
- `joyinside_mutex.c`: mutex 结构 malloc
- `joyinside_hmac.c`: hex_string malloc
- `joyinside_timer.c`: timer 全局结构 malloc + timer 实例 malloc

**影响**：malloc 分配的内存不在 app_mem resident 池审计范围内，无法通过 `app_mem_dump()` 统一追踪，且分配到 internal RAM 而非按策略选择 tier。

**改进方向**：旧层 malloc 替换为 app_mem_alloc/app_mem_alloc_psram。

---

**D7. 事件队列深度硬编码 + 丢弃无恢复**

- `APP_EVENT_QUEUE_LEN=16`：高并发场景（WS 帧 + Wi-Fi 断连 + 多云事件同时发生）可能不足
- `APP_EVENT_MAX_SUBS=32`：当前约 20+ 订阅，余量有限
- `app_event_post()` timeout=0，队列满时直接丢弃，调用者均未检查返回值
- `app_service_register()` 最大 16，当前 8/16

**影响**：关键事件（CLOUD_CONNECT 等）被丢弃时无重试机制，系统可能进入不一致状态。

**改进方向**：队列深度提升至 32；关键路径 post 失败时增加有限重试（timeout=10ms）；post 返回值应在关键调用点检查。

---

**D8. joyinside_log 栈缓冲区溢出风险**

```c
#define LOG_BUF_SIZE 512
char buf[LOG_BUF_SIZE] = {0x00};  // 每次日志调用占用 512 字节栈
```

512 字节栈缓冲区在嵌入式低栈任务（如 event-pump 2048 字节栈）中占比 25%。若格式化字符串超过 512 字节（长 JSON 日志等），vsnprintf 会截断但不会溢出——截断本身导致日志丢失关键信息。

**影响**：低栈任务中频繁日志调用可能逼近栈极限；长日志被截断丢失信息。

---

## 三、核心框架评审

### 3.1 app_core — 应用运行时

| 子模块 | 行数 | 评审结论 |
|--------|------|----------|
| `app_runtime.c` | ~30 | ✅ 简洁，init → run 职责清晰 |
| `app_service.c` | ~80 | ✅ 静态数组注册表，逆序 stop/deinit，鲁棒 |
| `app_event.c` | ~78 | ⚠️ 队列深度 16 / 订阅表 32 无溢出保护 |
| `app_mem.c` | ~60 | ✅ 三层分配 + resident 池审计 |
| `app_task.c` | ~50 | ✅ 统一任务创建规范 |

**app_event 细节**:
- 队列深度 `APP_EVENT_QUEUE_LEN=16`，高并发场景 (如 WS 帧 + Wi-Fi 断连 + 多云事件同时发生) 可能丢事件
- 订阅表 `APP_EVENT_MAX_SUBS=32`，当前 8 个服务约 20+ 订阅，余量有限
- `app_event_post()` 返回 `ESP_ERR_NO_MEM` 但调用者均未检查返回值
- 建议: 考虑将队列深度提升至 32，或在关键路径 (如 CLOUD_CONNECT) 增加重试

**app_service 细节**:
- `app_service_init_all()` / `start_all()` 即使某个服务失败仍继续后续服务 (设计决策，非缺陷)
- 注册表满时返回 `APP_ERR_REGISTRY_FULL`，当前 8/16，余量合理

### 3.2 app_system — 系统状态机

**状态迁移链**:
```
UNKNOWN → WAIT_UART → NOT_CONFIG → CONFIGED_NOT_WIFI → WIFI_READY → CLOUD_NOT_CONNECTED → CLOUD_CONNECTED
```

11 个事件订阅驱动状态迁移，`factory_reset` 清 KV + 提示音 + 重启。

**发现的问题**:

| # | 严重度 | 位置 | 描述 |
|---|--------|------|------|
| P1 | 中 | `app_system.c:104` | 中文残留 "never抬" 混入英文注释，疑似编辑器输入残留 |

原文: `"higher (cloud) state — never抬 a lower state"` — 应为 `"never elevate"` 或 `"never raise"`。

---

## 四、基础服务模块评审

### 4.1 svc_dev_info — 设备信息

- **职责**: NVS KV 类型化访问器 + 配置检查决定启动分支
- **评价**: ✅ 简洁实用，封装 `joyinside_kv` 为类型化接口
- **重构质量**: 与 temp_code 功能等价，接口更清晰

### 4.2 svc_wifi — Wi-Fi 管理

- **职责**: `wifi_manager` 回调桥接 + SNTP 同步 (aliyun 池, 1h 重同步, smooth 模式)
- **评价**: ✅ 薄封装层，职责单一
- **重构质量**: SNTP 同步策略与 temp_code 一致

### 4.3 svc_ble — BLE 配网

- **职责**: NimBLE 配网 "GID.IoT.<mac>" + GATT-TLS 回调持久化凭证
- **评价**: ✅ 配网流程完整，安全通道 (GATT-TLS) 设计合理
- **重构质量**: 与 temp_code 功能等价

### 4.4 svc_at_uart — AT 协议枢纽 (DI 核心)

- **职责**: AT 协议命令路由 + 4 组 DI 回调注册 (spec/OTA/dialogue/factory) + 4 个主动通知
- **评价**: ✅ 重构中最关键的 DI 枢纽设计
- **架构贡献**: 通过 DI seam 解决了 temp_code 中 AT 命令处理的全局函数跳转问题
- **4 组回调**:
  - `spec_ops`: 物模型规范 → IoT 云属性/动作
  - `ota_ops`: OTA 升级 → US673 CIAS / XMODEM
  - `dialogue_handler`: AI 对话帧处理 → `ai_dialogue_on_at_frame`
  - `factory_ops`: 出厂设置操作

**评价**: DI 设计是本次重构的核心架构改进，使 svc_at_uart 从"无所不知的路由器"变为"纯转发枢纽"。

### 4.5 svc_audio — US673 驱动桥接

- **职责**: `drv_us673` 驱动桥接 + `factory_ops` DI 注册 + LOTA 双驱动桥接
- **评价**: ✅ 驱动层与服务层的适配层，职责清晰
- **重构质量**: 保留 temp_code 的 US673 交互逻辑，通过 DI 注入 factory_ops

### 4.6 基础服务模块总评

6 个基础服务模块重构质量均良好。相比 temp_code:
- 模块边界更清晰 (每个服务独立目录 + 头文件契约)
- 跨域调用通过 DI seam 而非全局函数
- 生命周期统一管理 (init/start/stop/deinit)

---

## 五、双云模块深度评审

### 5.1 svc_ai_cloud — AI 对话云 (最复杂服务)

**子模块架构** (23 源文件):

```
svc_ai_cloud/
├── src/
│   ├── svc_ai_cloud.c    ← 服务入口: 7 事件订阅 + DI 注册
│   ├── ai_auth.h/c       ← HMAC-MD5 认证链 (getToken→register)
│   ├── ai_ws_client.h/c  ← WebSocket 生命周期 + 签名 URL
│   ├── ai_session.h/c    ← 会话状态机 (帧累积 + 11 事件分发表)
│   ├── ai_dialogue.h/c   ← 对话状态 + 字幕 + end_session 漏斗
│   ├── ai_outbound.h/c   ← 出站帧 (VOICE_CHAT_UPDATE/INTERRUPT/TEXT2SPEECH)
│   ├── ai_uplink.h/c     ← opus 上行 AI_SEND 任务
│   ├── ai_book.h/c       ← 有声书播放 (4 任务并发 + 互斥锁)
│   ├── ai_reconnect.h/c  ← 指数退避重连 (2s→60s)
│   └── ai_chat_timer.h/c ← 15s 静默窗口
└── include/
    └── svc_ai_cloud.h    ← 对外接口
```

**核心流程**:

1. `on_cloud_connect`: `s_connecting + is_active` 双覆盖防抖 → spawn `connect_task`
2. `connect_task`: `ensure_botid` → `ws_connect` (阻塞，独立任务)
3. `on_wakeup`: 1:1 参考 `wake_up_process` — book 断点快照 → encode_reset → play_reset → reset_owner → uplink_block_clear → 新会话/打断
4. `on_ai_cloud_connected`: 冷连接补发 `session_begin`
5. `on_chat_timeout`: `ai_dialogue_end_session(true)`
6. `on_reply_finished`: `ai_chat_timer_tick`

**ai_session 状态机细节**:
- WS 帧累积 + 拼接 JSON 解析 (WS_FRAME_MAX = 24KB+512)
- contentType 分发: EVENT / TTS / ASR / AGENT / ACTIVITY / PONG / AUDIO_BOOK
- 11 种 EVENT 处理表: CFG_BOT / CHAT_UPDATED / AGENT_START / EMPTY_CONTENT / TTS_SENTENCE_START / TTS_COMPLETE / COMPLETE / INTERRUPTED / INTERRUPT / VOICE_CHAT_EXIT / CALL_INTENT_END
- chat-ready volatile 门控: `e_chat_update_func` 设 true，`clear_ready` 设 false
- BINARY 帧 → US673 `play_feed` (DRV_US673_FEED_MAX_LEN chunks)
- `asr_is_wakeword_only`: UTF-8 唤醒词去重检测

**ai_book 并发设计** (最复杂并发区域):
- 4 个任务上下文: WS/session 任务 + event-pump 任务 + esp_timer worker + book 任务
- `_b.lock` 互斥锁保护状态迁移
- 热路径读取使用 volatile/unlocked
- 唤醒打断恢复断点 (lesson#19)
- 音频所有权代数 (lesson#1): prompt/cloud/book 三 producer 仲裁

**ai_reconnect 重连策略**:
- 指数退避: 2s → 4s → … → 60s cap
- `suppress` 标志防故意关闭触发重连

**评价**: ⭐ 重构质量极高。与 temp_code 的对比:
- temp_code: 单文件 ~3000 行 `joyinside.c`，全量 if-else 嵌套
- 重构后: 10 个子模块，每个 < 400 行，职责单一，可独立测试
- 并发模型从隐式全局变量 + ad-hoc 锁 → 显式所有权 + 互斥锁 + volatile 无锁

**发现的问题**:

| # | 严重度 | 位置 | 描述 |
|---|--------|------|------|
| P2 | 低 | `svc_ai_cloud.h:9-11` | 过时注释: "this is currently a skeleton" — 实际已完整实现 |
| P3 | 低 | `ai_session.c:38` | `AI_WAKEUP_WORD "你好东东"` 硬编码唤醒词，与 US673 KWS 模型耦合 (注释已说明但无配置化机制) |

### 5.2 svc_iot_cloud — IoT 物联云

**子模块架构** (25 源文件):

```
svc_iot_cloud/
├── src/
│   ├── svc_iot_cloud.c   ← 服务入口: CLOUD_CONNECT + 防 重入
│   ├── iot_cloud.h/c     ← xcp_client 生命周期 + 自重连
│   ├── iot_msg.h/c       ← 消息分发 + 连接状态回调
│   ├── iot_spec.h/c      ← 物模型 ↔ AT 桥接 (42.6KB 最大文件)
│   ├── iot_timer.h/c     ← 25 槽固定表定时器 + NVS 持久化
│   ├── iot_us673_ota.h/c ← CIAS OTA 第二阶段
│   ├── iot_xmodem_ota.h/c← XMODEM OTA 桥接
│   ├── iot_provision.h/c ← 证书激活
│   ├── iot_property.h/c  ← 属性辅助
│   ├── iot_color.h/c     ← 颜色控制
│   ├── iot_resource.h/c  ← 资源下载
│   └── iot_ota.h/c       ← OTA 辅助
└── include/
    └── svc_iot_cloud.h   ← 对外接口
```

**核心流程**:
- `on_cloud_connect`: `s_connecting + is_started` 防重入 → spawn `connect_task`
- `connect_task`: `ensure_cert` → `cloud_start`
- init 中 wire: `iot_spec_init + iot_us673_ota_init + ota_register_us673_ota + iot_xmodem_ota_init + iot_timer_init`

**iot_spec 协议细节**:
- 物模型 xiot 对象模型 ↔ AT 控制面桥接
- 下行: 云 IQ 查询 → 设备属性/动作
- 上行: MCU → 云属性变更/事件触发
- 大端协议帧 + BE pack/unpack 宏
- 9 种 on-wire 值格式 (BOOL/UINT8/16/32/INT8/16/32/FLOAT/NUMBER/STRING/COMBINATION)

**iot_timer 设计**:
- 25 槽固定表 (替代 temp_code 通用排序链表调度器)
- 单 worker 任务 + NVS 持久化 (KV_TIMER_CONFIG)
- 简化决策正确: temp_code 的通用调度器只有 device_timer 一个客户端

**评价**: ⭐ 重构质量高。`iot_spec.c` 作为最大文件 (42.6KB) 虽然仍较大，但协议映射的复杂性使进一步拆分收益有限。

**发现的问题**:

| # | 严重度 | 位置 | 描述 |
|---|--------|------|------|
| P4 | 中 | `iot_spec.c:161-189` | `result_code_parse()` 与 `action_result_code_parse()` 函数体完全相同 — 代码重复 |
| P5 | 低 | `svc_iot_cloud.h:8-10` | 过时注释: "this is currently a skeleton" — 实际已完整实现 |
| P6 | 低 | `iot_spec.c:868` | TODO 注释: "TODO(batch 1B): also notify the MCU host (VOL_CHANGE_NOTIFY)" — 未完成项 |
| P7 | 低 | `iot_spec.c:168` | 拼写错误: "DEVICE NO FOUND" → "DEVICE NOT FOUND" |

---

## 六、驱动层评审

### 6.1 drv_at_uart — AT 帧协议驱动

- **协议**: `AT + version + action_id + payload_len + payload + checksum` (500B payload max)
- **通道**: UART1 (115200) + USB-Serial-JTAG 镜像
- **模式**: XMODEM 独占传输 + raw 透传
- **实现**: 27.2KB
- **评价**: ✅ 协议实现完整，XMODEM 独占模式设计合理

### 6.2 drv_us673 — US673 语音协处理器驱动

- **协议**: CIAS 协议 UART2 (1Mbps)
- **播放环**: 2MB PSRAM 环形缓冲 + 3 producer 所有权仲裁 (prompt/cloud/book)
- **编码**: opus 编码队列
- **唤醒**: 唤醒词上报 + DI 回调配置 (`drv_us673_config_t`)
- **实现**: 55.4KB (最大驱动)
- **评价**: ✅ 所有权代数设计精巧，DI 回调解耦彻底

---

## 七、工具层评审

| 组件 | 职责 | 评价 |
|------|------|------|
| `joyinside_util` | NVS KV 封装 + 通用工具 | ⚠️ 14 文件，含旧事件系统/旧错误码/malloc 等未统一到新架构 |
| `joyinside_log` | 日志封装 | ⚠️ 与 ESP_LOG 双系统并存 (D2)，512B 栈缓冲区 (D8) |
| `joyinside_ota` | OTA 升级框架 | ✅ 3 文件，双驱动桥接 |
| `http_util` | HTTP 客户端工具 | ✅ HTTPS 请求封装 |
| `nimble_app` | NimBLE 应用层 | ✅ 6 文件，GATT 服务定义 |
| `wifi_manager` | Wi-Fi 管理器 | ✅ 3 文件，连接/重连策略 |
| `xcp_client` | XCP 物联客户端 | ✅ 4 文件，连接/认证/消息 |
| `xmodem` | XMODEM 协议 | ✅ 5 文件，固件传输 |
| `uthash` | 哈希表 | ✅ 第三方库 |

工具层作为最底层组件，无业务依赖，接口稳定。评价: ✅ 全部合格。

---

## 八、工程目录结构评审

### 8.1 当前结构

```
joyinside_demo/
├── main/                    ← 入口 + Kconfig
├── components/
│   ├── app_core/            ← 核心框架
│   ├── app_system/          ← 系统状态机
│   ├── drv_at_uart/         ← AT 驱动
│   ├── drv_us673/           ← US673 驱动
│   ├── svc_dev_info/        ← 设备信息
│   ├── svc_wifi/            ← Wi-Fi 服务
│   ├── svc_ble/             ← BLE 服务
│   ├── svc_at_uart/         ← AT 枢纽服务
│   ├── svc_audio/           ← 音频服务
│   ├── svc_ai_cloud/        ← AI 云服务 (23 文件)
│   ├── svc_iot_cloud/       ← IoT 云服务 (25 文件)
│   ├── http_util/           ← HTTP 工具
│   ├── joyinside_util/      ← 通用工具 (14 文件)
│   ├── joyinside_log/       ← 日志
│   ├── joyinside_ota/       ← OTA 框架
│   ├── nimble_app/          ← BLE 应用
│   ├── wifi_manager/        ← Wi-Fi 管理
│   ├── xcp_client/          ← XCP 客户端
│   ├── xmodem/              ← XMODEM
│   └── uthash/              ← 哈希表
├── managed_components/      ← ESP-IDF 托管组件
├── voice/                   ← 语音资源
├── tools/                   ← 工具脚本
├── docs/                    ← 文档
└── temp_code/               ← 原始参考代码
```

### 8.2 目录结构评价

**优点**:
1. ✅ 遵循 ESP-IDF 标准组件目录结构
2. ✅ `svc_` / `drv_` / `app_` 前缀命名约定清晰，一目了然
3. ✅ 每个服务独立目录，内聚性高
4. ✅ 头文件分离 (include/ vs src/) 符合 ESP-IDF 惯例

**可优化项**:

| # | 建议 | 理由 |
|---|------|------|
| D1 | `joyinside_util` (14 文件) 可考虑拆分为 `joyinside_kv` + `joyinside_util` | KV 封装是独立关注点，与字符串/时间工具无关联 |
| D2 | `temp_code/` 应从工程目录中移除或 `.gitignore` | 参考代码不应进入生产构建树，占空间且可能被意外引用 |
| D3 | `voice/` 和 `tools/` 可移至项目根目录的 `resources/` 下 | 统一非代码资源管理 |
| D4 | `svc_ai_cloud` 和 `svc_iot_cloud` 内部子模块较多，可考虑增加 `src/protocol/`、`src/player/` 等子目录 | 当前 `src/` 下 10+ 文件扁平放置，可读性可提升 |

**关于 D4 的权衡**: 子目录增加会提高 CMakeLists.txt 复杂度。当前 10 个文件尚可管理，若后续子模块持续增长 (>15 个) 再考虑。

### 8.3 目录重组方案

#### 8.3.1 当前问题

当前 `components/` 下 19 个模块扁平放置，存在三个核心问题：

1. **无分层语义** — `app_core`（核心框架）和 `uthash`（第三方库）同级，无法从目录结构判断依赖方向和层次关系
2. **命名不一致** — `app_*` / `svc_*` / `drv_*`（新前缀）、`joyinside_*`（旧前缀）、`http_util` / `xcp_client` / `uthash`（无前缀）三套风格混杂
3. **职责边界模糊** — `joyinside_util` 是"杂物箱"（6 个不相关功能：kv/event/hmac/mutex/time/timer），`nimble_app` 内含 `gatt_tls/` 独立子模块但未在层级体现

#### 8.3.2 依赖关系图（重组依据）

以下是从各模块 CMakeLists.txt 中提取的完整依赖关系（不含 ESP-IDF 系统组件）：

```
core/app_core          ← (无项目内依赖，最底层)
util/joyinside_util    ← (无项目内依赖，旧层底层)
util/uthash            ← (无项目内依赖，第三方)
util/joyinside_log     ← joyinside_util
util/joyinside_ota     ← joyinside_log
util/http_util         ← app_core
util/wifi_manager      ← joyinside_util, joyinside_log
util/xcp_client        ← (无项目内依赖)
driver/drv_at_uart     ← app_core, xmodem
driver/drv_us673       ← app_core
driver/nimble_app      ← joyinside_log
service/app_system     ← app_core, svc_dev_info, drv_us673, drv_at_uart
service/svc_dev_info   ← app_core, joyinside_util
service/svc_wifi       ← app_core, wifi_manager, svc_dev_info
service/svc_ble        ← app_core, nimble_app, svc_dev_info, drv_us673
service/svc_at_uart    ← app_core, drv_at_uart, svc_dev_info, app_system, drv_us673, wifi_manager
service/svc_audio      ← app_core, drv_us673, svc_dev_info, svc_at_uart, drv_at_uart
service/svc_ai_cloud   ← app_core, svc_dev_info, app_system, svc_at_uart, joyinside_util, http_util, drv_us673, drv_at_uart
service/svc_iot_cloud  ← app_core, xcp_client, http_util, joyinside_util, joyinside_ota, svc_dev_info, svc_at_uart, drv_at_uart, drv_us673, wifi_manager
```

**依赖方向验证**：
- `core/` → 无项目内依赖 ✅ 最底层
- `util/` → 仅依赖 `core/` 内的 app_core 或其他 util ✅
- `driver/` → 依赖 `core/` ✅
- `service/` → 依赖 `core/` + `driver/` + `util/` ✅ 最顶层
- **无反向依赖** ✅ 分层严格

#### 8.3.3 重组后目录结构

```
components/
├── core/                          ← 核心框架层 (无项目内依赖)
│   └── app_core/
│       ├── CMakeLists.txt
│       ├── include/
│       │   ├── app_err.h
│       │   ├── app_event.h
│       │   ├── app_mem.h
│       │   ├── app_runtime.h
│       │   ├── app_service.h
│       │   ├── app_task.h
│       │   └── app_task_prio.h
│       └── src/
│           ├── app_event.c
│           ├── app_mem.c
│           ├── app_runtime.c
│           ├── app_service.c
│           └── app_task.c
│
├── driver/                        ← 硬件驱动层 (仅依赖 core)
│   ├── drv_at_uart/
│   │   ├── CMakeLists.txt
│   │   ├── include/
│   │   │   └── drv_at_uart.h
│   │   └── src/
│   │       └── drv_at_uart.c
│   ├── drv_us673/
│   │   ├── CMakeLists.txt
│   │   ├── include/
│   │   │   └── drv_us673.h
│   │   └── src/
│   │       └── drv_us673.c
│   └── nimble_app/
│       ├── CMakeLists.txt
│       ├── nimble_app.c
│       ├── nimble_app.h
│       ├── ble_gatt_tls.c
│       ├── ble_gatt_tls.h
│       ├── common.h
│       └── gatt_tls/
│           ├── hkdf_sha256.c
│           ├── hkdf_sha256.h
│           ├── jd_gatt_tls.c
│           ├── jd_gatt_tls.h
│           ├── lower_tls.c
│           ├── lower_tls.h
│           ├── upper_tls.c
│           └── upper_tls.h
│
├── service/                       ← 业务服务层 (依赖 core + driver + util)
│   ├── app_system/
│   │   ├── CMakeLists.txt
│   │   ├── include/
│   │   │   └── app_system.h
│   │   └── src/
│   │       └── app_system.c
│   ├── svc_dev_info/
│   │   ├── CMakeLists.txt
│   │   ├── include/
│   │   │   └── svc_dev_info.h
│   │   └── src/
│   │       └── svc_dev_info.c
│   ├── svc_wifi/
│   │   ├── CMakeLists.txt
│   │   ├── include/
│   │   │   └── svc_wifi.h
│   │   └── src/
│   │       └── svc_wifi.c
│   ├── svc_ble/
│   │   ├── CMakeLists.txt
│   │   ├── include/
│   │   │   └── svc_ble.h
│   │   └── src/
│   │       └── svc_ble.c
│   ├── svc_at_uart/
│   │   ├── CMakeLists.txt
│   │   ├── include/
│   │   │   └── svc_at_uart.h
│   │   └── src/
│   │       ├── svc_at_uart.c
│   │       ├── at_commands.c
│   │       ├── at_commands.h
│   │       ├── at_factory.c
│   │       └── at_factory.h
│   ├── svc_audio/
│   │   ├── CMakeLists.txt
│   │   ├── include/
│   │   │   └── svc_audio.h
│   │   └── src/
│   │       └── svc_audio.c
│   ├── svc_ai_cloud/
│   │   ├── CMakeLists.txt
│   │   ├── idf_component.yml
│   │   ├── include/
│   │   │   └── svc_ai_cloud.h
│   │   └── src/
│   │       ├── svc_ai_cloud.c
│   │       ├── ai_auth.c / .h
│   │       ├── ai_book.c / .h
│   │       ├── ai_chat_timer.c / .h
│   │       ├── ai_crypto.c / .h
│   │       ├── ai_dialogue.c / .h
│   │       ├── ai_outbound.c / .h
│   │       ├── ai_reconnect.c / .h
│   │       ├── ai_session.c / .h
│   │       ├── ai_uplink.c / .h
│   │       ├── ai_ws_client.c / .h
│   │       └── ai_ws_params.c / .h
│   └── svc_iot_cloud/
│       ├── CMakeLists.txt
│       ├── include/
│       │   └── svc_iot_cloud.h
│       └── src/
│           ├── svc_iot_cloud.c
│           ├── iot_cloud.c / .h
│           ├── iot_color.c / .h
│           ├── iot_msg.c / .h
│           ├── iot_ota.c / .h
│           ├── iot_property.c / .h
│           ├── iot_provision.c / .h
│           ├── iot_resource.c / .h
│           ├── iot_spec.c / .h
│           ├── iot_timer.c / .h
│           ├── iot_us673_ota.c / .h
│           ├── iot_version.h
│           ├── iot_xmodem_ota.c / .h
│           └── object_model.h
│
└── util/                          ← 工具/旧层 (依赖 core 或互依赖)
    ├── joyinside_log/
    │   ├── CMakeLists.txt
    │   ├── joyinside_log.c
    │   └── joyinside_log.h
    ├── joyinside_util/
    │   ├── CMakeLists.txt
    │   ├── joyinside_err.h
    │   ├── joyinside_event.c / .h
    │   ├── joyinside_hmac.c / .h
    │   ├── joyinside_kv.c / .h
    │   ├── joyinside_mutex.c / .h
    │   ├── joyinside_time.c / .h
    │   └── joyinside_timer.c / .h
    ├── joyinside_ota/
    │   ├── CMakeLists.txt
    │   ├── ota.c
    │   └── ota.h
    ├── http_util/
    │   ├── CMakeLists.txt
    │   ├── include/
    │   │   └── http_util.h
    │   └── src/
    │       └── http_util.c
    ├── wifi_manager/
    │   ├── CMakeLists.txt
    │   └── wifi_manager.c / .h
    ├── xcp_client/
    │   ├── CMakeLists.txt
    │   ├── src/
    │   └── thirdparty/
    ├── xmodem/
    │   └── ...
    └── uthash/
        ├── CMakeLists.txt
        └── include/
```

#### 8.3.4 构建系统改动

**顶层 CMakeLists.txt** 需增加 `EXTRA_COMPONENT_DIRS`:

```cmake
cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# 指定额外的组件搜索目录 (子目录分组)
set(EXTRA_COMPONENT_DIRS
    "components/core"
    "components/driver"
    "components/service"
    "components/util"
)

project(joyinside)

spiffs_create_partition_image(voice voice/default_mp3 FLASH_IN_PROJECT)
```

**各组件 CMakeLists.txt** — 无需改动。ESP-IDF 组件系统通过组件名（目录名）解析依赖，`REQUIRES app_core` 不受物理路径影响。

**main/CMakeLists.txt** — 无需改动。`REQUIRES` 列表中的组件名不变。

#### 8.3.5 执行步骤清单

以下步骤按顺序执行，每步完成后可增量编译验证：

| 步骤 | 操作 | 说明 |
|------|------|------|
| 1 | 创建子目录 | `mkdir components/core components/driver components/service components/util` |
| 2 | 移动 app_core | `git mv components/app_core components/core/app_core` |
| 3 | 移动驱动模块 | `git mv components/drv_at_uart components/driver/drv_at_uart` |
| 4 | 移动驱动模块 | `git mv components/drv_us673 components/driver/drv_us673` |
| 5 | 移动驱动模块 | `git mv components/nimble_app components/driver/nimble_app` |
| 6 | 移动服务模块 | `git mv components/app_system components/service/app_system` |
| 7 | 移动服务模块 | `git mv components/svc_dev_info components/service/svc_dev_info` |
| 8 | 移动服务模块 | `git mv components/svc_wifi components/service/svc_wifi` |
| 9 | 移动服务模块 | `git mv components/svc_ble components/service/svc_ble` |
| 10 | 移动服务模块 | `git mv components/svc_at_uart components/service/svc_at_uart` |
| 11 | 移动服务模块 | `git mv components/svc_audio components/service/svc_audio` |
| 12 | 移动服务模块 | `git mv components/svc_ai_cloud components/service/svc_ai_cloud` |
| 13 | 移动服务模块 | `git mv components/svc_iot_cloud components/service/svc_iot_cloud` |
| 14 | 移动工具模块 | `git mv components/joyinside_log components/util/joyinside_log` |
| 15 | 移动工具模块 | `git mv components/joyinside_util components/util/joyinside_util` |
| 16 | 移动工具模块 | `git mv components/joyinside_ota components/util/joyinside_ota` |
| 17 | 移动工具模块 | `git mv components/http_util components/util/http_util` |
| 18 | 移动工具模块 | `git mv components/wifi_manager components/util/wifi_manager` |
| 19 | 移动工具模块 | `git mv components/xcp_client components/util/xcp_client` |
| 20 | 移动工具模块 | `git mv components/xmodem components/util/xmodem` |
| 21 | 移动第三方库 | `git mv components/uthash components/util/uthash` |
| 22 | 修改顶层 CMakeLists.txt | 增加 `EXTRA_COMPONENT_DIRS` (见 8.3.4) |
| 23 | 增量编译验证 | `idf.py build` 确认无编译错误 |

#### 8.3.6 注意事项

1. **组件名不变** — ESP-IDF 组件依赖通过目录名解析，移动后 `app_core` 仍叫 `app_core`，所有 `REQUIRES` 无需改动
2. **git mv** — 使用 `git mv` 保留文件历史，避免 `mv` + `git add` 丢失追踪
3. **IDE 索引** — 移动后 VSCode 的 C/C++ 扩展可能需要重新索引（重新打开项目即可）
4. **CI/CD** — 如有 CI 脚本硬编码 `components/xxx` 路径，需同步更新
5. **xmodem** — 当前目录列表中存在但未在依赖搜索中出现，归入 util/ 层

### 8.4 构建配置

- 顶层 `CMakeLists.txt`: `project(joyinside)` + voice SPIFFS 分区镜像
- `partitions.csv`: 分区表
- `sdkconfig`: 88.2KB，ESP-IDF 标准配置
- 构建系统评价: ✅ 标准 ESP-IDF 构建流程，无异常

---

## 九、问题清单汇总

### 9.1 设计级缺陷 (高严重度)

| # | 严重度 | 模块 | 位置 | 描述 | 影响 | 改进方向 |
|---|--------|------|------|------|------|----------|
| D1 | **高** | app_core | `app_event.h/c` | 事件总线无法携带 payload，handler 需通过全局函数间接获取上下文 | 破坏事件自包含原则，handler 与发布者通过全局函数耦合而非事件数据解耦；未来新事件类型无法携带数据 | 事件结构体封装 `app_event_t{id, data, len}`，handler 签名改为 `(const app_event_t*, void*ctx)` |
| D2 | **高** | joyinside_log + 全局 | `joyinside_log.h/c` | joyinside_log (269处) 与 ESP_LOG (493处) 双系统并存，级别定义/输出格式/配置机制完全不同 | 运行时两种格式混杂，无法统一过滤和控制；旧层与新层日志风格割裂 | joyinside_log 底层桥接到 ESP_LOG，保留宏接口但统一输出管道 |
| D3 | **中** | joyinside_util | `joyinside_event.h/c` | 双事件系统并存 (app_event 新 + joyinside_event 旧)，功能重叠 | 重构不完整证据；旧系统使用 malloc/链表/旧错误码；新模块可能误用旧系统 | 迁移旧层到 app_event，删除 joyinside_event 公开 API |
| D4 | **中** | joyinside_util + wifi_manager | `joyinside_err.h` | 双错误码体系 (esp_err_t vs joyinside_err_t) 并存，不可互操作 | wifi_manager 返回 joyinside_err_t，svc_wifi 调用者期望 esp_err_t，需手动映射 | 旧层接口改为返回 esp_err_t |
| D5 | **中** | app_core | `app_service.c` | 服务 init 失败继续执行，无中止策略 | 级联失败风险：底层服务 init 失败导致所有上层依赖空转 | 对关键依赖链服务增加中止策略或 skip 标记 |
| D6 | **中** | joyinside_util | `joyinside_event/mutex/timer/hmac` | 旧层 8 处 malloc 绕过 app_mem 三层分配策略 | malloc 分配不在 resident 池审计范围，无法统一追踪内存 | 旧层 malloc 替换为 app_mem_alloc/app_mem_alloc_psram |
| D7 | **中** | app_core | `app_event.c` | 事件队列深度硬编码 16 + post 失败丢弃无恢复 | 关键事件 (CLOUD_CONNECT 等) 丢弃后无重试，系统可能进入不一致状态 | 队列深度提升至 32；关键路径增加有限重试 |
| D8 | **低** | joyinside_log | `joyinside_log.c` | 512B 栈缓冲区，低栈任务占比 25%，长日志截断 | 低栈任务栈压力；长日志信息截断丢失 | 考虑减小缓冲区或改用 PSRAM 动态缓冲 |

### 9.2 代码级缺陷 (低严重度)

| # | 严重度 | 模块 | 位置 | 描述 | 建议 |
|---|--------|------|------|------|------|
| P1 | 中 | app_system | `app_system.c:104` | 中文残留 "never抬" | 修正为 "never elevate" |
| P4 | 中 | svc_iot_cloud | `iot_spec.c:161-189` | `result_code_parse` 与 `action_result_code_parse` 函数体完全重复 | 合并为一个带类型参数的函数，或用宏生成 |
| P2 | 低 | svc_ai_cloud | `svc_ai_cloud.h:9-11` | 过时注释 "skeleton" | 更新注释反映实际实现状态 |
| P5 | 低 | svc_iot_cloud | `svc_iot_cloud.h:8-10` | 过时注释 "skeleton" | 同上 |
| P3 | 低 | svc_ai_cloud | `ai_session.c:38` | 唤醒词硬编码 "你好东东" | 可接受 (注释已说明)，但考虑 KV 可配置化 |
| P6 | 低 | svc_iot_cloud | `iot_spec.c:868` | TODO 未完成: VOL_CHANGE_NOTIFY | 跟踪为后续工单 |
| P7 | 低 | svc_iot_cloud | `iot_spec.c:168` | 拼写错误 "DEVICE NO FOUND" | 修正为 "DEVICE NOT FOUND" |
| P9 | 低 | app_core | `app_event.c:61` | `app_event_post()` 返回值未被调用者检查 | 关键事件应检查并重试 |
| P10 | 低 | joyinside_util | `joyinside_event.c` | 拼写错误 `JOYINSIDE_EVENT_UNKONW` | 修正为 `UNKNOWN` |

### 9.3 按 模块 分类

- **app_core**: D1, D5, D7, P9 (事件总线设计缺陷 + 服务初始化策略)
- **joyinside_log**: D2, D8 (双日志系统 + 栈缓冲区)
- **joyinside_util**: D3, D4, D6, P10 (双事件系统 + 双错误码 + malloc绕过 + 拼写)
- **app_system**: P1 (中文残留)
- **svc_ai_cloud**: P2, P3 (过时注释 + 硬编码)
- **svc_iot_cloud**: P4, P5, P6, P7 (代码重复 + 过时注释 + TODO + 拼写)
- **wifi_manager**: D4 (返回 joyinside_err_t 而非 esp_err_t)

---

## 十、重构质量总评

### 10.1 与 temp_code 对比

| 维度 | temp_code | joyinside_demo | 评价 |
|------|-----------|----------------|------|
| 架构 | flat 全局函数调用 | 微内核 + 事件总线 + DI | ⭐ 显著提升 |
| 模块化 | 单文件 >3000 行 | 每模块 < 400 行 | ⭐ 显著提升 |
| 并发 | 隐式全局变量 + ad-hoc 锁 | 显式所有权 + 互斥锁 + volatile | ⭐ 显著提升 |
| 注释 | 稀疏 | 详尽 (设计说明 + 线程分析 + temp_code 对照 + lesson 引用) | ⭐ 显著提升 |
| 可测试性 | 低 (全局耦合) | 高 (DI seam + 事件解耦) | ⭐ 显著提升 |
| 功能等价性 | — | 1:1 参考映射 | ✅ 忠实重构 |
| **架构一致性** | — | **旧层 (joyinside_util) 未统一到新架构** | ⚠️ 不完整 |

### 10.2 评分 (修正)

| 维度 | 评分 (1-5) | 说明 |
|------|-----------|------|
| 架构设计 | 4 | 微内核+事件总线+DI 模式一致，但事件总线无 payload (D1) 是核心设计缺陷 |
| 代码质量 | 5 | 注释质量极高，命名规范，分层清晰 |
| 并发安全 | 4 | 精巧的所有权代数，少量 volatile 无锁需仔细审查 |
| 模块化 | 3 | 新重构层模块化优秀，但旧层 (joyinside_util) 双事件/双错误码/malloc 绕过 (D3/D4/D6) 破坏一致性 |
| 功能等价 | 5 | 与 temp_code 1:1 参考映射，无功能遗漏 |
| 日志体系 | 2 | 双日志系统混用 (D2)，运行时输出混乱，级别/格式/配置不可统一 |
| 可维护性 | 4 | 新层 lesson 引用+temp_code 对照优秀，但旧层与新层并存增加维护负担 |
| 目录结构 | 4 | 整体合理，少量优化空间 |
| **综合** | **3.7** | **新重构层质量高，但旧层遗留导致架构一致性不足；事件总线 payload 缺陷影响全局** |

### 10.3 核心结论

本次重构在**新层 (app_core + 8 个 svc_ 服务)** 上是一次高质量的架构升级，设计模式一致、注释精良、并发模型清晰。

但评审识别出 **8 个设计级缺陷 (D1-D8)**，其中 D1 (事件总线无 payload) 是最核心的问题——它不是代码瑕疵，而是架构决策层面的不足，直接影响了事件总线作为核心解耦机制的有效性。

旧层 (joyinside_util / wifi_manager) 的**双事件系统、双错误码体系、双日志系统、malloc 绕过**共同构成了"重构不完整"的证据链：新架构建立起来了，但旧层尚未迁移到新架构的契约体系内。

### 10.4 优先行动建议

| 优先级 | 行动 | 工作量估算 |
|--------|------|------------|
| **P0** | D1: 事件总线增加 payload 能力 (app_event_t 结构体封装) | 中 (API 改动 + 所有 handler 签名适配) |
| **P0** | D2: joyinside_log 底层桥接到 ESP_LOG | 小 (set_func 桥接，不改上层宏) |
| **P1** | D3: 迁移 joyinside_event → app_event，删除旧事件系统 | 中 (旧层迁移 + 删除公开 API) |
| **P1** | D4: wifi_manager 等旧层接口改为返回 esp_err_t | 小 (接口签名改动) |
| **P1** | D5: app_service_init_all 增加关键服务中止策略 | 小 (增加 skip 标记逻辑) |
| **P2** | D6: 旧层 malloc → app_mem_alloc | 小 (逐个替换) |
| **P2** | D7: 事件队列深度 16→32 + 关键路径 post 返回值检查 | 小 (常量改动 + 几处返回值检查) |
| **P2** | P1/P4: 中文残留 + 代码重复 | 小 |
| **P3** | P2/P5/P7/P10: 过时注释/拼写/TODO | 小 (逐个修正) |