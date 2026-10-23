# JoyInside API 参考文档

## 概述

本文档是 JoyInside ESP32-S3 固件项目的完整 API 参考，按模块分类描述所有公开接口。每个接口包含函数签名、参数说明、返回值、使用示例和注意事项。

---

## 1. 系统初始化与全局状态

### 1.1 前置条件

- 包含头文件：`#include "joyinside_global.h"`
- 全局状态指针 `joyinside_global_t *_global` 需在 `joyinside_global.c` 中初始化
- 依赖 `joyinside_timer.h` 定时器模块

### 1.2 系统状态枚举

```c
typedef enum {
    JOYINSIDE_SYSTEM_STATUS_WAIT_UART_INFO,              // 等待 UART 下发设备信息
    JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG,                 // 未配置
    JOYINSIDE_SYSTEM_STATUES_CONFIGED_NOT_WIFI,          // 已配置但未连 Wi-Fi
    JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_AND_INIT,  // 已连 Wi-Fi 且已初始化
    JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_NOT_CLOUD, // 已连 Wi-Fi 但未连云
    JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED,   // 已连 Wi-Fi 且已连云
    JOYINSIDE_SYSYTEM_STATUES_UNKONW = 0xFF,            // 未知状态
} system_status_t;
```

### 1.3 全局状态结构体

```c
typedef struct {
    char *did;                    // 设备唯一标识
    system_status_t state;        // 系统状态
    char *token;                 // 认证令牌
    int fisrt;                  // 首次启动标记
    bool full_duplex;           // 全双工模式开关
    int persistent_dialogue;    // 连续对话超时时间（秒）
    bool voice_wakeup;         // 语音唤醒开关
    bool nearby_wakeup;        // 近场唤醒开关
    bool speaker_enable;        // 扬声器使能
    bool mic_enable;            // 麦克风使能
    int chat_timeout_sec;      // 对话超时时间（秒）
    bool audio_enable;          // 音频使能
    bool audio_tts_enable;     // TTS 使能
    bool chat;                  // 对话状态
    bool mic_capture;           // 麦克风采集状态
    joyinside_timer_t *chat_timer;  // 对话定时器
    int notify_voice_num;      // 通知语音数量
} joyinside_global_t;
```

### 1.4 全双工与连续对话

#### `chat_full_duplex_set()`

设置全双工模式。

```c
bool chat_full_duplex_set(bool enable);
```

| 参数 | 类型 | 说明 |
|------|------|------|
| `enable` | `bool` | `true` 开启全双工，`false` 关闭 |

| 返回值 | 说明 |
|--------|------|
| `bool` | 返回设置结果 |

#### `chat_full_duplex_get()`

获取当前全双工模式状态。

```c
bool chat_full_duplex_get();
```

| 返回值 | 说明 |
|--------|------|
| `bool` | 当前全双工状态 |

#### `chat_persistent_dialogue_set()`

设置连续对话超时时间。

```c
bool chat_persistent_dialogue_set(int sec);
```

| 参数 | 类型 | 说明 |
|------|------|------|
| `sec` | `int` | 超时秒数 |

| 返回值 | 说明 |
|--------|------|
| `bool` | 设置结果 |

#### `chat_persistent_dialogue_get()`

获取连续对话超时时间。

```c
int chat_persistent_dialogue_get();
```

| 返回值 | 说明 |
|--------|------|
| `int` | 当前超时秒数 |

### 1.5 对话状态控制

#### `chat_status_get()` / `chat_status_set()`

获取或设置对话状态。

```c
bool chat_status_get();
void chat_status_set(bool chat);
```

#### `chat_capture_set()` / `chat_capture_get()`

设置或获取麦克风采集状态。

```c
bool chat_capture_set(bool);
bool chat_capture_get();
```

### 1.6 设备标识与认证

#### `did_get()` / `did_set()`

获取或设置设备唯一标识（DID）。

```c
char *did_get();
int did_set(char *did);
```

#### `cert_token_get()` / `cert_token_set()` / `cert_token_release()`

管理认证令牌。

```c
char *cert_token_get();
int cert_token_set(char *token);
void cert_token_release();
```

### 1.7 系统状态管理

#### `system_status_get()` / `system_status_set()`

获取或设置系统运行状态。

```c
int system_status_get();
void system_status_set(int status);
```

### 1.8 音频使能控制

#### `audio_enable_get()` / `audio_enable_set()`

获取或设置音频使能状态。

```c
bool audio_enable_get();
void audio_enable_set(bool);
```

#### `mic_enable_get()` / `mic_enable_set()`

获取或设置麦克风使能状态。

```c
bool mic_enable_get();
void mic_enable_set(bool enable);
```

#### `speaker_enable_get()` / `speaker_enable_set()`

获取或设置扬声器使能状态。

```c
bool speaker_enable_get();
void speaker_enable_set(bool enable);
```

#### `audio_tts_enable_get()` / `audio_tts_enable_set()`

获取或设置 TTS（文本转语音）使能状态。

```c
bool audio_tts_enable_get();
void audio_tts_enable_set(bool enable);
```

### 1.9 语音唤醒控制

#### `voice_wakeup_get()` / `voice_wakeup_set()`

获取或设置语音唤醒开关。

```c
bool voice_wakeup_get();
bool voice_wakeup_set(bool enable);
```

#### `voice_wakeup_nearby_get()` / `voice_wakeup_nearby_set()`

获取或设置近场唤醒开关。

```c
bool voice_wakeup_nearby_get();
bool voice_wakeup_nearby_set(bool enable);
```

### 1.10 音量与定时器

#### `joyinside_set_vol()`

设置系统音量。

```c
void joyinside_set_vol(int vol);
```

| 参数 | 类型 | 说明 |
|------|------|------|
| `vol` | `int` | 音量值 |

#### `reset_chat_wakeup_timer()`

重置对话唤醒定时器。

```c
void reset_chat_wakeup_timer();
```

#### `reset_chat_timer_by_persistent()`

按连续对话配置重置对话定时器。

```c
void reset_chat_timer_by_persistent();
```

---

## 2. 系统事件管理

### 2.1 前置条件

- 包含头文件：`#include "joyinside_event.h"`
- 依赖 `joyinside_err.h` 错误码定义

### 2.2 事件回调类型

```c
typedef void (*joyinside_event_cb_t)(int eventid, void *data);
```

### 2.3 事件 ID 枚举

定义在 `state.h` 中，主要事件包括：

