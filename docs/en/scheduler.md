# Timers and Scheduler (scheduler)

> English | [简体中文](../scheduler.md)

`main/scheduler/` is the "time" infrastructure of the JoyInside firmware: half of it is the **device timer** (the 24 timers + 1 countdown that face the cloud property model, with NVS persistence), and the other half is a **generic one-shot task scheduler** (a doubly linked list sorted ascending by expiration time plus one FreeRTOS polling task). Following the source code, this document explains the data structures, initialization, APIs, runtime flows and edge cases item by item.

---

## 1. Overview

| Capability | Implementation files | Users |
|------|----------|--------|
| Device timer / countdown | `device_timer.c`, `device_timer.h` | `main/xiot_cloud/module_spec.c` (cloud property read/write) |
| Timer task scheduler | `timer_scheduler.c`, `timer_scheduler.h` | `device_timer.c` |
| Linked-list macros | `utlist.h` (copy of a uthash subset, BSD-1-Clause) | Scheduler and `prox_wakeup_udp_dev.c` |

Design highlights:

1. **Only one list and one task**. All timer tasks hang off `g_timer_manager.head`, sorted ascending by `next_execution`; each round the `timer_s` task only processes the nodes that are "already due", and then sleeps until either the "next expiration point" or 500 ms, whichever is smaller.
2. **The only task type for now is one-shot (`TIMER_TYPE_ONESHOT`)**. The enum reserves periodic, weekly and monthly types, but `calculate_next_execution()` implements only `TIMER_TYPE_ONESHOT` and returns 0 for the rest.
3. **The time base is the wall clock**. The scheduler uses `time()` to get seconds instead of ticks; it therefore depends on SNTP time synchronization (see the network flow in [Quick start](quick-start.md)), and time jumps affect the trigger instants.
4. **The 25 device timer slots map one-to-one to the scheduler's 25-task limit**: 24 ordinary timers (piid 10–33) + 1 countdown (piid 100) create at most 25 tasks, exactly equal to `MAX_TIMER_TASK_COUNT`.
5. **`timer_props[]` is a resident static array**. The `user_data` of the task callback points directly at an array element; this is also how "timers survive a reboot" is implemented (re-read NVS, rebuild tasks).

---

## 2. Directory Structure and Data Structures

```text
main/scheduler/
├── device_timer.c        # device timer: NVS persistence, cloud property reporting, UART notification
├── device_timer.h        # timer_prop_t and 6 public functions
├── timer_scheduler.c     # scheduler: list management, polling task, one-shot task create/delete
├── timer_scheduler.h     # task/node structures and public functions
└── utlist.h              # copy of utlist.h from uthash 2.3.0 (macro-based linked-list library)
```

### 2.1 `timer_prop_t`

Defined in `device_timer.h`, it is the **only persisted** structure:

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

| Field | Meaning |
|------|------|
| `timestamp_sec` | Absolute trigger time of the timer (Unix seconds, delivered by the cloud) |
| `countdown_sec` | Total countdown seconds, used only by the countdown slot; **not involved in local timing**, only for reporting and persistence |
| `timer_id` | Task ID assigned by the scheduler (`next_task_id`, starting at 1); 0 means no task currently |
| `piid` | Property model ID of the property corresponding to this slot |
| `on_off` | Switch action to execute on trigger (payload sent to the MCU) |
| `valid` | Whether it is valid; set to `false` on trigger and written back to NVS |
| `is_countdown` | Whether this is the countdown slot (decides whether 3 or 4 sub-properties are reported) |

Slot-to-piid mapping (defined in `main/xiot_cloud/object_model.h`):

| Slot index | piid | Description |
|----------|------|------|
| 0–23 | 10–33 | `SRV_TIMER_PROP_TIMER_1_ID`–`SRV_TIMER_PROP_TIMER_24_ID`, 24 timers in total |
| 24 | 100 | `SRV_TIMER_PROP_COUNTDOWN_TIMER_ID`, dedicated to the countdown |

The countdown always occupies the last slot (`TIMER_PROP_MAX_NUM - 1`), while ordinary timers are addressed directly by `piid - SRV_TIMER_PROP_TIMER_1_ID`.

