# 闹钟与 esp_cron（cron-alarm）

> [English](en/cron-alarm.md) | 简体中文

`main/cron_alarm.c` 是闹钟业务层：24 个闹钟槽位、SPIFFS 文件持久化、到点播放系统铃声或云端 TTS、触发后回写 `used` 上报云端。它把“什么时候响”完全交给 `components/esp_cron`（cron 表达式解析 + `esp_timer` 调度）。本文说明闹钟 job 的数据结构、持久化格式、公开 API、播放/停止流程，以及本地 `esp_cron` 与上游的差异。

---

## 一、概述

| 关注点 | 实现 |
|--------|------|
| 闹钟槽位 | `main/cron_alarm.c` → `alarm_t.jobs[24]`（`ALARM_JOB_MAX`） |
| 触发规则 | cron 表达式（5～7 字段，本固件主要用 7 字段） |
| 规则调度 | `components/esp_cron/esp_cron.c`，单个 `esp_timer` 单次定时器 + 工作队列 |
| 持久化 | **SPIFFS 文件** `/v/a/alarm_<index>.job`，不是 NVS |
| 播放入口 | `alarm_file_play()`（本地 MP3）/ `joyinside_cloud_text_to_speech()`（云端 TTS） |
| 云端物模型 | `siid = SRV_ALARM_ID`（147），属性块 `piid = 10..33` |

闹钟与“设备定时器”（[定时器与调度器](scheduler.md)）是两套独立机制：设备定时器面向 `siid = 6` 的定时/倒计时属性、以绝对时间戳触发；闹钟面向 `siid = 147`、以 cron 表达式周期触发。两者都持久化，但定时器存 NVS 的 `timer_blob`，闹钟存 SPIFFS 文件。

---

## 二、目录结构与数据结构

```text
main/
├── cron_alarm.c            # 闹钟业务：24 槽位、文件持久化、触发播放
└── cron_alarm.h            # 闹钟公开 API
components/esp_cron/        # 本地维护的 esp_cron（Apache-2.0，上游 bubao/esp_cron v0.0.7）
├── esp_cron.c              # 调度实现（esp_timer + FreeRTOS 任务/队列）
├── include/esp_cron.h      # 只做 #include "cron.h"
├── include/cron.h          # cron_job 结构体与公开函数
├── library/ccronexpr/      # 表达式解析（staticlibs/ccronexpr）
├── library/jobs/           # 按 next_execution 排序的链表
├── Kconfig                 # ESP_CRON_ENABLE（默认 y）
└── MODIFICATIONS.md        # 相对上游的修改说明
```

### 2.1 闹钟 job

```c
#define ARALRM_JOB_FILE_DIR "/v/a"
#define ALARM_JOB_MAX 24
#define ALARM_SCHEDULE_MAX 32

#define ALARM_SYSTEM_VOICE "/v/a/alarm.mp3"

typedef enum {
    ALARM_PLAY_MODE_SYSTEM_RINGTONE = 0,
    ALARM_PLAY_MODE_VOICE_REMINDER,
}alarm_play_mode_t;

typedef enum {
    ALARM_TIME_MODE_FIXED = 1,
    ALARM_TIME_MODE_INTERVAL = 2,
}alarm_time_mode_t;

typedef struct alarm_job {
    int index;
    cron_job *cron;
    char schedule[ALARM_SCHEDULE_MAX];
    bool enable;
    bool used;
    alarm_play_mode_t play_mode;
    alarm_time_mode_t time_mode;
    int _alarm_text_len;
    char *_alarm_text;
}alarm_job_t;

typedef struct _alarm {
    alarm_job_t jobs[ALARM_JOB_MAX];
    bool play_flag;
}alarm_t;
```

| 字段 | 说明 |
|------|------|
| `index` | 0～23，等于云端 `piid - SRV_ALARM_PROP_ALARM_1_ID` |
| `cron` | `esp_cron` 的 job 句柄；`enable == false` 时本应为 `NULL`（实际见第八节第 3 条） |
| `schedule` | cron 表达式，最长 31 字符（`ALARM_SCHEDULE_MAX - 1`） |
| `enable` | 是否启用；仅启用时创建 cron job |
| `used` | 是否已触发过；首次触发后置 `true` 并上报 |
| `play_mode` | `0` 系统铃声、`1` 语音提醒（云端 TTS） |
| `time_mode` | `1` 固定时间、`2` 间隔，仅上报，不改变调度行为 |
| `_alarm_text` | 语音提醒文本，PSRAM 分配，长度由 `_alarm_text_len` 记录 |