| 事件 ID | 说明 |
|---------|------|
| `JOYINSIDE_EVENT_INFO_CHECK` | 设备信息校验 |
| `JOYINSIDE_EVENT_START_WIFI_CONNECT` | 开始 Wi-Fi 连接 |
| `JOYINSIDE_EVENT_WIFI_CONNECTING` | Wi-Fi 连接中 |
| `JOYINSIDE_EVENT_WIFI_CONNECTED` | Wi-Fi 已连接 |
| `JOYINSIDE_EVENT_WIFI_NET_READY` | Wi-Fi 网络就绪 |
| `JOYINSIDE_EVENT_WIFI_DISCONNECT` | Wi-Fi 断开 |
| `JOYINSIDE_EVENT_WIFI_CONNECT_FAILED` | Wi-Fi 连接失败 |
| `JOYINSIDE_EVENT_START_BLE` | 启动 BLE |
| `JOYINSIDE_EVENT_STOP_BLE` | 停止 BLE |
| `JOYINSIDE_EVENT_NTP_SYNC_SUCCESS` | NTP 同步成功 |
| `JOYINSIDE_EVENT_CONNECT_CLOUD` | 连接云端 |
| `JOYINSIDE_EVENT_XIOT_CLOUD_CONNECTED` | XIoT 云已连接 |
| `JOYINSIDE_EVENT_XIOT_CLOUD_DISCONNECT` | XIoT 云断开 |
| `JOYINSIDE_EVENT_AI_CLOUD_CONNECTED` | AI 云已连接 |
| `JOYINSIDE_EVENT_AI_CLOUD_DISCONNECT` | AI 云断开 |
| `JOYINSIDE_EVENT_AI_CLOUD_CONNECT_ERR` | AI 云连接错误 |
| `JOYINSIDE_EVENT_AI_CLOUD_CHAT_INTERRUPT` | AI 对话中断 |
| `JOYINSIDE_EVENT_AI_CLOUD_CHAT_ASR` | AI 对话 ASR |
| `JOYINSIDE_EVENT_AI_CLOUD_CHAT_EXIT` | AI 对话退出 |
| `JOYINSIDE_EVENT_AI_CLOUD_BOOK_PLAY` | AI 有声书播放 |
| `JOYINSIDE_EVENT_AI_CLOUD_BOOK_STOP` | AI 有声书停止 |
| `JOYINSIDE_EVENT_CHAT_EXIT` | 对话退出 |
| `JOYINSIDE_EVENT_CHAT_TIMEOUT` | 对话超时 |
| `JOYINSIDE_EVENT_MODULE_PROPITES_NOIFY` | 模块属性通知 |
| `JOYINSIDE_EVENT_REBOOT` | 设备重启 |
| `JOYINSIDE_EVENT_RESET` | 设备重置 |

### 2.4 核心 API

#### `joyinside_event_register()`

注册事件回调。

```c
joyinside_err_t joyinside_event_register(int eventid, joyinside_event_cb_t cb, void *data);
```

| 参数 | 类型 | 说明 |
|------|------|------|
| `eventid` | `int` | 事件 ID |
| `cb` | `joyinside_event_cb_t` | 回调函数指针 |
| `data` | `void *` | 用户自定义数据 |

| 返回值 | 说明 |
|--------|------|
| `joyinside_err_t` | `JOYINSIDE_OK` 成功，其他值失败 |

**使用示例：**

```c
static void on_wifi_connected(int eventid, void *data) {
    // 处理 Wi-Fi 连接成功事件
}

joyinside_event_register(JOYINSIDE_EVENT_WIFI_CONNECTED, on_wifi_connected, NULL);
```

#### `joyinside_set_event()`

触发事件。

```c
joyinside_err_t joyinside_set_event(int eventid);
```

| 参数 | 类型 | 说明 |
|------|------|------|
| `eventid` | `int` | 事件 ID |

#### `joyinside_event_init()`

初始化事件系统。

```c
joyinside_err_t joyinside_event_init(int new_task);
```

| 参数 | 类型 | 说明 |
|------|------|------|
| `new_task` | `int` | 是否创建新任务处理事件 |

#### `joyinside_event_run()`

运行事件循环。

```c
void joyinside_event_run();
```

#### `joyinside_event_finish()`

结束事件系统。

```c
void joyinside_event_finish();
```

---

## 3. 版本信息

### 3.1 前置条件

- 包含头文件：`#include "version.h"`

### 3.2 版本宏定义

```c
#define FIRM_VERSION "1.7.0"   // 固件版本号
#define HW_OEM "JD"             // 硬件 OEM 标识
#define HW_VERSION "V1"          // 硬件版本号
```

> **备注**：可通过 `#undef FIRM_VERSION` 取消定义后重新指定版本号。编译时可通过 `TEST_JOYINSIDE_CLOUD` 宏切换测试/正式环境。

---

## 4. 日志系统

### 4.1 前置条件

- 包含头文件：`#include "joyinside_log.h"`
- 位于 `components/joyinside_log/` 目录

### 4.2 日志级别

| 级别 | 说明 |
|------|------|
| `JOYINSIDE_LOG_VERBOSE` | 详细调试信息 |
| `JOYINSIDE_LOG_DEBUG` | 调试信息 |
| `JOYINSIDE_LOG_INFO` | 一般信息 |
| `JOYINSIDE_LOG_WARNING` | 警告 |
| `JOYINSIDE_LOG_ERROR` | 错误 |

### 4.3 日志宏

```c
JOYINSIDE_LOGE(tag, format, ...)   // 错误日志
JOYINSIDE_LOGW(tag, format, ...)   // 警告日志
JOYINSIDE_LOGI(tag, format, ...)   // 信息日志
JOYINSIDE_LOGD(tag, format, ...)   // 调试日志
JOYINSIDE_LOGV(tag, format, ...)   // 详细日志
```

**使用示例：**

```c
JOYINSIDE_LOGI("MAIN", "System started, version: %s", FIRM_VERSION);
JOYINSIDE_LOGE("WIFI", "Connect failed, reason: %d", reason);
```

---

## 5. 错误码定义

### 5.1 前置条件

- 包含头文件：`#include "joyinside_err.h"`
- 位于 `components/joyinside_util/` 目录

### 5.2 错误码枚举

