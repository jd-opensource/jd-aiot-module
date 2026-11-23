# JoyInside Utility Library User Guide

> English | [简体中文](../util.md)

This document is based on the source code of `components/joyinside_util/` and describes, item by item, the public interfaces, behavior details and usage constraints of the error codes, event bus, KV storage, mutex, time utilities and timer.

---

## 1. Directory Overview

`components/joyinside_util/` is the infrastructure component of the JoyInside firmware. It provides upper layers (cloud connection, audio, audiobooks, provisioning, etc.) with unified error codes, event dispatch, NVS persistence, mutexes, time and software timers.

The directory contains 12 files:

| Category | File | Purpose |
|----------|------|---------|
| Error codes | `joyinside_err.h` | Unified error code enum `joyinside_err_t` |
| Event bus | `joyinside_event.h` / `.c` | Event registration, enqueueing, callback dispatch |
| KV storage | `joyinside_kv.h` / `.c` | Blob key-value storage on top of NVS |
| Mutex | `joyinside_mutex.h` / `.c` | FreeRTOS mutex semaphore wrapper |
| Time utilities | `joyinside_time.h` / `.c` | tick/timestamp, date strings, random numbers, UUID, local time |
| Timer | `joyinside_timer.h` / `.c` | Ordered one-shot timer list built on `esp_timer` |
| Build | `CMakeLists.txt` | Component registration and dependencies |

Build configuration:

```cmake
idf_component_register(SRCS "joyinside_kv.c"
                            "joyinside_event.c"
                            "joyinside_time.c"
                            "joyinside_mutex.c"
                            "joyinside_timer.c"
                        INCLUDE_DIRS "."
                        REQUIRES joyinside_log uthash nvs_flash esp_timer)
```

Dependency notes: logging uses `joyinside_log`, the timer list uses `utlist.h` from `uthash`, storage uses `nvs_flash`, and high-resolution timing uses `esp_timer`. `joyinside_log` in turn does `REQUIRES joyinside_util` (to obtain time strings), so the two form a component-level circular dependency; keep this in mind when changing dependencies.

---

## 2. Error Codes: `joyinside_err.h`

### 2.1 Enum Definition

This header defines only the enum and contains no functions. Verbatim as follows:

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

### 2.2 Error Code Table

| Macro | Value | Meaning |
|-------|-------|---------|
| `JOYINSIDE_ERR_FAIL` | `-1` | Generic failure |
| `JOYINSIDE_OK` | `0` | Success |
| `JOYINSIDE_ERR_OK` | `0` (same as `JOYINSIDE_OK`) | Success alias |
| `JOYINSIDE_ERR_NO_MEM` | `0x101` | Out of memory |
| `JOYINSIDE_ERR_INVALID_ARG` | `0x102` | Invalid argument |
| `JOYINSIDE_ERR_INVALID_STATE` | `0x103` | Invalid state |
| `JOYINSIDE_ERR_INVALID_SIZE` | `0x104` | Invalid length/size |
| `JOYINSIDE_ERR_NOT_FOUND` | `0x105` | Resource not found |
| `JOYINSIDE_ERR_NOT_SUPPORTED` | `0x106` | Not supported |
| `JOYINSIDE_ERR_TIMEOUT` | `0x107` | Timeout |
| `JOYINSIDE_ERR_INVALID_RESPONSE` | `0x108` | Invalid response |
| `JOYINSIDE_ERR_INVALID_CRC` | `0x109` | CRC/checksum failure |
| `JOYINSIDE_ERR_INVALID_VERSION` | `0x10A` | Invalid version |
| `JOYINSIDE_ERR_INVALID_MAC` | `0x10B` | Invalid MAC address |
| `JOYINSIDE_ERR_NOT_FINISHED` | `0x10C` | Operation not fully completed |
| `JOYINSIDE_ERR_NOT_ALLOWED` | `0x10D` | Operation not allowed |
| `JOYINSIDE_ERR_BUSY` | `0x10E` | Busy |
| `JOYINSIDE_ERR_NOT_INIT` | `0x10F` | Not initialized |
| `JOYINSIDE_ERR_BUFFER_TOO_SMALL` | `0x110` | Buffer too small |
| `JOYINSIDE_ERR_STORAGE` | `0x111` | Storage error |
| `JOYINSIDE_ERR_WIFI_BASE` | `0x3000` | Start of the WiFi error code range |
| `JOYINSIDE_ERR_MESH_BASE` | `0x4000` | Start of the Mesh error code range |
| `JOYINSIDE_ERR_FLASH_BASE` | `0x6000` | Start of the flash error code range |
| `JOYINSIDE_ERR_HW_CRYPTO_BASE` | `0xc000` | Start of the hardware cryptography error code range |
| `JOYINSIDE_ERR_MEMPROT_BASE` | `0xd000` | Start of the memory protection error code range |

