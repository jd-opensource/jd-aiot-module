# Alarms and esp_cron (cron-alarm)

> English | [简体中文](../cron-alarm.md)

`main/cron_alarm.c` is the alarm business layer: 24 alarm slots, SPIFFS file persistence, playing the system ringtone or cloud TTS when due, and writing `used` back to report to the cloud after triggering. It leaves "when to ring" entirely to `components/esp_cron` (cron expression parsing + `esp_timer` scheduling). This document describes the data structures of the alarm job, the persistence format, the public APIs, the play/stop flow, and the differences between the local `esp_cron` and upstream.

---

## 1. Overview

| Concern | Implementation |
|--------|------|
| Alarm slots | `main/cron_alarm.c` → `alarm_t.jobs[24]` (`ALARM_JOB_MAX`) |
| Trigger rule | cron expression (5–7 fields, this firmware mainly uses 7 fields) |
| Rule scheduling | `components/esp_cron/esp_cron.c`, a single `esp_timer` one-shot timer + a work queue |
| Persistence | **SPIFFS files** `/v/a/alarm_<index>.job`, not NVS |
| Playback entry | `alarm_file_play()` (local MP3) / `joyinside_cloud_text_to_speech()` (cloud TTS) |
| Cloud property model | `siid = SRV_ALARM_ID` (147), property block `piid = 10..33` |

Alarms and the "device timer" ([Timers and Scheduler](scheduler.md)) are two independent mechanisms: the device timer targets the timer/countdown properties of `siid = 6` and triggers on absolute timestamps; alarms target `siid = 147` and trigger periodically on cron expressions. Both persist state, but the timer stores `timer_blob` in NVS while alarms store files in SPIFFS.

---

## 2. Directory Structure and Data Structures

```text
main/
├── cron_alarm.c            # alarm business: 24 slots, file persistence, trigger playback
└── cron_alarm.h            # alarm public API
components/esp_cron/        # locally maintained esp_cron (Apache-2.0, upstream bubao/esp_cron v0.0.7)
├── esp_cron.c              # scheduling implementation (esp_timer + FreeRTOS task/queue)
├── include/esp_cron.h      # only does #include "cron.h"
├── include/cron.h          # cron_job structure and public functions
├── library/ccronexpr/      # expression parsing (staticlibs/ccronexpr)
├── library/jobs/           # linked list sorted by next_execution
├── Kconfig                 # ESP_CRON_ENABLE (default y)
└── MODIFICATIONS.md        # notes on the modifications relative to upstream
```

### 2.1 Alarm Job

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

| Field | Description |
|------|------|
| `index` | 0–23, equal to the cloud's `piid - SRV_ALARM_PROP_ALARM_1_ID` |
| `cron` | The job handle of `esp_cron`; it should be `NULL` when `enable == false` (for the reality see Section 8, item 3) |
| `schedule` | cron expression, at most 31 characters (`ALARM_SCHEDULE_MAX - 1`) |
| `enable` | Whether enabled; the cron job is created only when enabled |
| `used` | Whether it has been triggered; set to `true` after the first trigger and reported |
| `play_mode` | `0` system ringtone, `1` voice reminder (cloud TTS) |
| `time_mode` | `1` fixed time, `2` interval; reported only, does not change scheduling behavior |
| `_alarm_text` | Voice reminder text, allocated in PSRAM, length recorded by `_alarm_text_len` |

`_g_alarm` is the single global instance, allocated from PSRAM in `cron_alarm_init()`; all getters return 0/NULL when `_g_alarm == NULL`.

### 2.2 File Persistence Format

One file per slot: `/v/a/alarm_<index>.job`, written sequentially in binary form, **with no magic number and no version number**:

| Order | Content | Length |
|------|------|------|
| 1 | `schedule` array | 32 bytes (fixed length, including unused bytes) |
| 2 | `enable` | `sizeof(bool)` |
| 3 | `used` | `sizeof(bool)` |
| 4 | `play_mode` | `sizeof(alarm_play_mode_t)` (enum, 4 bytes) |
| 5 | `time_mode` | `sizeof(alarm_time_mode_t)` (enum, 4 bytes) |
| 6 | `_alarm_text_len` | `sizeof(int)` |
| 7 | `_alarm_text` | `_alarm_text_len` bytes (only when `> 0`) |

The file format is therefore tied to the compiler ABI (`bool`/enum widths) and is not compatible across toolchains; if the field layout changes after a firmware upgrade, old files are read as garbage values. Files are rewritten as a whole by `write_spec_job()` with `"wb+"` and read back field by field by `read_spec_job()` with `"rb+"`.

