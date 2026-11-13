/* US673 语音协处理器驱动（CIAS 协议，UART2 1 Mbps）；本文件只放声明。 */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "driver/uart.h"
#include "driver/gpio.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* ── 公共声明：常量和类型 ────────────────────────────────────────────── */

/* 单次 drv_us673_play_feed() 允许的最大负载，也是 CIAS 线上数据上限。
 * 更大的数据必须由调用方拆开；这个值同时是 svc_ai_cloud 拆分 BINARY 帧的唯一来源。 */
/* 单次流式写入的最大字节数 */
#define DRV_US673_FEED_MAX_LEN                                                1024

/* 下行播放环形缓冲区容量，以及服务层和驱动层共用的安全高水位。 */
/* 下行播放环容量 */
#define DRV_US673_PLAY_RING_BYTES                                             (2 * 1024 * 1024)
/* 播放环背压高水位：给播放端留出 128 KB 余量，服务层和驱动层共用这个门限。 */
#define DRV_US673_PLAY_RING_HIGH_WATER_BYTES \
    (DRV_US673_PLAY_RING_BYTES - 128 * 1024)

/* 估算不出文件码率时，按约 10 秒的 128 kbps MP3 取预缓冲门限。 */
/* 书流预缓冲回退门限 */
#define DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES                               (160 * 1024)

/* 上层回调集合，都在驱动的 RX 或播放上下文里执行，必须短且不能阻塞。
 * data 和 len 是回调携带的数据，ctx 是调用方自己的上下文；
 * 返回 bool 的是状态查询回调，返回 true 表示对应能力或状态已经启用。 */
typedef struct
{
    void (*on_wake)(void *ctx);                                               /*!< 上报唤醒词 */
    void (*on_offline_keyword)(const uint8_t *data, uint16_t len, void *ctx); /*!< 本地命令词 0x0309 */
    void (*on_offline_asr_timeout)(void *ctx);                                /*!< 本地识别窗口结束 0x0120 */
    void (*on_uplink_ready)(void *ctx);                                       /*!< 一个 opus 包已进上行队列 */
    void (*on_reply_finished)(void *ctx);                                     /*!< 云端回复播放完成 0x020d */
    void (*on_restarted)(void *ctx);                                          /*!< US673 主动上报重启 */
    bool (*audio_enabled)(void *ctx);                                         /*!< MIC/唤醒启用？NULL=true */
    bool (*chat_active)(void *ctx);                                           /*!< 在对话中？NULL 为 false */
    bool (*multi_dialogue)(void *ctx);                                        /*!< 全双工？NULL 为 true */
    void *ctx;                                                                /*!< 回调上下文 */
} drv_us673_config_t;

/* 本地声学测试要录哪两路信号。 */
typedef enum
{
    /* 双声道：CH1 MIC 原声，CH2 AEC 参考 */
    DRV_US673_RECORD_RAW_REF = 1,
    /* 双声道：CH1 MIC 原声，CH2 AEC 输出 */
    DRV_US673_RECORD_RAW_AEC = 2,
} drv_us673_record_mode_t;

/* 0x0123 每帧固定携带的 PCM 字节数。 */
#define DRV_US673_RECORD_FRAME_BYTES                                          1024 /*!< 单帧 PCM 负载字节数 */

/* 一帧声学测试录音数据。 */
typedef struct
{
    /* CIAS fill_data 里的连续帧序号 */
    uint32_t sequence;
    uint8_t data[DRV_US673_RECORD_FRAME_BYTES];                               /*!< 16k/16bit/双声道交织 PCM */
} drv_us673_record_frame_t;

/* 处理 US673 OTA 命令字（0x05xx）范围的入站帧。 */
typedef void (*drv_us673_ota_frame_cb_t)(uint16_t cmd, const uint8_t *data, uint16_t len, void *ctx);

/* 接收从 US673 转发到 PC 的原始字节。 */
typedef void (*drv_us673_host_sink_cb_t)(const uint8_t *data, int len);

/* ── 内部声明：协议常量、类型和共享变量 ──────────────────────────────── */