Enum values start at `0x101` and follow the ESP-IDF `esp_err_t` code ranges, so return values can be compared directly with `esp_err_t` as integers; `0x10E`-`0x111` are values this project added after the standard error codes.

### 2.3 Return Value Convention (Important)

Only the event bus interface returns `joyinside_err_t`. The other modules are **not uniform**:

| Module | Return type | Success value | Failure source |
|--------|-------------|---------------|----------------|
| Event bus | `joyinside_err_t` | `JOYINSIDE_OK` | `JOYINSIDE_ERR_*` |
| KV | `int` (actually `esp_err_t`) | `0` (`ESP_OK`) | `ESP_ERR_NVS_*`, `ESP_ERR_*` |
| Mutex | `int` | `JOYINSIDE_OK` | `JOYINSIDE_ERR_FAIL` |
| Timer | `int` | `JOYINSIDE_OK` or `0` | `JOYINSIDE_ERR_*`, `esp_err_t` from `esp_timer` |

Testing success with `== JOYINSIDE_OK` therefore works for all modules (the success value is always 0), but failure codes cannot all be interpreted as `JOYINSIDE_ERR_*`; on KV failure the code should be printed as an `esp_err_t` (e.g. with `esp_err_to_name()`).

---

## 3. Event Bus: `joyinside_event.h` / `.c`

### 3.1 Mechanism

A producer calls `joyinside_set_event()` to push an `int` event ID into a FreeRTOS queue of length 5; a consumer calls `joyinside_event_run()`, which blocks for an event, looks up a node with the same ID in the callback list and executes it. When a new ID is registered the node is inserted at the head of the list (so earlier registrations come later), and only one callback is allowed per event ID.

### 3.2 Interface Declarations (verbatim)

```c
typedef void (*joyinside_event_cb_t)(int eventid, void *data);
joyinside_err_t joyinside_event_register(int eventid, joyinside_event_cb_t cb, void *data);
joyinside_err_t joyinside_set_event(int eventid);
joyinside_err_t joyinside_event_init(int new_task);
void joyinside_event_run();
void joyinside_event_finish();
```

| Function | Description |
|----------|-------------|
| `joyinside_event_init(int new_task)` | Creates the global object and the queue. When `new_task != 0` it creates a handler task named `"st"` with an 8192-byte stack and priority 1; when 0 no task is created and the caller runs `joyinside_event_run()` |
| `joyinside_event_register(int eventid, cb, data)` | Registers a callback; a duplicate ID returns `JOYINSIDE_ERR_INVALID_ARG`; the node is allocated from PSRAM and failure returns `ESP_ERR_NO_MEM` (numerically also `0x101`) |
| `joyinside_set_event(int eventid)` | Non-blocking enqueue (`xQueueSend(..., 0)`); a full queue returns `JOYINSIDE_ERR_BUSY`; when `eventid` is `0` or `0xFFFFFFFF` it returns `JOYINSIDE_ERR_INVALID_ARG` |
| `joyinside_event_run()` | Event loop, `xQueueReceive(..., portMAX_DELAY)`; after `running` is set to 0 it exits, deletes the queue and frees the global object |
| `joyinside_event_finish()` | Sets `running` to 0; returns immediately when not initialized |

The values of `eventid` are defined by the business layer. Inside `joyinside_event.c`, `0` (`JOYINSIDE_EVENT_WAIT`) and `0xFFFFFFFF` (`JOYINSIDE_EVENT_UNKONW`) are reserved as invalid values (these two macros are visible only within that `.c` file). Event IDs in this project come from the enum in `main/state.h` (starting at 1, e.g. `JOYINSIDE_EVENT_AI_CLOUD_CONNECTED`), while the wake-up event uses `0x10000` (`JOYINSIDE_WAKEUP_EVENT`, defined in `main/main.c` and `main/audio/audio.c`).

### 3.3 Usage Example