### 2.3 esp_cron Job

```c
struct cron_job_struct
{
  void (* callback)(cron_job *);
  cron_expr expression;
  void * data;
  int id;
  void * load;
  time_t next_execution;
  time_t last_triggered_sec; // added: used for debouncing, records the second of the last trigger
};
```

`load` points at `expression` itself, and `cron_job_has_loaded()` uses `job->load == &(job->expression)` to decide whether the expression was parsed successfully. `last_triggered_sec` is the debounce field added by this repository.

### 2.4 Cloud Property Model Mapping

`main/xiot_cloud/object_model.h`:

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
    SRV_ALARM_PROP_ALARM_1_ID = 10,    // ... up to ALARM_24 = 33
};
```

Each `piid = 10 + index` is a **COMBINATION** property containing the 6 sub-properties above (`ALARM_COMBIN_PROP_COUNT`). Cloud writes are unpacked by `service_alarm_write()` and then call `cron_alarm_job_modify()`; cloud reads are assembled by `service_alarm_read()` / `service_alarm_notify()`, with the data source being the `alarm_job_get_*()` getter family.

---

## 3. Initialization Order

In the `run_mode == 0` branch, `app_main()` calls `cron_alarm_init()` after `device_timer_init()`:

```c
audio_init(0);
wifi_manager_init();
device_timer_init();
cron_alarm_init();          /* the subject of this document */
joyinside_book_init();
```

Steps of `cron_alarm_init()`:

1. `stat("/v/a")`; if it exists but is not a directory, `unlink()` it first; if it still does not exist, `mkdir("/v/a", 0755)`. The directory lives on SPIFFS, where `/v` is mounted by `flash_mount_init()` using the `voice` partition (`main/main.c`).
2. `heap_caps_malloc(sizeof(alarm_t), MALLOC_CAP_SPIRAM)` allocates the global instance and zeroes it, with `play_flag = false`.
3. Loop `i = 0..23`: set `jobs[i].index = i` and read the file with `read_spec_job(i, &jobs[i])`; when the file does not exist, `read_spec_job()` returns `JOYINSIDE_ERR_STORAGE` and zeroes that job with `enable = false`.
4. For each slot call `___alarm_job_cron_option(i)`: when `enable == true` and the job has not been created yet, execute `cron_job_create(schedule, cron_job_trigger_callback, &jobs[i])` (an empty string or an illegal expression fails creation and logs an error).
5. `cron_start()`: creates the work queue (depth 10), the `cron_worker` task (4 KB stack, priority `tskIDLE_PRIORITY + 2`), an `esp_timer` named `cron_timer`, and arms a one-shot timer for the job that expires first.

`cron_alarm_deinit()` calls `cron_stop()` (which internally also calls `cron_job_clear_all()`) and then `cron_job_clear_all()` again, and frees the `_alarm_text` of each slot; it does **not free `_g_alarm` itself** and does not delete the `.job` files. Factory reset calls `cron_alarm_file_remove_all()` from `system_reset()`, which `unlink()`s each file and then reboots.

---

## 4. Public APIs

### 4.1 `main/cron_alarm.h`

| Function | Description |
|------|------|
| `char *alarm_job_get_schedule(int job_index)` | Get the cron expression string |
| `bool alarm_job_get_enable(int job_index)` | Get the enabled state |
| `char *alarm_job_get_text(int job_index)` | Get the voice reminder text |
| `bool alarm_job_get_used(int job_index)` | Get "whether triggered" |
| `int alarm_job_get_mode(int job_index)` | Get `time_mode` |
| `int alarm_job_get_play_mode(int job_index)` | Get `play_mode` |
| `void alarm_play_stop()` | Request to stop ringtone playback (only clears the flag) |
| `joyinside_err_t cron_alarm_job_modify(int index, char *schedule, bool enable, bool used, uint8_t play_mode, uint8_t alarm_mode, int _alarm_text_len, char *_alarm_text)` | Add/modify/delete an alarm (core write interface) |
| `joyinside_err_t cron_alarm_init()` | Initialize the alarm module |
| `joyinside_err_t cron_alarm_deinit()` | Stop scheduling and free the text buffers |
| `joyinside_err_t cron_alarm_file_remove_all()` | Delete all `/v/a/alarm_*.job` |

> In the header the 8th parameter is named `alarm_mode`, while the implementation names the same parameter `time_mode`; the type and position are the same, so calls are unaffected.

Behavior of `cron_alarm_job_modify()`:

- `index` out of range (`>= 24` or `< 0`) → `JOYINSIDE_ERR_INVALID_ARG`;
- `enable == true` and `schedule == NULL` → `JOYINSIDE_ERR_INVALID_ARG`;
- `memset` first and then `strncpy` to overwrite `schedule` (up to 32 bytes), followed by overwriting `enable/used/play_mode/time_mode`;
- the old `_alarm_text` is `heap_caps_free()`d first, and when `_alarm_text_len > 0 && _alarm_text != NULL` a new buffer of `len + 1` is allocated and filled;
- calls `___alarm_job_cron_option()` to add/remove the cron job; on failure it returns directly and **does not write the file**;
- finally `write_spec_job()` persists to disk; on failure it only logs and returns the error code.

### 4.2 `components/esp_cron/include/cron.h` (the parts used by this module)

| Function | Description |
|------|------|
| `cron_job * cron_job_create(const char * schedule,cron_job_callback callback, void * data)` | Parse the expression, insert into the expiration list, start the timer if necessary |
| `int cron_job_destroy(cron_job * job)` | Remove from the list and free |
| `int cron_job_clear_all()` | Clear all jobs |
| `int cron_start()` | Start scheduling (queue + task + `esp_timer`) |
| `int cron_stop()` | Stop scheduling and clear the jobs |

For the full API (`cron_job_schedule`, `cron_job_unschedule`, `cron_job_load_expression`, `cron_job_has_loaded`, `cron_job_seconds_until_next_execution`, `cron_schedule_task`) see the esp_cron section of [Components module API](components.md); it is not repeated here.

---

## 5. Runtime Flows

### 5.1 Cloud Delivers an Alarm

```mermaid
sequenceDiagram
    participant Cloud as XIoT Cloud
    participant Spec as spec_protocol.c
    participant MS as module_spec.c
    participant CA as cron_alarm.c
    participant EC as esp_cron
    participant FS as SPIFFS(/v/a)

    Cloud->>Spec: property write siid=147 piid=10+index (COMBINATION)
    Spec->>MS: service_alarm_write(piid, val, result)
    MS->>MS: split into cron/text/enable/play_mode/time_mode/used
    MS->>CA: cron_alarm_job_modify(index, schedule, enable, used, play_mode, time_mode, len, text)
    CA->>EC: ___alarm_job_cron_option() → cron_job_create()/cron_job_destroy()
    alt cron created successfully
        CA->>FS: write_spec_job() rewrites the whole file
        CA-->>MS: JOYINSIDE_ERR_OK
    else invalid expression
        CA-->>MS: JOYINSIDE_ERR_FAIL (result.status = -1 "cron illegal expression")
    end
