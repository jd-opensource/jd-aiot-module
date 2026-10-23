# 快速开始

本手册面向基于本工程进行二次开发的工程师，介绍开发环境搭建、工程结构、构建烧录流程与关键配置。

> 完整的函数签名、参数说明与返回值,请参阅 [API 参考文档](api-reference.md)。

---

## 前置条件

### 环境要求

| 项目 | 要求 |
|------|------|
| 芯片 | ESP32-S3,须外接 **Octal(OPI)PSRAM** |
| 开发框架 | ESP-IDF **v5.5** |
| Python | **3.9 及以上**(ESP-IDF v5.5 的最低要求,随 IDF 工具链安装) |
| 构建工具 | CMake + Ninja(随 ESP-IDF 安装) |
| Flash | **16MB**,80MHz,Flash 模式自动探测 |
| PSRAM | **Octal(OPI)模式**、80MHz(`CONFIG_SPIRAM_MODE_OCT=y`,80MHz) |
| 主机环境 | Windows / Linux / macOS;`build_all.sh`、`merge_all.sh` 需要 bash(Windows 下用 Git Bash 执行) |
| 网络 | 首次编译需能访问 `components.espressif.com` 下载托管组件 |

推荐模组:ESP32-S3-WROOM-1 **N16R8**(16MB Flash + 8MB Octal PSRAM)。

> 注意:工程开启了 `CONFIG_SPIRAM=y` 且 `CONFIG_SPIRAM_BOOT_INIT=y`,**PSRAM 缺失会导致启动失败**;不带 PSRAM 或使用 Quad(DPI)PSRAM 的模组需自行调整 `sdkconfig`。分区表按 16MB Flash 布局,换用 8MB Flash 模组需同步修改 [`partitions.csv`](../partitions.csv)。

环境安装参考乐鑫官方文档(安装后在工程目录打开 ESP-IDF 终端,确认 `idf.py --version` 可正常输出):

- Windows: https://docs.espressif.com/projects/esp-idf/zh_CN/release-v5.5/esp32s3/get-started/windows-setup.html
- Linux / macOS: https://docs.espressif.com/projects/esp-idf/zh_CN/release-v5.5/esp32s3/get-started/linux-macos-setup.html

代码获取:

```bash
git clone https://github.com/jd-opensource/jd-aiot-module.git
```

### 硬件要求

音频通路(必需):

| 功能 | 器件 | 引脚 |
|------|------|------|
| 输出 DAC | ES8311 | I2S DOUT=GPIO8,I2S MCLK=GPIO16,BCLK=GPIO9,WS=GPIO45,PA 使能=GPIO48 |
| 输入 ADC | ES7210(TDM 4 通道) | I2S DIN=GPIO10 |
| 编解码器控制 | ES8311 + ES7210 共用 I2C | SDA=GPIO17,SCL=GPIO18 |

引脚定义见 [`board.c`](../main/hardware/board.c)。

通信与调试接口:

| 接口 | 说明 |
|------|------|
| MCU 串口(UART1) | TX=GPIO11,RX=GPIO12,默认 115200(`CONFIG_JOYINSIDE_UART_BAUDRATE`);GPIO1 为上电采样引脚,低电平则切换到 9600 波特率 |
| 日志/烧录串口(UART0) | 115200,主控制台 |
| USB Serial/JTAG | 使能了驱动并接管 VFS(`CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG=y`),可作为备用日志通道;交互式 `joyinside>` REPL 绑定在 UART0 上 |

可选外设(当前默认配置下均未启用,需按厂商配置或代码开关打开):

| 外设 | 引脚 | 启用条件 |
|------|------|----------|
| 按键 | GPIO14 | 仅 `CONFIG_VENDOR_DEMO` 参与编译;且 [`main.c`](../main/main.c) 中初始化当前被 `#if 0` 关闭 |
| LCD | NV3002B/NV3022B,SCLK=GPIO1,MOSI=GPIO0,CS=GPIO38,DC=GPIO2,RST=GPIO42,BL=GPIO41,POWER=GPIO40 | 仅 `CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE=y`(目前只有 `configs/sdkconfig.demo` 打开) |
| 电池监测 | - | `components/battery` 的实现体当前被 `#if 0` 屏蔽,尚未启用 |