```c
#include "joyinside_event.h"
#include "state.h"          // event ID enum

static void on_cloud_connected(int eventid, void *data)
{
    // runs in the context of the event task
}

void event_demo(void)
{
    // 1. Initialization: pass 0 when app_main doubles as the event loop
    joyinside_event_init(0);

    // 2. Register (once per event ID only)
    joyinside_event_register(JOYINSIDE_EVENT_AI_CLOUD_CONNECTED,
                             on_cloud_connected, NULL);

    // 3. Any task can send the event
    joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_CONNECTED);

    // 4. Consume it in the main loop (mandatory when new_task = 0)
    joyinside_event_run();
}
```

### 3.4 Behavior Details and Limits

1. **Initialization is mandatory**: `register()` and `set_event()` dereference the global `g_event` directly; without calling `joyinside_event_init()` a null-pointer crash occurs.
2. **Repeated initialization**: every `init()` recreates the queue and sets `event_process_list` to `NULL`, so all registered callbacks are lost and the nodes leak; it may also create several handler tasks. It should be called only once.
3. **`finish()` cannot wake a blocked consumer**: internally it calls `joyinside_set_event(0xFFFFFFFF)`, a value that `set_event()` rejects as invalid and returns `JOYINSIDE_ERR_INVALID_ARG` for, so the queue receives no wake-up item. If `run()` is already blocked in `xQueueReceive(portMAX_DELAY)`, another valid event must be sent after `finish()` before it can exit. `main/main.c` in this project uses `while (1) { joyinside_event_run(); }`, so in normal operation `finish()` is never reached.
4. **Exit means release**: when `run()` exits it deletes the queue and `free(g_event)` sets it to `NULL`, but the callback nodes are not freed; calling `set_event()` afterwards crashes with a null pointer.
5. **Callback context**: when `new_task != 0` callbacks run in the `"st"` task; otherwise they run in the task that called `joyinside_event_run()`. Callbacks should be short and must not block the event loop.
6. **Memory**: the global object and callback nodes use PSRAM (`MALLOC_CAP_SPIRAM`); the queue is allocated by `xQueueCreate()` from the FreeRTOS heap.

---

## 4. KV Storage: `joyinside_kv.h` / `.c`

### 4.1 Mechanism

A wrapper around ESP-IDF NVS blob reads and writes. The default namespace is fixed to `"storage"` (macro `NAMESPACE`); the `*_custom_*` variants let the caller specify the namespace. All values are stored as binary blobs and their content is not interpreted.

### 4.2 Interface Declarations (verbatim)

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

| Function | Description |
|----------|-------------|
| `joyinside_kv_init()` | Calls `nvs_flash_init()`; on `ESP_ERR_NVS_NO_FREE_PAGES` or `ESP_ERR_NVS_NEW_VERSION_FOUND` it calls `nvs_flash_erase()` first and retries; a final failure aborts through `ESP_ERROR_CHECK` |
| `joyinside_kv_set(key, val, len)` | Writes to the `"storage"` namespace; after `nvs_set_blob` succeeds it calls `nvs_commit` |
| `joyinside_kv_get(key, buf, len)` | Reads from the `"storage"` namespace; `*len` is the buffer size on input and the actual length on success |
| `joyinside_kv_del(key)` | Deletes the key from `"storage"` |
| `joyinside_kv_custom_set(ns, key, val, len)` | Writes to the specified namespace |
| `joyinside_kv_custom_get(ns, key, buf, len)` | Reads from the specified namespace |
| `joyinside_kv_custom_del(ns, key)` | Deletes from the specified namespace |
| `joyinside_kv_erase()` | Calls `nvs_flash_erase()` to erase the whole NVS partition and returns its `esp_err_t` |

### 4.3 Key List (consistent with `main/dev_info/dev_info.h`)

The table below corresponds verbatim to the key macros and string values in the current source. **Note the historical spellings in the macro names** (`JOYINSDIE_`, `jOYINSIDE_`), which are referenced by many call sites and must not be renamed; the string values must not be changed either, otherwise data on devices already shipped cannot be read.