/* ── CIAS 线上协议（US673）──────────────────────────────────────────────── */

/* 链路使用的 UART 控制器 */
#define CIAS_UART_NUM                                                         UART_NUM_2
#define CIAS_UART_TX_PIN                                                      17 /*!< UART 发送引脚 */
#define CIAS_UART_RX_PIN                                                      18 /*!< UART 接收引脚 */
#define CIAS_UART_BAUD                                                        1000000 /*!< UART 波特率 */
/* UART 驱动缓冲区字节数 */
#define CIAS_UART_BUF_SIZE                                                    2048

/* 线上小端序 A5 A5 5A 5A */
#define CIAS_STANDARD_MAGIC                                                   0x5A5AA5A5
/* 单帧负载上限 */
#define CIAS_MAX_DATA_LEN                                                     DRV_US673_FEED_MAX_LEN
/* CIAS 帧缓冲区容量 */
#define CIAS_FRAME_BUF_LEN                                                    (CIAS_MAX_DATA_LEN + 16 + 16)
/* 单帧播放数据上限 */
#define PLAY_DATA_MAX_LEN                                                     DRV_US673_FEED_MAX_LEN
#define ENCODE_DATA_MAX_LEN                                                   256 /*!< 单包上行编码上限 */

/* 播放环容量 */
#define PLAY_RING_BUF_SIZE                                                    DRV_US673_PLAY_RING_BYTES
#define ENCODE_DATA_QUEUE_LEN                                                 50 /*!< 上行编码包队列深度 */
#define CIAS_TX_QUEUE_LEN                                                     8 /*!< 发送队列深度 */

/* 连续超时几次算编解码挂住 */
#define CODEC_HANG_TIMEOUTS                                                   6

/* MP3 解码类型值 */
#define CIAS_DEC_TYPE_MP3                                                     0x00000001
/* Opus 编码类型值 */
#define CIAS_ENC_TYPE_OPUS                                                    0x00100000
/* PCM 解码：产测音调/回环用 */
#define CIAS_DEC_TYPE_PCM                                                     0x00000100
/* CIAS 编解码配置帧长度：类型、采样率各 4 字节，其余保留补零 */
#define CIAS_CODEC_CFG_LEN                                                    12
/* 产测与声学测试使用的 PCM 采样率 */
#define CIAS_PCM_SAMPLE_RATE_HZ                                               16000

/* 产测音频模式（drv_us673_factory_audio 的参数）。 */
/* 退出产测，恢复正常编解码 */
#define FACTORY_TONE_OFF                                                      0
/* 播 16 kHz 单声道 1 kHz 测试音 */
#define FACTORY_TONE_1KHZ                                                     1
/* 播 16 kHz 单声道静音数据 */
#define FACTORY_TONE_SILENCE                                                  2
/* 把 MIC 原始 PCM 回送到扬声器 */
#define FACTORY_LOOPBACK                                                      3

/* CIAS 帧头 fill_data 的业务标记。 */
/* 普通控制帧和非 MP3 数据 */
#define DEF_FILL                                                              0x12345678
#define MP3_FILL                                                              0x12345688 /*!< MP3 播放数据 */