```

`service_alarm_write()` only accepts combination properties whose `piid` is in `10..33`; `schedule` comes from `SRV_ALARM_PROP_CRON_ID`, the text from `SRV_ALARM_PROP_ALARM_TEXT_ID`, `enable`/`used` are booleans, and `play_mode`/`time_mode` are integers.

### 5.2 Triggering and Playback on Expiry

When the `esp_cron` `timer_cb()` expires, it pushes the job pointer into the queue; after `cron_worker` dequeues it, it creates a `job_runner` task with a 4 KB stack (priority `tskIDLE_PRIORITY + 1`) for each job, and inside that task calls `cron_job_trigger_callback()`:

```mermaid
sequenceDiagram
    participant ET as esp_timer(cron_timer)
    participant W as cron_worker
    participant R as job_runner
    participant CA as cron_job_trigger_callback
    participant Audio as app_audio_play / TTS
    participant Cloud as XIoT Cloud

    ET->>W: timer_cb() enqueues the due jobs
    W->>R: xTaskCreate(job_runner)
    R->>CA: callback(cron_job*)
    alt play_mode = 0 system ringtone
        CA->>Audio: audio_chat_exit(-1) + alarm_file_play()
    else play_mode = 1 voice reminder
        CA->>Cloud: connected → text_to_speech; not connected → connect, wait up to 10 s
    end
    CA->>Cloud: set used=true and write the file when used=false
    CA->>Cloud: service_alarm_change(1, piid=10+index)