`_g_alarm` 是全局唯一实例，`cron_alarm_init()` 中从 PSRAM 分配；所有 getter 在 `_g_alarm == NULL` 时返回 0/NULL。

### 2.2 文件持久化格式

每个槽位一个文件 `/v/a/alarm_<index>.job`，二进制顺序写入，**无魔数、无版本号**：

| 顺序 | 内容 | 长度 |
|------|------|------|
| 1 | `schedule` 数组 | 32 字节（定长，含未用字节） |
| 2 | `enable` | `sizeof(bool)` |
| 3 | `used` | `sizeof(bool)` |
| 4 | `play_mode` | `sizeof(alarm_play_mode_t)`（枚举，4 字节） |
| 5 | `time_mode` | `sizeof(alarm_time_mode_t)`（枚举，4 字节） |
| 6 | `_alarm_text_len` | `sizeof(int)` |
| 7 | `_alarm_text` | `_alarm_text_len` 字节（仅当 `> 0`） |

因此该文件格式与编译器 ABI（`bool`/枚举宽度）绑定，跨工具链不兼容；升级固件后若字段布局变化，旧文件会被读成乱值。文件由 `write_spec_job()` 以 `"wb+"` 整文件重写、`read_spec_job()` 以 `"rb+"` 逐字段读回。

### 2.3 esp_cron 的 job

```c
struct cron_job_struct
{
  void (* callback)(cron_job *);
  cron_expr expression;
  void * data;
  int id;
  void * load;
  time_t next_execution;
  time_t last_triggered_sec; // 新增：防抖用，记录上次触发的秒
};
```

`load` 指向 `expression` 自身，`cron_job_has_loaded()` 用 `job->load == &(job->expression)` 判断表达式是否解析成功。`last_triggered_sec` 是本仓库新增的防抖字段。

### 2.4 云端物模型映射

`main/xiot_cloud/object_model.h`：

```c
enum { /* ... */ SRV_ALARM_ID = 147, /* ... */ };
#define SRV_ALARM_PROP_COUNT    24
enum {
    SRV_ALARM_PROP_CRON_ID = 1,
    SRV_ALARM_PROP_ALARM_TEXT_ID,      // 2
    SRV_ALARM_PROP_ENABLE_ID,          // 3
    SRV_ALARM_PROP_PLAY_MODE_ID,       // 4
    SRV_ALARM_PROP_TIME_MODE_ID,       // 5
    SRV_ALARM_PROP_USED_ID,            // 6
    SRV_ALARM_PROP_ALARM_1_ID = 10,    // ... 直到 ALARM_24 = 33
};
```

每个 `piid = 10 + index` 是一个 **COMBINATION** 属性，包含上述 6 个子属性（`ALARM_COMBIN_PROP_COUNT`）。云端写入由 `service_alarm_write()` 拆包后调用 `cron_alarm_job_modify()`；云端读取由 `service_alarm_read()` / `service_alarm_notify()` 组装，数据源是 `alarm_job_get_*()` 系列 getter。

---

## 三、初始化顺序

`app_main()` 在 `run_mode == 0` 分支中，`device_timer_init()` 之后调用 `cron_alarm_init()`：

```c
audio_init(0);
wifi_manager_init();
device_timer_init();
cron_alarm_init();          /* 本文主角 */
joyinside_book_init();
```

`cron_alarm_init()` 的步骤：