/* 本驱动用到的 CIAS 命令字。 */
/* RX：唤醒词及可选 RMS */
#define BYLE_CODEC_WAKE_UP                                                    0x0102
/* RX：对话 Opus 或产测 PCM */
#define BYLE_CODEC_PCM_MIDDLE                                                 0x0105
/* RX：本轮麦克风数据结束 */
#define BYLE_CODEC_PCM_FINISH                                                 0x0106
/* RX：新一轮 VAD 开始 */
#define BYLE_CODEC_VAD_START                                                  0x0108
#define BYLE_CODEC_VAD_END                                                    0x0103 /*!< RX：VAD 检测结束 */
/* TX/RX：退出唤醒并停止采集 */
#define BYLE_CODEC_EXIT_WAKE_UP                                               0x0109
/* TX：不等唤醒词直接进采集 */
#define BYLE_CODEC_SET_ENTER_WAKE_UP                                          0x0114
/* TX：设置扬声器音量 */
#define BYLE_CODEC_SET_AUDIO_VOLUME                                           0x0117
/* TX/RX：设置或查询静音状态 */
#define BYLE_CODEC_SET_VOLUME_MUTE_STATE                                      0x0119
/* TX：设置上行编码格式 */
#define BYLE_CODEC_SET_ENC_TYPE                                               0x011D
/* TX：设置下行解码格式 */
#define BYLE_CODEC_SET_DEC_TYPE                                               0x011E
/* TX：打开或关闭本地唤醒 */
#define BYLE_CODEC_SET_WAKE_ENABLE                                            0x0121
/* TX：设置 MIC 与 AEC 增益 */
#define BYLE_CODEC_SET_MIC_AEC_GAIN                                           0x0122
/* TX：mode；RX：status+实际 mode */
#define BYLE_CODEC_SET_AUDIO_START_RECORD                                     0x011A
/* TX：空负载；RX：status */
#define BYLE_CODEC_SET_AUDIO_STOP_RECORD                                      0x011B
/* RX：fill 为序号，负载 1024B PCM */
#define BYLE_CODEC_RECORD_PCM_DATA                                            0x0123
/* TX：设置扬声器音量曲线 */
#define BYLE_CODEC_SET_VOLUME_CURVE                                           0x0124
/* TX：灵敏度偏移，各 s8，单位 0.1 */
#define BYLE_CODEC_SET_VAD_SENSITIVITY                                        0x010A
/* RX：本地识别窗口超时 */
#define BYLE_CODEC_SEND_ASR_TIMEOUT                                           0x0120
/* RX：本地命令词 UTF-8 文本 */
#define BYLE_CODEC_CIAS_SEND_KEY_WORD                                         0x0309
/* TX：启动网络音频播放 */
#define BYLE_CODEC_NET_PLAY_START_CODEC                                       0x0201
/* RX：US673 要下一块播放数据 */
#define BYLE_CODEC_PLAY_DATA_GET                                              0x020a
/* TX：回一块播放数据 */
#define BYLE_CODEC_PLAY_DATA_RECV                                             0x020b
/* TX：本轮播放数据已发完 */
#define BYLE_CODEC_PLAY_DATA_END                                              0x020c
/* RX：中断确认或播放排空完成 */
#define BYLE_CODEC_PLAY_TTS_END                                               0x020d
#define BYLE_CODEC_INTERRUPT_TTS_PLAY                                         0x0217 /*!< TX：中断当前播放 */
/* TX/RX：查询并返回固件版本 */
#define BYLE_CODEC_CIAS_GET_VERSION                                           0x0516
/* RX：音频子系统就绪通知 */
#define BYLE_CODEC_CIAS_AUDIO_SYS_READY                                       0x0601

/* CIAS OTA 和初始化命令；高频数据帧走 cias_log_frame 过滤。 */
/* TX：开始 US673 OTA */
#define BYLE_CODEC_CIAS_OTA_START                                             0x0501
/* TX：发一包固件数据 */
#define BYLE_CODEC_OTA_DATA                                                   0x0502
#define BYLE_CODEC_CIAS_OTA_SUCCESS                                           0x0503 /*!< RX：OTA 成功 */
/* RX：工厂阈值或芯片初始化上报 */
#define BYLE_CODEC_CIAS_FACTORY_TEST_ENG_THR_SET                              0x050C
#define BYLE_CODEC_CIAS_OTA_FAIL                                              0x050F /*!< RX：OTA 失败 */
#define BYLE_CODEC_CIAS_OTA_CHECKSUM_ERROR                                    0x0513 /*!< RX：OTA 校验失败 */
/* RX：确认上一包数据 */
#define BYLE_CODEC_OTA_DATA_OK                                                0x0514
#define BYLE_CODEC_CIAS_OTA_DATA_FINISH                                       0x0515 /*!< TX：OTA 数据发完 */