> **strapping 引脚提示**:GPIO0、GPIO45、GPIO46 是 ESP32-S3 的 strapping 引脚,本工程将 GPIO45 用作 I2S WS、GPIO0 用作 LCD MOSI(demo),硬件上电时的电平需评估,避免影响启动与 VDD_SPI 电压选择。

### 软件依赖与配置文件

- **`sdkconfig` **必须从 `configs/` 复制一份后再编译,否则 PSRAM、分区表、唤醒词等关键配置都会退回 IDF 默认值。
- `managed_components/` 与 `dependencies.lock` 已被 `.gitignore` 忽略,**首次编译需联网**由 IDF Component Manager 从组件仓库拉取;仅 `espressif__esp-sr` 与 `jason-mao__av_processor` 两个组件随仓库提交。
- 分区表固定为 [`partitions.csv`](../partitions.csv),按 16MB Flash 布局:

  | 分区 | 大小 | 说明 |
  |------|------|------|
  | nvs | 80K | KV 存储(设备信息 / Wi-Fi 凭据 / 音量等) |
  | otadata | 8K | OTA 启动分区记录 |
  | phy_init | 4K | RF 校准数据 |
  | ota_0 / ota_1 | 4M / 4M | 双固件分区,支持 OTA 回滚 |
  | voice | 3M | SPIFFS,语音提示音资源 |
  | model | 3M | SPIFFS,唤醒词模型(`srmodels.bin`) |
  | mcu | 1M | SPIFFS,MCU 固件存放 |

- 语音资源由 `CONFIG_VOICE_PATH` 指定(默认 `voice/default`),编译时打包进 voice 分区,各厂商目录见 [`configs/`](../configs) 与 `voice/`。
- 唤醒词模型由 `CONFIG_SR_WN_*` 系列选项选择(`idf.py menuconfig` → Jingdong IoT configure),编译产物为 `srmodels.bin`,写入 model 分区。

### 环境自检

在 ESP-IDF 终端中依次执行,确认输出正常:

```bash
idf.py --version          # 应输出 ESP-IDF v5.5.x
python --version          # 应为 Python 3.9 及以上
git --version

# 确认配置中的目标芯片、Flash 与 PSRAM 是否符合硬件
grep -E "CONFIG_IDF_TARGET=|CONFIG_ESPTOOLPY_FLASHSIZE=|CONFIG_SPIRAM_MODE_OCT" sdkconfig
```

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

### 3. 选择厂商配置(必需)

从 `configs/` 复制一份到工程根目录。各配置文件名即厂商标识:

```bash
# 使用默认配置(唤醒词"你好,东东")
cp configs/sdkconfig.default sdkconfig

# 或使用指定厂商配置,例如好太太
cp configs/sdkconfig.haotaitai sdkconfig
```

`configs/` 下可选的配置文件如下:

| 配置文件 | 厂商 | 产品 |
|----------|------|------|
| `sdkconfig.default` | 默认配置 | 唤醒词"你好,东东" |
| `sdkconfig.haotaitai` | 好太太 | 唤醒词"小好小好" |
| `sdkconfig.tongshijie` | 童视界 | 唤醒词"小童小童" |
| `sdkconfig.meiling` | 美菱 | 唤醒词"你好,东东" |
| `sdkconfig.xiangshan` | 香山 | 对话超时改为 2 分钟 |
| `sdkconfig.ailishite` | 艾力斯特 | 唤醒词"你好,东东" |
| `sdkconfig.zhihuashi` | 芝华仕 | 唤醒词"你好,东东" |
| `sdkconfig.huida.toilet` | 惠达(马桶) | 语音资源用 `voice/40309` |
| `sdkconfig.huida.showerhead` | 惠达(花洒) | 语音资源用 `voice/default` |
| `sdkconfig.huipu.desklamp` | 惠普(台灯) | 唤醒词"你好,东东" |
| `sdkconfig.leshi.floorlamp` | 乐视(落地灯) | 唤醒词"你好,东东" |
| `sdkconfig.mulinsen.tracksocket` | 木林森(轨道插座) | 唤醒词"你好,东东" |
| `sdkconfig.demo` | Demo 板 | 参与编译按键驱动,并开启 NV3002B LCD |

> **顺序提示**:`idf.py set-target` 会重新生成 `sdkconfig`(旧文件被重命名为 `sdkconfig.old`),因此请先执行 set-target,再复制厂商配置。切换厂商配置后建议先 `idf.py fullclean` 再编译。

### 4.自定义配置说明

