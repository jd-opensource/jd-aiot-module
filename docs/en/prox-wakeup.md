# Proximity Wake-up (UDP multicast arbitration + RMS threshold)

> English | [简体中文](../prox-wakeup.md)

When several identical speakers are placed in the same room and the user says the wake word once, the ideal outcome is that **only the nearest one answers**. `main/prox_wakeup/` is this "proximity wake-up" implementation: after being woken up, a device broadcasts its own microphone loudness (RMS) and priority over **UDP multicast**, collects the neighbors' broadcasts within a 300 ms arbitration window, and after comparing them decides whether it really enters the dialogue. This document describes the arbitration principle, the multicast protocol, RMS calculation and vendor differences, the current build state and debugging methods.

---

## 1. Overview

Proximity wake-up has two layers:

| Layer | Module | Responsibility |
|----|------|------|
| Loudness measurement | `mic/prox_wakeup_mic.c` | Compute the RMS of the two microphones per frame, keep a 16-frame cache, average the first 8 frames, then apply a vendor-parameterized linear fit |
| Arbitration communication | `udp/prox_wakeup_udp.c` | Multicast the local `(rms, priority)`, receive neighbor broadcasts, compare after 300 ms and decide whether to wake up locally |
| Parameter selection | `rms_config/rms_config.c` | Select the default RMS fit parameters and the "proximity wake-up default switch" per vendor Kconfig |
| BLE variant | `ble/*` | An early variant of the same idea based on BLE advertising, **not built** (see 2.1) |

Trigger condition (`main/audio/audio.c`): only when AFE reports `ESP_GMF_AFE_EVT_WAKEUP_START` and both `voice_wakeup_get()` and `voice_wakeup_nearby_get()` are true and Wi-Fi is connected does the proximity wake-up flow run; otherwise the device enters the dialogue directly.

The arbitration rule in one sentence: **the larger RMS wins; if the RMS is equal the larger priority wins; if both are equal the local device wins**. Normally, therefore, only one device enters the dialogue at a time.

---

## 2. Directory Structure and Data Structures

```text
main/prox_wakeup/
├── udp/
│   ├── prox_wakeup_udp.c      # multicast send/receive, arbitration window, device table maintenance
│   ├── prox_wakeup_udp.h      # multicast address/port, window macros, 4 public functions
│   ├── prox_wakeup_udp_dev.c  # neighbor device singly linked list (LL_* macros + mutex)
│   └── prox_wakeup_udp_dev.h  # prox_wakeup_udp_dev_t and list API
├── mic/
│   ├── prox_wakeup_mic.c      # RMS calculation, cache, fitting, KV read/write
│   └── prox_wakeup_mic.h      # 5 public functions, GET_FLOAT macro
├── rms_config/
│   ├── rms_config.c           # default parameters per vendor macro
│   └── rms_config.h           # prox_wakeup_rms_params and 2 functions
└── ble/                       # not built (see below)
```

### 2.1 Build State of the BLE Directory

The `SRCS` of `main/CMakeLists.txt` lists only:

```cmake
"prox_wakeup/udp/prox_wakeup_udp.c"
"prox_wakeup/udp/prox_wakeup_udp_dev.c"
"prox_wakeup/mic/prox_wakeup_mic.c"
"prox_wakeup/rms_config/rms_config.c"
```

The 4 files under `prox_wakeup/ble/` **appear in no CMakeLists** and are not included by any other source file, so they are **not built and take no firmware space**. Moreover, line 111 of `prox_wakeup_ble.c` references the UDP module's internal `static` variable `s_prox_udp_params.del_timer`, so adding it to the build directly fails to compile with an undeclared identifier — enabling the BLE variant later requires refactoring that coupling first. The BLE variant's window macros also differ from UDP's (`PROX_WAKEUP_DET_WINDOW_MS` is 1000 for BLE versus 300 for UDP), and it compares volume rather than RMS.

### 2.2 Neighbor Device Table

```c
typedef struct prox_wakeup_udp_dev {
    struct prox_wakeup_udp_dev *next;
    char *ip_addr;
    uint8_t priority;
    int32_t rms;
} prox_wakeup_udp_dev_t;
```