### 2.2 Scheduler Data Structures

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
    uint32_t last_executed;         // last execution time
    uint32_t next_execution;        // next execution time
    uint16_t execution_count;       // execution count statistics
    struct timer_task_node *prev;
    struct timer_task_node *next;
} timer_task_node_t;
```

The manager is a private structure inside `timer_scheduler.c` and is not exposed:

```c
typedef struct {
    timer_task_node_t *head;
    uint32_t task_count;
    uint32_t next_task_id;
    bool initialized;
} timer_manager_t;
```

`next_task_id` starts at 1, and task creation does `new_node->task.id = g_timer_manager.next_task_id++`. `execution_count` is a `uint16_t` and wraps around after 65535.

### 2.3 List Invariants

- The list is a **doubly linked list** (with `prev`/`next`), maintained with the `DL_*` macros: `DL_FOREACH_SAFE`, `DL_DELETE`, `DL_PREPEND_ELEM`, `DL_APPEND`.
- **Ascending order**: the node with the smaller `next_execution` comes first; when equal, the new task is inserted before the old one. `head` is therefore always the task that expires first.
- When a new task is inserted, the list is walked from the head to find the first node with `new_node->next_execution <= elt->next_execution`, and the new node is inserted before it with `DL_PREPEND_ELEM`; if none is found, `DL_APPEND` puts it at the tail.
- After a task executes, if it is `TIMER_TYPE_ONESHOT` it is removed directly with `DL_DELETE` + `free`; for other types `calculate_next_execution()` returns 0, which is treated as "immediately due" and rescheduled repeatedly — the public APIs create only ONESHOT tasks, so this branch is not reached today.
- All list operations are performed under the protection of `timer_mutex` (created by `xSemaphoreCreateMutex()`).

### 2.4 Origin and License of `utlist.h`

`main/scheduler/utlist.h` is a byte-for-byte copy of `utlist.h` from the uthash distribution (identical in content to `components/uthash/include/utlist.h`), with the version macro `UTLIST_VERSION 2.3.0`:

```c
/*
Copyright (c) 2007-2022, Troy D. Hanson  https://troydhanson.github.io/uthash/
All rights reserved.
...
*/
```

- License: **BSD-1-Clause**, full text in `LICENSES/BSD-1-Clause.txt`; the upstream attribution and disclaimer are kept in the file header.
- Upstream project: uthash (https://troydhanson.github.io/uthash/).
- Why keep a separate copy: the `INCLUDE_DIRS` of the `main` component include `./scheduler`, so this file can be found by `#include "utlist.h"` within the component without depending on the include path of `components/uthash`; both files have the same content and must be kept in sync when upgrading.
- Only the singly/doubly linked list macros are used; `CDL_*` (circular list) and part of the `LL_*` macros are not used by the scheduler, while `prox_wakeup_udp_dev.c` uses `LL_APPEND`/`LL_FOREACH_SAFE`/`LL_DELETE`/`LL_COUNT`.

---

## 3. Initialization Order

In the `run_mode == 0` (normal full-device mode) branch, `app_main()` initializes in a fixed order (excerpted from `main/main.c`):

```c
audio_init(0);
wifi_manager_init();
device_timer_init();
cron_alarm_init();
joyinside_book_init();
set_default_vol();
joyinside_timer_create("global_timer", 3000, global_timer, NULL);
```

`device_timer_init()` itself only does two steps:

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

1. **`timer_manager_init()`**: if `g_timer_manager.initialized` is already true it returns `ESP_FAIL` (**not idempotent**); creates the mutex; sets `head = NULL`, `task_count = 0`, `next_task_id = 1`; finally creates the `timer_s` task:

   ```c
   xTaskCreatePinnedToCoreWithCaps(timer_scheduler_task, "timer_s",
           4 * 1024, NULL, 5, NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM)
   ```

   That is, task name `timer_s`, stack 4 KB, priority 5, no core affinity, **stack allocated in PSRAM** (requires `CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY=y`, already enabled in `sdkconfig.defaults`).

