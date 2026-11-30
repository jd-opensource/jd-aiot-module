# 调试工具

> [English](en/debug-tools.md) | 简体中文

本文汇总固件自带的四类调试手段：UDP 双路录音旁路、端到端时延探针、任务/内存/Socket
监控，以及 `joyinside>` 控制台命令；同时给出配套的 PC 上位机 `tools/recorder_tool/`
用法与 UDP 协议。所有端口、宏、函数签名均取自仓库代码。

---

## 1. 概述

| 工具 | 源文件 | 是否参与编译 | 适用场景 |
|------|--------|--------------|----------|
| UDP 双路录音 | `main/recorder/udp_recorder.c/.h` | **否**（不在 `CMakeLists.txt` 的 `SRCS` 中） | 抓取原始 MIC 与 AFE 后音频，分析音质与误/漏唤醒 |
| 时延探针 | `main/lat_probe.c/.h` | 是（受 `CONFIG_TD_ENABLE_DEBUG_LOG` 控制，默认关闭） | 测量唤醒→开麦（W）、闭嘴→ASR 终态（X）、终态→首包 TTS（Y） |
| 任务/Socket 监控 | `main/task_monitor.c/.h` | 是 | 观察任务栈水位、CPU 占用、LWIP socket 泄漏 |
| 控制台命令 | `main/main.c` | 是 | 现场查询版本、内存、WiFi 状态、音量、TTS、pid 配置 |
| UDP 音频镜像 | `main/audio/udp_sender.c/.h` | 是 | 把上行的每一帧 OPUS 镜像到 PC（当前被开关宏禁用） |
| PC 上位机 | `tools/recorder_tool/audio_tool.py` | — | 配合 UDP 录音，接收两路音频并写 WAV |

---

## 2. 架构与目录

```text
main/
├── recorder/udp_recorder.c / .h    # 双路 UDP 录音旁路（未编译）
├── lat_probe.c / .h                # 端到端时延探针
├── task_monitor.c / .h             # 任务信息、Socket 统计
├── audio/udp_sender.c / .h         # 上行音频 UDP 镜像
└── main.c                          # joyinside> 控制台（esp_console REPL）
tools/
└── recorder_tool/
    ├── audio_tool.py               # tkinter 上位机（仅标准库）
    ├── build_exe.bat               # PyInstaller 打包脚本
    └── README.md                   # 工具说明与协议对照
```

### 2.1 编译参与情况（`main/CMakeLists.txt`）

- `task_monitor.c`、`lat_probe.c`、`audio/udp_sender.c` 明确列在 `SRCS` 中；
- `recorder/udp_recorder.c` **未列入 `SRCS`**，只有 `INCLUDE_DIRS` 含 `./recorder`。
  仓库内也没有任何 `udp_recorder_init()` / `udp_recorder_feed_*()` 调用点。
  因此**当前固件不产生 UDP 录音数据**；需要使用时必须先把该文件加入 `SRCS`
  并在 `app_main` 调用 `udp_recorder_init()`（见 8.1）。
- `lat_probe.c` 在 `CONFIG_TD_ENABLE_DEBUG_LOG` 关闭时整体为空翻译单元，
  `lat_probe.h` 把全部接口降级为宏空操作。

---

## 3. 关键数据结构

### 3.1 录音上下文 `recorder_ctx_t`（`udp_recorder.c`）

```c
typedef struct {
    bool inited;
    volatile bool peer_known;
    volatile bool pc_recording;
    volatile uint32_t last_hb_ms;

    int audio_sock;
    int hb_sock;
    struct sockaddr_in peer;

    RingbufHandle_t ringbuf;

    uint32_t seq_raw;
    uint32_t seq_afe;
    volatile bool wakeup_pending;

    uint8_t *raw_pkt;
    int raw_pkt_cap;
    uint8_t *afe_pkt;
    int afe_pkt_cap;
} recorder_ctx_t;
```

### 3.2 录音包格式（8 字节头）

```c
#define PKT_HDR_SIZE          8
#define STREAM_RAW            0
#define STREAM_AFE            1
#define FLAG_WAKEUP           0x01
```

| 偏移 | 长度 | 含义 |
|------|------|------|
| `[0..3]` | 4 | `uint32` 小端序号 `seq`（raw / afe 两路各自独立计数） |
| `[4]` | 1 | `stream_id`：`0` = raw，`1` = afe |
| `[5]` | 1 | `channels`：raw 为实际通道数，afe 固定 `1` |
| `[6]` | 1 | `flags`：`bit0` = 本包含唤醒标记（`FLAG_WAKEUP`） |
| `[7]` | 1 | 保留，固定 0 |
| `[8..]` | N | TDM 交错 `int16` 小端 PCM |