```c
typedef enum {
    JOYINSIDE_OK = 0,           // 成功
    JOYINSIDE_ERR_FAIL = -1,   // 通用失败
    JOYINSIDE_ERR_NO_MEM = -2, // 内存不足
    JOYINSIDE_ERR_TIMEOUT = -3,// 超时
    JOYINSIDE_ERR_INVALID_ARG = -4, // 无效参数
    // ... 更多错误码
} joyinside_err_t;
```

---

## 6. 互斥锁

### 6.1 前置条件

- 包含头文件：`#include "joyinside_mutex.h"`
- 位于 `components/joyinside_util/` 目录

### 6.2 API

```c
joyinside_err_t joyinside_mutex_create(void **mutex);   // 创建互斥锁
joyinside_err_t joyinside_mutex_lock(void *mutex);       // 加锁
joyinside_err_t joyinside_mutex_unlock(void *mutex);     // 解锁
joyinside_err_t joyinside_mutex_destroy(void *mutex);    // 销毁互斥锁
```

---

## 7. 音频子系统 (Audio Subsystem)

### 7.1 音频播放器 (Audio Player)

音频播放器用于播放本地或网络音频文件，支持 MP3、AAC、WAV 等格式。

#### 7.1.1 播放器初始化与配置

```c
// 创建播放器实例
typedef struct {
    int sample_rate;            // 采样率 (8000/16000/44100/48000)
    int channel;                // 声道数 (1=单声道, 2=立体声)
    int bit_width;             // 位宽 (16/24/32)
    joyinside_codec_type_t codec_type;  // 编解码类型
    int volume;                // 初始音量 (0-100)
    int output_device;         // 输出设备 (0=SPEAKER, 1=HEADPHONE)
    audio_player_callback_t callback;  // 事件回调函数指针
    void *user_data;          // 用户自定义上下文
} joyinside_player_cfg_t;

joyinside_player_handle_t joyinside_player_create(
    const joyinside_player_cfg_t *config);  // 创建播放器实例

joyinside_err_t joyinside_player_delete(
    joyinside_player_handle_t player);       // 删除播放器实例

joyinside_err_t joyinside_player_set_callback(
    joyinside_player_handle_t player,
    audio_player_callback_t callback,
    void *user_data);                       // 设置/更新回调函数
```

#### 7.1.2 播放控制

```c
// 播放状态枚举
typedef enum {
    JOYINSIDE_PLAYER_STATE_IDLE = 0,      // 空闲
    JOYINSIDE_PLAYER_STATE_INIT,          // 初始化中
    JOYINSIDE_PLAYER_STATE_PLAYING,       // 播放中
    JOYINSIDE_PLAYER_STATE_PAUSED,        // 已暂停
    JOYINSIDE_PLAYER_STATE_STOPPED,       // 已停止
    JOYINSIDE_PLAYER_STATE_ERROR,         // 错误状态
    JOYINSIDE_PLAYER_STATE_FINISHED,      // 播放完成
} joyinside_player_state_t;

// 播放控制 API
joyinside_err_t joyinside_player_play_url(
    joyinside_player_handle_t player,
    const char *url);                      // 播放网络音频 (HTTP/HTTPS)

joyinside_err_t joyinside_player_play_file(
    joyinside_player_handle_t player,
    const char *file_path);               // 播放本地文件

joyinside_err_t joyinside_player_play_memory(
    joyinside_player_handle_t player,
    const uint8_t *data,
    size_t len);                         // 播放内存中的音频数据

joyinside_err_t joyinside_player_pause(
    joyinside_player_handle_t player);    // 暂停播放

joyinside_err_t joyinside_player_resume(
    joyinside_player_handle_t player);   // 恢复播放

joyinside_err_t joyinside_player_stop(
    joyinside_player_handle_t player);   // 停止播放

joyinside_err_t joyinside_player_set_volume(
    joyinside_player_handle_t player,
    int volume);                        // 设置音量 (0-100)

joyinside_err_t joyinside_player_get_volume(
    joyinside_player_handle_t player,
    int *volume);                      // 获取当前音量

joyinside_player_state_t joyinside_player_get_state(
    joyinside_player_handle_t player);  // 获取播放器状态
```

#### 7.1.3 播放器回调事件

```c
// 播放器事件类型
typedef enum {
    AUDIO_PLAYER_EVENT_IDLE = 0,            // 空闲
    AUDIO_PLAYER_EVENT_PLAYING,         // 开始播放
    AUDIO_PLAYER_EVENT_PAUSED,         // 已暂停
    AUDIO_PLAYER_EVENT_RESUMED,        // 已恢复
    AUDIO_PLAYER_EVENT_STOPPED,        // 已停止
    AUDIO_PLAYER_EVENT_FINISHED,       // 播放完成
    AUDIO_PLAYER_EVENT_ERROR,          // 播放错误
    AUDIO_PLAYER_EVENT_PROGRESS,       // 播放进度更新
    AUDIO_PLAYER_EVENT_VOLUME_CHANGED, // 音量变化
} audio_player_event_t;

// 回调函数原型
typedef int (*audio_player_callback_t)(
    joyinside_player_handle_t player,
    audio_player_event_t event,
    void *user_data);                   // 返回 0 继续, 非 0 停止
```

### 7.2 音频录制 (Audio Recorder)

音频录制模块用于从麦克风采集音频数据，支持实时编码和本地/网络存储。

#### 7.2.1 录制器初始化

```c
// 录制配置
typedef struct {
    int sample_rate;            // 采样率 (8000/16000/44100/48000)
    int channel;               // 声道数 (1=单声道, 2=立体声)
    int bit_width;            // 位宽 (16/24/32)
    joyinside_codec_type_t codec_type;  // 编码类型 (OPUS/PCM/AAC)
    int bitrate;             // 编码比特率 (bps)
    int frame_duration_ms;   // 帧时长 (ms), 典型值 20/40/60
    int input_device;        // 输入设备 (0=MIC, 1=LINE_IN)
    recorder_callback_t callback;  // 事件回调函数指针
    void *user_data;        // 用户自定义上下文
} joyinside_recorder_cfg_t;

joyinside_recorder_handle_t joyinside_recorder_create(
    const joyinside_recorder_cfg_t *config);  // 创建录制器实例

joyinside_err_t joyinside_recorder_delete(
    joyinside_recorder_handle_t recorder);   // 删除录制器实例

joyinside_err_t joyinside_recorder_set_callback(
    joyinside_recorder_handle_t recorder,
    recorder_callback_t callback,
    void *user_data);                       // 设置/更新回调函数
```