2. **`get_timer_props()`**: reads `timer_blob` from the KV (a raw structure array of 25 × `sizeof(timer_prop_t)`). On success it walks the 25 slots and, for slots with `valid == true`, calls `create_oneshot_task_timestamp(TIMER_DEFAULT_NAME, timer_props[i].timestamp_sec, device_timer_cb, &timer_props[i])`, writing the returned task ID back into `timer_id`. **Note that NVS is not written back here**; `timer_id` is updated in memory only.

3. On first power-up (no `timer_blob` in NVS), `joyinside_kv_get()` returns an error, `get_timer_props()` zeroes the array and returns that error, `device_timer_init()` returns a non-`ESP_OK` value, and because `main.c` does not check the return value, only a `get timer props failed` log line is printed.

---

## 4. Public APIs

> Signatures follow the header files and are reproduced verbatim.

### 4.1 `device_timer.h`

| Function | Description | Return value |
|------|------|--------|
| `esp_err_t device_timer_init(void)` | Initialize the scheduler and restore timers from NVS | `ESP_OK` / `ESP_FAIL` / NVS error code |
| `int device_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid)` | Write/update a timer or countdown slot and rebuild the task | `0` on success, `-1` if task creation fails |
| `timer_prop_t *device_get_timer(uint32_t piid)` | Get a slot by piid | Slot pointer; `NULL` for an unsupported piid |
| `int set_timer_props(void)` | Write the whole `timer_props[]` block to the KV | Return value of `joyinside_kv_set()` |
| `int get_timer_props(void)` | Read from the KV and rebuild the tasks | Return value of `joyinside_kv_get()` |
| `int timer_props_reset(void)` | Delete `timer_blob` from the KV and clear the array | Return value of `joyinside_kv_del()` |

### 4.2 `timer_scheduler.h`

| Function | Description | Return value |
|------|------|--------|
| `esp_err_t timer_manager_init(void)` | Initialize the mutex and the list and create the `timer_s` task | `ESP_OK` / `ESP_FAIL` |
| `timer_task_t *create_oneshot_task_delay(const char *name, uint32_t delay_seconds, timer_scheduler_callback timer_cb, void *user_data)` | Create a one-shot task from "current time + delay" | Task pointer; `NULL` on failure |
| `timer_task_t *create_oneshot_task_timestamp(const char *name, uint32_t timestamp, timer_scheduler_callback timer_cb, void *user_data)` | Create a one-shot task from an absolute timestamp | Task pointer; `NULL` on failure |
| `int delete_oneshot_task(uint32_t id)` | Delete by task ID | Always `0` (not found also counts as success) |
| `void timer_scheduler_task(void *arg)` | Scheduler main loop (created internally by `timer_manager_init()`, usually not called directly) | None |
| `esp_err_t timer_manager_init_evloop(void)` | Drive scheduling with the global evloop timer (requires `EVLOOP_REPORT` to be defined) | `ESP_OK` / `ESP_FAIL` |
| `esp_err_t timer_manager_stop_evloop(void)` | Stop the evloop mode | `ESP_OK` |

Constraints (from the checks in `create_timer_task()`, which is itself not exported):

- `name` must not be `NULL`, must have non-zero length and must not be `>= TIMER_MAX_TASK_NAME_LEN` (32);
- the callback must not be `NULL`;
- creation fails when `task_count >= MAX_TIMER_TASK_COUNT` (25);
- an over-long name is not truncated but rejected outright; when writing the node, `strncpy` is used and `'\0'` is forced.

### 4.3 Non-public and Conditionally Compiled Symbols

| Symbol | Location | Description |
|------|------|------|
| `create_timer_task()` | `timer_scheduler.c` | The only node-creation implementation; not declared in the header |
| `task_compare()` | `timer_scheduler.c` | Comparator, **currently has no call sites** (the list is ordered by insertion) |
| `timer_manager_init_evloop()` / `timer_manager_stop_evloop()` | Declared unconditionally in the header, implementation wrapped in `#ifdef EVLOOP_REPORT` | That macro is **never defined** in this repository, so these two symbols do not take part in linking and calling them yields a link error |

---

