# 定时器与调度器（scheduler）

> [English](en/scheduler.md) | 简体中文

`main/scheduler/` 是 JoyInside 固件的“时间”基础设施：一半是**设备定时器**（面向云端物模型的 24 个定时 + 1 个倒计时，带 NVS 持久化），一半是**通用单次任务调度器**（一条按到期时间升序的双向链表 + 一个 FreeRTOS 轮询任务）。本文按源码逐项说明数据结构、初始化、API、运行时流程与边界条件。

---

## 一、概述

| 能力 | 实现文件 | 使用者 |
|------|----------|--------|
| 设备定时器 / 倒计时 | `device_timer.c`、`device_timer.h` | `main/xiot_cloud/module_spec.c`（云端属性读写） |
| 定时任务调度器 | `timer_scheduler.c`、`timer_scheduler.h` | `device_timer.c` |
| 链表宏 | `utlist.h`（uthash 子集副本，BSD-1-Clause） | 调度器与 `prox_wakeup_udp_dev.c` |

设计要点：

1. **只有一条链表、一个任务**。所有定时任务挂在 `g_timer_manager.head` 上，按 `next_execution` 升序排列；`timer_s` 任务每轮只处理“已到期”的节点，然后休眠到“下一个到期点”与 500 ms 中的较小值。
2. **任务类型目前只有单次（`TIMER_TYPE_ONESHOT`）**。枚举里预留了周期、每周、每月类型，但 `calculate_next_execution()` 只实现 `TIMER_TYPE_ONESHOT`，其余类型返回 0。
3. **时间基准是墙上时钟**。调度器用 `time()` 取秒级时间，而不是 tick；因此依赖 SNTP 对时（见 [快速开始](quick-start.md) 的联网流程），对时跳变会影响触发时刻。
4. **设备定时器的 25 个槽位与调度器的 25 个任务上限一一对应**：24 个普通定时（piid 10～33）+ 1 个倒计时（piid 100）最多创建 25 个任务，正好等于 `MAX_TIMER_TASK_COUNT`。
5. **`timer_props[]` 是常驻静态数组**，任务回调的 `user_data` 直接指向数组元素；这也是“重启后能恢复定时”的实现方式（重新读 NVS、重建任务）。

---

## 二、目录结构与数据结构

```text
main/scheduler/
├── device_timer.c        # 设备定时器：NVS 持久化、云端属性上报、UART 通知
├── device_timer.h        # timer_prop_t 与 6 个公开函数
├── timer_scheduler.c     # 调度器：链表管理、轮询任务、单次任务创建/删除
├── timer_scheduler.h     # 任务/节点结构体与公开函数
└── utlist.h              # uthash 2.3.0 的 utlist.h 副本（宏实现的链表库）
```

### 2.1 `timer_prop_t`

`device_timer.h` 中定义，是**唯一被持久化**的结构：

```c
typedef struct timer_prop{
    uint32_t timestamp_sec;
    uint32_t countdown_sec;
    uint32_t timer_id;
    uint32_t piid;
    bool on_off;
    bool valid;
    bool is_countdown;
} timer_prop_t;

#define TIMER_PROP_MAX_NUM          25
```

| 字段 | 含义 |
|------|------|
| `timestamp_sec` | 定时触发的绝对时间（Unix 秒，由云端下发） |
| `countdown_sec` | 倒计时总秒数，仅倒计时槽位使用；**不参与本地计时**，只用于上报与落盘 |
| `timer_id` | 调度器分配的任务 ID（`next_task_id`，从 1 开始）；0 表示当前无任务 |
| `piid` | 该槽位对应的物模型属性 ID |
| `on_off` | 触发时要执行的开关动作（发给 MCU 的载荷） |
| `valid` | 是否有效；触发后置为 `false` 并回写 NVS |
| `is_countdown` | 是否为倒计时槽位（决定上报 3 个还是 4 个子属性） |

槽位与 piid 的映射（定义在 `main/xiot_cloud/object_model.h`）：

