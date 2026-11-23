# JoyInside API 参考
> [English](en/api-reference.md) | 简体中文

本文按模块收录 `main/` 与 `components/` 中全部公开函数声明，用于速查签名、参数与返回值。每个条目都直接取自对应头文件，函数名、参数类型、参数名、返回类型与头文件逐字一致；语义细节与调用示例见各模块详细文档，本文不复述实现。

---

## 概述

### 覆盖范围

- **纳入**：`main/` 与 `components/` 下 74 个项目自有头文件中的公开函数声明；其中 63 个头文件含函数声明，全部收录于本文。
- **排除**：第三方组件 `components/cJSON`、`components/uthash`、`components/esp_cron`、`components/esp_lcd_nv3022b`、`components/sr_ringbuf`，以及 `components/xcp_client/thirdparty/`（curve25519、ed25519、socket HAL 等 vendored 代码）。
- **不计函数**：以下 11 个头文件只有宏、枚举、结构体或数据数组，没有函数声明——`main/state.h`、`main/version.h`（见“版本与硬件标识”）、`main/voice_exit_0_16k.h`（提示音 PCM 数组）、`main/dev_info/dev_config.h`、`main/scheduler/utlist.h`、`main/xiot_cloud/object_model.h`、`main/uart_protocol/joyinside_common.h`、`main/uart_protocol/joyinside_format.h`、`main/joyinside/params.h`、`components/xcp_client/src/xcp_demo.h`、`components/joyinside_util/joyinside_err.h`（错误码见 12.6）。
- **条件编译**：声明位于 `#if`/`#if 0` 分支时按头文件原文收录，并在该模块的注意项中说明可用性（例如 `main/lat_probe.h` 的声明依赖 `CONFIG_TD_ENABLE_DEBUG_LOG`，`components/battery/battery.h` 的 `bat_monitor_*` 位于 `#if 0`）。

### 版本与硬件标识

```c
/* main/version.h */
#define FIRM_VERSION "1.7.19"   /* 固件版本 */
#define HW_OEM "JD"             /* 硬件 OEM 标识 */
#define HW_VERSION "V1"         /* 硬件版本 */
```

固件版本 `1.7.19`，ESP-IDF v5.5.x，芯片 ESP32-S3（16 MB Flash，A/B OTA 双分区）。

### 文档约定

- 签名行保留头文件原始写法（含 `()` 形式的无参声明，如 `bool chat_status_get();`），仅将跨行声明合并为一行。
- 说明列只描述可从头文件与实现直接确认的语义；表中不再重复参数类型与返回值类型。
- 章节内 `> **注意**` 汇总该模块的约束、条件编译与已知限制。

### 统计口径

- 函数数 = 头文件中以 `;` 结尾、位于顶层、含 `(` 的声明（不含 `typedef` 函数指针、不含宏）。
- 同一头文件中同名声明重复出现时只收录一次，并在覆盖表中同时给出“声明数”与“唯一函数数”。
- 覆盖表数字由脚本对头文件与本文件双向比对得出，最后一节给出逐模块核对结果。

### 阅读方式

1. 先按“模块索引”定位章节；
2. 章节内按头文件分组，表格给出完整签名与一句话说明；
3. 需要参数含义、返回值语义、调用示例时，跳到该模块的详细文档（每章开头给出链接）。

### 模块索引

| 章节 | 模块 | 头文件数 | 公开函数数 | 详细文档 |
|------|------|---------|-----------|---------|
| 1 | 全局状态与对话控制 | 1 | 30 | [Main 应用层 API](main.md) |
| 2 | 音频子系统：播放、Opus 编解码与 MP3 流解析 | 4 | 33 | [Main 应用层 API](main.md) |
| 3 | 板级抽象、LCD 与设备信息 | 3 | 28 | [Main 应用层 API](main.md) |
| 4 | 任务监控、时延探针与 UDP 录音（调试工具） | 3 | 16 | [Main 应用层 API](main.md) |
| 5 | 定时器调度与 cron 闹钟 | 3 | 24 | [Main 应用层 API](main.md) |
| 6 | 就近唤醒（prox_wakeup） | 6 | 26 | [Main 应用层 API](main.md) |
| 7 | UART 协议与 MCU OTA | 5 | 49 | [UART 协议](uart-protocol.md) · [MCU OTA](MCU_OTA.md) |
| 8 | 模组自身 OTA | 1 | 4 | [OTA](OTA.md) |
| 9 | XIoT 物模型云连接（xiot_cloud） | 6 | 49 | [Joyinside 云连接](Joyinside.md) |
| 10 | JoyInside AI 通道（joyinside） | 8 | 56 | [Joyinside 云连接](Joyinside.md) |
| 11 | 日志（joyinside_log） | 1 | 5 | [日志组件](log.md) |
| 12 | 通用工具库（joyinside_util） | 5 | 36 | [工具库](util.md) |
| 13 | WiFi 管理（wifi_manager） | 1 | 18 | [Components 组件 API](components.md) |
| 14 | BLE 配网与服务（nimble_app） | 8 | 45 | [Components 组件 API](components.md) |
| 15 | XCP 云客户端（xcp_client） | 5 | 55 | [Components 组件 API](components.md) |
| 16 | XMODEM 传输（xmodem） | 2 | 12 | [MCU OTA](MCU_OTA.md) |
| 17 | 电池监测（battery） | 1 | 6 | [Components 组件 API](components.md) |

合计 **63** 个头文件、**494** 条函数声明（去重后 **492** 个唯一函数）。

---

## 1. 全局状态与对话控制

`main/joyinside_global.h` 暴露全部对话/使能开关与系统状态读写接口。全局实例为
`extern joyinside_global_t *_global;`。除 `audio_tts_enable_set()` 外，各 setter 在 `_global`
未初始化时都不生效（`bool` 型返回 `false`，`void` 型直接返回）；需要持久化的开关通过
`dev_info` 的 KV 接口落盘（key 见 [Main 应用层 API](main.md) 的 dev_info 章节）。

延伸阅读：[Main 应用层 API](main.md) · [Boot 与配网流程](boot-and-provisioning.md)

### 1.1 `main/joyinside_global.h`

| 函数签名 | 说明 |
|---------|------|
| `bool chat_full_duplex_set(bool enable);` | 设置全双工模式，写入 KV（`fd`） |
| `bool chat_full_duplex_get();` | 读取全双工模式 |
| `bool chat_persistent_dialogue_set(int sec);` | 设置连续对话超时秒数，写入 KV（`pd`） |
| `int chat_persistent_dialogue_get();` | 读取连续对话超时秒数 |
| `bool chat_status_get();` | 查询是否处于对话中 |
| `void chat_status_set(bool chat);` | 设置对话状态 |
| `bool chat_capture_set(bool);` | 开关上行采集；`false`→`true` 边沿触发时延探针 W 锚点 |
| `bool chat_capture_get();` | 查询上行采集是否开启 |
| `char *did_get();` | 获取设备 DID 字符串 |
| `int did_set(char *did);` | 设置设备 DID，返回 `joyinside_err_t`（0 成功） |
| `char *cert_token_get();` | 获取云端证书 token |
| `int cert_token_set(char *token);` | 设置证书 token，返回 `joyinside_err_t`（0 成功） |
| `void cert_token_release();` | 释放证书 token 内存 |
| `int system_status_get();` | 读取系统状态（`system_status_t`） |
| `void system_status_set(int status);` | 设置系统状态 |
| `bool audio_enable_get();` | 查询音频总开关（KV `ae`） |
| `void audio_enable_set(bool);` | 设置音频总开关并落盘 |
| `bool mic_enable_get();` | 查询麦克风使能（KV `me`） |
| `void mic_enable_set(bool enable);` | 设置麦克风使能并落盘 |
| `bool speaker_enable_get();` | 查询扬声器使能（KV `se`） |
| `void speaker_enable_set(bool enable);` | 设置扬声器使能并落盘 |
| `void audio_tts_enable_set(bool enable);` | 设置 TTS 使能并落盘（KV `tts_e`） |
| `bool audio_tts_enable_get();` | 查询 TTS 使能 |
| `bool voice_wakeup_get();` | 查询语音唤醒开关（KV `vw`） |
| `bool voice_wakeup_set(bool enable);` | 设置语音唤醒开关并落盘 |
| `bool voice_wakeup_nearby_get();` | 查询就近唤醒开关（KV `nw`） |
| `bool voice_wakeup_nearby_set(bool enable);` | 设置就近唤醒开关并落盘 |
| `void joyinside_set_vol(int);` | 设置音量并落盘（KV `vol`），同时下发到板级输出 |
| `void reset_chat_wakeup_timer();` | 对话中把对话定时器重置为 30 秒 |
| `void reset_chat_timer_by_persistent();` | 对话中把对话定时器重置为 `persistent_dialogue` 秒 |

> 头文件中重复声明：`audio_tts_enable_set`、`audio_tts_enable_get`，此处只列一次。

> **注意**
>
> - `chat_capture_set()` 由 `false` 变 `true` 时会调用 `lat_mark_capture_open()` 打开时延探针 W 锚点。

---

## 2. 音频子系统：播放、Opus 编解码与 MP3 流解析

`main/audio/audio.h` 负责音频子系统初始化、提示音/MP3 播放与上行采集状态复位；
`main/opus_encodec_decodec.h` 封装 Opus 编解码任务与队列；`main/mp3_stream.h` 是无依赖的
MP3 帧解析器（帧同步、ID3 跳过、Xing/VBRI 解析），只做“字节流 → 完整 MP3 帧”的切分，
不做解码；`main/audio/udp_sender.h` 是调试用的 UDP 镜像发送。管线全貌请参考 [Main 应用层 API](main.md) 的 audio 章节。

延伸阅读：[Main 应用层 API](main.md)

### 2.1 `main/audio/audio.h`

| 函数签名 | 说明 |
|---------|------|
| `void audio_finish();` | 反初始化音频子系统 |
| `int audio_init(int run_level);` | 初始化音频子系统，`run_level` 为运行级别 |
| `bool app_audio_play_prompt_wav(const char *uri);` | 播放指定 URI 的提示音 WAV，返回是否成功 |
| `bool app_audio_play(uint8_t *bin, int len);` | 播放一段内存音频数据，返回是否成功 |
| `bool app_audio_play_mp3(const char *uri);` | 播放指定 URI 的 MP3，返回是否成功 |
| `bool app_audio_stop_mp3();` | 停止 MP3 播放 |
| `audio_play_state_t app_audio_mp3_state();` | 查询 MP3 播放状态（`audio_play_state_t`） |
| `void app_audio_pcm_out_reset();` | 复位 PCM 输出缓冲 |
| `void app_audio_play_reset();` | 复位播放状态 |
| `void app_audio_record_reset();` | 复位录音状态 |
| `bool app_audio_promppt_playing_get();` | 查询提示音是否正在播放 |
| `void app_audio_mp3_feed(uint8_t *data, int len);` | 向 MP3 解码通道喂入数据 |

### 2.2 `main/audio/udp_sender.h`

| 函数签名 | 说明 |
|---------|------|
| `int udp_sender_open(void);` | 按默认目标地址创建 UDP 发送 fd，失败返回 -1 |
| `int udp_sender_open_to(const char *ip, uint16_t port);` | 按指定 IP/端口创建 UDP 发送 fd，失败返回 -1 |
| `int udp_sender_send(const void *data, int len);` | 向已配置目标发送数据，返回发送字节数或 -1 |
| `void udp_sender_close();` | 关闭并释放 UDP 发送 fd |

### 2.3 `main/opus_encodec_decodec.h`

| 函数签名 | 说明 |
|---------|------|
| `QueueHandle_t opus_get_encodec_queue();` | 获取编码输出队列句柄 |
| `int opus_decodec_frame(uint8_t *data, int len);` | 解码一帧 Opus 数据 |
| `void opus_decodec_reset();` | 复位解码器 |
| `int opus_encode_pcm(uint8_t *pcm, int len);` | 编码一段 PCM 数据 |
| `int opus_encode_pcm_reset();` | 复位编码器 |
| `void opus_encodec_queue_reset();` | 清空编码输出队列 |
| `void opus_deinit();` | 反初始化 Opus 编解码 |
| `int opus_init();` | 初始化 Opus 编解码 |
| `int opus_encode_start();` | 启动编码任务 |
| `int opus_encode_stop();` | 停止编码任务 |
| `int opus_decode_start();` | 启动解码任务 |
| `int opus_decode_stop();` | 停止解码任务 |
| `int opus_get_decode_count();` | 读取已解码帧计数 |

### 2.4 `main/mp3_stream.h`