| Macro | String value | Purpose/Notes |
|-------|--------------|---------------|
| `JOYINSIDE_KV_SSID` | `"ssid"` | WiFi SSID |
| `JOYINSIDE_KV_PSK` | `"psk"` | WiFi password |
| `JOYINSIDE_KV_DEV_DID` | `"did"` | Device DID |
| `JOYINSIDE_KV_JOYINSIDE_BOTID` | `"botid"` | Robot/agent ID |
| `JOYINSIDE_KV_JOYINSIDE_APPID` | `"appid"` | Application ID |
| `JOYINSIDE_KV_JOYINSIDE_VENDORID` | `"vendorid"` | Vendor identifier |
| `JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID` | `"accessKeyID"` | Access Key ID |
| `JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT` | `"accessKeySecert"` | Access key (both macro and value keep the `Secert` spelling) |
| `JOYINSIDE_KV_TIMER_CONFIG` | `"timer_blob"` | Device timer configuration blob (`timer_prop_t` array) |
| `JOYINSIDE_KV_JOYINSIDE_AUDIO_TTS_ENABLE` | `"tts_e"` | TTS switch |
| `JOYINSIDE_KV_AUDIO_ENABLE` | `"ae"` | Master audio switch |
| `JOYINSIDE_KV_MIC_ENABLE` | `"me"` | Microphone switch |
| `JOYINSIDE_KV_SPEAKER_ENABLE` | `"se"` | Speaker switch |
| `JOYINSIDE_KV_CHAT_FULL_DUPLEX` | `"fd"` | Full-duplex dialogue switch |
| `jOYINSIDE_KV_CHAT_PERSISTENT_DIALOGUE` | `"pd"` | Continuous dialogue switch (macro starts with a lowercase `j`) |
| `JOYINSIDE_KV_VOICE_WAKEUP` | `"vw"` | Voice wake-up switch |
| `JOYINSIDE_KV_NEAEBY_WAKEUP` | `"nw"` | Proximity wake-up switch (macro keeps the `NEAEBY` spelling) |
| `JOYINSIDE_KV_DEV_MIC_GAIN` | `"mic_g"` | Microphone gain (float) |
| `JOYINSIDE_KV_DEV_MIC_RMS` | `"mic_r"` | RMS wake-up parameters (`prox_wakeup_rms_params`) |
| `JOYINSIDE_KV_DEV_VOL` | `"vol"` | Volume (int) |
| `JOYINSIDE_KV_DEV_VOLUME_MAPS` | `"vol_m"` | Volume curve mapping (`volume_map_params_t`) |
| `JOYINSIDE_KV_LOG_LEVEL` | `"log_l"` | Log level (int, see [Log module](log.md)) |
| `JOYINSIDE_KV_DEV_RUN_MODE` | `"run_mode"` | Run mode (int) |
| `JOYINSIDE_KV_DEV_PID` | `"pid"` | Product PID |
| `JOYINSIDE_KV_DEV_MODEL_ID` | `"model_id"` | Property model ID |
| `JOYINSIDE_KV_DEV_FEATURE_VERSION` | `"feature_ver"` | Feature version (uint8_t) |
| `JOYINSIDE_KV_SERVER_URL` | `"serverurl"` | Server address (no read site found in the current source; kept) |
| `JOYINSIDE_KV_DEVICETOKEN` | `"devicetoken"` | Device token |
| `JOYINSIDE_KV_DEV_CERT` | `"dev_cert"` | Device certificate |
| `JOYINSIDE_KV_DEV_PRIVATE_KEY` | `"private_key"` | Device private key |
| `JOYINSIDE_KV_CONFIG_REQUEST_URL` | `"config_url"` | Public configuration request URL |
| `JOYINSIDE_KV_ACCESS_POINT_URL` | `"access_url"` | Access point URL |
| `JOYINSDIE_KV_USER_ID` | `"uid"` | User ID (macro keeps the `JOYINSDIE` spelling) |
| `JOYINSIDE_KV_MCU_OTA_PARAMS` | `"fw_ota"` | MCU OTA parameters (`xiot_ota_param_t`) |
| `JOYINSDIE_KV_RMS_FUNC_TYPE` | `"func_type"` | RMS function type (not used in the current source) |
| `JOYINSDIE_KV_RMS_PARAM1` | `"param1"` | RMS parameter 1 (not used in the current source) |
| `JOYINSDIE_KV_RMS_PARAM2` | `"param2"` | RMS parameter 2 (not used in the current source) |
| `JOYINSDIE_KV_RMS_PARAM3` | `"param3"` | RMS parameter 3 (not used in the current source) |

> The key macros in the table are all defined in `main/dev_info/dev_info.h` (that header does `#include "dev_config.h"`; `dev_config.h` itself only defines the public configuration request URL and defines no KV keys). An NVS key is at most 15 bytes long, and `"accessKeySecert"` is exactly 15 bytes, i.e. at the limit.

