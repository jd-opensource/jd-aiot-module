# Main 应用层接口 API 使用说明

本文档汇总 `main/` 目录下**全部模块**的接口 API 说明与使用示例，供应用层开发与二次开发时查阅。

---

## 目录结构

```text
main/
├── main.c                       # [入口] 应用主入口与事件循环
│   └── app_main 初始化编排、事件分发、控制台命令、定时器回调
├── joyinside_global.c/h         # [核心] 全局状态与配置
│   └── 系统状态机、对话状态、音量/增益、KV 持久化封装
├── state.h                      # [核心] 事件 ID 枚举定义
│   └── 事件总线使用的全部事件编号（配网/云连接/对话/系统）
├── ble.c                        # [配网] BLE 配网服务
│   └── 设备名生成、启动/停止 BLE、配网回调保存配置
├── ntp.c                        # [网络] NTP 时间同步
│   └── 阿里云 NTP 周期同步、时区设置、同步成功事件
├── cron_alarm.c/h               # [功能] 定时闹钟
│   └── 闹钟任务的增删改查、播放控制、持久化
├── mp3_stream.c/h               # [工具] MP3 流式解析
│   └── 帧同步、ID3 跳过、VBR 头解析、帧回调
├── task_monitor.c/h             # [工具] 任务监控
│   └── 任务栈水位/CPU 占用统计、socket 泄漏排查
├── version.h                    # [配置] 固件版本宏
│   └── FIRM_VERSION / HW_OEM / HW_VERSION
├── joyinside_global.h           # [核心] 全局状态头文件
├── audio/                       # [音频] 音频初始化与播放
│   ├── audio.c/h                # 音频子系统初始化、提示音/MP3 播放
│   ├── udp_sender.c/h           # 上行音频 UDP 镜像发送
│   ├── audio_player/            # 双路 PCM 混音（pcm_mixer2）
│   └── voice_player/            # 平台无关播放器（voice_player/vp_*）
├── dev_info/                    # [配置] 设备信息 KV 存储
│   └── dev_info.c/h             # KV key 宏定义、读写接口、信息完整性检查
├── hardware/                    # [硬件] 板级抽象
│   ├── board.c/h                # 板级初始化、输入/输出设备、音量映射
│   ├── botton.c                 # 按键（CONFIG_VENDOR_DEMO）
│   └── lcd_nv3002b.c/h          # NV3002B LCD（可选）
├── joyinside/                   # [云] JoyInside AI 云连接
│   ├── joyinside.c/h            # 云连接主逻辑、对话控制
│   ├── joyinside_book.c/h       # 有声书播放控制
│   ├── audio_message.c/h        # 音频消息编解码
│   ├── ws_params.c/h            # WebSocket 参数构造
│   ├── hmac_signature.c/h       # HMAC 签名
│   ├── joyinside_hmac.c/h       # JoyInside HMAC 鉴权
│   ├── jwt.c/h                  # JWT 令牌生成
│   ├── base64.c/h               # Base64 编解码
│   ├── get_params.c             # 参数获取
│   └── params.h                 # 参数结构定义
├── prox_wakeup/                 # [唤醒] 就近唤醒
│   ├── udp/                     # UDP 广播唤醒（prox_wakeup_udp）
│   ├── mic/                     # 麦克风唤醒（prox_wakeup_mic）
│   └── rms_config/              # RMS 阈值配置（rms_config）
├── recorder/                    # [录音] UDP 录音调试
│   └── udp_recorder.c/h         # 录音数据 UDP 上传（调试用）
├── scheduler/                   # [调度] 定时任务调度
│   ├── device_timer.c           # 设备级定时器
│   └── timer_scheduler.c        # 定时任务调度器
├── uart_protocol/               # [通信] 串口协议与 MCU 交互
│   ├── uart_handler.c           # 串口收发处理
│   ├── protocol.c               # 协议编解码
│   ├── spec_protocol.c          # 物模型协议
│   ├── xmodem_ota.c             # XMODEM OTA 升级
│   ├── joyinside_format.h       # 协议格式定义
│   └── Factory/uart_factory.c/h # 串口工厂（多串口实例管理）
└── xiot_cloud/                  # [云] XIoT 物模型云
    ├── cloud.c                  # 云连接主逻辑
    ├── color_request.c          # 颜色/灯效请求
    ├── public_config.c          # 公共配置拉取
    ├── timestamp_calc.c         # 时间戳计算
    ├── ota_message.c            # OTA 消息处理
    ├── resource_download.c      # 资源下载
    └── module_spec.c            # 模块规格
```

各模块对应的章节与依赖关系：

```text
main/
├── main.c               ──▶ §1  main ─────────依赖──▶ 全部模块
├── joyinside_global.c/h ──▶ §2  joyinside_global ─依赖──▶ dev_info / uart_protocol / hardware
├── state.h              ──▶ §3  state（事件 ID）
├── ble.c                ──▶ §4  ble ──────────依赖──▶ dev_info / joyinside_util
├── ntp.c                ──▶ §5  ntp ──────────依赖──▶ joyinside_util(事件)
├── dev_info/            ──▶ §6  dev_info ─────依赖──▶ joyinside_util(KV)
├── hardware/            ──▶ §7  hardware ─────依赖──▶ audio / esp_codec_dev
├── audio/               ──▶ §8  audio ────────依赖──▶ hardware / voice_player
├── joyinside/           ──▶ §9  joyinside ────依赖──▶ xcp_client / cJSON
├── xiot_cloud/          ──▶ §10 xiot_cloud ───依赖──▶ xcp_client / cJSON
├── uart_protocol/       ──▶ §11 uart_protocol ─依赖──▶ xmodem / joyinside_util
├── prox_wakeup/         ──▶ §12 prox_wakeup ──依赖──▶ audio / wifi_manager
├── scheduler/           ──▶ §13 scheduler ────依赖──▶ joyinside_util(定时器)
├── recorder/            ──▶ §14 recorder（调试用）
├── cron_alarm.c/h       ──▶ §15 cron_alarm ───依赖──▶ esp_cron / audio
├── mp3_stream.c/h       ──▶ §16 mp3_stream（纯解析，无外部依赖）
└── task_monitor.c/h     ──▶ §17 task_monitor（纯统计，无外部依赖）
```

> 依赖关系汇总：`main.c` 依赖全部模块；`joyinside_global` 依赖 `dev_info`/`uart_protocol`/`hardware`；`audio` 依赖 `hardware` 与 `voice_player`；`joyinside`/`xiot_cloud` 依赖外部组件 `xcp_client`/`cJSON`；`cron_alarm` 依赖 `esp_cron`；`mp3_stream`/`task_monitor` 为无外部依赖的纯工具模块。

---

## 1. main —— 应用主入口与事件循环

### 1.1 模块说明

`main.c` 是整个应用的启动入口与事件中枢，负责：

- **初始化编排**：按固定顺序初始化 KV、文件系统、事件总线、串口、定时器、板级、音频、WiFi、云连接等子系统。
- **事件分发**：通过 `joyinside_event_run()` 循环消费事件总线事件，分发到各业务处理函数。
- **控制台命令**：注册 `version`/`ps`/`log_level`/`wifi`/`reboot`/`reset`/`vol`/`wake_up`/`tts`/`pid` 等调试命令。
- **定时器与监控**：创建 `global_timer` 周期回调与 `sys_monitor_task` 系统监控任务。

