# JoyInside 工具库使用指南

> [English](en/util.md) | 简体中文

本文档基于 `components/joyinside_util/` 源码，逐项说明错误码、事件总线、KV 存储、互斥锁、时间工具与定时器的公开接口、行为细节和使用约束。

---

## 一、目录总览

`components/joyinside_util/` 是 JoyInside 固件的基础设施组件，向上层（云连接、音频、有声书、配网等）提供统一的错误码、事件分发、NVS 持久化、互斥锁、时间与软件定时器。

目录下共 12 个文件：

| 分类 | 文件 | 作用 |
|------|------|------|
| 错误码 | `joyinside_err.h` | 统一错误码枚举 `joyinside_err_t` |
| 事件总线 | `joyinside_event.h` / `.c` | 事件注册、入队、回调分发 |
| KV 存储 | `joyinside_kv.h` / `.c` | 基于 NVS 的 blob 键值存储 |
| 互斥锁 | `joyinside_mutex.h` / `.c` | FreeRTOS 互斥信号量封装 |
| 时间工具 | `joyinside_time.h` / `.c` | tick/时间戳、日期字符串、随机数、UUID、本地时间 |
| 定时器 | `joyinside_timer.h` / `.c` | 基于 `esp_timer` 的有序单次定时器链表 |
| 构建 | `CMakeLists.txt` | 组件注册与依赖 |

构建配置：

```cmake
idf_component_register(SRCS "joyinside_kv.c"
                            "joyinside_event.c"
                            "joyinside_time.c"
                            "joyinside_mutex.c"
                            "joyinside_timer.c"
                        INCLUDE_DIRS "."
                        REQUIRES joyinside_log uthash nvs_flash esp_timer)
```

依赖说明：日志用 `joyinside_log`，定时器链表用 `uthash` 的 `utlist.h`，存储用 `nvs_flash`，高精度定时用 `esp_timer`。`joyinside_log` 反过来 `REQUIRES joyinside_util`（为取时间字符串），两者构成组件级循环依赖，修改依赖时需注意。

---

## 二、错误码：`joyinside_err.h`

### 2.1 枚举定义

该头文件只定义枚举，无函数。逐字如下：

```c
typedef enum {
    JOYINSIDE_ERR_FAIL =       -1,      /*!< Generic esp_err_t code indicating failure */
    JOYINSIDE_OK = 0,
    JOYINSIDE_ERR_OK = JOYINSIDE_OK,

    JOYINSIDE_ERR_NO_MEM =                 0x101,   /*!< Out of memory */
    JOYINSIDE_ERR_INVALID_ARG  =           0x102,   /*!< Invalid argument */
    JOYINSIDE_ERR_INVALID_STATE =          0x103,   /*!< Invalid state */
    JOYINSIDE_ERR_INVALID_SIZE =           0x104,   /*!< Invalid size */
    JOYINSIDE_ERR_NOT_FOUND =              0x105,   /*!< Requested resource not found */
    JOYINSIDE_ERR_NOT_SUPPORTED =          0x106,   /*!< Operation or feature not supported */
    JOYINSIDE_ERR_TIMEOUT  =               0x107,   /*!< Operation timed out */
    JOYINSIDE_ERR_INVALID_RESPONSE =       0x108,   /*!< Received response was invalid */
    JOYINSIDE_ERR_INVALID_CRC  =           0x109,   /*!< CRC or checksum was invalid */
    JOYINSIDE_ERR_INVALID_VERSION =        0x10A,   /*!< Version was invalid */
    JOYINSIDE_ERR_INVALID_MAC =            0x10B,   /*!< MAC address was invalid */
    JOYINSIDE_ERR_NOT_FINISHED =           0x10C,   /*!< Operation has not fully completed */
    JOYINSIDE_ERR_NOT_ALLOWED  =           0x10D,   /*!< Operation is not allowed */
    JOYINSIDE_ERR_BUSY =                   0x10E,
    JOYINSIDE_ERR_NOT_INIT =               0x10F,
    JOYINSIDE_ERR_BUFFER_TOO_SMALL =       0x110,
    JOYINSIDE_ERR_STORAGE  =               0x111,

    JOYINSIDE_ERR_WIFI_BASE  =             0x3000,  /*!< Starting number of WiFi error codes */
    JOYINSIDE_ERR_MESH_BASE  =             0x4000,  /*!< Starting number of MESH error codes */
    JOYINSIDE_ERR_FLASH_BASE  =            0x6000,  /*!< Starting number of flash error codes */
    JOYINSIDE_ERR_HW_CRYPTO_BASE  =        0xc000,  /*!< Starting number of HW cryptography module error codes */
    JOYINSIDE_ERR_MEMPROT_BASE  =          0xd000,  /*!< Starting number of Memory Protection API error codes */
} joyinside_err_t;
```

### 2.2 错误码表