- The list head is `prox_udp_dev_list`, protected by `dev_mutex` (`joyinside_mutex_create()`).
- The key is the **IP string**: `find_prox_dev()` looks up with `strcmp` and, if the device exists, only updates `priority`/`rms`; otherwise it `malloc`s a new node and copies the IP.
- Deletion uses `LL_DELETE` plus freeing of `ip_addr` and the node; `del_all()` clears the whole table and `get_cnt()` counts with `LL_COUNT` (used to decide whether the window is "reduced"; the current reduction is 0, see 6.1).

### 2.3 Global State

A `static` structure inside `prox_wakeup_udp.c` holds the runtime state:

```c
static struct {
    bool wakeup_udp_inited;
    int send_fd;
    int recv_fd;
    bool det_timer_started;
    uint8_t local_priority;
    float local_rms;
    uint8_t my_priority_to_compare;
    int32_t my_rms_to_compare;
    joyinside_timer_t *det_timer;
    joyinside_timer_t *del_timer;
    det_result_cb_t cb;
} s_prox_udp_params;
```

When the multicast is sent, `get_nge_data()` copies `my_priority_to_compare` / `my_rms_to_compare` from the `local_*` values and caches them; arbitration compares against the cached values, which guarantees that "the value the local device sent" and "the value the local device compares with" are the same.

### 2.4 RMS Parameters

```c
enum {
    RMS_FUNC_TYPE_LINEAR = 1,     //straight line
    RMS_FUNC_TYPE_PARABOLIC = 2,  //parabola
};

typedef struct {
    uint8_t fcun_type;
    int32_t param1;
    int32_t param2;
    int32_t param3;
} prox_wakeup_rms_params;

extern prox_wakeup_rms_params rms_params_used;
```

`param1`/`param2` are fixed-point integers, divided by `1.0` and `100.0` respectively when used; the `fcun_type == RMS_FUNC_TYPE_PARABOLIC` branch currently returns `INVALID_RMS` (0) directly.

### 2.5 Multicast Packet Format

Send (`send_nge_msg()`, 6 bytes in total):

| Offset | Length | Content |
|------|------|------|
| 0 | 1 | Message type `NGE_MSG_ID` (`0x10`) |
| 1 | 1 | `local_priority` (priority score) |
| 2 | 4 | `(int32_t)local_rms`, **big-endian** (`put_be32_int()`) |

The receiver parses the same layout: `udp_recv_db()` first takes `data[0]` as the type and hands the remaining 5 bytes to `parse_nge_msg()`; it only processes packets whose length is **exactly 5** (`NEG_MSG_DATA_LEN`) and drops everything else. `get_be32_int()` performs the big-endian restoration.

---

## 3. Initialization Order

`prox_wakeup_udp_init()` is called in the **Wi-Fi connection flow** (`wifi_connect_start()` in `main/main.c`, right after `wifi_manager_init()`, `joyinside_cloud_init(NULL, NULL)` and `joyinside_iot_cloud_init()`). Inside the function the order is:

1. If `wakeup_udp_inited` is already true, return 0 directly (idempotent);
2. `udp_sender_init()`: create a `SOCK_DGRAM`, set `IP_MULTICAST_TTL = 1` and `IP_MULTICAST_IF = INADDR_ANY`; `udp_receiver_init()`: bind `INADDR_ANY:10086` and join `239.0.0.100` with `IP_ADD_MEMBERSHIP`;
3. create two `joyinside_timer_t`: `"wake_det"` (arbitration window) and `"del_dev"` (device table aging);
4. `prox_wakeup_mic_init()`: read KV parameters, initialize the two RMS caches, create the mutex; `prox_wakeup_udp_dev_init()`: create the device table mutex;
5. `xTaskCreatePinnedToCoreWithCaps(udp_task, "udp", 16 * 1024, NULL, 1, NULL, 1, MALLOC_CAP_SPIRAM)`: 16 KB stack, priority 1, pinned to **Core 1**, stack in PSRAM;
6. set `wakeup_udp_inited = true`.

`udp_task()` is a blocking receive loop: `while (wakeup_udp_inited) udp_receiver_recv(recv_fd, rx_buf, sizeof(rx_buf));`, where `rx_buf` is only 32 bytes (`UDP_RX_BUF_SIZE`); each received packet is parsed and the device table updated.