关键默认宏：

| 宏 | 默认值 | 说明 |
| --- | --- | --- |
| `DEV_PID` | `14776067` | 默认产品 PID |
| `APPID` | `"11669"` | 默认应用 ID |
| `VENDORID` | `"100294"` | 默认厂商 ID |
| `PLAYER_DEFAULT_VOLUME` | `80` | 默认播放音量 |
| `CHAT_TIMEOUT` | `15`（秒） | 对话超时时间 |
| `BOARD_INPUT_DEFAULT_GAIN` | `29.5` | 默认输入增益（dB） |
| `PERSISTENET_DIALOGURE_SEC` | `15` | 连续对话超时（秒） |

### 1.2 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `void app_main(void)` | 应用入口，完成全部初始化并进入事件循环 | 无 |
| `void audio_chat_exit(int)` | 触发对话退出处理 | 无 |
| `void wake_up_process(void)` | 执行唤醒流程（唤醒词触发后调用） | 无 |
| `void print_mem(void)` | 打印当前堆内存使用情况 | 无 |
| `void global_timer(void *arg)` | 全局周期定时器回调 | 无 |
| `void read_init_info(void)` | 读取并校验初始化配置信息 | 无 |
| `void sys_monitor_task(void *arg)` | 系统监控任务（栈 128K，位于 PSRAM） | 无 |

### 1.3 使用示例

```c
#include "esp_log.h"

/* 应用入口由 ESP-IDF 自动调用，无需手动调用 */
void app_main(void)
{
    /* 1. 全局状态分配 */
    /* 2. joyinside_kv_init()          KV 存储初始化 */
    /* 3. flash_mount_init()           挂载 SPIFFS (/v, /mcu) */
    /* 4. joyinside_event_init()       事件总线初始化 */
    /* 5. uart_init() / uart_handler() 串口初始化 */
    /* 6. joyinside_timer_init()       定时器初始化 */
    /* 7. read_init_info()             读取初始化配置 */
    /* 8. board_init() / audio_init()  板级与音频初始化 */
    /* 9. wifi_manager_init() 等子系统初始化 */
    /* 10. joyinside_event_run()       进入事件循环（不返回） */
}

/* 手动触发一次唤醒流程（例如按键触发） */
void on_button_wakeup(void)
{
    wake_up_process();
}
```

### 1.4 控制台命令

启动后通过 USB Serial JTAG 控制台（提示符 `joyinside>`，栈 8192）可使用以下命令：

| 命令 | 说明 |
| --- | --- |
| `version` | 打印固件版本 |
| `ps` | 打印任务列表与栈水位 |
| `log_level <lvl>` | 设置日志等级 |
| `ls` / `pwd` | 文件系统浏览 |
| `download` / `wget` | 下载文件 |
| `rm <path>` | 删除文件 |
| `wifi connect <ssid> <psk>` | 连接 WiFi |
| `wifi disconnect` | 断开 WiFi |
| `wifi status` | 查询 WiFi 状态 |
| `reboot` / `reset` | 重启 / 恢复出厂 |
| `vol <0-100>` | 设置音量 |
| `wake_up` | 模拟唤醒 |
| `tts <text>` | 播放 TTS 文本 |
| `pid <pid>` / `setpid <pid>` | 查询 / 设置 PID |

### 1.5 注意事项

- `app_main()` 在完成初始化后进入 `joyinside_event_run()` 事件循环，**不会返回**。
- `sys_monitor_task` 栈大小为 128K 且分配在 PSRAM，栈统计相关逻辑需注意栈深度。
- 控制台命令仅在调试固件中可用，量产固件应评估是否裁剪。
- 修改默认宏（PID/APPID/VENDORID）需同步更新 `configs/` 下对应 sdkconfig。

---

## 2. joyinside_global —— 全局状态与配置

### 2.1 模块说明

`joyinside_global` 维护整个应用的**全局单例状态** `_global`，是所有模块共享的状态中心：

- **系统状态机** `system_status_t`：描述从等待串口信息到云连接完成的完整流程。
- **对话状态**：全双工、连续对话、对话中标志、麦克风采集标志。
- **开关配置**：音频/麦克风/扬声器使能、语音唤醒、就近唤醒、TTS 使能。
- **持久化**：所有 setter 通过 `set_info_by_key` 写入 KV，重启后自动恢复。

系统状态枚举：

| 枚举值 | 说明 |
| --- | --- |
| `JOYINSIDE_SYSTEM_STATUS_WAIT_UART_INFO` | 等待串口下发 APPID/ACCESSKEY/PID |
| `JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG` | 未配网 |
| `JOYINSIDE_SYSTEM_STATUES_CONFIGED_NOT_WIFI` | 已配置但未连 WiFi |
| `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_AND_INIT` | 已连 WiFi，正在初始化 |
| `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_NOT_CLOUD` | 已连 WiFi，未连云 |
| `JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED` | 已连 WiFi 且已连云 |
| `JOYINSIDE_SYSTEM_STATUES_NOT_WORK` | `0xFE` 不可用 |
| `JOYINSIDE_SYSYTEM_STATUES_UNKONW` | `0xFF` 未知 |

### 2.2 数据结构

```c
typedef struct {
    char *did;                    // 设备 ID（懒加载 strdup）
    system_status_t state;        // 系统状态
    char *token;                  // 证书 token
    int fisrt;                    // 首次标志
    bool full_duplex;             // 全双工模式
    int persistent_dialogue;      // 连续对话超时时间（秒）
    bool voice_wakeup;            // 语音唤醒使能
    bool nearby_wakeup;           // 就近唤醒使能
    bool speaker_enable;          // 扬声器使能
    bool mic_enable;              // 麦克风使能
    int chat_timeout_sec;         // 对话超时（已废弃）
    bool audio_enable;            // 音频总开关
    bool audio_tts_enable;        // TTS 使能
    bool chat;                    // 对话中标志
    bool mic_capture;             // 麦克风采集标志
    joyinside_timer_t *chat_timer;// 对话超时定时器
    int notify_voice_num;         // 提示音编号
    int run_mode;                 // 运行模式
} joyinside_global_t;

extern joyinside_global_t *_global;
```