/* CIAS 帧头，按线上排布紧凑存放。 */
#pragma pack(1)
typedef struct
{
    uint32_t magic;                                                           /*!< 固定帧魔数 */
    uint16_t checksum;                                                        /*!< 帧头与负载校验值 */
    uint16_t type;                                                            /*!< 命令字 */
    uint16_t len;                                                             /*!< 负载字节数 */
    uint16_t version;                                                         /*!< 协议版本 */
    uint32_t fill_data;                                                       /*!< 命令相关的附加标记或序号 */
} cias_head_t;
#pragma pack()

/* 增量接收解析到了哪一步。 */
enum
{
    PARSE_STATE_MAGIC = 0,                                                    /*!< 找并收齐四字节魔数 */
    PARSE_STATE_HEADER,                                                       /*!< 收齐帧头并校验负载长度 */
    PARSE_STATE_DATA,                                                         /*!< 收齐负载并校验后分发 */
};

/* 一个上行编码包。 */
typedef struct
{
    int len;                                                                  /*!< 编码音频的有效字节数 */
    uint8_t data[ENCODE_DATA_MAX_LEN];                                        /*!< 上行编码音频数据 */
} encode_packet_t;

/* 一个待发送的 CIAS 帧。 */
typedef struct
{
    uint16_t total_len;                                                       /*!< 整帧总字节数 */
    bool ota_allowed;                                                         /*!< OTA 期间是否允许发 */
    bool owner_guarded;                                                       /*!< 是否按播放轮次校验 */
    uint32_t owner_gen;                                                       /*!< 建帧时记住的播放轮次 */
    uint8_t frame[CIAS_FRAME_BUF_LEN];                                        /*!< 完整 CIAS 帧数据 */
} cias_tx_frame_t;

/* 云播放排空看门狗时限。 */
/* 单位微秒 */
#define CLOUD_DRAIN_WDT_US                                                    (25 * 1000 * 1000)
/* 云对话回复轮次完全没有 GET 的时长上限；必须大于 US673 约 31 秒的 GET 看门狗。 */
/* 单位微秒 */
#define CLOUD_ROUND_IDLE_WDT_US                                               (40 * 1000 * 1000)
/* 降级起播最多等多久；US673 的 GET 看门狗约 31 秒。 */
/* 单位微秒 */
#define CIAS_BOOK_PREBUF_MAX_HOLD_US                                          (20 * 1000 * 1000)
/* 提示音抢占后恢复书流时补的静音帧数。 */
#define BOOK_SILENCE_FRAMES                                                   3 /*!< 静音帧个数 */
/* 单帧长度上限，覆盖 320 kbps/44.1 kHz 的 1045 字节；静音缓冲区按它分配。 */
#define BOOK_MP3_FRAME_MAX                                                    2048 /*!< 单帧字节数上限 */
/* 流首帧对扫描窗口，跨多次写入累计。 */
#define BOOK_LEAD_SCAN_MAX                                                    4096 /*!< 扫描窗口字节数 */
/* US673 电源控制引脚。 */
#define US673_POWER_PIN                                                       GPIO_NUM_9 /*!< 电源 GPIO */

/* CIAS 共享资源，由 drv_us673_init 创建、drv_us673_deinit 释放。 */
typedef struct
{
    QueueHandle_t tx_queue;                                                   /*!< 待发送 CIAS 帧队列 */
    QueueHandle_t encode_queue;                                               /*!< 待上云的编码音频队列 */
    SemaphoreHandle_t tx_mutex;                                               /*!< 保护 UART 发送和独占切换 */
    SemaphoreHandle_t audio_ready_sem;                                        /*!< 等 US673 启动握手完成 */
    TaskHandle_t rx_task;                                                     /*!< 串口接收任务句柄 */
    TaskHandle_t tx_task;                                                     /*!< 串口发送任务句柄 */
} drv_us673_cias_resources_t;

extern drv_us673_cias_resources_t s_cias_res;                                 /*!< CIAS 共享运行期资源 */
extern drv_us673_config_t s_cb;                                               /*!< 驱动回调配置快照 */