可在[`Kconfig.projbuild`](../main/Kconfig.projbuild)中增加自定义功能配置，并在sdkconfig中配置

已创建的配置项如下:
| 配置项 | 说明 |
|-------|------|
| CONFIG_JOYINSIDE_UART_BAUDRATE | 选择厂商音频曲线配置并选择唤醒词 |
| CONFIG_VOICE_PATH | 打包提示音文件地址 |
| CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE | lcd使能 |
| CONFIG_JOYINSIDE_UART_BAUDRATE | 设置MCU通讯默认波特率 |

### 4. 编译

```bash
idf.py build
```

### 5. 烧录

```bash
# 单板调试:自动探测串口
idf.py flash

# 多设备/指定串口时用 -p 指定,Windows 为 COMx
idf.py -p COM10 flash
```

### 6. 监控输出

```bash
idf.py monitor                  # 退出: Ctrl+]
idf.py -p COM10 flash monitor   # 烧录后直接进入监控
```

日志口为 UART0,波特率 115200。

### 批量构建

使用 `build_all.sh` 一次性编译所有厂商配置:每次编译前切换 `sdkconfig`、编译结束后恢复原始配置,产物输出到 `images/{版本号}/{厂商}/`,并自动打包为 `jd-iot-s3_{版本号}_{厂商}.zip`。

```bash
./build_all.sh
```

> 该脚本依赖 bash 环境(Windows 下请在 Git Bash 中执行),并会调用 `merge_all.sh` 生成 16MB 合并固件,需要 `zip`、`dd`、`tr` 等命令可用。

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

AI 云接口声明于 [`joyinside.h`](../main/joyinside/joyinside.h)。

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

有声书接口声明于 [`joyinside_book.h`](../main/joyinside/joyinside_book.h)。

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

设备启动后提供交互式控制台,提示符为 `joyinside>`,命令表定义于 [`main.c`](../main/main.c) 的 `console_register_commands()`。REPL 绑定在 **UART0**(波特率 115200)上,同时安装了 USB Serial/JTAG 驱动作为备用日志通道。

输入 `help` 列出全部命令,`help <命令>` 查看单条命令的用法,`help -v 1` 输出更详细的参数说明。

| 命令 | 参数 | 说明 |
|------|------|------|
| `version` | - | 打印固件版本(`FIRM_VERSION`) |
| `ps` | - | 打印内存信息与任务列表 |
| `log_level` | `<0-4>` | 设置日志等级:`0` verbose、`1` debug、`2` info、`3` warning、`4` error;同时持久化到 KV |
| `ls` | `[path]` | 列出目录内容,缺省为当前目录 |
| `pwd` | - | 显示当前目录(默认为 `/v`,即 voice 分区) |
| `download` | `<url> <file_path> <file_size> [md5]` | 按指定大小下载并校验;`md5` 为 32 位十六进制串时启用校验,长度不符则跳过校验 |
| `wget` | `<url> [file_path]` | 简单下载;省略路径时取 URL 最后一段作为文件名 |
| `rm` | `<file_path> [file_path ...]` | 删除一个或多个文件 |
| `wifi` | `connect <ssid> [password]` | 连接 Wi-Fi(`password` 省略表示开放网络) |
| `wifi` | `disconnect` | 断开 Wi-Fi |
| `wifi` | `status` | 查看 Wi-Fi 状态;已连接时额外打印 IP / 掩码 / 网关 / MAC / RSSI |
| `vol` | `[0-100]` | 设置音量;不带参数时打印当前音量与用法 |
| `wake_up` | - | 唤醒词测试,直接打印 `wake up!` |
| `tts` | `<text> [text ...]` | 文本转语音;多个参数以空格拼接为一句,需云端已连接 |
| `pid` | - | 查看设备 pid / appid / accesskey_id / accesskey_secret / vendorid / feature_version / model_id |
| `setpid` | `<pid> <appid> <accesskey_id> <accesskey_secret> <vendorid> [feature_version] [model_id]` | 写入设备 PID 信息并触发 `JOYINSIDE_EVENT_INFO_CHECK`;任一项写入失败会整体回滚 |
| `reboot` | - | 重启设备 |
| `reset` | - | 恢复出厂设置:清除配置后重启 |

> `setpid` 是产测/调试阶段替代 UART 下发设备信息的常用手段;`pid` 可用于确认信息是否写入成功。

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