| 函数签名 | 说明 |
|---------|------|
| `mp3_stream_t *mp3_stream_init();` | 创建并初始化 MP3 流解析器（堆分配） |
| `void mp3_stream_deinit(mp3_stream_t *st);` | 释放 MP3 流解析器 |
| `void mp3_stream_reset(mp3_stream_t *st);` | 清空缓冲与解析状态，用于切换数据源 |
| `void mp3_stream_feed(mp3_stream_t *st, const uint8_t *data, size_t size, mp3_frame_cb cb_frame, mp3_vbr_cb cb_vbr, void *user);` | 喂入数据并回调完整音频帧与 VBR 头 |

### 2.5 关键类型

| 类型 | 说明 |
|------|------|
| `mp3_stream_t` | 解析器状态：32 KB 累积缓冲、有效长度、帧同步/VBR 检查/ID3 跳过标志 |
| `mp3_frame_info_t` | 帧信息：比特率、采样率、padding、帧长、每帧采样数、MPEG 版本、Layer、声道模式 |
| `mp3_vbr_type_t` | `VBR_NONE` / `VBR_XING`（含 CBR 的 Info 头）/ `VBR_VBRI` |
| `mp3_vbr_info_t` | VBR 元数据：类型、总帧数、总字节数（0 表示未提供） |
| `mp3_frame_cb` / `mp3_vbr_cb` | 音频帧回调 / VBR 头回调原型 |

> **注意**
>
> - `mp3_stream_t` 内含 `MP3_ACC_BUF_SIZE`（32 KB）累积缓冲，`mp3_stream_init()` 一次分配约 32 KB 堆内存。
> - `mp3_stream_feed()` 在调用栈内同步回调交付帧（源码直接调用 `cb_frame`），回调内不要再重入 `mp3_stream_feed()`。
> - `app_audio_promppt_playing_get()` 为头文件原始拼写（`promppt`），调用时以头文件为准。

---

## 3. 板级抽象、LCD 与设备信息

`board.h` 是所有音频输入/输出的板级门面：输入（麦克风阵列）与输出（扬声器）设备由具体
板级实现提供，上层只通过 `board_*` 访问；`lcd_nv3002b.h` 是 NV3002B LCD 的可选驱动；
`dev_info.h` 提供 KV key 宏与按 key 读写设备信息、开机信息完整性检查。

延伸阅读：[Main 应用层 API](main.md) · [多厂商定制](vendor-customization.md)

### 3.1 `main/hardware/board.h`

| 函数签名 | 说明 |
|---------|------|
| `board_t *get_board_instance();` | 获取板级单例指针 |
| `void *board_get_output_dev();` | 获取输出设备对象 |
| `void *board_get_input_dev();` | 获取输入设备对象 |
| `joyinside_err_t board_init();` | 初始化板级，返回 `joyinside_err_t` |
| `void board_finish();` | 反初始化板级 |
| `int board_start();` | 启动板级数据流，返回 0 表示成功 |
| `void board_set_output_volume(int volume);` | 设置输出音量 |
| `void board_get_output_volume(int *volume);` | 读取输出音量（指针出参） |
| `void board_enable_input(bool enable);` | 开/关输入设备 |
| `void board_enable_output(bool enable);` | 开/关输出设备 |
| `void board_enable(bool enable);` | 同时开/关输入与输出 |
| `bool board_is_enable();` | 查询板级整体使能状态 |
| `bool board_input_is_enable();` | 查询输入设备使能状态 |
| `bool board_output_is_enable();` | 查询输出设备使能状态 |
| `int board_input_data(int16_t *data, int size);` | 写入采集 PCM 数据，返回处理结果 |
| `int board_output_data(int16_t *data, int size);` | 写出播放 PCM 数据，返回处理结果 |
| `void board_input_set_gain(float gain);` | 设置输入增益（浮点） |
| `int board_input_get_gain();` | 读取输入增益（整型） |
| `int board_output_set_volume_map(volume_map_params_t *);` | 设置输出音量映射曲线 |

### 3.2 `main/hardware/lcd_nv3002b.h`

| 函数签名 | 说明 |
|---------|------|
| `esp_err_t lcd_nv3002b_init(void);` | 初始化 NV3002B LCD |
| `bool lcd_nv3002b_is_ready(void);` | 查询 LCD 是否就绪 |
| `esp_lcd_panel_handle_t lcd_nv3002b_get_panel(void);` | 获取 `esp_lcd_panel_handle_t` 句柄 |
| `esp_err_t lcd_nv3002b_clear(uint16_t rgb565_color);` | 以 RGB565 颜色清屏 |
| `esp_err_t lcd_nv3002b_test_pattern(void);` | 显示测试图案 |
| `esp_err_t lcd_nv3002b_show_hello(void);` | 显示 Hello 字样 |

### 3.3 `main/dev_info/dev_info.h`

| 函数签名 | 说明 |
|---------|------|
| `int get_info_by_key(char *key, char *buf, int len);` | 按 key 读取设备信息到 `buf` |
| `int set_info_by_key(char *key, char *buf, int len);` | 按 key 写入设备信息 |
| `info_status_t devinfo_check();` | 检查设备信息完整性，返回 `info_status_t` |

> **注意**
>
> - `board_input_data()` / `board_output_data()` 的 `size` 为字节数，直接透传给 `esp_codec_dev_read()` / `esp_codec_dev_write()`。
> - `board_output_set_volume_map()` 支持线性、对数与自定义 11 点曲线（`volume_map_params_t`）。

---

## 4. 任务监控、时延探针与 UDP 录音（调试工具）

三个模块都服务于联调与性能分析，默认对业务零侵入：
`task_monitor.h` 采集任务栈水位/CPU 占用并打印 socket 占用；
`lat_probe.h` 用单一时钟（`esp_timer`）打点端到端时延，受 `CONFIG_TD_ENABLE_DEBUG_LOG` 控制，
关闭时全部退化为空宏；`udp_recorder.h` 通过 UDP 心跳热开关双路录音（端口 3333 控制、3334 数据）。
排查手法见 [Main 应用层 API](main.md) 与 [快速开始](quick-start.md)。

延伸阅读：[Main 应用层 API](main.md) · [快速开始](quick-start.md)

### 4.1 `main/task_monitor.h`

| 函数签名 | 说明 |
|---------|------|
| `esp_err_t get_tasks_info(task_info_t *info_array, size_t *num_tasks);` | 采集全部任务信息到调用者数组，`*num_tasks` 传入容量、传出实际数量 |
| `void print_tasks_info(void);` | 打印全部任务详情（类似 top） |
| `void print_socket_info(void);` | 打印 LWIP 已占用 socket 数量与 fd 列表 |

### 4.2 `main/lat_probe.h`

| 函数签名 | 说明 |
|---------|------|
| `uint32_t lat_now_ms(void);` | 读取单调时钟（毫秒） |
| `void lat_turn_begin(void);` | 开启新一轮测量，清空本轮锚点 |
| `uint32_t lat_get_turn_id(void);` | 读取当前轮次号，0 表示尚未开轮 |
| `void lat_mark_wakeup(void);` | 打 W 起点：AFE 检出唤醒词 |
| `void lat_mark_capture_open(void);` | 打 W 终点：上行采集由关转开 |
| `void lat_mark_vad_end(void);` | 打 X 起点：AFE 判定用户闭嘴 |
| `void lat_mark_asr_final(uint32_t t_final_ms);` | 打 X 终点 / Y 起点：收到首条 ASR `IS_FINAL` |
| `void lat_mark_tts_bin(void);` | 打 Y 终点：收到本轮首个 TTS 二进制帧 |

### 4.3 `main/recorder/udp_recorder.h`

| 函数签名 | 说明 |
|---------|------|
| `void udp_recorder_init(void);` | 启动心跳监听与录音发送任务（仅调用一次） |
| `bool udp_recorder_is_recording(void);` | 查询 PC 是否已请求录音 |
| `void udp_recorder_feed_raw(const int16_t *buf, int samples_per_ch, int channels);` | 喂入原始 MIC 数据（TDM 交错 int16） |
| `void udp_recorder_feed_afe(const int16_t *buf, int bytes);` | 喂入 AFE 处理后数据（单通道 int16） |
| `void udp_recorder_mark_wakeup(void);` | 给下一包 AFE 数据打唤醒标记 |

> **注意**
>
> - `lat_*` 系列在 `CONFIG_TD_ENABLE_DEBUG_LOG` 未开启时被定义为宏（返回 0 或空语句），调用方无需加条件编译；函数声明仅在该配置开启时可见。
> - `udp_recorder_feed_*()` 关录音时只读一个标志即返回，可在实时音频任务中直接调用。

---

## 5. 定时器调度与 cron 闹钟

`main/scheduler/` 有两套定时能力：`device_timer.h` 面向物模型的“设备定时/倒计时”（最多
`TIMER_PROP_MAX_NUM`=25 条，落盘为 `timer_blob`），`timer_scheduler.h` 是通用任务调度器
（支持周期、延时、周、月、一次性五类，一次性任务按 id 删除）。`main/cron_alarm.h` 基于
`esp_cron` 实现 cron 闹钟槽位的增删改与播放控制。三者关系与完整流程见
[Main 应用层 API](main.md)。

延伸阅读：[Main 应用层 API](main.md)

### 5.1 `main/scheduler/device_timer.h`

| 函数签名 | 说明 |
|---------|------|
| `int device_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid);` | 设置某 `piid` 的定时器属性（时间戳、倒计时、开关、有效位） |
| `timer_prop_t *device_get_timer(uint32_t piid);` | 获取某 `piid` 的定时器属性指针 |
| `esp_err_t device_timer_init(void);` | 初始化设备定时器模块 |
| `int set_timer_props(void);` | 把内存中的定时器属性写入 KV |
| `int get_timer_props(void);` | 从 KV 恢复定时器属性 |
| `int timer_props_reset(void);` | 复位全部定时器属性 |

### 5.2 `main/scheduler/timer_scheduler.h`

| 函数签名 | 说明 |
|---------|------|
| `void timer_scheduler_task(void *arg);` | 调度器任务主循环 |
| `timer_task_t *create_oneshot_task_delay(const char *name, uint32_t delay_seconds, timer_scheduler_callback timer_cb, void *user_data);` | 创建延时 N 秒执行的一次性任务 |
| `timer_task_t *create_oneshot_task_timestamp(const char *name, uint32_t timestamp, timer_scheduler_callback timer_cb, void *user_data);` | 创建在指定时间戳执行的一次性任务 |
| `int delete_oneshot_task(uint32_t id);` | 按任务 id 删除一次性任务 |
| `esp_err_t timer_manager_init(void);` | 初始化定时器管理器 |
| `esp_err_t timer_manager_init_evloop(void);` | 以 event loop 模式初始化定时器管理器 |
| `esp_err_t timer_manager_stop_evloop(void);` | 停止 event loop 模式的定时器管理器 |

### 5.3 `main/cron_alarm.h`

| 函数签名 | 说明 |
|---------|------|
| `char *alarm_job_get_schedule(int job_index);` | 读取指定闹钟槽位的 cron 表达式 |
| `bool alarm_job_get_enable(int job_index);` | 读取指定闹钟槽位的使能状态 |
| `char *alarm_job_get_text(int job_index);` | 读取指定闹钟槽位的铃声文本 |
| `bool alarm_job_get_used(int job_index);` | 读取指定闹钟槽位是否已使用 |
| `int alarm_job_get_mode(int job_index);` | 读取指定闹钟槽位的闹钟模式 |
| `int alarm_job_get_play_mode(int job_index);` | 读取指定闹钟槽位的播放模式 |
| `void alarm_play_stop();` | 停止闹钟播放 |
| `joyinside_err_t cron_alarm_job_modify(int index, char *schedule, bool enable, bool used, uint8_t play_mode, uint8_t alarm_mode, int _alarm_text_len, char *_alarm_text);` | 新建或修改指定槽位的闹钟 |
| `joyinside_err_t cron_alarm_init();` | 初始化 cron 闹钟模块 |
| `joyinside_err_t cron_alarm_deinit();` | 反初始化 cron 闹钟模块 |
| `joyinside_err_t cron_alarm_file_remove_all();` | 删除全部闹钟持久化文件 |

> **注意**
>
> - `timer_manager_init()` 与 `timer_manager_init_evloop()` 二选一，重复初始化会返回 `ESP_FAIL`。
> - `alarm_job_get_*()` 直接以 `job_index` 索引内部 `jobs[ALARM_JOB_MAX]`（24）且不做上界检查，调用方必须保证 `0 <= job_index < 24`。
> - `alarm_play_stop()` 未判空 `_g_alarm`，只能在 `cron_alarm_init()` 成功之后调用。

---

## 6. 就近唤醒（prox_wakeup）

就近唤醒解决“多台设备同时被唤醒词触发”的仲裁问题，分 UDP 与 BLE 两条实现路径：
UDP 走组播 `239.0.0.100:10086`（检测窗 `PROX_WAKEUP_DET_WINDOW_MS`=300 ms），BLE 走广播
（检测窗 1000 ms）。两者都按“本地音量/RMS + 优先级 + 设备类型”比较，回调 `need_wakeup`
决定本机是否真正唤醒。`prox_wakeup_mic.h` 负责多麦 RMS 计算，`rms_config.h` 负责 RMS 曲线
参数（支持线性/抛物线）。算法细节见 [Main 应用层 API](main.md)。