#### 7.2.2 录制控制

```c
// 录制状态枚举
typedef enum {
    JOYINSIDE_RECORDER_STATE_IDLE = 0,     // 空闲
    JOYINSIDE_RECORDER_STATE_INIT,         // 初始化中
    JOYINSIDE_RECORDER_STATE_RECORDING,    // 录制中
    JOYINSIDE_RECORDER_STATE_PAUSED,      // 已暂停
    JOYINSIDE_RECORDER_STATE_STOPPED,     // 已停止
    JOYINSIDE_RECORDER_STATE_ERROR,        // 错误状态
} joyinside_recorder_state_t;

joyinside_err_t joyinside_recorder_start(
    joyinside_recorder_handle_t recorder);  // 开始录制

joyinside_err_t joyinside_recorder_pause(
    joyinside_recorder_handle_t recorder);  // 暂停录制

joyinside_err_t joyinside_recorder_resume(
    joyinside_recorder_handle_t recorder); // 恢复录制

joyinside_err_t joyinside_recorder_stop(
    joyinside_recorder_handle_t recorder); // 停止录制

joyinside_err_t joyinside_recorder_set_gain(
    joyinside_recorder_handle_t recorder,
    float gain_db);                        // 设置麦克风增益 (dB)

joyinside_recorder_state_t joyinside_recorder_get_state(
    joyinside_recorder_handle_t recorder); // 获取录制器状态
```

#### 7.2.3 录制数据回调

```c
// 录制器事件类型
typedef enum {
    RECORDER_EVENT_IDLE = 0,              // 空闲
    RECORDER_EVENT_STARTED,              // 录制开始
    RECORDER_EVENT_PAUSED,              // 已暂停
    RECORDER_EVENT_RESUMED,             // 已恢复
    RECORDER_EVENT_STOPPED,            // 已停止
    RECORDER_EVENT_DATA_AVAILABLE,     // 编码数据就绪
    RECORDER_EVENT_ERROR,              // 录制错误
    RECORDER_EVENT_OVERFLOW,         // 缓冲区溢出
} recorder_event_t;

// 数据就绪时的事件数据
typedef struct {
    uint8_t *data;             // 编码后的音频数据
    size_t len;               // 数据长度 (字节)
    uint32_t timestamp_ms;    // 时间戳 (ms)
    int frame_index;         // 帧序号
} recorder_data_t;

// 回调函数原型
typedef int (*recorder_callback_t)(
    joyinside_recorder_handle_t recorder,
    recorder_event_t event,
    void *data,                       // 事件数据 (recorder_data_t*)
    void *user_data);                 // 返回 0 继续, 非 0 停止
```

#### 7.2.4 录制数据上传

```c
joyinside_err_t joyinside_recorder_upload_start(
    joyinside_recorder_handle_t recorder,
    const char *url,
    const char *token,
    int timeout_ms);                    // 开始上传到云端

joyinside_err_t joyinside_recorder_upload_stop(
    joyinside_recorder_handle_t recorder); // 停止上传

joyinside_err_t joyinside_recorder_save_to_file(
    joyinside_recorder_handle_t recorder,
    const char *file_path);           // 保存到本地文件
```

### 7.3 音频编解码 (Audio Codec)

音频编解码模块提供独立的编码/解码能力，支持 OPUS、PCM 等格式。

#### 7.3.1 编码器

```c
// 编码器配置
typedef struct {
    joyinside_codec_type_t type;     // 编码类型
    int sample_rate;                // 采样率
    int channel;                   // 声道数
    int bitrate;                  // 目标比特率 (bps)
    int complexity;               // 算法复杂度 (0-10, OPUS专用)
    int frame_duration_ms;       // 帧时长 (ms)
    encodec_callback_t callback;  // 回调函数指针
    void *user_data;            // 用户自定义上下文
} joyinside_encoder_cfg_t;

joyinside_encoder_handle_t joyinside_encoder_create(
    const joyinside_encoder_cfg_t *config);  // 创建编码器实例

joyinside_err_t joyinside_encoder_delete(
    joyinside_encoder_handle_t encoder);      // 删除编码器实例

joyinside_err_t joyinside_encoder_process(
    joyinside_encoder_handle_t encoder,
    const int16_t *pcm_data,
    size_t pcm_len,
    uint8_t *encoded_data,
    size_t *encoded_len);                   // 编码一帧 PCM 数据

// 回调函数原型
typedef int (*encodec_callback_t)(
    joyinside_encoder_handle_t encoder,
    uint8_t *data,
    size_t len,
    void *user_data);                       // 编码完成回调
```

#### 7.3.2 解码器

```c
// 解码器配置
typedef struct {
    joyinside_codec_type_t type;     // 解码类型
    int sample_rate;                // 采样率
    int channel;                   // 声道数
    decodec_callback_t callback;   // 回调函数指针
    void *user_data;            // 用户自定义上下文
} joyinside_decoder_cfg_t;

joyinside_decoder_handle_t joyinside_decoder_create(
    const joyinside_decoder_cfg_t *config);  // 创建解码器实例

joyinside_err_t joyinside_decoder_delete(
    joyinside_decoder_handle_t decoder);      // 删除解码器实例

joyinside_err_t joyinside_decoder_process(
    joyinside_decoder_handle_t decoder,
    const uint8_t *encoded_data,
    size_t encoded_len,
    int16_t *pcm_data,
    size_t *pcm_len);                       // 解码一帧编码数据

// 回调函数原型
typedef int (*decodec_callback_t)(
    joyinside_decoder_handle_t decoder,
    int16_t *data,
    size_t len,
    void *user_data);                      // 解码完成回调
```

#### 7.3.3 编解码类型定义

```c
typedef enum {
    JOYINSIDE_CODEC_TYPE_PCM = 0,      // 原始 PCM
    JOYINSIDE_CODEC_TYPE_OPUS,         // OPUS 编码
    JOYINSIDE_CODEC_TYPE_AAC,          // AAC 编码
    JOYINSIDE_CODEC_TYPE_MP3,          // MP3 编码
    JOYINSIDE_CODEC_TYPE_WAV,          // WAV 封装
} joyinside_codec_type_t;
```

---

## 8. 外设与硬件抽象 (Peripherals & HAL)

### 8.1 GPIO 控制