The **default switch** of proximity wake-up is decided during `read_init_info()`: it first takes `rms_config_get_init_enable_state()` (vendor default) and then overrides it from the KV with `get_info_by_key(JOYINSIDE_KV_NEAEBY_WAKEUP, ...)`. The cloud can change it through the property `SRV_JOYINSIDE_PROP_NEARBY_WAKEUP_ID` by calling `voice_wakeup_nearby_set()`, which also writes back to the KV.

---

## 4. Public APIs

### 4.1 `prox_wakeup_udp.h`

| Function | Description | Return value |
|------|------|--------|
| `int prox_wakeup_udp_init(void)` | Initialize multicast send/receive, timers, microphone statistics and the receive task | `0` on success, `-1` on failure |
| `int prox_wakeup_udp_deinit(void)` | Close the sockets, free the timers and the device table | `0` on success |
| `void prox_wakeup_udp_set_local_rms(int dev_type, bool net_avai, float rms)` | Compute and cache the local priority and RMS | None |
| `int prox_wakeup_udp_start_det_window(det_result_cb_t cb)` | Start the arbitration window and send the local broadcast | `0` on success; `-1` if a window is in progress or start/send fails |

```c
#define MULTICAST_GROUP_IP  "239.0.0.100"
#define MULTICAST_PORT      10086
#define PROX_WAKEUP_DET_WINDOW_MS (300)

typedef void (*det_result_cb_t)(bool need_wakeup);

enum {
    PROX_DEV_TYPE_S3_MODULE,
    PROX_DEV_TYPE_P2,
    PROX_DEV_TYPE_P5,
    PROX_DEV_TYPE_OTHERS,
};
```

The callback parameter `need_wakeup == true` means the local device is the "nearest/highest-priority" one and should enter the dialogue.

### 4.2 `prox_wakeup_udp_dev.h`

| Function | Description |
|------|------|
| `prox_wakeup_udp_dev_t *prox_wakeup_udp_dev_add(const char *ip_addr, uint8_t priority, int32_t rms)` | Add or update a neighbor (deduplicated by IP) |
| `void prox_wakeup_udp_dev_foreach(void (*func)(prox_wakeup_udp_dev_t *dev, void *arg), void *arg)` | Iterate the device table while holding the lock |
| `void prox_wakeup_udp_dev_del_all(void)` | Clear the device table |
| `int prox_wakeup_udp_dev_get_cnt(void)` | Number of devices |
| `int prox_wakeup_udp_dev_init(void)` | Create the mutex |
| `int prox_wakeup_udp_dev_deinit(void)` | Clear the table and destroy the mutex |

### 4.3 `prox_wakeup_mic.h`

| Function | Description |
|------|------|
| `int prox_wakeup_mic_init(void)` | Read KV parameters, clear the caches, create the mutex |
| `int prox_wakeup_mic_deinit(void)` | Destroy the mutex |
| `void prox_wakeup_mic_update_rms(const int16_t *comb_mic_pcm, int samples, uint8_t chn_cnt)` | Update both RMS values from each PCM frame (thread-safe) |
| `float prox_wakeup_mic_get_fixed_rms(void)` | Get the current "stable RMS" used for arbitration |
| `void prox_wakeup_mic_set_rms_params(const prox_wakeup_rms_params *params)` | Change the parameters at runtime and persist them |

```c
#define GET_FLOAT(n) (float)(n / 100.0f)
```

### 4.4 `rms_config.h`

| Function | Description |
|------|------|
| `bool rms_config_get_init_enable_state(void)` | Whether this vendor enables proximity wake-up by default |
| `void rms_config_printf_vendor(void)` | Print the currently selected vendor macro name |

The BLE variant (`prox_wakeup_ble_init()`, `prox_wakeup_ble_start()`, `prox_wakeup_ble_stop()`, `prox_wakeup_ble_set_local_volume()`, `prox_wakeup_ble_start_det_window()`) only has header declarations and is **not built and not callable**.

---

## 5. Runtime Flows

### 5.1 End-to-end Sequence