延伸阅读：[Main 应用层 API](main.md)

### 6.1 `main/prox_wakeup/udp/prox_wakeup_udp.h`

| 函数签名 | 说明 |
|---------|------|
| `int prox_wakeup_udp_init(void);` | 初始化 UDP 就近唤醒（组播接收/发送） |
| `int prox_wakeup_udp_deinit(void);` | 反初始化 UDP 就近唤醒 |
| `void prox_wakeup_udp_set_local_rms(int dev_type, bool net_avai, float rms);` | 设置本机设备类型、网络可用状态与 RMS |
| `int prox_wakeup_udp_start_det_window(det_result_cb_t cb);` | 开启 300 ms 检测窗，结果通过回调返回 |

### 6.2 `main/prox_wakeup/udp/prox_wakeup_udp_dev.h`

| 函数签名 | 说明 |
|---------|------|
| `prox_wakeup_udp_dev_t *prox_wakeup_udp_dev_add(const char *ip_addr, uint8_t priority, int32_t rms);` | 向设备链表添加/更新一台设备 |
| `void prox_wakeup_udp_dev_foreach(void (*func)(prox_wakeup_udp_dev_t *dev, void *arg), void *arg);` | 遍历设备链表并回调 |
| `void prox_wakeup_udp_dev_del_all(void);` | 清空设备链表 |
| `int prox_wakeup_udp_dev_get_cnt(void);` | 读取设备链表长度 |
| `int prox_wakeup_udp_dev_init(void);` | 初始化设备链表 |
| `int prox_wakeup_udp_dev_deinit(void);` | 反初始化设备链表 |

### 6.3 `main/prox_wakeup/ble/prox_wakeup_ble.h`

| 函数签名 | 说明 |
|---------|------|
| `int prox_wakeup_ble_init(void);` | 初始化 BLE 就近唤醒 |
| `int prox_wakeup_ble_start(void);` | 启动 BLE 就近唤醒 |
| `int prox_wakeup_ble_stop(void);` | 停止 BLE 就近唤醒 |
| `void prox_wakeup_ble_set_local_volume(int vol_unit, int dev_type, bool net_avai, float volume);` | 设置本机音量单位、设备类型、网络状态与音量 |
| `int prox_wakeup_ble_start_det_window(det_result_cb_t cb);` | 开启 1000 ms 检测窗，结果通过回调返回 |

### 6.4 `main/prox_wakeup/ble/prox_wakeup_ble_dev.h`

| 函数签名 | 说明 |
|---------|------|
| `prox_wakeup_ble_dev_t *prox_wakeup_ble_dev_add(const uint8_t *mac, uint8_t priority, float volume);` | 向设备链表添加/更新一台设备（按 MAC） |
| `void prox_wakeup_ble_dev_foreach(void (*func)(prox_wakeup_ble_dev_t *dev, void *arg), void *arg);` | 遍历设备链表并回调 |
| `void prox_wakeup_ble_dev_del_all(void);` | 清空设备链表 |
| `int prox_wakeup_ble_dev_get_cnt(void);` | 读取设备链表长度 |

### 6.5 `main/prox_wakeup/mic/prox_wakeup_mic.h`

| 函数签名 | 说明 |
|---------|------|
| `int prox_wakeup_mic_init(void);` | 初始化麦克风 RMS 统计 |
| `int prox_wakeup_mic_deinit(void);` | 反初始化麦克风 RMS 统计 |
| `void prox_wakeup_mic_update_rms(const int16_t *comb_mic_pcm, int samples, uint8_t chn_cnt);` | 按帧更新多通道 RMS |
| `float prox_wakeup_mic_get_fixed_rms(void);` | 读取多通道合并后的固定 RMS |
| `void prox_wakeup_mic_set_rms_params(const prox_wakeup_rms_params *params);` | 设置 RMS 曲线参数 |

### 6.6 `main/prox_wakeup/rms_config/rms_config.h`

| 函数签名 | 说明 |
|---------|------|
| `bool rms_config_get_init_enable_state(void);` | 查询初始化时 RMS 功能是否使能 |
| `void rms_config_printf_vendor(void);` | 打印当前厂商 RMS 配置 |

### 6.7 关键宏与类型

| 名称 | 值/说明 |
|------|---------|
| `MULTICAST_GROUP_IP` | `"239.0.0.100"`（UDP 仲裁组播地址） |
| `MULTICAST_PORT` | `10086`（UDP 仲裁端口） |
| `PROX_WAKEUP_DET_WINDOW_MS` | UDP 头文件为 `300`，BLE 头文件为 `1000`，两处同名宏定义不同 |
| `PROX_DEV_TYPE_S3_MODULE` / `PROX_DEV_TYPE_P2` / `PROX_DEV_TYPE_P5` | 设备类型；UDP 另有 `PROX_DEV_TYPE_OTHERS` |
| `prox_wakeup_udp_dev_t` / `prox_wakeup_ble_dev_t` | 设备节点：IP/MAC、优先级、RMS 或音量 |
| `prox_wakeup_rms_params` | RMS 曲线：`fcun_type`（1 线性 / 2 抛物线）+ 3 个参数 |

> **注意**
>
> - 仲裁顺序为先 RMS、后优先级：`prox_wakeup_udp_set_local_rms()` 会把设备类型得分、网络可用加分（`NET_AVAI_SCORE`）与随机分合成本机优先级，本地 RMS/优先级不低于全部对端时才回调 `need_wakeup = true`。
> - `prox_wakeup_udp_dev.h` 与 `prox_wakeup_ble_dev.h` 的设备链表由模块内部维护，`*_dev_add()` 返回的是内部节点指针，调用方不要 `free`。

---

## 7. UART 协议与 MCU OTA

`main/uart_protocol/` 是模组与 MCU 之间的私有帧协议：`protocol.h` 定义上下行命令字与
业务上报函数，`spec_protocol.h` 是物模型（属性/事件/动作）语义层，`uart_handler.h` 负责
收发、应答与 xmodem 模式切换，`Factory/uart_factory.h` 是产测命令，`xmodem_ota.h` 串起
“云端固件 → 本地文件 → xmodem 下发 MCU”的流程。帧格式、命令字全表与交互时序见
[UART 协议](uart-protocol.md) 与 [MCU OTA](MCU_OTA.md)。

延伸阅读：[UART 协议](uart-protocol.md) · [MCU OTA](MCU_OTA.md)

### 7.1 `main/uart_protocol/protocol.h`

| 函数签名 | 说明 |
|---------|------|
| `void protocol_async_process(uint16_t action_id, uint8_t *payload, uint16_t payload_len, void *user_data);` | 异步处理一条协议指令 |
| `void protocol_request(uint16_t action_id, uint8_t *payload, uint16_t payload_len, void *user_data);` | 发送一帧请求 |
| `void protocol_write_time(uint8_t *data, uint16_t len, void *user_data);` | 下发时间同步 |
| `void protocol_write_model_status(uint8_t *data, uint16_t len, void *user_data);` | 上报模组状态 |
| `void protocol_read_ota_start(uint8_t *data, uint16_t len, void *user_data);` | 处理“读 OTA 启动”请求 |
| `void protocol_write_talk_status(uart_chat_status_t state);` | 上报对话状态（`uart_chat_status_t`） |
| `void protocol_write_wakeup_status();` | 上报唤醒状态 |
| `void protocol_write_tts_sentence(uint8_t *data, uint16_t len, void *user_data);` | 上报 TTS 句子 |
| `void protocol_write_audio_enable_notify(bool mute);` | 上报音频使能/静音通知 |
| `void protocol_write_vol_change_notify();` | 上报音量变化通知 |

### 7.2 `main/uart_protocol/spec_protocol.h`

| 函数签名 | 说明 |
|---------|------|
| `void protocol_result_release(void *user_data);` | 释放协议结果对象 |
| `void protocol_prop_change_rsp(uint8_t result);` | 回复属性变化请求 |
| `void protocol_prop_change(uint8_t *payload, uint16_t payload_len, void *user_data);` | 上报属性变化 |
| `void protocol_event_notify_rsp(uint8_t result);` | 回复事件通知请求 |
| `void protocol_event_notify(uint8_t *payload, uint16_t payload_len, void *user_data);` | 上报事件 |
| `void protocol_prop_notify_rsp(uint8_t result);` | 回复属性通知请求 |
| `void protocol_prop_notify(uint8_t *payload, uint16_t payload_len, void *user_data);` | 上报属性通知 |
| `void protocol_req_notify_all();` | 请求 MCU 全量上报属性 |
| `void protocol_req_notify_all_resp_cb(uint8_t *payload, uint16_t payload_len, void *user_data);` | 全量上报的应答回调 |
| `void protocol_prop_read_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data);` | 属性读的应答回调 |
| `void protocol_prop_read(const char *id, xiot_query_read_prop_params_t *read_prop_params);` | 读取属性 |
| `void protocol_prop_write_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data);` | 属性写的应答回调 |
| `void protocol_prop_write(const char *id, xiot_query_write_prop_params_t *write_prop_params);` | 写入属性 |
| `void protocol_invoke_action_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data);` | 动作调用的应答回调 |
| `void protocol_invoke_action(const char *id, xiot_query_action_params_t *action_in);` | 调用动作 |

### 7.3 `main/uart_protocol/uart_handler.h`

| 函数签名 | 说明 |
|---------|------|
| `void uart_init(void);` | 初始化串口协议与接收任务 |
| `void uart_handler(void);` | 串口收包与分发处理 |
| `bool uart_transceiver_send(uart_cmd_t *cmd);` | 发送一条命令并按需等待应答 |
| `bool uart_protocol_raw_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len);` | 直接发送原始帧（不等应答） |
| `bool uart_protocol_raw_limit_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len, int wait_limit);` | 发送原始帧并限制等待时长 |
| `bool uart_protocol_send(uint16_t action_id, uint16_t rsp_action_id, uint8_t *payload, uint16_t payload_len, uint32_t timeout_ms, uart_rsp_cb_t rsp_cb, void *user_data);` | 发送命令并等待指定应答 |
| `bool uart_protocol_xmodem_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len);` | 以 xmodem 模式发送数据 |
| `int uart_enter_xmodem_mode(char *fireware_path, size_t fireware_size);` | 以本地固件文件进入 xmodem 升级模式 |
| `void uart_exit_xmodem_mode(void);` | 退出 xmodem 升级模式 |
| `void uart_exit_xmodem_net_mode(void);` | 退出网络 xmodem 模式 |
| `int uart_enter_xmodem_1k_mode(char *url, char *md5);` | 以 1K 块、网络固件进入 xmodem 模式 |

### 7.4 `main/uart_protocol/Factory/uart_factory.h`

| 函数签名 | 说明 |
|---------|------|
| `void uart_factory_initialize(uint8_t *payload, uint16_t payload_len, void *user_data);` | 产测初始化 |
| `void uart_factory_wifi_info(uint8_t *payload, uint16_t payload_len, void *user_data);` | 产测写入 WiFi 信息 |
| `void uart_read_version(uint8_t *payload, uint16_t payload_len, void *user_data);` | 产测读取版本 |
| `void uart_read_wifi_status(uint8_t *payload, uint16_t payload_len, void *user_data);` | 产测读取 WiFi 状态 |
| `void uart_factory_rapid_test_cmd(uint8_t *payload, uint16_t payload_len, void *user_data);` | 产测快速测试命令 |

### 7.5 `main/uart_protocol/xmodem_ota.h`

| 函数签名 | 说明 |
|---------|------|
| `void *xmodem_get_handle_ctx(void);` | 获取 xmodem 句柄上下文 |
| `void *xmodem_start(char *fireware_path, size_t fireware_size);` | 启动 xmodem 传输 |
| `int xmodem_stop(void);` | 停止 xmodem 传输 |
| `int xmodem_ota_start_at_protocol(void *user_data);` | 由协议触发的 MCU OTA 启动 |
| `int xiot_check_ota_message(xiot_props_t *p, xiot_ota_param_t *param);` | 解析云端 OTA 消息为 `xiot_ota_param_t` |
| `int xmodem_serial_net_start(const char *url, char *md5, void *usr_data);` | 以网络固件启动串口 xmodem 传输 |
| `int xmodem_serial_net_stop(void);` | 停止网络 xmodem 传输 |
| `void xmodem_fireware_download_cb(int result, void *user_data);` | 固件下载完成回调 |

### 7.6 关键类型