```

Playback details:

- **System ringtone**: `alarm_file_play()` opens `/v/a/alarm.mp3` with `"r"`, allocates a 512-byte buffer from PSRAM (`PLAY_BUF_SIZE`), does one `fread` and then calls `app_audio_play(buf, ret)`, after which it returns directly. That is, **only the first 512-byte block is sent out**, and this path never reaches `fclose`/`free` (see Section 8).
- **Voice reminder**: if `joyinside_cloud_is_connected()` is true, it first calls `audio_chat_exit(-1)` to stop the current dialogue and then calls `joyinside_cloud_text_to_speech()` with `_alarm_text`; when the text is empty it goes to `default_alarm_remind()` (which concatenates the current system time before TTS). If not connected, it calls `joyinside_cloud_connect()` and then polls in 500 ms steps for at most 10 seconds (`WAIT_MAX_MS`, `WAIT_ONCE_MS`), sending TTS as soon as it connects (this path no longer calls `audio_chat_exit()`).
- After triggering, if `used == false`, it sets it to `true`, persists with `write_spec_job()`, and reports the alarm's `used` to the cloud with `service_alarm_change(1, &piid)` (`piid = index + 10`).

### 5.3 Periodic Rescheduling and Debouncing

`timer_cb()` dequeues all jobs with `next_execution <= now` (at most 16 per batch, see `due_jobs[16]`): those that are due again within the same second (`last_triggered_sec == now_sec`) are **rescheduled only and not enqueued**; the rest are enqueued and executed. After the loop, all due jobs are rescheduled uniformly with `cron_job_schedule_nosched()`, i.e. `next_execution = cron_next(&expression, now)` followed by reinsertion into the list. If `cron_next()` returns `CRON_INVALID_INSTANT` (or any time not later than `now`), the expression has no future occurrence (typically a one-shot 7-field expression whose fixed year has passed); such a job is detached instead of being reinserted, and `cron_job_schedule()` returns `-2` for it. Finally `schedule_next_timer()` arms `esp_timer` only once, with a delay of `(earliest expiration - now) * 1000000` microseconds, clamped to a minimum of `MIN_DELAY_US` (1000 µs).

---

## 6. Configuration

### 6.1 Macros and Constants

| Macro | Value | Location | Purpose |
|----|-----|------|------|
| `ARALRM_JOB_FILE_DIR` | `"/v/a"` | `cron_alarm.c` | Alarm file directory (SPIFFS mount point `/v`) |
| `ALARM_JOB_MAX` | 24 | `cron_alarm.c` | Number of alarm slots |
| `ALARM_SCHEDULE_MAX` | 32 | `cron_alarm.c` | cron expression buffer length (31 characters usable) |
| `ALARM_SYSTEM_VOICE` | `"/v/a/alarm.mp3"` | `cron_alarm.c` | System ringtone file |
| `PLAY_BUF_SIZE` | 512 | `cron_alarm.c` | Ringtone read buffer bytes |
| `WAIT_MAX_MS` | `10*1000` | `cron_alarm.c` | Upper bound for waiting for a cloud connection on trigger |
| `WAIT_ONCE_MS` | 500 | `cron_alarm.c` | Polling step for waiting for the cloud connection |
| `MIN_DELAY_US` | 1000 | `esp_cron.c` | Minimum `esp_timer` delay (1 ms) |
| `CRON_USE_LOCAL_TIME` | defined | `esp_cron/CMakeLists.txt` | Expressions are interpreted in the local time zone (`target_compile_definitions(... PRIVATE)`) |

Queue and task parameters: `state.task_queue = xQueueCreate(10, sizeof(cron_job*))`; `cron_worker` task stack 4096, priority `tskIDLE_PRIORITY + 2`; `job_runner` stack 4096, priority `tskIDLE_PRIORITY + 1`; the `esp_timer` is named `"cron_timer"`.

### 6.2 Kconfig

| Option | Default | Description |
|------|------|------|
| `CONFIG_ESP_CRON_ENABLE` | `y` | Declared in `components/esp_cron/Kconfig`, set to `CONFIG_ESP_CRON_ENABLE=y` in `sdkconfig.defaults` |

This option currently **appears only in Kconfig and sdkconfig**; `components/esp_cron/CMakeLists.txt` does not use it for conditional compilation — the component always takes part in the build. The alarm business itself has no dedicated Kconfig and does not vary with vendor selection (all vendors compile `cron_alarm.c`).

### 6.3 Persistence Location (Not NVS)

| Item | Value |
|----|-----|
| Directory | `/v/a` (SPIFFS, partition `voice`, 3 MB, `partitions.csv`) |
| Files | `alarm_0.job` … `alarm_23.job` |
| Ringtone | `/v/a/alarm.mp3` |
| Clearing | `cron_alarm_file_remove_all()`, called by the factory reset flow |

> Alarms have **no** NVS key: `main/dev_info/dev_info.h` only has the timer's `JOYINSIDE_KV_TIMER_CONFIG "timer_blob"`, and `main/dev_info/dev_config.h` only has `PUBLIC_CONFIG_REQUEST_DEFAULT_URL`; neither involves alarms. When investigating "alarm configuration lost", check the `/v` partition and the files rather than NVS.

### 6.4 cron Expressions (5–7 fields)

`ccronexpr` accepts 5–7 fields, in this order:

```text
┌──────────── second (0-59)
│ ┌────────── minute (0-59)
│ │ ┌──────── hour (0-23)
│ │ │ ┌────── day (1-31)
│ │ │ │ ┌──── month (1-12)
│ │ │ │ │ ┌── weekday (0-6, 7 is also Sunday)
│ │ │ │ │ │ ┌ year (1970-2200)
* * * * * * *
```

- 5 fields: the second is fixed at 0; 6 fields: the year is unrestricted (a sentinel is set internally); 7 fields: the year is given explicitly (a fixed year is a one-shot: after it fires `cron_next()` returns `CRON_INVALID_INSTANT` and the job is detached from the schedule).
- Supports `*`, lists `,`, ranges `-`, steps `/`, `L` (last day of the month), `W` (nearest weekday), `#` (the nth weekday); `?` is equivalent to `*` (fills that field).
- Predefined: `@yearly`/`@annually`, `@monthly`, `@weekly`, `@daily`/`@midnight`, `@hourly`, `@minutely`, `@secondly`; `@reboot` is not implemented (parsing reports an error).
- `cron_next()` searches forward at most 4 years (`CRON_MAX_YEARS_DIFF`) and returns `CRON_INVALID_INSTANT` (`(time_t)-1`) beyond that.

