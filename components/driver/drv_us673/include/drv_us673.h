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
 * @note   takeover 保留兼容，当前路径不主动调用；done 在接管批次全部进入终态后执行。
 *         回调执行时不持有提示音仲裁锁。
 */
void drv_us673_set_prompt_callbacks(drv_us673_prompt_takeover_cb_t takeover,
                                    drv_us673_prompt_done_cb_t done,
                                    void *ctx);

/**
 * @brief  将本地提示音加入播放队列，并抢占当前播放
 *
 * @note   异步操作：仅将路径入队，调用方不执行文件 IO。name 是 voice 挂载点下的裸文件名，
 *         如 "hello.mp3" 对应 /v/hello.mp3。书流接管批次由驱动内部登记，当前不调用
 *         预留的 takeover 回调。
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
bool drv_us673_play_feed_book(const uint8_t *data, int len);  /*!< 有声书 MP3 成功进入播放队列时返回 true */
void drv_us673_play_end(void);                                /*!< 通知当前流结束 */
void drv_us673_play_reset(void);                              /*!< 清空下行环形缓冲区 */
bool drv_us673_book_recover(void);                            /*!< 自愈：为当前书流轮次重启 US673 播放引擎（ai_book 未排空看门狗） */
bool drv_us673_book_force_end(void);                          /*!< 仅在当前书流轮次仍拥有播放器时原子复位并结束 */
bool drv_us673_book_all_sent(void);                           /*!< 有声书 EOF 控制入队成功时返回 true */
bool drv_us673_book_restart_pending(void);                    /*!< 单次读取：会话中途 US673 是否重新初始化（主动上报 0x050C） */
bool drv_us673_wake_pending(void);                            /*!< 非消费读取：唤醒 RX 已到达但延迟所有权复位尚未完成 */
void drv_us673_wake_acknowledge(void);                        /*!< 仲裁/事件处理主动放弃所有权复位时清除唤醒锁存 */
bool drv_us673_book_drain_timed_out(void);                    /*!< 当前书流排空是否被看门狗强制置为空闲 */
void drv_us673_reset_owner(void);                             /*!< 唤醒/插话时将播放器所有权复位为 IDLE */
bool drv_us673_is_playing(void);                              /*!< US673 仍有音频待播放时返回 true */
int  drv_us673_pending_bytes(void);                           /*!< 返回已缓冲但尚未拉取的字节数，用于背压 */
bool drv_us673_set_book(bool is_book);                        /*!< 书流模式控制成功入队时返回 true */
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
 * @note   读取驱动核心控制面的唯一真值源；初始化时由配置回调赋初值，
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

/* ── 本地声学测试 ─────────────────────────────────────────────────────────
 * 录音模块独占 US673 测试录音资源；控制 API 在服务控制任务调用，PCM 接收由
 * CIAS RX 任务非阻塞投递，调用方通过 recv 从私有队列取走完整帧。 */
typedef enum
{
    DRV_US673_RECORD_RAW_REF = 1,  /*!< 双声道交织：CH1 MIC原声，CH2 AEC参考 */
    DRV_US673_RECORD_RAW_AEC = 2,  /*!< 双声道交织：CH1 MIC原声，CH2 AEC输出 */
} drv_us673_record_mode_t;

#define DRV_US673_RECORD_FRAME_BYTES 1024  /*!< 0x0123 每帧固定 PCM 负载字节数 */

typedef struct
{
    uint32_t sequence;                          /*!< 取自 CIAS fill_data，小端连续帧序号 */
    uint8_t data[DRV_US673_RECORD_FRAME_BYTES]; /*!< 16kHz/16bit/双声道交织 PCM */
} drv_us673_record_frame_t;

/**
 * @brief 原子占用测试模式
 * @return ESP_OK 表示占用成功，其他值表示与 OTA、桥接或产测互斥
 */
esp_err_t drv_us673_record_reserve(void);

/**
 * @brief 测试模式完全退出后释放占用
 */
void drv_us673_record_release(void);

/**
 * @brief 获取测试模式占用状态的临界区同步快照
 * @return true 表示测试模式已占用，false 表示未占用
 */
bool drv_us673_record_reserved(void);

