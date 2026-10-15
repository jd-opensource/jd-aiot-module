# JoyInside 工具库使用指南

> 本文档基于 `components/joyinside_util/` 目录下的源码编写，介绍各工具模块的作用、接口含义及使用方法。

---

## 一、目录总览

`components/joyinside_util/` 是 JoyInside 项目的基础工具库，为上层业务（云连接、音频、有声书等）提供统一的错误码、事件总线、KV 存储、互斥锁、时间戳、定时器等基础设施。

目录下共有 12 个文件，按职责可分为以下几类：

| 分类 | 文件 | 作用 |
|------|------|------|
| **错误码** | `joyinside_err.h` | 统一错误码枚举 `joyinside_err_t` |
| **事件总线** | `joyinside_event.h` / `joyinside_event.c` | 事件注册与广播机制（队列 + 回调分发） |
| **KV 存储** | `joyinside_kv.h` / `joyinside_kv.c` | 基于 NVS 的键值对持久化存储 |
| **互斥锁** | `joyinside_mutex.h` / `joyinside_mutex.c` | 基于 FreeRTOS 信号量的互斥锁封装 |
| **时间工具** | `joyinside_time.h` / `joyinside_time.c` | 时间戳、日期字符串、随机数、UUID 生成 |
| **定时器** | `joyinside_timer.h` / `joyinside_timer.c` | 基于 esp_timer 的软件定时器链表 |

---

## 二、错误码模块：joyinside_err.h

### 2.1 文件作用

定义统一的错误码枚举 `joyinside_err_t`，供所有模块返回使用，避免直接使用 `esp_err_t` 造成语义混乱。

### 2.2 错误码定义

```c
typedef enum {
    JOYINSIDE_ERR_FAIL = -1,          // 通用失败
    JOYINSIDE_OK = 0,                 // 成功
    JOYINSIDE_ERR_OK = JOYINSIDE_OK,  // 成功（别名）

    JOYINSIDE_ERR_NO_MEM          = 0x101,  // 内存不足
    JOYINSIDE_ERR_INVALID_ARG     = 0x102,  // 参数无效
    JOYINSIDE_ERR_INVALID_STATE   = 0x103,  // 状态无效
    JOYINSIDE_ERR_INVALID_SIZE    = 0x104,  // 大小无效
    JOYINSIDE_ERR_NOT_FOUND       = 0x105,  // 资源未找到
    JOYINSIDE_ERR_NOT_SUPPORTED   = 0x106,  // 不支持的操作
    JOYINSIDE_ERR_TIMEOUT         = 0x107,  // 操作超时
    JOYINSIDE_ERR_INVALID_RESPONSE= 0x108,  // 响应无效
    JOYINSIDE_ERR_INVALID_CRC     = 0x109,  // CRC 校验失败
    JOYINSIDE_ERR_INVALID_VERSION = 0x10A,  // 版本无效
    JOYINSIDE_ERR_INVALID_MAC     = 0x10B,  // MAC 地址无效
    JOYINSIDE_ERR_NOT_FINISHED    = 0x10C,  // 操作未完成
    JOYINSIDE_ERR_NOT_ALLOWED     = 0x10D,  // 操作不被允许
    JOYINSIDE_ERR_BUSY            = 0x10E,  // 忙
    JOYINSIDE_ERR_NOT_INIT        = 0x10F,  // 未初始化
    JOYINSIDE_ERR_BUFFER_TOO_SMALL= 0x110,  // 缓冲区过小
    JOYINSIDE_ERR_STORAGE         = 0x111,  // 存储错误

    JOYINSIDE_ERR_WIFI_BASE       = 0x3000, // WiFi 错误码基址
    JOYINSIDE_ERR_MESH_BASE       = 0x4000, // MESH 错误码基址
    JOYINSIDE_ERR_FLASH_BASE      = 0x6000, // Flash 错误码基址
    JOYINSIDE_ERR_HW_CRYPTO_BASE  = 0xc000, // 硬件加密错误码基址
    JOYINSIDE_ERR_MEMPROT_BASE    = 0xd000, // 内存保护错误码基址
} joyinside_err_t;
```

### 2.3 使用方法

```c
joyinside_err_t ret = joyinside_cloud_init();
if (ret != JOYINSIDE_ERR_OK) {
    // 根据具体错误码处理
    if (ret == JOYINSIDE_ERR_NO_MEM) {
        // 内存不足处理
    }
}
```

---

## 三、事件总线模块：joyinside_event.h / joyinside_event.c

### 3.1 文件作用

提供事件注册与广播机制。采用「队列 + 回调链表」模式：生产者通过 `joyinside_set_event()` 将事件 ID 入队，事件处理任务从队列取出事件 ID，在回调链表中查找对应回调并执行。

### 3.2 主要接口

| 函数 | 说明 |
|------|------|
| `joyinside_event_init(int new_task)` | 初始化事件总线，`new_task` 为 1 时创建独立处理任务 |
| `joyinside_event_register(int eventid, cb, data)` | 注册事件回调（同一事件只能注册一次） |
| `joyinside_set_event(int eventid)` | 发送事件（非阻塞，队列满返回 BUSY） |
| `joyinside_event_run()` | 事件处理主循环（阻塞等待队列） |
| `joyinside_event_finish()` | 结束事件总线（置 running=0 并唤醒） |