/* 本地刷机桥接：PC 原始字节透传给 US673。 */
/* 最长静默多久算桥接结束 */
#define BRIDGE_IDLE_TIMEOUT_US                                                (30 * 1000000)
extern const uint8_t BRIDGE_EXIT_MAGIC[8];                                    /*!< 完整匹配后退出桥接 */
extern volatile bool s_bridge_active;                                         /*!< 当前是否处于桥接 */
extern volatile int64_t s_bridge_last_us;                                     /*!< 最近一次收发时间 */
extern uint8_t s_bridge_exit_match;                                           /*!< 退出魔数已匹配的前缀长度 */
extern drv_us673_host_sink_cb_t s_bridge_host_sink;                           /*!< US673 到 PC 的数据回调 */

/* 一条 CIAS 发送请求的策略。 */
typedef struct
{
    bool ota_allowed;                                                         /*!< OTA 期间仍允许发这一帧 */
    /* 是否绑定 owner_gen 那个播放轮次 */
    bool owner_fixed;
    uint32_t owner_gen;                                                       /*!< 建帧时的播放轮次编号 */
    /* 队列满时最多等的节拍，0 为不等 */
    TickType_t wait_ticks;
} cias_send_options_t;

/* 播放控制码，全部由唯一的播放队列串行处理；顺序即内部兼容值。 */
enum
{
    PC_SET_BOOK,                                                              /*!< 进入或退出有声书数据源 */
    PC_RESET_OWNER,                                                           /*!< 播放轮次加一并清掉旧轮次 */
    PC_PLAY_END,                                                              /*!< 结束当前普通云播放轮次 */
    PC_PLAY_RESET,                                                            /*!< 清掉仍属于当前轮次的缓冲 */
    PC_FORCE_END,                                                             /*!< 同步强制结束有声书轮次 */
    /* 打开书流结束后的免唤醒采集 */
    PC_ARM_FOLLOWUP,
    PC_CLEAR_FOLLOWUP,                                                        /*!< 取消书流结束后的自动采集 */
    PC_UPLINK_BEGIN,                                                          /*!< 开始半双工上行阻塞窗口 */
    PC_UPLINK_CLEAR,                                                          /*!< 清除半双工上行阻塞窗口 */
    PC_REPLY_ALL_SENT,                                                        /*!< 普通 TTS 数据已全部入队 */
    PC_BOOK_ALL_SENT,                                                         /*!< 有声书章节数据已全部入队 */
    PC_SET_PREBUF,                                                            /*!< 更新有声书起播预缓冲门限 */
    PC_RECOVER,                                                               /*!< 同步重建当前书流轮次 */
    PC_DRAIN_TIMEOUT,                                                         /*!< 处理排空确认超时 */
    /* 清空播放状态并进 OTA 静默 */
    PC_OTA_BEGIN,
    /* 在播放 actor 里切产测模式 */
    PC_FACTORY_APPLY,
    /* 声学测试切 PCM 并启动播放 */
    PC_TEST_PCM_START,
    PC_TEST_PCM_FINISH,                                                       /*!< 声学测试标 EOF */
    PC_TEST_PCM_STOP,                                                         /*!< 声学测试中断并恢复 MP3 */
    /* 只清播放 actor 的测试状态 */
    PC_TEST_LOCAL_RESET,
};

/* ── 公共 API ────────────────────────────────────────────────────────── */

esp_err_t drv_us673_init(const drv_us673_config_t *config);
void drv_us673_deinit(void);

/* ── 提示音播放（最高优先级的生产者）───────────────────────────────────── */

bool drv_us673_play_prompt(const char *name);
bool drv_us673_wait_prompts_idle(uint32_t timeout_ms);

/* ── 流式生产者（云端 TTS 与有声书）────────────────────────────────────── */

void drv_us673_play_feed(const uint8_t *data, int len);
bool drv_us673_play_feed_book(const uint8_t *data, int len);
void drv_us673_play_end(void);
void drv_us673_play_reset(void);
bool drv_us673_book_recover(void);
bool drv_us673_book_force_end(void);
bool drv_us673_book_all_sent(void);
bool drv_us673_book_restart_pending(void);
bool drv_us673_wake_pending(void);
void drv_us673_wake_acknowledge(void);
bool drv_us673_book_drain_timed_out(void);
void drv_us673_reset_owner(void);
bool drv_us673_is_playing(void);
int drv_us673_pending_bytes(void);
bool drv_us673_set_book(bool is_book);
void drv_us673_set_book_prebuffer_bytes(int bytes);
bool drv_us673_is_book(void);
bool drv_us673_book_owns_player(void);
void drv_us673_arm_book_followup(void);
void drv_us673_clear_book_followup(void);