## 5. Runtime Flows

### 5.1 Cloud Writes a Countdown (End to End)

```mermaid
sequenceDiagram
    participant Cloud as XIoT Cloud
    participant Spec as spec_protocol.c
    participant MS as module_spec.c
    participant DT as device_timer.c
    participant KV as NVS(storage/timer_blob)
    participant Sch as timer_s(scheduler)

    Cloud->>Spec: property write siid=6 piid=100 (COMBINATION)
    Spec->>MS: service_timer_write(100, val, result)
    MS->>MS: timer_combination_write() splits out time/switch/enable/countdown
    MS->>DT: device_set_timer(100, timestamp, countdown, on_off, valid)
    DT->>Sch: delete_oneshot_task(old timer_id)
    DT->>Sch: create_oneshot_task_timestamp("timer", timestamp, device_timer_cb, &timer_props[24])
    Sch-->>DT: timer_task_t *task
    DT->>KV: set_timer_props() writes the 25 slots
    DT-->>MS: return 0
    MS-->>Cloud: result.status = 0 "OK"
```

Details of the write path:

- `service_timer_write()` only accepts `piid == 100` or `piid` within `10..33` for the combination properties; otherwise it returns `status = -1` / `"ssid not support"` (sic).
- `timer_combination_write()` splits by sub-property piid: `SRV_TIMER_PROP_TIME_ID` (1) takes `timestamp_sec`, `SRV_TIMER_PROP_SWITCH_ID` (2) takes `on_off`, `SRV_TIMER_PROP_ENABLE_ID` (3) takes `valid`, `SRV_TIMER_PROP_COUNTDOWN_ID` (4) takes `countdown_sec`. Time and countdown only accept `XIOT_PROPERTY_TYPE_INT32`, while booleans only accept `XIOT_PROPERTY_TYPE_BOOL`.
- **The countdown is not a local "now + countdown_sec"**: for piid 100, `device_set_timer()` builds the task from the cloud-delivered `timestamp` just like an ordinary timer, and `countdown_sec` is only stored and reported. The commented-out `create_oneshot_task_delay(...)` in the source confirms this.
- When `valid == false`, only the old task is deleted and the fields are updated and persisted; no new task is created.

### 5.2 Execution on Expiry

Each round of the `timer_s` task:

1. `time(&current_time)` gets the current second;
2. take the mutex; if `head`'s `next_execution > current_time`, release the mutex, `vTaskDelay(100 ms)` and continue (the case of waking up early); otherwise start walking:
   - walk in order and `break` at the first node with `next_execution > current_time` (the list is sorted, so everything after it is not yet due);
   - for nodes with `task.enable` true, call `task.callback(task.user_data)`;
   - update `last_executed`, `execution_count++`;
   - one-shot tasks: `DL_DELETE` + `free`;
3. release the mutex and compute the sleep time from `head->next_execution - current_time`: multiply by 1000 to get milliseconds, capped at 500 ms; if the list is empty, sleep 500 ms.

`device_timer_cb()` (in `device_timer.c`) does three things in the callback:

```c
uint8_t payload = (uint8_t)timer_p->on_off;
protocol_request(PROTOCOL_CMD_TIMER_SWITCH, &payload, 1, NULL);   // 0x0109, tell the MCU to execute the switch

timer_p->valid = false;
set_timer_props();                                                // immediately persist as "invalid"
```

Finally it builds a combination property report to the cloud: `siid = SRV_TIMER_ID` (6), `piid = timer_p->piid`; the countdown slot reports 4 sub-properties (time/switch/enable/countdown seconds) and an ordinary timer reports 3 (time/switch/enable). The report is done through `xcp_client_get_packet_id()` + `xiot_property_change_message_create()` + `xcp_client_send()`, with temporary memory allocated by `calloc` and freed one by one after sending.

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
    DT->>XCP: property change report siid=6 piid=piid
    Note over Sch: the one-shot task is removed and freed