```c
// GPIO 配置
typedef struct {
    int pin;                    // GPIO 引脚号
    joyinside_gpio_mode_t mode; // 输入/输出模式
    joyinside_gpio_pull_t pull; // 上拉/下拉配置
    joyinside_gpio_intr_t intr; // 中断类型
} joyinside_gpio_cfg_t;

// GPIO 模式枚举
typedef enum {
    JOYINSIDE_GPIO_MODE_DISABLE = 0,   // 禁用
    JOYINSIDE_GPIO_MODE_INPUT,        // 输入
    JOYINSIDE_GPIO_MODE_OUTPUT,       // 输出
    JOYINSIDE_GPIO_MODE_OUTPUT_OD,    // 开漏输出
    JOYINSIDE_GPIO_MODE_INPUT_OUTPUT,  // 双向
    JOYINSIDE_GPIO_MODE_INPUT_OUTPUT_OD, // 双向开漏
} joyinside_gpio_mode_t;

// GPIO 上下拉枚举
typedef enum {
    JOYINSIDE_GPIO_PULL_DISABLE = 0,  // 禁用
    JOYINSIDE_GPIO_PULL_UP,          // 上拉
    JOYINSIDE_GPIO_PULL_DOWN,         // 下拉
} joyinside_gpio_pull_t;

// GPIO 中断类型枚举
typedef enum {
    JOYINSIDE_GPIO_INTR_DISABLE = 0,   // 禁用中断
    JOYINSIDE_GPIO_INTR_POSEDGE,     // 上升沿触发
    JOYINSIDE_GPIO_INTR_NEGEDGE,     // 下降沿触发
    JOYINSIDE_GPIO_INTR_ANYEDGE,     // 任意边沿触发
    JOYINSIDE_GPIO_INTR_LOW_LEVEL,   // 低电平触发
    JOYINSIDE_GPIO_INTR_HIGH_LEVEL,  // 高电平触发
} joyinside_gpio_intr_t;

// GPIO 操作 API
joyinside_err_t joyinside_gpio_config(
    const joyinside_gpio_cfg_t *cfg);  // 配置 GPIO

joyinside_err_t joyinside_gpio_set_level(
    int pin, int level);               // 设置输出电平 (0/1)

int joyinside_gpio_get_level(int pin); // 获取输入电平

joyinside_err_t joyinside_gpio_set_direction(
    int pin, joyinside_gpio_mode_t mode); // 设置方向

joyinside_err_t joyinside_gpio_set_pull_mode(
    int pin, joyinside_gpio_pull_t pull);  // 设置上下拉

joyinside_err_t joyinside_gpio_set_intr_type(
    int pin, joyinside_gpio_intr_t intr); // 设置中断类型

joyinside_err_t joyinside_gpio_intr_enable(int pin);  // 使能中断

joyinside_err_t joyinside_gpio_intr_disable(int pin); // 禁用中断

// GPIO 中断回调注册
typedef void (*joyinside_gpio_isr_t)(void *arg);

joyinside_err_t joyinside_gpio_install_isr_service(
    int intr_alloc_flags);              // 安装 GPIO ISR 服务

joyinside_err_t joyinside_gpio_isr_handler_add(
    int pin,
    joyinside_gpio_isr_t isr_handler,
    void *args);                        // 注册引脚中断处理函数

joyinside_err_t joyinside_gpio_isr_handler_remove(
    int pin);                           // 移除引脚中断处理函数
```

### 8.2 ADC (模数转换)

```c
// ADC 配置
typedef struct {
    int adc_unit;              // ADC 单元 (1/2)
    int adc_channel;          // ADC 通道
    int atten;                // 衰减系数 (0/2.5/6/11 dB)
    int bit_width;            // 采样位宽
} joyinside_adc_cfg_t;

joyinside_err_t joyinside_adc_init(
    const joyinside_adc_cfg_t *cfg);  // 初始化 ADC

joyinside_err_t joyinside_adc_deinit(
    int adc_unit);                     // 反初始化 ADC

int joyinside_adc_read_raw(
    int adc_channel);                 // 读取原始 ADC 值

float joyinside_adc_read_voltage(
    int adc_channel);                 // 读取电压值 (mV)
```

### 8.3 PWM (脉宽调制)

```c
// PWM 配置
typedef struct {
    int timer_num;           // 定时器编号
    int channel;            // PWM 通道
    int freq_hz;           // PWM 频率 (Hz)
    int duty_resolution;   // 占空比分辨率 (bit)
    int pin;              // 输出引脚
} joyinside_pwm_cfg_t;

joyinside_err_t joyinside_pwm_init(
    const joyinside_pwm_cfg_t *cfg);  // 初始化 PWM 通道

joyinside_err_t joyinside_pwm_deinit(
    int channel);                        // 反初始化 PWM 通道

joyinside_err_t joyinside_pwm_set_duty(
    int channel, float duty_percent);   // 设置占空比 (0-100%)

joyinside_err_t joyinside_pwm_set_freq(
    int channel, int freq_hz);        // 设置频率

joyinside_err_t joyinside_pwm_start(
    int channel);                      // 启动 PWM 输出

joyinside_err_t joyinside_pwm_stop(
    int channel);                      // 停止 PWM 输出
```

### 8.4 I2C 总线

```c
// I2C 配置
typedef struct {
    int port;               // I2C 端口号 (0/1)
    int sda_pin;          // SDA 引脚
    int scl_pin;          // SCL 引脚
    int clk_speed;        // 时钟频率 (Hz)
    int addr_bits;        // 地址位宽 (7/10)
    int timeout_ms;       // 超时时间 (ms)
} joyinside_i2c_cfg_t;

joyinside_err_t joyinside_i2c_init(
    const joyinside_i2c_cfg_t *cfg);   // 初始化 I2C 总线

joyinside_err_t joyinside_i2c_deinit(
    int port);                          // 反初始化 I2C 总线

joyinside_err_t joyinside_i2c_write(
    int port, uint8_t addr,
    const uint8_t *data, size_t len);  // I2C 写数据

joyinside_err_t joyinside_i2c_read(
    int port, uint8_t addr,
    uint8_t *data, size_t len);        // I2C 读数据

joyinside_err_t joyinside_i2c_write_read(
    int port, uint8_t addr,
    const uint8_t *write_data, size_t write_len,
    uint8_t *read_data, size_t read_len); // I2C 写后读
```

### 8.5 SPI 总线