| 宏 | 数值 | 含义 |
|----|------|------|
| `JOYINSIDE_ERR_FAIL` | `-1` | 通用失败 |
| `JOYINSIDE_OK` | `0` | 成功 |
| `JOYINSIDE_ERR_OK` | `0`（同 `JOYINSIDE_OK`） | 成功别名 |
| `JOYINSIDE_ERR_NO_MEM` | `0x101` | 内存不足 |
| `JOYINSIDE_ERR_INVALID_ARG` | `0x102` | 参数无效 |
| `JOYINSIDE_ERR_INVALID_STATE` | `0x103` | 状态无效 |
| `JOYINSIDE_ERR_INVALID_SIZE` | `0x104` | 长度/大小无效 |
| `JOYINSIDE_ERR_NOT_FOUND` | `0x105` | 资源不存在 |
| `JOYINSIDE_ERR_NOT_SUPPORTED` | `0x106` | 不支持 |
| `JOYINSIDE_ERR_TIMEOUT` | `0x107` | 超时 |
| `JOYINSIDE_ERR_INVALID_RESPONSE` | `0x108` | 响应无效 |
| `JOYINSIDE_ERR_INVALID_CRC` | `0x109` | CRC/校验失败 |
| `JOYINSIDE_ERR_INVALID_VERSION` | `0x10A` | 版本无效 |
| `JOYINSIDE_ERR_INVALID_MAC` | `0x10B` | MAC 地址无效 |
| `JOYINSIDE_ERR_NOT_FINISHED` | `0x10C` | 操作未全部完成 |
| `JOYINSIDE_ERR_NOT_ALLOWED` | `0x10D` | 操作不被允许 |
| `JOYINSIDE_ERR_BUSY` | `0x10E` | 忙 |
| `JOYINSIDE_ERR_NOT_INIT` | `0x10F` | 未初始化 |
| `JOYINSIDE_ERR_BUFFER_TOO_SMALL` | `0x110` | 缓冲区过小 |
| `JOYINSIDE_ERR_STORAGE` | `0x111` | 存储错误 |
| `JOYINSIDE_ERR_WIFI_BASE` | `0x3000` | WiFi 错误码段起点 |
| `JOYINSIDE_ERR_MESH_BASE` | `0x4000` | Mesh 错误码段起点 |
| `JOYINSIDE_ERR_FLASH_BASE` | `0x6000` | Flash 错误码段起点 |
| `JOYINSIDE_ERR_HW_CRYPTO_BASE` | `0xc000` | 硬件加密错误码段起点 |
| `JOYINSIDE_ERR_MEMPROT_BASE` | `0xd000` | 内存保护错误码段起点 |

枚举值从 `0x101` 起沿用 ESP-IDF `esp_err_t` 的编码段，因此返回值可与 `esp_err_t` 直接按整数比较；`0x10E`～`0x111` 是项目在标准错误码之后扩展的取值。

### 2.3 返回值约定（重要）

只有事件总线接口的返回类型是 `joyinside_err_t`。其余模块**并不统一**：

| 模块 | 返回类型 | 成功值 | 失败来源 |
|------|----------|--------|----------|
| 事件总线 | `joyinside_err_t` | `JOYINSIDE_OK` | `JOYINSIDE_ERR_*` |
| KV | `int`（实际为 `esp_err_t`） | `0`（`ESP_OK`） | `ESP_ERR_NVS_*`、`ESP_ERR_*` |
| 互斥锁 | `int` | `JOYINSIDE_OK` | `JOYINSIDE_ERR_FAIL` |
| 定时器 | `int` | `JOYINSIDE_OK` 或 `0` | `JOYINSIDE_ERR_*`、`esp_timer` 的 `esp_err_t` |

因此用 `== JOYINSIDE_OK` 判断成功对所有模块成立（成功值均为 0），但失败码不能一律按 `JOYINSIDE_ERR_*` 解释；KV 失败时应按 `esp_err_t` 打印（如 `esp_err_to_name()`）。

---

## 三、事件总线：`joyinside_event.h` / `.c`

### 3.1 机制

生产者调用 `joyinside_set_event()` 把 `int` 事件 ID 送入长度 5 的 FreeRTOS 队列；消费者调用 `joyinside_event_run()` 阻塞取事件，在回调链表中查找同 ID 节点并执行。注册新 ID 时节点被插入链表头部（先注册的排在后面），每个事件 ID 只允许一个回调。

### 3.2 接口声明（逐字）

```c
typedef void (*joyinside_event_cb_t)(int eventid, void *data);
joyinside_err_t joyinside_event_register(int eventid, joyinside_event_cb_t cb, void *data);
joyinside_err_t joyinside_set_event(int eventid);
joyinside_err_t joyinside_event_init(int new_task);
void joyinside_event_run();
void joyinside_event_finish();
```