```

### 5.3 Power-up Recovery and the evloop Branch

At power-up, `timer_manager_init()` creates the task first, then `get_timer_props()` reads NVS: for each `valid` slot it calls `create_oneshot_task_timestamp()` and writes back `timer_id`. Because the timestamp is absolute, **after a reboot whose trigger instant has already passed, the task executes at once in the next polling round** (`next_execution <= now`); when the device has not finished SNTP synchronization yet (system time close to 1970), all future timestamps are considered "not due" and the task only fires after time synchronization completes.

At the end of `timer_scheduler.c` there is another `#ifdef EVLOOP_REPORT` implementation: it creates a 500 ms periodic callback with `evloop_timer_create(g_evloop_instance, TIMER_CHECK_INTERVAL_MS, 1, ...)`, does not create a FreeRTOS task, and additionally drops expired tasks "older than 60 seconds" (`elt->next_execution < current_time - 60`). That macro is not defined in this repository, so the task mode is what actually runs.

---

## 6. Configuration

### 6.1 Macros and Constants

| Macro | Value | Location | Purpose |
|----|-----|------|------|
| `TIMER_PROP_MAX_NUM` | 25 | `device_timer.h` | Number of device timer slots, also the number of persisted records |
| `MAX_TIMER_TASK_COUNT` | 25 | `timer_scheduler.h` | Scheduler task limit |
| `TIMER_MAX_TASK_NAME_LEN` | 32 | `timer_scheduler.h` | Task name bytes (including the trailing `'\0'`) |
| `TIMER1_PIID` | 10 | `timer_scheduler.h` | piid of the first timer, currently unreferenced |
| `TIMER_CHECK_INTERVAL_MS` | 500 | `timer_scheduler.c` | Polling period when the list is empty/no task, also the maximum sleep time |
| `TIMER_DEFAULT_NAME` | `"timer"` | `device_timer.c` | Task name of the device timer task |
| `EVLOOP_REPORT` | undefined | — | The evloop version is compiled only when defined |

### 6.2 Kconfig

The `scheduler` module **has no Kconfig options** and is not affected by vendor configuration: there is no timer-related `config` in `main/Kconfig.projbuild`. Related build items that are not part of this module:

| Config item | Value | Impact |
|--------|-----|------|
| `CONFIG_SPIRAM` | `y` | PSRAM available |
| `CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY` | `y` | Allows the stack of `timer_s` to be placed in PSRAM |
| NVS partition | 80 KB (the `nvs` row of `partitions.csv`) | Storage space for `timer_blob` |

### 6.3 Persistence Key

| Item | Value |
|----|-----|
| Header macro | `JOYINSIDE_KV_TIMER_CONFIG` |
| Key name | `"timer_blob"` (defined in `main/dev_info/dev_info.h`) |
| NVS namespace | `"storage"` (`NAMESPACE` of `components/joyinside_util/joyinside_kv.c`) |
| Content | Raw memory image of `timer_prop_t timer_props[25]` |
| Clearing | `system_reset()` (factory reset) calls `joyinside_kv_del(JOYINSIDE_KV_TIMER_CONFIG)` |

> `main/dev_info/dev_config.h` contains only `PUBLIC_CONFIG_REQUEST_DEFAULT_URL`, which is unrelated to timers; the KV key is actually defined in `dev_info.h`.

---

## 7. Typical Usage

### 7.1 Setting a Countdown from Business Code

```c
#include "device_timer.h"
#include "object_model.h"

/* absolute trigger time and countdown seconds computed by the cloud/local side */
void start_countdown(uint32_t timestamp_sec, uint32_t countdown_sec)
{
    int ret = device_set_timer(SRV_TIMER_PROP_COUNTDOWN_TIMER_ID,
                               timestamp_sec,
                               countdown_sec,
                               true,   /* on_off: action to execute on trigger */
                               true);  /* valid: take effect immediately */
    if (ret != 0) {
        joyinside_log_err("start countdown failed: %d", ret);
    }
}
```

### 7.2 Reading a Timer Slot

```c
timer_prop_t *p = device_get_timer(SRV_TIMER_PROP_TIMER_1_ID);  /* piid = 10 */
if (p) {
    joyinside_log_info("timer1: ts=%lu, countdown=%lu, valid=%d, on_off=%d",
                       p->timestamp_sec, p->countdown_sec, p->valid, p->on_off);
}
```