```mermaid
sequenceDiagram
    participant Audio as audio.c
    participant Mic as prox_wakeup_mic
    participant UDP as prox_wakeup_udp
    participant Net as LAN multicast

    Audio->>Mic: AFE WAKEUP_START → prox_wakeup_mic_get_fixed_rms()
    Audio->>UDP: prox_wakeup_udp_set_local_rms(S3,true,rms)
    Audio->>UDP: prox_wakeup_udp_start_det_window(cb)
    UDP->>Net: send NGE (type=0x10, priority, rms big-endian)
    Net->>UDP: neighbors send NGE back → prox_wakeup_udp_dev_add(ip, priority, rms)
    Note over UDP: 300 ms arbitration window
    UDP->>Audio: window expires → cb(need_local_need_wakeup())
    Note over Audio: true → chat_capture_set + JOYINSIDE_WAKEUP_EVENT<br/>false → the local device stays silent
```

### 5.2 Local Priority Scoring

`prox_wakeup_udp_set_local_rms()` composes an 8-bit priority from **device type + network availability + random number**:

| Item | Value |
|----|------|
| `PROX_DEV_TYPE_S3_MODULE` | 20 (`DEV_TYPE_S3_SCORE`) |
| `PROX_DEV_TYPE_P2` | 30 (`DEV_TYPE_P2_SCORE`) |
| `PROX_DEV_TYPE_P5` | 40 (`DEV_TYPE_P5_SCORE`) |
| Others/unknown | 0 |
| Network available (`net_avai`) | 40 (`NET_AVAI_SCORE`) |
| Random jitter | `esp_random() % 10 + 1`, i.e. 1–10 |

So when the firmware actually passes `PROX_DEV_TYPE_S3_MODULE, true`, the priority falls in **61–70** (20 + 40 + 1–10); the theoretical maximum is 90. The purpose of the random jitter is to break ties between units of the same model and the same loudness, avoiding several of them answering at once. The RMS is cached the same way: `local_rms = rms` (a `float`), truncated to `(int32_t)` and sent big-endian.

### 5.3 Arbitration Window and Comparison

`prox_wakeup_udp_start_det_window()`:

1. If `det_timer_started` is true, return `-1` (no restart before the window ends);
2. compute the window length: `(dev_cnt > 0) ? (300 - 0) : 300`, i.e. **always 300 ms** (`DET_TIME_SUB_MS` is 0);
3. save the callback and `joyinside_timer_start(det_timer, 300)`;
4. send one NGE multicast and return the send result.

When the window expires, `wakeup_det_timer_cb()`:

```c
s_prox_udp_params.det_timer_started = false;
if (s_prox_udp_params.cb) {
    s_prox_udp_params.cb(need_local_need_wakeup());
}
prox_wakeup_udp_dev_del_all();
start_dev_del_timer(DEV_DEL_TIME_OUT_SHORT_MS);   // 2000 ms
```

The comparison logic is in `get_wakeup_dev()`, for each neighbor:

```c
if (my_rms > dev->rms) return;              // neighbor is weaker, do not count
else if (my_rms < dev->rms) { *count += 1; return; }  // neighbor is stronger, count it
if (my_priority > dev->priority) return;    // same RMS, neighbor has lower priority
else if (my_priority < dev->priority) { *count += 1; return; }
// both equal: the local device wins
```

`need_local_need_wakeup()` returns `count == 0`. **Note that `count` counts the neighbors that are strictly stronger than the local device**; neighbors equal to it do not suppress it.

### 5.4 Device Table Aging

- For every valid NGE received (length 5), besides updating the device table, `joyinside_timer_reset(del_timer, 3000)` is called (`DEV_DEL_TIME_OUT_LONG_MS`);
- After arbitration ends and the device table has been cleaned, a 2000 ms (`DEV_DEL_TIME_OUT_SHORT_MS`) delayed cleanup is started as a fallback, removing residual nodes that arrive only after the window ended;
- the expiry callback `del_timer_cb()` simply calls `prox_wakeup_udp_dev_del_all()`.

---

## 6. Configuration

### 6.1 Macros and Constants