| 函数 | 说明 |
|------|------|
| `joyinside_event_init(int new_task)` | 创建全局对象与队列。`new_task != 0` 时创建名为 `"st"`、栈 8192 字节、优先级 1 的处理任务；为 0 时不建任务，由调用者执行 `joyinside_event_run()` |
| `joyinside_event_register(int eventid, cb, data)` | 注册回调；重复 ID 返回 `JOYINSIDE_ERR_INVALID_ARG`；节点从 PSRAM 分配，失败返回 `ESP_ERR_NO_MEM`（数值同为 `0x101`） |
| `joyinside_set_event(int eventid)` | 非阻塞入队（`xQueueSend(..., 0)`）；队列满返回 `JOYINSIDE_ERR_BUSY`；`eventid` 为 `0` 或 `0xFFFFFFFF` 时返回 `JOYINSIDE_ERR_INVALID_ARG` |
| `joyinside_event_run()` | 事件循环，`xQueueReceive(..., portMAX_DELAY)`；`running` 置 0 后退出，并删除队列、释放全局对象 |
| `joyinside_event_finish()` | 将 `running` 置 0；未初始化时直接返回 |

`eventid` 的取值由业务层定义。源码在 `joyinside_event.c` 内部把 `0`（`JOYINSIDE_EVENT_WAIT`）和 `0xFFFFFFFF`（`JOYINSIDE_EVENT_UNKONW`）保留为非法值（这两个宏仅在该 `.c` 文件内可见）。项目中的事件 ID 来自 `main/state.h` 的枚举（从 1 开始，如 `JOYINSIDE_EVENT_AI_CLOUD_CONNECTED`），唤醒事件则使用 `0x10000`（`JOYINSIDE_WAKEUP_EVENT`，定义在 `main/main.c` 与 `main/audio/audio.c`）。

### 3.3 使用示例

```c
#include "joyinside_event.h"
#include "state.h"          // 事件 ID 枚举

static void on_cloud_connected(int eventid, void *data)
{
    // 在事件任务上下文中执行
}

void event_demo(void)
{
    // 1. 初始化：由 app_main 兼作事件循环时传 0
    joyinside_event_init(0);

    // 2. 注册（每个事件 ID 仅一次）
    joyinside_event_register(JOYINSIDE_EVENT_AI_CLOUD_CONNECTED,
                             on_cloud_connected, NULL);

    // 3. 任意任务发送事件
    joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_CONNECTED);

    // 4. 在主循环中消费（new_task = 0 时必须调用）
    joyinside_event_run();
}
```

### 3.4 行为细节与限制

1. **必须先初始化**：`register()`、`set_event()` 都直接解引用全局 `g_event`，未调用 `joyinside_event_init()` 会空指针崩溃。
2. **重复初始化**：`init()` 每次都会重新创建队列并把 `event_process_list` 置为 `NULL`，已注册回调全部丢失且节点泄漏；同时可能创建多个处理任务。应只调用一次。
3. **`finish()` 不能唤醒阻塞的消费者**：它内部调用 `joyinside_set_event(0xFFFFFFFF)`，而该值会被 `set_event()` 判为非法并返回 `JOYINSIDE_ERR_INVALID_ARG`，队列并未收到唤醒项。若 `run()` 已阻塞在 `xQueueReceive(portMAX_DELAY)`，`finish()` 之后仍需再发送一个合法事件才能让它退出。项目 `main/main.c` 采用 `while (1) { joyinside_event_run(); }`，正常运行时不会走到 `finish()`。
4. **退出即释放**：`run()` 退出时删除队列并 `free(g_event)` 置 `NULL`，但不会释放回调节点；之后再调用 `set_event()` 会空指针崩溃。
5. **回调上下文**：`new_task != 0` 时回调运行在 `"st"` 任务；否则运行在调用 `joyinside_event_run()` 的任务。回调应短小，避免阻塞事件循环。
6. **内存**：全局对象与回调节点使用 PSRAM（`MALLOC_CAP_SPIRAM`）；队列由 `xQueueCreate()` 从 FreeRTOS 堆分配。

---

## 四、KV 存储：`joyinside_kv.h` / `.c`

### 4.1 机制

对 ESP-IDF NVS 的 blob 读写封装。默认命名空间固定为 `"storage"`（宏 `NAMESPACE`）；`*_custom_*` 版本允许调用方指定命名空间。所有值按二进制 blob 存储，不解释内容。

### 4.2 接口声明（逐字）

```c
void joyinside_kv_init(void);

int joyinside_kv_set(const char *key, const void *val, int len);
int joyinside_kv_get(const char *key, void *buf, int *len);
int joyinside_kv_del(const char *key);

int joyinside_kv_custom_set(const char *namespace_name, const char *key, const void *val, int len);
int joyinside_kv_custom_get(const char *namespace_name, const char *key, void *buf, int *len);
int joyinside_kv_custom_del(const char *namespace_name, const char *key);

int joyinside_kv_erase();
```