### 7.3 Creating a One-shot Delayed Task Directly with the Scheduler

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
    /* cancel: delete_oneshot_task(t->id); */
}
```

The precondition is that `timer_manager_init()` has succeeded (in the normal boot flow this is done by `device_timer_init()`). To clear all timers use `timer_props_reset()`, but note that it does not remove tasks that were already created (see item 3 in Section 8).

---

## 8. Notes and Edge Cases

1. **Callbacks execute while the mutex is held**. `timer_scheduler_task()` first calls `xSemaphoreTake(timer_mutex, portMAX_DELAY)` and then invokes `task.callback` while holding the lock. `delete_oneshot_task()` and `create_oneshot_task_*()` also take this **non-recursive** mutex internally, so creating/deleting a task inside a callback **deadlocks on itself**. `device_timer_cb()` deliberately only changes fields and persists, never touching the list, precisely for this reason.
2. **Do not block for long inside a callback**. Blocking stalls the whole list (other tasks that become due cannot execute either) and delays UART notifications and property reports. Time-consuming work should be posted to another task.
3. **`timer_props_reset()` does not remove tasks that were already created**. It only deletes the NVS key and `memset`s the array, while the scheduler still holds `user_data` pointing at those array elements and the corresponding tasks; when such a task expires it fires the callback once with an all-zero slot (`piid = 0`, `on_off = false`) and reports the invalid property `siid = 6, piid = 0` to the cloud. To stop everything completely after clearing, call `delete_oneshot_task(timer_id)` for each task. In addition, `timer_id` is **not persisted**: the newly assigned ID on recovery is written to memory only, so NVS still holds the old ID from the previous run, and thus "delete by ID" is reliable only within the current run.
4. **Task names must not be over-long**. `create_oneshot_task_*()` returns `NULL` directly for a `name` length `>= 32`; the device timer always uses `"timer"`.
5. **Time jumps backwards/forwards**. The base is `time()`; if SNTP correction (`components/wifi_manager` calls `ntp_init()` after connecting, with the time zone fixed to `CST-8`) moves the time backwards, expired tasks fire together in the next round; moving it forwards delays them. `next_execution` is a `uint32_t` that is promoted when compared with the 64-bit `time_t`, so there is no year-2038 problem, but it does wrap in 2106.
6. **The two limits are exactly equal**. 24 timers + 1 countdown exactly fill `MAX_TIMER_TASK_COUNT = 25`; any additional manual `create_oneshot_task_*()` will squeeze out the 25th device timer (creation fails and returns `NULL`, and `device_set_timer()` returns `-1`).
7. **The out-of-bounds risk is on the caller side**. `device_set_timer()` does not range-check `piid`: when a `piid` smaller than 10 or larger than 33 (and not equal to 100) is passed, `index = piid - 10` becomes a negative index written into `timer_props[]`. Business code should only pass the 10–33 / 100 values already validated by `service_timer_write()`.
8. **Bounds of `device_get_timer()`**: `piid` in 10–33 returns the corresponding slot, `piid == 100` returns the last slot, and anything else returns `NULL`; `service_timer_read()` returns `status = -1` / `"timer get failed"` for `NULL`.
9. **The first power-up prints one error log**: when there is no `timer_blob` in NVS, `device_timer_init()` returns the NVS `NOT_FOUND` error code and `main.c` does not check the return value, so this is expected behavior.
10. **The evloop interface is not linkable**: the header declares `timer_manager_init_evloop()` / `timer_manager_stop_evloop()` unconditionally, but the implementation lives inside `#ifdef EVLOOP_REPORT` and that macro is off, so calling them directly reports an undefined symbol at link time.

---

## Related documents

- [main module API](main.md)
- [API reference](api-reference.md)
- [Components module API](components.md)
- [Utility library (joyinside_timer / joyinside_kv)](util.md)
- [UART protocol (0x0109 timer switch)](uart-protocol.md)
- [Alarms and esp_cron](cron-alarm.md)
- [Log module](log.md)
- [Quick start](quick-start.md)

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