### 3.3 使用方法

```c
// 1. 初始化（创建独立任务处理事件）
joyinside_event_init(1);

// 2. 注册事件回调
static void on_cloud_connected(int eventid, void *data) {
    // 处理连接成功事件
}
joyinside_event_register(JOYINSIDE_EVENT_AI_CLOUD_CONNECTED, on_cloud_connected, NULL);

// 3. 发送事件（任意线程调用）
joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_CONNECTED);

// 4. 结束时释放
joyinside_event_finish();
```

> **注意**：`joyinside_event_register()` 对同一事件重复注册会返回 `JOYINSIDE_ERR_INVALID_ARG`；`joyinside_set_event()` 传入 `0` 或 `0xFFFFFFFF` 会被拒绝。

---

## 四、KV 存储模块：joyinside_kv.h / joyinside_kv.c

### 4.1 文件作用

基于 NVS（Non-Volatile Storage）的键值对持久化存储封装，用于保存设备鉴权参数（accesskey_id、botid、device_token 等）等需要掉电保存的数据。

### 4.2 主要接口

| 函数 | 说明 |
|------|------|
| `joyinside_kv_init()` | 初始化 NVS（自动处理分区损坏擦除重试） |
| `joyinside_kv_set(key, val, len)` | 写入默认命名空间 `storage` 的 blob |
| `joyinside_kv_get(key, buf, len)` | 读取默认命名空间的 blob |
| `joyinside_kv_del(key)` | 删除默认命名空间的键 |
| `joyinside_kv_custom_set(ns, key, val, len)` | 写入指定命名空间的 blob |
| `joyinside_kv_custom_get(ns, key, buf, len)` | 读取指定命名空间的 blob |
| `joyinside_kv_custom_del(ns, key)` | 删除指定命名空间的键 |
| `joyinside_kv_erase()` | 擦除整个 NVS 分区 |

### 4.3 使用方法

```c
// 1. 初始化
joyinside_kv_init();

// 2. 写入（默认命名空间 storage）
char botid[64] = "bot_12345";
joyinside_kv_set("botid", botid, strlen(botid));

// 3. 读取
char buf[64] = {0};
int len = sizeof(buf);
if (joyinside_kv_get("botid", buf, &len) == ESP_OK) {
    // buf 中为读取到的数据，len 为实际长度
}

// 4. 删除
joyinside_kv_del("botid");

// 5. 自定义命名空间
joyinside_kv_custom_set("my_ns", "key1", "value1", 6);
```

> **注意**：`joyinside_kv_get()` 的 `len` 参数既是输入（缓冲区大小）也是输出（实际数据长度），缓冲区不足时返回 `ESP_ERR_NVS_NOT_ENOUGH_SPACE`。

---

## 五、互斥锁模块：joyinside_mutex.h / joyinside_mutex.c

### 5.1 文件作用

基于 FreeRTOS 互斥信号量（`xSemaphoreCreateMutex`）的轻量封装，提供创建、销毁、加锁、解锁、尝试加锁。

### 5.2 主要接口

| 函数 | 说明 |
|------|------|
| `joyinside_mutex_create()` | 创建互斥锁（返回 NULL 表示失败） |
| `joyinside_mutex_destory(mutex)` | 销毁互斥锁 |
| `joyinside_mutex_lock(mutex)` | 加锁（阻塞，`portMAX_DELAY`） |
| `joyinside_mutex_unlock(mutex)` | 解锁 |
| `joyinside_mutex_trylock(mutex)` | 尝试加锁（超时 100ms） |

### 5.3 使用方法

```c
joyinside_mutex_t *mutex = joyinside_mutex_create();
if (!mutex) {
    // 创建失败
}

joyinside_mutex_lock(mutex);
// 临界区代码
joyinside_mutex_unlock(mutex);

// 非阻塞尝试
if (joyinside_mutex_trylock(mutex) == JOYINSIDE_OK) {
    // 成功获取锁
    joyinside_mutex_unlock(mutex);
}

joyinside_mutex_destory(mutex);
```

---

## 六、时间工具模块：joyinside_time.h / joyinside_time.c

### 6.1 文件作用

提供时间戳、日期字符串、随机数、UUID 生成等通用工具。

### 6.2 主要接口

| 函数 | 说明 |
|------|------|
| `joyinside_get_tick_ms()` | 获取 FreeRTOS 系统 tick 毫秒数（相对时间） |
| `joyinside_get_timestamp_ms()` | 获取 Unix 时间戳（毫秒） |
| `joyinside_get_timestamp_sec()` | 获取 Unix 时间戳（秒） |
| `joyinside_timestamp_ms_str(buf)` | 时间戳毫秒转字符串 |
| `joyinside_timestamp_sec_str(buf)` | 时间戳秒转字符串 |
| `joyinside_date_ms_str(buf)` | 当前日期时间字符串（含毫秒，格式 `MM-DD HH:MM:SS.mmm`） |
| `joyinside_date_sec_str(buf)` | 当前日期时间字符串（格式 `MM-DD HH:MM:SS`） |
| `joyinside_random_string(str, length)` | 生成随机字符串（字母数字） |
| `uuid_generate(uuid)` | 生成 UUID v4 字符串（36 字符） |