/**
 * @brief 打开一轮测试会话并清空稳定帧队列
 * @return ESP_OK 表示打开成功，其他值表示当前状态不允许打开
 */
esp_err_t drv_us673_record_open(void);

/**
 * @brief 关闭接收门并复位队列，不释放运行期资源
 */
void drv_us673_record_close(void);

/**
 * @brief 发送 0x011A 并同步等待确认
 * @param[in] mode 录音通道模式
 * @param[in] timeout_ms 等待确认的最长毫秒数
 * @return ESP_OK 表示启动成功，其他值表示发送失败、确认失败或超时
 */
esp_err_t drv_us673_record_start(drv_us673_record_mode_t mode, uint32_t timeout_ms);

/**
 * @brief 发送 0x011B 并同步等待确认
 * @param[in] timeout_ms 等待确认的最长毫秒数
 * @return ESP_OK 表示停止成功，其他值表示发送失败、确认失败或超时
 */
esp_err_t drv_us673_record_stop(uint32_t timeout_ms);

/**
 * @brief 从测试队列取出一帧 PCM
 * @param[out] frame 接收完整 PCM 帧的目标缓冲区
 * @param[in] timeout_ms 等待数据的最长毫秒数
 * @return 成功时返回帧字节数，超时或状态异常时返回非正值
 */
int drv_us673_record_recv(drv_us673_record_frame_t *frame, uint32_t timeout_ms);

/**
 * @brief 获取 RX 热路径因队列满累计的丢帧数
 * @return 累计丢帧数
 */
uint32_t drv_us673_record_queue_drops(void);

/**
 * @brief 将播放 actor 切换到 16 kHz PCM 测试源
 * @return ESP_OK 表示切换成功，其他值表示状态冲突或协议发送失败
 */
esp_err_t drv_us673_test_play_start(void);

/**
 * @brief 有界投递一块单声道 PCM
 * @param[in] data PCM 数据缓冲区
 * @param[in] len PCM 数据字节数
 * @return true 表示投递成功，false 表示状态或参数无效或队列已满
 */
bool drv_us673_test_play_feed(const uint8_t *data, int len);

/**
 * @brief 标记测试 PCM 结束并等待 0x020D 排空确认
 * @param[in] timeout_ms 等待排空确认的最长毫秒数
 * @return ESP_OK 表示排空完成，其他值表示提交失败或等待超时
 */
esp_err_t drv_us673_test_play_finish(uint32_t timeout_ms);

/**
 * @brief 中断测试播放并恢复 MP3 解码
 * @param[in] timeout_ms 等待中断完成的最长毫秒数
 * @return ESP_OK 表示停止成功，其他值表示状态异常、发送失败或超时
 */
esp_err_t drv_us673_test_play_stop(uint32_t timeout_ms);

/**
 * @brief 异常恢复时硬复位 US673 并严格确认重新就绪
 * @return ESP_OK 表示恢复成功，其他值表示状态异常或恢复失败
 */
esp_err_t drv_us673_record_force_reset(void);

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
#define CIAS_RX_EVENT_QUEUE_LEN 8    /* UART RX 事件队列深度；仅承载底层接收异常供 RX 任务观测 */

#define CIAS_STANDARD_MAGIC     0x5A5AA5A5   /* 线上小端序：A5 A5 5A 5A */
#define CIAS_MAX_DATA_LEN       DRV_US673_FEED_MAX_LEN   /* 公共唯一真值源（1024） */
#define CIAS_FRAME_BUF_LEN      (CIAS_MAX_DATA_LEN + 16 + 16)
#define PLAY_DATA_MAX_LEN       DRV_US673_FEED_MAX_LEN
#define ENCODE_DATA_MAX_LEN     256

#define PLAY_RING_BUF_SIZE      DRV_US673_PLAY_RING_BYTES   /* 公共唯一真值源 */
#define ENCODE_DATA_QUEUE_LEN   50
#define CIAS_TX_QUEUE_LEN       8

#define CODEC_HANG_TIMEOUTS       6

#define CIAS_DEC_TYPE_MP3       0x00000001
#define CIAS_ENC_TYPE_OPUS      0x00100000
#define CIAS_DEC_TYPE_PCM       0x00000100   /* AUDIO_CODING_PCM：产线音调/回环（16 kHz/16 位单声道） */