| 槽位下标 | piid | 说明 |
|----------|------|------|
| 0～23 | 10～33 | `SRV_TIMER_PROP_TIMER_1_ID`～`SRV_TIMER_PROP_TIMER_24_ID`，共 24 个定时 |
| 24 | 100 | `SRV_TIMER_PROP_COUNTDOWN_TIMER_ID`，倒计时专用 |

倒计时固定占用最后一个槽位（`TIMER_PROP_MAX_NUM - 1`），普通定时按 `piid - SRV_TIMER_PROP_TIMER_1_ID` 直接下标寻址。

### 2.2 调度器数据结构

```c
typedef enum {
    TIMER_TYPE_PERIODIC = 0,
    TIMER_TYPE_DELAY,
    TIMER_TYPE_WEEKLY,
    TIMER_TYPE_MONTHLY,
    TIMER_TYPE_ONESHOT,
    TIMER_TYPE_COUNT
} timer_type_t;

typedef void (*timer_scheduler_callback)(void *user_data);

typedef struct {
    uint32_t id;
    char name[TIMER_MAX_TASK_NAME_LEN];
    timer_scheduler_callback callback;
    void *user_data;
    bool enable;
} timer_task_t;

typedef struct {
    uint8_t type;
    union {
        struct {
            uint32_t timestamp;
        } oneshot;
    } config;
} timer_scheduler_t;

typedef struct timer_task_node {
    timer_task_t task;
    timer_scheduler_t scheduler;
    uint32_t last_executed;         // 上次执行时间
    uint32_t next_execution;        // 下次执行时间
    uint16_t execution_count;       // 执行次数统计
    struct timer_task_node *prev;
    struct timer_task_node *next;
} timer_task_node_t;
```

管理器是 `timer_scheduler.c` 内的私有结构，不对外暴露：

```c
typedef struct {
    timer_task_node_t *head;
    uint32_t task_count;
    uint32_t next_task_id;
    bool initialized;
} timer_manager_t;
```

`next_task_id` 初值为 1，创建任务时 `new_node->task.id = g_timer_manager.next_task_id++`。`execution_count` 是 `uint16_t`，超过 65535 后回绕。

### 2.3 链表不变量

- 链表为**双向链表**（有 `prev`/`next`），用 `DL_*` 宏维护：`DL_FOREACH_SAFE`、`DL_DELETE`、`DL_PREPEND_ELEM`、`DL_APPEND`。
- **升序**：`next_execution` 小的在前；相等时新任务插到旧任务之前。因此 `head` 永远是最早到期的任务。
- 新任务插入时从头遍历，找到第一个 `new_node->next_execution <= elt->next_execution` 的节点并用 `DL_PREPEND_ELEM` 插到它前面；找不到则 `DL_APPEND` 到尾部。
- 任务执行后若为 `TIMER_TYPE_ONESHOT`，直接 `DL_DELETE` + `free` 摘除；其他类型的 `calculate_next_execution()` 返回 0，会被当成“立即到期”反复重排——公开 API 只创建 ONESHOT，故当前不会走到该分支。
- 所有链表操作都在 `timer_mutex`（`xSemaphoreCreateMutex()` 创建）保护下进行。

### 2.4 `utlist.h` 的来源与许可

`main/scheduler/utlist.h` 是 uthash 发行包中 `utlist.h` 的逐字节副本（与 `components/uthash/include/utlist.h` 内容一致），版本宏为 `UTLIST_VERSION 2.3.0`：

```c
/*
Copyright (c) 2007-2022, Troy D. Hanson  https://troydhanson.github.io/uthash/
All rights reserved.
...
*/
```