### 6.3 使用方法

```c
// 时间戳
uint64_t ms = joyinside_get_timestamp_ms();
uint64_t sec = joyinside_get_timestamp_sec();

// 日期字符串
char date[32];
joyinside_date_sec_str(date);  // "09-14 10:30:00"

// 随机字符串
char rand_str[16];
joyinside_random_string(rand_str, 15);  // 生成 15 位随机字符串

// UUID
char uuid[UUID_STRING_LEN + 1];
uuid_generate(uuid);  // "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx"
```

> **注意**：`uuid_generate()` 生成的 UUID 遵循 RFC 4122 v4 规范，`version` 位为 `4`，`variant` 位为 `10`。

---

## 七、定时器模块：joyinside_timer.h / joyinside_timer.c

### 7.1 文件作用

基于 `esp_timer` 的软件定时器，采用「有序链表 + 单次触发」模式：所有定时器按到期时间排序插入链表，底层 `esp_timer` 只启动最近到期的一个定时器，到期后回调处理所有已到期节点并重新调度。

### 7.2 主要接口

| 函数 | 说明 |
|------|------|
| `joyinside_timer_init()` | 初始化定时器模块（全局单例） |
| `joyinside_timer_deinit()` | 释放定时器模块 |
| `joyinside_timer_create(name, delay_ms, fn, params)` | 创建定时器（`delay_ms` 为 0 时不自动启动） |
| `joyinside_timer_start(timer, delay_ms)` | 启动定时器（重新计时） |
| `joyinside_timer_stop(timer)` | 停止定时器 |
| `joyinside_timer_reset(timer, delay_ms)` | 重置定时器（`delay_ms<=0` 表示立即触发） |
| `joyinside_timer_free(timer)` | 释放定时器 |
| `joyinside_timer_debug_check()` | 调试打印所有定时器剩余时间 |

### 7.3 定时器回调签名

```c
typedef void (*joyinside_timer_timeout_fn)(joyinside_timer_t *timer, void *params);
```

回调函数接收定时器句柄和创建时传入的 `params`。

### 7.4 使用方法

```c
// 1. 初始化
joyinside_timer_init();

// 2. 定义回调
static void on_timeout(joyinside_timer_t *timer, void *params) {
    // 定时器到期处理
}

// 3. 创建并启动（5 秒后触发一次）
joyinside_timer_t *timer = joyinside_timer_create("mytimer", 5000, on_timeout, NULL);
if (!timer) {
    // 创建失败
}

// 4. 重置定时器（重新计时 3 秒）
joyinside_timer_reset(timer, 3000);

// 5. 停止定时器
joyinside_timer_stop(timer);

// 6. 释放
joyinside_timer_free(timer);

// 7. 模块释放
joyinside_timer_deinit();
```

> **注意**：
> - 定时器为**单次触发**（one-shot），到期执行一次后自动从链表移除，如需周期触发需在回调中重新 `start` 或 `reset`。
> - 回调在 `esp_timer` 的任务上下文中执行，应避免长时间阻塞或调用可能阻塞的 API。
> - 定时器结构使用 PSRAM 分配，`free` 时需调用 `joyinside_timer_free()` 而非直接 `free()`。

---

## 八、典型使用场景

以下展示各模块协同工作的典型场景——云连接保活定时器：

```c
// 初始化基础设施
joyinside_kv_init();
joyinside_timer_init();
joyinside_event_init(1);

// 创建保活定时器（空闲 60 秒后断连）
static void idle_disconnect(joyinside_timer_t *timer, void *params) {
    joyinside_cloud_disconnect();
}
joyinside_timer_t *idle_timer = joyinside_timer_create("idle", 60000, idle_disconnect, NULL);

// 有活动时重置保活定时器
joyinside_timer_reset(idle_timer, 60000);

// 注册事件回调
joyinside_event_register(JOYINSIDE_EVENT_AI_CLOUD_CONNECTED, on_connected, NULL);

// 释放
joyinside_timer_free(idle_timer);
joyinside_timer_deinit();
joyinside_event_finish();
```

---

## 九、注意事项

1. **初始化顺序**：`joyinside_kv_init()`、`joyinside_timer_init()`、`joyinside_event_init()` 需在业务模块使用前完成。
2. **线程安全**：定时器链表操作全程持锁，`start/stop/reset` 可在任意线程调用；事件总线通过队列实现跨线程通信。
3. **内存来源**：事件总线、定时器结构使用 PSRAM（`MALLOC_CAP_SPIRAM`）分配，互斥锁结构使用普通堆。
4. **事件唯一性**：同一事件 ID 只能注册一个回调，重复注册会失败。
5. **错误码约定**：模块接口统一返回 `joyinside_err_t`，其中 `JOYINSIDE_ERR_OK`（0）表示成功。