/* 产线音频测试模式（drv_us673_factory_audio）。 */
#define FACTORY_TONE_OFF        0   /* 退出产测并恢复正常编解码配置 */
#define FACTORY_TONE_1KHZ       1   /* 播放 16 kHz 单声道 1 kHz 测试音 */
#define FACTORY_TONE_SILENCE    2   /* 播放 16 kHz 单声道静音数据 */
#define FACTORY_LOOPBACK        3   /* 将 MIC 原始 PCM 回送到扬声器 */

/* CIAS 帧头 fill_data 的业务标记。 */
#define DEF_FILL   0x12345678   /* 普通控制帧和非 MP3 数据 */
#define MP3_FILL   0x12345688   /* MP3 播放数据 */

/* 本驱动使用的 CIAS 命令子集。 */
#define BYLE_CODEC_WAKE_UP                  0x0102   /* RX：唤醒词及可选 RMS 上报 */
#define BYLE_CODEC_PCM_MIDDLE               0x0105   /* RX：对话 Opus 或产测 PCM 数据 */
#define BYLE_CODEC_PCM_FINISH               0x0106   /* RX：本轮麦克风数据结束 */
#define BYLE_CODEC_VAD_START                0x0108   /* RX：新一轮 VAD 开始 */
#define BYLE_CODEC_VAD_END                  0x0103   /* RX：VAD 检测结束 */
#define BYLE_CODEC_EXIT_WAKE_UP             0x0109   /* TX/RX：退出唤醒并停止采集 */
#define BYLE_CODEC_SET_ENTER_WAKE_UP        0x0114   /* TX：无需唤醒词直接进入采集 */
#define BYLE_CODEC_SET_AUDIO_VOLUME         0x0117   /* TX：设置扬声器音量 */
#define BYLE_CODEC_SET_ENC_TYPE             0x011D   /* TX：设置上行编码格式 */
#define BYLE_CODEC_SET_DEC_TYPE             0x011E   /* TX：设置下行解码格式 */
#define BYLE_CODEC_SET_WAKE_ENABLE          0x0121   /* TX：启停本地唤醒 */
#define BYLE_CODEC_SET_MIC_AEC_GAIN         0x0122   /* TX：设置 MIC 与 AEC 增益 */
#define BYLE_CODEC_SET_AUDIO_START_RECORD   0x011A   /* TX:mode(1B)，RX:status+实际mode */
#define BYLE_CODEC_SET_AUDIO_STOP_RECORD    0x011B   /* TX:空负载，RX:status(1B) */
#define BYLE_CODEC_RECORD_PCM_DATA          0x0123   /* RX:fill=连续序号，payload=1024B双声道PCM */
#define BYLE_CODEC_SEND_ASR_TIMEOUT         0x0120   /* RX：本地识别窗口超时 */
#define BYLE_CODEC_CIAS_SEND_KEY_WORD       0x0309   /* RX：本地命令词 UTF-8 文本 */
#define BYLE_CODEC_NET_PLAY_START_CODEC     0x0201   /* TX：启动网络音频播放 */
#define BYLE_CODEC_PLAY_DATA_GET            0x020a   /* RX：US673 请求下一块播放数据 */
#define BYLE_CODEC_PLAY_DATA_RECV           0x020b   /* TX：返回一块播放数据 */
#define BYLE_CODEC_PLAY_DATA_END            0x020c   /* TX：声明本轮播放数据已全部发送 */
#define BYLE_CODEC_PLAY_TTS_END             0x020d   /* RX：中断确认或播放排空完成 */
#define BYLE_CODEC_INTERRUPT_TTS_PLAY       0x0217   /* TX：中断当前播放 */
#define BYLE_CODEC_CIAS_GET_VERSION         0x0516   /* TX/RX：查询并返回固件版本 */
#define BYLE_CODEC_CIAS_AUDIO_SYS_READY     0x0601   /* RX：音频子系统就绪通知 */

/* cias_log_frame 不记录高频 OTA 数据帧，OTA 状态机已记录进度；
   保留 START/FINISH/SUCCESS/FAIL 帧。 */