### 3.3 任务信息 `task_info_t`（`task_monitor.h`）

```c
typedef struct {
    char name[TASK_NAME_LEN];
    int core_id;                // 任务运行的核心（-1 表示未固定）
    UBaseType_t priority;
    size_t stack_total;          // 总堆栈（字节）
    size_t stack_used;           // 已使用堆栈（字节）
    size_t stack_watermark;      // 剩余水位（字节）
    float cpu_usage;             // CPU 使用率（%）
} task_info_t;
```

其中 `TASK_NAME_LEN` 为 `configMAX_TASK_NAME_LEN`。

### 3.4 时延锚点（`lat_probe.c`）

```c
static volatile uint32_t s_turn      = 0;
static volatile uint32_t s_t_wake    = 0;
static volatile uint32_t s_t_mic     = 0;
static volatile uint32_t s_t_vad_end = 0;
static volatile uint32_t s_t_final   = 0;
static volatile uint32_t s_t_bin0    = 0;
```

全部为单字 `uint32` 毫秒时刻，写方分别在 AFE 事件线程与 WS 回调线程，单写单读无需加锁。

---

## 4. API 与参数

### 4.1 UDP 录音（`main/recorder/udp_recorder.h`，逐字）

```c
void udp_recorder_init(void);
bool udp_recorder_is_recording(void);
void udp_recorder_feed_raw(const int16_t *buf, int samples_per_ch, int channels);
void udp_recorder_feed_afe(const int16_t *buf, int bytes);
void udp_recorder_mark_wakeup(void);
```

| 函数 | 说明 |
|------|------|
| `udp_recorder_init(void)` | `app_main` 调用一次：起心跳监听与发送任务，任务内部自等 WiFi 就绪；内部有 `static bool started` 防重入 |
| `udp_recorder_is_recording(void)` | tap 入口先查，`true` 需同时满足 `inited`、`peer_known`、`pc_recording`，且距上次心跳 `< HB_TIMEOUT_MS` |
| `udp_recorder_feed_raw(const int16_t *buf, int samples_per_ch, int channels)` | 原始 MIC tap，`buf` 为 TDM 交错 `int16` |
| `udp_recorder_feed_afe(const int16_t *buf, int bytes)` | AFE 处理后 tap，单通道 |
| `udp_recorder_mark_wakeup(void)` | 给下一包 AFE 数据打唤醒标记 |

### 4.2 时延探针（`main/lat_probe.h`，逐字）

```c
uint32_t lat_now_ms(void);
void lat_turn_begin(void);
uint32_t lat_get_turn_id(void);
void lat_mark_wakeup(void);
void lat_mark_capture_open(void);
void lat_mark_vad_end(void);
void lat_mark_asr_final(uint32_t t_final_ms);
void lat_mark_tts_bin(void);
```

未定义 `CONFIG_TD_ENABLE_DEBUG_LOG` 时，头文件提供的降级定义：

```c
#define lat_now_ms()                (0U)
#define lat_turn_begin()            do {} while (0)
#define lat_get_turn_id()           (0U)
#define lat_mark_wakeup()           do {} while (0)
#define lat_mark_capture_open()     do {} while (0)
#define lat_mark_vad_end()          do {} while (0)
#define lat_mark_asr_final(t)       do { (void)(t); } while (0)
#define lat_mark_tts_bin()          do {} while (0)
```

### 4.3 任务与 Socket 监控（`main/task_monitor.h`，逐字）

```c
esp_err_t get_tasks_info(task_info_t *info_array, size_t *num_tasks);
void print_tasks_info(void);
void print_socket_info(void);
```

`get_tasks_info()` 的返回码：

| 返回 | 含义 |
|------|------|
| `ESP_OK` | 成功 |
| `ESP_ERR_NOT_SUPPORTED` | 未启用 `CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS` 或 `CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID` |
| `ESP_ERR_INVALID_ARG` | `info_array` 或 `num_tasks` 为 `NULL` |
| `ESP_ERR_NO_MEM` | 临时 `TaskStatus_t` 数组申请失败 |
| `ESP_ERR_INVALID_SIZE` | 实际任务数超过数组容量（内容仍已填充） |
| `ESP_FAIL` | `uxTaskGetNumberOfTasks()` 返回 0 |

`print_tasks_info()` 的实现当前**不打印**上面那张表，而是直接调用
`esp_gmf_oal_sys_get_real_time_stats(3000, false)`；表格式打印代码保留在 `#if 0` 内。