| 函数 | 说明 |
|------|------|
| `joyinside_kv_init()` | 调用 `nvs_flash_init()`；遇到 `ESP_ERR_NVS_NO_FREE_PAGES` 或 `ESP_ERR_NVS_NEW_VERSION_FOUND` 时先 `nvs_flash_erase()` 再重试；最终失败通过 `ESP_ERROR_CHECK` 中止 |
| `joyinside_kv_set(key, val, len)` | 写入 `"storage"` 命名空间，`nvs_set_blob` 成功后 `nvs_commit` |
| `joyinside_kv_get(key, buf, len)` | 读取 `"storage"` 命名空间；`*len` 输入为缓冲区大小，成功时输出实际长度 |
| `joyinside_kv_del(key)` | 删除 `"storage"` 中的键 |
| `joyinside_kv_custom_set(ns, key, val, len)` | 指定命名空间写入 |
| `joyinside_kv_custom_get(ns, key, buf, len)` | 指定命名空间读取 |
| `joyinside_kv_custom_del(ns, key)` | 指定命名空间删除 |
| `joyinside_kv_erase()` | 调用 `nvs_flash_erase()` 擦除整个 NVS 分区，返回其 `esp_err_t` |

### 4.3 key 清单（与 `main/dev_info/dev_info.h` 一致）

下表逐字对应当前源码中的 key 宏与字符串值。**注意宏名中的历史拼写**（`JOYINSDIE_`、`jOYINSIDE_`）被大量调用点引用，不能擅自改名；字符串值同样不可更改，否则会读不到已出厂设备的数据。

| 宏 | 字符串值 | 用途/备注 |
|----|----------|-----------|
| `JOYINSIDE_KV_SSID` | `"ssid"` | WiFi SSID |
| `JOYINSIDE_KV_PSK` | `"psk"` | WiFi 密码 |
| `JOYINSIDE_KV_DEV_DID` | `"did"` | 设备 DID |
| `JOYINSIDE_KV_JOYINSIDE_BOTID` | `"botid"` | 机器人/智能体 ID |
| `JOYINSIDE_KV_JOYINSIDE_APPID` | `"appid"` | 应用 ID |
| `JOYINSIDE_KV_JOYINSIDE_VENDORID` | `"vendorid"` | 厂商标识 |
| `JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID` | `"accessKeyID"` | 接入 Key ID |
| `JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT` | `"accessKeySecert"` | 接入密钥（宏与值均保留 `Secert` 拼写） |
| `JOYINSIDE_KV_TIMER_CONFIG` | `"timer_blob"` | 设备定时器配置 blob（`timer_prop_t` 数组） |
| `JOYINSIDE_KV_JOYINSIDE_AUDIO_TTS_ENABLE` | `"tts_e"` | TTS 开关 |
| `JOYINSIDE_KV_AUDIO_ENABLE` | `"ae"` | 音频总开关 |
| `JOYINSIDE_KV_MIC_ENABLE` | `"me"` | 麦克风开关 |
| `JOYINSIDE_KV_SPEAKER_ENABLE` | `"se"` | 扬声器开关 |
| `JOYINSIDE_KV_CHAT_FULL_DUPLEX` | `"fd"` | 全双工对话开关 |
| `jOYINSIDE_KV_CHAT_PERSISTENT_DIALOGUE` | `"pd"` | 连续对话开关（宏首字母为小写 `j`） |
| `JOYINSIDE_KV_VOICE_WAKEUP` | `"vw"` | 语音唤醒开关 |
| `JOYINSIDE_KV_NEAEBY_WAKEUP` | `"nw"` | 就近唤醒开关（宏名保留 `NEAEBY` 拼写） |
| `JOYINSIDE_KV_DEV_MIC_GAIN` | `"mic_g"` | 麦克风增益（float） |
| `JOYINSIDE_KV_DEV_MIC_RMS` | `"mic_r"` | RMS 唤醒参数（`prox_wakeup_rms_params`） |
| `JOYINSIDE_KV_DEV_VOL` | `"vol"` | 音量（int） |
| `JOYINSIDE_KV_DEV_VOLUME_MAPS` | `"vol_m"` | 音量曲线映射（`volume_map_params_t`） |
| `JOYINSIDE_KV_LOG_LEVEL` | `"log_l"` | 日志级别（int，见 [日志模块](log.md)） |
| `JOYINSIDE_KV_DEV_RUN_MODE` | `"run_mode"` | 运行模式（int） |
| `JOYINSIDE_KV_DEV_PID` | `"pid"` | 产品 PID |
| `JOYINSIDE_KV_DEV_MODEL_ID` | `"model_id"` | 物模型 ID |
| `JOYINSIDE_KV_DEV_FEATURE_VERSION` | `"feature_ver"` | 功能版本（uint8_t） |
| `JOYINSIDE_KV_SERVER_URL` | `"serverurl"` | 服务器地址（当前源码未见读取点，保留） |
| `JOYINSIDE_KV_DEVICETOKEN` | `"devicetoken"` | 设备 Token |
| `JOYINSIDE_KV_DEV_CERT` | `"dev_cert"` | 设备证书 |
| `JOYINSIDE_KV_DEV_PRIVATE_KEY` | `"private_key"` | 设备私钥 |
| `JOYINSIDE_KV_CONFIG_REQUEST_URL` | `"config_url"` | 公共配置请求地址 |
| `JOYINSIDE_KV_ACCESS_POINT_URL` | `"access_url"` | 接入点地址 |
| `JOYINSDIE_KV_USER_ID` | `"uid"` | 用户 ID（宏名沿用 `JOYINSDIE` 拼写） |
| `JOYINSIDE_KV_MCU_OTA_PARAMS` | `"fw_ota"` | MCU OTA 参数（`xiot_ota_param_t`） |
| `JOYINSDIE_KV_RMS_FUNC_TYPE` | `"func_type"` | RMS 功能类型（当前源码未见使用） |
| `JOYINSDIE_KV_RMS_PARAM1` | `"param1"` | RMS 参数 1（当前源码未见使用） |
| `JOYINSDIE_KV_RMS_PARAM2` | `"param2"` | RMS 参数 2（当前源码未见使用） |
| `JOYINSDIE_KV_RMS_PARAM3` | `"param3"` | RMS 参数 3（当前源码未见使用） |