| Macro | Value | Location | Purpose |
|----|-----|------|------|
| `MULTICAST_GROUP_IP` | `"239.0.0.100"` | `prox_wakeup_udp.h` | Multicast group address |
| `MULTICAST_PORT` | `10086` | `prox_wakeup_udp.h` | Multicast port (same port for send and receive) |
| `PROX_WAKEUP_DET_WINDOW_MS` | 300 | `prox_wakeup_udp.h` | Arbitration window (milliseconds) |
| `PROX_UDP_TTL` | 1 | `prox_wakeup_udp.c` | Multicast TTL, confining it to the same subnet |
| `NGE_MSG_ID` | `0x10` | `prox_wakeup_udp.c` | Message type |
| `NEG_MSG_DATA_LEN` | 5 | `prox_wakeup_udp.c` | Length after removing the type byte |
| `NEG_MSG_LEN` | 6 | `prox_wakeup_udp.c` | Send buffer length |
| `UDP_RX_BUF_SIZE` | 32 | `prox_wakeup_udp.c` | Receive buffer |
| `DET_TIME_SUB_MS` | 0 | `prox_wakeup_udp.c` | Window reduction (currently always 0) |
| `DEV_DEL_TIME_OUT_LONG_MS` | 3000 | `prox_wakeup_udp.c` | Refresh the device lifetime after an NGE is received |
| `DEV_DEL_TIME_OUT_SHORT_MS` | 2000 | `prox_wakeup_udp.c` | Fallback cleanup delay after arbitration ends |
| `DEV_TYPE_S3_SCORE` | 20 | `prox_wakeup_udp.c` | S3 module priority score |
| `DEV_TYPE_P2_SCORE` | 30 | `prox_wakeup_udp.c` | P2 priority score |
| `DEV_TYPE_P5_SCORE` | 40 | `prox_wakeup_udp.c` | P5 priority score |
| `NET_AVAI_SCORE` | 40 | `prox_wakeup_udp.c` | Bonus for network availability |
| `MAX_RAND_SCORE` | 10 | `prox_wakeup_udp.c` | Random jitter ceiling (1–10 actually used) |
| `PCM_FRAME_CNT` | 16 | `prox_wakeup_mic.c` | Number of frames in the RMS ring cache |
| `DET_PCM_FRAME_CNT` | 8 | `prox_wakeup_mic.c` | Number of leading frames used for the mean |
| `MIC1_IDX` / `MIC2_IDX` | 0 / 2 | `prox_wakeup_mic.c` | The two channels used in the 4-channel interleaved PCM |
| `INVALID_RMS` | 0 | `prox_wakeup_mic.c` | Return value of the parabolic branch |

Task parameters: `udp_task`, stack `16 * 1024`, priority 1, Core 1, `MALLOC_CAP_SPIRAM`.

### 6.2 RMS Calculation and Vendor Parameters

A single frame of input comes from the capture callback of `audio.c` (the capture side uses Opus at 16 kHz, 4 channels, `frame_duration = 60` ms, `PLAY_FRAME_CHANNEL = 4`), i.e. 960 samples per channel. `calc_rms()` normalizes by `1/32768` and then picks a single channel with `i += chn_cnt`, returning `sqrt(sum / (samples / chn_cnt))`.

`get_fitting_rms()` implements only the linear branch:

```c
float k = param1 / 1.0, b = param2 / 100.0;
return k * rms + b;          // fcun_type == RMS_FUNC_TYPE_LINEAR
```

The default parameters are selected per vendor (`rms_config.c`, decided at compile time):

| Vendor Kconfig | `param1` | `param2` | `param3` | Proximity wake-up on by default |
|--------------|----------|----------|----------|------------------|
| `CONFIG_VENDOR_HUIDA_TOILET` | 298000 | 49118 | 0 | Yes |
| `CONFIG_VENDOR_HUIPU_DESK_LAMP` | 23000 | 80880 | 0 | Yes |
| `CONFIG_VENDOR_MULINSEN_TRACK_SOCKET` | 17000 | 100165 | 0 | Yes |
| Others (`#else`, `VENDOR_DEFAULT`) | 100000 | 0 | 0 | No |

The `fcun_type` of all four branches is `RMS_FUNC_TYPE_LINEAR` (1). `rms_config.c` chains the vendor macros with `#elifdef` (C23 syntax), so **a single firmware can only hit one branch**.