### 4.4 UDP 镜像发送（`main/audio/udp_sender.h`，逐字）

```c
int udp_sender_open(void);
int udp_sender_open_to(const char *ip, uint16_t port);
int udp_sender_send(const void *data, int len);
void udp_sender_close();
```

> 注意：头文件注释里写的是 `udp_sender_send(fd, data, len)`，但实现与声明都是
> `udp_sender_send(const void *data, int len)`（fd 保存在文件级静态变量里）。
> 另外 `main/prox_wakeup/udp/prox_wakeup_udp.c` 中另有一个同名 `static` 函数
> `udp_sender_send(int fd, const uint8_t *data, size_t len)`，两者互不相关，排查时勿混淆。

### 4.5 控制台命令（`main/main.c`）

REPL 提示符 `joyinside>`，`max_cmdline_length = 512`、`task_stack_size = 8192`，
设备端通过 USB Serial/JTAG 提供：

| 命令 | 提示 | 作用 |
|------|------|------|
| `version` | — | 打印 `FIRM_VERSION` |
| `ps` | — | `print_mem("monitor")` + `print_tasks_info()` |
| `log_level` | `verbose:0 debug:1 info:2 warning:3 error:4` | 设置全局日志级别并写入 KV |
| `ls` | `<path>` | 遍历 SPIFFS 目录（`opendir`/`readdir`） |
| `pwd` | — | 打印当前目录（初始 `/v`） |
| `download` | `<url> <file_path> <file_size> [md5]` | 带长度/MD5 校验的下载 |
| `wget` | `<url> [file_path]` | 简单下载 |
| `rm` | `<file_path> [file_path ...]` | 删除文件 |
| `wifi` | `connect <ssid> [password]` / `disconnect` / `status` | WiFi 控制与状态 |
| `reboot` | — | 重启 |
| `reset` | — | 恢复出厂：清配置后重启 |
| `vol` | `[0-100]` | 设置/查询音量 |
| `wake_up` | — | 唤醒词测试（当前实现只打印 `wake up!`） |
| `tts` | `<text>` | 请求云端 TTS |
| `pid` | — | 打印 pid/appid/accesskey/feature_version/model_id |
| `setpid` | `<pid> <appid> <accesskey_id> <accesskey_secret> <vendorid> [feature_version] [model_id]` | 写入设备三元组，失败会回滚并返回 `-1` |

---

## 5. 处理流程

### 5.1 UDP 录音握手与数据流

```mermaid
sequenceDiagram
    participant PC as audio_tool.py
    participant DEV as udp_recorder (ESP32-S3)
    PC->>DEV: UDP:3333 心跳 byte1=1 (1Hz)
    DEV-->>PC: UDP:3333 单字节 0xAA
    DEV->>DEV: 记录 peer IP, peer_known=true, pc_recording=true
    DEV->>DEV: feed_raw / feed_afe 组 8 字节头 + PCM, xRingbufferSend 非阻塞
    DEV-->>PC: UDP:3334 音频包
    PC->>PC: 按 stream_id 写 raw_*.wav / afe_*.wav
    PC->>DEV: 心跳 byte1=0
    DEV->>DEV: pc_recording=false, 停止组包
```

超时判据：`(REC_NOW_MS() - last_hb_ms) >= HB_TIMEOUT_MS`（3000 ms）即自动视为停录，
无需 PC 显式发送停止。

### 5.2 时延探针的测量窗口

```mermaid
flowchart LR
    A[AFE WAKEUP_START] -->|lat_turn_begin + lat_mark_wakeup| B[W 起点]
    B -->|chat_capture_set true| C[lat_mark_capture_open: W 终点]
    C --> D[AFE VAD_END: lat_mark_vad_end]
    D -->|X 起点| E[收到 ASR IS_FINAL]
    E -->|lat_mark_asr_final: X 终点 / Y 起点| F[首个 TTS BINARY]
    F -->|lat_mark_tts_bin: Y 终点| G[日志输出]
```

打印格式（`joyinside_log_info` / `joyinside_log_warn`）：

```text
[LAT] t%u wakeup=%u
[LAT] t%u W=%dms
[LAT] t%u vad_end=%u
[LAT] t%u X=%dms
[LAT] t%u Y=%dms
[LAT] t%u X=n/a (no vad_end anchor)
[LAT] t%u SEND_SLOW cost=%dms
```

---

## 6. 配置项（真实取值）