#define BYLE_CODEC_OTA_DATA                 0x0502   /* TX：发送一包 US673 固件数据 */
#define BYLE_CODEC_OTA_DATA_OK              0x0514   /* RX：确认上一包固件数据 */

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

/* CIAS 增量接收解析阶段。 */
enum {
    PARSE_STATE_MAGIC = 0, /*!< 搜索并收齐四字节帧魔数 */
    PARSE_STATE_HEADER,    /*!< 收齐剩余帧头并校验负载长度 */
    PARSE_STATE_DATA,      /*!< 收齐负载并校验后分发命令 */
};

typedef struct { int len; uint8_t data[ENCODE_DATA_MAX_LEN]; } encode_packet_t;
typedef struct {
    uint16_t total_len;
    bool ota_allowed;
    bool owner_guarded;
    uint32_t owner_gen;
    uint8_t frame[CIAS_FRAME_BUF_LEN];
} cias_tx_frame_t;

#define CLOUD_DRAIN_WDT_US      (25 * 1000 * 1000)
#define CIAS_BOOK_PREBUF_MAX_HOLD_US     (20 * 1000 * 1000)  /* 降级起播上限；US673 GET 看门狗约 31 秒 */
#define BOOK_SILENCE_FRAMES     3
#define BOOK_MP3_FRAME_MAX      2048    /* 帧长上限（覆盖 320kbps/44.1k 的 1045B）；静音缓冲区据此分配 */
#define BOOK_LEAD_SCAN_MAX      4096    /* 流首帧对扫描窗口（跨次写入累积） */
#define US673_POWER_PIN         GPIO_NUM_9

/* ── CIAS共享资源（生命周期创建，协议和OTA路径共同使用）────────────────── */
typedef struct {
    QueueHandle_t tx_queue;          /* 待发送CIAS帧队列 */
    QueueHandle_t encode_queue;      /* 待上送云端的编码音频队列 */
    SemaphoreHandle_t tx_mutex;      /* 保护UART发送与独占模式切换 */
    SemaphoreHandle_t audio_ready_sem; /* 等待US673启动握手完成 */
    TaskHandle_t rx_task;            /* CIAS串口接收任务句柄 */
    TaskHandle_t tx_task;            /* CIAS串口发送任务句柄 */
} drv_us673_cias_resources_t;

extern drv_us673_cias_resources_t s_cias_res;
extern drv_us673_config_t s_cb;

/* 本地刷机桥接状态。 */
#define BRIDGE_IDLE_TIMEOUT_US  (30 * 1000000)   /* 覆盖 US673 完成及切换分区的最长静默时间 */
extern const uint8_t BRIDGE_EXIT_MAGIC[8];       /* 完整匹配后重启退出桥接 */
extern volatile bool     s_bridge_active;         /* 当前是否处于桥接状态 */
extern volatile int64_t  s_bridge_last_us;        /* 最近一次桥接收发时间 */
extern uint8_t           s_bridge_exit_match;     /* 已匹配的退出魔数前缀长度 */
extern drv_us673_host_sink_cb_t s_bridge_host_sink; /* US673 至 PC 的数据回调 */

/* 播放模块内部接口（定义在 drv_us673_play.c）。 */
esp_err_t us673_play_init(void); /*!< 创建播放器缓冲、队列和定时器 */
esp_err_t us673_play_start(void); /*!< 启动唯一播放引擎任务 */
void us673_play_deinit(void); /*!< 停止任务并释放播放器资源 */
void us673_play_on_get(void); /*!< 转发0x020A取数事件 */
void us673_play_on_tts_end(void); /*!< 转发0x020D播放确认 */
void us673_play_ota_begin(void); /*!< 通知播放器进入OTA静默 */

/* 提示音模块内部接口（定义在 drv_us673_prompt.c）。 */
esp_err_t us673_prompt_init(void); /*!< 创建提示音队列、缓冲与同步对象 */
void us673_prompt_deinit(void); /*!< 释放提示音模块全部资源 */
bool us673_prompt_active(void); /*!< 查询提示音状态机是否占用播放器 */
bool us673_prompt_waiting_end(void); /*!< 查询提示音是否正在等待 0x020D */
void us673_prompt_mark_follow_feed(void); /*!< 标记提示音结束后继续普通数据流 */
void us673_prompt_clear_continuation(void); /*!< 清除连续提示音和续流状态 */
void us673_prompt_engine_request(const uint8_t *data, uint16_t len); /*!< 在播放 actor 中接收提示音请求 */
bool us673_prompt_on_get(void); /*!< 处理提示音阶段的取数请求 */
bool us673_prompt_on_tts_end(void); /*!< 处理提示音阶段的播放结束确认 */
void us673_prompt_cancel_all(void); /*!< 取消当前及排队中的全部提示音 */
void us673_prompt_tick(void); /*!< 执行提示音状态机超时检查 */