1. `stat("/v/a")`；若存在但不是目录，先 `unlink()`；仍不存在则 `mkdir("/v/a", 0755)`。目录在 SPIFFS 上，`/v` 由 `flash_mount_init()` 用分区 `voice` 挂载（`main/main.c`）。
2. `heap_caps_malloc(sizeof(alarm_t), MALLOC_CAP_SPIRAM)` 分配全局实例并清零，`play_flag = false`。
3. 循环 `i = 0..23`：设 `jobs[i].index = i`，`read_spec_job(i, &jobs[i])` 读文件；文件不存在时 `read_spec_job()` 返回 `JOYINSIDE_ERR_STORAGE` 并把该 job 清零、`enable = false`。
4. 对每个槽位调用 `___alarm_job_cron_option(i)`：`enable == true` 且尚未创建时执行 `cron_job_create(schedule, cron_job_trigger_callback, &jobs[i])`（空串或非法表达式会创建失败并打日志）。
5. `cron_start()`：创建工作队列（深度 10）、`cron_worker` 任务（4 KB 栈，优先级 `tskIDLE_PRIORITY + 2`）、名为 `cron_timer` 的 `esp_timer`，并对最早到期的 job 启动单次定时。

`cron_alarm_deinit()` 调 `cron_stop()`（内部也会 `cron_job_clear_all()`）后再 `cron_job_clear_all()`，并释放各槽位的 `_alarm_text`；**不释放 `_g_alarm` 本身**，也不删除 `.job` 文件。恢复出厂由 `system_reset()` 调用 `cron_alarm_file_remove_all()` 逐个 `unlink()`，随后重启。

---

## 四、公开 API

### 4.1 `main/cron_alarm.h`

| 函数 | 说明 |
|------|------|
| `char *alarm_job_get_schedule(int job_index)` | 取 cron 表达式字符串 |
| `bool alarm_job_get_enable(int job_index)` | 取启用状态 |
| `char *alarm_job_get_text(int job_index)` | 取语音提醒文本 |
| `bool alarm_job_get_used(int job_index)` | 取“是否已触发” |
| `int alarm_job_get_mode(int job_index)` | 取 `time_mode` |
| `int alarm_job_get_play_mode(int job_index)` | 取 `play_mode` |
| `void alarm_play_stop()` | 请求停止铃声播放（仅清标志位） |
| `joyinside_err_t cron_alarm_job_modify(int index, char *schedule, bool enable, bool used, uint8_t play_mode, uint8_t alarm_mode, int _alarm_text_len, char *_alarm_text)` | 新增/修改/删除一个闹钟（核心写接口） |
| `joyinside_err_t cron_alarm_init()` | 初始化闹钟模块 |
| `joyinside_err_t cron_alarm_deinit()` | 停止调度并释放文本缓冲 |
| `joyinside_err_t cron_alarm_file_remove_all()` | 删除全部 `/v/a/alarm_*.job` |

> 头文件中第 8 个参数名为 `alarm_mode`，实现中同名参数写为 `time_mode`；类型与位置一致，不影响调用。

`cron_alarm_job_modify()` 的行为：

- `index` 越界（`>= 24` 或 `< 0`）→ `JOYINSIDE_ERR_INVALID_ARG`；
- `enable == true` 且 `schedule == NULL` → `JOYINSIDE_ERR_INVALID_ARG`；
- 先 `memset` 再 `strncpy` 覆盖 `schedule`（最多 32 字节），随后覆盖 `enable/used/play_mode/time_mode`；
- 旧 `_alarm_text` 先 `heap_caps_free()`，`_alarm_text_len > 0 && _alarm_text != NULL` 时按 `len + 1` 重新申请并复制；
- 调 `___alarm_job_cron_option()` 增删 cron job；失败则直接返回，**不写文件**；
- 最后 `write_spec_job()` 落盘，失败仅打日志并返回错误码。

### 4.2 `components/esp_cron/include/cron.h`（本模块用到的部分）

| 函数 | 说明 |
|------|------|
| `cron_job * cron_job_create(const char * schedule,cron_job_callback callback, void * data)` | 解析表达式、插入到期链表，必要时启动定时器 |
| `int cron_job_destroy(cron_job * job)` | 从链上摘除并释放 |
| `int cron_job_clear_all()` | 清空所有 job |
| `int cron_start()` | 启动调度（队列 + 任务 + `esp_timer`） |
| `int cron_stop()` | 停止调度并清空 job |

完整 API（`cron_job_schedule`、`cron_job_unschedule`、`cron_job_load_expression`、`cron_job_has_loaded`、`cron_job_seconds_until_next_execution`、`cron_schedule_task`）见 [Components 模块 API](components.md) 的 esp_cron 章节，本文不重复。

---

## 五、运行时流程