### 2.3 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `bool chat_full_duplex_set(bool enable)` | 设置全双工模式（持久化） | 设置后的值 |
| `bool chat_full_duplex_get()` | 获取全双工模式 | 当前值 |
| `bool chat_persistent_dialogue_set(int sec)` | 设置连续对话超时（持久化） | 成功标志 |
| `int chat_persistent_dialogue_get()` | 获取连续对话超时 | 秒数 |
| `bool chat_status_get()` | 获取是否处于对话中 | 对话中为 `true` |
| `void chat_status_set(bool chat)` | 设置对话状态并上报物模型 | 无 |
| `bool chat_capture_set(bool)` | 设置麦克风采集标志 | 设置后的值 |
| `bool chat_capture_get()` | 获取麦克风采集标志 | 当前值 |
| `char *did_get()` | 获取设备 ID（懒加载） | DID 字符串 |
| `int did_set(char *did)` | 设置设备 ID（持久化） | `0` 成功 |
| `char *cert_token_get()` | 获取证书 token | token 字符串 |
| `int cert_token_set(char *token)` | 设置证书 token | `0` 成功 |
| `void cert_token_release()` | 释放 token 内存 | 无 |
| `int system_status_get()` | 获取系统状态 | `system_status_t` |
| `void system_status_set(int status)` | 设置系统状态并上报物模型 | 无 |
| `bool audio_enable_get()` | 获取音频总开关 | 当前值 |
| `void audio_enable_set(bool)` | 设置音频总开关（控制板级使能） | 无 |
| `bool mic_enable_get()` | 获取麦克风使能 | 当前值 |
| `void mic_enable_set(bool enable)` | 设置麦克风使能（控制板级输入） | 无 |
| `bool speaker_enable_get()` | 获取扬声器使能 | 当前值 |
| `void speaker_enable_set(bool enable)` | 设置扬声器使能（控制板级输出） | 无 |
| `void audio_tts_enable_set(bool enable)` | 设置 TTS 使能（持久化） | 无 |
| `bool audio_tts_enable_get()` | 获取 TTS 使能 | 当前值 |
| `bool voice_wakeup_get()` | 获取语音唤醒使能 | 当前值 |
| `bool voice_wakeup_set(bool enable)` | 设置语音唤醒使能（持久化） | 设置后的值 |
| `bool voice_wakeup_nearby_get()` | 获取就近唤醒使能 | 当前值 |
| `bool voice_wakeup_nearby_set(bool enable)` | 设置就近唤醒使能（持久化） | 设置后的值 |
| `void joyinside_set_vol(int vol)` | 设置音量（映射到板级输出音量） | 无 |
| `void reset_chat_wakeup_timer()` | 重置对话唤醒定时器（30s） | 无 |
| `void reset_chat_timer_by_persistent()` | 按连续对话配置重置对话定时器 | 无 |

### 2.4 使用示例

```c
#include "joyinside_global.h"

void app_config_demo(void)
{
    /* 查询当前系统状态 */
    if (system_status_get() == JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED) {
        joyinside_log_info("cloud connected, did=%s", did_get());
    }

    /* 开启全双工 + 连续对话 20s */
    chat_full_duplex_set(true);
    chat_persistent_dialogue_set(20);

    /* 打开麦克风与扬声器 */
    mic_enable_set(true);
    speaker_enable_set(true);

    /* 设置音量 */
    joyinside_set_vol(70);

    /* 进入对话后重置超时定时器 */
    chat_status_set(true);
    reset_chat_timer_by_persistent();
}
```

### 2.5 注意事项

- 所有 `*_set` 接口会通过 `set_info_by_key` **写入 KV 持久化**，频繁调用会产生 flash 写入，应避免在高频路径中调用。
- `system_status_set()` 会联动 `protocol_write_model_status()` 上报物模型状态。
- `chat_status_set()` 会联动 `protocol_write_talk_status()` 上报对话状态。
- `audio_enable_set()`/`mic_enable_set()`/`speaker_enable_set()` 会联动 `board_enable()`/`board_enable_input()`/`board_enable_output()`。
- `joyinside_set_vol()` 内部映射到 `board_set_output_volume()`。
- `did_get()` 采用懒加载 `strdup`，返回的内存由模块管理，**调用方不可 free**。
- `chat_timeout_get/set` 已被 `#if 0` 废弃，请勿使用。

---

## 3. state —— 事件 ID 枚举

### 3.1 模块说明

`state.h` 定义了事件总线使用的全部事件编号，是各模块解耦通信的基础。事件通过 `joyinside_event_send()` 发送，由 `main.c` 的事件循环统一分发。

### 3.2 事件 ID 速查

| 事件 ID | 说明 |
| --- | --- |
| `JOYINSIDE_EVENT_INFO_CHECK` (1) | 触发设备信息完整性检查 |
| `JOYINSIDE_EVENT_START_WIFI_CONNECT` | 开始连接 WiFi |
| `JOYINSIDE_EVENT_WIFI_CONNECTING` | WiFi 连接中 |
| `JOYINSIDE_EVENT_WIFI_CONNECTED` | WiFi 已连接 |
| `JOYINSIDE_EVENT_WIFI_NET_READY` | 网络就绪（获取到 IP） |
| `JOYINSIDE_EVENT_WIFI_DISCONNECT` | WiFi 断开 |
| `JOYINSIDE_EVENT_WIFI_CONNECT_FAILED` | WiFi 连接失败 |
| `JOYINSIDE_EVENT_PROPARE_INIT` | 准备初始化 |
| `JOYINSIDE_EVENT_STOP_WIFI` | 停止 WiFi |
| `JOYINSIDE_EVENT_START_BLE` | 启动 BLE 配网 |
| `JOYINSIDE_EVENT_STOP_BLE` | 停止 BLE 配网 |
| `JOYINSIDE_EVENT_NTP_SYNC_SUCCESS` | NTP 同步成功 |
| `JOYINSIDE_EVENT_CONNECT_CLOUD` | 开始连接云端 |
| `JOYINSIDE_EVENT_XIOT_CLOUD_CONNECTED` | XIoT 云已连接 |
| `JOYINSIDE_EVENT_XIOT_CLOUD_DISCONNECT` | XIoT 云断开 |
| `JOYINSIDE_EVENT_AI_CLOUD_CONNECTED` | AI 云已连接 |
| `JOYINSIDE_EVENT_AI_CLOUD_DISCONNECT` | AI 云断开 |
| `JOYINSIDE_EVENT_AI_CLOUD_CONNECT_ERR` | AI 云连接错误 |
| `JOYINSIDE_EVENT_AI_CLOUD_CHAT_INTERRUPT` | 对话打断 |
| `JOYINSIDE_EVENT_AI_CLOUD_CHAT_ASR` | 收到 ASR 结果 |
| `JOYINSIDE_EVENT_AI_CLOUD_CHAT_EXIT` | AI 云对话退出 |
| `JOYINSIDE_EVENT_AI_CLOUD_BOOK_PLAY` | 有声书播放 |
| `JOYINSIDE_EVENT_AI_CLOUD_BOOK_STOP` | 有声书停止 |
| `JOYINSIDE_EVENT_CHAT_EXIT` | 对话退出 |
| `JOYINSIDE_EVENT_CHAT_TIMEOUT` | 对话超时 |
| `JOYINSIDE_EVENT_MODULE_PROPITES_NOIFY` | 模块属性上报 |
| `JOYINSIDE_EVENT_REBOOT` | 重启设备 |
| `JOYINSIDE_EVENT_RESET` | 恢复出厂设置 |

### 3.3 使用示例

```c
#include "state.h"
#include "joyinside_event.h"

void on_wifi_ready(void)
{
    /* 发送事件，由 main.c 事件循环统一处理 */
    joyinside_event_send(JOYINSIDE_EVENT_WIFI_NET_READY, NULL, 0);
}
```

### 3.4 注意事项