/* 播放引擎提供给提示音模块的窄语义接口。 */
bool us673_play_prompt_enqueue(const uint8_t *request, uint16_t len); /*!< 投递提示音请求 */
bool us673_play_prompt_prepare(uint32_t owner_gen, bool took_book, bool *resume_book); /*!< 建立提示音轮次并保存书流恢复条件 */
bool us673_play_prompt_send_chunk(const uint8_t *data, int len); /*!< 发送一块提示音数据 */
bool us673_play_prompt_send_end(void); /*!< 发送提示音数据结束帧 */
void us673_play_prompt_drained(void); /*!< 处理提示音排空确认 */
void us673_play_prompt_complete(bool resume_book, bool follow_feed); /*!< 完成提示音并按需恢复被抢占数据源 */
void us673_play_prompt_failed(bool resume_book, bool reset_ring); /*!< 收口提示音失败并按参数恢复现场 */
void us673_play_prompt_timeout(const char *reason); /*!< 处理提示音阶段超时 */
bool us673_play_factory_feed(const uint8_t *data, uint16_t len); /*!< 投递工厂回环 PCM */
bool play_uplink_blocked(void); /*!< 查询半双工回复是否阻塞上行 */

bool cb_chat_active(void); /*!< 查询当前对话活动状态 */
uint32_t play_owner_generation(void); /*!< 查询当前播放器所有者代际 */
void play_factory_reset(void); /*!< 复位工厂模式占用的播放器状态 */
bool us673_running(void); /*!< 查询驱动任务和资源是否已经启动 */
bool us673_transitioning(void); /*!< 查询是否正在执行跨模式切换 */
void us673_mark_restarted(void); /*!< 锁存US673重启上报 */
void us673_mark_wake_pending(void); /*!< 锁存待处理唤醒事件 */
void us673_clear_restarted(void); /*!< 清除US673重启锁存 */
void us673_clear_wake_pending(void); /*!< 清除待处理唤醒锁存 */
void us673_ota_reset(void); /*!< 复位OTA模块私有状态 */
esp_err_t us673_ota_takeover_locked(void); /*!< 在TX锁内接管CIAS通道 */
bool us673_ota_release(void); /*!< 释放OTA通道并返回原运行状态 */
void us673_ota_dispatch_frame(uint16_t cmd, const uint8_t *data, uint16_t len); /*!< 转发OTA协议帧 */
/* 工厂音频模块内部接口（定义在 drv_us673_factory.c）。 */
esp_err_t us673_factory_init(void); /*!< 创建工厂模式锁和控制同步对象 */
void us673_factory_deinit(void); /*!< 释放工厂模式全部资源 */
bool factory_audio_ready(void); /*!< 查询工厂模块是否完成初始化 */
bool factory_audio_active(void); /*!< 查询任一工厂音频模式是否生效 */
bool factory_audio_loopback(void); /*!< 查询当前是否为 MIC 到扬声器回环 */
bool factory_audio_handle_wake(void); /*!< 在产测模式消费唤醒事件 */
bool factory_audio_handle_pcm(const uint8_t *data, int len); /*!< 在回环模式消费上行 PCM */
int factory_audio_fill_pcm(uint8_t *buf, int cap); /*!< 生成音调或静音 PCM */
void factory_audio_force_off(void); /*!< 强制清除工厂模式标志 */
bool us673_factory_request(int mode); /*!< 同步请求播放 actor 切换工厂模式 */
void us673_factory_apply(int mode); /*!< 在播放 actor 中应用工厂模式 */
void us673_factory_ctrl_complete(uint32_t seq, bool status); /*!< 回填工厂控制结果 */
bool us673_play_factory_post_ctrl(int mode, uint32_t sync_id); /*!< 投递工厂控制消息到播放 actor */