### 4.4 Usage Example

```c
#include "joyinside_kv.h"
#include "dev_info.h"
#include "esp_err.h"

joyinside_kv_init();

// Write (default namespace storage)
char botid[] = "bot_12345";
joyinside_kv_set(JOYINSIDE_KV_JOYINSIDE_BOTID, botid, sizeof(botid));

// Read: *len carries the buffer capacity on input and is overwritten with the actual length on success
char buf[64] = {0};
int len = sizeof(buf);
int err = joyinside_kv_get(JOYINSIDE_KV_JOYINSIDE_BOTID, buf, &len);
if (err == ESP_OK) {
    // buf is valid and len is the actual number of bytes
}

// Delete
joyinside_kv_del(JOYINSIDE_KV_JOYINSIDE_BOTID);
```

Business code more often uses the two wrappers provided by `main/dev_info/dev_info.h`:

```c
int get_info_by_key(char *key, char *buf, int len);
int set_info_by_key(char *key, char *buf, int len);
```

They validate the arguments, allocate a temporary buffer from PSRAM and then forward to `joyinside_kv_get()/joyinside_kv_set()`, returning `int` (0 on success).

### 4.5 Behavior Details

- `joyinside_kv_get()` opens the namespace with `NVS_READWRITE`; when the key does not exist it returns `ESP_ERR_NVS_NOT_FOUND` and prints one warning.
- When `*len` is smaller than the actual length, or the actual length is 0, it returns `ESP_ERR_NVS_NOT_ENOUGH_SPACE` and does not write to `buf`; `*len` is updated only on success.
- `joyinside_kv_custom_set()` and `joyinside_kv_custom_del()` open the namespace with `ESP_ERROR_CHECK(nvs_open(...))`, so a failed open aborts directly; `get()` returns an error code instead, which is inconsistent behavior.
- `joyinside_kv_init()` must already have been called before reading; after erasing (`joyinside_kv_erase()`) `nvs_flash_init()`/`joyinside_kv_init()` must be called again.
- NVS has a write/erase endurance and a partition capacity limit, so do not write at high frequency; volume and switch parameters should be written when they change, not periodically.

---

## 5. Mutex: `joyinside_mutex.h` / `.c`

### 5.1 Mechanism

A thin wrapper around the FreeRTOS `xSemaphoreCreateMutex()`, with the handle and the struct memory kept separate: the struct is allocated with `malloc()` from the internal heap and the semaphore is created by FreeRTOS. The mutex is **not recursive**, so locking it twice from the same task deadlocks.

### 5.2 Interface Declarations (verbatim)

```c
typedef struct joyinside_mutex joyinside_mutex_t;

joyinside_mutex_t *joyinside_mutex_create();
void joyinside_mutex_destory(joyinside_mutex_t *mutex);
int joyinside_mutex_lock(joyinside_mutex_t *mutex);
int joyinside_mutex_unlock(joyinside_mutex_t *mutex);
int joyinside_mutex_trylock(joyinside_mutex_t *mutex);
```

| Function | Description |
|----------|-------------|
| `joyinside_mutex_create()` | Allocates and creates; returns `NULL` on failure |
| `joyinside_mutex_destory(mutex)` | Deletes the semaphore and frees the struct; the `destory` in the function name is the source spelling and must be written as is when calling |
| `joyinside_mutex_lock(mutex)` | `xSemaphoreTake(..., portMAX_DELAY)`, `JOYINSIDE_OK` on success, otherwise `JOYINSIDE_ERR_FAIL` |
| `joyinside_mutex_unlock(mutex)` | `xSemaphoreGive()`, `JOYINSIDE_OK` on success, otherwise `JOYINSIDE_ERR_FAIL` |
| `joyinside_mutex_trylock(mutex)` | Waits at most 100 ms (`pdMS_TO_TICKS(100)`), `JOYINSIDE_OK` on success, `JOYINSIDE_ERR_FAIL` on timeout |

### 5.3 Usage Example

```c
joyinside_mutex_t *mutex = joyinside_mutex_create();
if (!mutex) {
    return;
}

if (joyinside_mutex_lock(mutex) == JOYINSIDE_OK) {
    // critical section
    joyinside_mutex_unlock(mutex);
}

if (joyinside_mutex_trylock(mutex) == JOYINSIDE_OK) {
    // lock acquired within 100 ms
    joyinside_mutex_unlock(mutex);
}

joyinside_mutex_destory(mutex);
```