- 事件 ID 从 `1` 开始连续编号，**新增事件必须追加在末尾**，不可插入中间，否则会破坏兼容性。
- 文件中 `#if 0` 块内为早期废弃事件定义，请勿使用。
- 事件处理函数应尽量简短，避免阻塞事件循环。

---

## 4. ble —— BLE 配网服务

### 4.1 模块说明

`ble.c` 封装 BLE 配网流程：生成设备名、启动 BLE 服务、接收 App 下发的配网信息（server_url/cert_token/ssid/psk/timestamp）并保存到 KV，随后触发停止 BLE 与信息检查事件。

### 4.2 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `void ble_start(uint8_t mac[6], const char *did, const char *pid, const char *model_id, void *timer)` | 启动 BLE 配网服务 | 无 |
| `void ble_stop(void)` | 停止 BLE 配网服务 | 无 |

### 4.3 使用示例

```c
#include "ble.h"

void enter_config_mode(uint8_t *mac)
{
    /* 设备名形如 JD.IoT.<mac> */
    ble_start(mac, did_get(), "14776067", "model_x", NULL);
}

/* 配网回调内部逻辑（由 BLE 组件触发）：
 * 1. 保存 server_url / cert_token / ssid / psk / timestamp 到 KV
 * 2. 发送 JOYINSIDE_EVENT_STOP_BLE
 * 3. 发送 JOYINSIDE_EVENT_INFO_CHECK
 */
```

### 4.4 注意事项

- BLE 设备名格式为 `JD.IoT.<mac>`，App 端据此识别设备。
- 配网成功后必须调用 `ble_stop()` 释放 BLE 资源，避免与 WiFi 共存冲突。
- 配网信息写入 KV 后需等待 `INFO_CHECK` 事件完成校验再继续后续流程。

---

## 5. ntp —— NTP 时间同步

### 5.1 模块说明

`ntp.c` 基于 SNTP 实现时间同步，服务器为 `ntp4.aliyun.com`，时区 `CST-8`，同步间隔 1 小时，采用 `SMOOTH` 平滑校时。同步成功后发送 `JOYINSIDE_EVENT_NTP_SYNC_SUCCESS` 事件。

### 5.2 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `void ntp_init(void)` | 初始化 SNTP 并启动周期同步 | 无 |
| `void ntp_restart(void)` | 重启同步流程（WiFi 重连后调用） | 无 |

### 5.3 使用示例

```c
#include "ntp.h"

void on_net_ready(void)
{
    ntp_init();   /* 网络就绪后启动时间同步 */
}

void on_wifi_reconnect(void)
{
    ntp_restart(); /* WiFi 重连后重启同步 */
}
```

### 5.4 注意事项

- 必须在网络就绪（`JOYINSIDE_EVENT_WIFI_NET_READY`）后调用，否则同步会失败。
- 时区固定为 `CST-8`（东八区），如需其他时区需修改源码。
- 同步成功事件是闹钟、定时任务等依赖绝对时间功能的前提。

---

## 6. dev_info —— 设备信息 KV 存储

### 6.1 模块说明

`dev_info` 定义了全部 **KV key 宏**，并提供统一的读写接口与设备信息完整性检查。所有配置项（WiFi、DID、云参数、音量、增益等）均通过该模块持久化。

### 6.2 KV key 速查

| 宏 | key 字符串 | 说明 |
| --- | --- | --- |
| `JOYINSIDE_KV_SSID` | `ssid` | WiFi SSID |
| `JOYINSIDE_KV_PSK` | `psk` | WiFi 密码 |
| `JOYINSIDE_KV_DEV_DID` | `did` | 设备 ID |
| `JOYINSIDE_KV_JOYINSIDE_BOTID` | `botid` | 机器人 ID |
| `JOYINSIDE_KV_JOYINSIDE_APPID` | `appid` | 应用 ID |
| `JOYINSIDE_KV_JOYINSIDE_VENDORID` | `vendorid` | 厂商 ID |
| `JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID` | `accessKeyID` | AccessKey ID |
| `JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT` | `accessKeySecert` | AccessKey Secret |
| `JOYINSIDE_KV_TIMER_CONFIG` | `timer_blob` | 定时任务配置 |
| `JOYINSIDE_KV_JOYINSIDE_AUDIO_TTS_ENABLE` | `tts_e` | TTS 使能 |
| `JOYINSIDE_KV_AUDIO_ENABLE` | `ae` | 音频总开关 |
| `JOYINSIDE_KV_MIC_ENABLE` | `me` | 麦克风使能 |
| `JOYINSIDE_KV_SPEAKER_ENABLE` | `se` | 扬声器使能 |
| `JOYINSIDE_KV_CHAT_FULL_DUPLEX` | `fd` | 全双工模式 |
| `jOYINSIDE_KV_CHAT_PERSISTENT_DIALOGUE` | `pd` | 连续对话 |
| `JOYINSIDE_KV_VOICE_WAKEUP` | `vw` | 语音唤醒 |
| `JOYINSIDE_KV_NEAEBY_WAKEUP` | `nw` | 就近唤醒 |
| `JOYINSIDE_KV_DEV_MIC_GAIN` | `mic_g` | 麦克风增益 |
| `JOYINSIDE_KV_DEV_MIC_RMS` | `mic_r` | 麦克风 RMS |
| `JOYINSIDE_KV_DEV_VOL` | `vol` | 音量 |
| `JOYINSIDE_KV_DEV_VOLUME_MAPS` | `vol_m` | 音量映射 |
| `JOYINSIDE_KV_LOG_LEVEL` | `log_l` | 日志等级 |
| `JOYINSIDE_KV_DEV_RUN_MODE` | `run_mode` | 运行模式 |
| `JOYINSIDE_KV_DEV_PID` | `pid` | 产品 PID |
| `JOYINSIDE_KV_DEV_MODEL_ID` | `model_id` | 型号 ID |
| `JOYINSIDE_KV_DEV_FEATURE_VERSION` | `feature_ver` | 功能版本 |
| `JOYINSIDE_KV_SERVER_URL` | `serverurl` | 服务器地址 |
| `JOYINSIDE_KV_DEVICETOKEN` | `devicetoken` | 设备 token |
| `JOYINSIDE_KV_DEV_CERT` | `dev_cert` | 设备证书 |
| `JOYINSIDE_KV_DEV_PRIVATE_KEY` | `private_key` | 设备私钥 |
| `JOYINSIDE_KV_CONFIG_REQUEST_URL` | `config_url` | 配置请求地址 |
| `JOYINSIDE_KV_AI_CONFIG_STR` | `ai_config_str` | AI 配置串 |
| `JOYINSIDE_KV_ACCESS_POINT_URL` | `access_url` | 接入点地址 |
| `JOYINSDIE_KV_USER_ID` | `uid` | 用户 ID |
| `JOYINSIDE_KV_MCU_OTA_PARAMS` | `fw_ota` | MCU OTA 参数 |
| `JOYINSDIE_KV_RMS_FUNC_TYPE` | `func_type` | RMS 功能类型 |
| `JOYINSDIE_KV_RMS_PARAM1/2/3` | `param1/2/3` | RMS 参数 |