### 5.1 云端下发闹钟

```mermaid
sequenceDiagram
    participant Cloud as XIoT 云端
    participant Spec as spec_protocol.c
    participant MS as module_spec.c
    participant CA as cron_alarm.c
    participant EC as esp_cron
    participant FS as SPIFFS(/v/a)

    Cloud->>Spec: 属性写 siid=147 piid=10+index (COMBINATION)
    Spec->>MS: service_alarm_write(piid, val, result)
    MS->>MS: 拆 cron/text/enable/play_mode/time_mode/used
    MS->>CA: cron_alarm_job_modify(index, schedule, enable, used, play_mode, time_mode, len, text)
    CA->>EC: ___alarm_job_cron_option() → cron_job_create()/cron_job_destroy()
    alt cron 创建成功
        CA->>FS: write_spec_job() 整文件重写
        CA-->>MS: JOYINSIDE_ERR_OK
    else 表达式非法
        CA-->>MS: JOYINSIDE_ERR_FAIL（result.status = -1 "cron illegal expression"）
    end
```

`service_alarm_write()` 只接受 `piid` 在 `10..33` 的组合属性；`schedule` 取 `SRV_ALARM_PROP_CRON_ID`、文本取 `SRV_ALARM_PROP_ALARM_TEXT_ID`、`enable`/`used` 取布尔、`play_mode`/`time_mode` 取整数。

### 5.2 到点触发与播放

`esp_cron` 的 `timer_cb()` 到期后把 job 指针投入队列，`cron_worker` 取出后为每个 job 创建一个 4 KB 栈的 `job_runner` 任务（优先级 `tskIDLE_PRIORITY + 1`），在任务中调用 `cron_job_trigger_callback()`：

```mermaid
sequenceDiagram
    participant ET as esp_timer(cron_timer)
    participant W as cron_worker
    participant R as job_runner
    participant CA as cron_job_trigger_callback
    participant Audio as app_audio_play / TTS
    participant Cloud as XIoT 云端

    ET->>W: timer_cb() 入队到期 job
    W->>R: xTaskCreate(job_runner)
    R->>CA: callback(cron_job*)
    alt play_mode = 0 系统铃声
        CA->>Audio: audio_chat_exit(-1) + alarm_file_play()
    else play_mode = 1 语音提醒
        CA->>Cloud: 已连接 → text_to_speech；未连接 → connect 后最多等 10 s
    end
    CA->>Cloud: used=false 时置 true 并写文件
    CA->>Cloud: service_alarm_change(1, piid=10+index)
```

播放细节：

- **系统铃声**：`alarm_file_play()` 以 `"r"` 打开 `/v/a/alarm.mp3`，从 PSRAM 分配 512 字节缓冲（`PLAY_BUF_SIZE`），`fread` 一次后调用 `app_audio_play(buf, ret)`，随后直接 `return`。也就是说**只送出第一块 512 字节**，且该路径不会执行到 `fclose`/`free`（见第八节）。
- **语音提醒**：若 `joyinside_cloud_is_connected()` 为真，先 `audio_chat_exit(-1)` 停止当前对话，再用 `_alarm_text` 调 `joyinside_cloud_text_to_speech()`；文本为空则走 `default_alarm_remind()`（拼接当前系统时间后 TTS）。若未连接，则 `joyinside_cloud_connect()`，随后以 500 ms 为步长轮询最长 10 秒（`WAIT_MAX_MS`、`WAIT_ONCE_MS`），连上后直接发 TTS（该路径不再调用 `audio_chat_exit()`）。
- 触发后若 `used == false`，置 `true`、`write_spec_job()` 落盘，并 `service_alarm_change(1, &piid)` 把该闹钟的 `used` 上报云端（`piid = index + 10`）。

### 5.3 周期重排与防抖

`timer_cb()` 取出所有 `next_execution <= now` 的 job（单批最多 16 个，见 `due_jobs[16]`）：同一秒内重复到期的（`last_triggered_sec == now_sec`）**只重排不入队**；其余入队执行。循环结束后对所有到期 job 统一 `cron_job_schedule_nosched()`，即 `next_execution = cron_next(&expression, now)` 后插回链表。若 `cron_next()` 返回 `CRON_INVALID_INSTANT`（或任何不晚于 `now` 的时间），说明表达式已无未来触发点（典型是一次性 7 位表达式的固定年份已过），该 job 会被直接摘除、不再插回链表；`cron_job_schedule()` 对这种表达式返回 `-2`。最后 `schedule_next_timer()` 只启动一次 `esp_timer`，延时取 `(最早到期 - now) * 1000000` 微秒，下限 `MIN_DELAY_US`（1000 µs）。