> None of the interfaces check for a `NULL` handle; calling them with a null pointer crashes. A `trylock` timeout returns `JOYINSIDE_ERR_FAIL`, which cannot be distinguished from "the lock is broken", so the application only needs to treat it as "not acquired". `unlock` must be called by the task that holds the lock; calling it from a non-owner is misuse (FreeRTOS may assert), so do not rely on its return value.

---

## 6. Time Utilities: `joyinside_time.h` / `.c`

### 6.1 Interface Declarations (verbatim)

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
    int year;       // year, e.g. 2026
    int month;      // month, 1-12
    int day;        // day, 1-31
    int hour;       // hour, 0-23
    int minute;     // minute, 0-59
    int second;     // second, 0-60
    int weekday;    // weekday, 0-6 (Sunday is 0)
} system_time_t;

int system_time_get(system_time_t *time);

#define UUID_STRING_LEN 36
int uuid_generate(char uuid[UUID_STRING_LEN+1]);
```

In addition, `joyinside_time.c` implements two functions that are **not declared in the header** (used in this project through `extern`):

```c
int joyinside_random_number(int min, int max);  // returns an integer in [min, max]
int joyinside_random();                          // returns the int value of esp_random()
```

### 6.2 Interface Description

| Function | Return/Output | Description |
|----------|---------------|-------------|
| `joyinside_get_tick_ms()` | `uint64_t` | `xTaskGetTickCount() * portTICK_PERIOD_MS`. In this project `CONFIG_FREERTOS_HZ=100`, i.e. a **resolution of 10 ms**; the underlying tick is 32-bit and wraps after about 497 days |
| `joyinside_get_timestamp_ms()` | `uint64_t` | Unix millisecond timestamp converted from `gettimeofday` |
| `joyinside_get_timestamp_sec()` | `uint64_t` | The above milliseconds divided by 1000 |
| `joyinside_timestamp_ms_str(buf)` | String | Decimal millisecond timestamp, written into a 32-byte buffer |
| `joyinside_timestamp_sec_str(buf)` | String | Decimal second timestamp |
| `joyinside_date_ms_str(buf)` | String | Local time `MM-DD HH:MM:SS.mmm` (**no year**) |
| `joyinside_date_sec_str(buf)` | String | Local time `MM-DD HH:MM:SS` (no year, no milliseconds) |
| `joyinside_random_string(str, length)` | `0` on success / `-1` on failure | Takes characters from `1-9a-zA-Z` (**excluding `0`**) and writes `'\0'` at `str[length]`; the buffer must be at least `length + 1` bytes |
| `joyinside_random_number(min, max)` | `int` | `min + esp_random() % (max - min + 1)`; `max < min` is not validated and the modulo introduces a slight bias |
| `joyinside_random()` | `int` | Returns `esp_random()` directly, for seed-type scenarios |
| `system_time_get(time)` | `0` / `-1` | Fills in `system_time_t`; returns `-1` for `NULL`. Other failure paths also return `0` (see 6.4) and cannot be distinguished |
| `uuid_generate(uuid)` | `0` | Generates a 36-character lowercase UUID string and appends `'\0'`; the buffer must be `UUID_STRING_LEN + 1` = 37 bytes |

### 6.3 Usage Example

```c
char date[32];
joyinside_date_sec_str(date);          // e.g. "11-23 12:02:34"

uint64_t ms = joyinside_get_timestamp_ms();

char rand_str[17];
joyinside_random_string(rand_str, 16); // 16-character random string, needs a 17-byte buffer

char uuid[UUID_STRING_LEN + 1];
uuid_generate(uuid);                   // e.g. "3f2a1b4c-5d6e-4f70-8a9b-0c1d2e3f4a5b"