### 6.3 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int get_info_by_key(char *key, char *buf, int len)` | 按 key 读取配置到缓冲区 | 读取长度；失败返回负值 |
| `int set_info_by_key(char *key, char *buf, int len)` | 按 key 写入配置 | `0` 成功 |
| `info_status_t devinfo_check(void)` | 检查设备信息完整性 | `info_status_t` |

信息状态枚举 `info_status_t`：

| 枚举值 | 说明 |
| --- | --- |
| `JOYINSIDE_INFO_STATE_SUCCESS` | 信息完整 |
| `JOYINSIDE_INFO_STATE_NOT_DID` | 缺少 DID |
| `JOYINSIDE_INFO_STATE_NOT_WIFI` | 缺少 WiFi 信息 |
| `JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO` | 缺少 JoyInside 信息 |
| `JOYINSIDE_INFO_STATE_NOT_XIOT_PID` | 缺少 XIoT PID |
| `JOYINSIDE_INFO_STATE_NOT_XIOT_INFO` | 缺少 XIoT 信息 |
| `JOYINSIDE_INFO_STATE_NOT_BOTID` | 缺少 BOTID |
| `JOYINSIDE_INFO_STATE_UNKONW` | `0xFF` 未知 |

### 6.4 使用示例

```c
#include "dev_info.h"

void save_and_check(void)
{
    char vol[8] = "70";
    set_info_by_key(JOYINSIDE_KV_DEV_VOL, vol, sizeof(vol));

    char buf[64] = {0};
    if (get_info_by_key(JOYINSIDE_KV_SSID, buf, sizeof(buf)) > 0) {
        joyinside_log_info("ssid=%s", buf);
    }

    info_status_t st = devinfo_check();
    if (st != JOYINSIDE_INFO_STATE_SUCCESS) {
        joyinside_log_warn("device info incomplete: %d", st);
    }
}
```

### 6.5 注意事项

- KV 存储基于 NVS，写入有寿命限制，避免高频写入。
- `devinfo_check()` 返回非 `SUCCESS` 时应进入配网流程。
- key 字符串区分大小写，`accessKeyID`/`accessKeySecert` 等大小写需严格一致。

---

## 7. hardware —— 板级抽象

### 7.1 模块说明

`hardware/board.c` 提供板级抽象层，统一管理音频输入/输出设备、音量映射与使能控制。可选组件包括按键（`botton.c`，`CONFIG_VENDOR_DEMO`）与 NV3002B LCD（`lcd_nv3002b.c`，`CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE`）。

### 7.2 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `void *get_board_instance(void)` | 获取板级实例 | 实例指针 |
| `void *board_get_output_dev(void)` | 获取输出设备句柄 | 设备指针 |
| `void *board_get_input_dev(void)` | 获取输入设备句柄 | 设备指针 |
| `int board_init(void)` | 初始化板级（编解码器、I2S、GPIO） | `0` 成功 |
| `void board_finish(void)` | 释放板级资源 | 无 |
| `int board_start(void)` | 启动板级数据流 | `0` 成功 |
| `int board_set_output_volume(int vol)` | 设置输出音量 | `0` 成功 |
| `int board_get_output_volume(void)` | 获取输出音量 | 音量值 |
| `void board_enable(bool enable)` | 使能/关闭板级 | 无 |
| `void board_enable_input(bool enable)` | 使能/关闭输入通道 | 无 |
| `void board_enable_output(bool enable)` | 使能/关闭输出通道 | 无 |
| `bool board_is_enable(void)` | 查询板级使能状态 | 使能返回 `true` |
| `bool board_input_is_enable(void)` | 查询输入使能状态 | 使能返回 `true` |
| `bool board_output_is_enable(void)` | 查询输出使能状态 | 使能返回 `true` |
| `int board_input_data(uint8_t *data, int len)` | 写入输入数据（录音） | 写入长度 |
| `int board_output_data(uint8_t *data, int len)` | 写入输出数据（播放） | 写入长度 |
| `int board_input_set_gain(float gain)` | 设置输入增益（dB） | `0` 成功 |
| `float board_input_get_gain(void)` | 获取输入增益 | 增益（dB） |
| `int board_output_set_volume_map(volume_map_params_t *params)` | 设置音量映射曲线 | `0` 成功 |

音量映射类型 `voleme_map_type_t`：`DEFAULT`（默认线性）、`LOGARITHMIC_FUNCTION`（对数）、`CUSTOM`（自定义）。

### 7.3 使用示例

```c
#include "board.h"

void board_demo(void)
{
    board_init();
    board_start();

    /* 设置输入增益 29.5 dB */
    board_input_set_gain(29.5f);

    /* 设置音量映射为对数曲线 */
    volume_map_params_t params = {
        .type = LOGARITHMIC_FUNCTION,
    };
    board_output_set_volume_map(&params);

    board_set_output_volume(80);
    board_enable_output(true);
}
```

### 7.4 注意事项

- `board_init()` 必须在 `audio_init()` 之前调用。
- 输入增益默认 `29.5` dB（`BOARD_INPUT_DEFAULT_GAIN`），过高会导致削波。
- 音量映射类型枚举名拼写为 `voleme_map_type_t`（历史遗留拼写），使用时注意。

---

## 8. audio —— 音频子系统

### 8.1 模块说明

`audio/` 包含音频初始化与播放控制（`audio.c`）、上行音频 UDP 镜像（`udp_sender.c`）、双路 PCM 混音（`audio_player/pcm_mixer2`）以及平台无关播放器（`voice_player/`）。

`voice_player` 通过 `vp_osal_t` 注入平台能力，实现**平台无关**的提示音/PCM/在线 MP3 播放，支持混音、变速与弹性缓冲。

### 8.2 API 列表（audio.c）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int audio_init(int run_level)` | 初始化音频子系统 | `0` 成功 |
| `void audio_finish(void)` | 释放音频资源 | 无 |
| `bool app_audio_play_prompt_wav(const char *uri)` | 播放提示音 WAV | 成功返回 `true` |
| `bool app_audio_play(uint8_t *bin, int len)` | 播放二进制音频 | 成功返回 `true` |
| `bool app_audio_play_mp3(const char *uri)` | 播放 MP3 文件 | 成功返回 `true` |
| `bool app_audio_stop_mp3(void)` | 停止 MP3 播放 | 成功返回 `true` |
| `audio_play_state_t app_audio_mp3_state(void)` | 查询 MP3 播放状态 | 播放状态枚举 |
| `void app_audio_pcm_out_reset(void)` | 复位 PCM 输出 | 无 |
| `void app_audio_play_reset(void)` | 复位播放 | 无 |
| `void app_audio_record_reset(void)` | 复位录音 | 无 |
| `bool app_audio_promppt_playing_get(void)` | 查询提示音是否播放中 | 播放中返回 `true` |
| `void app_audio_mp3_feed(uint8_t *data, int len)` | 向 MP3 解码器喂数据 | 无 |