---

## 六、配置项

### 6.1 宏与常量

| 宏 | 值 | 位置 | 作用 |
|----|-----|------|------|
| `ARALRM_JOB_FILE_DIR` | `"/v/a"` | `cron_alarm.c` | 闹钟文件目录（SPIFFS 挂载点 `/v`） |
| `ALARM_JOB_MAX` | 24 | `cron_alarm.c` | 闹钟槽位数 |
| `ALARM_SCHEDULE_MAX` | 32 | `cron_alarm.c` | cron 表达式缓冲长度（可用 31 字符） |
| `ALARM_SYSTEM_VOICE` | `"/v/a/alarm.mp3"` | `cron_alarm.c` | 系统铃声文件 |
| `PLAY_BUF_SIZE` | 512 | `cron_alarm.c` | 铃声读取缓冲字节数 |
| `WAIT_MAX_MS` | `10*1000` | `cron_alarm.c` | 触发时等待云连接的上限 |
| `WAIT_ONCE_MS` | 500 | `cron_alarm.c` | 等待云连接的轮询步长 |
| `MIN_DELAY_US` | 1000 | `esp_cron.c` | `esp_timer` 最小延时（1 ms） |
| `CRON_USE_LOCAL_TIME` | 定义 | `esp_cron/CMakeLists.txt` | 表达式按本地时区解释（`target_compile_definitions(... PRIVATE)`） |

队列与任务参数：`state.task_queue = xQueueCreate(10, sizeof(cron_job*))`；`cron_worker` 任务栈 4096、优先级 `tskIDLE_PRIORITY + 2`；`job_runner` 栈 4096、优先级 `tskIDLE_PRIORITY + 1`；`esp_timer` 名为 `"cron_timer"`。

### 6.2 Kconfig

| 选项 | 默认 | 说明 |
|------|------|------|
| `CONFIG_ESP_CRON_ENABLE` | `y` | `components/esp_cron/Kconfig` 声明，`sdkconfig.defaults` 中为 `CONFIG_ESP_CRON_ENABLE=y` |

该选项目前**只出现在 Kconfig 与 sdkconfig 中**，`components/esp_cron/CMakeLists.txt` 没有按它做条件编译——组件始终参与构建。闹钟业务本身没有独立 Kconfig，也不随厂商选择变化（所有厂商都编译 `cron_alarm.c`）。

### 6.3 持久化位置（非 NVS）

| 项 | 值 |
|----|-----|
| 目录 | `/v/a`（SPIFFS，分区 `voice`，3 MB，`partitions.csv`） |
| 文件 | `alarm_0.job` … `alarm_23.job` |
| 铃声 | `/v/a/alarm.mp3` |
| 清除 | `cron_alarm_file_remove_all()`，由恢复出厂流程调用 |

> 闹钟**没有** NVS 键：`main/dev_info/dev_info.h` 里只有定时器的 `JOYINSIDE_KV_TIMER_CONFIG "timer_blob"`，`main/dev_info/dev_config.h` 仅有 `PUBLIC_CONFIG_REQUEST_DEFAULT_URL`，两者都不涉及闹钟。排查“闹钟丢配置”时应检查 `/v` 分区与文件，而不是 NVS。

### 6.4 cron 表达式（5～7 字段）

`ccronexpr` 接受 5～7 个字段，字段顺序为：

```text
┌──────────── 秒 (0-59)
│ ┌────────── 分 (0-59)
│ │ ┌──────── 时 (0-23)
│ │ │ ┌────── 日 (1-31)
│ │ │ │ ┌──── 月 (1-12)
│ │ │ │ │ ┌── 星期 (0-6，7 也当周日)
│ │ │ │ │ │ ┌ 年 (1970-2200)
* * * * * * *
```