system_time_t tm;
if (system_time_get(&tm) == 0) {
    // tm.year / tm.month / ... / tm.weekday (Sunday is 0)
}
```

### 6.4 Behavior Details

- `joyinside_date_ms_str()` / `joyinside_date_sec_str()` use `localtime_r()`, so the output changes with the local time zone; when the system time is not synchronized the 1970 epoch is shown, so SNTP synchronization must be completed first.
- The implementation of `system_time_get()` has a defect: when `gettimeofday()` or `localtime_r()` fails it does `return false;`, and `false` expands to `0`, which is indistinguishable from success; the source also does not explicitly include `<stdbool.h>` and relies on an indirect include. The application cannot detect this failure path through the return value.
- In `uuid_generate()` the version field is fixed to `4` and the two most significant bits of the variant are fixed to `10` (the first byte falls in `0x80`-`0xBF`), but `time_low`/`time_mid` are taken from the millisecond timestamp rather than being purely random, so only format validity and a low collision probability are guaranteed.
- All `*_str` functions are hard-coded for a 32-byte buffer; passing a smaller buffer overflows.

---

## 7. Timer: `joyinside_timer.h` / `.c`

### 7.1 Mechanism

All `joyinside_timer_t` instances are inserted into a doubly linked list (`DL_*` from `utlist.h`) in order of expiry time (`at`, in ms, based on `joyinside_get_tick_ms()`). At the bottom only one `esp_timer` one-shot timer named `"_global_timer"` is created, and each time only the one that expires "soonest" is started; the expiry callback removes all expired nodes while holding the lock, executes the user callbacks one by one **after unlocking**, and then reschedules. Therefore:

- Timers are **one-shot** and are automatically removed from the list after execution;
- Callbacks run in the `esp_timer` task context, not while holding the lock;
- The time base has a resolution of 10 ms (`CONFIG_FREERTOS_HZ=100`), and expiry detection has up to about 10 ms of jitter.

### 7.2 Interface Declarations (verbatim)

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

| Function | Description |
|----------|-------------|
| `joyinside_timer_init()` | Creates the global object, the mutex and the `esp_timer`; returns `JOYINSIDE_OK` directly when already initialized. On failure it returns `JOYINSIDE_ERR_NO_MEM`, `JOYINSIDE_ERR_FAIL` or the `esp_err_t` of `esp_timer_create()` |
| `joyinside_timer_deinit()` | Deletes the mutex and calls `esp_timer_deinit()`; returns immediately when not initialized |
| `joyinside_timer_create(name, delay_ms, fn, params)` | `fn` and `name` must not be `NULL`; only the first 7 characters of `name` are kept (`char name[8]` inside the struct); when `delay_ms > 0` the timer starts immediately, when 0 it is only created and not started |
| `joyinside_timer_start(timer, delay_ms)` | Restarts the countdown with `delay_ms` and inserts the timer into the list; if it becomes the soonest to expire, the underlying timer is reset |
| `joyinside_timer_stop(timer)` | Removes the timer from the list and stops it; it can also be called safely on a timer whose callback has already run or that was never started |
| `joyinside_timer_reset(timer, delay_ms)` | Removes and re-inserts the timer; `delay_ms == 0` means "as soon as possible" (after about 1 ms), `> 0` is equivalent to `start()` |
| `joyinside_timer_free(timer)` | Calls `stop()` first and then frees the struct; it is allocated from PSRAM so a plain `free()` would also release it, but that leaves the list node behind, so this function must be used |
| `joyinside_timer_debug_check()` | Prints the name and remaining milliseconds of each timer at verbose level |

### 7.3 Usage Example

```c
#include "joyinside_timer.h"

static void on_timeout(joyinside_timer_t *timer, void *params)
{
    // one-shot: call reset/start here again if periodic execution is needed
    // do not free the timer itself here
}