### 8.3 API 列表（voice_player）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `voice_player_t *voice_player_create(vp_osal_t *osal, voice_player_cfg_t *cfg)` | 创建播放器实例 | 实例指针 |
| `void voice_player_destroy(voice_player_t *vp)` | 销毁播放器 | 无 |
| `void voice_player_set_event_cb(vp, cb, user)` | 设置事件回调 | 无 |
| `int voice_player_play_prompt(vp, data, len, interrupt)` | 播放提示音 | `0` 成功 |
| `int voice_player_pcm_begin(vp, in_rate, in_channels, in_bits)` | 开始 PCM 流播放 | `0` 成功 |
| `int voice_player_pcm_push(vp, data, len)` | 推送 PCM 数据 | `0` 成功 |
| `int voice_player_pcm_end(vp)` | 结束 PCM 流播放 | `0` 成功 |
| `int voice_player_play_online_mp3(vp, url, as_background)` | 播放在线 MP3 | `0` 成功 |
| `int voice_player_stop_prompt(vp)` | 停止提示音 | `0` 成功 |
| `int voice_player_stop_pcm(vp)` | 停止 PCM | `0` 成功 |
| `int voice_player_stop_mp3(vp)` | 停止 MP3 | `0` 成功 |
| `int voice_player_stop_all(vp)` | 停止全部播放 | `0` 成功 |
| `int voice_player_set_speed_mode(vp, mode)` | 设置变速模式（AUTO/MANUAL） | `0` 成功 |
| `int voice_player_set_speed(vp, q16)` | 设置播放速度（Q16） | `0` 成功 |
| `int voice_player_get_speed(vp)` | 获取播放速度 | Q16 速度值 |
| `voice_player_status_t voice_player_get_status(vp)` | 获取播放器状态 | 状态结构 |

事件类型 `vp_event_t`：`PROMPT_DONE`、`PCM_DONE`、`MP3_DONE`、`ALL_STOPPED`。

提示音策略 `vp_prompt_policy_t`：`STOP_PCM`（停止 PCM 后播放）、`MIX_PCM`（与 PCM 混音播放）。

### 8.4 API 列表（udp_sender）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int udp_sender_open(void)` | 打开默认 UDP 发送通道 | `0` 成功 |
| `int udp_sender_open_to(const char *ip, int port)` | 打开指定目标 UDP 通道 | `0` 成功 |
| `int udp_sender_send(uint8_t *data, int len)` | 发送音频数据 | 发送长度 |
| `void udp_sender_close(void)` | 关闭通道 | 无 |

### 8.5 使用示例

```c
#include "audio.h"
#include "voice_player.h"
#include "vp_osal_default.h"

/* 播放提示音 */
void play_prompt_demo(void)
{
    audio_init(0);
    app_audio_play_prompt_wav("/v/prompt.wav");
}

/* 使用 voice_player 播放在线 MP3 */
void online_mp3_demo(void)
{
    vp_osal_t *osal = vp_osal_default_get();
    voice_player_cfg_t cfg = {
        .sample_rate = 16000,
        .channels = 1,
        .mix_bg_gain_pct = 100,
        .fg_gain_pct = 100,
        .prompt_policy = VP_PROMPT_POLICY_STOP_PCM,
    };
    voice_player_t *vp = voice_player_create(osal, &cfg);
    voice_player_play_online_mp3(vp, "http://example.com/a.mp3", false);
}
```

### 8.6 注意事项

- `audio_init()` 必须在 `board_init()` 之后调用。
- `vp_malloc_internal()` 用于分配内部 RAM，可避免 EXCCAUSE=0x07 Cache error，DMA 相关内存应使用该接口。
- `vp_osal_default_get()` 返回的 OSAL 中 **sink 为空**，需自行设置 `vp_sink_ops_t`。
- 提示音策略 `MIX_PCM` 会与 PCM 流混音，需确保混音器已正确配置增益。
- `udp_sender` 用于上行音频镜像调试，量产环境应评估是否启用。

---

## 9. joyinside —— JoyInside AI 云连接

### 9.1 模块说明

`joyinside/` 实现与 JoyInside AI 云的 WebSocket 长连接、鉴权与对话控制，包含：

- `joyinside.c`：云连接主逻辑、对话开始/结束/打断。
- `joyinside_book.c`：有声书播放控制。
- `audio_message.c`：音频消息编解码。
- `ws_params.c`：WebSocket 握手参数构造。
- `hmac_signature.c` / `joyinside_hmac.c`：HMAC 签名与鉴权。
- `jwt.c`：JWT 令牌生成。
- `base64.c`：Base64 编解码。

### 9.2 API 列表（joyinside_book）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int joyinside_book_init(void)` | 初始化有声书模块 | `0` 成功 |
| `int joyinside_book_play(const char *book_id)` | 播放指定有声书 | `0` 成功 |
| `int joyinside_book_stop(void)` | 停止有声书播放 | `0` 成功 |

### 9.3 API 列表（base64 / jwt / hmac）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int base64_encode(const uint8_t *in, int in_len, char *out, int out_len)` | Base64 编码 | 编码长度 |
| `int base64_decode(const char *in, uint8_t *out, int out_len)` | Base64 解码 | 解码长度 |
| `int jwt_generate(char *out, int out_len, ...)` | 生成 JWT 令牌 | `0` 成功 |
| `int hmac_sha256(const uint8_t *key, int key_len, const uint8_t *data, int data_len, uint8_t *out)` | HMAC-SHA256 计算 | `0` 成功 |

### 9.4 使用示例

```c
#include "joyinside.h"
#include "joyinside_book.h"

void cloud_demo(void)
{
    /* 云连接由事件驱动，连接成功后触发 AI_CLOUD_CONNECTED */
    joyinside_event_send(JOYINSIDE_EVENT_CONNECT_CLOUD, NULL, 0);

    /* 播放有声书 */
    joyinside_book_init();
    joyinside_book_play("book_12345");
}
```

### 9.5 注意事项

- 云连接依赖有效的时间戳（NTP 已同步）与设备证书，否则鉴权会失败。
- 对话过程中收到 `JOYINSIDE_EVENT_AI_CLOUD_CHAT_INTERRUPT` 需立即停止本地播放。
- `ws_connect.c` 在 `CMakeLists.txt` 中已注释，当前未参与编译。

---

## 10. xiot_cloud —— XIoT 物模型云

### 10.1 模块说明

`xiot_cloud/` 实现 XIoT 物模型云连接与消息处理，包含云连接主逻辑（`cloud.c`）、公共配置拉取（`public_config.c`）、时间戳计算（`timestamp_calc.c`）、OTA 消息（`ota_message.c`）、资源下载（`resource_download.c`）、颜色/灯效请求（`color_request.c`）与模块规格（`module_spec.c`）。

### 10.2 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int request_public_config(void)` | 拉取公共配置 | `0` 成功 |
| `int request_botid(void)` | 请求 BOTID | `0` 成功 |
| `int xiot_cloud_init(void)` | 初始化 XIoT 云连接 | `0` 成功 |
| `int xiot_cloud_start(void)` | 启动云连接 | `0` 成功 |
| `int xiot_cloud_stop(void)` | 停止云连接 | `0` 成功 |
| `int ota_message_handle(const char *json)` | 处理 OTA 消息 | `0` 成功 |
| `int resource_download(const char *url, const char *path)` | 下载资源文件 | `0` 成功 |