/* 普通麦克风上行模块内部接口（定义在 drv_us673_mic.c）。 */
void us673_mic_reset(void); /*!< 清空麦克风模块私有状态 */
void us673_mic_handle_wake(const uint8_t *data, uint16_t len); /*!< 处理唤醒上报 */
void us673_mic_handle_vad_start(void); /*!< 处理 VAD 开始通知 */
void us673_mic_handle_pcm(const uint8_t *data, uint16_t len); /*!< 处理普通上行编码帧 */
void us673_mic_handle_asr_timeout(void); /*!< 处理离线识别超时 */
void us673_mic_handle_keyword(const uint8_t *data, uint16_t len); /*!< 处理离线命令词 */

/* 声学测试录音模块内部接口；on_* 仅由 CIAS RX 任务调用且不得阻塞。 */
/**
 * @brief 在 RX 任务启动前创建运行期稳定的 PCM 队列和确认信号量
 * @return ESP_OK 表示初始化成功，其他值表示资源创建失败
 */
esp_err_t us673_record_init(void);

/**
 * @brief 在 RX 任务删除后释放录音队列和确认信号量
 */
void us673_record_deinit(void);

/**
 * @brief 查询 RX 热路径当前是否接受 0x0123 数据
 * @return true 表示接收门已打开，false 表示关闭
 */
bool us673_record_active(void);

/**
 * @brief 在复位前同步清空播放 actor 的本地测试状态
 * @param[in] timeout_ms 等待 actor 完成的最长毫秒数
 * @return ESP_OK 表示清理完成，其他值表示状态异常或等待失败
 */
esp_err_t us673_play_test_force_idle(uint32_t timeout_ms);

/**
 * @brief 在复位边界关闭会话、作废确认并丢弃队列残留
 */
void us673_record_force_idle(void);

/**
 * @brief 在硬复位恢复成功后解除旧确认隔离
 */
void us673_record_recovery_complete(void);

/**
 * @brief 消费录音启动确认
 * @param[in] status 芯片返回的启动状态
 * @param[in] mode 芯片返回的实际录音模式
 */
void us673_record_on_start_ack(uint8_t status, uint8_t mode);

/**
 * @brief 消费录音停止确认
 * @param[in] status 芯片返回的停止状态
 */
void us673_record_on_stop_ack(uint8_t status);

/**
 * @brief 非阻塞接收一帧测试 PCM
 * @param[in] sequence CIAS fill_data 携带的连续帧序号
 * @param[in] data PCM 负载缓冲区
 * @param[in] len PCM 负载字节数
 */
void us673_record_on_pcm(uint32_t sequence, const uint8_t *data, uint16_t len);

/* CIAS 协议层(定义在 drv_us673_cias.c) */
void cias_runtime_reset(void); /*!< 复位协议层私有运行状态 */
typedef struct {
    bool ota_allowed;      /*!< true=OTA 进行中仍允许发送此帧 */
    bool owner_fixed;      /*!< true=此播放帧属于 owner_gen 记录的播放轮次；若发送前已切换到新一轮则丢弃 */
    uint32_t owner_gen;    /*!< 创建此播放帧时保存的播放轮次编号，仅 owner_fixed=true 时使用 */
    TickType_t wait_ticks; /*!< TX 队列满时最多等待的系统节拍数，0=不等待 */
} cias_send_options_t;

/**
 * @brief 组装 CIAS 帧并排入 UART 发送队列
 *
 * @param[in] cmd      CIAS 命令字
 * @param[in] fill     写入 CIAS 帧头的 fill_data 标记
 * @param[in] len      负载长度，范围为 0..CIAS_MAX_DATA_LEN
 * @param[in] buf      负载数据；len 为 0 时可传 NULL
 * @param[in] options  发送策略；传 NULL 表示非 OTA、使用当前播放轮次且队列满时不等待
 * @return true 成功排入发送队列，false 被状态门禁拒绝、参数非法或队列无空位
 */
bool cias_send(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf,
               const cias_send_options_t *options);