void timer_demo(void)
{
    joyinside_timer_init();

    // Create and fire after 5 seconds
    joyinside_timer_t *timer = joyinside_timer_create("mytimer", 5000, on_timeout, NULL);
    if (!timer) {
        return;
    }

    // Restart the countdown at 3 seconds
    joyinside_timer_reset(timer, 3000);

    // Stop, then free
    joyinside_timer_stop(timer);
    joyinside_timer_free(timer);

    joyinside_timer_deinit();
}
```

Typical uses in this project: `main/main.c` calls `joyinside_timer_create("chat_timer", 0, chat_timeout, NULL)` to create a timer that is not started and then calls `joyinside_timer_reset()` when the dialogue state changes; `main/xiot_cloud/timestamp_calc.c` uses a timer for the time synchronization timeout; `main/prox_wakeup/` uses two timers for wake-up detection and the device-deletion delay respectively.

### 7.4 Behavior Details and Limits

1. **Name truncation**: only the first 7 bytes of `name` are copied, so `"time_sync_timer"` actually shows as `"time_sy"`; do not rely on the full name when debugging.
2. **Mixed return values**: `start()`/`stop()`/`reset()` return `int` with 0 for success; when `start()` needs to reset the underlying timer it returns the `esp_err_t` of `esp_timer_start_once()` directly, so the failure codes belong to `ESP_ERR_*` rather than `JOYINSIDE_ERR_*`.
3. **`reset(timer, 0)` is not synchronous**: the node is inserted with the current tick, and `timer_update()` corrects 0 ms to 1 ms before starting `esp_timer`, so the callback actually runs about 1 ms later from the `esp_timer` task.
4. **`deinit()` is incomplete**: it only deletes the mutex and calls `esp_timer_deinit()`; it does not free `_global_timer`, does not delete the `esp_timer` handle and does not set the global pointer to `NULL`. Calling `init()` after `deinit()` returns 0 directly because "already initialized", but the mutex is no longer valid; calling `deinit()` again deletes it a second time. The current implementation is only suitable for the "initialize once, run until reboot" scenario.
5. **Failure paths**: `joyinside_timer_init()` dereferences `_global_timer` (which is `NULL`) to check `mutex` when allocating the global object fails, which is a defect; `joyinside_timer_create()` returns `NULL` when `delay_ms > 0` and starting fails, but does not free the timer that was already allocated.
6. **`init()` is mandatory first**: apart from `create(delay_ms = 0)`, `start/stop/reset/free/debug_check` all access the global `_global_timer` directly, so calling them without initialization crashes; `create()` also goes straight to `start()` when `delay_ms > 0`. `debug_check()` additionally dereferences `_global_timer->head`, so it crashes as well when not initialized.
7. **Callback constraints**: callbacks run in the `esp_timer` task (8192-byte stack, see `CONFIG_ESP_TIMER_TASK_STACK_SIZE`) and must not block for long; do not free "other timers that are still in the list" inside a callback, or list traversal will be invalidated. `main/main.c` in this project also notes that heavy statistics must go in a dedicated task and must not be attached to timer callbacks.

---

## 8. Typical Usage Scenarios

Initialization order (consistent with `main/main.c`):

```c
#include "joyinside_event.h"
#include "joyinside_kv.h"
#include "joyinside_timer.h"

static void heartbeat(joyinside_timer_t *t, void *arg)
{
    // do something
    joyinside_timer_reset(t, 30000);   // reset the one-shot timer in the callback to make it periodic
}

static void on_connected(int eventid, void *data)
{
    // handling after the cloud connection succeeds
}

void app_demo(void)
{
    joyinside_kv_init();       // 1. storage
    joyinside_event_init(0);   // 2. events (0: app_main doubles as the event loop)
    joyinside_timer_init();    // 3. timers

    // Register the event
    joyinside_event_register(JOYINSIDE_EVENT_AI_CLOUD_CONNECTED, on_connected, NULL);

    // Create the 30-second periodic task
    joyinside_timer_t *hb = joyinside_timer_create("heartbeat", 30000, heartbeat, NULL);
    if (!hb) {
        return;
    }

    // Event loop
    while (1) {
        joyinside_event_run();
    }
}
```

---

## 9. Notes

1. **Initialization order**: KV -> events -> timers; all three must be completed before business use, and the event bus and the timer must be initialized only once.
2. **Thread safety**: timer list operations hold the lock in `start/stop/reset` and callbacks run outside the lock, so they can be called across tasks; the event bus communicates across tasks through the queue, but the registration list itself has no lock, so registration should happen during startup; `joyinside_kv_*` thread safety is guaranteed by NVS itself.
3. **Memory sources**: event objects/callback nodes, timer structs and the timer global object use PSRAM (`MALLOC_CAP_SPIRAM`); the mutex struct uses the internal heap via `malloc()`.
4. **Event uniqueness**: only one callback can be registered per `eventid`; a duplicate registration returns `JOYINSIDE_ERR_INVALID_ARG`.
5. **Error code convention**: success is always 0; failure codes differ by module (events use `joyinside_err_t`, KV uses `esp_err_t`, mutex/timer use `JOYINSIDE_ERR_*` or `esp_err_t`).
6. **Historical naming baggage**: the spellings `joyinside_mutex_destory()`, `JOYINSDIE_KV_*`, `jOYINSIDE_KV_CHAT_PERSISTENT_DIALOGUE`, `NEAEBY` and `Secert` are all as they are in the source; documentation and call sites must stay consistent with them, and a global replacement is required before refactoring.

---

## Related documents

- [Components module API](components.md)
- [API reference](api-reference.md)
- [main module API](main.md)
- [Quick start](quick-start.md)
- [Log module](log.md)

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