```c
// SPI 配置
typedef struct {
    int host;              // SPI 主机号
    int mosi_pin;         // MOSI 引脚
    int miso_pin;         // MISO 引脚
    int sclk_pin;         // SCLK 引脚
    int cs_pin;           // CS 引脚
    int clk_speed;        // 时钟频率 (Hz)
    int mode;             // SPI 模式 (0/1/2/3)
    int queue_size;       // 传输队列大小
} joyinside_spi_cfg_t;

joyinside_err_t joyinside_spi_init(
    const joyinside_spi_cfg_t *cfg);   // 初始化 SPI 总线

joyinside_err_t joyinside_spi_deinit(
    int host);                          // 反初始化 SPI 总线

joyinside_err_t joyinside_spi_transmit(
    int host,
    const uint8_t *data, size_t len);      // SPI 发送数据

joyinside_err_t joyinside_spi_transmit_recv(
    int host,
    const uint8_t *tx_data, size_t tx_len,
    uint8_t *rx_data, size_t rx_len);  // SPI 全双工传输
```

### 8.6 UART (串口)

```c
// UART 配置
typedef struct {
    int port;               // UART 端口号
    int tx_pin;           // TX 引脚
    int rx_pin;           // RX 引脚
    int rts_pin;          // RTS 引脚 (-1 禁用)
    int cts_pin;          // CTS 引脚 (-1 禁用)
    int baud_rate;        // 波特率
    int data_bits;       // 数据位 (5/6/7/8)
    int parity;          // 校验位 (0=NONE, 1=EVEN, 2=ODD)
    int stop_bits;      // 停止位 (1/1.5/2)
    int flow_ctrl;      // 流控 (0=无, 1=RTS, 2=CTS, 3=RTS+CTS)
    int rx_buf_size;    // 接收缓冲区大小
    int tx_buf_size;    // 发送缓冲区大小
} joyinside_uart_cfg_t;

joyinside_err_t joyinside_uart_init(
    const joyinside_uart_cfg_t *cfg);  // 初始化 UART

joyinside_err_t joyinside_uart_deinit(
    int port);                          // 反初始化 UART

int joyinside_uart_write_bytes(
    int port, const uint8_t *data,
    size_t len);                       // 发送数据 (返回已发送字节数)

int joyinside_uart_read_bytes(
    int port, uint8_t *data,
    size_t len, int timeout_ms);       // 读取数据 (返回已读取字节数)

joyinside_err_t joyinside_uart_flush(
    int port);                         // 清空缓冲区

joyinside_err_t joyinside_uart_set_baudrate(
    int port, int baud_rate);         // 设置波特率

joyinside_err_t joyinside_uart_set_pin(
    int port, int tx_pin,
    int rx_pin, int rts_pin,
    int cts_pin);                      // 设置引脚
```

### 8.7 LED 控制

```c
// LED 配置
typedef struct {
    int pin;               // LED 引脚
    int active_level;     // 有效电平 (0=低有效, 1=高有效)
    int max_brightness;  // 最大亮度 (0-255)
} joyinside_led_cfg_t;

joyinside_err_t joyinside_led_init(
    const joyinside_led_cfg_t *cfg);  // 初始化 LED

joyinside_err_t joyinside_led_deinit(
    int pin);                          // 反初始化 LED

joyinside_err_t joyinside_led_on(
    int pin);                         // 打开 LED

joyinside_err_t joyinside_led_off(
    int pin);                         // 关闭 LED

joyinside_err_t joyinside_led_toggle(
    int pin);                         // 切换 LED 状态

joyinside_err_t joyinside_led_set_brightness(
    int pin, int brightness);          // 设置亮度 (0-255)

joyinside_err_t joyinside_led_blink(
    int pin, int on_ms, int off_ms);  // 闪烁 (ms 周期)
```

### 8.8 按键输入

```c
// 按键配置
typedef struct {
    int pin;                    // 按键引脚
    int active_level;          // 有效电平 (0=低有效, 1=高有效)
    int debounce_ms;          // 去抖时间 (ms)
    int long_press_ms;       // 长按判定时间 (ms)
    int repeat_interval_ms;   // 重复触发间隔 (ms)
    button_callback_t callback; // 事件回调函数指针
    void *user_data;         // 用户自定义上下文
} joyinside_button_cfg_t;

// 按键事件类型
typedef enum {
    BUTTON_EVENT_PRESS = 0,       // 按下
    BUTTON_EVENT_RELEASE,        // 释放
    BUTTON_EVENT_LONG_PRESS,    // 长按
    BUTTON_EVENT_REPEAT,       // 重复按下
    BUTTON_EVENT_SINGLE_CLICK,  // 单击
    BUTTON_EVENT_DOUBLE_CLICK,  // 双击
    BUTTON_EVENT_MULTI_CLICK,   // 多击
} button_event_t;

// 回调函数原型
typedef void (*button_callback_t)(
    int pin, button_event_t event, void *user_data);

joyinside_err_t joyinside_button_init(
    const joyinside_button_cfg_t *cfg);  // 初始化按键

joyinside_err_t joyinside_button_deinit(
    int pin);                            // 反初始化按键

int joyinside_button_get_level(int pin); // 获取按键电平
```

---

## 9. 系统服务 (System Services)

### 9.1 任务管理 (Task Manager)

```c
// 任务配置
typedef struct {
    const char *name;          // 任务名称
    int stack_size;           // 栈大小 (字节)
    int priority;            // 优先级 (0-24)
    int core_id;            // 核心绑定 (-1=不绑定)
    task_func_t func;       // 任务函数指针
    void *arg;             // 任务参数
} joyinside_task_cfg_t;

// 任务函数原型
typedef void (*task_func_t)(void *arg);

joyinside_task_handle_t joyinside_task_create(
    const joyinside_task_cfg_t *cfg);  // 创建任务

joyinside_err_t joyinside_task_delete(
    joyinside_task_handle_t task);     // 删除任务

joyinside_err_t joyinside_task_suspend(
    joyinside_task_handle_t task);    // 挂起任务

joyinside_err_t joyinside_task_resume(
    joyinside_task_handle_t task);   // 恢复任务

joyinside_err_t joyinside_task_set_priority(
    joyinside_task_handle_t task,
    int priority);                    // 设置任务优先级

void joyinside_task_delay_ms(
    int ms);                         // 任务延时 (ms)

void joyinside_task_yield(void);     // 主动让出 CPU
```

### 9.2 定时器 (Timer)