/**
 * @brief 请求 RX 任务清空分帧状态并同步等待完成
 * @param[in] timeout_ms 等待 RX 任务确认的最长毫秒数
 * @return true 表示复位完成，false 表示等待超时
 */
bool cias_parser_reset_sync(uint32_t timeout_ms);

/**
 * @brief 设置强制复位窗口的链路静默门禁
 * @param[in] quiesced true 时仅放行恢复命令，false 时恢复普通业务帧
 */
void cias_set_link_quiesced(bool quiesced);

/**
 * @brief 冷启动或工厂恢复时按历史容错策略尝试排入默认配置
 */
void cias_config_after_ready(void);

/**
 * @brief 录音强制复位时严格执行握手和恢复配置
 * @return true 表示握手及全部恢复帧均成功，false 表示任一步失败
 */
bool cias_recovery_config_after_ready(void);
void cias_tx_task(void *arg); /*!< 运行 CIAS TX 任务 */
void cias_rx_task(void *arg); /*!< 运行 CIAS RX 任务 */
/**
 * @brief 绑定或解绑 UART 驱动事件队列
 *
 * 事件队列由 CIAS RX 任务非阻塞排空，用于观测 FIFO 溢出/环形缓冲满等
 * 底层接收异常；数据本身仍由 UART 驱动写入环形缓冲，不依赖本队列。
 *
 * @param[in] event_queue uart_driver_install 输出的事件队列句柄；传 NULL 表示解绑
 * @return 无
 */
void cias_rx_event_attach(QueueHandle_t event_queue);
void drv_us673_power_on(void); /*!< 使 US673 上电 */
void drv_us673_power_off(void); /*!< 使 US673 下电 */

/* 播放控制码由唯一播放队列串行分派；顺序即内部兼容值。 */
enum {
    PC_SET_BOOK,          /*!< 进入或退出有声书数据源 */
    PC_RESET_OWNER,       /*!< 递增所有者代次并清理旧播放轮次 */
    PC_PLAY_END,          /*!< 结束当前普通云播放轮次 */
    PC_PLAY_RESET,        /*!< 清空仍属于当前代次的播放缓冲 */
    PC_FORCE_END,         /*!< 同步强制结束当前有声书轮次 */
    PC_ARM_FOLLOWUP,      /*!< 武装书流结束后的免唤醒开麦 */
    PC_CLEAR_FOLLOWUP,    /*!< 取消书流结束后的开麦动作 */
    PC_UPLINK_BEGIN,      /*!< 开始半双工上行阻塞窗口 */
    PC_UPLINK_CLEAR,      /*!< 清除半双工上行阻塞窗口 */
    PC_REPLY_ALL_SENT,    /*!< 标记普通 TTS 数据已全部入队 */
    PC_BOOK_ALL_SENT,     /*!< 标记有声书章节数据已全部入队 */
    PC_SET_PREBUF,        /*!< 更新有声书起播预缓冲门限 */
    PC_RECOVER,           /*!< 同步重建当前书流播放轮次 */
    PC_DRAIN_TIMEOUT,     /*!< 处理播放排空确认超时 */
    PC_OTA_BEGIN,         /*!< 清空播放状态并进入 OTA 静默 */
    PC_FACTORY_APPLY,     /*!< 在播放 actor 内切换工厂音频模式 */
    PC_TEST_PCM_START,    /*!< 声学测试切换为PCM并启动播放 */
    PC_TEST_PCM_FINISH,   /*!< 声学测试标记EOF */
    PC_TEST_PCM_STOP,     /*!< 声学测试中断并恢复MP3 */
    PC_TEST_LOCAL_RESET,  /*!< 仅同步清理测试播放actor状态 */
};