- 许可：**BSD-1-Clause**，全文见 `LICENSES/BSD-1-Clause.txt`；上游署名与免责声明保留在文件头。
- 上游项目：uthash（https://troydhanson.github.io/uthash/）。
- 为什么单独放一份：`main` 组件的 `INCLUDE_DIRS` 含 `./scheduler`，本文件在组件内即可被 `#include "utlist.h"` 找到，不依赖 `components/uthash` 的包含路径；两份文件内容相同，升级时需同步。
- 只用到单/双向链表宏；`CDL_*`（环形链表）与 `LL_*` 中的部分宏未被调度器使用，`prox_wakeup_udp_dev.c` 使用了 `LL_APPEND`/`LL_FOREACH_SAFE`/`LL_DELETE`/`LL_COUNT`。

---

## 三、初始化顺序

`app_main()` 在 `run_mode == 0`（正常整机模式）分支中按固定顺序初始化（节选自 `main/main.c`）：

```c
audio_init(0);
wifi_manager_init();
device_timer_init();
cron_alarm_init();
joyinside_book_init();
set_default_vol();
joyinside_timer_create("global_timer", 3000, global_timer, NULL);
```

`device_timer_init()` 自身只做两步：

```c
esp_err_t device_timer_init(void)
{
    // esp_err_t err = timer_manager_init_evloop();
    esp_err_t err = timer_manager_init();
    if (err != ESP_OK) {
        return err;
    }
    err = get_timer_props();
    if (err != ESP_OK) {
        joyinside_log_err("get timer props failed");
    }
    return err;
}
```

1. **`timer_manager_init()`**：若 `g_timer_manager.initialized` 已为真则返回 `ESP_FAIL`（**非幂等**）；创建互斥量；`head = NULL`、`task_count = 0`、`next_task_id = 1`；最后创建 `timer_s` 任务：

   ```c
   xTaskCreatePinnedToCoreWithCaps(timer_scheduler_task, "timer_s",
           4 * 1024, NULL, 5, NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM)
   ```

   即任务名 `timer_s`、栈 4 KB、优先级 5、不绑核、**栈分配在 PSRAM**（需要 `CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY=y`，`sdkconfig.defaults` 已开启）。

2. **`get_timer_props()`**：从 KV 读取 `timer_blob`（25 × `sizeof(timer_prop_t)` 的裸结构体数组）。读成功后遍历 25 个槽位，对 `valid == true` 的槽位调用 `create_oneshot_task_timestamp(TIMER_DEFAULT_NAME, timer_props[i].timestamp_sec, device_timer_cb, &timer_props[i])`，把返回的任务 ID 回填 `timer_id`。**注意这里没有回写 NVS**，`timer_id` 仅在内存中更新。

3. 首次上电（NVS 中无 `timer_blob`）时 `joyinside_kv_get()` 返回错误，`get_timer_props()` 会把数组清零并返回该错误，`device_timer_init()` 返回非 `ESP_OK`，`main.c` 未检查返回值，因此只会打印一条 `get timer props failed` 日志。

---

## 四、公开 API

> 签名以头文件为准，逐字照录。

### 4.1 `device_timer.h`

| 函数 | 说明 | 返回值 |
|------|------|--------|
| `esp_err_t device_timer_init(void)` | 初始化调度器并从 NVS 恢复定时 | `ESP_OK` / `ESP_FAIL` / NVS 错误码 |
| `int device_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid)` | 写入/更新一个定时或倒计时槽位并重建任务 | `0` 成功，`-1` 任务创建失败 |
| `timer_prop_t *device_get_timer(uint32_t piid)` | 按 piid 取槽位 | 槽位指针；不支持的 piid 返回 `NULL` |
| `int set_timer_props(void)` | 把 `timer_props[]` 整块写入 KV | `joyinside_kv_set()` 的返回值 |
| `int get_timer_props(void)` | 从 KV 读取并重建任务 | `joyinside_kv_get()` 的返回值 |
| `int timer_props_reset(void)` | 删除 KV 中的 `timer_blob` 并清空数组 | `joyinside_kv_del()` 的返回值 |

### 4.2 `timer_scheduler.h`

