# Main 应用层接口 API 使用说明

> [English](en/main.md) | 简体中文

本文档汇总 `main/` 目录下**全部模块**的接口 API 说明与使用示例，供应用层开发与二次开发时查阅。文中函数签名逐字取自 `main/**/*.h`（无头文件的模块取自 `.c` 定义），固件版本对应 `main/version.h` 的 `FIRM_VERSION = "1.7.19"`。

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
├── ble.c                        # [配网] BLE 配网服务（无独立头文件）
│   └── 启动/停止 BLE、配网回调保存配置
├── ntp.c                        # [网络] NTP 时间同步（无独立头文件）
│   └── 阿里云 NTP 周期同步、时区设置、同步成功事件
├── cron_alarm.c/h               # [功能] 定时闹钟
│   └── 闹钟任务的增删改查、播放控制、SPIFFS 持久化
├── mp3_stream.c/h               # [工具] MP3 流式解析
│   └── 帧同步、ID3 跳过、VBR 头解析、帧回调
├── task_monitor.c/h             # [工具] 任务监控
│   └── 任务栈水位/CPU 占用统计、socket 泄漏排查
├── lat_probe.c/h                # [调试] 端到端时延探针（§19）
│   └── 唤醒→开麦(W)、闭嘴→ASR 终态(X)、终态→首包 TTS(Y) 打点
├── version.h                    # [配置] 固件版本宏
│   └── FIRM_VERSION / HW_OEM / HW_VERSION
├── opus_encodec_decodec.c/h     # [音频] Opus 编解码封装（当前未参与编译）
├── voice_exit_0_16k.h           # [资源] 退出提示音 16kHz PCM 数组
├── audio/                       # [音频] 音频初始化与播放
│   ├── audio.c/h                # 音频子系统初始化、提示音/MP3 播放
│   └── udp_sender.c/h           # 上行音频 UDP 镜像发送（默认 127.0.0.1:5004）
├── dev_info/                    # [配置] 设备信息 KV 存储
│   ├── dev_info.c/h             # KV key 宏定义、读写接口、信息完整性检查
│   └── dev_config.h             # 公共配置请求默认 URL
├── hardware/                    # [硬件] 板级抽象
│   ├── board.c/h                # 板级初始化、输入/输出设备、音量映射
│   ├── botton.c                 # 按键（CONFIG_VENDOR_DEMO）
│   └── lcd_nv3002b.c/h          # NV3002B LCD（CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE）
├── joyinside/                   # [云] JoyInside AI 云连接
│   ├── joyinside.c/h            # 云连接主逻辑、对话控制
│   ├── joyinside_book.c/h       # 有声书播放控制
│   ├── audio_message.c/h        # 音频消息编解码
│   ├── ws_params.c/h            # WebSocket 鉴权参数构造
│   ├── hmac_signature.c/h       # HMAC 签名
│   ├── joyinside_hmac.c/h       # HMAC-SHA256 / MD5 / hex 工具
│   ├── jwt.c/h                  # JWT 令牌生成
│   ├── base64.c/h               # Base64 编解码
│   ├── get_params.c             # BOTID 等参数请求（无头文件）
│   └── params.h                 # 仅占位说明（产品凭据已移除）
├── ota/                         # [升级] 模组自身 OTA（§18）
│   └── ota.c/h                  # 下载、写分区、MD5 校验、重启
├── prox_wakeup/                 # [唤醒] 就近唤醒
│   ├── udp/                     # UDP 组播唤醒（prox_wakeup_udp / _dev）
│   ├── mic/                     # 麦克风 RMS 唤醒（prox_wakeup_mic）
│   ├── rms_config/              # RMS 阈值配置（rms_config）
│   └── ble/                     # BLE 就近唤醒（未参与编译，见下）
├── recorder/                    # [录音] UDP 录音调试
│   └── udp_recorder.c/h         # 录音数据 UDP 上传（未参与编译，见下）
├── scheduler/                   # [调度] 定时任务调度
│   ├── device_timer.c/h         # 设备级定时器（云端 24 定时 + 1 倒计时）
│   ├── timer_scheduler.c/h      # 单次任务调度器
│   └── utlist.h                 # 链表宏（uthash 子集）
├── uart_protocol/               # [通信] 串口协议与 MCU 交互
│   ├── uart_handler.c/h         # 串口收发与帧处理
│   ├── protocol.c/h             # 命令字与协议收发
│   ├── spec_protocol.c/h        # 物模型（spec）协议
│   ├── xmodem_ota.c/h           # MCU 透传升级（XMODEM）
│   ├── joyinside_format.h       # 数据类型枚举与结果码
│   ├── joyinside_common.h       # 大端读写/打包宏
│   └── Factory/uart_factory.c/h # 产测指令处理
└── xiot_cloud/                  # [云] XIoT 物模型云
    ├── cloud.c/h                # 云连接主逻辑、物模型读写
    ├── color_request.c/h        # 颜色/灯效请求（网关密钥已移除）
    ├── public_config.c          # 公共配置/证书/BOTID 拉取（无头文件）
    ├── timestamp_calc.c/h       # 时间戳计算
    ├── ota_message.c/h          # OTA 事件上报
    ├── resource_download.c/h    # 资源下载
    ├── module_spec.c/h          # 服务/属性模型
    └── object_model.h           # siid/piid 枚举定义
```

**未参与编译的文件**（以 `main/CMakeLists.txt` 的 `SRCS` 为准）：

| 文件 | 状态 | 说明 |
| --- | --- | --- |
| `main/opus_encodec_decodec.c` | 被注释（`#"opus_encodec_decodec.c"`） | 头文件仍被 `audio.c` 包含，但实现不参与编译；Opus 上行编解码当前不可用 |
| `main/recorder/udp_recorder.c` | 未列入 `SRCS` | 仅保留源码与头文件，UDP 录音旁路未被构建（`docs/debug-tools.md` 描述的录音 tap 需自行加入 `SRCS` 后生效） |
| `main/prox_wakeup/ble/*` | 未列入 `SRCS` | BLE 就近唤醒未被构建，实际生效的是 `prox_wakeup/udp` + `prox_wakeup/mic` 通道；`prox_wakeup_ble.h` 中的 `PROX_WAKEUP_DET_WINDOW_MS` 等符号不会进入固件 |

> `main/audio/audio_player/`（`pcm_mixer2`）与 `main/audio/voice_player/`（`voice_player`/`vp_*`）在 v1.7.19 中**已不存在**：混音与播放能力由组件 `audio_processor`、`esp_ae_eq`、`elastic_pcm_buffer` 与 `main/audio/audio.c` 直接承担。旧文档中的这两个目录与对应 API 均为历史遗留，请勿再引用。

各模块对应的章节与依赖关系：

```text
main/
├── main.c               ──▶ §1  main ─────────依赖──▶ 全部模块
├── joyinside_global.c/h ──▶ §2  joyinside_global ─依赖──▶ dev_info / uart_protocol / hardware / lat_probe
├── state.h              ──▶ §3  state（事件 ID）
├── ble.c                ──▶ §4  ble ──────────依赖──▶ dev_info / nimble_app
├── ntp.c                ──▶ §5  ntp ──────────依赖──▶ joyinside_util(事件)
├── dev_info/            ──▶ §6  dev_info ─────依赖──▶ joyinside_util(KV)
├── hardware/            ──▶ §7  hardware ─────依赖──▶ esp_codec_dev / esp_lcd
├── audio/               ──▶ §8  audio ────────依赖──▶ hardware / audio_processor / mp3_stream
├── joyinside/           ──▶ §9  joyinside ────依赖──▶ xcp_client / cJSON / lat_probe
├── xiot_cloud/          ──▶ §10 xiot_cloud ───依赖──▶ xcp_client / cJSON / scheduler / ota
├── uart_protocol/       ──▶ §11 uart_protocol ─依赖──▶ xmodem / xiot_protocol
├── prox_wakeup/         ──▶ §12 prox_wakeup ──依赖──▶ audio / wifi_manager
├── scheduler/           ──▶ §13 scheduler ────依赖──▶ joyinside_util(NVS)
├── recorder/            ──▶ §14 recorder（调试用，未编译）
├── cron_alarm.c/h       ──▶ §15 cron_alarm ───依赖──▶ esp_cron / audio / SPIFFS
├── mp3_stream.c/h       ──▶ §16 mp3_stream（纯解析，无外部依赖）
├── task_monitor.c/h     ──▶ §17 task_monitor（纯统计，无外部依赖）
├── ota/                 ──▶ §18 ota ──────────依赖──▶ xcp_client(hal_http_download) / esp_ota_ops
└── lat_probe.c/h        ──▶ §19 lat_probe（纯打点，无外部依赖）
```

> 依赖关系汇总：`main.c` 依赖全部模块；`joyinside_global` 依赖 `dev_info`/`uart_protocol`/`hardware`/`lat_probe`；`audio` 依赖 `hardware`、组件 `audio_processor` 与 `mp3_stream`；`joyinside`/`xiot_cloud` 依赖外部组件 `xcp_client`/`cJSON`；`xiot_cloud` 另需 `scheduler` 与 `ota`；`cron_alarm` 依赖 `esp_cron` 与 SPIFFS（`/v`）；`ota` 依赖 `xcp_client` 的 HTTP 下载与 `esp_ota_ops`；`mp3_stream`/`lat_probe`/`task_monitor` 为无外部依赖的纯工具模块。

---

## 1. main —— 应用主入口与事件循环

### 1.1 模块说明

`main.c` 是整个应用的启动入口与事件中枢，负责：

- **初始化编排**：按固定顺序初始化 KV、文件系统、事件总线、串口、定时器、板级、音频、WiFi、云连接等子系统。
- **事件分发**：通过 `joyinside_event_run()` 循环消费事件总线事件，分发到各业务处理函数。
- **控制台命令**：注册 `version`/`ps`/`log_level`/`wifi`/`reboot`/`reset`/`vol`/`wake_up`/`tts`/`pid` 等调试命令。
- **定时器与监控**：创建 `global_timer` 周期回调与 `sys_monitor_task` 系统监控任务。

关键默认宏（逐字取自 `main/main.c`）：

| 宏 | 默认值 | 说明 |
| --- | --- | --- |
| `DEV_PID` | `0` | 默认产品 PID；`0` 表示未内置，需运行期下发 |
| `APPID` | `""` | 默认应用 ID；开源版本为空 |
| `ACCESSKEY_ID` / `ACCESSKEY_SECRET` | `""` | 默认 AccessKey；开源版本为空 |
| `VENDORID` | `""` | 默认厂商 ID；开源版本为空 |
| `PLAYER_DEFAULT_VOLUME` | `80` | 默认播放音量 |
| `CHAT_TIMEOUT` | `(15*1000)`（毫秒；`CONFIG_VENDOR_XIANGSHAN` 时为 `2*60*1000`） | 对话超时时间 |
| `BOARD_INPUT_DEFAULT_GAIN` | `34.0` | 默认输入增益（dB） |
| `PERSISTENET_DIALOGURE_SEC` | `15` | 连续对话超时（秒） |

