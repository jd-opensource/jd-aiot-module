# JoyInside 使用指南

## 概述

JoyInside 是一个基于 ESP32-S3 的智能物联网设备固件,提供 AI 语音交互、云端对话、音频播放、Wi-Fi/BLE 双模连接、多厂商定制等能力。本指南基于项目真实代码,介绍如何构建、烧录、配置以及通过 API 集成各功能模块。

> 完整的函数签名、参数说明与返回值,请参阅 [API 参考文档](api-reference.md)。

---

## 前置条件

- **ESP-IDF** v5.5+ 开发环境
- **ESP32-S3** 开发板(建议外接 PSRAM)
- 音频硬件:ES8311 DAC(输出)+ ES7210 ADC(输入),I2S 接口
- 可选外设:按键、LCD(NV3002B)、LED

---

## 构建与烧录

### 1. 设置 ESP-IDF 环境

```bash
source $IDF_PATH/export.sh
```

### 2. 选择目标芯片

```bash
idf.py set-target esp32s3
```

### 3. 选择厂商配置(可选)

项目通过 `configs/` 目录支持多厂商定制。默认使用根目录 `sdkconfig`,也可复制指定厂商配置:

```bash
# 使用好太太配置
cp configs/sdkconfig.haotaitai sdkconfig
```

支持的厂商配置:`haotaitai`(好太太)、`meiling`(美菱)、`tongshijie`(通世杰)、`xiangshan`(香山)、`ailishite`(爱丽诗)、`huida`(惠达)、`zhihuashi`(智画师)、`demo`。

### 4. 编译

```bash
idf.py build
```

### 5. 烧录

```bash
idf.py flash
```

### 6. 监控输出

```bash
idf.py monitor
```

### 批量构建

使用 `build_all.sh` 一次性编译所有厂商配置,输出位于 `images/{版本号}/`:

```bash
./build_all.sh
```

---

## 项目结构

```
joyinside-esp32s3/
├── main/                    # 主程序
│   ├── main.c               # 入口,系统初始化与事件调度
│   ├── audio/               # 音频输入输出管理
│   ├── joyinside_ai_cloud/  # AI 云连接(WebSocket/JWT/HMAC)
│   ├── xiot_cloud/          # XIoT 云平台连接
│   ├── uart_protocol/       # UART 串口协议(含 XModem OTA)
│   ├── prox_wakeup/         # 语音唤醒
│   ├── recorder/            # 录音
│   ├── scheduler/           # 定时任务调度
│   ├── dev_info/            # 设备信息管理
│   └── hardware/            # 硬件驱动(按键/LCD/LED)
├── components/              # 可复用组件库
│   ├── joyinside_util/      # KV、事件、定时器、环形缓冲
│   ├── joyinside_log/       # 日志系统
│   ├── wifi_manager/        # Wi-Fi 管理
│   ├── nimble_app/          # BLE(NimBLE)
│   ├── joyinside_ota/       # OTA 升级
│   └── xcp_client/          # 设备配置协议客户端
├── configs/                 # 多厂商 sdkconfig
├── voice/                   # 语音资源文件
└── docs/                    # 文档
```

---

## 快速开始:系统初始化流程

主入口位于 [`main.c`](../main/main.c) 的 `app_main()`,其初始化顺序如下:

```c
void app_main(void)
{
    // 1. 分配全局状态
    _global = (joyinside_global_t *)malloc(sizeof(joyinside_global_t));
    memset(_global, 0x00, sizeof(joyinside_global_t));

    // 2. 初始化板级硬件(音频编解码器、I2S、外设)
    board_init();
    board_start();

    // 3. 初始化 KV 存储与 SPIFFS 文件系统
    joyinside_kv_init();
    flash_mount_init();

    // 4. 读取持久化配置(音量、全双工、唤醒开关等)
    read_init_info();

    // 5. 初始化定时器、定时任务、事件系统
    joyinside_timer_init();
    cron_alarm_init();
    joyinside_event_init(0);

    // 6. 初始化音频、Wi-Fi、有声书
    audio_init();
    wifi_manager_init();
    joyinside_book_init();

    // 7. 初始化 UART 协议
    uart_init();
    uart_handler();

    // 8. 注册事件回调,进入事件循环
    joyinside_event_register(...);
    joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);

    // 9. 启动控制台 REPL
    console_repl_start();

    // 10. 主事件循环
    while (1) {
        joyinside_event_run();
    }
}
```

系统采用 **事件驱动** 架构,各模块通过 [`joyinside_event`](../main/state.h) 事件总线解耦协作。

---

## 事件系统

### 事件定义

核心事件定义于 [`state.h`](../main/state.h),包括:

| 事件 | 含义 |
|------|------|
| `JOYINSIDE_EVENT_INFO_CHECK` | 验证设备信息 |
| `JOYINSIDE_EVENT_START_WIFI_CONNECT` | 开始连接 Wi-Fi |
| `JOYINSIDE_EVENT_PROPARE_INIT` | 设备初始化准备 |
| `JOYINSIDE_EVENT_WIFI_NET_READY` | 网络就绪 |
| `JOYINSIDE_EVENT_NTP_SYNC_SUCCESS` | NTP 时间同步成功 |
| `JOYINSIDE_EVENT_CONNECT_CLOUD` | 连接云端 |
| `JOYINSIDE_EVENT_START_BLE` / `STOP_BLE` | 启停 BLE 配网 |
| `JOYINSIDE_EVENT_AI_CLOUD_CONNECTED` | AI 云已连接 |
| `JOYINSIDE_EVENT_CHAT_EXIT` | 对话退出 |
| `JOYINSIDE_EVENT_REBOOT` / `RESET` | 重启 / 恢复出厂 |

### 注册与触发事件

```c
#include "joyinside_event.h"

// 注册事件回调
joyinside_event_register(JOYINSIDE_EVENT_AI_CLOUD_CONNECTED, my_callback, NULL);

// 触发事件
joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_CONNECTED);

// 事件循环(在 app_main 主循环中运行)
joyinside_event_run();
```

---

## 音频子系统

音频接口声明于 [`audio.h`](../main/audio/audio.h)。

### 初始化

```c
#include "audio.h"

// app_main 中调用,初始化音频管线(采集/播放)
audio_init();

// 退出时清理
audio_finish();
```

### 播放提示音(WAV)

```c
// 播放 SPIFFS 中的提示音
app_audio_play_prompt_wav("file://v/d/wifi_connecting.wav");

// 重置播放(停止当前播放)
app_audio_play_reset();
```

### 播放 MP3

```c
// 播放 MP3 音频
app_audio_play_mp3("file://v/d/music.mp3");

// 停止 MP3
app_audio_stop_mp3();

// 查询 MP3 播放状态
audio_play_state_t state = app_audio_mp3_state();
```

### 播放内存中的音频

```c
uint8_t *pcm_data;
int len;
app_audio_play(pcm_data, len);
```

### 录音重置

```c
app_audio_record_reset();
```

---

## AI 云交互

AI 云接口声明于 [`joyinside.h`](../main/joyinside_ai_cloud/joyinside.h)。

### 初始化与连接

```c
#include "joyinside.h"

// 初始化(传入事件回调)
joyinside_cloud_init(event_cb, user_ptr);

// 连接 AI 云
int ret = joyinside_cloud_connect();

// 查询连接状态
if (joyinside_cloud_is_connected()) {
    // 已连接
}

// 断开连接
joyinside_cloud_disconnect();
```

### 对话控制

```c
// 更新对话状态(开始/继续对话)
joyinside_cloud_chat_update();

// 中断对话
joyinside_cloud_chat_interrupt();

// 结束对话音频
joyinside_cloud_chat_audio_finish();

// 重置对话
joyinside_cloud_chat_reset();
```

### 文本转语音(TTS)

```c
joyinside_cloud_text_to_speech("你好,我是 JoyInside");
```

### 文本输入

```c
joyinside_cloud_text_input("今天天气怎么样");
```

### 云事件回调

```c
void event_cb(int event, void *usr_ptr) {
    switch (event) {
    case JOYINSIDE_CLOUD_CLIENT_EVENT_CONNECTED:
        // 云已连接
        break;
    case JOYINSIDE_CLOUD_CLIENT_EVENT_DISCONNECTED:
        // 云已断开
        break;
    case JOYINSIDE_CLOUD_CHAT_ASR:
        // 收到 ASR 提示
        break;
    case JOYINSIDE_CLOUD_TTS_COMPLETE:
        // TTS 播放完成
        break;
    case JOYINSIDE_CLOUD_BOOK_PLAY:
        // 有声书播放
        break;
    case JOYINSIDE_CLOUD_BOOK_STOP:
        // 有声书停止
        break;
    }
}
```

---

## 有声书播放

有声书接口声明于 [`joyinside_book.h`](../main/joyinside_ai_cloud/joyinside_book.h)。

```c
#include "joyinside_book.h"

// 初始化
joyinside_book_init();

// 播放有声书章节
audio_book_play(msg, id, chapter_id, audio_url, total_length, progress);

// 停止播放
audio_book_stop();

// 查询播放/下载状态
if (joyinside_book_is_playing()) { /* 正在播放 */ }
if (joyinside_book_is_download()) { /* 正在下载 */ }

// 心跳保活
joyinside_book_ping();
```