| 函数 | 说明 | 返回值 |
|------|------|--------|
| `esp_err_t timer_manager_init(void)` | 初始化互斥量、链表并创建 `timer_s` 任务 | `ESP_OK` / `ESP_FAIL` |
| `timer_task_t *create_oneshot_task_delay(const char *name, uint32_t delay_seconds, timer_scheduler_callback timer_cb, void *user_data)` | 以“当前时间 + 延时”创建单次任务 | 任务指针；失败返回 `NULL` |
| `timer_task_t *create_oneshot_task_timestamp(const char *name, uint32_t timestamp, timer_scheduler_callback timer_cb, void *user_data)` | 以绝对时间戳创建单次任务 | 任务指针；失败返回 `NULL` |
| `int delete_oneshot_task(uint32_t id)` | 按任务 ID 删除 | 恒为 `0`（未找到也算成功） |
| `void timer_scheduler_task(void *arg)` | 调度器主循环（由 `timer_manager_init()` 内部创建，通常不直接调用） | 无 |
| `esp_err_t timer_manager_init_evloop(void)` | 用全局 evloop 定时器驱动调度（需定义 `EVLOOP_REPORT`） | `ESP_OK` / `ESP_FAIL` |
| `esp_err_t timer_manager_stop_evloop(void)` | 停止 evloop 模式 | `ESP_OK` |

约束（来自 `create_timer_task()` 的检查，该函数本身未导出）：

- `name` 不能为 `NULL`、长度不能为 0、不能 `>= TIMER_MAX_TASK_NAME_LEN`（32）；
- 回调不能为 `NULL`；
- `task_count >= MAX_TIMER_TASK_COUNT`（25）时创建失败；
- 名称超长不截断，直接拒绝；写节点时用 `strncpy` 并强制补 `'\0'`。

### 4.3 非公开与条件编译符号

| 符号 | 位置 | 说明 |
|------|------|------|
| `create_timer_task()` | `timer_scheduler.c` | 唯一的节点创建实现，未在头文件声明 |
| `task_compare()` | `timer_scheduler.c` | 比较器，**当前无调用点**（链表用插入法排序） |
| `timer_manager_init_evloop()` / `timer_manager_stop_evloop()` | 头文件无条件声明，实现被 `#ifdef EVLOOP_REPORT` 包裹 | 该宏在本仓库中**从未定义**，因此这两个符号不参与链接，调用会得到链接错误 |

---

## 五、运行时流程

### 5.1 云端写入倒计时（端到端）

```mermaid
sequenceDiagram
    participant Cloud as XIoT 云端
    participant Spec as spec_protocol.c
    participant MS as module_spec.c
    participant DT as device_timer.c
    participant KV as NVS(storage/timer_blob)
    participant Sch as timer_s(调度器)

    Cloud->>Spec: 属性写 siid=6 piid=100 (COMBINATION)
    Spec->>MS: service_timer_write(100, val, result)
    MS->>MS: timer_combination_write() 拆出 time/switch/enable/countdown
    MS->>DT: device_set_timer(100, timestamp, countdown, on_off, valid)
    DT->>Sch: delete_oneshot_task(旧 timer_id)
    DT->>Sch: create_oneshot_task_timestamp("timer", timestamp, device_timer_cb, &timer_props[24])
    Sch-->>DT: timer_task_t *task
    DT->>KV: set_timer_props() 写入 25 个槽位
    DT-->>MS: return 0
    MS-->>Cloud: result.status = 0 "OK"
```

写入路径的细节：