- 5 字段：秒固定为 0；6 字段：年份不限制（内部置哨兵位）；7 字段：显式指定年份（固定年份等价于一次性任务，触发后 `cron_next()` 返回 `CRON_INVALID_INSTANT`，该 job 会被移出调度）。
- 支持 `*`、列表 `,`、区间 `-`、步长 `/`、`L`（当月最后一天）、`W`（最近工作日）、`#`（第几个星期几）；`?` 与 `*` 等价（填满该字段）。
- 预定义：`@yearly`/`@annually`、`@monthly`、`@weekly`、`@daily`/`@midnight`、`@hourly`、`@minutely`、`@secondly`；`@reboot` 未实现（解析报错）。
- `cron_next()` 最多向后搜索 4 年（`CRON_MAX_YEARS_DIFF`），超出返回 `CRON_INVALID_INSTANT`（`(time_t)-1`）。

常用 7 字段示例：

| 表达式 | 含义 |
|--------|------|
| `0 30 7 * * * *` | 每天 07:30:00 |
| `0 0 8 * * 1-5 *` | 周一至周五 08:00:00 |
| `0 */15 * * * * *` | 每 15 分钟的第 0 秒 |
| `0 0 22 * * 0 *` | 每周日 22:00:00 |
| `0 0 9 1 * * 2027` | 2027 年 1 月 1 日 09:00:00 |
| `0 0 12 L * * *` | 每月最后一天 12:00:00 |

### 6.5 与上游 `esp_cron` 的差异

依据 `components/esp_cron/MODIFICATIONS.md`：

| 项 | 上游 | 本仓库 |
|----|------|--------|
| 获取方式 | ESP-IDF Component Registry | 随仓库分发（`components/esp_cron/`），可离线构建、版本固定 |
| 表达式字段 | 5/6 字段 | 扩展为 5～7 字段（新增年字段），旧写法保持兼容 |
| 构建 | 组件注册表构建 | `CMakeLists.txt` 适配 IDF 组件模型，定义 `CRON_USE_LOCAL_TIME`、依赖 `esp_timer` |
| 许可 | Apache-2.0 | 不变；修改文件头带 “Modified by JD.com, Inc. in 2026” 声明 |

上游为 `bubao/esp_cron` v0.0.7（基于 `DavidMora/esp_cron`，内含 `staticlibs/ccronexpr`）。除文档列出的修改外，代码层面还能看到：`cron_job_struct` 新增 `last_triggered_sec` 防抖字段，`timer_cb()` 中“同一秒只触发一次”的去重逻辑，以及 `cron_stop()` 会级联 `cron_job_clear_all()`。`examples/`、`test/`、`library/ccronexpr/ccronexpr_test.c` 保留但不参与构建。

---

## 七、典型用法

### 7.1 由业务代码新增一个每天 07:30 的闹钟

```c
#include "cron_alarm.h"

static const char *k_text = "该起床了";

void add_morning_alarm(void)
{
    joyinside_err_t err = cron_alarm_job_modify(0,                  /* 槽位 0，对应 piid 10 */
                                                "0 30 7 * * * *",   /* 7 字段表达式 */
                                                true,               /* enable */
                                                false,              /* used：尚未触发 */
                                                1,                  /* play_mode：语音提醒 */
                                                1,                  /* time_mode：固定时间 */
                                                strlen(k_text),
                                                (char *)k_text);
    if (err != JOYINSIDE_ERR_OK) {
        joyinside_log_err("add alarm failed: %d", err);
    }
}
```

### 7.2 关闭一个闹钟

```c
/* enable = false 即可：会 destroy 对应 cron job（不写表达式） */
joyinside_err_t err = cron_alarm_job_modify(0, NULL, false, false, 0, 1, 0, NULL);
```

`enable == false` 时 `schedule` 允许为 `NULL`；`_alarm_text_len == 0` 时会释放旧文本且不分配新文本。

### 7.3 读取闹钟状态并上报

```c
for (int i = 0; i < 24; i++) {
    joyinside_log_info("alarm %d: enable=%d used=%d play=%d mode=%d cron=%s",
                       i,
                       alarm_job_get_enable(i),
                       alarm_job_get_used(i),
                       alarm_job_get_play_mode(i),
                       alarm_job_get_mode(i),
                       alarm_job_get_schedule(i) ? alarm_job_get_schedule(i) : "");
}
```