> 表中的 key 宏均定义在 `main/dev_info/dev_info.h`（该头文件 `#include "dev_config.h"`；`dev_config.h` 本身只定义公共配置请求 URL，不定义 KV key）。NVS 的 key 最长 15 字节，`"accessKeySecert"` 恰为 15 字节，已到上限。

### 4.4 使用示例

```c
#include "joyinside_kv.h"
#include "dev_info.h"
#include "esp_err.h"

joyinside_kv_init();

// 写入（默认命名空间 storage）
char botid[] = "bot_12345";
joyinside_kv_set(JOYINSIDE_KV_JOYINSIDE_BOTID, botid, sizeof(botid));

// 读取：*len 传入缓冲区容量，成功后被改写为实际长度
char buf[64] = {0};
int len = sizeof(buf);
int err = joyinside_kv_get(JOYINSIDE_KV_JOYINSIDE_BOTID, buf, &len);
if (err == ESP_OK) {
    // buf 有效，len 为实际字节数
}

// 删除
joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_BOTID);
```

业务层更常用 `main/dev_info/dev_info.h` 提供的两个包装：

```c
int get_info_by_key(char *key, char *buf, int len);
int set_info_by_key(char *key, char *buf, int len);
```

它们会校验参数、从 PSRAM 分配临时缓冲区后转调 `joyinside_kv_get()/joyinside_kv_set()`，返回 `int`（成功 0）。

### 4.5 行为细节

- `joyinside_kv_get()` 以 `NVS_READWRITE` 打开命名空间；key 不存在时返回 `ESP_ERR_NVS_NOT_FOUND` 并打印一条 warn。
- `*len` 小于实际长度、或实际长度为 0 时，返回 `ESP_ERR_NVS_NOT_ENOUGH_SPACE`，不会写入 `buf`；成功时才更新 `*len`。
- `joyinside_kv_custom_set()` 与 `joyinside_kv_custom_del()` 用 `ESP_ERROR_CHECK(nvs_open(...))` 打开命名空间，打开失败会直接 abort；`get()` 则返回错误码，行为不一致。
- 读取前必须已调用 `joyinside_kv_init()`；擦除后（`joyinside_kv_erase()`）也要重新 `nvs_flash_init()`/`joyinside_kv_init()`。
- NVS 有擦写寿命与分区容量限制，不要高频写入；音量、开关类参数应在变化时写，而不是周期性写。

---

## 五、互斥锁：`joyinside_mutex.h` / `.c`

### 5.1 机制

对 FreeRTOS `xSemaphoreCreateMutex()` 的薄封装，句柄与结构体内存分离：结构体用 `malloc()` 从内部堆分配，信号量由 FreeRTOS 创建。互斥量**非递归**，同一任务重复加锁会死锁。

### 5.2 接口声明（逐字）

```c
typedef struct joyinside_mutex joyinside_mutex_t;

joyinside_mutex_t *joyinside_mutex_create();
void joyinside_mutex_destory(joyinside_mutex_t *mutex);
int joyinside_mutex_lock(joyinside_mutex_t *mutex);
int joyinside_mutex_unlock(joyinside_mutex_t *mutex);
int joyinside_mutex_trylock(joyinside_mutex_t *mutex);
```

| 函数 | 说明 |
|------|------|
| `joyinside_mutex_create()` | 分配并创建；失败返回 `NULL` |
| `joyinside_mutex_destory(mutex)` | 删除信号量并释放结构体；函数名中的 `destory` 是源码拼写，调用时需照写 |
| `joyinside_mutex_lock(mutex)` | `xSemaphoreTake(..., portMAX_DELAY)`，成功 `JOYINSIDE_OK`，否则 `JOYINSIDE_ERR_FAIL` |
| `joyinside_mutex_unlock(mutex)` | `xSemaphoreGive()`，成功 `JOYINSIDE_OK`，否则 `JOYINSIDE_ERR_FAIL` |
| `joyinside_mutex_trylock(mutex)` | 最多等待 100 ms（`pdMS_TO_TICKS(100)`），成功 `JOYINSIDE_OK`，超时 `JOYINSIDE_ERR_FAIL` |