```c
// 定时器配置
typedef struct {
    const char *name;            // 定时器名称
    int period_ms;             // 周期 (ms)
    bool auto_reload;         // 是否自动重载
    timer_callback_t callback; // 回调函数指针
    void *arg;              // 回调参数
} joyinside_timer_cfg_t;

// 定时器回调函数原型
typedef void (*timer_callback_t)(void *arg);

joyinside_timer_handle_t joyinside_timer_create(
    const joyinside_timer_cfg_t *cfg);  // 创建定时器

joyinside_err_t joyinside_timer_delete(
    joyinside_timer_handle_t timer);   // 删除定时器

joyinside_err_t joyinside_timer_start(
    joyinside_timer_handle_t timer);   // 启动定时器

joyinside_err_t joyinside_timer_stop(
    joyinside_timer_handle_t timer);   // 停止定时器

joyinside_err_t joyinside_timer_reset(
    joyinside_timer_handle_t timer);   // 重置定时器

joyinside_err_t joyinside_timer_change_period(
    joyinside_timer_handle_t timer,
    int period_ms);                     // 修改周期

joyinside_err_t joyinside_timer_start_once(
    joyinside_timer_handle_t timer,
    int delay_ms);                      // 单次触发 (ms 后)
```

### 9.3 事件队列 (Event Queue)

```c
// 事件定义
typedef struct {
    uint32_t event_id;      // 事件 ID
    void *data;           // 事件数据
    size_t data_len;      // 数据长度
} joyinside_event_t;

// 事件队列配置
typedef struct {
    int max_events;       // 最大事件数
    int queue_size;       // 队列大小
} joyinside_event_queue_cfg_t;

joyinside_event_queue_handle_t joyinside_event_queue_create(
    const joyinside_event_queue_cfg_t *cfg); // 创建事件队列

joyinside_err_t joyinside_event_queue_delete(
    joyinside_event_queue_handle_t queue);    // 删除事件队列

joyinside_err_t joyinside_event_send(
    joyinside_event_queue_handle_t queue,
    const joyinside_event_t *event);          // 发送事件

joyinside_err_t joyinside_event_recv(
    joyinside_event_queue_handle_t queue,
    joyinside_event_t *event,
    int timeout_ms);                          // 接收事件 (timeout_ms 超时)

joyinside_err_t joyinside_event_clear(
    joyinside_event_queue_handle_t queue);    // 清空事件队列
```

### 9.4 内存管理 (Memory Management)

```c
// 内存分配 (带 tag 跟踪)
void *joyinside_malloc(size_t size, const char *tag);
void *joyinside_calloc(size_t n, size_t size, const char *tag);
void *joyinside_realloc(void *ptr, size_t size, const char *tag);
void joyinside_free(void *ptr);

// 内存统计
typedef struct {
    size_t total_heap;       // 总堆内存
    size_t free_heap;        // 空闲堆内存
    size_t min_free_heap;   // 历史最小空闲堆内存
    size_t allocated;       // 已分配内存
} joyinside_mem_info_t;

joyinside_err_t joyinside_get_mem_info(
    joyinside_mem_info_t *info);       // 获取内存统计信息

void joyinside_mem_dump(const char *tag); // 打印内存分配跟踪
```

### 9.5 系统信息 (System Info)

```c
// 系统信息结构体
typedef struct {
    char chip_model[32];        // 芯片型号
    int chip_cores;           // CPU 核心数
    int cpu_freq_mhz;        // CPU 频率 (MHz)
    uint64_t flash_size;     // Flash 大小 (字节)
    uint64_t psram_size;     // PSRAM 大小 (字节)
    uint64_t free_heap;      // 空闲堆内存
    char sdk_version[32];    // SDK 版本
    char app_version[32];    // 应用版本
    char app_name[32];      // 应用名称
    uint32_t uptime_sec;    // 运行时间 (秒)
    int reset_reason;       // 复位原因
} joyinside_sys_info_t;

joyinside_err_t joyinside_get_sys_info(
    joyinside_sys_info_t *info);       // 获取系统信息

// 复位原因枚举
typedef enum {
    JOYINSIDE_RESET_UNKNOWN = 0,      // 未知
    JOYINSIDE_RESET_POWER_ON,        // 上电复位
    JOYINSIDE_RESET_SW,             // 软件复位
    JOYINSIDE_RESET_DEEPSLEEP,     // 深度睡眠唤醒
    JOYINSIDE_RESET_WDT,           // 看门狗复位
    JOYINSIDE_RESET_BROWNOUT,    // 欠压复位
} joyinside_reset_reason_t;

joyinside_err_t joyinside_restart(void);  // 软件重启

joyinside_err_t joyinside_deep_sleep(
    int sleep_ms);                       // 深度睡眠 (ms)
```

### 9.6 日志系统 (Logging)

```c
// 日志级别枚举
typedef enum {
    JOYINSIDE_LOG_NONE = 0,      // 无日志
    JOYINSIDE_LOG_ERROR,           // 错误
    JOYINSIDE_LOG_WARN,            // 警告
    JOYINSIDE_LOG_INFO,            // 信息
    JOYINSIDE_LOG_DEBUG,           // 调试
    JOYINSIDE_LOG_VERBOSE,         // 详细
} joyinside_log_level_t;

// 日志宏
#define JOYINSIDE_LOGE(tag, format, ...)  // 错误日志
#define JOYINSIDE_LOGW(tag, format, ...)  // 警告日志
#define JOYINSIDE_LOGI(tag, format, ...)  // 信息日志
#define JOYINSIDE_LOGD(tag, format, ...)  // 调试日志
#define JOYINSIDE_LOGV(tag, format, ...)  // 详细日志

joyinside_err_t joyinside_log_set_level(
    joyinside_log_level_t level);       // 设置全局日志级别

joyinside_err_t joyinside_log_set_tag_level(
    const char *tag,
    joyinside_log_level_t level);       // 设置指定 tag 的日志级别

void joyinside_log_write(
    joyinside_log_level_t level,
    const char *tag,
    const char *format, ...);          // 直接写日志
```

### 9.7 OTA 固件升级