/* ── 半双工上行检查和回复完成信号 ──────────────────────────────────────── */

void drv_us673_uplink_block_begin(void);
void drv_us673_reply_all_sent(void);
void drv_us673_uplink_block_clear(void);

void drv_us673_set_chat_active(bool active);
bool drv_us673_is_multi_dialogue(void);
void drv_us673_set_multi_dialogue(bool multi);

/* ── 本地声学测试 ──────────────────────────────────────────────────────────
 * 录音模块独占 US673 的测试录音资源；控制接口在服务控制任务里调用，PCM 由 CIAS RX
 * 任务非阻塞投递，调用方用 recv 从私有队列取走整帧。 */

esp_err_t drv_us673_record_reserve(void);
void drv_us673_record_release(void);
bool drv_us673_record_reserved(void);
esp_err_t drv_us673_record_open(void);
void drv_us673_record_close(void);
esp_err_t drv_us673_record_start(drv_us673_record_mode_t mode, uint32_t timeout_ms);
esp_err_t drv_us673_record_stop(uint32_t timeout_ms);
int drv_us673_record_recv(drv_us673_record_frame_t *frame, uint32_t timeout_ms);
uint32_t drv_us673_record_queue_drops(void);
esp_err_t drv_us673_test_play_start(void);
bool drv_us673_test_play_feed(const uint8_t *data, int len);
esp_err_t drv_us673_test_play_finish(uint32_t timeout_ms);
esp_err_t drv_us673_test_play_stop(uint32_t timeout_ms);
esp_err_t drv_us673_record_force_reset(void);

/* ── 上行（录音）opus ───────────────────────────────────────────────────── */

int drv_us673_recv_encode(uint8_t *buf, int buf_len, int timeout_ms);
void drv_us673_encode_reset(void);

/* ── 控制与电源 ─────────────────────────────────────────────────────────── */

esp_err_t drv_us673_set_volume(uint8_t volume_100);
esp_err_t drv_us673_set_speaker_muted(bool muted);
esp_err_t drv_us673_get_speaker_muted(bool *muted);
void drv_us673_set_mic_aec_gain(uint8_t mic_gain, uint8_t aec_gain);
esp_err_t drv_us673_set_volume_curve(uint8_t type, const int32_t *params);
esp_err_t drv_us673_set_kws_sensitivity(int8_t wakeup_offset_01, int8_t cmd_offset_01);
esp_err_t drv_us673_set_wake_enable(bool enable);
bool drv_us673_get_wake_enable(void);
void drv_us673_ota_resume(void);
bool drv_us673_get_last_wake_rms(float *rms);
esp_err_t drv_us673_ota_begin(void);
void drv_us673_ota_abort(void);
bool drv_us673_is_ota_running(void);
bool drv_us673_mic_stop(void);
void drv_us673_power_on(void);
void drv_us673_power_off(void);

/* ── 产测音频 ────────────────────────────────────────────────────────────── */

void drv_us673_factory_audio(int mode);

/* ── US673 固件 OTA 帧通道（依赖倒置）─────────────────────────────────────
 * US673 升级复用 CIAS/UART2 链路（0x05xx）。OTA 状态机在 iot_us673_ota，
 * 驱动只提供原始帧通道，因此不需要 esp_ota、分区和 OTA 任务依赖。 */

void drv_us673_cias_send_raw(uint16_t cmd, const uint8_t *data, uint16_t len);
void drv_us673_set_ota_frame_handler(drv_us673_ota_frame_cb_t cb, void *ctx);