### 5.3 使用示例

```c
joyinside_mutex_t *mutex = joyinside_mutex_create();
if (!mutex) {
    return;
}

if (joyinside_mutex_lock(mutex) == JOYINSIDE_OK) {
    // 临界区
    joyinside_mutex_unlock(mutex);
}

if (joyinside_mutex_trylock(mutex) == JOYINSIDE_OK) {
    // 100 ms 内拿到锁
    joyinside_mutex_unlock(mutex);
}

joyinside_mutex_destory(mutex);
```

> 所有接口都不检查 `NULL` 句柄；对空指针调用会崩溃。`trylock` 超时返回 `JOYINSIDE_ERR_FAIL`，与“锁已损坏”无法区分，业务侧只需按“未获取到”处理。`unlock` 必须由持有锁的任务调用；由非持有者调用属于错误用法（FreeRTOS 可能触发断言），不要依赖其返回值。

---

## 六、时间工具：`joyinside_time.h` / `.c`

### 6.1 接口声明（逐字）

```c
uint64_t joyinside_get_tick_ms(void);

uint64_t joyinside_get_timestamp_ms(void);
uint64_t joyinside_get_timestamp_sec(void);

void joyinside_timestamp_ms_str(char buf[32]);
void joyinside_timestamp_sec_str(char buf[32]);

void joyinside_date_ms_str(char buf[32]);
void joyinside_date_sec_str(char buf[32]);

int joyinside_random_string(char *str, int length);

typedef struct {
    int year;       // 年，例如 2026
    int month;      // 月，1~12
    int day;        // 日，1~31
    int hour;       // 时，0~23
    int minute;     // 分，0~59
    int second;     // 秒，0~60
    int weekday;    // 星期，0~6（周日为0）
} system_time_t;

int system_time_get(system_time_t *time);

#define UUID_STRING_LEN 36
int uuid_generate(char uuid[UUID_STRING_LEN+1]);
```

此外 `joyinside_time.c` 还实现了两个**未在头文件声明**的函数（项目里通过 `extern` 使用）：

```c
int joyinside_random_number(int min, int max);  // 返回 [min, max] 内整数
int joyinside_random();                          // 返回 esp_random() 的 int 值
```

### 6.2 接口说明

| 函数 | 返回/输出 | 说明 |
|------|-----------|------|
| `joyinside_get_tick_ms()` | `uint64_t` | `xTaskGetTickCount() * portTICK_PERIOD_MS`。本项目 `CONFIG_FREERTOS_HZ=100`，即**分辨率 10 ms**；底层 tick 为 32 位，约 497 天后回绕 |
| `joyinside_get_timestamp_ms()` | `uint64_t` | `gettimeofday` 换算的 Unix 毫秒时间戳 |
| `joyinside_get_timestamp_sec()` | `uint64_t` | 上述毫秒除以 1000 |
| `joyinside_timestamp_ms_str(buf)` | 字符串 | 十进制毫秒时间戳，写入 32 字节缓冲区 |
| `joyinside_timestamp_sec_str(buf)` | 字符串 | 十进制秒时间戳 |
| `joyinside_date_ms_str(buf)` | 字符串 | 本地时间 `MM-DD HH:MM:SS.mmm`（**无年份**） |
| `joyinside_date_sec_str(buf)` | 字符串 | 本地时间 `MM-DD HH:MM:SS`（无年份、无毫秒） |
| `joyinside_random_string(str, length)` | `0` 成功 / `-1` 失败 | 从 `1-9a-zA-Z` 中取字符（**不含 `0`**），在 `str[length]` 写 `'\0'`，缓冲区需至少 `length + 1` 字节 |
| `joyinside_random_number(min, max)` | `int` | `min + esp_random() % (max - min + 1)`；未校验 `max < min`，取模存在轻微偏差 |
| `joyinside_random()` | `int` | 直接返回 `esp_random()`，用于种子类场景 |
| `system_time_get(time)` | `0` / `-1` | 填充 `system_time_t`；`NULL` 返回 `-1`。其余失败路径也返回 `0`（见 6.4），无法区分 |
| `uuid_generate(uuid)` | `0` | 生成 36 字符小写 UUID 字符串并补 `'\0'`，缓冲区需 `UUID_STRING_LEN + 1` = 37 字节 |

### 6.3 使用示例

```c
char date[32];
joyinside_date_sec_str(date);          // 例如 "11-23 12:02:34"

uint64_t ms = joyinside_get_timestamp_ms();

char rand_str[17];
joyinside_random_string(rand_str, 16); // 16 位随机串，需 17 字节缓冲

char uuid[UUID_STRING_LEN + 1];
uuid_generate(uuid);                   // 例如 "3f2a1b4c-5d6e-4f70-8a9b-0c1d2e3f4a5b"

system_time_t tm;
if (system_time_get(&tm) == 0) {
    // tm.year / tm.month / ... / tm.weekday（周日为 0）
}
```

### 6.4 行为细节