/* 有声书模块内部接口（定义在 drv_us673_book.c）。 */
esp_err_t us673_book_init(void); /*!< 创建书流缓存和控制同步对象 */
void us673_book_deinit(void); /*!< 释放书流模块全部资源 */
int us673_book_write_lead(const uint8_t *data, int len); /*!< 处理流首对齐并写入播放环 */
bool us673_book_lead_pending(void); /*!< 查询流首是否仍待对齐 */
bool us673_book_eof(void); /*!< 查询章节数据是否已全部入队 */
bool us673_book_prebuffer_hold(int ring_used); /*!< 判断当前 GET 是否应继续等待预缓冲 */
void us673_book_on_empty(void); /*!< 记录章节未结束时的欠载 */
void us673_book_on_data_sent(void); /*!< 清除已恢复供数的欠载状态 */
void us673_book_on_stream_reopened(void); /*!< 处理书流重新打开 */
void us673_book_on_stream_started(void); /*!< 处理书流开始供数 */
void us673_book_ctrl_set(bool is_book); /*!< 在 actor 中切换书流模式 */
void us673_book_ctrl_all_sent(void); /*!< 在 actor 中标记章节 EOF */
void us673_book_ctrl_set_prebuffer(uint32_t bytes); /*!< 在 actor 中更新预缓冲门限 */
bool us673_book_ctrl_force_end(void); /*!< 在 actor 中强制结束书流 */
bool us673_book_ctrl_recover(uint32_t owner_gen); /*!< 在 actor 中按所有者代次恢复书流 */
void us673_book_ctrl_complete(uint32_t seq, bool status); /*!< 回填同步书流控制结果 */
void us673_book_ctrl_arm_followup(void); /*!< 武装书后免唤醒开麦 */
void us673_book_ctrl_clear_followup(void); /*!< 取消书后免唤醒开麦 */
void us673_book_on_owner_reset(void); /*!< 所有者重置时清理书流状态 */
void us673_book_on_play_end(void); /*!< 普通播放结束时清理书流 EOF */
void us673_book_on_uplink_begin(void); /*!< 上行阻塞开始时清理书流 EOF */
void us673_book_on_uplink_clear(void); /*!< 上行阻塞结束时清理书流跟随状态 */
bool us673_book_on_tts_end(bool cloud_done); /*!< 处理播放结束并判断是否需要开麦 */
void us673_book_on_drain_timeout(void); /*!< 锁存书流排空超时 */
void us673_book_on_ota_begin(void); /*!< OTA 接管时清空书流状态 */
bool us673_book_prompt_prepare(bool took_book); /*!< 提示音抢占前保存书流恢复条件 */
bool us673_book_prompt_restore(bool resume_book); /*!< 提示音结束后恢复书流 */
void us673_book_prompt_drained(void); /*!< 提示音排空后重置书流预缓冲计时 */

/* 播放引擎提供给有声书模块的窄 host 接口，不暴露 s_play。 */
bool us673_play_book_post_ctrl(uint16_t ctrl, uint32_t arg); /*!< 投递异步书流控制消息 */
bool us673_play_book_post_ctrl_sync(uint16_t ctrl, uint32_t arg, uint32_t sync_id); /*!< 投递带完成序号的书流控制消息 */
bool us673_play_book_post_feed(const uint8_t *data, uint16_t len); /*!< 投递一块书流数据 */
bool us673_play_book_channel_owned(void); /*!< 查询播放器当前是否归书流所有 */
int us673_play_book_ring_used(void); /*!< 查询书流播放环已用字节数 */
void us673_play_book_ring_write(const uint8_t *data, int len); /*!< 向书流播放环写入数据 */
int us673_play_book_ring_peek(uint8_t *buf, int max_len); /*!< 查看但不消费书流头部数据 */
void us673_play_book_ring_drop(int len); /*!< 丢弃书流头部指定字节数 */
bool us673_play_book_ring_prepend(const uint8_t *data, int len); /*!< 向书流头部插入恢复前导 */
void us673_play_book_stat_add_in(int len); /*!< 累加书流输入统计 */
void us673_play_book_prebuffer_timer_arm(void); /*!< 启动书流预缓冲超时 */
void us673_play_book_prebuffer_timer_disarm(void); /*!< 停止书流预缓冲超时 */
void us673_play_book_serve_get(void); /*!< 尝试响应已挂起的书流 GET */
void us673_play_book_release_uplink(void); /*!< 在书流 EOF 后释放上行门控 */
bool us673_play_book_force_end_core(void); /*!< 在 actor 内结束当前书流 */
bool us673_play_book_recover_core(uint32_t owner_gen); /*!< 在 actor 内重建书流播放轮次 */
void us673_play_book_restore_core(void); /*!< 在 actor 内恢复提示音抢占的书流 */

#ifdef __cplusplus
}
#endif