/* ── US673 本地刷机桥接（透传）─────────────────────────────────────────────
 * ESP32 在 PC 工具（drv_at_uart 的原生 USB）和 US673（UART2）之间透传原始字节。
 * 桥接期间关掉 ESP32 日志并暂停 CIAS 分帧；空闲约 30 秒或收到 8 字节退出魔数后重启。 */

void drv_us673_bridge_enter(void);
bool drv_us673_bridge_active(void);
void drv_us673_bridge_forward(const uint8_t *data, int len);
void drv_us673_set_bridge_host_sink(drv_us673_host_sink_cb_t cb);

/* ── 内部接口：扬声器静音（定义在 drv_us673_speaker.c）──────────────────── */

esp_err_t us673_speaker_init(void);
void us673_speaker_deinit(void);
void us673_speaker_on_mute_response(const uint8_t *data, uint16_t len);

/* ── 内部接口：播放引擎（定义在 drv_us673_play.c）────────────────────────── */

esp_err_t us673_play_init(void);
esp_err_t us673_play_start(void);
void us673_play_deinit(void);
void us673_play_on_get(void);
void us673_play_on_tts_end(void);
void us673_play_ota_begin(void);

/* ── 内部接口：提示音（定义在 drv_us673_prompt.c）────────────────────────── */

esp_err_t us673_prompt_init(void);
void us673_prompt_deinit(void);
bool us673_prompt_active(void);
void us673_prompt_mark_follow_feed(void);
void us673_prompt_clear_continuation(void);
void us673_prompt_engine_request(const uint8_t *data, uint16_t len);
bool us673_prompt_on_get(void);
bool us673_prompt_on_tts_end(void);
void us673_prompt_cancel_all(void);
void us673_prompt_tick(void);

/* ── 内部接口：播放引擎给提示音的窄接口 ─────────────────────────────────── */

bool us673_play_prompt_enqueue(const uint8_t *request, uint16_t len);
bool us673_play_prompt_prepare(uint32_t owner_gen,
                               bool took_book,
                               bool *resume_book);
bool us673_play_prompt_send_chunk(const uint8_t *data, int len);
bool us673_play_prompt_send_end(void);
void us673_play_prompt_drained(void);
void us673_play_prompt_complete(bool resume_book, bool follow_feed);
void us673_play_prompt_failed(bool resume_book, bool reset_ring);
void us673_play_prompt_timeout(const char *reason);
bool us673_play_factory_feed(const uint8_t *data, uint16_t len);
bool play_uplink_blocked(void);

/* ── 内部接口：驱动公共状态 ─────────────────────────────────────────────── */

bool cb_chat_active(void);
uint32_t play_owner_generation(void);
void play_factory_reset(void);
bool us673_running(void);
bool us673_transitioning(void);
void us673_mark_restarted(void);
void us673_mark_wake_pending(void);
void us673_clear_restarted(void);
void us673_clear_wake_pending(void);

/* ── 内部接口：OTA 通道（定义在 drv_us673_ota.c）────────────────────────── */

void us673_ota_reset(void);
esp_err_t us673_ota_takeover_locked(void);
bool us673_ota_release(void);
void us673_ota_dispatch_frame(uint16_t cmd, const uint8_t *data, uint16_t len);

/* ── 内部接口：产测音频（定义在 drv_us673_factory.c）────────────────────── */

esp_err_t us673_factory_init(void);
void us673_factory_deinit(void);
bool factory_audio_ready(void);
bool factory_audio_active(void);
bool factory_audio_loopback(void);
bool factory_audio_handle_wake(void);
bool factory_audio_handle_pcm(const uint8_t *data, int len);
int factory_audio_fill_pcm(uint8_t *buf, int cap);
void factory_audio_force_off(void);
bool us673_factory_request(int mode);
void us673_factory_apply(int mode);
void us673_factory_ctrl_complete(uint32_t seq, bool status);
bool us673_play_factory_post_ctrl(int mode, uint32_t sync_id);

/* ── 内部接口：普通麦克风上行（定义在 drv_us673_mic.c）──────────────────── */