| 宏 / 配置 | 值 | 位置 |
|-----------|-----|------|
| `HB_PORT` | `3333` | `udp_recorder.c` |
| `AUDIO_PORT` | `3334` | `udp_recorder.c` |
| `HB_TIMEOUT_MS` | `3000` | `udp_recorder.c` |
| `HB_RECV_BUF` | `64` | `udp_recorder.c` |
| `AUDIO_SNDBUF_BYTES` | `(64 * 1024)` | `udp_recorder.c`（`SO_SNDBUF`） |
| `RINGBUF_BYTES` | `(64 * 1024)` | `udp_recorder.c`（PSRAM 环形缓冲） |
| 心跳 socket 接收超时 | `300 ms`（`SO_RCVTIMEO`） | `udp_recorder.c` |
| 心跳回包 | 单字节 `0xAA` | `udp_recorder.c` |
| 录音任务优先级 | `manager_task` / `sender_task` 均为 `4`，`tskNO_AFFINITY`，栈在 PSRAM | `udp_recorder.c` |
| `UDP_SENDER_DEFAULT_IP` | `"127.0.0.1"` | `udp_sender.c`（占位回环地址） |
| `UDP_SENDER_DEFAULT_PORT` | `5004` | `udp_sender.c` |
| `CONFIG_TD_ENABLE_DEBUG_LOG` | 默认 `n`（`sdkconfig.defaults` 中为 `# CONFIG_TD_ENABLE_DEBUG_LOG is not set`） | `main/Kconfig.projbuild` |
| `CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS` | `y` | `sdkconfig.defaults` |
| `CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID` | `y` | `sdkconfig.defaults` |
| `CONFIG_LWIP_MAX_SOCKETS` | `32` | `sdkconfig.defaults` |
| 系统监控周期 | `pdMS_TO_TICKS(10 * 1000)` | `main.c` `sys_monitor_task` |
| 系统监控任务 | 栈 `128 * 1024`、优先级 `1`、`tskNO_AFFINITY`、栈在 PSRAM | `main.c` |

---

## 7. 典型用法

### 7.1 抓取原始 MIC 与 AFE 音频

前置条件：设备与 PC 在同一局域网，PC 防火墙放行 UDP 3333/3334。

步骤：

1. 确认仓库版本中 `main/CMakeLists.txt` 的 `SRCS` 已加入 `"recorder/udp_recorder.c"`，
   并在 `app_main` 内调用 `udp_recorder_init()`（当前版本尚未接入，见 8.1）；
2. 在 `audio.c` 的 `audio_reco_read_cb` 内加 `udp_recorder_feed_raw()`，
   AFE 处理后数据处加 `udp_recorder_feed_afe()`，唤醒处加 `udp_recorder_mark_wakeup()`；
3. 编译烧录，设备正常联网（无需进入特殊模式、无需重启）；
4. PC 侧运行上位机：

```bash
cd tools/recorder_tool
python3 audio_tool.py
```

5. 状态显示“已连接”表示收到设备心跳确认，点“开始录音”，对设备说唤醒词并正常对话，
   再点“停止录音”；
6. 输出目录得到 `raw_<时间戳>.wav`（TDM 交错多通道）与 `afe_<时间戳>.wav`（单通道）。

打包免安装 exe（需先 `pip install pyinstaller`）：

```bash
cd tools/recorder_tool
build_exe.bat      # 产物 dist\audio_tool.exe
```

脚本实际执行的是 `python -m PyInstaller --onefile --windowed --name audio_tool
--distpath dist --workpath build_pyi --specpath build_pyi audio_tool.py`。

### 7.2 量化端到端时延

```bash
# 打开探针后重新编译
idf.py menuconfig        # Jingdong IoT configure -> TD_ENABLE_DEBUG_LOG
idf.py build flash monitor
```

要点：

- 探针使用**本地单一时钟**（`esp_timer_get_time()`），不做跨机时钟比较；
- X 起点是本地 `VAD_END`，比用户真实闭嘴晚 `vad_min_noise_ms`（打开探针时为 300 ms），
  报数时必须同时声明该配置值；
- W 只在“唤醒词冷启动轮”有定义，连续对话轮由 `VAD_START` 开轮，该轮 W 记为
  `W=n/a (no wakeup anchor)`；
- E2E = X + Y，由脚本侧对同一轮次的 `t%u` 相加得到；
- 轮次号 `t0` 表示尚未开轮（`lat_turn_begin()` 未调用），此轮打点不可归轮。

若出现 `[LAT] t%u SEND_SLOW cost=%dms`（阈值 `cost > 60000` 微秒），说明
`joyinside_ws_write_bin()` 发送阻塞、TCP 缓冲积压，该轮 X 偏大，不能归因于云端。

### 7.3 内存与 Socket 排查