### 10.3 使用示例

```c
#include "cloud.h"
#include "public_config.h"

void xiot_demo(void)
{
    /* 网络就绪后拉取公共配置 */
    request_public_config();

    /* 启动云连接 */
    xiot_cloud_init();
    xiot_cloud_start();
}
```

### 10.4 注意事项

- `request_public_config()` 与 `request_botid()` 在 `main.c` 的 `read_init_info()` 中被调用。
- XIoT 云与 AI 云为两条独立连接，各自有独立的连接/断开事件。
- 依赖外部组件 `xcp_client` 与 `cJSON`。

---

## 11. uart_protocol —— 串口协议与 MCU 交互

### 11.1 模块说明

`uart_protocol/` 实现与 MCU 的串口通信协议，包含收发处理（`uart_handler.c`）、协议编解码（`protocol.c`）、物模型协议（`spec_protocol.c`）、XMODEM OTA（`xmodem_ota.c`）与串口工厂（`Factory/uart_factory.c`）。协议格式定义在 `joyinside_format.h`。

### 11.2 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int uart_init(void)` | 初始化串口 | `0` 成功 |
| `void uart_handler(void *arg)` | 串口接收处理任务 | 无 |
| `int protocol_write_model_status(int status)` | 上报物模型状态 | `0` 成功 |
| `int protocol_write_talk_status(bool talking)` | 上报对话状态 | `0` 成功 |
| `int xmodem_ota_start(const char *url)` | 启动 XMODEM OTA 升级 | `0` 成功 |
| `int uart_factory_init(void)` | 初始化串口工厂 | `0` 成功 |
| `int uart_factory_send(int id, uint8_t *data, int len)` | 通过指定串口发送数据 | 发送长度 |

### 11.3 使用示例

```c
#include "uart_handler.h"
#include "protocol.h"

void uart_demo(void)
{
    uart_init();

    /* 上报物模型状态（由 system_status_set 内部调用） */
    protocol_write_model_status(JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED);

    /* 上报对话状态 */
    protocol_write_talk_status(true);
}
```

### 11.4 注意事项

- 串口协议用于与 MCU 交互（如灯效、按键、OTA），需与 MCU 固件协议版本匹配。
- `uart_factory` 支持多串口实例管理，通过 `id` 区分。
- XMODEM OTA 用于 MCU 固件升级，参数存于 KV `fw_ota`。

---

## 12. prox_wakeup —— 就近唤醒

### 12.1 模块说明

`prox_wakeup/` 实现多设备场景下的**就近唤醒**：通过 UDP 广播交换唤醒信息，由 RMS 能量决定哪台设备响应唤醒，避免多台设备同时应答。

- `udp/prox_wakeup_udp.c`：UDP 广播收发。
- `udp/prox_wakeup_udp_dev.c`：设备侧 UDP 处理。
- `mic/prox_wakeup_mic.c`：麦克风唤醒能量检测。
- `rms_config/rms_config.c`：RMS 阈值配置。

### 12.2 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int prox_wakeup_udp_init(void)` | 初始化 UDP 就近唤醒 | `0` 成功 |
| `int prox_wakeup_udp_send(uint8_t *data, int len)` | 广播唤醒信息 | 发送长度 |
| `int prox_wakeup_mic_init(void)` | 初始化麦克风唤醒检测 | `0` 成功 |
| `float prox_wakeup_mic_rms(void)` | 获取当前 RMS 能量 | RMS 值 |
| `int rms_config_init(void)` | 初始化 RMS 阈值配置 | `0` 成功 |
| `int rms_config_get(int *out)` | 获取 RMS 阈值 | `0` 成功 |
| `int rms_config_set(int value)` | 设置 RMS 阈值（持久化） | `0` 成功 |

### 12.3 使用示例

```c
#include "prox_wakeup_udp.h"
#include "rms_config.h"

void prox_wakeup_demo(void)
{
    rms_config_init();
    prox_wakeup_udp_init();

    /* 唤醒词触发后广播本机 RMS，由云/仲裁决定是否响应 */
    float rms = prox_wakeup_mic_rms();
    prox_wakeup_udp_send((uint8_t *)&rms, sizeof(rms));
}
```

### 12.4 注意事项

- 就近唤醒需多台设备处于同一局域网，UDP 广播可能被路由器隔离。
- RMS 阈值可通过 KV（`mic_r`）持久化，需与设备麦克风灵敏度匹配。
- 就近唤醒开关由 `voice_wakeup_nearby_set()` 控制。

---

## 13. scheduler —— 定时任务调度

### 13.1 模块说明

`scheduler/` 提供设备级定时器（`device_timer.c`）与定时任务调度器（`timer_scheduler.c`），用于周期任务与延时任务管理。

### 13.2 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int device_timer_init(void)` | 初始化设备定时器 | `0` 成功 |
| `int device_timer_start(int id, int period_ms, void (*cb)(void *), void *arg)` | 启动周期定时器 | `0` 成功 |
| `int device_timer_stop(int id)` | 停止定时器 | `0` 成功 |
| `int timer_scheduler_init(void)` | 初始化定时任务调度器 | `0` 成功 |
| `int timer_scheduler_add(int delay_ms, void (*cb)(void *), void *arg)` | 添加延时任务 | 任务 ID |

### 13.3 使用示例

```c
#include "device_timer.h"

static void on_timer(void *arg)
{
    joyinside_log_info("timer fired");
}

void timer_demo(void)
{
    device_timer_init();
    device_timer_start(1, 5000, on_timer, NULL);  /* 每 5s 触发一次 */
}
```

### 13.4 注意事项

- 定时器回调在定时器任务上下文中执行，应避免长时间阻塞。
- 定时任务配置持久化于 KV `timer_blob`。

---

## 14. recorder —— UDP 录音调试

### 14.1 模块说明

`recorder/udp_recorder.c` 提供录音数据的 UDP 上传能力，用于开发阶段抓取设备录音数据进行分析。

### 14.2 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int udp_recorder_init(const char *ip, int port)` | 初始化录音 UDP 上传 | `0` 成功 |
| `int udp_recorder_send(uint8_t *data, int len)` | 发送录音数据 | 发送长度 |
| `void udp_recorder_deinit(void)` | 关闭录音上传 | 无 |

### 14.3 使用示例

```c
#include "udp_recorder.h"

void recorder_demo(void)
{
    udp_recorder_init("192.168.1.100", 8000);
    /* 在录音回调中调用 udp_recorder_send(data, len) */
}
```

### 14.4 注意事项

- 该模块**仅用于调试**，量产固件应关闭以避免带宽与隐私问题。
- 需保证目标 IP 与设备处于同一网络。

---

## 15. cron_alarm —— 定时闹钟

### 15.1 模块说明

`cron_alarm.c/h` 基于 `esp_cron` 组件实现闹钟任务管理，支持增删改查、使能控制、播放模式选择与持久化。