- `joyinside_date_ms_str()` / `joyinside_date_sec_str()` 使用 `localtime_r()`，输出随本地时区变化；系统时间未同步时显示 1970 年基准时间，需先完成 SNTP 对时。
- `system_time_get()` 的实现存在缺陷：`gettimeofday()` 或 `localtime_r()` 失败时 `return false;`，而 `false` 展开为 `0`，与“成功”无法区分；同时源码未显式包含 `<stdbool.h>`，依赖间接包含。业务侧无法通过返回值识别该失败路径。
- `uuid_generate()` 的 version 字段固定为 `4`，variant 最高两位固定为 `10`（首个字节落在 `0x80`～`0xBF`），但 `time_low`/`time_mid` 取自毫秒时间戳，并非纯随机，仅保证格式合法与低碰撞概率。
- 所有 `*_str` 函数都按 32 字节缓冲区写死，传入更小缓冲区会溢出。

---

## 七、定时器：`joyinside_timer.h` / `.c`

### 7.1 机制

所有 `joyinside_timer_t` 按到期时间（`at`，单位 ms，基于 `joyinside_get_tick_ms()`）有序插入双向链表（`utlist.h` 的 `DL_*`）。底层只创建一个 `esp_timer` 单次定时器 `"_global_timer"`，每次只启动“最近到期”的一个；到期回调在持锁状态下摘除所有已到期节点，**解锁后**逐个执行用户回调，然后重新调度。因此：

- 定时器是**单次触发**（one-shot），执行完自动出链；
- 回调在 `esp_timer` 任务上下文执行，不在持锁状态；
- 时间基准分辨率为 10 ms（`CONFIG_FREERTOS_HZ=100`），到期判断存在最多约 10 ms 抖动。

### 7.2 接口声明（逐字）

```c
typedef struct joyinside_timer joyinside_timer_t;
typedef void (*joyinside_timer_timeout_fn)(joyinside_timer_t *, void *);

int joyinside_timer_init();
void joyinside_timer_deinit();

int joyinside_timer_start(joyinside_timer_t *timer, uint64_t delay_ms);
void joyinside_timer_free(joyinside_timer_t *timer);
int joyinside_timer_stop(joyinside_timer_t *timer);
int joyinside_timer_reset(joyinside_timer_t *timer, uint64_t delay_ms);

joyinside_timer_t *joyinside_timer_create(char *name,
        uint64_t delay_ms, joyinside_timer_timeout_fn fn, void *params);

void joyinside_timer_debug_check();
```

| 函数 | 说明 |
|------|------|
| `joyinside_timer_init()` | 创建全局对象、互斥锁与 `esp_timer`；已初始化时直接返回 `JOYINSIDE_OK`。失败返回 `JOYINSIDE_ERR_NO_MEM`、`JOYINSIDE_ERR_FAIL` 或 `esp_timer_create()` 的 `esp_err_t` |
| `joyinside_timer_deinit()` | 删除互斥锁并 `esp_timer_deinit()`；未初始化时直接返回 |
| `joyinside_timer_create(name, delay_ms, fn, params)` | `fn`、`name` 不能为 `NULL`；`name` 仅保留前 7 个字符（结构体内 `char name[8]`）；`delay_ms > 0` 时立即启动，为 0 时只创建不启动 |
| `joyinside_timer_start(timer, delay_ms)` | 按 `delay_ms` 重新计时并插入链表；若成为最近到期者则重设底层定时器 |
| `joyinside_timer_stop(timer)` | 从链表摘除并停止；回调已执行/未启动的定时器也可安全调用 |
| `joyinside_timer_reset(timer, delay_ms)` | 先摘除再重新插入；`delay_ms == 0` 表示“尽快”（约 1 ms 后）触发，`> 0` 等价于 `start()` |
| `joyinside_timer_free(timer)` | 先 `stop()` 再释放结构体；分配自 PSRAM，普通 `free()` 也能释放，但会留下链表节点，必须走本函数 |
| `joyinside_timer_debug_check()` | 以 verbose 级别打印各定时器名称与剩余毫秒数 |

### 7.3 使用示例

```c
#include "joyinside_timer.h"

static void on_timeout(joyinside_timer_t *timer, void *params)
{
    // 单次触发：如需周期执行，在这里再次 reset/start
    // 注意不要在此释放 timer 自身
}

void timer_demo(void)
{
    joyinside_timer_init();

    // 创建并 5 秒后触发
    joyinside_timer_t *timer = joyinside_timer_create("mytimer", 5000, on_timeout, NULL);
    if (!timer) {
        return;
    }

    // 重新计时 3 秒
    joyinside_timer_reset(timer, 3000);

    // 停止后释放
    joyinside_timer_stop(timer);
    joyinside_timer_free(timer);

    joyinside_timer_deinit();
}
```

项目中的典型用法：`main/main.c` 用 `joyinside_timer_create("chat_timer", 0, chat_timeout, NULL)` 创建不启动的定时器，再在对话状态变化时 `joyinside_timer_reset()`；`main/xiot_cloud/timestamp_calc.c` 用定时器做时间同步超时；`main/prox_wakeup/` 用两个定时器分别做唤醒检测与设备删除延迟。