```c
// OTA 配置
typedef struct {
    const char *url;             // 固件下载 URL
    const char *cert;           // HTTPS 证书 (PEM)
    ota_callback_t callback;   // 进度回调函数指针
    void *user_data;          // 用户自定义上下文
} joyinside_ota_cfg_t;

// OTA 事件类型
typedef enum {
    OTA_EVENT_START = 0,          // 开始下载
    OTA_EVENT_PROGRESS,        // 下载进度
    OTA_EVENT_COMPLETE,       // 下载完成
    OTA_EVENT_ERROR,          // 下载错误
    OTA_EVENT_APPLYING,      // 正在应用
    OTA_EVENT_REBOOT,        // 准备重启
} ota_event_t;

// 回调函数原型
typedef void (*ota_callback_t)(
    ota_event_t event,
    int progress_percent,
    void *user_data);

joyinside_err_t joyinside_ota_start(
    const joyinside_ota_cfg_t *cfg);  // 启动 OTA 升级

joyinside_err_t joyinside_ota_abort(void); // 中止 OTA 升级

joyinside_err_t joyinside_ota_get_version(
    char *version, size_t len);        // 获取当前固件版本

joyinside_err_t joyinside_ota_rollback(void); // 回滚到上一版本
```

### 9.8 NVS (非易失性存储)

```c
// NVS 命名空间操作
joyinside_err_t joyinside_nvs_open(
    const char *namespace, joyinside_nvs_handle_t *handle); // 打开命名空间

joyinside_err_t joyinside_nvs_close(
    joyinside_nvs_handle_t handle);                          // 关闭命名空间

joyinside_err_t joyinside_nvs_erase_all(
    const char *namespace);                                   // 擦除命名空间

// 读写基本类型
joyinside_err_t joyinside_nvs_set_i8(
    joyinside_nvs_handle_t handle,
    const char *key, int8_t value);                         // 写入 int8

joyinside_err_t joyinside_nvs_get_i8(
    joyinside_nvs_handle_t handle,
    const char *key, int8_t *value);                        // 读取 int8

joyinside_err_t joyinside_nvs_set_u8(
    joyinside_nvs_handle_t handle,
    const char *key, uint8_t value);                        // 写入 uint8

joyinside_err_t joyinside_nvs_get_u8(
    joyinside_nvs_handle_t handle,
    const char *key, uint8_t *value);                       // 读取 uint8

joyinside_err_t joyinside_nvs_set_i16(
    joyinside_nvs_handle_t handle,
    const char *key, int16_t value);                        // 写入 int16

joyinside_err_t joyinside_nvs_get_i16(
    joyinside_nvs_handle_t handle,
    const char *key, int16_t *value);                       // 读取 int16

joyinside_err_t joyinside_nvs_set_u16(
    joyinside_nvs_handle_t handle,
    const char *key, uint16_t value);                       // 写入 uint16

joyinside_err_t joyinside_nvs_get_u16(
    joyinside_nvs_handle_t handle,
    const char *key, uint16_t *value);                      // 读取 uint16

joyinside_err_t joyinside_nvs_set_i32(
    joyinside_nvs_handle_t handle,
    const char *key, int32_t value);                        // 写入 int32

joyinside_err_t joyinside_nvs_get_i32(
    joyinside_nvs_handle_t handle,
    const char *key, int32_t *value);                       // 读取 int32

joyinside_err_t joyinside_nvs_set_u32(
    joyinside_nvs_handle_t handle,
    const char *key, uint32_t value);                       // 写入 uint32

joyinside_err_t joyinside_nvs_get_u32(
    joyinside_nvs_handle_t handle,
    const char *key, uint32_t *value);                      // 读取 uint32

joyinside_err_t joyinside_nvs_set_i64(
    joyinside_nvs_handle_t handle,
    const char *key, int64_t value);                        // 写入 int64

joyinside_err_t joyinside_nvs_get_i64(
    joyinside_nvs_handle_t handle,
    const char *key, int64_t *value);                      // 读取 int64

joyinside_err_t joyinside_nvs_set_u64(
    joyinside_nvs_handle_t handle,
    const char *key, uint64_t value);                       // 写入 uint64

joyinside_err_t joyinside_nvs_get_u64(
    joyinside_nvs_handle_t handle,
    const char *key, uint64_t *value);                      // 读取 uint64

// 读写字符串和二进制数据
joyinside_err_t joyinside_nvs_set_str(
    joyinside_nvs_handle_t handle,
    const char *key, const char *value);                    // 写入字符串

joyinside_err_t joyinside_nvs_get_str(
    joyinside_nvs_handle_t handle,
    const char *key, char *value, size_t *len);             // 读取字符串

joyinside_err_t joyinside_nvs_set_blob(
    joyinside_nvs_handle_t handle,
    const char *key, const void *data, size_t len);        // 写入二进制数据

joyinside_err_t joyinside_nvs_get_blob(
    joyinside_nvs_handle_t handle,
    const char *key, void *data, size_t *len);              // 读取二进制数据

joyinside_err_t joyinside_nvs_erase_key(
    joyinside_nvs_handle_t handle,
    const char *key);                                        // 删除指定键

joyinside_err_t joyinside_nvs_commit(
    joyinside_nvs_handle_t handle);                         // 提交更改
```

### 9.9 看门狗 (Watchdog)

```c
// 看门狗配置
typedef struct {
    int timeout_ms;       // 超时时间 (ms)
    bool enable_intr;    // 是否启用中断提醒
    bool panic_on_timeout; // 超时是否触发 panic
} joyinside_wdt_cfg_t;

joyinside_err_t joyinside_wdt_init(
    const joyinside_wdt_cfg_t *cfg);  // 初始化看门狗

joyinside_err_t joyinside_wdt_deinit(void); // 反初始化看门狗

void joyinside_wdt_feed(void);              // 喂狗
```

### 9.10 电源管理 (Power Management)

```c
// 电池信息结构体
typedef struct {
    float voltage_mv;        // 电压 (mV)
    int level_percent;      // 电量百分比 (0-100)
    bool is_charging;      // 是否充电中
    int temperature_c;      // 温度 (摄氏度)
} joyinside_battery_info_t;

joyinside_err_t joyinside_battery_get_info(
    joyinside_battery_info_t *info);  // 获取电池信息

joyinside_err_t joyinside_battery_set_low_power_cb(
    int threshold_percent,
    void (*callback)(void *arg),
    void *arg);                        // 设置低电量回调

// 电源模式
joyinside_err_t joyinside_pm_set_mode(
    joyinside_pm_mode_t mode);        // 设置电源模式

typedef enum {
    JOYINSIDE_PM_NORMAL = 0,        // 正常模式
    JOYINSIDE_PM_LOW_POWER,         // 低功耗模式
    JOYINSIDE_PM_DEEP_SLEEP,       // 深度睡眠
} joyinside_pm_mode_t;
```