void us673_mic_reset(void);
void us673_mic_handle_wake(const uint8_t *data, uint16_t len);
void us673_mic_handle_vad_start(void);
void us673_mic_handle_pcm(const uint8_t *data, uint16_t len);
void us673_mic_handle_asr_timeout(void);
void us673_mic_handle_keyword(const uint8_t *data, uint16_t len);

/* ── 内部接口：声学测试录音（定义在 drv_us673_record.c）───────────────────
 * on_ 开头的只能由 CIAS RX 任务调用，且不能阻塞。 */

esp_err_t us673_record_init(void);
void us673_record_deinit(void);
bool us673_record_active(void);
esp_err_t us673_play_test_force_idle(uint32_t timeout_ms);
void us673_record_force_idle(void);
void us673_record_recovery_complete(void);
void us673_record_on_start_ack(uint8_t status, uint8_t mode);
void us673_record_on_stop_ack(uint8_t status);
void us673_record_on_pcm(uint32_t sequence, const uint8_t *data, uint16_t len);

/* ── 内部接口：CIAS 协议层（定义在 drv_us673_cias.c）────────────────────── */

void cias_runtime_reset(void);
bool cias_send(uint16_t cmd,
               uint32_t fill,
               int len,
               const uint8_t *buf,
               const cias_send_options_t *options);
bool cias_parser_reset_sync(uint32_t timeout_ms);
void cias_set_link_quiesced(bool quiesced);
void cias_config_after_ready(void);
bool cias_recovery_config_after_ready(void);
void cias_tx_task(void *arg);
void cias_rx_task(void *arg);

/* ── 内部接口：有声书（定义在 drv_us673_book.c）─────────────────────────── */

esp_err_t us673_book_init(void);
void us673_book_deinit(void);
int us673_book_write_lead(const uint8_t *data, int len);
bool us673_book_lead_pending(void);
bool us673_book_eof(void);
bool us673_book_prebuffer_hold(int ring_used);
void us673_book_on_empty(void);
void us673_book_on_data_sent(void);
void us673_book_on_stream_reopened(void);
void us673_book_on_stream_started(void);
void us673_book_ctrl_set(bool is_book);
void us673_book_ctrl_all_sent(void);
void us673_book_ctrl_set_prebuffer(uint32_t bytes);
bool us673_book_ctrl_force_end(void);
bool us673_book_ctrl_recover(uint32_t owner_gen);
void us673_book_ctrl_complete(uint32_t seq, bool status);
void us673_book_ctrl_arm_followup(void);
void us673_book_ctrl_clear_followup(void);
void us673_book_on_owner_reset(void);
void us673_book_on_play_end(void);
void us673_book_on_uplink_begin(void);
void us673_book_on_uplink_clear(void);
bool us673_book_on_tts_end(bool cloud_done);
void us673_book_on_drain_timeout(void);
void us673_book_on_ota_begin(void);
bool us673_book_prompt_prepare(bool took_book);
bool us673_book_prompt_restore(bool resume_book);
void us673_book_prompt_drained(void);

/* ── 内部接口：播放引擎给有声书的窄接口（不暴露 s_play）────────────────── */

bool us673_play_book_post_ctrl(uint16_t ctrl, uint32_t arg);
bool us673_play_book_post_ctrl_sync(uint16_t ctrl, uint32_t arg, uint32_t sync_id);
bool us673_play_book_post_feed(const uint8_t *data, uint16_t len);
bool us673_play_book_channel_owned(void);
int us673_play_book_ring_used(void);
void us673_play_book_ring_write(const uint8_t *data, int len);
int us673_play_book_ring_peek(uint8_t *buf, int max_len);
void us673_play_book_ring_drop(int len);
bool us673_play_book_ring_prepend(const uint8_t *data, int len);
void us673_play_book_stat_add_in(int len);
void us673_play_book_prebuffer_timer_arm(void);
void us673_play_book_prebuffer_timer_disarm(void);
void us673_play_book_serve_get(void);
void us673_play_book_release_uplink(void);
bool us673_play_book_force_end_core(void);
bool us673_play_book_recover_core(uint32_t owner_gen);
void us673_play_book_restore_core(void);

#ifdef __cplusplus
}
#endif