- `service_timer_write()` 只接受 `piid == 100` 或 `piid` 落在 `10..33` 的组合属性，否则返回 `status = -1` / `"ssid not support"`（原文如此）。
- `timer_combination_write()` 按子属性 piid 拆分：`SRV_TIMER_PROP_TIME_ID`（1）取 `timestamp_sec`、`SRV_TIMER_PROP_SWITCH_ID`（2）取 `on_off`、`SRV_TIMER_PROP_ENABLE_ID`（3）取 `valid`、`SRV_TIMER_PROP_COUNTDOWN_ID`（4）取 `countdown_sec`。时间与倒计时只接受 `XIOT_PROPERTY_TYPE_INT32`，布尔量只接受 `XIOT_PROPERTY_TYPE_BOOL`。
- **倒计时不是本地“now + countdown_sec”**：`device_set_timer()` 对 piid 100 与普通定时一样用云端下发的 `timestamp` 建任务，`countdown_sec` 只存储和上报。源码中被注释掉的 `create_oneshot_task_delay(...)` 也印证了这一点。
- `valid == false` 时只删除旧任务、更新字段并落盘，不创建新任务。

### 5.2 到点执行

`timer_s` 任务每轮：

1. `time(&current_time)` 取当前秒；
2. 取互斥量；若 `head` 的 `next_execution > current_time`，释放互斥量、`vTaskDelay(100 ms)` 后继续（提前醒来时）；否则进入遍历：
   - 顺序遍历到第一个 `next_execution > current_time` 即 `break`（链表有序，后面的都未到期）；
   - 对 `task.enable` 为真的节点调用 `task.callback(task.user_data)`；
   - 更新 `last_executed`、`execution_count++`；
   - 单次任务：`DL_DELETE` + `free`；
3. 释放互斥量，按 `head->next_execution - current_time` 计算休眠：乘 1000 换算毫秒、上限 500 ms；链表空则睡 500 ms。

`device_timer_cb()`（`device_timer.c`）在回调中做三件事：

```c
uint8_t payload = (uint8_t)timer_p->on_off;
protocol_request(PROTOCOL_CMD_TIMER_SWITCH, &payload, 1, NULL);   // 0x0109，通知 MCU 执行开关

timer_p->valid = false;
set_timer_props();                                                // 立即落盘为“已失效”
```

最后构造组合属性上报云端：`siid = SRV_TIMER_ID`（6）、`piid = timer_p->piid`；倒计时槽位上报 4 个子属性（时间/开关/使能/倒计时秒数），普通定时上报 3 个（时间/开关/使能）。上报通过 `xcp_client_get_packet_id()` + `xiot_property_change_message_create()` + `xcp_client_send()` 完成，临时内存用 `calloc` 申请、发送后逐个 `free`。

```mermaid
sequenceDiagram
    participant Sch as timer_s
    participant DT as device_timer_cb
    participant UART as protocol_request
    participant KV as NVS
    participant XCP as xcp_client

    Sch->>DT: callback(&timer_props[i])
    DT->>UART: PROTOCOL_CMD_TIMER_SWITCH(0x0109), payload=on_off
    DT->>KV: set_timer_props()  valid=false
    DT->>XCP: 属性变更上报 siid=6 piid=piid
    Note over Sch: 单次任务被摘除并 free
```

### 5.3 上电恢复与 evloop 分支

上电时 `timer_manager_init()` 先建任务，再由 `get_timer_props()` 读 NVS：对每个 `valid` 槽位调用 `create_oneshot_task_timestamp()` 并回填 `timer_id`。由于时间戳是绝对时间，**重启后若已过触发时刻，任务会在下一轮轮询立刻执行**（`next_execution <= now`）；设备未完成 SNTP 对时时（系统时间接近 1970 年），所有未来时间戳都被判为“未到期”，需等对时完成后才触发。

`timer_scheduler.c` 末尾另有一份 `#ifdef EVLOOP_REPORT` 实现：用 `evloop_timer_create(g_evloop_instance, TIMER_CHECK_INTERVAL_MS, 1, ...)` 建 500 ms 周期回调，不创建 FreeRTOS 任务，并额外丢弃“超过 60 秒”的过期任务（`elt->next_execution < current_time - 60`）。该宏在本仓库未定义，实际运行的是任务模式。

---

## 六、配置项

### 6.1 宏与常量