| 类型 | 说明 |
|------|------|
| `uart_cmd_t` | 一条命令：`action_id`、`rsp_action_id`、payload、`timeout_ms`、应答回调与用户数据 |
| `uart_protocol_mode_t` | `UART_PROTOCOL_MODE_AT` / `..._XMODEM` / `..._XMODEM_NET` |
| `error_code_t` | `ERROR_NONE` / `INVALID_FRAME` / `INVALID_ACTION` / `INVALID_DATA` / `CHECKSUM` / `SYSTEM` |
| `xiot_ota_param_t` | 云端 OTA 参数：url、version、md5、sha256、type、固件路径、crc32、大小 |

> **注意**
>
> - `PROTOCOL_MAX_SIZE` 为 1024 字节，帧开销 9 字节，单帧有效载荷上限 `PROTOCOL_PAYLOAD_MAX_SIZE`。
> - `uart_protocol_send()` 只把命令交给收发队列，应答通过 `rsp_cb` 回调返回（源码中的同步重试等待已被 `#if 0` 屏蔽）。
> - `uart_enter_xmodem_1k_mode()` 走网络固件（url + md5），与本地文件的 `uart_enter_xmodem_mode()` 不同。

---

## 8. 模组自身 OTA

`main/ota/ota.h` 是模组（ESP32-S3）自身固件的 A/B 分区 OTA：下载 → 校验 → 写 flash →
切换启动分区，全程在独立线程中执行，进度通过回调上报。云端触发的链路在
`main/xiot_cloud/ota_message.h`，MCU 侧升级见 [MCU OTA](MCU_OTA.md)；模块门面在本文件，
背景与分区说明见 [OTA](OTA.md)。

延伸阅读：[OTA](OTA.md) · [MCU OTA](MCU_OTA.md)

### 8.1 `main/ota/ota.h`

| 函数签名 | 说明 |
|---------|------|
| `void ota_start(const char *url, ota_cb_t cb, char *md5, void *usr_data);` | 启动模组 OTA 下载与写入，进度经回调上报 |
| `ota_type_t ota_active_type_get(void);` | 读取当前 OTA 类型（模组/MCU） |
| `void ota_active_type_set(ota_type_t type);` | 设置当前 OTA 类型 |
| `void *ota_thread_handle_get(void);` | 获取 OTA 线程句柄 |

### 8.2 状态与类型

```c
enum {
    OTA_STATE_INIT = 0,
    OTA_STATE_IN_PROGRESS,
    OTA_STATE_SUCCESS,
    OTA_STATE_FAIL,
};

enum {
    OTA_STATE_RESULT_SUCCESS = 0,
    OTA_STATE_RESULT_DOWNLOAD_FAILED,
    OTA_STATE_RESULT_VERFICATION_FAILED,
    OTA_STATE_RESULT_UPDATE_FAILED,
    OTA_STATE_RESULT_WRONG_DID,
    OTA_STATE_RESULT_WRITE_FLASH_FAILED,
    OTA_STATE_RESULT_VERSOIN_VERFICATION_FAILED,
    OTA_STATE_RESULT_DUPLICATE_KEY = 16,
    OTA_STATE_RESULT_RECORD_TIMEOUT,
    OTA_STATE_RESULT_INVAILD_PARAMS = 241,
};

typedef enum {
    OTA_TYPE_NONE = 0,
    OTA_TYPE_MODULE,
    OTA_TYPE_MCU,
} ota_type_t;

typedef void (*ota_cb_t)(void *usr_data, int ota_state, int result, int percent);
```

> **注意**
>
> - `ota_start()` 的 `md5` 为可选的 32 字符十六进制串；传 `NULL` 或长度不为 32 时跳过 MD5 校验。
> - 同一时刻只允许一个 OTA 任务：OTA 线程已存在时 `ota_start()` 直接返回。
> - 回调参数 `result` 取值见 `OTA_STATE_RESULT_*`；`percent` 为下载进度百分比，下载过程中最多上报 99，结束状态以 `ota_state` 为准。

---

## 9. XIoT 物模型云连接（xiot_cloud）

`main/xiot_cloud/` 是 XIoT（JD 物模型）云连接层：`cloud.h` 管理连接生命周期与属性全量上报节拍，
`module_spec.h` 是各服务（定时器、设备信息、WiFi、扬声器、麦克风、JoyInside、闹钟）的
notify/change/read/write 回调实现，`ota_message.h` 处理云端 OTA 属性并回传状态，
`resource_download.h` 负责固件/资源下载，`timestamp_calc.h` 做时间同步偏差计算，
`color_request.h` 是灯效/颜色请求。物模型编号与属性含义见 [Joyinside 云连接](Joyinside.md)
与 [Main 应用层 API](main.md) 的 xiot_cloud 章节。

延伸阅读：[Joyinside 云连接](Joyinside.md) · [Main 应用层 API](main.md)

### 9.1 `main/xiot_cloud/cloud.h`

| 函数签名 | 说明 |
|---------|------|
| `int joyinside_iot_cloud_start();` | 启动 XIoT 云连接 |
| `void joyinside_iot_cloud_disconnect();` | 断开 XIoT 云连接 |
| `int joyinside_iot_cloud_init();` | 初始化 XIoT 云客户端 |
| `void joyinside_iot_cloud_deinit();` | 反初始化 XIoT 云客户端 |
| `void *get_xcp_client_ctx();` | 获取底层 xcp 客户端上下文 |
| `int joyinside_iot_cloud_is_connected();` | 查询云连接状态 |
| `void first_req_notfy_all_check(int sec);` | 首次全量上报计时（实现被 `#if 0` 屏蔽） |
| `void reset_req_notify_all_timeout(int32_t timeout_ms);` | 设置全量上报倒计时（秒） |
| `void req_notify_all(int sec);` | 周期递减上报计时并在到点时触发全量上报 |
| `void req_notify_self_time_reset();` | 复位本端上报计时（3 小时） |
| `void device_timer_write(const char *id, int siid, int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);` | 处理云端对定时器物模型的写入 |
| `void timer_prop_read(const char *id, int siid, int piid, xiot_prop_result_t *result);` | 处理云端对定时器物模型的读取 |
| `void device_timer_notify(void *ctx);` | 上报定时器属性 |
| `void timer_prop_notify_set(int piid, xiot_prop_val_t *val);` | 设置待上报的定时器属性 |

### 9.2 `main/xiot_cloud/module_spec.h`

| 函数签名 | 说明 |
|---------|------|
| `void service_timer_notify();` | 定时器服务：属性上报 |
| `void service_timer_change(int prop_count, int piids[]);` | 定时器服务：属性变化回应 |
| `void service_timer_read(int piid, xiot_prop_result_t *result);` | 定时器服务：属性读取回应 |
| `void service_timer_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);` | 定时器服务：属性写入处理 |
| `void service_devinfo_notify();` | 设备信息服务：属性上报 |
| `void service_devinfo_read(int piid, xiot_prop_result_t *result);` | 设备信息服务：属性读取回应 |
| `void service_wifi_notify();` | WiFi 服务：属性上报 |
| `void service_wifi_read(int piid, xiot_prop_result_t *result);` | WiFi 服务：属性读取回应 |
| `void service_speaker_notify();` | 扬声器服务：属性上报 |
| `void service_speaker_change(int prop_count, int piids[]);` | 扬声器服务：属性变化回应 |
| `void service_speaker_read(int piid, xiot_prop_result_t *result);` | 扬声器服务：属性读取回应 |
| `void service_speaker_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);` | 扬声器服务：属性写入处理 |
| `void service_mic_change(int prop_count, int piids[]);` | 麦克风服务：属性变化回应 |
| `void service_mic_read(int piid, xiot_prop_result_t *result);` | 麦克风服务：属性读取回应 |
| `void service_mic_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);` | 麦克风服务：属性写入处理 |
| `void service_joyinside_notify();` | JoyInside 服务：属性上报 |
| `void service_joyinside_change(int prop_count, int piids[]);` | JoyInside 服务：属性变化回应 |
| `void service_joyinside_read(int piid, xiot_prop_result_t *result);` | JoyInside 服务：属性读取回应 |
| `void service_joyinside_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);` | JoyInside 服务：属性写入处理 |
| `void service_alarm_notify();` | 闹钟服务：属性上报 |
| `void service_alarm_change(int prop_count, int piids[]);` | 闹钟服务：属性变化回应 |
| `void service_alarm_read(int piid, xiot_prop_result_t *result);` | 闹钟服务：属性读取回应 |
| `void service_alarm_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);` | 闹钟服务：属性写入处理 |
| `void module_propites_notify();` | 上报全部物模型属性 |

### 9.3 `main/xiot_cloud/ota_message.h`

| 函数签名 | 说明 |
|---------|------|
| `void cloud_ota_state_report(void *usr_dat, int ota_state, int result, int percent);` | OTA 状态上报回调 |
| `const char *ac_check_ota(xiot_props_t *p, char *md5);` | 检查云端 OTA 属性并返回固件 URL |

### 9.4 `main/xiot_cloud/resource_download.h`

| 函数签名 | 说明 |
|---------|------|
| `int spiffs_delete_if_exist(const char *file_name);` | 删除已存在的 SPIFFS 文件 |
| `int file_download(char *url, char *file_name, int file_size, char *md5, download_progress_cb_t cb, void *user_data);` | 下载文件到 SPIFFS，带进度回调 |
| `int simple_file_download(char *url, char *file_path);` | 简化下载（无进度回调） |
| `int file_download_thread(char *url, char *file_path, int file_size, char *md5, download_progress_cb_t cb, void *user_data);` | 创建线程下载文件 |

### 9.5 `main/xiot_cloud/timestamp_calc.h`

| 函数签名 | 说明 |
|---------|------|
| `int timestamp_calc(uint64_t receive, uint64_t transmit);` | 由收/发时间戳计算时间偏差 |
| `int timestamp_set(uint64_t timestamp);` | 设置系统时间戳 |
| `void time_sync_timer_create(void);` | 创建周期性时间同步定时器 |
| `void time_sync_timer_delete(void);` | 删除时间同步定时器 |

### 9.6 `main/xiot_cloud/color_request.h`

| 函数签名 | 说明 |
|---------|------|
| `joyinside_err_t color_default_request(char *url, char *body, color_params_response_func response_func, void *user_ptr);` | 发送颜色/灯效请求并回调响应 |

> **注意**
>
> - `module_spec.h` 的 `service_*` 函数由物模型框架回调，应用层通常不直接调用；`*_notify()` 主动上报、`*_change()` 回应属性变化、`*_read()` 回应读请求、`*_write()` 处理写请求。
> - `first_req_notfy_all_check()` 仅有声明，实现位于 `main/xiot_cloud/cloud.c` 的 `#if 0` 块中，实际不可链接。
> - `reset_req_notify_all_timeout()` 的形参名在头文件中为 `timeout_ms`，实现中按秒使用。

---

## 10. JoyInside AI 通道（joyinside）

`main/joyinside/` 是 JoyInside AI 云通道（WebSocket）：`joyinside.h` 负责连接与对话控制，
`audio_message.h` 定义音频消息帧与各类事件发送，`joyinside_book.h` 是有声书播放/下载状态机，
`base64.h`、`joyinside_hmac.h`、`hmac_signature.h`、`jwt.h`、`ws_params.h` 提供鉴权与参数构造。
协议报文与交互流程见 [Joyinside 云连接](Joyinside.md)。

延伸阅读：[Joyinside 云连接](Joyinside.md) · [Main 应用层 API](main.md)

### 10.1 `main/joyinside/joyinside.h`

| 函数签名 | 说明 |
|---------|------|
| `char *joyinside_botid_get();` | 获取 bot id |
| `char *joyinside_devtoken_get();` | 获取设备 token |
| `char *joyinside_uid_get();` | 获取用户 uid |
| `int joyinside_cloud_timer_reset();` | 重置云连接保活定时器 |
| `int joyinside_cloud_init();` | 初始化 JoyInside 云连接 |
| `void joyinside_cloud_deinit();` | 反初始化 JoyInside 云连接 |
| `int joyinside_cloud_is_connected();` | 查询云连接状态 |
| `int joyinside_cloud_connect();` | 建立 WebSocket 连接 |
| `int joyinside_cloud_disconnect();` | 断开 WebSocket 连接 |
| `void joyinside_cloud_chat_interrupt();` | 打断当前对话 |
| `void joyinside_cloud_chat_audio_finish();` | 通知上行音频结束 |
| `int joyinside_cloud_chat_update();` | 更新对话参数 |
| `int joyinside_cloud_chat_reset();` | 复位对话状态 |
| `int joyinside_cloud_text_to_speech(char *text);` | 请求文本转语音 |
| `int joyinside_cloud_text_input(char *text);` | 发送文本输入（LLM 通道） |

### 10.2 `main/joyinside/joyinside_book.h`

