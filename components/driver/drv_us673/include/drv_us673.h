/*
 * drv_us673.h — US673 语音协处理器驱动（CIAS 协议经 UART2，1 Mbps）。
 *
 * 负责帧 TX/RX、US673 电源、唯一的下行播放器通道、上行 opus 队列和唤醒上报，
 * 不依赖云端或会话层。
 *
 * 仲裁约定：播放器严格唯一；提示音可抢占；云端/书流写入 2 MB PSRAM 环形缓冲区，
 * 由 US673 通过 GET 拉取；中止或结束前须重新检查所有权。
 */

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
extern "C" {
#endif

/**
 * @brief  所属方提供的回调（依赖倒置）；均可选，在驱动 RX/播放器上下文中执行，
 *         必须简短且不可阻塞
 */
typedef struct {
    void (*on_wake)(void *ctx);                              /*!< US673 上报唤醒词 */
    void (*on_offline_keyword)(const uint8_t *data, uint16_t len, void *ctx); /*!< 本地 ASR 文本 (0x0309) */
    void (*on_offline_asr_timeout)(void *ctx);                /*!< 本地 ASR 窗口结束 (0x0120) */
    void (*on_uplink_ready)(void *ctx);                      /*!< 一个 opus 包已入上行队列 */
    void (*on_reply_finished)(void *ctx);                    /*!< 云端回复播放完成 (0x020d) */
    void (*on_restarted)(void *ctx);                          /*!< US673 意外重新初始化（主动上报 0x050C） */
    bool (*audio_enabled)(void *ctx);                        /*!< MIC/唤醒是否启用；NULL 默认 true */
    bool (*chat_active)(void *ctx);                          /*!< 是否处于对话会话；NULL 默认 false */
    bool (*multi_dialogue)(void *ctx);                       /*!< 是否全双工对话；NULL 默认 true */
    void  *ctx;                                              /*!< 传给所有回调 */
} drv_us673_config_t;

/**
 * @brief  初始化 US673 链路、UART2、任务、缓冲区并上电
 *
 * @note   在 PSRAM 中分配 2 MB 播放环形缓冲区和 32 KB 提示音缓冲区；
 *         探测 US673 就绪状态时短暂阻塞，最长约 5 秒。
 *
 * @return  ESP_OK、ESP_ERR_INVALID_STATE、ESP_ERR_NO_MEM 或 ESP_FAIL
 */
esp_err_t drv_us673_init(const drv_us673_config_t *config);

/**
 * @brief  关闭链路并释放全部资源
 */
void drv_us673_deinit(void);

/* ── 提示音播放（最高优先级生产者）─────────────────────────────────────── */

typedef enum {
    DRV_US673_PROMPT_DONE_PLAYED = 0,  /*!< 提示音播放完成 */
    DRV_US673_PROMPT_DONE_FAILED,      /*!< 提示音播放失败 */
    DRV_US673_PROMPT_DONE_CANCELED,    /*!< 提示音播放已取消 */
} drv_us673_prompt_done_reason_t;

/** 提示音抢占前处理，可恢复书流。 */
typedef bool (*drv_us673_prompt_takeover_cb_t)(void *ctx);
/** 提示音终态通知。 */
typedef void (*drv_us673_prompt_done_cb_t)(bool took_book,
                                           drv_us673_prompt_done_reason_t reason,
                                           void *ctx);

/**
 * @brief  注册提示音/书流仲裁回调
 *
 * @note   takeover 在排队提示音的调用方上下文中、播放器状态改变前执行；仅当成功暂停
 *         可恢复书流时返回 true。即使无法创建恢复上下文，也须释放旧播放器所有权。
 *         done 在提示音任务到达终态后执行。两个回调执行时均不持有驱动播放互斥锁。
 */
void drv_us673_set_prompt_callbacks(drv_us673_prompt_takeover_cb_t takeover,
                                    drv_us673_prompt_done_cb_t done,
                                    void *ctx);

/**
 * @brief  将本地提示音加入播放队列，并抢占当前播放
 *
 * @note   异步操作：仅将路径入队，调用方不执行文件 IO。name 是 voice 挂载点下的裸文件名，
 *         如 "hello.mp3" 对应 /v/hello.mp3。若书流占用通道，则入队前调用已注册的
 *         takeover 回调暂停书流。
 *
 * @return  入队成功返回 true；未初始化、名称非法或队列满返回 false
 */
bool drv_us673_play_prompt(const char *name);

/**
 * @brief  等待本次调用前已接受的所有提示音进入终态
 *
 * @note   使用提示音终态信号，而非播放时长延迟；并发入队的后续提示音可能延长等待。
 *
 * @return 无剩余提示音返回 true；超时或未初始化返回 false
 */
bool drv_us673_wait_prompts_idle(uint32_t timeout_ms);

/* ── 流式生产者（云端 TTS/有声书）──────────────────────────────────────── */

/* 单次 drv_us673_play_feed() 调用允许的最大 payload（即 CIAS 线上数据上限）。
   生产者必须拆分更大的缓冲区；超长数据会被丢弃。该值也是 svc_ai_cloud
   拆分 BINARY 帧的唯一真值源。 */
#define DRV_US673_FEED_MAX_LEN  1024

/* 下游播放环形缓冲区容量，以及服务层和驱动层共用的安全高水位。 */
#define DRV_US673_PLAY_RING_BYTES             (2 * 1024 * 1024)
#define DRV_US673_PLAY_RING_HIGH_WATER_BYTES  (DRV_US673_PLAY_RING_BYTES - 128 * 1024)

/* 无法根据文件大小和时长计算时，使用约 10 秒的 128kbps MP3 作为回退水位。 */
#define DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES  (160 * 1024)

void drv_us673_play_feed(const uint8_t *data, int len);       /*!< 将云端 TTS MP3 写入环形缓冲区（分块不超过 DRV_US673_FEED_MAX_LEN） */
void drv_us673_play_feed_book(const uint8_t *data, int len);  /*!< 写入有声书 MP3，非书流模式时丢弃 */
void drv_us673_play_end(void);                                /*!< 通知当前流结束 */
void drv_us673_play_reset(void);                              /*!< 清空下行环形缓冲区 */
bool drv_us673_book_recover(void);                            /*!< 自愈：为当前书流轮次重启 US673 播放引擎（ai_book 未排空看门狗） */
bool drv_us673_book_force_end(void);                          /*!< 仅在当前书流轮次仍拥有播放器时原子复位并结束 */
void drv_us673_book_all_sent(void);                           /*!< 有声书 EOF：章节主体已全部入队，对应书流版 reply_all_sent */
bool drv_us673_book_restart_pending(void);                    /*!< 单次读取：会话中途 US673 是否重新初始化（主动上报 0x050C） */
bool drv_us673_wake_pending(void);                            /*!< 非消费读取：唤醒 RX 已到达但延迟所有权复位尚未完成 */
void drv_us673_wake_acknowledge(void);                        /*!< 仲裁/事件处理主动放弃所有权复位时清除唤醒锁存 */
bool drv_us673_book_drain_timed_out(void);                    /*!< 当前书流排空是否被看门狗强制置为空闲 */
void drv_us673_reset_owner(void);                             /*!< 唤醒/插话时将播放器所有权复位为 IDLE */
bool drv_us673_is_playing(void);                              /*!< US673 仍有音频待播放时返回 true */
int  drv_us673_pending_bytes(void);                           /*!< 返回已缓冲但尚未拉取的字节数，用于背压 */
void drv_us673_set_book(bool is_book);                        /*!< 标记本播放轮次是否为有声书 */
void drv_us673_set_book_prebuffer_bytes(int bytes);           /*!< 设置有声书起播前 ESP 侧可播放字节门限 */
bool drv_us673_is_book(void);                                 /*!< 当前轮次为有声书时返回 true */
bool drv_us673_book_owns_player(void);                        /*!< 仅当前书流轮次拥有活动播放器时返回 true */
void drv_us673_arm_book_followup(void);                       /*!< 使能书流后续回复完成后的 MIC 开启 */
void drv_us673_clear_book_followup(void);                     /*!< 书流周期被抢占时取消已使能的 MIC 开启 */

/* ── 半双工上行门控及回复完成信号 ───────────────────────────────────────── */

void drv_us673_uplink_block_begin(void);   /*!< 单轮 ASR 结束后禁止上行，直至回复播完 */
void drv_us673_reply_all_sent(void);       /*!< TTS 已完成入队；环形缓冲区排空后结束回复 */
void drv_us673_uplink_block_clear(void);   /*!< 唤醒/退出时强制解除上行禁止 */

/**
 * @brief  将当前对话会话状态下推到驱动
 *
 * @note   驱动自有的 volatile bool 在 RX 热路径无锁读取，用于门控上行 PCM，避免仅 ESP32
 *         重启后 MIC 仍开启而上传音频；其优先级高于配置中的 chat_active 回调。
 */
void drv_us673_set_chat_active(bool active);

/**
 * @brief  查询当前对话是否全双工（多轮）
 *
 * @note   读取驱动自有唯一真值源 s_g.multi_dialogue；初始化时由配置回调赋初值，
 *         之后仅由 drv_us673_set_multi_dialogue() 修改。
 *
 * @return  全双工/多轮返回 true；半双工单轮返回 false
 */
bool drv_us673_is_multi_dialogue(void);

/**
 * @brief  运行时覆盖全双工/单轮模式
 *
 * @note   这是驱动自有唯一真值源的唯一运行时修改入口；初始化时由配置回调赋初值，
 *         产线命令 0x0F08 可在线切换而无需重新构建。单字节 volatile 写入，无锁。
 */
void drv_us673_set_multi_dialogue(bool multi);

/* ── 上行（录音）opus ───────────────────────────────────────────────────── */

/**
 * @brief  阻塞读取一个 US673 上行队列中的 opus 包，支持超时
 *
 * @param[out]  buf         目标缓冲区
 * @param[in]   buf_len     buf 容量
 * @param[in]   timeout_ms  最长等待时间
 *
 * @return  已复制字节数；超时返回 0
 */
int  drv_us673_recv_encode(uint8_t *buf, int buf_len, int timeout_ms);
void drv_us673_encode_reset(void);   /*!< 清空上行 opus 队列 */

/* ── 控制/电源 ──────────────────────────────────────────────────────────── */

void drv_us673_set_volume(uint8_t volume_100);   /*!< 将 0..100 音量透传给 US673，拒绝大于 100 */
void drv_us673_set_mic_aec_gain(uint8_t mic_gain, uint8_t aec_gain);  /*!< 设置 US673 MIC/AEC 模拟增益（0..19，4 级为 0dB） */
void drv_us673_set_wake_enable(bool enable);      /*!< false 时禁止 US673 KWS 唤醒 */
bool drv_us673_get_wake_enable(void);             /*!< 返回当前 MIC/唤醒使能状态（audio_enable 唯一真值源） */
void drv_us673_ota_resume(void);                   /*!< MCU OTA 结束后恢复唤醒开关 */
bool drv_us673_get_last_wake_rms(float *rms);     /*!< 返回 0x0102 唤醒能量 RMS（归一化 0..1）；US673 未发送则为 false */
esp_err_t drv_us673_ota_begin(void);               /*!< 独占静默 CIAS 音频并进入 US673 OTA 模式 */
void drv_us673_ota_abort(void);                    /*!< OTA 任务未启动时解除通道占用 */
bool drv_us673_is_ota_running(void);               /*!< 返回当前 OTA 进行状态，RX 路径无锁读取 */
bool drv_us673_mic_stop(void);                    /*!< 排队 CIAS EXIT_WAKE_UP，从源头停止录音 */
void drv_us673_power_on(void);                    /*!< IO9 拉低，上电 */
void drv_us673_power_off(void);                   /*!< IO9 拉高，下电并在深度睡眠期间锁存 */

/* ── 产线音频测试 ──────────────────────────────────────────────────────────
 *
 * 驱动 US673 扬声器/MIC 进行产线测试；US673 通过 GET 拉取时按需生成音调/回环数据。
 * 产线模式启用期间禁止唤醒上报。
 */

/**
 * @brief  进入或退出产线音频测试模式
 *
 * @note   模式 0（关闭）将重启 US673 并恢复正常 MP3/OPUS 编解码配置，约阻塞 1 秒，
 *         因此调用方应先回复传输层请求。模式 1 至 3 会立即返回。
 *
 * @param[in]  mode  0=关闭（恢复正常），1=1 kHz 音调，2=静音，3=MIC->SPK 回环
 */
void drv_us673_factory_audio(int mode);

/* ── US673 固件 OTA 帧桥接（依赖倒置）─────────────────────────────────────
 *
 * US673 升级复用 CIAS/UART2 链路（0x05xx）。OTA 状态机位于 iot_us673_ota；
 * 本驱动仅提供原始帧通道（发送原始 CIAS 帧，并将入站 0x05xx 路由到已注册处理函数），
 * 从而不引入 esp_ota/分区/OTA 任务依赖。
 */

/**
 * @brief  处理 US673 OTA 命令范围（0x05xx）的入站帧
 *
 * @note   在驱动 RX 任务中执行，必须简短且不可阻塞。
 */
typedef void (*drv_us673_ota_frame_cb_t)(uint16_t cmd, const uint8_t *data, uint16_t len, void *ctx);

/**
 * @brief  发送原始 CIAS 帧，供 US673 OTA 引擎使用
 *
 * @note   入共享 TX 队列，多生产者安全且不阻塞；队列满时丢帧，由 OTA 引擎重试自愈。
 */
void drv_us673_cias_send_raw(uint16_t cmd, const uint8_t *data, uint16_t len);

/**
 * @brief  注册入站 0x05xx OTA 帧处理函数
 *
 * @param[in]  cb   处理函数，NULL 表示注销
 * @param[in]  ctx  回传给 cb
 */
void drv_us673_set_ota_frame_handler(drv_us673_ota_frame_cb_t cb, void *ctx);

/* ── US673 本地刷机桥接（透传）─────────────────────────────────────────────
 *
 * ESP32 在 PC 工具（drv_at_uart 原生 USB）与 US673（UART2）之间透传原始字节。
 * 桥接期间关闭 ESP32 日志并暂停 CIAS 分帧；空闲约 30 秒或收到 8 字节退出魔数后重启退出。
 */

/**
 * @brief 注册面向 PC 原生 USB 的原始字节接收回调
 *
 * @param[in] data 从 US673（UART2）读取并转发给 PC 的数据
 * @param[in] len  数据长度
 */
typedef void (*drv_us673_host_sink_cb_t)(const uint8_t *data, int len);

void drv_us673_bridge_enter(void);                            /*!< 进入透传并关闭日志、清空发送队列 */
bool drv_us673_bridge_active(void);                           /*!< 返回当前是否处于桥接状态 */
void drv_us673_bridge_forward(const uint8_t *data, int len);  /*!< 向 US673 转发 PC 数据并匹配退出魔数 */
void drv_us673_set_bridge_host_sink(drv_us673_host_sink_cb_t cb);  /*!< 注册 US673 至 PC 的数据回调 */

/* ── 以下为驱动内部实现(CIAS 协议常量/播放引擎状态/内部函数),与公共 API 同头 ── */

/* ── CIAS 线上协议（US673）──────────────────────────────────────────────── */
#define CIAS_UART_NUM           UART_NUM_2
#define CIAS_UART_TX_PIN        17
#define CIAS_UART_RX_PIN        18
#define CIAS_UART_BAUD          1000000
#define CIAS_UART_BUF_SIZE      2048

#define CIAS_STANDARD_MAGIC     0x5A5AA5A5   /* 线上小端序：A5 A5 5A 5A */
#define CIAS_MAX_DATA_LEN       DRV_US673_FEED_MAX_LEN   /* 公共唯一真值源（1024） */
#define CIAS_FRAME_BUF_LEN      (CIAS_MAX_DATA_LEN + 16 + 16)
#define PLAY_DATA_MAX_LEN       DRV_US673_FEED_MAX_LEN
#define ENCODE_DATA_MAX_LEN     256

#define PLAY_RING_BUF_SIZE      DRV_US673_PLAY_RING_BYTES   /* 公共唯一真值源 */
#define PROMPT_BUF_SIZE         (32 * 1024)
#define PROMPT_PATH_MAX         96
#define ENCODE_DATA_QUEUE_LEN   50
#define CIAS_TX_QUEUE_LEN       8

#define PROMPT_START_GET_WAIT_MS  1200
#define PROMPT_STOP_WAIT_MS       1200
#define PROMPT_DRAIN_WAIT_MS      10000
#define PROMPT_START_RETRY        3
#define CODEC_HANG_TIMEOUTS       6

#define CIAS_DEC_TYPE_MP3       0x00000001
#define CIAS_ENC_TYPE_OPUS      0x00100000
#define CIAS_DEC_TYPE_PCM       0x00000100   /* AUDIO_CODING_PCM：产线音调/回环（16 kHz/16 位单声道） */

/* 产线音频测试模式（drv_us673_factory_audio） */
#define FACTORY_TONE_OFF        0
#define FACTORY_TONE_1KHZ       1
#define FACTORY_TONE_SILENCE    2
#define FACTORY_LOOPBACK        3   /* MIC->SPK 回环（原始 PCM 透传） */

/* fill_data 类型 */
#define DEF_FILL   0x12345678
#define MP3_FILL   0x12345688

/* 本驱动使用的命令（完整 CIAS 命令集的子集） */
#define BYLE_CODEC_WAKE_UP                  0x0102
#define BYLE_CODEC_PCM_MIDDLE               0x0105
#define BYLE_CODEC_PCM_FINISH               0x0106
#define BYLE_CODEC_VAD_START                0x0108
#define BYLE_CODEC_VAD_END                  0x0103
#define BYLE_CODEC_EXIT_WAKE_UP             0x0109
#define BYLE_CODEC_SET_ENTER_WAKE_UP        0x0114
#define BYLE_CODEC_SET_AUDIO_VOLUME         0x0117
#define BYLE_CODEC_SET_ENC_TYPE             0x011D
#define BYLE_CODEC_SET_DEC_TYPE             0x011E
#define BYLE_CODEC_SET_WAKE_ENABLE          0x0121
#define BYLE_CODEC_SET_MIC_AEC_GAIN         0x0122
#define BYLE_CODEC_SEND_ASR_TIMEOUT         0x0120
#define BYLE_CODEC_CIAS_SEND_KEY_WORD       0x0309
#define BYLE_CODEC_NET_PLAY_START_CODEC     0x0201
#define BYLE_CODEC_PLAY_DATA_GET            0x020a
#define BYLE_CODEC_PLAY_DATA_RECV           0x020b
#define BYLE_CODEC_PLAY_DATA_END            0x020c
#define BYLE_CODEC_PLAY_TTS_END             0x020d
#define BYLE_CODEC_INTERRUPT_TTS_PLAY       0x0217
#define BYLE_CODEC_CIAS_GET_VERSION         0x0516
#define BYLE_CODEC_CIAS_AUDIO_SYS_READY     0x0601

/* cias_log_frame 不记录高频 OTA 数据帧，OTA 状态机已记录进度；
   保留 START/FINISH/SUCCESS/FAIL 帧。 */
#define BYLE_CODEC_OTA_DATA                 0x0502   /* TX：固件数据包 */
#define BYLE_CODEC_OTA_DATA_OK              0x0514   /* RX：逐包确认 */

#pragma pack(1)
typedef struct {
    uint32_t magic;
    uint16_t checksum;
    uint16_t type;
    uint16_t len;
    uint16_t version;
    uint32_t fill_data;
} cias_head_t;
#pragma pack()

/* PROMPT_* 状态连续排列，便于 play_is_prompt() 判断提示音是否活动。 */
typedef enum {
    PLAY_IDLE = 0,
    PLAY_CLOUD,
    PLAY_PROMPT_STOP,
    PLAY_PROMPT_FEED,
    PLAY_PROMPT_DRAIN,
} play_state_t;

static inline bool play_is_prompt(play_state_t s) { return s >= PLAY_PROMPT_STOP; } /*!< 判断是否为提示音活动状态 */

enum { PARSE_STATE_MAGIC = 0, PARSE_STATE_HEADER, PARSE_STATE_DATA };

typedef struct { int len; uint8_t data[ENCODE_DATA_MAX_LEN]; } encode_packet_t;
typedef struct {
    uint16_t total_len;
    bool ota_allowed;
    bool owner_guarded;
    uint32_t owner_gen;
    uint8_t frame[CIAS_FRAME_BUF_LEN];
} cias_tx_frame_t;
typedef struct {
    uint32_t owner_gen;
    bool took_book;
    uint32_t takeover_id;
    char path[PROMPT_PATH_MAX];
} prompt_request_t;

/* 播放引擎消息:引擎任务(play_engine_task)串行处理所有播放事件,
   外部生产者(RX/云流/书流/控制 API)只发消息、不直接访问播放状态。 */
enum {
    PM_GET = 1,      /* US673 请求播放数据(0x020a) */
    PM_TTS_END,      /* 0x020d */
    PM_FEED,         /* 云流/书流数据 */
    PM_CTRL,         /* 控制动作 */
    PM_PROMPT,       /* 提示音请求(data 为 prompt_request_t) */
};
enum {
    PC_SET_BOOK, PC_RESET_OWNER, PC_PLAY_END, PC_PLAY_RESET,
    PC_FORCE_END, PC_ARM_FOLLOWUP, PC_CLEAR_FOLLOWUP,
    PC_UPLINK_BEGIN, PC_UPLINK_CLEAR, PC_REPLY_ALL_SENT,
    PC_BOOK_ALL_SENT, PC_SET_PREBUF, PC_RECOVER, PC_DRAIN_TIMEOUT, PC_OTA_BEGIN,
};
typedef struct {
    uint8_t  type;
    uint16_t len;
    uint16_t ctrl;
    uint32_t arg;
    uint8_t  data[PLAY_DATA_MAX_LEN];
} play_msg_t;
#define PLAY_MSG_QUEUE_LEN  16

/* 播放引擎提示音阶段(状态机) */
typedef enum {
    PST_IDLE = 0,
    PST_STOPPING,   /* 已发 0x0217,等 0x020D */
    PST_STARTING,   /* 已发 0x0201,等 GET */
    PST_FEEDING,    /* 提示音数据喂送中 */
    PST_DRAINING,   /* 已发 0x020C,等 0x020D */
} prompt_stage_t;

#define CLOUD_DRAIN_WDT_US      (25 * 1000 * 1000)
#define CIAS_BOOK_PREBUF_MAX_HOLD_US     (20 * 1000 * 1000)  /* 降级起播上限；US673 GET 看门狗约 31 秒 */
#define BOOK_SILENCE_FRAMES     3
#define BOOK_MP3_FRAME_MAX      2048    /* 帧长上限（覆盖 320kbps/44.1k 的 1045B）；静音缓冲区据此分配 */
#define BOOK_LEAD_SCAN_MAX      4096    /* 流首帧对扫描窗口（跨次写入累积） */
#define PROMPT_SILENCE_FRAMES   3
#define US673_POWER_PIN         GPIO_NUM_9

/* ── 全局状态(定义在 drv_us673.c) ──────────────────────────────────────── */
typedef struct {
    bool running;
    volatile bool chat_active;   /* 由 drv_us673_set_chat_active 下推的对话会话状态；RX 热路径无锁读取 */
    volatile bool wake_enable;   /* MIC/唤醒使能唯一真值源（audio_enable）；由 drv_us673_set_wake_enable 设置并无锁读取 */
    volatile bool ota_running;   /* OTA 进行状态；禁止唤醒和提示音，避免其帧在 UART2 上插入 OTA 流。
                                     RX 无锁读取。 */
    volatile bool multi_dialogue; /* 全双工唯一真值源；初始化时由配置回调赋值，drv_us673_set_multi_dialogue 修改，RX 无锁读取 */
    volatile bool  wake_rms_valid; /* 0x0102 是否携带唤醒能量 RMS（近场唤醒） */
    float          wake_rms;       /* 唤醒词能量 RMS，归一化到 0..1 */

    struct {
        uint8_t     buf[CIAS_FRAME_BUF_LEN];
        uint16_t    index;
        uint8_t     state;
        cias_head_t header;
    } parse;

    QueueHandle_t tx_queue;
    QueueHandle_t encode_queue;
    QueueHandle_t play_msg_queue;
    SemaphoreHandle_t tx_mutex;

    SemaphoreHandle_t play_mutex;   /* 仅工厂音频/回环路径使用(播放引擎内不取) */
    volatile play_state_t play;   /* RX 热路径无锁读取，用于提示音上行门控 */
    bool play_started;
    volatile bool version_query_pending;   /* 0x0516 握手进行中 */
    volatile bool us673_restarted;         /* 单次标志；由 set_book/restart_pending 清除 */
    volatile bool wake_pending;            /* 异步唤醒事件前由 RX 设置，所有权复位时清除 */
    volatile uint32_t owner_gen;
    volatile uint32_t round_gen;
    struct { uint8_t *buf; int head; int tail; volatile int used; } ring;
    uint8_t *send_scratch;
    struct { int in, out, drops; } stat;
    struct {
        bool tts_done;
        bool book_eof;       /* 有声书主体已全部入队，仅由 book_all_sent 设置 */
        bool end_sent;
        bool parked_get;
        bool hd_block;
        bool underrun;
        bool drain_timed_out;
        volatile bool is_book;   /* 调用方线程(play_feed_book/is_book)读,引擎写 */
        bool book_lead_pending;
        int  book_skip;          /* 跨 feed 需跳过的剩余 ID3v2 标签字节数 */
        bool prebuffering;
        int  prebuffer_target;       /* ESP32 管理的可播放字节门限；US673 仅有 40KB 解码 cbuffer */
        int64_t prebuf_since;        /* 预缓冲期间首次暂存 GET 的时间（us）；0 为哨兵值 */
        bool followup_mic;
        bool prompt_follow_feed;   /* 提示音期间收到云 TTS，播完后续播 */
        bool prompt_resume_book;   /* 提示音临时抢占书流，播完后恢复 */
    } cloud;
    struct { int no_ack; bool reported; } hang;
    esp_timer_handle_t drain_wdt;
    esp_timer_handle_t prebuf_timer;
    /* 产线音频测试状态（由 play_mutex 保护）；tone != OFF 时，
       GET 路径生成/回环 PCM 并禁止唤醒上报。 */
    int factory_tone;
    int factory_phase;
    bool factory_transition;

    struct { uint8_t *buf; int len; int read; } prompt;

    SemaphoreHandle_t audio_ready_sem;
    SemaphoreHandle_t prompt_idle_sem;
    SemaphoreHandle_t prompt_arb_mutex;
    uint32_t          prompt_takeover_seq;
    uint32_t          prompt_takeover_active;
    int               prompt_takeover_pending;
    int               prompt_pending;

    TaskHandle_t rx_task;
    TaskHandle_t prompt_task;
    TaskHandle_t tx_task;
} drv_us673_state_t;

extern drv_us673_state_t s_g;
extern drv_us673_config_t s_cb;
extern drv_us673_prompt_takeover_cb_t s_prompt_takeover_cb;
extern drv_us673_prompt_done_cb_t s_prompt_done_cb;
extern void *s_prompt_cb_ctx;

/* US673 OTA 帧桥接回调，由 iot_us673_ota 注册。 */
extern drv_us673_ota_frame_cb_t s_ota_frame_cb;
extern void                    *s_ota_frame_ctx;

/* 本地刷机桥接状态。 */
#define BRIDGE_IDLE_TIMEOUT_US  (30 * 1000000)   /* 覆盖 US673 完成及切换分区的最长静默时间 */
extern const uint8_t BRIDGE_EXIT_MAGIC[8];       /* 完整匹配后重启退出桥接 */
extern volatile bool     s_bridge_active;         /* 当前是否处于桥接状态 */
extern volatile int64_t  s_bridge_last_us;        /* 最近一次桥接收发时间 */
extern uint8_t           s_bridge_exit_match;     /* 已匹配的退出魔数前缀长度 */
extern drv_us673_host_sink_cb_t s_bridge_host_sink; /* US673 至 PC 的数据回调 */

/* 播放引擎内部(定义在 drv_us673.c):供 cias_command_handler 等前置使用 */
void prompt_stage_set(prompt_stage_t st); /*!< 设置提示音状态机阶段 */
bool engine_post(uint8_t type, uint16_t ctrl, uint32_t arg,
                 const uint8_t *data, uint16_t len); /*!< 向播放引擎投递消息 */
void engine_prompt_notify(prompt_request_t *req, drv_us673_prompt_done_reason_t reason); /*!< 通知提示音请求终态 */
bool play_serve_get_locked(void); /*!< 由播放引擎串行响应 GET 请求 */
void play_data_write(const uint8_t *data, int len, bool require_book); /*!< 按所有权要求写入播放数据 */
void play_ring_write(const uint8_t *data, int len); /*!< 写入播放环形缓冲区 */
bool cb_chat_active(void); /*!< 查询当前对话活动状态 */
void drv_us673_encode_reset(void); /*!< 清空上行 opus 队列 */
bool drv_us673_is_playing(void); /*!< 查询 US673 是否仍有音频待播放 */

/* CIAS 协议层(定义在 drv_us673_cias.c) */
bool cias_tx(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf,
             bool ota_allowed, uint32_t owner_gen, TickType_t wait_ticks); /*!< 按 OTA/所有权约束排队发送 CIAS 帧 */
void cias_send(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf); /*!< 发送普通 CIAS 帧 */
bool cias_send_ex(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf, bool ota_allowed); /*!< 按 OTA 许可发送 CIAS 帧 */
bool cias_send_control_wait(uint16_t cmd, TickType_t wait_ticks); /*!< 限时排队发送控制命令 */
bool cias_send_owner_control(uint16_t cmd, uint32_t owner_gen); /*!< 按播放器代次发送控制命令 */
void cias_config_after_ready(void); /*!< US673 就绪后下发 CIAS 配置 */
bool cias_queue_mic_stop(bool ota_allowed); /*!< 按 OTA 许可排队停止 MIC */
void cias_tx_task(void *arg); /*!< 运行 CIAS TX 任务 */
void cias_rx_task(void *arg); /*!< 运行 CIAS RX 任务 */
void drv_us673_power_on(void); /*!< 使 US673 上电 */
void drv_us673_power_off(void); /*!< 使 US673 下电 */

#ifdef __cplusplus
}
#endif