| 宏 | 值 | 位置 | 作用 |
|----|-----|------|------|
| `TIMER_PROP_MAX_NUM` | 25 | `device_timer.h` | 设备定时器槽位数，也是持久化记录条数 |
| `MAX_TIMER_TASK_COUNT` | 25 | `timer_scheduler.h` | 调度器任务上限 |
| `TIMER_MAX_TASK_NAME_LEN` | 32 | `timer_scheduler.h` | 任务名字节数（含结尾 `'\0'`） |
| `TIMER1_PIID` | 10 | `timer_scheduler.h` | 第 1 个定时的 piid，当前无引用 |
| `TIMER_CHECK_INTERVAL_MS` | 500 | `timer_scheduler.c` | 空链表/无任务时的轮询周期，也是最长休眠时间 |
| `TIMER_DEFAULT_NAME` | `"timer"` | `device_timer.c` | 设备定时任务的任务名 |
| `EVLOOP_REPORT` | 未定义 | — | 定义后才编译 evloop 版本 |

### 6.2 Kconfig

`scheduler` 模块**没有 Kconfig 选项**，也不受厂商配置影响：`main/Kconfig.projbuild` 中没有与定时器相关的 `config`。相关但非本模块的构建项：

| 配置项 | 值 | 影响 |
|--------|-----|------|
| `CONFIG_SPIRAM` | `y` | PSRAM 可用 |
| `CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY` | `y` | 允许 `timer_s` 的栈放在 PSRAM |
| NVS 分区 | 80 KB（`partitions.csv` 的 `nvs` 行） | `timer_blob` 的存储空间 |

### 6.3 持久化键

| 项 | 值 |
|----|-----|
| 头文件宏 | `JOYINSIDE_KV_TIMER_CONFIG` |
| 键名 | `"timer_blob"`（定义在 `main/dev_info/dev_info.h`） |
| NVS 命名空间 | `"storage"`（`components/joyinside_util/joyinside_kv.c` 的 `NAMESPACE`） |
| 内容 | `timer_prop_t timer_props[25]` 的原始内存镜像 |
| 清除时机 | `system_reset()`（恢复出厂）调用 `joyinside_kv_del(JOYINSIDE_KV_TIMER_CONFIG)` |

> `main/dev_info/dev_config.h` 只有 `PUBLIC_CONFIG_REQUEST_DEFAULT_URL` 一项，与定时器无关；KV 键实际定义在 `dev_info.h`。

---

## 七、典型用法

### 7.1 由业务代码设置一个倒计时

```c
#include "device_timer.h"
#include "object_model.h"

/* 由云端/本地计算出的绝对触发时间与倒计时秒数 */
void start_countdown(uint32_t timestamp_sec, uint32_t countdown_sec)
{
    int ret = device_set_timer(SRV_TIMER_PROP_COUNTDOWN_TIMER_ID,
                               timestamp_sec,
                               countdown_sec,
                               true,   /* on_off：触发的动作 */
                               true);  /* valid：立即生效 */
    if (ret != 0) {
        joyinside_log_err("start countdown failed: %d", ret);
    }
}
```

### 7.2 读取一个定时槽位

```c
timer_prop_t *p = device_get_timer(SRV_TIMER_PROP_TIMER_1_ID);  /* piid = 10 */
if (p) {
    joyinside_log_info("timer1: ts=%lu, countdown=%lu, valid=%d, on_off=%d",
                       p->timestamp_sec, p->countdown_sec, p->valid, p->on_off);
}
```

### 7.3 直接使用调度器创建一次性延时任务

```c
#include "timer_scheduler.h"

static int g_flag;
static void on_timeout(void *user_data) { *(int *)user_data = 1; }

void arm_one_shot(void)
{
    timer_task_t *t = create_oneshot_task_delay("demo", 5, on_timeout, &g_flag);
    if (!t) {
        joyinside_log_err("create one shot failed");
        return;
    }
    joyinside_log_info("one shot id=%lu", t->id);
    /* 取消：delete_oneshot_task(t->id); */
}
```