| 函数签名 | 说明 |
|---------|------|
| `int joyinside_book_ping();` | 有声书 ping 保活 |
| `void set_chat_timer(bool);` | 开启/关闭对话定时器 |
| `int audio_book_stop();` | 停止有声书播放 |
| `int joyinside_cloud_is_connected();` | 查询云连接状态 |
| `int joyinside_cloud_connect();` | 建立 WebSocket 连接 |
| `void joyinside_book_play_start();` | 标记有声书进入播放流程 |
| `void joyinside_book_play_stop();` | 标记有声书退出播放流程 |
| `void joyinside_book_download_start();` | 标记有声书进入下载流程 |
| `void joyinside_book_download_stop();` | 标记有声书退出下载流程 |
| `bool joyinside_book_is_download();` | 查询是否处于有声书下载流程 |
| `bool joyinside_book_is_playing();` | 查询是否处于有声书播放流程 |
| `int audio_book_play(audio_message_t *msg, char *id, char *chapter_id, char *audio_url, int total_length, int progress);` | 播放指定书籍/章节 |
| `int joyinside_book_finish();` | 结束有声书会话 |
| `int joyinside_book_init();` | 初始化有声书模块 |
| `bool joyinside_book_is_process();` | 查询是否有有声书流程进行中 |
| `int audio_wakeup_book_continue();` | 唤醒后继续有声书播放 |
| `int audio_wakeup_book_stop();` | 唤醒后停止有声书播放 |

### 10.3 `main/joyinside/audio_message.h`

| 函数签名 | 说明 |
|---------|------|
| `audio_message_t * audio_message_create(const char *uid);` | 创建音频消息句柄 |
| `int audio_message_send(void *ctx, audio_message_t *msg, const uint8_t *audio_data, size_t data_len);` | 发送一帧音频数据 |
| `int audio_finish_event_send(void *ctx, audio_message_t *msg);` | 发送 audio finish 事件 |
| `int audio_init_event_send(void *ctx, audio_message_t *msg);` | 发送 audio init 事件 |
| `int audio_ping_send(void *ctx, audio_message_t *msg);` | 发送 audio ping |
| `int audio_interrupt_send(void *ctx, audio_message_t *msg);` | 发送打断事件 |
| `int audio_text_input_send(void *ctx, audio_message_t *msg, char *text);` | 发送文本输入事件 |
| `int audio_text_to_speech(void *ctx, audio_message_t *msg, char *text);` | 发送 TTS 请求 |
| `void audio_message_free(audio_message_t *msg);` | 释放音频消息句柄 |
| `void audio_message_reset(audio_message_t *msg);` | 复位音频消息状态 |
| `int audio_message_book_play(audio_message_t *msg, char *bookid, char *chapterid);` | 发送有声书播放消息 |
| `int audio_message_book_stop(audio_message_t *msg, char *bookid, char *chapterid, int progress, bool finish);` | 发送有声书停止消息（含进度与完成标志） |
| `int audio_message_book_ping(audio_message_t *msg);` | 发送有声书 ping |

### 10.4 `main/joyinside/base64.h`

| 函数签名 | 说明 |
|---------|------|
| `size_t joyinside_base64_encode_len(size_t input_length);` | 计算 Base64 编码后长度 |
| `int joyinside_base64_encode(unsigned char *dst, size_t dlen, const unsigned char *src, size_t slen);` | Base64 编码，成功返回 0 |
| `size_t joyinside_base64_decode_len(size_t input_length);` | 计算 Base64 解码后长度 |
| `int joyinside_base64_decode(unsigned char *dst, size_t dlen, const unsigned char *src, size_t slen);` | Base64 解码，成功返回实际解码长度 |

### 10.5 `main/joyinside/hmac_signature.h`

| 函数签名 | 说明 |
|---------|------|
| `int joyinside_cloud_signature(char *accessKeyID, char *accessKeySecret, char *accessNonce, char *accessTimestamp, char *botId, char hexdigest[33]);` | 生成云端鉴权签名 |

### 10.6 `main/joyinside/joyinside_hmac.h`

| 函数签名 | 说明 |
|---------|------|
| `joyinside_err_t hmac_sha256_sign(const unsigned char *key, size_t key_len, const unsigned char *data, size_t data_len, uint8_t *output);` | 计算 HMAC-SHA256 签名 |
| `joyinside_err_t hmac_md5_sign(const unsigned char *key, size_t key_len, const unsigned char *data, size_t data_len, uint8_t *output);` | 计算 HMAC-MD5 签名 |
| `char* bytes_to_hex(const uint8_t* bytes, int length);` | 字节数组转十六进制字符串（调用方释放） |
| `int md5_sum(char *data, int len, char hash[33]);` | 计算 MD5，输出 32 字符十六进制串 |

### 10.7 `main/joyinside/jwt.h`

| 函数签名 | 说明 |
|---------|------|
| `int xiot_jwt_calculation(const char *did, const char *device_token, char *jwt_data);` | 计算 XIoT JWT |

### 10.8 `main/joyinside/ws_params.h`

| 函数签名 | 说明 |
|---------|------|
| `char* ws_generate_auth_params(const char *accessKeyID, const char *accessKeySecret, const char *botid, const char *version, char access_sign[33]);` | 生成 WebSocket 鉴权参数 |

> **注意**
>
> - `joyinside_cloud_is_connected()` 与 `joyinside_cloud_connect()` 在 `joyinside.h` 与 `joyinside_book.h` 中重复声明，因此同时出现在 10.1 与 10.2 两张表中，签名一致。
> - `main/joyinside/joyinside.h` 的头文件保护宏只写了 `#ifndef JOYSINDIE_CLOUD_H`，缺少配对的 `#define`/`#endif`。
> - `audio_message_*()` 的第一个参数是底层客户端上下文（`void *ctx`），不是 `audio_message_t`。

---

## 11. 日志（joyinside_log）

`components/joyinside_log/` 提供分级日志：级别宏 `joyinside_log_verbose/debug/info/warn/err`
统一走 `joyinside_log_printf()`，输出函数可通过 `joyinside_log_set_func()` 替换（例如接到 UART
或环形缓冲）。级别与宏用法见 [日志组件](log.md)。

延伸阅读：[日志组件](log.md) · [Components 组件 API](components.md)

### 11.1 `components/joyinside_log/joyinside_log.h`

| 函数签名 | 说明 |
|---------|------|
| `int joyinside_log_get_level(void);` | 读取当前日志级别 |
| `void joyinside_log_set_level(int level);` | 设置日志级别（`JOYINSIDE_LOG_LEVEL_*`） |
| `void joyinside_log_set_func(joyinside_log_func_t func);` | 替换底层输出函数 |
| `void joyinside_log_printf(int level, const char *fmt, ...);` | 按级别格式化输出一条日志 |
| `void joyinside_log_printf_hex(int level, const void *buf, int len);` | 按级别输出十六进制数据块 |

### 11.2 日志级别

| 级别 | 值 | 便捷宏 |
|------|----|--------|
| `JOYINSIDE_LOG_LEVEL_VERBOSE` | 0 | `joyinside_log_verbose(fmt, ...)` |
| `JOYINSIDE_LOG_LEVEL_DEBUG` | 1 | `joyinside_log_debug(fmt, ...)` |
| `JOYINSIDE_LOG_LEVEL_INFO` | 2 | `joyinside_log_info(fmt, ...)` |
| `JOYINSIDE_LOG_LEVEL_WARNING` | 3 | `joyinside_log_warn(fmt, ...)` |
| `JOYINSIDE_LOG_LEVEL_ERROR` | 4 | `joyinside_log_err(fmt, ...)` |

> **注意**
>
> - 默认输出函数为 `printf`；`joyinside_log_set_func(NULL)` 会让后续日志调用空指针，需要恢复默认时传回 `printf`。
> - `joyinside_log_printf()` / `joyinside_log_printf_hex()` 会丢弃级别小于当前设置级别的日志。

---

## 12. 通用工具库（joyinside_util）

`components/joyinside_util/` 是全局通用工具集：错误码、事件总线、KV 存储、互斥锁、时间与
定时器。`joyinside_err_t` 采用与 `esp_err_t` 相同的正数错误码风格（`JOYINSIDE_OK`=0，
`JOYINSIDE_ERR_FAIL`=-1，其余为 `0x101` 起的正值，枚举全表见 12.6）。各文件用法与示例见
[Components 组件 API](components.md)；时间/定时器细节见 [工具库](util.md)。

延伸阅读：[Components 组件 API](components.md) · [工具库](util.md)

### 12.1 `components/joyinside_util/joyinside_event.h`

| 函数签名 | 说明 |
|---------|------|
| `joyinside_err_t joyinside_event_register(int eventid, joyinside_event_cb_t cb, void *data);` | 注册事件回调（事件 id → 回调 + 用户数据） |
| `joyinside_err_t joyinside_set_event(int eventid);` | 触发一个事件 |
| `joyinside_err_t joyinside_event_init(int new_task);` | 初始化事件总线，`new_task` 决定是否新建任务 |
| `void joyinside_event_run();` | 事件循环主体 |
| `void joyinside_event_finish();` | 结束事件循环 |

### 12.2 `components/joyinside_util/joyinside_kv.h`

| 函数签名 | 说明 |
|---------|------|
| `void joyinside_kv_init(void);` | 初始化 KV 存储 |
| `int joyinside_kv_set(const char *key, const void *val, int len);` | 写入默认命名空间键值 |
| `int joyinside_kv_get(const char *key, void *buf, int *len);` | 读取默认命名空间键值，`*len` 传入缓冲长度、传出实际长度 |
| `int joyinside_kv_del(const char *key);` | 删除默认命名空间键 |
| `int joyinside_kv_custom_set(const char *namespace_name, const char *key, const void *val, int len);` | 写入指定命名空间键值 |
| `int joyinside_kv_custom_get(const char *namespace_name, const char *key, void *buf, int *len);` | 读取指定命名空间键值 |
| `int joyinside_kv_custom_del(const char *namespace_name, const char *key);` | 删除指定命名空间键 |
| `int joyinside_kv_erase();` | 清空 KV 存储 |

### 12.3 `components/joyinside_util/joyinside_mutex.h`

| 函数签名 | 说明 |
|---------|------|
| `joyinside_mutex_t *joyinside_mutex_create();` | 创建互斥锁 |
| `void joyinside_mutex_destory(joyinside_mutex_t *mutex);` | 销毁互斥锁 |
| `int joyinside_mutex_lock(joyinside_mutex_t *mutex);` | 加锁（阻塞） |
| `int joyinside_mutex_unlock(joyinside_mutex_t *mutex);` | 解锁 |
| `int joyinside_mutex_trylock(joyinside_mutex_t *mutex);` | 尝试加锁（非阻塞） |

### 12.4 `components/joyinside_util/joyinside_time.h`

| 函数签名 | 说明 |
|---------|------|
| `uint64_t joyinside_get_tick_ms(void);` | 读取系统 tick（毫秒） |
| `uint64_t joyinside_get_timestamp_ms(void);` | 读取当前时间戳（毫秒） |
| `uint64_t joyinside_get_timestamp_sec(void);` | 读取当前时间戳（秒） |
| `void joyinside_timestamp_ms_str(char buf[32]);` | 把当前时间戳格式化为毫秒字符串 |
| `void joyinside_timestamp_sec_str(char buf[32]);` | 把当前时间戳格式化为秒字符串 |
| `void joyinside_date_ms_str(char buf[32]);` | 把当前时间格式化为日期时间串（含毫秒） |
| `void joyinside_date_sec_str(char buf[32]);` | 把当前时间格式化为日期时间串（不含毫秒） |
| `int joyinside_random_string(char *str, int length);` | 生成指定长度的随机字符串 |
| `int system_time_get(system_time_t *time);` | 读取本地时间结构体，0 表示成功 |
| `int uuid_generate(char uuid[UUID_STRING_LEN+1]);` | 生成 36 字符 UUID 字符串，0 表示成功 |

### 12.5 `components/joyinside_util/joyinside_timer.h`

| 函数签名 | 说明 |
|---------|------|
| `int joyinside_timer_init();` | 初始化定时器模块 |
| `void joyinside_timer_deinit();` | 反初始化定时器模块 |
| `int joyinside_timer_start(joyinside_timer_t *timer, uint64_t delay_ms);` | 启动定时器（延时毫秒） |
| `void joyinside_timer_free(joyinside_timer_t *timer);` | 释放定时器 |
| `int joyinside_timer_stop(joyinside_timer_t *timer);` | 停止定时器 |
| `int joyinside_timer_reset(joyinside_timer_t *timer, uint64_t delay_ms);` | 重置定时器延时并重新计时 |
| `joyinside_timer_t *joyinside_timer_create(char *name, uint64_t delay_ms, joyinside_timer_timeout_fn fn, void *params);` | 创建定时器（名称、延时、超时回调、参数） |
| `void joyinside_timer_debug_check();` | 打印定时器调试信息 |

### 12.6 错误码