在 `joyinside>` 下输入 `ps` 与 `log_level 1`。`ps` 先打印 `print_mem("monitor")` 的三行统计（内部 RAM / 8 bit 堆 / 最大连续块 /
当前任务栈水位），再调用 `print_tasks_info()` 输出 GMF 实时统计表。

`sys_monitor_task` 每 10 秒自动执行 `print_mem()` + `print_socket_info()`，
Socket 行格式为：

```text
lwip sockets: used=%d/%d (tcp=%d udp=%d other=%d), used_fds=[...]
```

判据：`used` 随运行时间单调上升即为 fd 泄漏；`used_fds` 列出具体 fd 便于对照
`CONFIG_LWIP_MAX_SOCKETS`（32）。

---

## 8. 排查与注意事项

### 8.1 录音工具“已连接但无数据”

| 检查点 | 说明 |
|--------|------|
| `udp_recorder.c` 是否编译 | 当前 `main/CMakeLists.txt` 的 `SRCS` 未包含它，`INCLUDE_DIRS` 里的 `./recorder` 只让头文件可被包含 |
| 是否调用 `udp_recorder_init()` | 仓库内没有调用点，需自行在 `app_main` 中加入 |
| tap 是否接线 | `udp_recorder_feed_raw()` / `udp_recorder_feed_afe()` 没有调用点时不会产生任何数据包 |
| 心跳开关 | PC 心跳第 2 字节为 `0` 或超过 3000 ms 未收到心跳时 `udp_recorder_is_recording()` 返回 `false` |
| 日志提示 | `udp_recorder: ringbuf full, drop pkt(%d)`（限流 2 s 一条）表示 64 KB 环形缓冲写满，属主动丢包 |
| 发送失败 | `udp_recorder: sendto fail errno=%d`，检查 PC 端口与防火墙 |
| 建链失败 | `udp_recorder: hb bind fail %d`（3333 被占用）、`udp_recorder: sockets_init failed, recorder disabled` |

### 8.2 UDP 镜像（`udp_sender`）不工作

`udp_sender_send()` 的第一句就是：

```c
if (!_udp_send_enalbe) {
    return -1;
}
```

`_udp_send_enalbe` 在 `udp_sender.c` 中定义为 `static bool _udp_send_enalbe = false;`，
**全文件没有任何赋值为 `true` 的地方**，所以该镜像链路当前恒不发送。
即使打开开关，目标地址也是占位值 `127.0.0.1:5004`，需改为调试主机的实际地址；
`wifi_manager_init()` 会在 WiFi 启动后调用 `udp_sender_open()`，
`wifi_manager_stop()` 调用 `udp_sender_close()`。

### 8.3 任务统计表不输出 / 返回错误

- `get_tasks_info()` 在未开启 `CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS` 或
  `CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID` 时直接返回 `ESP_ERR_NOT_SUPPORTED`；
- `stack_total` 在实现中被硬编码为 `8*1024`，并非任务真实栈大小，栈占用率需结合
  创建任务时的参数自行换算；
- `print_tasks_info()` 目前走 `esp_gmf_oal_sys_get_real_time_stats(3000, false)`，
  该函数会打印超宽表格，格式化栈开销很大。

### 8.4 不能把 GMF 统计放进定时器回调

`main.c` 中 `sys_monitor_task` 的注释明确记录：早期把统计挂在 `esp_timer` 回调上会
撑爆 timer 的 8 KB 栈并阻塞所有定时器；`print_task` 的超宽 UTF-8 表格还会污染相邻
PSRAM 堆元数据，表现为 `print_mem()` 遍历堆时 `LoadProhibited`（曾被误判为 heap
corruption）。因此生产构建只保留轻量的 `print_mem()`，`print_tasks_info()` 被注释掉。

### 8.5 控制台使用注意

- REPL 跑在 USB Serial/JTAG 上（`usb_serial_jtag_driver_install()` +
  `usb_serial_jtag_vfs_use_driver()`），不是 UART0；
- `log_level` 会把级别写入 KV（`JOYINSIDE_KV_LOG_LEVEL`），重启后保持；
- `setpid` 任一字段写入失败会删除全部 7 个 KV 键并返回 `-1`，随后需要重新写入；
- `download` 的 `md5` 参数长度不等于 32 时跳过校验（见 `file_download`）。

---

## 相关文档

- [音频管线](audio-pipeline.md)
- [日志模块](log.md)
- [工具库](util.md)
- [Main 应用层 API](main.md)
- [AI 云连接指南](Joyinside.md)
- [快速开始](quick-start.md)
- [FAQ](faq.md)
- [文档导航](index.md)

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