### 15.2 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int cron_alarm_init(void)` | 初始化闹钟模块 | `0` 成功 |
| `void cron_alarm_deinit(void)` | 反初始化 | 无 |
| `char *alarm_job_get_schedule(int index)` | 获取指定闹钟的 cron 表达式 | 表达式字符串 |
| `bool alarm_job_get_enable(int index)` | 获取闹钟使能状态 | 使能返回 `true` |
| `char *alarm_job_get_text(int index)` | 获取闹钟文本 | 文本字符串 |
| `bool alarm_job_get_used(int index)` | 获取闹钟是否已使用 | 已用返回 `true` |
| `int alarm_job_get_mode(int index)` | 获取闹钟模式 | 模式值 |
| `int alarm_job_get_play_mode(int index)` | 获取播放模式 | 播放模式值 |
| `void alarm_play_stop(void)` | 停止闹钟播放 | 无 |
| `int cron_alarm_job_modify(int index, const char *schedule, bool enable, bool used, int play_mode, int alarm_mode, int text_len, const char *alarm_text)` | 修改闹钟任务 | `0` 成功 |
| `int cron_alarm_file_remove_all(void)` | 清除全部闹钟 | `0` 成功 |

### 15.3 使用示例

```c
#include "cron_alarm.h"

void alarm_demo(void)
{
    cron_alarm_init();

    /* 设置每天 07:30 的闹钟 */
    cron_alarm_job_modify(0, "30 7 * * *", true, true, 0, 0,
                          strlen("起床"), "起床");

    /* 查询使能状态 */
    if (alarm_job_get_enable(0)) {
        joyinside_log_info("alarm 0 enabled");
    }

    /* 停止播放 */
    alarm_play_stop();
}
```

### 15.4 注意事项

- 闹钟依赖 NTP 同步的绝对时间，未同步时不应触发。
- cron 表达式格式为标准 5 段式（分 时 日 月 周）。
- 闹钟配置持久化，`cron_alarm_file_remove_all()` 会清空全部闹钟。

---

## 16. mp3_stream —— MP3 流式解析

### 16.1 模块说明

`mp3_stream.c/h` 实现 MP3 流的增量解析：帧同步、ID3 标签跳过、VBR 头（Xing/VBRI）解析，并通过回调输出帧信息。缓冲区大小 `MP3_ACC_BUF_SIZE = 32 * 1024`。

### 16.2 数据结构

```c
typedef enum {
    MP3_VBR_NONE,   // 非 VBR
    MP3_VBR_XING,   // Xing 头
    MP3_VBR_VBRI,   // VBRI 头
} mp3_vbr_type_t;

typedef struct {
    uint8_t *buf;
    int len;
    bool synced;
    bool vbr_checked;
    bool id3_skipped;
} mp3_stream_t;
```

### 16.3 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int mp3_stream_init(mp3_stream_t *s)` | 初始化解析器 | `0` 成功 |
| `void mp3_stream_deinit(mp3_stream_t *s)` | 释放解析器 | 无 |
| `void mp3_stream_reset(mp3_stream_t *s)` | 复位解析状态 | 无 |
| `int mp3_stream_feed(mp3_stream_t *s, uint8_t *data, int len, mp3_frame_cb frame_cb, mp3_vbr_cb vbr_cb, void *user)` | 喂入数据并解析 | 消费字节数 |

### 16.4 使用示例

```c
#include "mp3_stream.h"

static void on_frame(mp3_frame_info_t *info, void *user)
{
    joyinside_log_info("frame: %d Hz, %d kbps",
                       info->sample_rate, info->bitrate);
}

void mp3_demo(void)
{
    mp3_stream_t s;
    mp3_stream_init(&s);
    mp3_stream_feed(&s, data, len, on_frame, NULL, NULL);
    mp3_stream_deinit(&s);
}
```

### 16.5 注意事项

- 解析器为**增量式**，可多次 `feed` 拼接不完整数据。
- 回调在 `feed` 调用栈内同步执行，回调中不可重入调用 `feed`。
- 缓冲区固定 32KB，超大 ID3 标签可能被截断。

---

## 17. task_monitor —— 任务监控

### 17.1 模块说明

`task_monitor.c/h` 提供运行时任务统计能力：任务栈水位、CPU 占用、核心绑定，以及 LWIP socket 占用统计，用于排查栈溢出与 fd 泄漏。

### 17.2 数据结构

```c
typedef struct {
    char name[TASK_NAME_LEN];
    int core_id;              // 运行核心（-1 表示未固定）
    UBaseType_t priority;     // 优先级
    size_t stack_total;       // 总堆栈（字节）
    size_t stack_used;        // 已使用堆栈（字节）
    size_t stack_watermark;   // 剩余水位（字节）
    float cpu_usage;          // CPU 使用率（%）
} task_info_t;
```

### 17.3 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `esp_err_t get_tasks_info(task_info_t *info_array, size_t *num_tasks)` | 获取任务信息数组 | `ESP_OK` 成功；`ESP_ERR_NOT_SUPPORTED` 功能未开；`ESP_ERR_INVALID_SIZE` 数组太小 |
| `void print_tasks_info(void)` | 打印任务详情（类似 `top`） | 无 |
| `void print_socket_info(void)` | 打印 LWIP socket 占用与 fd 列表 | 无 |

### 17.4 使用示例

```c
#include "task_monitor.h"

void monitor_demo(void)
{
    task_info_t infos[32];
    size_t num = 32;
    if (get_tasks_info(infos, &num) == ESP_OK) {
        for (size_t i = 0; i < num; i++) {
            joyinside_log_info("%s: stack_watermark=%u, cpu=%.1f%%",
                               infos[i].name,
                               (unsigned)infos[i].stack_watermark,
                               infos[i].cpu_usage);
        }
    }

    print_socket_info();  /* 观察 socket 是否单调增长 */
}
```

### 17.5 注意事项

- `stack_watermark` 为**剩余**水位，数值越小越危险，需重点关注。
- `print_socket_info()` 需连续多次调用对比，判断是否存在 fd 泄漏。
- 该功能依赖 `CONFIG_FREERTOS_USE_TRACE_FACILITY` 与 `CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS`，未开启时返回 `ESP_ERR_NOT_SUPPORTED`。

---

## 附录 A：初始化顺序

`app_main()` 中的初始化顺序（不可随意调整）：

```text
1.  _global 分配（全局状态）
2.  joyinside_kv_init()          KV 存储
3.  flash_mount_init()           SPIFFS 挂载（/v, /mcu）
4.  joyinside_event_init()       事件总线
5.  uart_init() / uart_handler() 串口
6.  joyinside_timer_init()       定时器
7.  read_init_info()             读取配置（含 request_public_config / request_botid）
8.  board_init()                 板级
9.  audio_init()                 音频
10. wifi_manager_init()          WiFi
11. device_timer_init()          设备定时器
12. cron_alarm_init()            闹钟
13. joyinside_book_init()        有声书
14. set_default_vol()            默认音量
15. 注册事件处理表 events[]
16. sys_monitor_task 创建        系统监控（128K 栈，PSRAM）
17. joyinside_event_run()        进入事件循环（不返回）
```

## 附录 B：事件 ID 速查

见 [§3.2 事件 ID 速查](#32-事件-id-速查)。

## 附录 C：KV key 速查

见 [§6.2 KV key 速查](#62-kv-key-速查)。
见 [§6.2 KV key 速查](#62-kv-key-速查)。