### 7.4 停止正在播放的铃声

```c
alarm_play_stop();   /* 仅把 _g_alarm->play_flag 置 false；调用前必须已 cron_alarm_init() */
```

---

## 八、注意事项与边界条件

1. **表达式长度上限 31 字符**。`strncpy(job->schedule, schedule, sizeof(job->schedule))` 不做截断补 `'\0'`：传入 32 字节及以上时 `schedule[]` 可能不含结束符，后续 `cron_parse_expr()` 会越界读取。业务侧应自行校验。
2. **表达式非法时不落盘**。`___alarm_job_cron_option()` 失败会先返回错误，`write_spec_job()` 不执行；但此时内存中 `schedule`/`enable`/文本已经被改过，内存与文件可能不一致。
3. **`job->cron` 在 destroy 后置 `NULL`**（已修复）。`___alarm_job_cron_option()` 的“创建过但要停止”分支在 `cron_job_destroy(job->cron)` 后把指针清空，避免同一个 job 经历“使能 → 禁用 → 再使能”时走到 `job->cron && job->enable` 分支，对已释放指针再次 `cron_job_destroy()` 造成**双重释放**。
4. **铃声只播首块 512 字节且资源未释放**。`alarm_file_play()` 的 `fread` 后立刻 `app_audio_play()` 并 `return`，循环、`fclose(fp)`、`free(buf)` 均不可达；`play_flag` 也不会被复位。`alarm_play_stop()` 因此对系统铃声实际无效。
5. **`alarm_play_stop()` 不检查 `_g_alarm`**。在 `cron_alarm_init()` 之前调用会解引用 `NULL`。
6. **文件读取无长度上限校验**。`read_spec_job()` 直接按文件里的 `_alarm_text_len` 申请内存；`.job` 文件损坏或来自其他版本时可能申请超大内存（失败会返回 `JOYINSIDE_ERR_NO_MEM` 并清零该 job）。
7. **同一秒防抖**。`timer_cb()` 对 `last_triggered_sec == now_sec` 的 job 只重排不入队，因此同一表达式一秒内最多触发一次；跨任务调度延迟不会补触发。
8. **过期表达式不再高频重试**（已修复）。`cron_next()` 返回 `CRON_INVALID_INSTANT`（或任何不晚于 `now` 的时间）时，`cron_job_schedule()` 返回 `-2`，`cron_job_schedule_nosched()` 不再把 job 插回链表；`cron_job_create()` 仍返回 job 对象（便于 `destroy` 或重新加载表达式），但 `next_execution == (time_t)-1` 且不会进入调度。因此 7 位表达式固定年份已过、或 2 月 30 日这类永远无法命中的规则不会再反复触发回调。注意：7 位表达式的固定年份等价于一次性任务，触发后即无下一次执行；如需每年重复，请使用 6 位表达式或把年份写成 `*`。
9. **触发回调在独立任务中执行**。`job_runner` 每触发一次创建一个 4096 字节栈的任务，播报结束后自行 `vTaskDelete(NULL)`；`WAIT_MAX_MS` 的云连接等待就是在这个任务里阻塞最多 10 秒，期间不影响其他闹钟调度。
10. **`used` 只置位不清零**。首次触发后写文件并上报；云端若要让闹钟“重新变成未触发”，需通过写属性把 `used` 置回 `false`。
11. **恢复出厂**。`system_reset()` 会 `cron_alarm_file_remove_all()` 删除 24 个文件并重启；`cron_alarm_deinit()` 不删文件、不释放 `_g_alarm`，且当前仓库中**没有调用点**（仅导出备用）。
12. **时区**。`CRON_USE_LOCAL_TIME` 让表达式按本地时间解释，而本地时区由 `main/ntp.c` 的 `setenv("TZ", "CST-8", 1)` 固定为东八区；SNTP 未对时前系统时间接近 1970 年，表达式不会命中。

---

## 相关文档

- [Components 模块 API（esp_cron 章节）](components.md)
- [定时器与调度器](scheduler.md)
- [main 模块 API](main.md)
- [API 参考](api-reference.md)
- [UART 协议](uart-protocol.md)
- [日志组件](log.md)
- [快速开始](quick-start.md)

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