Algorithm of `prox_wakeup_mic_get_fixed_rms()`: take the lock and copy both 16-frame caches out (to avoid holding the lock while sorting) → sort each in descending order → take the mean of the first 8 frames of each (`DET_PCM_FRAME_CNT`) → return the larger of the two means. The cache is filled frame by frame, so 16 frames × 60 ms ≈ **960 ms** of sliding history, out of which arbitration uses the loudness peak of roughly the most recent 480 ms.

### 6.3 Kconfig and KV

| Item | Value/key | Description |
|----|-------|------|
| Vendor macro | `CONFIG_VENDOR_HUIDA_TOILET` etc. | See `choice VENDOR_CHOICE` in `main/Kconfig.projbuild` |
| Proximity wake-up default | `rms_config_get_init_enable_state()` | Only the 3 vendors above return `true` |
| Switch persistence | `JOYINSIDE_KV_NEAEBY_WAKEUP` = `"nw"` | `bool`, updated when the cloud property is written |
| RMS parameter persistence | `JOYINSIDE_KV_DEV_MIC_RMS` = `"mic_r"` | `prox_wakeup_rms_params` structure blob |
| Voice wake-up master switch | `JOYINSIDE_KV_VOICE_WAKEUP` = `"vw"` | When off, proximity wake-up is not entered |

At startup `set_rms_params()` first copies `rms_params_used` (the vendor default) into memory and then tries to override it from `"mic_r"`; on read failure it calls `rms_config_printf_vendor()` to print the vendor macro name actually in effect.

---

## 7. Typical Usage

### 7.1 Integration in the Manner of `audio.c`

```c
static void wakeup_det_result_cb(bool need_wakeup)
{
    if (need_wakeup) {
        chat_status_set(true);
        chat_capture_set(true);
        joyinside_set_event(JOYINSIDE_WAKEUP_EVENT);
    }
}

/* capture callback: feed RMS only when proximity wake-up is on and the network is up */
if (ret == ESP_OK && voice_wakeup_nearby_get() && wifi_manager_is_connected()) {
    int chunk_size = data_size / (PLAY_FRAME_CHANNEL * sizeof(int16_t));
    prox_wakeup_mic_update_rms((int16_t *)data, (chunk_size * PLAY_FRAME_CHANNEL), PLAY_FRAME_CHANNEL);
}

/* AFE WAKEUP_START branch: start arbitration */
if (voice_wakeup_get() && voice_wakeup_nearby_get() && wifi_manager_is_connected()) {
    prox_wakeup_udp_set_local_rms(PROX_DEV_TYPE_S3_MODULE, true, prox_wakeup_mic_get_fixed_rms());
    prox_wakeup_udp_start_det_window(wakeup_det_result_cb);
} else {
    chat_status_set(true);
    chat_capture_set(true);
    joyinside_set_event(JOYINSIDE_WAKEUP_EVENT);
}
```

### 7.2 Adjusting the RMS Fit Parameters at Runtime

The parameters are delivered by the audio parameter command of the UART (`protocol_audio_params()` in `main/uart_protocol/protocol.c`): after the microphone gain and AEC parameters come `fcun_type` (1 byte) + `param1`/`param2`/`param3` (4 bytes each, big-endian `int32_t`), and finally it calls:

```c
prox_wakeup_mic_set_rms_params(&params);   /* writes KV "mic_r" only if different from the current values */
```

For the field meanings see [UART protocol](uart-protocol.md). The parameters take effect immediately without a reboot.

### 7.3 Manually Triggering One Arbitration (Debugging)

```c
prox_wakeup_udp_set_local_rms(PROX_DEV_TYPE_S3_MODULE, true, 123.0f);
int rc = prox_wakeup_udp_start_det_window(wakeup_det_result_cb);
/* rc == 0: multicast sent and the 300 ms window started; rc == -1: window in progress or timer/send failed */
```

---

## 8. Debugging Methods

1. **Turn on verbose logging**: run `log_level 1` (debug) or `log_level 0` (verbose) on the UART console; the log level is also written to the KV `"log_l"`. See [Log module](log.md).
2. **Key log strings** (`joyinside_log_info`):
   - `prox wakeup udp init start!` / `prox wakeup udp init completed!`
   - `UDP multicast sender initialized, target: 239.0.0.100:10086` / `UDP multicast receiver initialized, joined group: ...`
   - `start det window` / `det timer started`
   - `recv nge data` / `get rms:<n>` / `add new wakeup udp dev, pri:<p>, rms:<r>, ip_addr:<ip>`
   - `det timer timeout, my rms:<r>, priority:<p>` / `dev del timer timeout` / `wakeup result:1` (from `audio.c`)