| 名称 | 值 |
|------|----|
| `JOYINSIDE_OK` / `JOYINSIDE_ERR_OK` | 0 |
| `JOYINSIDE_ERR_FAIL` | -1 |
| `JOYINSIDE_ERR_NO_MEM` | 0x101 |
| `JOYINSIDE_ERR_INVALID_ARG` | 0x102 |
| `JOYINSIDE_ERR_INVALID_STATE` | 0x103 |
| `JOYINSIDE_ERR_INVALID_SIZE` | 0x104 |
| `JOYINSIDE_ERR_NOT_FOUND` | 0x105 |
| `JOYINSIDE_ERR_NOT_SUPPORTED` | 0x106 |
| `JOYINSIDE_ERR_TIMEOUT` | 0x107 |
| `JOYINSIDE_ERR_INVALID_RESPONSE` | 0x108 |
| `JOYINSIDE_ERR_INVALID_CRC` | 0x109 |
| `JOYINSIDE_ERR_INVALID_VERSION` | 0x10A |
| `JOYINSIDE_ERR_INVALID_MAC` | 0x10B |
| `JOYINSIDE_ERR_NOT_FINISHED` | 0x10C |
| `JOYINSIDE_ERR_NOT_ALLOWED` | 0x10D |
| `JOYINSIDE_ERR_BUSY` | 0x10E |
| `JOYINSIDE_ERR_NOT_INIT` | 0x10F |
| `JOYINSIDE_ERR_BUFFER_TOO_SMALL` | 0x110 |
| `JOYINSIDE_ERR_STORAGE` | 0x111 |

> **注意**
>
> - `joyinside_timer_create()` 的 `name` 参数类型为 `char *`（非 `const char *`）。
> - `joyinside_mutex_destory()` 为头文件中的原始拼写（不是 `destroy`），调用时以头文件为准。

---

## 13. WiFi 管理（wifi_manager）

`components/wifi_manager/` 封装 STA 连接、状态机、失败原因与定时循环扫描。
连接状态为 `wifi_state_t`（`IDLE`/`CONNECTING`/`DISCONNECTED`/`FAILED`/`CONNECTED`/`GOT_IP`），
失败原因由 `wifi_manager_fail_get()` 返回 `wifi_fail_type_t`。配网流程见
[Boot 与配网](boot-and-provisioning.md)，模块用法见 [Components 组件 API](components.md)。

延伸阅读：[Boot 与配网](boot-and-provisioning.md) · [Components 组件 API](components.md)

### 13.1 `components/wifi_manager/wifi_manager.h`

| 函数签名 | 说明 |
|---------|------|
| `joyinside_err_t wifi_manager_init(void);` | 初始化 WiFi 管理器 |
| `void wifi_manager_stop(void);` | 停止 WiFi 管理器工作流 |
| `wifi_state_t wifi_manager_status_get(void);` | 读取当前 WiFi 状态 |
| `wifi_fail_type_t wifi_manager_fail_get(void);` | 读取最近一次失败原因 |
| `void wifi_manager_deinit(void);` | 反初始化 WiFi 管理器 |
| `joyinside_err_t wifi_manager_connect(const char *ssid, const char *password);` | 以 SSID/密码连接 WiFi |
| `joyinside_err_t wifi_manager_disconnect(void);` | 断开 WiFi |
| `int wifi_manager_is_connected(void);` | 查询是否已连通（状态达到 `JOYINSIDE_WIFI_STATE_GOT_IP`） |
| `int8_t wifi_manager_get_rssi(void);` | 读取信号强度（dBm） |
| `char *wifi_manager_get_ip(void);` | 读取本机 IP 字符串 |
| `char *wifi_manager_get_mask(void);` | 读取子网掩码字符串 |
| `char *wifi_manager_get_mac(void);` | 读取 MAC 字符串 |
| `char *wifi_manager_get_gw(void);` | 读取网关字符串 |
| `esp_err_t wifi_manager_start_scan(const wifi_mgr_scan_config_t *config);` | 启动定时循环扫描 |
| `int wifi_scan_target(const char *target_ssid);` | 扫描指定目标 SSID 是否存在 |
| `esp_err_t wifi_manager_stop_scan(void);` | 停止循环扫描并释放缓存 |
| `esp_err_t wifi_manager_get_scan_result(const wifi_mgr_ap_info_t **ap_list, uint16_t *ap_count);` | 读取缓存的扫描结果（调用方不释放） |
| `int wifi_manager_is_connecting();` | 查询是否正在连接 |

### 13.2 关键类型

| 类型 | 说明 |
|------|------|
| `wifi_mgr_ap_info_t` | AP 信息：`ssid[32]`、`rssi`、`auth_mode`、`is_open` |
| `wifi_mgr_scan_config_t` | 扫描配置：总时长、间隔、已扫描时长、最大 AP 数 |
| `wifi_state_t` | 连接状态机状态 |
| `wifi_fail_type_t` | 失败类型：无连接/断开/无 IP/弱信号/AP 未找到/认证失败/连接失败/内部错误 |

> **注意**
>
> - `wifi_manager_get_ip()` / `wifi_manager_get_mask()` / `wifi_manager_get_mac()` / `wifi_manager_get_gw()` 返回管理器内部缓冲区指针，连接状态变化时内容会被更新，调用方不要释放。
> - `wifi_manager_start_scan()` 的 `total_duration_ms` 为 0 表示不限时长，需自行调用 `wifi_manager_stop_scan()`。

---

## 14. BLE 配网与服务（nimble_app）

`components/nimble_app/` 基于 NimBLE 实现 BLE 配网与物模型服务：`nimble_app.h` 是启动/停止与
配网完成回调，`ble_gatt_tls.h` 是 GATT 服务初始化与连接管理，`ble_message.h` 是物模型消息
（属性读写/上报、事件、动作）与配网消息，`gatt_tls/` 是自研的安全传输层（握手、上下层分帧、
加解密、HKDF）。协议格式与配网报文见 [Components 组件 API](components.md) 与
[Boot 与配网](boot-and-provisioning.md)。

延伸阅读：[Components 组件 API](components.md) · [Boot 与配网](boot-and-provisioning.md)

### 14.1 `components/nimble_app/nimble_app.h`

| 函数签名 | 说明 |
|---------|------|
| `void nimble_app_set_cb(nimble_app_cb_t cb, void *usr_data, int always_run);` | 注册配网完成回调（`always_run` 控制是否常驻） |
| `void nimble_app_start(const char *name, const char *did, const uint8_t *mac, uint32_t pid, uint16_t model_id);` | 启动 BLE 配网服务（名称、DID、MAC、PID、型号 ID） |
| `void nimble_app_stop(void);` | 停止 BLE 配网服务 |
| `void nimble_adv_start(void);` | 开始 BLE 广播 |
| `void nimble_adv_stop(void);` | 停止 BLE 广播 |

### 14.2 `components/nimble_app/ble_gatt_tls.h`

| 函数签名 | 说明 |
|---------|------|
| `int gatt_tls_srv_init(void);` | 初始化 GATT TLS 服务 |
| `void ble_gatt_tls_reset_connection(void);` | 重置 GATT TLS 连接句柄 |
| `void start_advertise(void);` | 开始广播 |
| `int nimble_server_gap_event(struct ble_gap_event *event, void *arg);` | NimBLE GAP 事件处理入口 |
| `void ble_server_disconnect_safe(void);` | 安全断开当前连接 |

### 14.3 `components/nimble_app/ble_message.h`

| 函数签名 | 说明 |
|---------|------|
| `int ble_message_reset(int conn_id);` | 复位指定连接的消息状态 |
| `int ble_message_send_ack(uint8_t msgid, uint8_t errcode);` | 发送 ACK（消息 id + 错误码） |
| `int property_notify(struct service *service);` | 上报属性 |
| `int property_change(struct service *service);` | 上报属性变化 |
| `int property_read_reponse(uint8_t msgid, uint8_t siid_count, struct service *services);` | 回复属性读请求 |
| `int ble_model_event(uint8_t eiid, struct service *s);` | 上报事件 |
| `int action_out(uint8_t msgid, uint8_t aid, uint32_t runid, int8_t status, struct service *services);` | 回复动作执行结果 |
| `int ble_message_register_model_callback(property_write_request_cb write_cb, property_read_request_cb read_cb, action_in_cb action_in_cb);` | 注册物模型回调（写/读/动作） |
| `int ble_register_config_callback(reset_cb reset_cb, wifi_config_cb wifi_config_cb);` | 注册配网回调（复位/WiFi 配置） |

### 14.4 `components/nimble_app/common.h`

| 函数签名 | 说明 |
|---------|------|
| `void jd_dev_model_recv(jd_peer_device_t *src, jd_peer_device_t *dst, const uint8_t *msg, size_t len);` | 物模型消息接收入口 |

### 14.5 `components/nimble_app/gatt_tls/jd_gatt_tls.h`

| 函数签名 | 说明 |
|---------|------|
| `int jd_gatt_tls_init(void);` | 初始化 GATT TLS 层 |
| `int jd_gatt_tls_set_base_key(uint8_t key[KEY_LEN]);` | 设置基础密钥 |
| `int jd_gatt_tls_set_user_salt(uint8_t *user_salt, size_t user_salt_len);` | 设置用户 salt |
| `int jd_gatt_tls_set_oob_type(gatt_tls_oob_type_t oob_type);` | 设置 OOB 类型 |
| `int jd_gatt_tls_get_current_oob_type(void);` | 读取当前 OOB 类型 |
| `int jd_gatt_tls_deinit(void);` | 反初始化 GATT TLS 层 |
| `int jd_gatt_tls_set_static_oob(const uint8_t *oob, size_t oob_len);` | 设置静态 OOB 数据 |
| `int jd_gatt_tls_register_output_number_callback(output_number output_number_cb, output_stop output_stop_cb);` | 注册数字输出回调 |
| `int jd_gatt_tls_register_output_string_callback(output_string output_string_cb, output_stop output_stop_cb);` | 注册字符串输出回调 |
| `int jd_gatt_tls_register_input_callback(notify_user_input input_cb);` | 注册用户输入通知回调 |
| `int jd_gatt_tls_input_string(void *cipher_ctx, const char *str);` | 输入字符串口令 |
| `int jd_gatt_tls_input_number(void *cipher_ctx, uint32_t num);` | 输入数字口令 |
| `int jd_gatt_tls_input_key_push(void *cipher_ctx);` | 输入按键确认口令 |
| `int jd_gatt_tls_connect(int conn_id, const gatt_tls_ctx_t *ctx);` | 发起 TLS 握手（连接级） |
| `int jd_gatt_tls_disconnect(int conn_id);` | 断开 TLS 通道 |
| `int jd_gatt_tls_send(int conn_id, const uint8_t *data, size_t len);` | 经 TLS 通道发送应用数据 |
| `void jd_gatt_tls_recv(int conn_id, const uint8_t *data, size_t len);` | 接收并解密应用数据 |

### 14.6 `components/nimble_app/gatt_tls/lower_tls.h`

| 函数签名 | 说明 |
|---------|------|
| `int lower_trans_open(int conn_id, int mtu, jd_service_send_cb_t send_cb);` | 打开下层传输通道 |
| `int lower_trans_close(int conn_id);` | 关闭下层传输通道 |
| `int lower_trans_send(int conn_id, uint8_t *data, size_t len);` | 下层分帧发送 |
| `int lower_trans_recv(int conn_id, const uint8_t *data, size_t len);` | 下层分帧接收 |

### 14.7 `components/nimble_app/gatt_tls/upper_tls.h`

| 函数签名 | 说明 |
|---------|------|
| `int upper_tls_encrypt(gatt_tls_cipher_t *cipher, const uint8_t *in, size_t len, uint8_t *out);` | 上层数据加密（输出需预留头尾空间） |
| `int upper_tls_decrypt(gatt_tls_cipher_t *cipher, const uint8_t *in, size_t len, uint8_t *out);` | 上层数据解密 |
| `void upper_trans_recv(int conn_id, const uint8_t *data, size_t len);` | 上层接收分发 |

### 14.8 `components/nimble_app/gatt_tls/hkdf_sha256.h`

| 函数签名 | 说明 |
|---------|------|
| `int custom_hkdf_sha256(const unsigned char *salt, unsigned int salt_len, const unsigned char *ikm, unsigned int ikm_len, const unsigned char *info, unsigned int info_len, unsigned char *okm, unsigned int okm_len);` | HKDF-SHA256 密钥派生 |

### 14.9 关键类型

| 类型 | 说明 |
|------|------|
| `nimble_app_cb_t` | 配网完成回调：server_url、token、ssid、psk、timestamp、raw_param |
| `wifi_status_t` | 配网状态应答码：0x0000 成功、0x0001 连接 WiFi、0x8001 失败、0x0002/0x8002 证书、0x0003/0x8003 服务器、0xFFFE/0xFFFF 异常 |
| `gatt_tls_ctx_t` | TLS 通道上下文：角色、类型、MTU、收/发/建链/断链/握手状态回调 |
| `gatt_handshake_status_t` | 握手状态：成功、服务端解密/校验失败、跳过、重启、客户端各类失败 |
| `struct service` / `struct property` | 物模型消息：服务（siid + 属性数组）与属性（piid、长度、值） |