Common 7-field examples:

| Expression | Meaning |
|--------|------|
| `0 30 7 * * * *` | Every day at 07:30:00 |
| `0 0 8 * * 1-5 *` | Monday to Friday at 08:00:00 |
| `0 */15 * * * * *` | Second 0 of every 15th minute |
| `0 0 22 * * 0 *` | Every Sunday at 22:00:00 |
| `0 0 9 1 * * 2027` | January 1, 2027 at 09:00:00 |
| `0 0 12 L * * *` | 12:00:00 on the last day of every month |

### 6.5 Differences from Upstream `esp_cron`

According to `components/esp_cron/MODIFICATIONS.md`:

| Item | Upstream | This repository |
|----|------|--------|
| Acquisition | ESP-IDF Component Registry | Distributed with the repository (`components/esp_cron/`), buildable offline with a fixed version |
| Expression fields | 5/6 fields | Extended to 5–7 fields (year field added), old forms remain compatible |
| Build | Component registry build | `CMakeLists.txt` adapted to the IDF component model, defining `CRON_USE_LOCAL_TIME` and depending on `esp_timer` |
| License | Apache-2.0 | Unchanged; modified file headers carry the "Modified by JD.com, Inc. in 2026" notice |

Upstream is `bubao/esp_cron` v0.0.7 (based on `DavidMora/esp_cron`, including `staticlibs/ccronexpr`). Beyond the modifications listed in the document, the code also shows: `cron_job_struct` gained the `last_triggered_sec` debounce field, the de-duplication logic in `timer_cb()` that triggers at most once per second, and `cron_stop()` cascading into `cron_job_clear_all()`. `examples/`, `test/` and `library/ccronexpr/ccronexpr_test.c` are kept but not built.

---

## 7. Typical Usage

### 7.1 Adding a Daily 07:30 Alarm from Business Code

```c
#include "cron_alarm.h"

static const char *k_text = "Time to get up";

void add_morning_alarm(void)
{
    joyinside_err_t err = cron_alarm_job_modify(0,                  /* slot 0, corresponding to piid 10 */
                                                "0 30 7 * * * *",   /* 7-field expression */
                                                true,               /* enable */
                                                false,              /* used: not triggered yet */
                                                1,                  /* play_mode: voice reminder */
                                                1,                  /* time_mode: fixed time */
                                                strlen(k_text),
                                                (char *)k_text);
    if (err != JOYINSIDE_ERR_OK) {
        joyinside_log_err("add alarm failed: %d", err);
    }
}
```

### 7.2 Disabling an Alarm