前提是 `timer_manager_init()` 已成功执行（正常启动流程由 `device_timer_init()` 完成）。清空全部定时用 `timer_props_reset()`，注意它不会摘除已建任务（见第八节第 3 条）。

---

## 八、注意事项与边界条件

1. **回调在持有互斥量的上下文中执行**。`timer_scheduler_task()` 先 `xSemaphoreTake(timer_mutex, portMAX_DELAY)`，再在持锁状态下调用 `task.callback`。`delete_oneshot_task()`、`create_oneshot_task_*()` 内部同样要取这把**非递归**互斥量，因此在回调里创建/删除任务会**自死锁**。`device_timer_cb()` 刻意只改字段、只落盘，不碰链表，正是为此。
2. **回调里不要长时间阻塞**。阻塞会拖住整条链表（其他任务到期也无法执行），并让 UART 通知与属性上报延后。需要耗时操作时应投递到其他任务。
3. **`timer_props_reset()` 不摘除已建任务**。它只删 NVS 键并 `memset` 数组，调度器中仍存在指向这些数组元素的 `user_data` 与对应任务；任务到期后会以全 0 的槽位触发一次回调（`piid = 0`、`on_off = false`），并向云端上报 `siid = 6, piid = 0` 的无效属性。清空后如需彻底停止，应逐个 `delete_oneshot_task(timer_id)`。另外 `timer_id` **不持久化**：恢复时新分配的 ID 只写内存，NVS 里仍是上次运行的旧 ID，故“按 ID 删除”只在本轮运行内可靠。
4. **任务名不能超长**。`create_oneshot_task_*()` 对 `name` 长度 `>= 32` 直接返回 `NULL`；设备定时器统一用 `"timer"`。
5. **时间回跳/前跳**。基准是 `time()`，SNTP 校时（`components/wifi_manager` 连接后调用 `ntp_init()`，时区固定 `CST-8`）若把时间往前拨，已过期任务会在下一轮集中触发；往后拨则会推迟。`next_execution` 是 `uint32_t`，与 64 位 `time_t` 比较时被提升，2038 年问题不存在，但 2106 年会回绕。
6. **两个上限完全相等**。24 个定时 + 1 个倒计时恰好占满 `MAX_TIMER_TASK_COUNT = 25`；任何额外的手工 `create_oneshot_task_*()` 都会挤掉第 25 个设备定时（创建失败返回 `NULL`，`device_set_timer()` 返回 `-1`）。
7. **数组越界风险在调用方**。`device_set_timer()` 对 `piid` 不做范围校验：传入 `piid` 小于 10 或大于 33（且不等于 100）时，`index = piid - 10` 会变成负数下标写入 `timer_props[]`。业务侧应只通过 `service_timer_write()` 已校验的 10～33 / 100 传入。
8. **`device_get_timer()` 的边界**：`piid` 在 10～33 返回对应槽位，`piid == 100` 返回最后一个槽位，其余返回 `NULL`；`service_timer_read()` 对 `NULL` 返回 `status = -1` / `"timer get failed"`。
9. **首次上电会打印一条错误日志**：NVS 无 `timer_blob` 时 `device_timer_init()` 返回 NVS 的 `NOT_FOUND` 错误码，`main.c` 不检查返回值，属正常现象。
10. **evloop 接口不可链接**：头文件无条件声明了 `timer_manager_init_evloop()` / `timer_manager_stop_evloop()`，但实现位于 `#ifdef EVLOOP_REPORT` 内且该宏未开启，直接调用会在链接阶段报未定义符号。

---

## 相关文档

- [main 模块 API](main.md)
- [API 参考](api-reference.md)
- [Components 模块 API](components.md)
- [工具库（joyinside_timer / joyinside_kv）](util.md)
- [UART 协议（0x0109 定时开关）](uart-protocol.md)
- [闹钟与 esp_cron](cron-alarm.md)
- [日志组件](log.md)
- [快速开始](quick-start.md)

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