> 开源版本**不内置任何产品凭据**：`DEV_PID`/`APPID`/`ACCESSKEY_ID`/`ACCESSKEY_SECRET`/`VENDORID` 全为空，`set_default_product_info()` 检测到为空时只打印提示并等待下发。凭据须通过 UART 命令 `0x0201`（见 [§11](#11-uart_protocol--串口协议与-mcu-交互)）或控制台 `setpid`（见 [§1.4](#14-控制台命令)）写入 NVS。

### 1.2 API 列表

除 `app_main()`、`audio_chat_exit()`、`print_mem()`、`set_default_product_info()` 外，其余均为 `main.c` 文件内 `static` 函数，**不产生对外符号**，下表列出以便理解事件回调的注册与调用关系。

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `void app_main(void)` | 应用入口，完成全部初始化并进入事件循环 | 无 |
| `void audio_chat_exit(int voice_notify)` | 触发对话退出处理（`voice_notify` 为提示音编号，`-1` 表示不播放） | 无 |
| `void print_mem(char *msg)` | 打印当前堆内存使用情况 | 无 |
| `void set_default_product_info(void)` | 写入内置默认产品信息；开源版本为空实现（仅打日志） | 无 |
| `static void read_init_info(void)` | 从 NVS 读取全双工/连续对话/音量/增益/日志等级/运行模式等配置 | 无 |
| `static void wake_up_process(int state, void *arg)` | `JOYINSIDE_WAKEUP_EVENT` 回调，执行唤醒流程 | 无 |
| `static void global_timer(joyinside_timer_t *timer, void *param)` | 全局周期定时器回调（3 s 周期） | 无 |
| `static void sys_monitor_task(void *param)` | 系统监控任务（栈 128K，位于 PSRAM） | 无 |
| `static void chat_timeout(joyinside_timer_t *timer, void *param)` | 对话超时定时器回调 | 无 |

### 1.3 使用示例

```c
#include "esp_log.h"

/* 应用入口由 ESP-IDF 自动调用，无需手动调用 */
void app_main(void)
{
    /* 1.  _global 分配 + memset                              全局状态 */
    /* 2.  cJSON_InitHooks()                                   cJSON 走 PSRAM */
    /* 3.  joyinside_kv_init()                                 NVS */
    /* 4.  flash_mount_init()                                  SPIFFS (/v, /mcu) */
    /* 5.  joyinside_event_init(0)                             事件总线 */
    /* 6.  uart_init() / uart_handler()                        串口 */
    /* 7.  joyinside_timer_init()                              软件定时器 */
    /* 8.  board_init()                                        板级 */
    /* 9.  read_init_info()                                    读取配置 */
    /* 10. board_enable_input()/board_enable_output(false)     输入输出门控 */
    /* 11. audio_init() / wifi_manager_init() / device_timer_init() */
    /* 12. cron_alarm_init() / joyinside_book_init() / set_default_vol() */
    /* 13. global_timer 创建、事件注册、console_repl_start() */
    /* 14. sys_monitor_task 创建（128K 栈，PSRAM） */
    /* 15. while (1) joyinside_event_run();                   事件循环（不返回） */
}

/* 按键唤醒：向事件总线投递唤醒事件，由 main.c 注册的
 * wake_up_process(int state, void *arg) 处理 */
void on_button_wakeup(void)
{
    joyinside_set_event(JOYINSIDE_WAKEUP_EVENT);
}
```

### 1.4 控制台命令

启动后通过 USB Serial JTAG 控制台（提示符 `joyinside>`，命令行上限 512 字节，任务栈 8192）可使用以下命令（逐字取自 `console_register_commands()`）：

| 命令 | 说明 |
| --- | --- |
| `version` | 打印固件版本 |
| `ps` | 打印堆内存与任务列表（`print_mem()` + `print_tasks_info()`） |
| `log_level <level>` | 设置日志等级：`verbose:0 debug:1 info:2 warning:3 error:4`，并写入 NVS `log_l` |
| `ls <path>` / `pwd` | 文件系统浏览 |
| `download <url> <file_path> <file_size> [md5]` | 带长度/MD5 校验的下载 |
| `wget <url> [file_path]` | 简单下载 |
| `rm <file_path> [...]` | 删除文件 |
| `wifi connect <ssid> [password]` / `wifi disconnect` / `wifi status` | WiFi 控制 |
| `reboot` / `reset` | 重启 / 恢复出厂（清配置后重启） |
| `vol [0-100]` | 设置/查询输出音量 |
| `wake_up` | 模拟唤醒词 |
| `tts <text>` | 播放 TTS 文本 |
| `pid` | 打印当前 PID/APPID/AccessKey/VENDORID、feature_version、model_id |
| `setpid <pid> <appid> <accesskey_id> <accesskey_secret> <vendorid> [feature_version] [model_id]` | 写入产品凭据；任一写入失败自动回滚，成功后投递 `JOYINSIDE_EVENT_INFO_CHECK` |

### 1.5 注意事项

- `app_main()` 在完成初始化后进入 `while (1) { joyinside_event_run(); }` 事件循环，**不会返回**。
- 初始化顺序固定：KV → SPIFFS → 事件总线 → UART → 定时器 → 板级 → `read_init_info()` → 音频/WiFi，详见[附录 A](#附录-a初始化顺序)。
- `run_mode == 0` 才初始化音频/WiFi/定时器/闹钟/有声书并启动控制台；`run_mode != 0` 只做 `audio_init(1)` 并置系统状态为 `JOYINSIDE_SYSTEM_STATUES_NOT_WORK`。
- `sys_monitor_task` 栈大小为 128K 且分配在 PSRAM，栈统计相关逻辑需注意栈深度。
- 控制台命令仅在调试固件中可用，量产固件应评估是否裁剪（尤其 `setpid` 会明文写入 AccessKey）。
- `setpid` 与 `pid` 输出会打印 `accesskey_sec` 明文，产线环境需注意串口日志脱敏。
- 修改默认宏（PID/APPID/VENDORID）只应在**私有分支**进行，开源版本禁止硬编码真实凭据。

---

## 2. joyinside_global —— 全局状态与配置

### 2.1 模块说明

`joyinside_global` 维护整个应用的**全局单例状态** `_global`，是所有模块共享的状态中心：

- **系统状态机** `system_status_t`：描述从等待串口信息到云连接完成的完整流程。
- **对话状态**：全双工、连续对话、对话中标志、麦克风采集标志。
- **开关配置**：音频/麦克风/扬声器使能、语音唤醒、就近唤醒、TTS 使能。
- **持久化**：需要落盘的配置（全双工、连续对话、TTS/音频/麦克风/扬声器使能、语音唤醒、就近唤醒、DID、证书 token、音量）由对应 setter 经 `set_info_by_key` 写入 KV，重启后由 `read_init_info()` 恢复；对话状态、系统状态、采集标志只在内存中（详见 [§2.5](#25-注意事项)）。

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
| `void joyinside_set_vol(int)` | 设置音量（映射到板级输出音量） | 无 |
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

- 会写 KV 的 setter：`chat_full_duplex_set()`、`chat_persistent_dialogue_set()`、`did_set()`、`cert_token_set()`、`audio_enable_set()`、`mic_enable_set()`、`speaker_enable_set()`、`audio_tts_enable_set()`、`voice_wakeup_set()`、`voice_wakeup_nearby_set()`、`joyinside_set_vol()`。它们都走 `set_info_by_key`，频繁调用会产生 flash 写入，应避免在高频路径中调用。
- **不写 KV 的 setter**：`chat_status_set()` 只更新内存并 `protocol_write_talk_status()` 上报；`system_status_set()` 只更新状态并 `protocol_write_model_status(NULL, 0, NULL)` 上报；`chat_capture_set()` 只改内存标志（并在 `CONFIG_TD_ENABLE_DEBUG_LOG` 下打时延锚点）。
- `system_status_set()` 会联动 `protocol_write_model_status()` 上报物模型状态。
- `chat_status_set()` 会联动 `protocol_write_talk_status()` 上报对话状态。
- `audio_enable_set()`/`mic_enable_set()`/`speaker_enable_set()` 会联动 `board_enable()`/`board_enable_input()`/`board_enable_output()`。
- `joyinside_set_vol()` 内部映射到 `board_set_output_volume()`。
- `did_get()` 采用懒加载 `strdup`，返回的内存由模块管理，**调用方不可 free**。
- `chat_timeout_get/set` 已被 `#if 0` 废弃，请勿使用；连 `JOYINSIDE_KV_CHAT_TIMEOUT` 键也已在 `dev_info.h` 中注释掉。
- `chat_capture_set()` 内部会在 `false → true` 边沿调用 `lat_mark_capture_open()`（`CONFIG_TD_ENABLE_DEBUG_LOG` 开启时），是 [§19](#19-lat_probe--端到端时延探针) 中 W 段唯一的打点入口。
- `joyinside_global.h` 中 `audio_tts_enable_set()`/`audio_tts_enable_get()` **重复声明了两次**，签名一致，属历史遗留，不影响编译。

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

`ble.c` 封装 BLE 配网流程：按 MAC 生成设备名、启动 NimBLE 服务、接收 App 下发的配网信息（server_url/cert_token/ssid/psk/timestamp）并保存到 KV，播放「配网中」提示音后触发停止 BLE 与信息检查事件。

该模块**没有独立头文件**（`ble.h` 不存在），`main.c` 通过文件内 `extern` 声明使用：

```c
extern void ble_stop();
extern void ble_start(unsigned char mac[6], char *did, uint32_t pid, uint16_t model_id, joyinside_timer_t *timer);
```

### 4.2 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `void ble_start(unsigned char mac[6], char *did, uint32_t pid, uint16_t model_id, joyinside_timer_t *timer)` | 启动 BLE 配网：设备名 `JD.IoT.<mac 12 位小写十六进制>`，注册 `ble_config_cb` 回调，`timer` 作为回调 `usr_data`（配网超时定时器） | 无 |
| `void ble_stop()` | 停止 BLE 服务（内部 `nimble_app_stop()`） | 无 |

> 注意 `ble_start()` 的 `pid` 为 `uint32_t`、`model_id` 为 `uint16_t`（不是字符串），第二个参数为 `char *did` 而非 `const char *`；它与旧文档中 `const char *pid` 的写法不兼容。

### 4.3 使用示例

```c
/* 本模块无公共头文件，调用方需自行 extern 声明 */
extern void ble_start(unsigned char mac[6], char *did, uint32_t pid,
                      uint16_t model_id, joyinside_timer_t *timer);

void enter_config_mode(uint8_t *mac)
{
    /* 设备名形如 JD.IoT.a1b2c3d4e5f6 */
    ble_start(mac, did_get(), 0, 0, config_timer);
}

/* 配网回调 ble_config_cb() 内部逻辑（由 NimBLE 组件触发）：
 * 1. server_url 为空时回退 PUBLIC_CONFIG_REQUEST_DEFAULT_URL，写入 config_url
 * 2. cert_token / ssid / psk / timestamp 写入对应 KV，任一写入失败投递 REBOOT
 * 3. 播放 "file://v/d/config_connecting.wav"
 * 4. 投递 JOYINSIDE_EVENT_STOP_BLE 与 JOYINSIDE_EVENT_INFO_CHECK
 * 5. joyinside_timer_free() 释放配网超时定时器
 */
```

### 4.4 注意事项

- BLE 设备名格式为 `JD.IoT.<12 位十六进制 MAC>`，App 端据此识别设备。
- 配网成功后必须调用 `ble_stop()` 释放 BLE 资源，避免与 WiFi 共存冲突；`main.c` 在 `ble_config_timeout()` 与 `INFO_CHECK` 处理路径中都会收敛到 `ble_stop()`。
- 配网信息写入 KV 后需等待 `JOYINSIDE_EVENT_INFO_CHECK` 完成校验再继续后续流程。
- 凭据不由 BLE 下发：APPID/AccessKey/PID 需通过 UART `0x0201` 或控制台 `setpid` 预置。

---

## 5. ntp —— NTP 时间同步

### 5.1 模块说明

`ntp.c` 基于 SNTP 实现时间同步，当前生效的服务器只有 `ntp4.aliyun.com`（其余备选地址在 `#if 0` 内），时区 `CST-8`，同步间隔 1 小时（`esp_sntp_set_sync_interval(3600000)`），采用 `SNTP_SYNC_MODE_SMOOTH` 平滑校时。同步成功后发送 `JOYINSIDE_EVENT_NTP_SYNC_SUCCESS` 事件。

该模块**没有独立头文件**（`ntp.h` 不存在），由 `main.c` 通过 `void ntp_init();` / `void ntp_restart(void);` 的 `extern` 声明调用。

### 5.2 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `void ntp_init(void)` | 初始化 SNTP 并启动周期同步 | 无 |
| `void ntp_restart(void)` | 重启同步流程（WiFi 重连后调用） | 无 |

### 5.3 使用示例

```c
/* 无公共头文件，调用方自行声明 */
extern void ntp_init(void);
extern void ntp_restart(void);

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

下表逐字取自 `main/dev_info/dev_info.h`。`USE_XIOT_CLOUD` 段（PID 至 `uid`）受该宏控制，`USE_XMODEM_OTA` 段（`fw_ota`）受该宏控制，两者当前均在头文件中默认开启。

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
| `jOYINSIDE_KV_CHAT_PERSISTENT_DIALOGUE` | `pd` | 连续对话（宏名首字母确为小写 `j`） |
| `JOYINSIDE_KV_VOICE_WAKEUP` | `vw` | 语音唤醒 |
| `JOYINSIDE_KV_NEAEBY_WAKEUP` | `nw` | 就近唤醒（宏名拼写为 `NEAEBY`） |
| `JOYINSIDE_KV_DEV_MIC_GAIN` | `mic_g` | 麦克风增益 |
| `JOYINSIDE_KV_DEV_MIC_RMS` | `mic_r` | 麦克风 RMS |
| `JOYINSIDE_KV_DEV_VOL` | `vol` | 音量 |
| `JOYINSIDE_KV_DEV_VOLUME_MAPS` | `vol_m` | 音量映射 |
| `JOYINSIDE_KV_LOG_LEVEL` | `log_l` | 日志等级 |
| `JOYINSIDE_KV_DEV_RUN_MODE` | `run_mode` | 运行模式 |
| `JOYINSIDE_KV_DEV_PID` | `pid` | 产品 PID（`USE_XIOT_CLOUD`） |
| `JOYINSIDE_KV_DEV_MODEL_ID` | `model_id` | 型号 ID（`USE_XIOT_CLOUD`） |
| `JOYINSIDE_KV_DEV_FEATURE_VERSION` | `feature_ver` | 功能版本（`USE_XIOT_CLOUD`） |
| `JOYINSIDE_KV_SERVER_URL` | `serverurl` | 服务器地址（`USE_XIOT_CLOUD`） |
| `JOYINSIDE_KV_DEVICETOKEN` | `devicetoken` | 设备 token（`USE_XIOT_CLOUD`） |
| `JOYINSIDE_KV_DEV_CERT` | `dev_cert` | 设备证书（`USE_XIOT_CLOUD`） |
| `JOYINSIDE_KV_DEV_PRIVATE_KEY` | `private_key` | 设备私钥（`USE_XIOT_CLOUD`） |
| `JOYINSIDE_KV_CONFIG_REQUEST_URL` | `config_url` | 配置请求地址（`USE_XIOT_CLOUD`） |
| `JOYINSIDE_KV_ACCESS_POINT_URL` | `access_url` | 接入点地址（`USE_XIOT_CLOUD`） |
| `JOYINSDIE_KV_USER_ID` | `uid` | 用户 ID（`USE_XIOT_CLOUD`） |
| `JOYINSIDE_KV_MCU_OTA_PARAMS` | `fw_ota` | MCU OTA 参数（`USE_XMODEM_OTA`） |
| `JOYINSDIE_KV_RMS_FUNC_TYPE` | `func_type` | RMS 功能类型 |
| `JOYINSDIE_KV_RMS_PARAM1`、`JOYINSDIE_KV_RMS_PARAM2`、`JOYINSDIE_KV_RMS_PARAM3` | `param1` / `param2` / `param3` | RMS 参数（当前无代码读写） |

> 旧文档中的 `JOYINSIDE_KV_AI_CONFIG_STR`（`ai_config_str`）在当前 `dev_info.h` 中**已不存在**，请勿再引用；`JOYINSIDE_KV_CHAT_TIMEOUT`（`ct`）亦已注释。

### 6.3 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int get_info_by_key(char *key, char *buf, int len)` | 按 key 读取配置到缓冲区 | 成功返回 `JOYINSIDE_OK`（0）；参数非法返回 `JOYINSIDE_ERR_INVALID_ARG`；无此 key 返回 NVS 错误码 |
| `int set_info_by_key(char *key, char *buf, int len)` | 按 key 写入配置 | `JOYINSIDE_OK` 成功，其余为错误码 |
| `info_status_t devinfo_check()` | 检查设备信息完整性（头文件中为空参数列表，非 `(void)`） | `info_status_t` |

`devinfo_check()` 返回的完整性状态（`info_status_t`）：

| 枚举值 | 说明 |
| --- | --- |
| `JOYINSIDE_INFO_STATE_SUCCESS` | `0`，信息完整 |
| `JOYINSIDE_INFO_STATE_NOT_DID` | 缺少 DID |
| `JOYINSIDE_INFO_STATE_NOT_WIFI` | 缺少 WiFi 信息 |
| `JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO` | 缺少 JoyInside 信息 |
| `JOYINSIDE_INFO_STATE_NOT_XIOT_PID` | 缺少 XIoT PID（`USE_XIOT_CLOUD`） |
| `JOYINSIDE_INFO_STATE_NOT_XIOT_INFO` | 缺少 XIoT 信息（`USE_XIOT_CLOUD`） |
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

- KV 存储基于 NVS（`joyinside_kv_*` 封装），写入有寿命限制，避免高频写入。
- `devinfo_check()` 返回非 `SUCCESS` 时应进入配网流程。
- key 字符串区分大小写，`accessKeyID`/`accessKeySecert` 等大小写需严格一致。
- **`TEST` 构建的测试凭据已清空**：`dev_info.c` 中 `TEST_DEVICE_TOKEN`、`TEST_BOTID`、`TEST_DEV_DID`、`TEST_XCP_DEV_CRT_PEM`、`TEST_XCP_PRIV_KEY_PEM` 均为 `""`，仅保留 `TEST_SERVER_URL = "test-cert-xiot-device-accesspoint.example.com:2000"` 与 `DEVICE_TYPE`。需要测试设备时请在私有分支填写或通过 NVS/UART 下发，禁止提交真实凭据。
- `main/joyinside/params.h` 现在**只保留占位说明**：原先硬编码的示例 APPID/AccessKey/VENDORID 已移除，凭据只能经 UART `0x0201`、控制台 `setpid` 或 NVS 写入。

---

## 7. hardware —— 板级抽象

### 7.1 模块说明

`hardware/board.c` 提供板级抽象层，统一管理音频输入/输出设备、音量映射与使能控制。可选组件包括按键（`botton.c`，`CONFIG_VENDOR_DEMO`）与 NV3002B LCD（`lcd_nv3002b.c`，`CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE`）。

### 7.2 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `board_t *get_board_instance()` | 获取板级实例（`board_t` 为不透明类型） | 实例指针 |
| `void *board_get_output_dev()` | 获取输出设备句柄 | 设备指针 |
| `void *board_get_input_dev()` | 获取输入设备句柄 | 设备指针 |
| `joyinside_err_t board_init()` | 初始化板级（编解码器、I2S、GPIO） | `JOYINSIDE_OK` 成功 |
| `void board_finish()` | 释放板级资源 | 无 |
| `int board_start()` | 启动板级数据流 | `0` 成功 |
| `void board_set_output_volume(int volume)` | 设置输出音量（**无返回值**） | 无 |
| `void board_get_output_volume(int *volume)` | 获取输出音量（**出参**，非返回值） | 无 |
| `void board_enable(bool enable)` | 使能/关闭板级 | 无 |
| `void board_enable_input(bool enable)` | 使能/关闭输入通道 | 无 |
| `void board_enable_output(bool enable)` | 使能/关闭输出通道 | 无 |
| `bool board_is_enable()` | 查询板级使能状态 | 使能返回 `true` |
| `bool board_input_is_enable()` | 查询输入使能状态 | 使能返回 `true` |
| `bool board_output_is_enable()` | 查询输出使能状态 | 使能返回 `true` |
| `int board_input_data(int16_t *data, int size)` | 写入输入数据（录音，**int16 采样**） | 写入样本数 |
| `int board_output_data(int16_t *data, int size)` | 写入输出数据（播放，**int16 采样**） | 写入样本数 |
| `void board_input_set_gain(float gain)` | 设置输入增益（dB，**无返回值**） | 无 |
| `int board_input_get_gain()` | 获取输入增益（**返回 int**，不是 float） | 增益（dB 的整数截断） |
| `int board_output_set_volume_map(volume_map_params_t *)` | 设置音量映射曲线（参数名省略，非 `params`） | `0` 成功 |

音量映射类型 `voleme_map_type_t`：`VOLUME_MAP_TYPE_DEFAULT`（`0`，默认线性）、`VOLUME_MAP_TYPE_LOGARITHMIC_FUNCTION`（`1`，对数）、`VOLUME_MAP_TYPE_CUSTOM`（`2`，自定义，`custome_db_value[11]`）。对数模式参数为 `logarithmic` 结构体的 `min`/`max`/`k`。

可选硬件（两个头文件仅在对应 `CONFIG_*` 打开时参与编译）：

| 函数 | 条件 | 说明 |
| --- | --- | --- |
| `void botton_init(void)` | `CONFIG_VENDOR_DEMO` | 初始化按键（`hardware/botton.c`，无头文件） |
| `esp_err_t lcd_nv3002b_init(void)` | `CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE` | 初始化 NV3002B LCD |
| `bool lcd_nv3002b_is_ready(void)` | 同上 | LCD 是否就绪 |
| `esp_lcd_panel_handle_t lcd_nv3002b_get_panel(void)` | 同上 | 取 LCD panel 句柄 |
| `esp_err_t lcd_nv3002b_clear(uint16_t rgb565_color)` | 同上 | 以指定 RGB565 颜色清屏 |
| `esp_err_t lcd_nv3002b_test_pattern(void)` | 同上 | 显示测试图案 |
| `esp_err_t lcd_nv3002b_show_hello(void)` | 同上 | 显示开机画面 |

> 当前 `app_main()` 中 `botton_init()` 与 `lcd_nv3002b_init()` 所在的整段代码被 `#if 0` 屏蔽，即便打开 `CONFIG_VENDOR_DEMO` 也不会初始化按键/LCD。

### 7.3 使用示例

```c
#include "board.h"

void board_demo(void)
{
    board_init();
    board_start();

    /* 设置输入增益 34.0 dB（BOARD_INPUT_DEFAULT_GAIN） */
    board_input_set_gain(34.0f);

    /* 设置音量映射为对数曲线 */
    volume_map_params_t params = {
        .type = VOLUME_MAP_TYPE_LOGARITHMIC_FUNCTION,
    };
    params.logarithmic.min = 0;
    params.logarithmic.max = 100;
    params.logarithmic.k     = 2;
    board_output_set_volume_map(&params);

    board_set_output_volume(80);
    board_enable_output(true);

    /* 读回音量必须用出参 */
    int vol = 0;
    board_get_output_volume(&vol);
}
```

### 7.4 注意事项

- `board_init()` 必须在 `audio_init()` 之前调用。
- 输入增益默认 `34.0` dB（`BOARD_INPUT_DEFAULT_GAIN`），过高会导致削波；`read_init_info()` 会用 NVS `mic_g` 覆盖该默认值。
- 音量映射类型枚举名拼写为 `voleme_map_type_t`（历史遗留拼写），使用时注意；枚举值带 `VOLUME_MAP_TYPE_` 前缀。
- `board_input_data()`/`board_output_data()` 的单位是 **int16 样本**，不是字节数；传 `uint8_t *` 会编译告警且长度语义错误。
- `board_input_get_gain()` 返回 `int`，小数增益（如 34.5 dB）会被截断，需要精度时自行保存设置值。

---

## 8. audio —— 音频子系统

### 8.1 模块说明

`audio/` 当前只有两个文件：

- `audio.c/h`：音频子系统初始化、上行采集/AFE、提示音与 MP3/TTS 播放控制。
- `udp_sender.c/h`：上行音频 UDP 镜像发送（调试用）。

> 旧文档中的 `audio/audio_player/`（`pcm_mixer2`）与 `audio/voice_player/`（`voice_player`/`vp_*`）**在 v1.7.19 中已不存在**。混音、增益与弹性缓冲现由组件 `audio_processor`、`esp_ae_eq`、`elastic_pcm_buffer` 提供，`audio.c` 直接调用；`opus_encodec_decodec.c` 亦未加入 `SRCS`。请勿再按旧 API 编写代码。

### 8.2 API 列表（audio.h）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int audio_init(int run_level)` | 初始化音频子系统（`run_level` 为运行档位，`0` 正常、`1` 精简） | `0` 成功 |
| `void audio_finish()` | 释放音频资源（头文件为空参数列表，非 `(void)`） | 无 |
| `bool app_audio_play_prompt_wav(const char *uri)` | 播放提示音（支持 `file://` 路径） | 成功返回 `true` |
| `bool app_audio_play(uint8_t *bin, int len)` | 播放一段二进制音频（PCM/在线音频帧） | 成功返回 `true` |
| `bool app_audio_play_mp3(const char *uri)` | 播放 MP3 文件 | 成功返回 `true` |
| `bool app_audio_stop_mp3()` | 停止 MP3 播放 | 成功返回 `true` |
| `audio_play_state_t app_audio_mp3_state()` | 查询 MP3 播放状态（枚举由组件 `audio_processor` 定义） | 播放状态枚举 |
| `void app_audio_pcm_out_reset()` | 复位 PCM 输出缓冲 | 无 |
| `void app_audio_play_reset()` | 复位播放通道 | 无 |
| `void app_audio_record_reset()` | 复位录音通道 | 无 |
| `bool app_audio_promppt_playing_get()` | 查询提示音是否播放中（函数名中 `promppt` 拼写为三写 `p`） | 播放中返回 `true` |
| `void app_audio_mp3_feed(uint8_t *data, int len)` | 向 MP3 解码器喂数据 | 无 |

以下两个函数在 `audio.c` 中**有定义、无头文件声明**，`main.c` 通过 `extern` 使用：

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `bool app_audio_asr_prompt()` | 播放 ASR 识别提示音 | 成功返回 `true` |
| `bool app_audio_exit_prompt(int num)` | 按编号播放退出提示音 | 成功返回 `true` |

### 8.3 API 列表（udp_sender.h）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int udp_sender_open(void)` | 以默认目标打开 UDP 发送 fd | 有效 fd（`>= 0`）；失败 `-1` |
| `int udp_sender_open_to(const char *ip, uint16_t port)` | 打开指定目标的 UDP 发送 fd（端口为 `uint16_t`，非 `int`） | 有效 fd（`>= 0`）；失败 `-1` |
| `int udp_sender_send(const void *data, int len)` | 发送音频数据（首参为 `const void *`，非 `uint8_t *`） | 实际发送字节数；失败 `-1` |
| `void udp_sender_close()` | 关闭并释放 fd | 无 |

> 默认目标已改为 **`127.0.0.1:5004`**（`UDP_SENDER_DEFAULT_IP`/`UDP_SENDER_DEFAULT_PORT`）。若仍按旧文档指向局域网抓包机，需显式调用 `udp_sender_open_to("192.168.x.x", 5004)`。

### 8.4 API 列表（opus_encodec_decodec.h —— 当前未参与编译）

`main/opus_encodec_decodec.c` 在 `main/CMakeLists.txt` 中被注释（`#"opus_encodec_decodec.c"`），以下符号**不会进入固件**；`audio.c` 仍 `#include "opus_encodec_decodec.h"`，因此头文件保留。列出仅供对照，直接调用会在链接阶段失败。

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `QueueHandle_t opus_get_encodec_queue()` | 取编码队列句柄 | 队列句柄 |
| `int opus_init()` | 初始化 Opus 编解码器 | `0` 成功 |
| `void opus_deinit()` | 反初始化 | 无 |
| `int opus_encode_start()` | 启动编码器 | `0` 成功 |
| `int opus_encode_stop()` | 停止编码器 | `0` 成功 |
| `int opus_decode_start()` | 启动解码器 | `0` 成功 |
| `int opus_decode_stop()` | 停止解码器 | `0` 成功 |
| `int opus_encode_pcm(uint8_t *pcm, int len)` | 编码一帧 PCM | `0` 成功 |
| `int opus_encode_pcm_reset()` | 复位编码缓冲 | `0` 成功 |
| `void opus_encodec_queue_reset()` | 清空编码队列 | 无 |
| `int opus_decodec_frame(uint8_t *data, int len)` | 解码一帧 Opus 数据 | `0` 成功 |
| `void opus_decodec_reset()` | 复位解码器 | 无 |
| `int opus_get_decode_count()` | 取已解码帧数 | 帧数 |

### 8.5 使用示例

```c
#include "audio.h"
#include "udp_sender.h"

/* 播放提示音 */
void play_prompt_demo(void)
{
    audio_init(0);
    app_audio_play_prompt_wav("file://v/d/config_connecting.wav");
}

/* 上行音频镜像到本机抓包端口 */
void mirror_demo(void)
{
    int fd = udp_sender_open();          /* 127.0.0.1:5004 */
    if (fd < 0) {
        return;
    }
    udp_sender_send(pcm_buf, pcm_len);
    udp_sender_close();
}
```

### 8.6 注意事项

- `audio_init()` 必须在 `board_init()` 之后调用。
- `app_audio_mp3_feed()` 与 `mp3_stream_feed()`（[§16](#16-mp3_stream--mp3-流式解析)）配合使用：先由 `mp3_stream` 切帧，再把完整帧喂给解码器。
- 上行采集路径需 DMA 可用内存；PSRAM 缓冲过大或跨 cache line 访问易触发 `EXCCAUSE=0x07`（Cache error），必要时应使用内部 RAM。
- `udp_sender` 仅用于上行音频镜像调试，默认目标为 `127.0.0.1`，量产固件应评估是否启用。
- 该模块在 `CONFIG_TD_ENABLE_DEBUG_LOG` 开启时会调用 `lat_probe` 打点（见 [§19](#19-lat_probe--端到端时延探针)）。

---

## 9. joyinside —— JoyInside AI 云连接

### 9.1 模块说明

`joyinside/` 实现与 JoyInside AI 云的 WebSocket 长连接、鉴权与对话控制，包含：

- `joyinside.c`：云连接主逻辑、对话开始/结束/打断、ASR/TTS 消息处理。
- `joyinside_book.c`：有声书播放/下载控制。
- `audio_message.c`：音频消息结构与事件帧编解码。
- `ws_params.c`：WebSocket 鉴权参数拼接。
- `hmac_signature.c` / `joyinside_hmac.c`：HMAC-SHA256/MD5 签名与 hex 工具。
- `jwt.c`：JWT 令牌生成。
- `base64.c`：Base64 编解码。
- `get_params.c`：BOTID 等参数请求（无头文件）。
- `params.h`：仅保留占位说明，产品凭据已移除。

### 9.2 API 列表（joyinside.h）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `char *joyinside_botid_get()` | 从 KV 取 BOTID | 字符串（无则 `NULL`） |
| `char *joyinside_devtoken_get()` | 从 KV 取设备 token | 字符串 |
| `char *joyinside_uid_get()` | 从 KV 取用户 ID | 字符串 |
| `int joyinside_cloud_timer_reset()` | 复位云连接保活定时器 | `0` 成功 |
| `int joyinside_cloud_init()` | 初始化云客户端（单例，重复调用失败） | `JOYINSIDE_OK` 成功 |
| `void joyinside_cloud_deinit()` | 反初始化并释放资源 | 无 |
| `int joyinside_cloud_is_connected()` | 查询连接状态 | `1` 已连接 |
| `int joyinside_cloud_connect()` | 建立 WebSocket 连接 | `JOYINSIDE_OK` 成功 |
| `int joyinside_cloud_disconnect()` | 断开连接 | `0` 成功 |
| `void joyinside_cloud_chat_interrupt()` | 打断当前对话（停播放 + 上报） | 无 |
| `void joyinside_cloud_chat_audio_finish()` | 通知本轮上行音频结束 | 无 |
| `int joyinside_cloud_chat_update()` | 刷新对话会话状态 | `0` 成功 |
| `int joyinside_cloud_chat_reset()` | 复位对话上下文 | `0` 成功 |
| `int joyinside_cloud_text_to_speech(char *text)` | 文本转语音播报 | `JOYINSIDE_OK` 成功 |
| `int joyinside_cloud_text_input(char *text)` | 文本对话输入 | `JOYINSIDE_OK` 成功 |

> `joyinside.h` 的包含保护写成了 `#ifndef JOYSINDIE_CLOUD_H`（拼写 `JOYSINDIE`，且缺少配套 `#define`），因此该头**实际没有生效的包含保护**；重复包含虽能通过编译（只有声明），但属已知缺陷。

`get_params.c` 中另有未在头文件声明的 `int request_botid(char *acccesskey_id, char *accesskey_secert, char *did, char *vendorid)`（形参拼写如此），`main.c` 以 `extern` 方式调用。

### 9.3 API 列表（joyinside_book.h）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int joyinside_book_init()` | 初始化有声书模块 | `JOYINSIDE_OK` 成功 |
| `int joyinside_book_finish()` | 反初始化有声书模块 | `JOYINSIDE_OK` 成功 |
| `int joyinside_book_ping()` | 有声书保活（`BOOK_PING_TIMEOUT = 2000` ms） | `0` 成功 |
| `void set_chat_timer(bool)` | 按参数启停对话超时定时器 | 无 |
| `int audio_book_stop()` | 停止有声书音频播放 | `0` 成功 |
| `void joyinside_book_play_start()` | 标记「播放中」 | 无 |
| `void joyinside_book_play_stop()` | 清除「播放中」 | 无 |
| `void joyinside_book_download_start()` | 标记「下载中」 | 无 |
| `void joyinside_book_download_stop()` | 清除「下载中」 | 无 |
| `bool joyinside_book_is_download()` | 是否正在下载 | 是返回 `true` |
| `bool joyinside_book_is_playing()` | 是否正在播放 | 是返回 `true` |
| `bool joyinside_book_is_process()` | 有声书流程是否进行中 | 是返回 `true` |
| `int audio_book_play(audio_message_t *msg, char *id, char *chapter_id, char *audio_url, int total_length, int progress)` | 播报指定书目/章节 | `0` 成功 |
| `int audio_wakeup_book_continue()` | 唤醒后继续播放 | `0` 成功 |
| `int audio_wakeup_book_stop()` | 唤醒打断播放 | `0` 成功 |

> 旧文档中的 `joyinside_book_play(const char *book_id)` / `joyinside_book_stop(void)` **并不存在**，对应能力是 `audio_book_play()` 与 `audio_book_stop()`。

### 9.4 API 列表（audio_message.h）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `audio_message_t * audio_message_create(const char *uid)` | 创建音频消息句柄（`mid` 为 UUID，缓冲走 PSRAM） | 句柄；失败 `NULL` |
| `int audio_message_send(void *ctx, audio_message_t *msg, const uint8_t *audio_data, size_t data_len)` | 发送上行音频帧 | `0` 成功 |
| `int audio_finish_event_send(void *ctx, audio_message_t *msg)` | 发送「音频结束」事件 | `0` 成功 |
| `int audio_init_event_send(void *ctx, audio_message_t *msg)` | 发送「音频开始」事件 | `0` 成功 |
| `int audio_ping_send(void *ctx, audio_message_t *msg)` | 发送心跳 | `0` 成功 |
| `int audio_interrupt_send(void *ctx, audio_message_t *msg)` | 发送打断事件 | `0` 成功 |
| `int audio_text_input_send(void *ctx, audio_message_t *msg, char *text)` | 发送文本输入 | `0` 成功 |
| `int audio_text_to_speech(void *ctx, audio_message_t *msg, char *text)` | 发送 TTS 请求 | `0` 成功 |
| `void audio_message_free(audio_message_t *msg)` | 释放消息句柄 | 无 |
| `void audio_message_reset(audio_message_t *msg)` | 复位发送缓冲与序号 | 无 |
| `int audio_message_book_play(audio_message_t *msg, char *bookid, char *chapterid)` | 发送有声书播放请求 | `0` 成功 |
| `int audio_message_book_stop(audio_message_t *msg, char *bookid, char *chapterid, int progress, bool finish)` | 发送有声书停止请求 | `0` 成功 |
| `int audio_message_book_ping(audio_message_t *msg)` | 发送有声书心跳 | `0` 成功 |

结构体 `audio_message_t`：`char mid[UUID_STRING_LEN+1]`、`char *uid`、`char *send_buffer`、`int send_buffer_len`、`int index`。

### 9.5 API 列表（base64 / jwt / hmac / ws_params）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `size_t joyinside_base64_encode_len(size_t input_length)` | 计算编码后长度 | 长度（含结尾 `\0`） |
| `int joyinside_base64_encode(unsigned char *dst, size_t dlen, const unsigned char *src, size_t slen)` | Base64 编码 | `0` 成功，`-1` 失败 |
| `size_t joyinside_base64_decode_len(size_t input_length)` | 计算解码后长度 | 长度 |
| `int joyinside_base64_decode(unsigned char *dst, size_t dlen, const unsigned char *src, size_t slen)` | Base64 解码 | 实际解码长度；`-1` 失败 |
| `int xiot_jwt_calculation(const char *did, const char *device_token, char *jwt_data)` | 生成 XIoT JWT（输出缓冲由调用方分配） | `0` 成功 |
| `int joyinside_cloud_signature(char *accessKeyID, char *accessKeySecret, char *accessNonce, char *accessTimestamp, char *botId, char hexdigest[33])` | 计算云端鉴权签名（33 字节 hex 输出） | `0` 成功 |
| `joyinside_err_t hmac_sha256_sign(const unsigned char *key, size_t key_len, const unsigned char *data, size_t data_len, uint8_t *output)` | HMAC-SHA256（32 字节输出） | `JOYINSIDE_OK` 成功 |
| `joyinside_err_t hmac_md5_sign(const unsigned char *key, size_t key_len, const unsigned char *data, size_t data_len, uint8_t *output)` | HMAC-MD5（16 字节输出） | `JOYINSIDE_OK` 成功 |
| `char* bytes_to_hex(const uint8_t* bytes, int length)` | 字节转 hex 字符串 | 字符串（调用方 free） |
| `int md5_sum(char *data, int len, char hash[33])` | MD5 摘要转 hex | `0` 成功 |
| `char* ws_generate_auth_params(const char *accessKeyID, const char *accessKeySecret, const char *botid, const char *version, char access_sign[33])` | 生成 WebSocket 鉴权参数串 | 字符串（调用方 free）；`NULL` 失败 |

> 旧文档中的 `base64_encode`/`base64_decode`/`jwt_generate`/`hmac_sha256` 均不存在，实际符号带 `joyinside_` 前缀。

### 9.6 使用示例

```c
#include "joyinside.h"
#include "joyinside_book.h"
#include "audio_message.h"
#include "ws_params.h"

void cloud_demo(void)
{
    /* 云连接由事件驱动，连接成功后触发 JOYINSIDE_EVENT_AI_CLOUD_CONNECTED */
    joyinside_set_event(JOYINSIDE_EVENT_CONNECT_CLOUD);

    /* 有声书：先初始化，再按书目 + 章节播放 */
    joyinside_book_init();
    audio_book_play(msg, "book_12345", "chapter_1", audio_url, total_length, progress);
}

void auth_demo(void)
{
    char sign[33] = {0};
    char *params = ws_generate_auth_params("appid", "secret", "botid", "1.0", sign);
    if (params) {
        /* 拼进 wss URI，用完释放 */
        heap_caps_free(params);
    }
}
```

### 9.7 注意事项

- 云连接依赖有效的时间戳（NTP 已同步）、设备证书与 AccessKey，任一为空则连接返回 `JOYINSIDE_ERR_INVALID_ARG`。
- 对话过程中收到 `JOYINSIDE_EVENT_AI_CLOUD_CHAT_INTERRUPT` 需立即停止本地播放。
- `ws_connect.c` 在 `CMakeLists.txt` 中已被注释，且该文件在 v1.7.19 中**已不存在**（连接由组件 `xcp_client` 承担）。
- `ws_generate_auth_params()` / `bytes_to_hex()` 返回堆内存，调用方负责释放。
- 完整鉴权流程与消息时序见 [Joyinside.md](Joyinside.md)。

---

## 10. xiot_cloud —— XIoT 物模型云

### 10.1 模块说明

`xiot_cloud/` 实现 XIoT 物模型云连接与消息处理，包含云连接主逻辑（`cloud.c`）、公共配置/证书拉取（`public_config.c`，无头文件）、时间戳计算（`timestamp_calc.c`）、OTA 事件上报（`ota_message.c`）、资源下载（`resource_download.c`）、颜色/灯效请求（`color_request.c`）、服务/属性模型（`module_spec.c`）与 `siid`/`piid` 枚举（`object_model.h`）。

### 10.2 API 列表（cloud.h）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int joyinside_iot_cloud_init()` | 初始化 XIoT 云客户端 | `JOYINSIDE_OK` 成功 |
| `void joyinside_iot_cloud_deinit()` | 反初始化并释放 | 无 |
| `int joyinside_iot_cloud_start()` | 启动云连接 | `JOYINSIDE_OK` 成功 |
| `void joyinside_iot_cloud_disconnect()` | 断开云连接 | 无 |
| `int joyinside_iot_cloud_is_connected()` | 查询连接状态 | `1` 已连接 |
| `void *get_xcp_client_ctx()` | 取底层 `xcp_client` 上下文 | 上下文指针 |
| `void first_req_notfy_all_check(int sec)` | 首次全属性上报的延后检查（`sec` 秒） | 无 |
| `void reset_req_notify_all_timeout(int32_t timeout_ms)` | 复位全属性上报超时 | 无 |
| `void req_notify_all(int sec)` | 请求全属性上报 | 无 |
| `void req_notify_self_time_reset()` | 复位本机上报计时 | 无 |
| `void device_timer_write(const char *id, int siid, int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)` | 定时服务属性写回调 | 无 |
| `void timer_prop_read(const char *id, int siid, int piid, xiot_prop_result_t *result)` | 定时服务属性读回调 | 无 |
| `void device_timer_notify(void *ctx)` | 定时属性主动上报 | 无 |
| `void timer_prop_notify_set(int piid, xiot_prop_val_t *val)` | 按 `piid` 设置待上报值 | 无 |

### 10.3 API 列表（module_spec.h）

服务属性读写/上报回调，按服务分组（`siid` 见 `object_model.h`：`1` devinfo、`3` wifi、`5` ota、`6` timer、`129` speaker、`144` joyinside、`147` alarm、`148` mic）：

| 函数 | 说明 |
| --- | --- |
| `void service_timer_notify()` | 定时服务属性上报 |
| `void service_timer_change(int prop_count, int piids[])` | 定时服务属性变化处理 |
| `void service_timer_read(int piid, xiot_prop_result_t *result)` | 定时服务属性读 |
| `void service_timer_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)` | 定时服务属性写 |
| `void service_devinfo_notify()` | 设备信息服务上报 |
| `void service_devinfo_read(int piid, xiot_prop_result_t *result)` | 设备信息服务读 |
| `void service_wifi_notify()` | WiFi 服务上报 |
| `void service_wifi_read(int piid, xiot_prop_result_t *result)` | WiFi 服务读 |
| `void service_speaker_notify()` | 扬声器服务上报 |
| `void service_speaker_change(int prop_count, int piids[])` | 扬声器属性变化处理 |
| `void service_speaker_read(int piid, xiot_prop_result_t *result)` | 扬声器服务读 |
| `void service_speaker_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)` | 扬声器服务写 |
| `void service_mic_change(int prop_count, int piids[])` | 麦克风属性变化处理 |
| `void service_mic_read(int piid, xiot_prop_result_t *result)` | 麦克风服务读 |
| `void service_mic_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)` | 麦克风服务写 |
| `void service_joyinside_notify()` | JoyInside 服务上报 |
| `void service_joyinside_change(int prop_count, int piids[])` | JoyInside 属性变化处理 |
| `void service_joyinside_read(int piid, xiot_prop_result_t *result)` | JoyInside 服务读 |
| `void service_joyinside_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)` | JoyInside 服务写 |
| `void service_alarm_notify()` | 闹钟服务上报 |
| `void service_alarm_change(int prop_count, int piids[])` | 闹钟属性变化处理 |
| `void service_alarm_read(int piid, xiot_prop_result_t *result)` | 闹钟服务读 |
| `void service_alarm_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)` | 闹钟服务写 |
| `void module_propites_notify()` | 全模块属性上报入口 |

### 10.4 API 列表（color_request / ota_message / resource_download / timestamp_calc / public_config）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `joyinside_err_t color_default_request(char *url, char *body, color_params_response_func response_func, void *user_ptr)` | 颜色/灯效网关请求 | `JOYINSIDE_OK` 成功 |
| `void cloud_ota_state_report(void *usr_dat, int ota_state, int result, int percent)` | 把 OTA 状态转成 XIoT 事件上报 | 无 |
| `const char *ac_check_ota(xiot_props_t *p, char *md5)` | 从云端属性解析 OTA：校验固件版本并回填 MD5 出参 | 固件 URL（指向 `p` 内部，勿 free）；版本相同或缺字段时 `NULL` |
| `int spiffs_delete_if_exist(const char *file_name)` | 删除已存在的 SPIFFS 文件 | `0` 成功 |
| `int file_download(char *url, char *file_name, int file_size, char *md5, download_progress_cb_t cb, void *user_data)` | 带长度/MD5 校验的下载 | `0` 成功 |
| `int simple_file_download(char *url, char *file_path)` | 简单下载 | `0` 成功 |
| `int file_download_thread(char *url, char *file_path, int file_size, char *md5, download_progress_cb_t cb, void *user_data)` | 在独立线程中下载 | `0` 成功 |
| `int timestamp_calc(uint64_t receive, uint64_t transmit)` | 按收发时刻计算时间偏移 | `0` 成功 |
| `int timestamp_set(uint64_t timestamp)` | 直接设置时间戳 | `0` 成功 |
| `void time_sync_timer_create(void)` | 创建时间同步定时器 | 无 |
| `void time_sync_timer_delete(void)` | 删除时间同步定时器 | 无 |
| `int request_public_config(char *url, char **devcert_url)` | 拉取公共配置（`public_config.c`，无头文件，`main.c` 以 `extern` 调用） | `JOYINSIDE_OK` 成功 |
| `int request_dev_cert(char *token, char *url)` | 拉取设备证书（同上） | `JOYINSIDE_OK` 成功 |

`download_progress_cb_t` 原型：`typedef void (*download_progress_cb_t)(int result, void *user_data);`
`color_params_response_func` 原型：`typedef int (*color_params_response_func)(unsigned char *response, int len, void *user_ptr);`

### 10.5 使用示例

```c
#include "cloud.h"
#include "resource_download.h"

/* public_config.c 无头文件，调用方自行声明 */
extern int request_public_config(char *url, char **devcert_url);

void xiot_demo(void)
{
    /* 1. 网络就绪后先拉公共配置（内部会写 serverurl / dev_cert 等 KV） */
    request_public_config(NULL, NULL);

    /* 2. 初始化并连接物模型云 */
    joyinside_iot_cloud_init();
    joyinside_iot_cloud_start();

    /* 3. 连接成功后由事件驱动上报全属性 */
    req_notify_all(5);
}
```

### 10.6 注意事项

- `request_public_config()` / `request_dev_cert()` / `request_botid()` 由 `main.c` 的 `prepare_init_task()` 调用（不在 `read_init_info()` 里），旧文档此处描述有误。
- XIoT 云与 AI 云为两条独立连接，各自有独立的连接/断开事件。
- 依赖外部组件 `xcp_client` 与 `cJSON`。
- **颜色网关密钥已移除**：`main/xiot_cloud/color_request.c` 中 `COLOR_GATEWAY_SECRET_KEY` 为空串，`color_default_request()` 在算签名前检测到空密钥即返回 `JOYINSIDE_ERR_INVALID_ARG` 并打印 `Color gateway secret is not configured; skip signing.`。即未自行配置密钥时，灯效/颜色请求**必然失败**，属预期行为，不是网络问题。
- 该文件中还有一处 `.secert = SECRET_KEY` 的结构体初始化（`SECRET_KEY` 未定义为非空值），与上条同源，属开源裁剪后的遗留。

---

## 11. uart_protocol —— 串口协议与 MCU 交互

### 11.1 模块说明

`uart_protocol/` 实现与 MCU 的串口通信协议，包含收发处理（`uart_handler.c/h`）、命令字与协议收发（`protocol.c/h`）、物模型协议（`spec_protocol.c/h`）、XMODEM 透传升级（`xmodem_ota.c/h`）、产测指令（`Factory/uart_factory.c/h`），数据类型与结果码在 `joyinside_format.h`，大端打包宏在 `joyinside_common.h`。

帧格式：`magic(2B) + version(2B) + action_id(2B) + len(2B) + payload + checksum(1B)`，开销 `PROTOCOL_FRAME_OVERHEAD = 9`，整帧上限 `PROTOCOL_MAX_SIZE = 1024`，payload 上限 `1024 - 9 = 1015`。

### 11.2 API 列表（uart_handler.h）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `void uart_init(void)` | 初始化串口（**无返回值**） | 无 |
| `void uart_handler(void)` | 启动串口接收处理任务（**无参数**） | 无 |
| `bool uart_transceiver_send(uart_cmd_t *cmd)` | 发送命令并按 `rsp_cb` 等待应答 | 发送成功 `true` |
| `bool uart_protocol_raw_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len)` | 发送裸帧（不等待应答） | `true` 成功 |
| `bool uart_protocol_raw_limit_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len, int wait_limit)` | 带发送等待上限的裸帧发送 | `true` 成功 |
| `bool uart_protocol_send(uint16_t action_id, uint16_t rsp_action_id, uint8_t *payload, uint16_t payload_len, uint32_t timeout_ms, uart_rsp_cb_t rsp_cb, void *user_data)` | 发送命令并等待指定应答 | `true` 成功 |
| `bool uart_protocol_xmodem_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len)` | XMODEM 模式下的帧发送 | `true` 成功 |
| `int uart_enter_xmodem_mode(char *fireware_path, size_t fireware_size)` | 进入 XMODEM 升级模式（本地固件文件） | `0` 成功 |
| `int uart_enter_xmodem_1k_mode(char *url, char *md5)` | 进入 1K-XMODEM 网络升级模式 | `0` 成功 |
| `void uart_exit_xmodem_mode(void)` | 退出 XMODEM 模式 | 无 |
| `void uart_exit_xmodem_net_mode(void)` | 退出网络 XMODEM 模式 | 无 |

命令结构 `uart_cmd_t`：`action_id`、`rsp_action_id`、`payload[PROTOCOL_MAX_SIZE]`、`payload_len`、`timeout_ms`、`rsp_cb`、`user_data`；应答回调 `typedef void (*uart_rsp_cb_t)(uint8_t *payload, uint16_t payload_len, void *user_data);`

### 11.3 API 列表（protocol.h）

| 函数 | 说明 |
| --- | --- |
| `void protocol_async_process(uint16_t action_id, uint8_t *payload, uint16_t payload_len, void *user_data)` | 异步入站帧分发 |
| `void protocol_request(uint16_t action_id, uint8_t *payload, uint16_t payload_len, void *user_data)` | 主动请求（含应答处理） |
| `void protocol_write_time(uint8_t *data, uint16_t len, void *user_data)` | 下行时间同步（`0x0106`） |
| `void protocol_write_model_status(uint8_t *data, uint16_t len, void *user_data)` | 模组状态变化上报（`0x0107`） |
| `void protocol_read_ota_start(uint8_t *data, uint16_t len, void *user_data)` | 读取 OTA 启动信息（`0x0802`） |
| `void protocol_write_talk_status(uart_chat_status_t state)` | 上报对话状态（`0x0407`） |
| `void protocol_write_wakeup_status()` | 上报唤醒状态（`0x0413`） |
| `void protocol_write_tts_sentence(uint8_t *data, uint16_t len, void *user_data)` | 下发 TTS 分句（`0x0408`） |
| `void protocol_write_audio_enable_notify(bool mute)` | 音频使能通知（`0x040c`） |
| `void protocol_write_vol_change_notify()` | 音量变化通知（`0x040D`） |

对话状态枚举 `uart_chat_status_t`：`UART_CHAT_OVER`、`UART_CHAT_START`、`UART_CHAT_INPUT`、`UART_CHAT_OUTPUT`。

> 旧文档中的 `int protocol_write_model_status(int status)` 与 `int protocol_write_talk_status(bool talking)` 签名**均不成立**：前者是 `void` 且带 `(uint8_t*, uint16_t, void*)`，后者参数为 `uart_chat_status_t` 枚举。

### 11.4 API 列表（spec_protocol.h）

| 函数 | 说明 |
| --- | --- |
| `void protocol_result_release(void *user_data)` | 释放属性/动作结果 |
| `void protocol_prop_change_rsp(uint8_t result)` | 属性变化应答（`0x8301`） |
| `void protocol_prop_change(uint8_t *payload, uint16_t payload_len, void *user_data)` | 处理属性变化（`0x0301`） |
| `void protocol_event_notify_rsp(uint8_t result)` | 事件上报应答（`0x8302`） |
| `void protocol_event_notify(uint8_t *payload, uint16_t payload_len, void *user_data)` | 处理事件上报（`0x0302`） |
| `void protocol_prop_notify_rsp(uint8_t result)` | 属性通知应答（`0x8303`） |
| `void protocol_prop_notify(uint8_t *payload, uint16_t payload_len, void *user_data)` | 处理属性通知（`0x0303`） |
| `void protocol_req_notify_all()` | 请求全属性上报（`0x0307`） |
| `void protocol_req_notify_all_resp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)` | 全属性上报应答回调 |
| `void protocol_prop_read_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)` | 属性读应答回调（`0x8304`） |
| `void protocol_prop_read(const char *id, xiot_query_read_prop_params_t *read_prop_params)` | 发起属性读（`0x0304`） |
| `void protocol_prop_write_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)` | 属性写应答回调（`0x8305`） |
| `void protocol_prop_write(const char *id, xiot_query_write_prop_params_t *write_prop_params)` | 发起属性写（`0x0305`） |
| `void protocol_invoke_action_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data)` | 动作调用应答回调（`0x8306`） |
| `void protocol_invoke_action(const char *id, xiot_query_action_params_t *action_in)` | 发起动作调用（`0x0306`） |

### 11.5 API 列表（xmodem_ota.h）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `void *xmodem_get_handle_ctx(void)` | 取 XMODEM 上下文 | 上下文指针 |
| `void *xmodem_start(char *fireware_path, size_t fireware_size)` | 启动 XMODEM 传输 | 线程/上下文句柄 |
| `int xmodem_stop(void)` | 停止 XMODEM 传输 | `0` 成功 |
| `int xmodem_ota_start_at_protocol(void *user_data)` | 由串口协议触发的 MCU 升级入口 | `0` 成功 |
| `int xiot_check_ota_message(xiot_props_t *p, xiot_ota_param_t *param)` | 解析云端 OTA 属性到 `xiot_ota_param_t` | `0` 成功 |
| `int xmodem_serial_net_start(const char *url, char *md5, void *usr_data)` | 网络升级（边下边传） | `0` 成功 |
| `int xmodem_serial_net_stop(void)` | 停止网络升级 | `0` 成功 |
| `void xmodem_fireware_download_cb(int result, void *user_data)` | 固件下载完成回调 | 无 |

升级参数结构 `xiot_ota_param_t`：`url[257]`、`version[33]`、`md5[33]`、`sha256[65]`、`type[17]`、`fireware_path[65]`、`crc32`、`fireware_size`。

### 11.6 API 列表（Factory/uart_factory.h）

| 函数 | 说明 |
| --- | --- |
| `void uart_factory_initialize(uint8_t *payload, uint16_t payload_len, void *user_data)` | 产测开始（`0x0F01`） |
| `void uart_factory_wifi_info(uint8_t *payload, uint16_t payload_len, void *user_data)` | 写入 WiFi 信息（`0x0F02`） |
| `void uart_read_version(uint8_t *payload, uint16_t payload_len, void *user_data)` | 读取版本（`0x0F03`） |
| `void uart_read_wifi_status(uint8_t *payload, uint16_t payload_len, void *user_data)` | 读取 WiFi 状态（`0x0F04`） |
| `void uart_factory_rapid_test_cmd(uint8_t *payload, uint16_t payload_len, void *user_data)` | 快速产测（`0x0F05`） |

> 旧文档中的 `uart_factory_init(int)` / `uart_factory_send(int id, uint8_t *data, int len)` **不存在**；`uart_factory` 是产测指令处理器，不是“多串口实例管理”。

### 11.7 使用示例

```c
#include "uart_handler.h"
#include "protocol.h"

void uart_demo(void)
{
    uart_init();
    uart_handler();

    /* 上报模组状态：注意参数是 3 个（payload, len, user_data），返回 void */
    uint8_t payload[2] = {0};
    protocol_write_model_status(payload, sizeof(payload), NULL);

    /* 上报对话状态：参数是枚举，不是 bool */
    protocol_write_talk_status(UART_CHAT_START);
}
```

### 11.8 注意事项

- 串口协议用于与 MCU 交互（如灯效、按键、OTA），需与 MCU 固件协议版本匹配；命令字表见 [uart-protocol.md](uart-protocol.md)。
- `uart_init()` 无返回值、`uart_handler()` 无参数（旧文档写作 `uart_handler(void *arg)` 有误）。
- 单帧上限 1024 字节（含 9 字节开销），超长数据必须分片。
- MCU 升级分两条路径：本地文件走 `uart_enter_xmodem_mode()`，网络直传走 `xmodem_serial_net_start()`；参数存于 KV `fw_ota`，流程见 [MCU_OTA.md](MCU_OTA.md)。

---

## 12. prox_wakeup —— 就近唤醒

### 12.1 模块说明

`prox_wakeup/` 实现多设备场景下的**就近唤醒**：通过 UDP 组播交换唤醒信息，由 RMS 能量决定哪台设备响应唤醒，避免多台设备同时应答。当前实际参与编译的只有 UDP 与 MIC 两条通道：

- `udp/prox_wakeup_udp.c/h`：组播收发、检测窗与仲裁（组播地址 `239.0.0.100:10086`，检测窗 `PROX_WAKEUP_DET_WINDOW_MS = 300`）。
- `udp/prox_wakeup_udp_dev.c/h`：对端设备链表（IP / 优先级 / RMS）。
- `mic/prox_wakeup_mic.c/h`：多通道麦克风 RMS 统计。
- `rms_config/rms_config.c/h`：RMS 阈值配置（线性/抛物线两种拟合）。
- `ble/*`：BLE 就近唤醒实现，**未列入 `main/CMakeLists.txt` 的 `SRCS`，当前不参与编译**。

### 12.2 API 列表（prox_wakeup_udp.h / prox_wakeup_udp_dev.h）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int prox_wakeup_udp_init(void)` | 初始化 UDP 就近唤醒（建 socket、加组播组） | `0` 成功 |
| `int prox_wakeup_udp_deinit(void)` | 反初始化 | `0` 成功 |
| `void prox_wakeup_udp_set_local_rms(int dev_type, bool net_avai, float rms)` | 设置本机设备类型、网络可用性与 RMS | 无 |
| `int prox_wakeup_udp_start_det_window(det_result_cb_t cb)` | 开启检测窗，窗内仲裁完成后回调 `need_wakeup` | `0` 成功 |
| `prox_wakeup_udp_dev_t *prox_wakeup_udp_dev_add(const char *ip_addr, uint8_t priority, int32_t rms)` | 向设备链表添加/更新一个对端 | 设备节点指针 |
| `void prox_wakeup_udp_dev_foreach(void (*func)(prox_wakeup_udp_dev_t *dev, void *arg), void *arg)` | 遍历设备链表 | 无 |
| `void prox_wakeup_udp_dev_del_all(void)` | 清空设备链表 | 无 |
| `int prox_wakeup_udp_dev_get_cnt(void)` | 设备数量 | 节点数 |
| `int prox_wakeup_udp_dev_init(void)` | 初始化设备链表 | `0` 成功 |
| `int prox_wakeup_udp_dev_deinit(void)` | 反初始化设备链表 | `0` 成功 |

回调与枚举：`typedef void (*det_result_cb_t)(bool need_wakeup);`；设备类型 `PROX_DEV_TYPE_S3_MODULE`/`PROX_DEV_TYPE_P2`/`PROX_DEV_TYPE_P5`/`PROX_DEV_TYPE_OTHERS`。

### 12.3 API 列表（prox_wakeup_mic.h / rms_config.h）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int prox_wakeup_mic_init(void)` | 初始化麦克风 RMS 统计 | `0` 成功 |
| `int prox_wakeup_mic_deinit(void)` | 反初始化 | `0` 成功 |
| `void prox_wakeup_mic_update_rms(const int16_t *comb_mic_pcm, int samples, uint8_t chn_cnt)` | 每帧更新多通道 RMS | 无 |
| `float prox_wakeup_mic_get_fixed_rms(void)` | 取合并后的固定 RMS | RMS 值 |
| `void prox_wakeup_mic_set_rms_params(const prox_wakeup_rms_params *params)` | 设置 RMS 拟合参数 | 无 |
| `bool rms_config_get_init_enable_state(void)` | 取「就近唤醒是否默认开启」（供 `read_init_info()` 用） | 开启返回 `true` |
| `void rms_config_printf_vendor(void)` | 打印当前 RMS 配置 | 无 |

RMS 参数结构 `prox_wakeup_rms_params`：`uint8_t fcun_type`（`RMS_FUNC_TYPE_LINEAR = 1` 直线 / `RMS_FUNC_TYPE_PARABOLIC = 2` 抛物线）、`int32_t param1`、`param2`、`param3`；全局实例 `extern prox_wakeup_rms_params rms_params_used;`。

> 旧文档中的 `prox_wakeup_udp_send(uint8_t *, int)`、`prox_wakeup_mic_rms(void)`、`rms_config_init(void)`、`rms_config_get(int *)`、`rms_config_set(int)` **均不存在**：广播由内部任务按检测窗自动完成，读取 RMS 请用 `prox_wakeup_mic_get_fixed_rms()`。

### 12.4 未编译的 BLE 通道（prox_wakeup/ble）

以下符号仅存在于头文件，**不会进入固件**，列出仅供对照：

| 函数 | 说明 |
| --- | --- |
| `int prox_wakeup_ble_init(void)` | 初始化 BLE 就近唤醒 |
| `int prox_wakeup_ble_start(void)` | 启动扫描/广播 |
| `int prox_wakeup_ble_stop(void)` | 停止扫描/广播 |
| `void prox_wakeup_ble_set_local_volume(int vol_unit, int dev_type, bool net_avai, float volume)` | 设置本机音量参与仲裁（`PROX_VOL_UNIT_TYPE_10/100`） |
| `int prox_wakeup_ble_start_det_window(det_result_cb_t cb)` | 开启检测窗（`PROX_WAKEUP_DET_WINDOW_MS = 1000`） |
| `prox_wakeup_ble_dev_t *prox_wakeup_ble_dev_add(const uint8_t *mac, uint8_t priority, float volume)` | 添加对端设备 |
| `void prox_wakeup_ble_dev_foreach(void (*func)(prox_wakeup_ble_dev_t *dev, void *arg), void *arg)` | 遍历对端设备 |
| `void prox_wakeup_ble_dev_del_all(void)` | 清空对端设备 |
| `int prox_wakeup_ble_dev_get_cnt(void)` | 对端设备数量 |

> 该目录下的 `prox_wakeup_ble.h` 与 `prox_wakeup_udp.h` 都定义了同名的 `det_result_cb_t` 与 `PROX_DEV_TYPE_*`/`PROX_WAKEUP_DET_WINDOW_MS`，两者**不能同时包含**；这也是其未被加入 `SRCS` 的实际原因之一。

### 12.5 使用示例

```c
#include "prox_wakeup_udp.h"
#include "prox_wakeup_mic.h"

static void on_det_result(bool need_wakeup)
{
    if (need_wakeup) {
        /* 本机 RMS 最大，由本机应答唤醒 */
    }
}

void prox_wakeup_demo(float rms)
{
    prox_wakeup_udp_init();

    /* 唤醒词触发后：先登记本机 RMS，再开启 300ms 检测窗等待仲裁 */
    prox_wakeup_udp_set_local_rms(PROX_DEV_TYPE_S3_MODULE, true, rms);
    prox_wakeup_udp_start_det_window(on_det_result);
}
```

### 12.6 注意事项

- 就近唤醒需多台设备处于同一局域网，且路由器不能屏蔽组播（`239.0.0.100:10086`）；部分 AP 的「AP 隔离」会导致仲裁永远只有本机。
- RMS 拟合参数是**编译期**按厂商宏确定的（`CONFIG_VENDOR_HUIDA_TOILET` / `CONFIG_VENDOR_HUIPU_DESK_LAMP` / `CONFIG_VENDOR_MULINSEN_TRACK_SOCKET`，其余为默认 `param1=100000`），运行时用 `prox_wakeup_mic_set_rms_params()` 覆盖；`dev_info.h` 里的 `func_type`/`param1`/`param2`/`param3` 四个 KV key 当前**没有任何代码读写**，不要以为改 NVS 能调整阈值。
- 就近唤醒默认开关同样由厂商宏决定（上述三家为 `true`，其余 `false`），运行时开关由 `voice_wakeup_nearby_set()` 控制。
- 检测窗宽度：UDP 通道 `300 ms`，BLE 通道（未编译）`1000 ms`，两者不可混用。
- 详细仲裁算法见 [prox-wakeup.md](prox-wakeup.md)。

---

## 13. scheduler —— 定时任务调度

### 13.1 模块说明

`scheduler/` 包含两层：

- `device_timer.c/h`：**面向云端物模型**的设备定时器，维护 24 个定时（`piid` 10～33）+ 1 个倒计时（`piid` 100），`TIMER_PROP_MAX_NUM = 25`，配置持久化到 NVS `timer_blob`。
- `timer_scheduler.c/h`：**通用单次任务调度器**，一条按到期时间升序的双向链表 + 一个轮询任务（`timer_s`），`MAX_TIMER_TASK_COUNT = 25`、任务名上限 32 字节。
- `utlist.h`：uthash 的链表宏子集（BSD-1-Clause）。

> 当前调度器只实现了 `TIMER_TYPE_ONESHOT`；`TIMER_TYPE_PERIODIC`/`DELAY`/`WEEKLY`/`MONTHLY` 枚举保留但 `calculate_next_execution()` 未实现，建了也不会按期触发。

### 13.2 API 列表（device_timer.h，逐字）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int device_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid)` | 设置/更新一个设备定时或倒计时 | `0` 成功；`-1` 失败（任务创建失败等） |
| `timer_prop_t *device_get_timer(uint32_t piid)` | 取指定 `piid` 的配置槽位 | 槽位指针；`piid` 不在 10～33 且不等于 100 时 `NULL` |
| `esp_err_t device_timer_init(void)` | 初始化设备定时器并从 NVS 恢复 | `ESP_OK` 成功；首次上电无 `timer_blob` 时为 `ESP_ERR_NVS_NOT_FOUND` |
| `int set_timer_props(void)` | 把 `timer_props[]` 整体写回 NVS | `0` 成功 |
| `int get_timer_props(void)` | 从 NVS 读回 `timer_props[]` | `0` 成功 |
| `int timer_props_reset(void)` | 清空 NVS 定时配置并 `memset` 槽位 | `0` 成功 |

配置结构 `timer_prop_t`：`uint32_t timestamp_sec`、`uint32_t countdown_sec`、`uint32_t timer_id`、`uint32_t piid`、`bool on_off`、`bool valid`、`bool is_countdown`。

### 13.3 API 列表（timer_scheduler.h，逐字）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `void timer_scheduler_task(void *arg)` | 调度器主循环任务体（`timer_s` 的任务函数） | 无 |
| `timer_task_t *create_oneshot_task_delay(const char *name, uint32_t delay_seconds, timer_scheduler_callback timer_cb, void *user_data)` | 创建 `delay_seconds` 秒后触发的单次任务 | 任务指针；`NULL` 失败（名字过长/超上限） |
| `timer_task_t *create_oneshot_task_timestamp(const char *name, uint32_t timestamp, timer_scheduler_callback timer_cb, void *user_data)` | 创建在绝对时间戳触发的单次任务 | 任务指针；`NULL` 失败 |
| `int delete_oneshot_task(uint32_t id)` | 按任务 ID 删除单次任务 | `0` 成功 |
| `esp_err_t timer_manager_init(void)` | 初始化调度器并启动 `timer_s` 任务 | `ESP_OK` 成功 |
| `esp_err_t timer_manager_init_evloop(void)` | 以 evloop 模式初始化（**实现被 `#ifdef EVLOOP_REPORT` 屏蔽，不可链接**） | 声明为 `ESP_OK`，实际链接失败 |
| `esp_err_t timer_manager_stop_evloop(void)` | 停止 evloop 模式（同上，不可链接） | 同上 |

回调与结构：`typedef void (*timer_scheduler_callback)(void *user_data);`
`timer_task_t`：`uint32_t id`、`char name[TIMER_MAX_TASK_NAME_LEN]`、`timer_scheduler_callback callback`、`void *user_data`、`bool enable`；
`timer_scheduler_t`：`uint8_t type` + `union { struct { uint32_t timestamp; } oneshot; } config;`；
`timer_task_node_t`：`task`、`scheduler`、`last_executed`、`next_execution`、`execution_count`、`prev`、`next`。
任务类型 `timer_type_t`：`TIMER_TYPE_PERIODIC`、`TIMER_TYPE_DELAY`、`TIMER_TYPE_WEEKLY`、`TIMER_TYPE_MONTHLY`、`TIMER_TYPE_ONESHOT`、`TIMER_TYPE_COUNT`。

> 旧文档中的 `device_timer_start(int id, int period_ms, void (*cb)(void *), void *arg)`、`device_timer_stop(int id)`、`timer_scheduler_init(void)`、`timer_scheduler_add(int delay_ms, ...)` **一个都不存在**，请改用上表。

### 13.4 使用示例

```c
#include "timer_scheduler.h"
#include "device_timer.h"

static void on_timer(void *user_data)
{
    joyinside_log_info("timer fired");
}

void timer_demo(void)
{
    /* 1. 初始化调度器（内部创建 timer_s 任务） */
    timer_manager_init();

    /* 2. 5 秒后触发一次（没有"周期"语义，需要周期请自行重建） */
    timer_task_t *task = create_oneshot_task_delay("demo", 5, on_timer, NULL);
    if (task) {
        delete_oneshot_task(task->id);   /* 需要取消时按 id 删除 */
    }

    /* 3. 设备定时需走 device_set_timer()，piid 10~33 为定时、100 为倒计时 */
    device_timer_init();
    device_set_timer(10, 0, 60, true, true);   /* piid=10，60 秒倒计时 */
}
```

### 13.5 注意事项

- 定时器回调在 `timer_s` 任务上下文中执行，应避免长时间阻塞；单次任务在回调返回后即被摘除。
- 任务名长度 `>= 32` 会被拒绝（返回 `NULL`）；设备定时器统一用 `"timer"`。
- 设备定时配置持久化于 NVS `timer_blob`；`timer_props_reset()` 只清 NVS 与内存槽位，**不会摘除调度器中已建的任务**，清空后应逐个 `delete_oneshot_task()`。
- `timer_id` 不持久化：重启后按 ID 删除只在本轮运行内可靠。
- `device_set_timer()` 不校验 `piid` 范围，非法 `piid` 会造成数组越界，业务侧必须只经 `service_timer_write()` 已校验的 10～33 / 100 传入。
- `timer_manager_init_evloop()` / `timer_manager_stop_evloop()` 仅有声明无实现，调用会在链接阶段报未定义符号。

---

## 14. recorder —— UDP 录音调试

### 14.1 模块说明

`recorder/udp_recorder.c` 提供**双路 UDP 录音旁路**：原始 MIC 与 AFE 处理后数据同时经 UDP 发给 PC，PC 侧写成两路 WAV 对比。设计为 AFE 链路上的可热开关 tap——PC 用 UDP 心跳（端口 `3333`）开关录音并发现设备，录音数据走端口 `3334` 流式发送；关录音时 `feed_*` 只读一个标志即返回，对实时音频任务近乎零开销。

> **该文件未列入 `main/CMakeLists.txt` 的 `SRCS`，当前固件不包含这些符号。** 直接调用会链接失败；需要时请自行把 `recorder/udp_recorder.c` 加入 `SRCS` 并在 `audio.c` 的采集路径中插入 tap。

### 14.2 API 列表（udp_recorder.h，逐字）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `void udp_recorder_init(void)` | 在 `app_main()` 调用一次：起心跳监听 + 发送任务（内部自行等 WiFi 就绪） | 无 |
| `bool udp_recorder_is_recording(void)` | tap 入口先查此标志，极轻量 | PC 已请求录音且对端已知时 `true` |
| `void udp_recorder_feed_raw(const int16_t *buf, int samples_per_ch, int channels)` | 原始 MIC tap（`feed_Task` 调用），TDM 交错 int16 | 无 |
| `void udp_recorder_feed_afe(const int16_t *buf, int bytes)` | AFE 处理后 tap（`w_detect_Task` 调用），单通道 int16 | 无 |
| `void udp_recorder_mark_wakeup(void)` | 唤醒发生时调用：给下一包 AFE 数据打唤醒标记 | 无 |

### 14.3 使用示例

```c
#include "udp_recorder.h"

/* app_main() 中初始化一次 */
void recorder_demo(void)
{
    udp_recorder_init();     /* 内部起心跳(3333)/数据(3334)任务 */
}

/* 采集回调里按需 tap */
void on_mic_frame(const int16_t *tdm_buf, int samples_per_ch, int channels)
{
    if (udp_recorder_is_recording()) {
        udp_recorder_feed_raw(tdm_buf, samples_per_ch, channels);
    }
}
```

### 14.4 注意事项

- 该模块**仅用于调试**，量产固件应关闭以避免带宽与隐私问题。
- 当前未参与编译（见 14.1 提示）；旧文档中的 `udp_recorder_init(const char *ip, int port)` / `udp_recorder_send(uint8_t *, int)` / `udp_recorder_deinit(void)` 均不存在。
- 录音开关由 PC 侧心跳驱动，设备端不提供「直接指定目标 IP」的接口。
- 完整抓包流程与 PC 侧工具见 [debug-tools.md](debug-tools.md)。

---

## 15. cron_alarm —— 定时闹钟

### 15.1 模块说明

`cron_alarm.c/h` 基于 `esp_cron` 组件实现闹钟任务管理，支持增删改查、使能控制、播放模式/时间模式选择与持久化。

- 最多 `ALARM_JOB_MAX = 24` 个闹钟。
- **持久化位置为 SPIFFS，不是 NVS**：每个闹钟存为 `/v/a/alarm_<index>.job`（`ARALRM_JOB_FILE_DIR = "/v/a"`），内容为 `schedule` 字符串与 `enable`/`used`/`play_mode`/`time_mode`/`alarm_text` 等字段的二进制/定长记录。
- 系统提示音为 `/v/a/alarm.mp3`（`ALARM_SYSTEM_VOICE`），需随 `/v` 分区一起烧录。

### 15.2 API 列表（cron_alarm.h，逐字）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `joyinside_err_t cron_alarm_init()` | 初始化闹钟模块并加载 SPIFFS 中的 job 文件 | `JOYINSIDE_OK` 成功 |
| `joyinside_err_t cron_alarm_deinit()` | 反初始化 | `JOYINSIDE_OK` 成功 |
| `char *alarm_job_get_schedule(int job_index)` | 取指定闹钟的 cron 表达式 | 字符串；未初始化时 `NULL` |
| `bool alarm_job_get_enable(int job_index)` | 取使能状态 | 使能返回 `true` |
| `char *alarm_job_get_text(int job_index)` | 取闹钟文本 | 字符串；无则 `NULL` |
| `bool alarm_job_get_used(int job_index)` | 取是否已被占用 | 已用返回 `true` |
| `int alarm_job_get_mode(int job_index)` | 取时间模式（`time_mode`） | 模式值；未初始化返回 `0` |
| `int alarm_job_get_play_mode(int job_index)` | 取播放模式 | 播放模式值；未初始化返回 `0` |
| `void alarm_play_stop()` | 停止闹钟播放 | 无 |
| `joyinside_err_t cron_alarm_job_modify(int index, char *schedule, bool enable, bool used, uint8_t play_mode, uint8_t alarm_mode, int _alarm_text_len, char *_alarm_text)` | 新增/修改一个闹钟并落盘 | `JOYINSIDE_OK` 成功 |
| `joyinside_err_t cron_alarm_file_remove_all()` | 删除全部闹钟 job 文件 | `JOYINSIDE_OK` 成功 |

> 注意 `cron_alarm_job_modify()` 的 `schedule` 与 `_alarm_text` 都是 **`char *`（非 `const char *`）**，`play_mode`/`alarm_mode` 为 `uint8_t`（旧文档写作 `int`），且 `cron_alarm_init/deinit/file_remove_all` 返回 `joyinside_err_t` 而非 `int`。

### 15.3 使用示例

```c
#include "cron_alarm.h"

void alarm_demo(void)
{
    cron_alarm_init();

    /* 每天 07:30 的闹钟：index=0，使能+占用，play_mode=0，time_mode=0 */
    char schedule[] = "30 7 * * *";
    char text[]     = "起床";
    cron_alarm_job_modify(0, schedule, true, true, 0, 0,
                          strlen(text), text);

    /* 查询使能状态 */
    if (alarm_job_get_enable(0)) {
        joyinside_log_info("alarm 0 = %s", alarm_job_get_schedule(0));
    }

    /* 停止播放 */
    alarm_play_stop();
}
```

### 15.4 注意事项

- 闹钟依赖 NTP 同步的绝对时间，未同步时不应触发。
- cron 表达式格式为标准 5 段式（分 时 日 月 周）。
- 持久化在 **SPIFFS `/v/a/alarm_<index>.job`**（不是 NVS `timer_blob`）；`/v` 分区被重新烧录或格式化后闹钟会全部丢失，`cron_alarm_file_remove_all()` 会删除全部 job 文件。
- `index` 越界（`>= 24` 或 `< 0`）时 `cron_alarm_job_modify()` 直接返回错误，查询类接口返回默认值。
- 播放依赖 `/v/a/alarm.mp3`，缺失时只能静音提示。
- 与云端闹钟服务的属性映射（`SRV_ALARM_ID = 147`、`piid 10~33`）见 [cron-alarm.md](cron-alarm.md)。

---

## 16. mp3_stream —— MP3 流式解析

### 16.1 模块说明

`mp3_stream.c/h` 实现 MP3 流的增量解析：帧同步、ID3 标签跳过、VBR 头（Xing/VBRI）解析，并通过回调输出帧信息。缓冲区大小 `MP3_ACC_BUF_SIZE = 32 * 1024`。

### 16.2 数据结构

```c
#define MP3_ACC_BUF_SIZE  (32 * 1024)  /* 累积缓冲区大小，按需调整 */

typedef struct {
    uint8_t buf[MP3_ACC_BUF_SIZE];  /* 内嵌缓冲区，不是指针 */
    size_t  len;                    /* 当前有效数据长度 */
    bool    synced;                 /* 是否已建立帧同步 */
    bool    vbr_checked;            /* 是否已检查过 VBR 头 */
    bool    id3_skipped;            /* 是否已完成文件头 ID3 跳过 */
} mp3_stream_t;

typedef struct {
    int  bitrate;        /* kbps */
    int  samplerate;     /* Hz（注意字段名是 samplerate，不是 sample_rate） */
    int  padding;        /* 0 or 1 */
    int  frame_length;   /* 帧总长度(字节) */
    int  samples;        /* 每帧采样数 */
    int  version_index;  /* 0=MPEG1, 1=MPEG2/2.5 */
    int  layer_index;    /* 0=LayerI, 1=LayerII, 2=LayerIII */
    int  channel_mode;   /* 0=Stereo,1=JointStereo,2=DualChannel,3=Mono */
    bool is_mpeg1;
} mp3_frame_info_t;

typedef enum {
    VBR_NONE = 0,
    VBR_XING,   /* Xing(VBR) 或 Info(CBR，格式同 Xing) */
    VBR_VBRI,   /* Fraunhofer VBRI */
} mp3_vbr_type_t;

typedef struct {
    mp3_vbr_type_t type;
    uint32_t       total_frames; /* 0 = 未提供 */
    uint32_t       total_bytes;  /* 0 = 未提供 */
} mp3_vbr_info_t;

typedef void (*mp3_frame_cb)(const uint8_t *frame, int frame_len,
                             const mp3_frame_info_t *info, void *user);
typedef void (*mp3_vbr_cb)(const mp3_vbr_info_t *vbr, void *user);
```

### 16.3 API 列表（mp3_stream.h，逐字）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `mp3_stream_t *mp3_stream_init()` | 初始化解析器（**内部申请并返回指针**，不是传入 out 参数） | 解析器指针；`NULL` 失败 |
| `void mp3_stream_deinit(mp3_stream_t *st)` | 释放解析器 | 无 |
| `void mp3_stream_reset(mp3_stream_t *st)` | 复位解析状态并丢弃残留数据（动态切换数据源时用；须与 `feed` 互斥） | 无 |
| `void mp3_stream_feed(mp3_stream_t *st, const uint8_t *data, size_t size, mp3_frame_cb cb_frame, mp3_vbr_cb cb_vbr, void *user)` | 喂入数据并同步切帧（**返回 `void`，无消费字节数**） | 无 |

> 旧文档中的 `int mp3_stream_init(mp3_stream_t *s)`、`int mp3_stream_feed(...)`、`int` 返回的「消费字节数」**均不成立**：初始化返回 `mp3_stream_t *` 且无参数，`feed` 为 `void`。

### 16.4 使用示例

```c
#include "mp3_stream.h"

static void on_frame(const uint8_t *frame, int frame_len,
                     const mp3_frame_info_t *info, void *user)
{
    joyinside_log_info("frame: %d Hz, %d kbps, %d bytes",
                       info->samplerate, info->bitrate, frame_len);
    /* 把 frame/frame_len 送解码器（如 app_audio_mp3_feed(frame, frame_len)） */
}

void mp3_demo(const uint8_t *data, size_t len)
{
    mp3_stream_t *s = mp3_stream_init();   /* 返回指针 */
    if (!s) {
        return;
    }

    mp3_stream_feed(s, data, len, on_frame, NULL, NULL);  /* 无返回值 */

    mp3_stream_reset(s);   /* 换数据源：网络流 <-> 本地文件 */
    mp3_stream_deinit(s);
}
```

### 16.5 注意事项

- 解析器为**增量式**，可多次 `feed` 拼接不完整数据。
- 回调在 `feed` 调用栈内同步执行，回调中不可重入调用 `feed`；`mp3_stream_reset()` 也必须与 `feed` 互斥。
- 缓冲区固定 32 KB 且内嵌在 `mp3_stream_t` 内，对象本身较大（约 32 KB），**不要放在任务栈上**，应 `malloc`/静态分配或直接用 `mp3_stream_init()`。
- 超大 ID3 标签可能被截断（`id3_skipped` 标志可用于判断）。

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

### 17.3 API 列表（task_monitor.h，逐字）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `esp_err_t get_tasks_info(task_info_t *info_array, size_t *num_tasks)` | 获取任务信息数组（`*num_tasks` 入参为容量、出参为实际数量） | `ESP_OK` 成功；`ESP_ERR_NOT_SUPPORTED` 功能未开；`ESP_ERR_INVALID_SIZE` 数组太小；`ESP_FAIL` 其他错误 |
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
- `main.c` 的 `sys_monitor_task` 周期调用 `print_mem("monitor")`；控制台 `ps` 命令等价于 `print_mem()` + `print_tasks_info()`。
- 采集脚本与判读方法见 [debug-tools.md](debug-tools.md)。

---

## 18. ota —— 模组 OTA

### 18.1 模块说明

`ota/` 负责 **ESP32-S3 模组自身固件**的 OTA：按 URL 下载整包固件边下边 `esp_ota_write()`，首片数据以 HTTP `Content-Length` 作为总长计算进度，支持断点续传（最多重试 3 次、间隔 4 秒）与可选 MD5 校验，成功后 `esp_ota_set_boot_partition()` 切换分区并重启，失败则放弃写入并重启回旧固件。

- 只负责模组自身升级；MCU 透传升级在 `uart_protocol/xmodem_ota.c`（见 [§11.5](#115-api-列表xmodem_otah)）。
- 升级来源（云端 action）在 `xiot_cloud/cloud.c`，状态上报在 `xiot_cloud/ota_message.c`。
- 与 MCU 升级通过 `ota_active_type_t` 互斥，避免两条通道同时写 flash。

> 实现细节、下载流程、A/B 分区与回滚语义**不在本文重复**，请见 [OTA.md](OTA.md)；MCU 侧见 [MCU_OTA.md](MCU_OTA.md)。

### 18.2 API 列表（ota.h，逐字）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `void ota_start(const char *url, ota_cb_t cb, char *md5, void *usr_data)` | 启动模组 OTA：下载 `url`，进度/结果经 `cb` 回调；`md5` 传 32 位十六进制串启用校验，传 `NULL` 跳过 | 无（异步执行，线程句柄存于模块内） |
| `ota_type_t ota_active_type_get(void)` | 取当前正在执行的升级类型 | `ota_type_t` |
| `void ota_active_type_set(ota_type_t type)` | 设置当前升级类型（模组/MCU 互斥标记） | 无 |
| `void *ota_thread_handle_get(void)` | 取 OTA 线程句柄（未运行时为 `NULL`） | 线程句柄 |

回调签名：`typedef void (*ota_cb_t)(void *usr_data, int ota_state, int result, int percent);`

### 18.3 枚举

OTA 状态 `ota_state`（`ota_cb_t` 的 `ota_state` 参数）：

| 枚举值 | 值 | 说明 |
| --- | --- | --- |
| `OTA_STATE_INIT` | `0` | 初始化 |
| `OTA_STATE_IN_PROGRESS` | `1` | 下载/写入中（`percent` 有效） |
| `OTA_STATE_SUCCESS` | `2` | 成功 |
| `OTA_STATE_FAIL` | `3` | 失败（`result` 给出原因） |

结果码 `OTA_STATE_RESULT_*`（`ota_cb_t` 的 `result` 参数，注意数值不连续）：

| 枚举值 | 值 | 说明 |
| --- | --- | --- |
| `OTA_STATE_RESULT_SUCCESS` | `0` | 成功 |
| `OTA_STATE_RESULT_DOWNLOAD_FAILED` | `1` | 下载失败 |
| `OTA_STATE_RESULT_VERFICATION_FAILED` | `2` | 校验失败 |
| `OTA_STATE_RESULT_UPDATE_FAILED` | `3` | 升级失败 |
| `OTA_STATE_RESULT_WRONG_DID` | `4` | DID 不匹配 |
| `OTA_STATE_RESULT_WRITE_FLASH_FAILED` | `5` | 写 flash 失败 |
| `OTA_STATE_RESULT_VERSOIN_VERFICATION_FAILED` | `6` | 版本校验失败（枚举名拼写为 `VERSOIN`） |
| `OTA_STATE_RESULT_DUPLICATE_KEY` | `16` | 重复任务 |
| `OTA_STATE_RESULT_RECORD_TIMEOUT` | `17` | 记录超时 |
| `OTA_STATE_RESULT_INVAILD_PARAMS` | `241` | 非法参数（枚举名拼写为 `INVAILD`） |

升级类型 `ota_type_t`：

| 枚举值 | 值 | 说明 |
| --- | --- | --- |
| `OTA_TYPE_NONE` | `0` | 无升级 |
| `OTA_TYPE_MODULE` | `1` | 模组（ESP32-S3）自身固件 |
| `OTA_TYPE_MCU` | `2` | MCU 固件（走 XMODEM 透传） |

### 18.4 使用示例

```c
#include "ota.h"

static void on_ota(void *usr_data, int ota_state, int result, int percent)
{
    switch (ota_state) {
    case OTA_STATE_IN_PROGRESS:
        joyinside_log_info("ota %d%%", percent);
        break;
    case OTA_STATE_SUCCESS:
        joyinside_log_info("ota success, rebooting");
        break;
    case OTA_STATE_FAIL:
        joyinside_log_err("ota fail: result=%d", result);
        break;
    default:
        break;
    }
}

void ota_demo(const char *url)
{
    /* 模组自身升级：与 MCU 升级互斥 */
    ota_active_type_set(OTA_TYPE_MODULE);
    ota_start(url, on_ota, "0123456789abcdef0123456789abcdef", NULL);
}
```

### 18.5 注意事项

- `ota_start()` 是**异步**的：它创建 OTA 线程后立即返回，结果只经回调给出；需要等待完成请轮询 `ota_thread_handle_get()` 是否为 `NULL`。
- 同一时刻只允许一个 OTA 任务，重复调用会被已有线程拒绝。
- 成功后设备会**自动重启**；`OTA_STATE_SUCCESS` 回调里不要再执行长耗时操作。
- `md5` 必须是 32 位十六进制字符串才启用校验，其他长度按「不校验」处理。
- 升级期间不要断电；中断后重新发起会按已写偏移续传。

---

## 19. lat_probe —— 端到端时延探针

### 19.1 模块说明

`lat_probe.c/h` 是**纯打点模块**：全程只用本地单一时钟（`esp_timer`），不依赖云端任何字段、不做跨机时钟比较，只记录同一轮内几个锚点，由脚本侧做差得到 W / X / Y / E2E。

```text
 唤醒词检出   开麦        用户闭嘴         IS_FINAL        首个 TTS binary
      │         │             │                │                  │
      ├─── W ───┤             ├─────── X ──────┼──────── Y ───────┤
      │         │             │                │                  │
  WAKEUP_START  │        AFE VAD_END     d_asr_func 入口    WS BINARY 回调
                │
        chat_capture_set(true)
```

- **W** = 唤醒后开麦门控延迟（邻近唤醒仲裁窗 + 帧对齐）。**仅在「唤醒词冷启动轮」有定义**：连续对话轮由 VAD 开轮、麦本就开着，无 `false→true` 边沿，W 为 `n/a`。
- **X** = 云端静音判定 + ASR 出终结果。起点比用户真实闭嘴晚约 `vad_min_noise_ms`（当前约 300 ms），这是 AFE VAD 的固有语义，报数时必须同时声明该配置值，否则数据不可比。
- **Y** = LLM 首 token + TTS 合成首包 + 下行。
- **E2E** = X + Y（脚本侧由同轮 X、Y 相加得到，模块本身不计算）。
- 由业务阻塞（UART 同步写、`printf`、`rb_write` 死等）造成的时延**一律保留**在 X / Y 内——那是用户真实等待的组成部分，不予剔除。
- 整个模块受 `CONFIG_TD_ENABLE_DEBUG_LOG` 控制，关闭时 `lat_probe.c` 是空翻译单元，头文件把全部接口降级为空宏。

### 19.2 API 列表（lat_probe.h，逐字）

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `uint32_t lat_now_ms(void)` | 取当前单调时刻（ms，源自 `esp_timer_get_time()`） | 毫秒时刻 |
| `void lat_turn_begin(void)` | 开启新一轮测量：轮次号 `+1` 并清空本轮所有锚点 | 无 |
| `uint32_t lat_get_turn_id(void)` | 取当前轮次号（供 `SEND_SLOW` 等旁路打点归轮）；`0` 表示尚未开轮 | 轮次号 |
| `void lat_mark_wakeup(void)` | W 起点：AFE 检出唤醒词（须在 `lat_turn_begin()` 之后调用） | 无 |
| `void lat_mark_capture_open(void)` | W 终点：上行采集门控 `false→true` 边沿，由 `chat_capture_set()` 内部调用 | 无 |
| `void lat_mark_vad_end(void)` | X 起点：AFE 判定用户闭嘴（一轮内多次触发时后一次覆盖前一次） | 无 |
| `void lat_mark_asr_final(uint32_t t_final_ms)` | X 终点 / Y 起点：收到本轮首条 ASR `IS_FINAL`，`t_final_ms` 为调用方在 JSON 解析完成处取得的局部时刻 | 无 |
| `void lat_mark_tts_bin(void)` | Y 终点：本轮首个 TTS 二进制帧到达 | 无 |

`CONFIG_TD_ENABLE_DEBUG_LOG` 关闭时的宏等价物（逐字取自头文件）：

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

### 19.3 打点调用点（固件内已接入）

| 锚点 | 调用位置 |
| --- | --- |
| `lat_turn_begin()` + `lat_mark_wakeup()` | `audio.c` 唤醒词检出分支 |
| `lat_mark_vad_end()` | `audio.c` AFE `VAD_END` 事件 |
| `lat_mark_capture_open()` | `joyinside_global.c` 的 `chat_capture_set()` 内（覆盖邻近唤醒仲裁/直开麦/唤醒主路径/持续对话重开麦全部路径） |
| `lat_now_ms()` + `lat_mark_asr_final()` | `joyinside.c` ASR 结果 JSON 解析完成处 |
| `lat_mark_tts_bin()` | `joyinside.c` WebSocket BINARY 回调 |
| `lat_get_turn_id()` | `audio.c` 的 SEND_SLOW 旁路打点归轮 |

日志形如 `[LAT] t<turn> wakeup=<ms>`、`[LAT] t<turn> W=<ms>ms`、`[LAT] t<turn> vad_end=<ms>`。

### 19.4 使用示例

```c
#include "lat_probe.h"
#include "sdkconfig.h"

void on_wake_word_detected(void)
{
    lat_turn_begin();     /* 必须先开轮，否则 W 无起点 */
    lat_mark_wakeup();    /* W 起点 */
}

void on_asr_json_parsed(void)
{
    uint32_t t_final_ms = lat_now_ms();   /* 取局部量，避免后续阻塞污染时刻 */
    lat_mark_asr_final(t_final_ms);       /* X 终点 / Y 起点 */
}

void on_first_tts_binary(void)
{
    lat_mark_tts_bin();                   /* Y 终点 */
}
```

### 19.5 注意事项

- 一整轮必须从 `lat_turn_begin()` 开始，否则 `lat_get_turn_id()` 返回 `0`，脚本侧按「不可归轮」降级处理。
- `lat_mark_asr_final()` 的入参必须是**调用方在解析完成处取得的局部时刻**，不要在现场再取一次 `lat_now_ms()`，否则会把解析耗时算进 X。
- 锚点写方分布在 AFE 事件线程与 WS 回调线程，读方在同一函数内，均为单字 `uint32_t` + `volatile`，无需加锁；但**不要跨线程组合差值**。
- 该模块默认关闭（`CONFIG_TD_ENABLE_DEBUG_LOG=n`），量产固件应保持关闭以免日志挤占串口带宽。
- 采集脚本、`vad_min_noise_ms` 声明方式与判读方法见 [debug-tools.md](debug-tools.md)。

---

## 附录 A：初始化顺序

`app_main()` 中实际的初始化顺序（逐项对应源码，不可随意调整）：

```text
1.  提升 main_task 优先级至 12
2.  _global 分配 + memset（全局状态）
3.  cJSON_InitHooks()             cJSON 走 PSRAM
4.  joyinside_kv_init()           NVS
5.  flash_mount_init()            SPIFFS 挂载（/v, /mcu）
6.  joyinside_event_init(0)       事件总线
7.  uart_init() / uart_handler()  串口
8.  joyinside_timer_init()        软件定时器
9.  board_init()                  板级
10. read_init_info()              读取全双工/连续对话/音量/增益/日志等级/运行模式
11. set_default_product_info()    CONFIG_VENDOR_DEMO 或 USE_TEST_PID 时写入内置凭据
12. board_enable_input()/board_enable_output(false)          输入输出门控
13. run_mode == 0 分支：
      audio_init(0) / wifi_manager_init() / device_timer_init()
      cron_alarm_init() / joyinside_book_init() / set_default_vol()
      global_timer 创建（3s）、JOYINSIDE_WAKEUP_EVENT 注册、chat_timer 创建
      joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK) / console_repl_start()
    否则：audio_init(1) + system_status_set(JOYINSIDE_SYSTEM_STATUES_NOT_WORK)
14. 注册事件处理表 events[]
15. sys_monitor_task 创建        系统监控（128K 栈，PSRAM）
16. while (1) joyinside_event_run()    进入事件循环（不返回）
```

> `prepare_init_task()`（`request_public_config` / `request_dev_cert` / `request_botid`）由 `JOYINSIDE_EVENT_PROPARE_INIT` 事件驱动，不在 `app_main()` 的同步流程里。

## 附录 B：事件 ID 速查

见 [§3.2 事件 ID 速查](#32-事件-id-速查)。

## 附录 C：KV key 速查

见 [§6.2 KV key 速查](#62-kv-key-速查)。

---

## 相关文档

- [主页](index.md) — 文档导航与版本说明
- [API 参考](api-reference.md) — 跨模块 API 索引
- [音量与音频管线](audio-pipeline.md) — `audio` / `board` 的采集播放链路
- [UART 协议规范](uart-protocol.md) — 模组与 MCU 的帧格式、命令字表
- [闹钟与 esp_cron](cron-alarm.md) — 闹钟 job 文件与物模型映射
- [定时器与调度器](scheduler.md) — `device_timer` / `timer_scheduler` 的实现细节
- [就近唤醒](prox-wakeup.md) — UDP 组播仲裁算法与参数
- [JoyInside 云连接](Joyinside.md) — 鉴权、WebSocket 与时序
- [模组 OTA](OTA.md) — 下载、A/B 分区、回滚语义
- [MCU OTA](MCU_OTA.md) — XMODEM 透传升级流程
- [调试工具](debug-tools.md) — 录音旁路、时延探针、任务/socket 监控
- [Components 模块 API](components.md) — `xcp_client`、`audio_processor` 等
- [工具库（joyinside_timer / joyinside_kv）](util.md) — 事件总线与 KV 封装
- [日志组件](log.md) — 日志等级与输出
- [构建与发布](build-and-release.md) — 固件版本与产物
- [快速开始](quick-start.md) — 配网、烧录与串口调试

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