```c
/* enable = false is enough: it destroys the corresponding cron job (no expression is written) */
joyinside_err_t err = cron_alarm_job_modify(0, NULL, false, false, 0, 1, 0, NULL);
```

When `enable == false`, `schedule` may be `NULL`; when `_alarm_text_len == 0` the old text is freed and no new text is allocated.

### 7.3 Reading and Reporting Alarm State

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

### 7.4 Stopping the Ringtone Being Played

```c
alarm_play_stop();   /* only sets _g_alarm->play_flag to false; cron_alarm_init() must have been called first */
```

---

## 8. Notes and Edge Cases

1. **Expression length limit is 31 characters**. `strncpy(job->schedule, schedule, sizeof(job->schedule))` does not truncate and does not add `'\0'`: when 32 bytes or more are passed, `schedule[]` may not contain a terminator and the later `cron_parse_expr()` reads out of bounds. Business code should validate this itself.
2. **Nothing is persisted when the expression is illegal**. A failure of `___alarm_job_cron_option()` returns an error first and `write_spec_job()` is not executed; but by then `schedule`/`enable`/the text have already been changed in memory, so memory and file may diverge.
3. **`job->cron` is set to `NULL` after destroy** (fixed). The "was created but must stop" branch of `___alarm_job_cron_option()` now clears the pointer after `cron_job_destroy(job->cron)`, so a job going through "enable → disable → enable again" no longer takes the `job->cron && job->enable` branch and calls `cron_job_destroy()` twice on the already freed pointer (a **double free** with possible heap corruption).
4. **The ringtone only plays the first 512-byte block and resources are not released**. After the `fread`, `alarm_file_play()` immediately calls `app_audio_play()` and returns, so the loop, `fclose(fp)` and `free(buf)` are all unreachable; `play_flag` is never reset either. `alarm_play_stop()` is therefore effectively a no-op for the system ringtone.
5. **`alarm_play_stop()` does not check `_g_alarm`**. Calling it before `cron_alarm_init()` dereferences `NULL`.
6. **There is no length cap when reading files**. `read_spec_job()` allocates memory directly according to `_alarm_text_len` stored in the file; a corrupted `.job` file or one from another version may lead to a huge allocation (on failure it returns `JOYINSIDE_ERR_NO_MEM` and zeroes the job).
7. **Same-second debouncing**. `timer_cb()` only reschedules jobs with `last_triggered_sec == now_sec` instead of enqueueing them, so the same expression triggers at most once per second; scheduling delays across tasks are not made up.
8. **Expired expressions are no longer retried at high frequency** (fixed). When `cron_next()` returns `CRON_INVALID_INSTANT` (or any time not later than `now`), `cron_job_schedule()` returns `-2` and `cron_job_schedule_nosched()` no longer reinserts the job into the list; `cron_job_create()` still returns the job object (so it can be destroyed or reloaded later), but `next_execution == (time_t)-1` and it never enters the schedule. As a result, a 7-field expression whose fixed year has passed, or an impossible rule such as February 30, no longer retriggers the callback. Note that a fixed year in a 7-field expression is a one-shot: after it fires there is no next occurrence; use a 6-field expression or year `*` if an annual repeat is intended.
9. **The trigger callback runs in a dedicated task**. `job_runner` creates a task with a 4096-byte stack for each trigger, and the task deletes itself with `vTaskDelete(NULL)` when playback finishes; the `WAIT_MAX_MS` cloud-connection wait blocks in this task for up to 10 seconds without affecting the scheduling of other alarms.
10. **`used` is only set, never cleared**. It is written to the file and reported after the first trigger; if the cloud wants an alarm to "become untriggered again", it must write the property to set `used` back to `false`.
11. **Factory reset**. `system_reset()` calls `cron_alarm_file_remove_all()` to delete the 24 files and then reboots; `cron_alarm_deinit()` neither deletes files nor frees `_g_alarm`, and currently **has no call sites** in this repository (it is only exported for future use).
12. **Time zone**. `CRON_USE_LOCAL_TIME` makes expressions interpret local time, and the local time zone is fixed to UTC+8 by `setenv("TZ", "CST-8", 1)` in `main/ntp.c`; before SNTP synchronization the system time is close to 1970, so expressions never match.

---

## Related documents

- [Components module API (esp_cron section)](components.md)
- [Timers and Scheduler](scheduler.md)
- [main module API](main.md)
- [API reference](api-reference.md)
- [UART protocol](uart-protocol.md)
- [Log module](log.md)
- [Quick start](quick-start.md)

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