3. **Capture multicast packets**: run `sudo tcpdump -i any -n udp port 10086` on a PC; each device should have one 6-byte packet (type `0x10` + priority + 4-byte big-endian RMS). If you only see packets from the local device and none from the neighbors, check the AP's client isolation/multicast forwarding first.
4. **Check priority and RMS**: the `det timer timeout` and `dev rms:<r>, priority:<p>` logs give the values that took part in the comparison directly; combined with the vendor parameters you can infer whether the thresholds are appropriate.
5. **Console helper commands**: `ps` (confirm the `udp` task exists), `wake_up` (wake word self-test), `wifi status` (confirm the device is online; proximity wake-up is enabled only when online).

---

## 9. Notes and Edge Cases

1. **Only works within the same subnet**. The multicast TTL is fixed at 1, and the receiver binds `INADDR_ANY:10086` and joins `239.0.0.100`; crossing network segments, AP client isolation, and routers that only forward unicast all break arbitration (which shows up as "several devices answer at once" or "none of them answers").
2. **The window is only 300 ms and the broadcast is sent once**. `send_nge_msg()` does not retransmit; if network jitter makes a device's packet arrive later than 300 ms, that device is not counted in the comparison. `DET_TIME_SUB_MS` is 0, so the "reduction" branch for `dev_cnt > 0` never actually takes effect.
3. **Only a strict greater value suppresses**. Two devices with both identical RMS and identical priority each consider themselves the winner and wake up at the same time; the random jitter (1–10) only lowers the probability and does not guarantee uniqueness.
4. **The device table is keyed by IP**. If a device changes IP (a DHCP lease change), the old node stays in the table until it ages out after 2–3 seconds; behind a reverse proxy/NAT, all devices may present the same IP, causing entries to overwrite each other.
5. **The failure path of `prox_wakeup_udp_init()` does not reclaim resources**. The error branch calls `prox_wakeup_udp_deinit()`, but at that point `wakeup_udp_inited` is still `false`, so deinit returns immediately and the sockets/timers/mutexes already created are never released. Watch out for resource leaks when "connection failure — reconnect" repeats.
6. **`prox_wakeup_mic_get_fixed_rms()` does not null-check the mutex**. Calling it before `prox_wakeup_mic_init()` or after `prox_wakeup_mic_deinit()` locks a `NULL` mutex. In the normal sequence, `prox_wakeup_udp_init()` ensures the microphone module is initialized first.
7. **RMS is low when the cache is not warmed up**. Right after power-up or right after proximity wake-up is enabled, most of the 16-frame cache may be 0, `get_fixed_rms()` reads low, and the local device easily "loses" to neighbors in arbitration. In frequent-wake scenarios it is advisable to keep capture running continuously.
8. **Only valid lengths enter the table**. `parse_nge_msg()` requires the length after removing the type byte to be exactly 5; any other length (including future extension fields) is ignored, so the protocol is not forward compatible.
9. **The arbitration window is not reentrant**. While `det_timer_started` is true, a second `prox_wakeup_udp_start_det_window()` returns `-1` directly and the callback is not replaced; of two consecutive wake words only the first takes effect.
10. **`rms` of `set_local_rms()` is a `float` and is truncated to `int32_t` when sent**. Extremely large values are truncated; the normal linear fit output is far below `INT32_MAX`, so the actual risk is low.
11. **The BLE variant is unusable**. Although the directory is in the repository, it is not built and has symbol coupling with the UDP module, so it cannot be enabled by changing Kconfig; BLE arbitration would have to be ported separately.

---

## Related documents

- [main module API](main.md)
- [API reference](api-reference.md)
- [Components module API](components.md)
- [Audio pipeline (capture frames and RMS input)](audio-pipeline.md)
- [Debug tools](debug-tools.md)
- [Utility library (joyinside_timer / joyinside_mutex)](util.md)
- [Timers and Scheduler](scheduler.md)
- [UART protocol (audio parameter command)](uart-protocol.md)
- [Log module](log.md)
- [Quick start](quick-start.md)

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