> **注意**
>
> - `ble_message.h` 在头文件内直接定义了一个无返回类型的函数体 `ble_property_write(void *up, void *data, int len) { }`，该定义不合法且未声明原型，任何包含该头文件的编译单元都会看到它。
> - `jd_gatt_tls.h` 与 `gatt_tls/upper_tls.h` 都定义了 `KEY_LEN`（均为 16），同时包含两者会产生宏重定义告警。
> - `jd_gatt_tls.h` 的 `nimble_server_gap_event()` 参数使用了 `struct ble_gap_event *`，调用方需先包含 NimBLE 的 `host/ble_gap.h`。

---

## 15. XCP 云客户端（xcp_client）

`components/xcp_client/` 是 XIoT 云连接的底层实现：`xcp_transport.h` 负责证书/TLS 通道建立与
读写，`xcp_client.h` 在其上提供业务客户端（上下文、URL、收发、通知回调），`xiot_protocol.h`
负责物模型消息的构造与解析，`xcp_verify_default.h` 是默认校验实现（curve25519、ed25519、
ChaCha20-Poly1305、HKDF 等），`netconfig.h` 是配网模块的门面。消息类型与用法见
[Components 组件 API](components.md)。

延伸阅读：[Components 组件 API](components.md)

### 15.1 `components/xcp_client/src/xcp_client.h`

| 函数签名 | 说明 |
|---------|------|
| `void *xcp_client_new(const char *did, const char *dev_type, const char *dev_crt, const char *dev_key);` | 创建客户端上下文（DID、设备类型、证书、私钥） |
| `void xcp_client_delete(void *ctx);` | 销毁客户端上下文 |
| `void xcp_client_set_url(void *ctx, const char *url, int opt_port);` | 设置服务器 URL 与端口 |
| `int xcp_client_start(void *ctx);` | 启动客户端连接 |
| `void xcp_client_stop(void *ctx);` | 停止客户端连接 |
| `int xcp_client_get_packet_id(void *ctx, char id[21]);` | 生成消息 id（21 字节缓冲） |
| `int xcp_client_send_raw(void *ctx, const unsigned char *data, int len);` | 发送原始数据 |
| `int xcp_client_send(void *ctx, cJSON *data);` | 发送 cJSON 消息 |
| `void xcp_client_register_notify(void *ctx, xcp_msg_cb_t msg_cb, xcp_connect_evt_cb_t connect_cb, void *param);` | 注册消息与连接状态回调 |
| `int xcp_client_is_connected(void *ctx);` | 查询连接状态 |
| `void xcp_client_generate_accesskey(char *original, char *accesskey);` | 由原始密钥派生 accesskey |

### 15.2 `components/xcp_client/src/xcp_transport.h`

| 函数签名 | 说明 |
|---------|------|
| `void *xcp_new(const dev_info_t *dev_info);` | 创建传输层上下文 |
| `void xcp_free(void *ctx);` | 释放传输层上下文 |
| `int xcp_connect(void *ctx, const char *url, int opt_port, uint32_t timeout_ms);` | 建立传输层连接（含超时） |
| `void xcp_disconnect(void *ctx);` | 断开传输层连接 |
| `int xcp_write(void *ctx, const unsigned char *buf, int len, uint32_t timeout_ms);` | 写入数据（含超时） |
| `int xcp_read(void *ctx, unsigned char *buf, int len, uint32_t timeout_ms);` | 读取数据（含超时） |

### 15.3 `components/xcp_client/src/netconfig.h`

| 函数签名 | 说明 |
|---------|------|
| `void *net_config_start(const char *did, int productId, netconfig_cb_t cb, void *user_data);` | 启动配网流程 |
| `void *net_config_stop(void *ctx);` | 停止配网流程 |

### 15.4 `components/xcp_client/src/xcp_verify_default.h`

| 函数签名 | 说明 |
|---------|------|
| `int init_message_create(char *buf, int len, unsigned int timestamp);` | 构造初始化消息 |
| `int verify_start_message_create(char *buf, int len, unsigned int timestamp, const char *publick_key);` | 构造校验开始消息 |
| `int verify_finish_message_create(char *buf, int len, unsigned int timestamp, const char *did, const char *dev_type, unsigned char signature[64]);` | 构造校验完成消息 |
| `int xcp_tls_psk_handshake_message_create(char *buf, int len, unsigned int timestamp, const char *did, const char *dev_type, int product_id);` | 构造 PSK 握手消息 |
| `int server_init_message_check(const char *buf, int len);` | 校验服务端初始化消息 |
| `int server_verify_start_message_check(const char *buf, int len, char **server_pub_key, char **server_signature);` | 校验服务端“校验开始”消息 |
| `int server_verify_finsh_check(const char *buf, int len);` | 校验服务端“校验完成”消息 |
| `void curve25519_create_key(unsigned char public_key[32], unsigned char secret_key[32]);` | 生成 curve25519 密钥对 |
| `void curve25519_generate_shared_key(unsigned char secret_key[32], const unsigned char server_pub_key[32], unsigned char share_key[32]);` | 计算 curve25519 共享密钥 |
| `void hdkf_sha1_generate_verfiky(const unsigned char share_key[32], unsigned char verify_key[32]);` | HKDF-SHA1 派生校验密钥 |
| `int chacha20Poly1305_decode_signature(unsigned char verify_key[32], const unsigned char signature[80], unsigned char out_sig[64]);` | ChaCha20-Poly1305 解密签名 |
| `int ed25519_verify_signature(const unsigned char our_pk[32], const unsigned char srv_pk[32], const unsigned char srvLTPK[32], const unsigned char signature[64]);` | ed25519 验签 |
| `void ed25519_generate_signature(const unsigned char our_pk[32], const unsigned char srv_pk[32], const unsigned char devLTPK[32], const unsigned char devLTSK[32], unsigned char signature[64]);` | ed25519 生成签名 |
| `int chacha20Poly1305_encode_signature(unsigned char verify_key[32], const unsigned char signature[64], unsigned char out_sig[80]);` | ChaCha20-Poly1305 加密签名 |
| `int chacha20Poly1305_encode_did(unsigned char verify_key[32], const unsigned char *did, int len, unsigned char *out_did);` | ChaCha20-Poly1305 加密 DID |
| `int chacha20Poly1305_encode_devtype(unsigned char verify_key[32], const unsigned char *devtype, int len, unsigned char *out_devtype);` | ChaCha20-Poly1305 加密设备类型 |
| `void hdkf_sha1_generate_encrypt_key(const unsigned char share_key[32], unsigned char srv_to_dev[32], unsigned char dev_to_srv[32]);` | HKDF-SHA1 派生加密密钥 |

### 15.5 `components/xcp_client/src/xiot_protocol.h`

| 函数签名 | 说明 |
|---------|------|
| `cJSON *xiot_summary_change_message_create(const char *id, xiot_dev_summary_t *dev_summary);` | 构造 summary change 消息 |
| `cJSON *xiot_child_add_message_create(const char *id, const char *parent_did, xiot_dev_summary_t dev_summary[], int dev_summary_cnt);` | 构造子设备添加消息 |
| `cJSON *xiot_child_remove_message_create(const char *id, const char *parent_did, const char *dev_did[], int dev_cnt);` | 构造子设备移除消息 |
| `cJSON *xiot_event_occurred_message_create(const char *id, const char *did, uint16_t siid, uint16_t eiid, const xiot_prop_arg_t args[], int args_cnt);` | 构造事件发生消息 |
| `cJSON *xiot_property_change_message_create(const char *id, xiot_prop_info_t info[], xiot_prop_val_t vals[], int prop_cnt);` | 构造属性变化消息 |
| `cJSON *xiot_property_notify_message_create(const char *id, xiot_prop_info_t infos[], xiot_prop_val_t vals[], int prop_cnt);` | 构造属性上报消息 |
| `cJSON *xiot_action_result_iq_create(const char *id, xiot_action_result_t result[], int result_cnt);` | 构造动作结果 IQ |
| `cJSON *xiot_property_write_result_iq_create(const char *id, xiot_prop_info_t info[], xiot_prop_result_t result[], int prop_cnt);` | 构造属性写结果 IQ |
| `cJSON *xiot_property_read_result_iq_create(const char *id, xiot_prop_info_t info[], xiot_prop_result_t result[], int prop_cnt);` | 构造属性读结果 IQ |
| `cJSON *xiot_get_children_result_iq_create(const char *id, xiot_dev_summary_t dev_summary[], int dev_summary_cnt);` | 构造子设备列表结果 IQ |
| `cJSON *xiot_get_access_key_query_iq_create(const char *id);` | 构造获取 accesskey 查询 IQ |
| `cJSON *xiot_set_access_key_query_iq_create(const char *id, const char *key);` | 构造设置 accesskey 查询 IQ |
| `cJSON *xiot_get_timestamp_query_iq_create(const char *id, const char *timestamp);` | 构造时间戳查询 IQ |
| `cJSON *xiot_ping_iq_create(const char *id, int query);` | 构造 ping IQ |
| `cJSON *xiot_byebye_iq_create(const char *id, int query);` | 构造 byebye IQ |
| `cJSON *xiot_rpc_result_iq_create(const char *id, cJSON *data);` | 构造 RPC 结果 IQ |
| `xiot_cloud_msg_t *xiot_cloud_msg_parse(const char *msg, int len);` | 解析云端下行消息 |
| `void xiot_cloud_msg_free(xiot_cloud_msg_t *msg);` | 释放解析结果 |
| `void xiot_action_result_release(xiot_action_result_t *result);` | 释放动作结果对象 |

### 15.6 关键宏

| 名称 | 说明 |
|------|------|
| `XCP_CONNECT_MODE` | 当前为 `XCP_TLS_CRT_MODE`（证书模式），另有 `XCP_KEY_PAIR_MODE`、`XCP_TLS_PSK_MODE` |
| `XCP_CA_CRT_PEM` | 内置 CA 证书（PEM） |
| `xcp_msg_cb_t` / `xcp_connect_evt_cb_t` | 消息回调 / 连接状态回调原型 |

> **注意**
>
> - `xcp_client_send()` 内部用 `cJSON_PrintUnformatted()` 序列化后发送并释放序列化缓冲，传入的 `cJSON *` 所有权仍归调用方。
> - `xcp_client_get_packet_id()` 的输出缓冲必须至少 `21` 字节（`XIOT_CLOUD_MSG_ID_STRING_SIZE`）。
> - `components/xcp_client/thirdparty/` 下的 curve25519、ed25519、socket HAL 为第三方代码，不计入本文覆盖统计。

---

## 16. XMODEM 传输（xmodem）

`components/xmodem/` 实现 XMODEM（128/1K）发送状态机与 CRC 工具，被 MCU OTA 复用。
`xmodem.h` 提供控制字符、块大小常量与 CRC 计算；`xmodem_transmitter.h` 提供传输器句柄与
读写/缓冲回调注册。完整状态机与用法见 [Components 组件 API](components.md) 与
[MCU OTA](MCU_OTA.md)。

延伸阅读：[MCU OTA](MCU_OTA.md) · [Components 组件 API](components.md)

### 16.1 `components/xmodem/xmodem.h`

| 函数签名 | 说明 |
|---------|------|
| `uint8_t xmodem_calculate_crc(const uint8_t *data, const uint32_t size, uint16_t *result);` | 计算 XMODEM CRC16，返回 0 表示成功 |
| `uint32_t joyinside_calculate_crc32(uint32_t crc, uint8_t const *buf, uint32_t len);` | 计算 CRC32（可分段累加） |
| `int joyinside_calculate_file_crc32(const char *file_path, uint32_t file_size, uint32_t *out_crc32);` | 计算文件 CRC32，返回 0 表示失败 |

### 16.2 `components/xmodem/xmodem_transmitter.h`

| 函数签名 | 说明 |
|---------|------|
| `xmodem_transmit_status_t xmodem_transmit_state(xmodem_handle_t handle);` | 读取传输器状态 |
| `xmodem_handle_t xmodem_transmit_create(xmodem_type_t type, uint32_t size);` | 创建传输器（块类型、总大小） |
| `void xmodem_transmit_destory(xmodem_handle_t handle);` | 销毁传输器 |
| `int xmodem_transmit_process(xmodem_handle_t handle, uint32_t current_time);` | 驱动状态机（传入当前时间） |
| `void xmodem_transmitter_set_callback_write(xmodem_handle_t handle, xmodem_transmit_write_cb_t cb);` | 设置写入回调 |
| `void xmodem_transmitter_set_callback_read(xmodem_handle_t handle, xmodem_transmit_read_cb_t cb);` | 设置读取回调 |
| `void xmodem_transmitter_set_callback_is_inbound_empty(xmodem_handle_t handle, is_inbound_empty_cb_t cb);` | 设置“接收缓冲为空”查询回调 |
| `void xmodem_transmitter_set_callback_is_outbound_full(xmodem_handle_t handle, is_outbound_full_cb_t cb);` | 设置“发送缓冲已满”查询回调 |
| `void xmodem_transmitter_set_callback_get_buffer(xmodem_handle_t handle, xmodem_transmit_get_block_cb_t cb);` | 设置按块取数据回调 |