### 7.4 行为细节与限制

1. **名称截断**：`name` 只复制前 7 字节，`"time_sync_timer"` 实际显示为 `"time_sy"`，调试时不要依赖完整名称。
2. **返回值混用**：`start()`/`stop()`/`reset()` 返回 `int`，成功为 0；`start()` 在需要重设底层定时器时直接返回 `esp_timer_start_once()` 的 `esp_err_t`，失败码属于 `ESP_ERR_*` 而非 `JOYINSIDE_ERR_*`。
3. **`reset(timer, 0)` 不是同步执行**：节点以当前 tick 插入，`timer_update()` 会把 0 ms 修正为 1 ms 再启动 `esp_timer`，实际在约 1 ms 后由 `esp_timer` 任务回调。
4. **`deinit()` 不完整**：它只删除互斥锁并 `esp_timer_deinit()`，没有释放 `_global_timer`、没有删除 `esp_timer` 句柄、也没有把全局指针置 `NULL`。调用 `deinit()` 后再 `init()` 会因“已初始化”直接返回 0，但互斥锁已失效；再次 `deinit()` 会重复删除。当前实现只适合“初始化一次、运行到重启”的场景。
5. **失败路径**：`joyinside_timer_init()` 在全局对象分配失败时会解引用 `_global_timer`（为 `NULL`）判断 `mutex`，属于缺陷；`joyinside_timer_create()` 在 `delay_ms > 0` 且启动失败时返回 `NULL`，但不释放已分配的定时器。
6. **必须先 `init()`**：除 `create(delay_ms = 0)` 外，`start/stop/reset/free/debug_check` 都直接访问全局 `_global_timer`，未初始化时调用会崩溃；`create()` 在 `delay_ms > 0` 时也会立即走到 `start()`。`debug_check()` 还直接解引用 `_global_timer->head`，未初始化时同样崩溃。
7. **回调约束**：回调运行在 `esp_timer` 任务（栈 8192，见 `CONFIG_ESP_TIMER_TASK_STACK_SIZE`），不可长时间阻塞；不要在回调里释放“其他仍在链表中的定时器”，以免链表遍历失效。项目 `main/main.c` 也说明重度统计要放独立任务，不能挂在定时器回调上。

---

## 八、典型使用场景

初始化顺序（与 `main/main.c` 一致）：

```c
#include "joyinside_event.h"
#include "joyinside_kv.h"
#include "joyinside_timer.h"

static void heartbeat(joyinside_timer_t *t, void *arg)
{
    // do something
    joyinside_timer_reset(t, 30000);   // 单次定时器在回调中重设，形成周期
}

static void on_connected(int eventid, void *data)
{
    // 云连接成功后的处理
}

void app_demo(void)
{
    joyinside_kv_init();       // 1. 存储
    joyinside_event_init(0);   // 2. 事件（0：由 app_main 兼作事件循环）
    joyinside_timer_init();    // 3. 定时器

    // 注册事件
    joyinside_event_register(JOYINSIDE_EVENT_AI_CLOUD_CONNECTED, on_connected, NULL);

    // 创建 30 秒周期任务
    joyinside_timer_t *hb = joyinside_timer_create("heartbeat", 30000, heartbeat, NULL);
    if (!hb) {
        return;
    }

    // 事件循环
    while (1) {
        joyinside_event_run();
    }
}
```

---

## 九、注意事项

1. **初始化顺序**：KV → 事件 → 定时器；三者都必须在业务使用前完成，且事件总线、定时器只初始化一次。
2. **线程安全**：定时器链表操作在 `start/stop/reset` 中持锁，回调在锁外执行，可跨任务调用；事件总线通过队列跨任务通信，但注册链表本身无锁，注册应在启动阶段完成；`joyinside_kv_*` 由 NVS 自身保证线程安全。
3. **内存来源**：事件对象/回调节点、定时器结构体、定时器全局对象使用 PSRAM（`MALLOC_CAP_SPIRAM`）；互斥锁结构体使用内部堆 `malloc()`。
4. **事件唯一性**：同一 `eventid` 只能注册一个回调，重复注册返回 `JOYINSIDE_ERR_INVALID_ARG`。
5. **错误码约定**：成功统一为 0；失败码按模块区分（事件为 `joyinside_err_t`，KV 为 `esp_err_t`，互斥锁/定时器为 `JOYINSIDE_ERR_*` 或 `esp_err_t`）。
6. **命名历史包袱**：`joyinside_mutex_destory()`、`JOYINSDIE_KV_*`、`jOYINSIDE_KV_CHAT_PERSISTENT_DIALOGUE`、`NEAEBY`、`Secert` 等拼写均为源码现状，文档与调用必须保持一致，重构前需全局替换。

---

## 相关文档

- [Components 模块 API](components.md)
- [API 参考](api-reference.md)
- [main 模块 API](main.md)
- [快速开始](quick-start.md)
- [日志模块](log.md)

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