---

## 全局状态与配置

全局状态接口声明于 [`joyinside_global.h`](../main/joyinside_global.h)。

### 全双工与连续对话

```c
#include "joyinside_global.h"

// 设置全双工模式
chat_full_duplex_set(true);
bool fd = chat_full_duplex_get();

// 设置连续对话超时(秒)
chat_persistent_dialogue_set(15);
int timeout = chat_persistent_dialogue_get();
```

### 对话状态

```c
// 设置/获取对话状态
chat_status_set(true);
if (chat_status_get()) { /* 对话中 */ }

// 设置/获取麦克风采集状态
chat_capture_set(true);
if (chat_capture_get()) { /* 采集中 */ }
```

### 音频使能

```c
audio_enable_set(true);
mic_enable_set(true);
speaker_enable_set(true);
```

### 音量控制

```c
joyinside_set_vol(80);  // 0-100
```

---

## Wi-Fi 管理

Wi-Fi 接口由 [`wifi_manager`](../components/wifi_manager) 组件提供。

```c
#include "wifi_manager.h"

// 初始化
wifi_manager_init();

// 连接(psk 可为 NULL 表示开放网络)
wifi_manager_connect(ssid, psk);

// 断开
wifi_manager_disconnect();

// 状态查询
if (wifi_manager_is_connected()) { /* 已连接 */ }
if (wifi_manager_is_connecting()) { /* 连接中 */ }

// 网络信息
wifi_manager_get_ip();
wifi_manager_get_rssi();
```

---

## 设备信息与 KV 存储

KV 存储接口由 [`joyinside_util`](../components/joyinside_util) 组件提供。

```c
#include "joyinside_kv.h"

// 读取配置
char ssid[32] = {0};
get_info_by_key(JOYINSIDE_KV_SSID, ssid, sizeof(ssid));

// 写入配置
set_info_by_key(JOYINSIDE_KV_SSID, "my_wifi", strlen("my_wifi"));

// 删除配置
joyinside_kv_del(JOYINSIDE_KV_SSID);
```

常用 KV 键:`JOYINSIDE_KV_SSID`、`JOYINSIDE_KV_PSK`、`JOYINSIDE_KV_DEV_PID`、`JOYINSIDE_KV_DEV_VOL`、`JOYINSIDE_KV_DEV_DID` 等。

---

## 控制台命令

设备通过 USB Serial/JTAG 提供交互式控制台,提示符为 `joyinside>`。常用命令:

| 命令 | 说明 |
|------|------|
| `version` | 打印固件版本 |
| `ps` | 内存与任务列表 |
| `log_level <0-4>` | 设置日志等级(verbose/debug/info/warning/error) |
| `ls [path]` | 列出文件 |
| `pwd` | 显示当前目录 |
| `download <url> <path> <size> [md5]` | 带校验下载文件 |
| `wget <url> [path]` | 简单下载 |
| `rm <path>` | 删除文件 |
| `wifi connect <ssid> [psk]` | 连接 Wi-Fi |
| `wifi status` | 查看 Wi-Fi 状态 |
| `vol [0-100]` | 设置/查询音量 |
| `tts <text>` | 文本转语音 |
| `pid` | 查看设备 PID 信息 |
| `setpid <...>` | 设置设备 PID 信息 |
| `reboot` | 重启设备 |
| `reset` | 恢复出厂设置 |

---

## 多厂商定制

通过 `configs/` 目录的 sdkconfig 与 `main/` 中的 `#ifdef CONFIG_VENDOR_XXX` 条件编译实现厂商差异化。

```c
#ifdef CONFIG_VENDOR_MEILING
    // 美菱专属逻辑
#endif

#ifdef CONFIG_VENDOR_XIANGSHAN
    // 香山专属逻辑(如对话超时 2 分钟)
#endif
```

---

## 常见问题排查

1. **Wi-Fi 连接失败** — 检查 `JOYINSIDE_KV_SSID`/`JOYINSIDE_KV_PSK` 是否正确,或通过 BLE 配网重新配置。
2. **云端连接失败** — 检查 PID/accesskey/vendorid 等信息是否已通过 UART 或 `setpid` 命令下发。
3. **音频无输出** — 检查 `speaker_enable` 状态与音量设置,确认 ES8311 DAC 初始化成功。
4. **内存不足** — 使用 `ps` 命令查看堆内存,注意大缓冲区应使用 PSRAM(`MALLOC_CAP_SPIRAM`)。

---

## API 参考

完整的函数签名、参数说明与返回值,请参阅 [API 参考文档](api-reference.md)。