### 16.3 关键常量

| 名称 | 值 |
|------|----|
| `XMODEM_BLOCK_SIZE` / `XMODEM_1K_BLOCK_SIZE` | 1024 |
| `XMODEM_128_BLOCK_SIZE` | 128 |
| 控制字符 | `SOH`=0x01、`STX`=0x02、`EOT`=0x04、`ACK`=0x06、`NACK`=0x15、`ETB`=0x17、`CAN`=0x18、`CTRL_Z`=0x1A、`CRC16`=0x43 |

> **注意**
>
> - `xmodem_transmit_create()` 的 `size` 为总字节数，`xmodem_transmit_process()` 需由外部按节拍调用。
> - 写入回调的 `write_status` 为出参，用于回传底层写状态。

---

## 17. 电池监测（battery）

`components/battery/battery.h` 提供电池电压采样接口。注意头文件用 `#if 0` 保留了旧的
`bat_monitor_*` 句柄式 API，实际编译的是 `battery_init()` / `battery_calc()` /
`battery_finish()` 三个函数。用法见 [Components 组件 API](components.md)。

延伸阅读：[Components 组件 API](components.md)

### 17.1 `components/battery/battery.h`

| 函数签名 | 说明 |
|---------|------|
| `bat_monitor_handle_t bat_monitor_create(const bat_monitor_config_t *config);` | 创建电池监测实例（`#if 0`，未编译） |
| `void bat_monitor_set_event_cb(bat_monitor_handle_t handle, bat_monitor_event_cb_t event_cb, void *user_data);` | 设置电池事件回调（`#if 0`，未编译） |
| `void bat_monitor_destroy(bat_monitor_handle_t handle);` | 销毁电池监测实例（`#if 0`，未编译） |
| `int battery_init();` | 初始化电池采样 |
| `float battery_calc();` | 采样并换算电池电压/电量 |
| `void battery_finish();` | 反初始化电池采样 |

> **注意**
>
> - `bat_monitor_create()` / `bat_monitor_set_event_cb()` / `bat_monitor_destroy()` 位于 `#if 0` 分支，未参与编译，调用会链接失败；对应的 `bat_monitor_handle_t`、`bat_monitor_event_t`、`bat_monitor_config_t` 同样只在 `#if 0` 内定义。

---

## 18. API 覆盖核对表

“已收录数”由脚本把每个头文件中的签名与本文件正文逐条比对得出；任何一条签名缺失都会使该项小于“公开函数数”。

### 18.1 按模块汇总

| 模块 | 头文件数 | 公开函数数 | 已收录 | 覆盖率 |
|------|---------|-----------|--------|--------|
| 全局状态与对话控制（第 1 章） | 1 | 30 | 30 | 100% |
| 音频子系统：播放、Opus 编解码与 MP3 流解析（第 2 章） | 4 | 33 | 33 | 100% |
| 板级抽象、LCD 与设备信息（第 3 章） | 3 | 28 | 28 | 100% |
| 任务监控、时延探针与 UDP 录音（调试工具）（第 4 章） | 3 | 16 | 16 | 100% |
| 定时器调度与 cron 闹钟（第 5 章） | 3 | 24 | 24 | 100% |
| 就近唤醒（prox_wakeup）（第 6 章） | 6 | 26 | 26 | 100% |
| UART 协议与 MCU OTA（第 7 章） | 5 | 49 | 49 | 100% |
| 模组自身 OTA（第 8 章） | 1 | 4 | 4 | 100% |
| XIoT 物模型云连接（xiot_cloud）（第 9 章） | 6 | 49 | 49 | 100% |
| JoyInside AI 通道（joyinside）（第 10 章） | 8 | 56 | 56 | 100% |
| 日志（joyinside_log）（第 11 章） | 1 | 5 | 5 | 100% |
| 通用工具库（joyinside_util）（第 12 章） | 5 | 36 | 36 | 100% |
| WiFi 管理（wifi_manager）（第 13 章） | 1 | 18 | 18 | 100% |
| BLE 配网与服务（nimble_app）（第 14 章） | 8 | 45 | 45 | 100% |
| XCP 云客户端（xcp_client）（第 15 章） | 5 | 55 | 55 | 100% |
| XMODEM 传输（xmodem）（第 16 章） | 2 | 12 | 12 | 100% |
| 电池监测（battery）（第 17 章） | 1 | 6 | 6 | 100% |
| **合计** | **63** | **492** | **492** | **100%** |

### 18.2 按头文件明细

| 章节 | 头文件 | 声明数 | 唯一函数数 | 已收录 | 覆盖率 |
|------|--------|--------|-----------|--------|--------|
| 1 | `main/joyinside_global.h` | 32 | 30 | 30 | 100% |
| 2 | `main/audio/audio.h` | 12 | 12 | 12 | 100% |
| 2 | `main/audio/udp_sender.h` | 4 | 4 | 4 | 100% |
| 2 | `main/opus_encodec_decodec.h` | 13 | 13 | 13 | 100% |
| 2 | `main/mp3_stream.h` | 4 | 4 | 4 | 100% |
| 3 | `main/hardware/board.h` | 19 | 19 | 19 | 100% |
| 3 | `main/hardware/lcd_nv3002b.h` | 6 | 6 | 6 | 100% |
| 3 | `main/dev_info/dev_info.h` | 3 | 3 | 3 | 100% |
| 4 | `main/task_monitor.h` | 3 | 3 | 3 | 100% |
| 4 | `main/lat_probe.h` | 8 | 8 | 8 | 100% |
| 4 | `main/recorder/udp_recorder.h` | 5 | 5 | 5 | 100% |
| 5 | `main/scheduler/device_timer.h` | 6 | 6 | 6 | 100% |
| 5 | `main/scheduler/timer_scheduler.h` | 7 | 7 | 7 | 100% |
| 5 | `main/cron_alarm.h` | 11 | 11 | 11 | 100% |
| 6 | `main/prox_wakeup/udp/prox_wakeup_udp.h` | 4 | 4 | 4 | 100% |
| 6 | `main/prox_wakeup/udp/prox_wakeup_udp_dev.h` | 6 | 6 | 6 | 100% |
| 6 | `main/prox_wakeup/ble/prox_wakeup_ble.h` | 5 | 5 | 5 | 100% |
| 6 | `main/prox_wakeup/ble/prox_wakeup_ble_dev.h` | 4 | 4 | 4 | 100% |
| 6 | `main/prox_wakeup/mic/prox_wakeup_mic.h` | 5 | 5 | 5 | 100% |
| 6 | `main/prox_wakeup/rms_config/rms_config.h` | 2 | 2 | 2 | 100% |
| 7 | `main/uart_protocol/protocol.h` | 10 | 10 | 10 | 100% |
| 7 | `main/uart_protocol/spec_protocol.h` | 15 | 15 | 15 | 100% |
| 7 | `main/uart_protocol/uart_handler.h` | 11 | 11 | 11 | 100% |
| 7 | `main/uart_protocol/Factory/uart_factory.h` | 5 | 5 | 5 | 100% |
| 7 | `main/uart_protocol/xmodem_ota.h` | 8 | 8 | 8 | 100% |
| 8 | `main/ota/ota.h` | 4 | 4 | 4 | 100% |
| 9 | `main/xiot_cloud/cloud.h` | 14 | 14 | 14 | 100% |
| 9 | `main/xiot_cloud/module_spec.h` | 24 | 24 | 24 | 100% |
| 9 | `main/xiot_cloud/ota_message.h` | 2 | 2 | 2 | 100% |
| 9 | `main/xiot_cloud/resource_download.h` | 4 | 4 | 4 | 100% |
| 9 | `main/xiot_cloud/timestamp_calc.h` | 4 | 4 | 4 | 100% |
| 9 | `main/xiot_cloud/color_request.h` | 1 | 1 | 1 | 100% |
| 10 | `main/joyinside/joyinside.h` | 15 | 15 | 15 | 100% |
| 10 | `main/joyinside/joyinside_book.h` | 17 | 17 | 17 | 100% |
| 10 | `main/joyinside/audio_message.h` | 13 | 13 | 13 | 100% |
| 10 | `main/joyinside/base64.h` | 4 | 4 | 4 | 100% |
| 10 | `main/joyinside/hmac_signature.h` | 1 | 1 | 1 | 100% |
| 10 | `main/joyinside/joyinside_hmac.h` | 4 | 4 | 4 | 100% |
| 10 | `main/joyinside/jwt.h` | 1 | 1 | 1 | 100% |
| 10 | `main/joyinside/ws_params.h` | 1 | 1 | 1 | 100% |
| 11 | `components/joyinside_log/joyinside_log.h` | 5 | 5 | 5 | 100% |
| 12 | `components/joyinside_util/joyinside_event.h` | 5 | 5 | 5 | 100% |
| 12 | `components/joyinside_util/joyinside_kv.h` | 8 | 8 | 8 | 100% |
| 12 | `components/joyinside_util/joyinside_mutex.h` | 5 | 5 | 5 | 100% |
| 12 | `components/joyinside_util/joyinside_time.h` | 10 | 10 | 10 | 100% |
| 12 | `components/joyinside_util/joyinside_timer.h` | 8 | 8 | 8 | 100% |
| 13 | `components/wifi_manager/wifi_manager.h` | 18 | 18 | 18 | 100% |
| 14 | `components/nimble_app/nimble_app.h` | 5 | 5 | 5 | 100% |
| 14 | `components/nimble_app/ble_gatt_tls.h` | 5 | 5 | 5 | 100% |
| 14 | `components/nimble_app/ble_message.h` | 9 | 9 | 9 | 100% |
| 14 | `components/nimble_app/common.h` | 1 | 1 | 1 | 100% |
| 14 | `components/nimble_app/gatt_tls/jd_gatt_tls.h` | 17 | 17 | 17 | 100% |
| 14 | `components/nimble_app/gatt_tls/lower_tls.h` | 4 | 4 | 4 | 100% |
| 14 | `components/nimble_app/gatt_tls/upper_tls.h` | 3 | 3 | 3 | 100% |
| 14 | `components/nimble_app/gatt_tls/hkdf_sha256.h` | 1 | 1 | 1 | 100% |
| 15 | `components/xcp_client/src/xcp_client.h` | 11 | 11 | 11 | 100% |
| 15 | `components/xcp_client/src/xcp_transport.h` | 6 | 6 | 6 | 100% |
| 15 | `components/xcp_client/src/netconfig.h` | 2 | 2 | 2 | 100% |
| 15 | `components/xcp_client/src/xcp_verify_default.h` | 17 | 17 | 17 | 100% |
| 15 | `components/xcp_client/src/xiot_protocol.h` | 19 | 19 | 19 | 100% |
| 16 | `components/xmodem/xmodem.h` | 3 | 3 | 3 | 100% |
| 16 | `components/xmodem/xmodem_transmitter.h` | 9 | 9 | 9 | 100% |
| 17 | `components/battery/battery.h` | 6 | 6 | 6 | 100% |

| 汇总 | 头文件 | 声明数 | 唯一函数数 | 已收录 | 覆盖率 |
|------|--------|--------|-----------|--------|--------|
| main/ + components/ | 63 | 494 | 492 | 492 | 100% |

### 18.3 统计说明

- 排除清单与口径见“概述 → 覆盖范围”。
- `components/xcp_client/thirdparty/` 共 17 个头文件、148 条声明，全部为第三方实现，未纳入本表。
- `main/joyinside_global.h` 中 `audio_tts_enable_set()` / `audio_tts_enable_get()` 各重复声明一次，`main/joyinside/joyinside_book.h` 重复声明了 `joyinside_cloud_is_connected()` 与 `joyinside_cloud_connect()`。

---

## 相关文档

- [Main 应用层 API](main.md) —— `main/` 各模块的详细说明与示例
- [Components 组件 API](components.md) —— `components/` 各模块的详细说明与示例
- [Joyinside 云连接](Joyinside.md) —— WebSocket 通道与 AI 对话协议
- [UART 协议](uart-protocol.md) —— 模组与 MCU 的帧格式与命令字
- [MCU OTA](MCU_OTA.md) —— XMODEM 下发 MCU 固件
- [OTA](OTA.md) —— 模组自身 A/B 分区升级
- [日志组件](log.md) / [工具库](util.md)
- [快速开始](quick-start.md) · [构建与发布](build-and-release.md)

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
