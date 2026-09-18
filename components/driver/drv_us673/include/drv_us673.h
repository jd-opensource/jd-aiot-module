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
extern "C"
{
#endif

/* ── 公共声明：常量和类型 ────────────────────────────────────────────── */

/* 单次 drv_us673_play_feed() 调用允许的最大 payload（即 CIAS 线上数据上限）。
   生产者必须拆分更大的缓冲区；超长数据会被丢弃。该值也是 svc_ai_cloud
   拆分 BINARY 帧的唯一真值源。 */
#define DRV_US673_FEED_MAX_LEN 1024                                             /*!< 单次流式写入允许的最大负载字节数 */

/* 下游播放环形缓冲区容量，以及服务层和驱动层共用的安全高水位。 */
#define DRV_US673_PLAY_RING_BYTES            (2 * 1024 * 1024)                  /*!< 下行播放环形缓冲区容量 */
#define DRV_US673_PLAY_RING_HIGH_WATER_BYTES (DRV_US673_PLAY_RING_BYTES - 128 * 1024) /*!< 播放环背压高水位 */

/* 无法根据文件大小和时长计算时，使用约 10 秒的 128kbps MP3 作为回退水位。 */
#define DRV_US673_BOOK_PREBUFFER_FALLBACK_BYTES (160 * 1024)                    /*!< 无法估算码率时的书流预缓冲门限 */

/**
 * @brief  所属方提供的回调（依赖倒置）；均可选，在驱动 RX/播放器上下文中执行，
 *         必须简短且不可阻塞。
 * @note   data/len 表示回调携带的数据及字节数，ctx 为共享上下文；状态查询回调返回
 *         true 表示对应能力或状态已启用，false 表示未启用。
 */
typedef struct
{
    void (*on_wake)(void *ctx);                                                 /*!< US673 上报唤醒词 */
    void (*on_offline_keyword)(const uint8_t *data, uint16_t len, void *ctx);   /*!< 本地 ASR 文本 (0x0309) */
    void (*on_offline_asr_timeout)(void *ctx);                                  /*!< 本地 ASR 窗口结束 (0x0120) */
    void (*on_uplink_ready)(void *ctx);                                         /*!< 一个 opus 包已入上行队列 */
    void (*on_reply_finished)(void *ctx);                                       /*!< 云端回复播放完成 (0x020d) */
    void (*on_restarted)(void *ctx);                                            /*!< US673 意外重新初始化（主动上报 0x050C） */
    bool (*audio_enabled)(void *ctx);                                           /*!< MIC/唤醒是否启用；NULL 默认 true */
    bool (*chat_active)(void *ctx);                                             /*!< 是否处于对话会话；NULL 默认 false */
    bool (*multi_dialogue)(void *ctx);                                          /*!< 是否全双工对话；NULL 默认 true */
    void *ctx;                                                                  /*!< 传给所有回调 */
} drv_us673_config_t;

typedef enum
{
    DRV_US673_PROMPT_DONE_PLAYED = 0,                                           /*!< 提示音播放完成 */
    DRV_US673_PROMPT_DONE_FAILED,                                               /*!< 提示音播放失败 */
    DRV_US673_PROMPT_DONE_CANCELED,                                             /*!< 提示音播放已取消 */
} drv_us673_prompt_done_reason_t;

/**
 * @brief 在提示音抢占前处理当前书流。
 * @param[in] ctx 调用方上下文指针。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
typedef bool (*drv_us673_prompt_takeover_cb_t)(void *ctx);
/**
 * @brief 通知提示音批次的最终状态。
 * @param[in] took_book 是否抢占了有声书播放。
 * @param[in] reason 提示音结束原因。
 * @param[in] ctx 调用方上下文指针。
 * @return 无。
 */
typedef void (*drv_us673_prompt_done_cb_t)(bool took_book, drv_us673_prompt_done_reason_t reason, void *ctx);

/* 本地声学测试数据类型。 */
typedef enum
{
    DRV_US673_RECORD_RAW_REF = 1,                                               /*!< 双声道交织：CH1 MIC原声，CH2 AEC参考 */
    DRV_US673_RECORD_RAW_AEC = 2,                                               /*!< 双声道交织：CH1 MIC原声，CH2 AEC输出 */
} drv_us673_record_mode_t;

#define DRV_US673_RECORD_FRAME_BYTES 1024                                       /*!< 0x0123 每帧固定 PCM 负载字节数 */

typedef struct
{
    uint32_t sequence;                                                          /*!< 取自 CIAS fill_data，小端连续帧序号 */
    uint8_t data[DRV_US673_RECORD_FRAME_BYTES];                                 /*!< 16kHz/16bit/双声道交织 PCM */
} drv_us673_record_frame_t;

/**
 * @brief 处理 US673 OTA 命令范围的入站帧。
 * @param[in] cmd CIAS 命令字。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @param[in] ctx 调用方上下文指针。
 * @return 无。
 */
typedef void (*drv_us673_ota_frame_cb_t)(uint16_t cmd, const uint8_t *data, uint16_t len, void *ctx);

/**
 * @brief 接收从 US673 转发到 PC 的原始字节。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return 无。
 */
typedef void (*drv_us673_host_sink_cb_t)(const uint8_t *data, int len);

/* ── 内部声明：协议常量、类型和共享变量 ──────────────────────────────── */

/* ── CIAS 线上协议（US673）──────────────────────────────────────────────── */
#define CIAS_UART_NUM      UART_NUM_2                                           /*!< CIAS 链路使用的 UART 控制器 */
#define CIAS_UART_TX_PIN   17                                                   /*!< CIAS UART 发送引脚 */
#define CIAS_UART_RX_PIN   18                                                   /*!< CIAS UART 接收引脚 */
#define CIAS_UART_BAUD     1000000                                              /*!< CIAS UART 波特率 */
#define CIAS_UART_BUF_SIZE 2048                                                 /*!< CIAS UART 驱动缓冲区字节数 */

#define CIAS_STANDARD_MAGIC 0x5A5AA5A5                                          /* 线上小端序：A5 A5 5A 5A */
#define CIAS_MAX_DATA_LEN   DRV_US673_FEED_MAX_LEN                              /* 公共唯一真值源（1024） */
#define CIAS_FRAME_BUF_LEN  (CIAS_MAX_DATA_LEN + 16 + 16)                       /*!< CIAS 帧缓冲区总容量 */
#define PLAY_DATA_MAX_LEN   DRV_US673_FEED_MAX_LEN                              /*!< 单帧播放数据最大字节数 */
#define ENCODE_DATA_MAX_LEN 256                                                 /*!< 单个上行编码包最大字节数 */

#define PLAY_RING_BUF_SIZE    DRV_US673_PLAY_RING_BYTES                         /* 公共唯一真值源 */
#define ENCODE_DATA_QUEUE_LEN 50                                                /*!< 上行编码包队列深度 */
#define CIAS_TX_QUEUE_LEN     8                                                 /*!< CIAS 发送队列深度 */

#define CODEC_HANG_TIMEOUTS 6                                                   /*!< 连续编解码超时判定挂起的次数 */

#define CIAS_DEC_TYPE_MP3  0x00000001                                           /*!< US673 MP3 解码类型值 */
#define CIAS_ENC_TYPE_OPUS 0x00100000                                           /*!< US673 Opus 编码类型值 */
#define CIAS_DEC_TYPE_PCM  0x00000100                                           /* AUDIO_CODING_PCM：产线音调/回环（16 kHz/16 位单声道） */

/* 产线音频测试模式（drv_us673_factory_audio）。 */
#define FACTORY_TONE_OFF     0                                                  /* 退出产测并恢复正常编解码配置 */
#define FACTORY_TONE_1KHZ    1                                                  /* 播放 16 kHz 单声道 1 kHz 测试音 */
#define FACTORY_TONE_SILENCE 2                                                  /* 播放 16 kHz 单声道静音数据 */
#define FACTORY_LOOPBACK     3                                                  /* 将 MIC 原始 PCM 回送到扬声器 */

/* CIAS 帧头 fill_data 的业务标记。 */
#define DEF_FILL 0x12345678                                                     /* 普通控制帧和非 MP3 数据 */
#define MP3_FILL 0x12345688                                                     /* MP3 播放数据 */

/* 本驱动使用的 CIAS 命令子集。 */
#define BYLE_CODEC_WAKE_UP                0x0102                                /* RX：唤醒词及可选 RMS 上报 */
#define BYLE_CODEC_PCM_MIDDLE             0x0105                                /* RX：对话 Opus 或产测 PCM 数据 */
#define BYLE_CODEC_PCM_FINISH             0x0106                                /* RX：本轮麦克风数据结束 */
#define BYLE_CODEC_VAD_START              0x0108                                /* RX：新一轮 VAD 开始 */
#define BYLE_CODEC_VAD_END                0x0103                                /* RX：VAD 检测结束 */
#define BYLE_CODEC_EXIT_WAKE_UP           0x0109                                /* TX/RX：退出唤醒并停止采集 */
#define BYLE_CODEC_SET_ENTER_WAKE_UP      0x0114                                /* TX：无需唤醒词直接进入采集 */
#define BYLE_CODEC_SET_AUDIO_VOLUME       0x0117                                /* TX：设置扬声器音量 */
#define BYLE_CODEC_SET_VOLUME_MUTE_STATE  0x0119                                /* TX/RX：设置或查询扬声器静音状态 */
#define BYLE_CODEC_SET_ENC_TYPE           0x011D                                /* TX：设置上行编码格式 */
#define BYLE_CODEC_SET_DEC_TYPE           0x011E                                /* TX：设置下行解码格式 */
#define BYLE_CODEC_SET_WAKE_ENABLE        0x0121                                /* TX：启停本地唤醒 */
#define BYLE_CODEC_SET_MIC_AEC_GAIN       0x0122                                /* TX：设置 MIC 与 AEC 增益 */
#define BYLE_CODEC_SET_AUDIO_START_RECORD 0x011A                                /* TX:mode(1B)，RX:status+实际mode */
#define BYLE_CODEC_SET_AUDIO_STOP_RECORD  0x011B                                /* TX:空负载，RX:status(1B) */
#define BYLE_CODEC_RECORD_PCM_DATA        0x0123                                /* RX:fill=连续序号，payload=1024B双声道PCM */
#define BYLE_CODEC_SEND_ASR_TIMEOUT       0x0120                                /* RX：本地识别窗口超时 */
#define BYLE_CODEC_CIAS_SEND_KEY_WORD     0x0309                                /* RX：本地命令词 UTF-8 文本 */
#define BYLE_CODEC_NET_PLAY_START_CODEC   0x0201                                /* TX：启动网络音频播放 */
#define BYLE_CODEC_PLAY_DATA_GET          0x020a                                /* RX：US673 请求下一块播放数据 */
#define BYLE_CODEC_PLAY_DATA_RECV         0x020b                                /* TX：返回一块播放数据 */
#define BYLE_CODEC_PLAY_DATA_END          0x020c                                /* TX：声明本轮播放数据已全部发送 */
#define BYLE_CODEC_PLAY_TTS_END           0x020d                                /* RX：中断确认或播放排空完成 */
#define BYLE_CODEC_INTERRUPT_TTS_PLAY     0x0217                                /* TX：中断当前播放 */
#define BYLE_CODEC_CIAS_GET_VERSION       0x0516                                /* TX/RX：查询并返回固件版本 */
#define BYLE_CODEC_CIAS_AUDIO_SYS_READY   0x0601                                /* RX：音频子系统就绪通知 */

/* CIAS OTA 与初始化命令；高频数据帧仍由 cias_log_frame 过滤。 */
#define BYLE_CODEC_CIAS_OTA_START                0x0501                          /* TX：开始 US673 OTA */
#define BYLE_CODEC_OTA_DATA                      0x0502                          /* TX：发送一包 US673 固件数据 */
#define BYLE_CODEC_CIAS_OTA_SUCCESS              0x0503                          /* RX：US673 OTA 成功 */
#define BYLE_CODEC_CIAS_FACTORY_TEST_ENG_THR_SET 0x050C                          /* RX：工厂阈值或芯片初始化上报 */
#define BYLE_CODEC_CIAS_OTA_FAIL                 0x050F                          /* RX：US673 OTA 失败 */
#define BYLE_CODEC_CIAS_OTA_CHECKSUM_ERROR       0x0513                          /* RX：US673 OTA 校验失败 */
#define BYLE_CODEC_OTA_DATA_OK                   0x0514                          /* RX：确认上一包固件数据 */
#define BYLE_CODEC_CIAS_OTA_DATA_FINISH          0x0515                          /* TX：US673 OTA 数据发送完成 */

#pragma pack(1)
typedef struct
{
    uint32_t magic;                                                             /*!< CIAS 固定帧魔数 */
    uint16_t checksum;                                                          /*!< 帧头与负载校验值 */
    uint16_t type;                                                              /*!< CIAS 命令字 */
    uint16_t len;                                                               /*!< 帧负载字节数 */
    uint16_t version;                                                           /*!< CIAS 协议版本 */
    uint32_t fill_data;                                                         /*!< 命令相关的附加标记或序号 */
} cias_head_t;
#pragma pack()

/* CIAS 增量接收解析阶段。 */
enum
{
    PARSE_STATE_MAGIC = 0,                                                      /*!< 搜索并收齐四字节帧魔数 */
    PARSE_STATE_HEADER,                                                         /*!< 收齐剩余帧头并校验负载长度 */
    PARSE_STATE_DATA,                                                           /*!< 收齐负载并校验后分发命令 */
};

typedef struct
{
    int len;                                                                    /*!< 编码音频的有效字节数 */
    uint8_t data[ENCODE_DATA_MAX_LEN];                                          /*!< 上行编码音频数据 */
} encode_packet_t;
typedef struct
{
    uint16_t total_len;                                                         /*!< 待发送 CIAS 帧的总字节数 */
    bool ota_allowed;                                                           /*!< OTA 期间是否允许发送此帧 */
    bool owner_guarded;                                                         /*!< 是否按播放器所有者代际校验此帧 */
    uint32_t owner_gen;                                                         /*!< 创建帧时记录的播放器所有者代际 */
    uint8_t frame[CIAS_FRAME_BUF_LEN];                                          /*!< 完整 CIAS 帧数据 */
} cias_tx_frame_t;

#define CLOUD_DRAIN_WDT_US           (25 * 1000 * 1000)                         /*!< 云播放排空看门狗时限，单位为微秒 */
#define CIAS_BOOK_PREBUF_MAX_HOLD_US (20 * 1000 * 1000)                         /* 降级起播上限；US673 GET 看门狗约 31 秒 */
#define BOOK_SILENCE_FRAMES          3                                          /*!< 书流恢复时补入的静音帧数 */
#define BOOK_MP3_FRAME_MAX           2048                                       /* 帧长上限（覆盖 320kbps/44.1k 的 1045B）；静音缓冲区据此分配 */
#define BOOK_LEAD_SCAN_MAX           4096                                       /* 流首帧对扫描窗口（跨次写入累积） */
#define US673_POWER_PIN              GPIO_NUM_9                                 /*!< US673 电源控制 GPIO */

/* ── CIAS共享资源（生命周期创建，协议和OTA路径共同使用）────────────────── */
typedef struct
{
    QueueHandle_t tx_queue;                                                     /* 待发送CIAS帧队列 */
    QueueHandle_t encode_queue;                                                 /* 待上送云端的编码音频队列 */
    SemaphoreHandle_t tx_mutex;                                                 /* 保护UART发送与独占模式切换 */
    SemaphoreHandle_t audio_ready_sem;                                          /* 等待US673启动握手完成 */
    TaskHandle_t rx_task;                                                       /* CIAS串口接收任务句柄 */
    TaskHandle_t tx_task;                                                       /* CIAS串口发送任务句柄 */
} drv_us673_cias_resources_t;

extern drv_us673_cias_resources_t s_cias_res;                                   /*!< CIAS 共享运行期资源 */
extern drv_us673_config_t s_cb;                                                 /*!< 驱动回调配置快照 */

/* 本地刷机桥接状态。 */
#define BRIDGE_IDLE_TIMEOUT_US (30 * 1000000)                                   /* 覆盖 US673 完成及切换分区的最长静默时间 */
extern const uint8_t BRIDGE_EXIT_MAGIC[8];                                      /* 完整匹配后重启退出桥接 */
extern volatile bool s_bridge_active;                                           /* 当前是否处于桥接状态 */
extern volatile int64_t s_bridge_last_us;                                       /* 最近一次桥接收发时间 */
extern uint8_t s_bridge_exit_match;                                             /* 已匹配的退出魔数前缀长度 */
extern drv_us673_host_sink_cb_t s_bridge_host_sink;                             /* US673 至 PC 的数据回调 */

/* CIAS 发送选项。 */
typedef struct
{
    bool ota_allowed;                                                           /*!< true=OTA 进行中仍允许发送此帧 */
    bool owner_fixed;                                                           /*!< true=此播放帧属于 owner_gen 记录的播放轮次；若发送前已切换到新一轮则丢弃 */
    uint32_t owner_gen;                                                         /*!< 创建此播放帧时保存的播放轮次编号，仅 owner_fixed=true 时使用 */
    TickType_t wait_ticks;                                                      /*!< TX 队列满时最多等待的系统节拍数，0=不等待 */
} cias_send_options_t;

/* 播放控制码由唯一播放队列串行分派；顺序即内部兼容值。 */
enum
{
    PC_SET_BOOK,                                                                /*!< 进入或退出有声书数据源 */
    PC_RESET_OWNER,                                                             /*!< 递增所有者代次并清理旧播放轮次 */
    PC_PLAY_END,                                                                /*!< 结束当前普通云播放轮次 */
    PC_PLAY_RESET,                                                              /*!< 清空仍属于当前代次的播放缓冲 */
    PC_FORCE_END,                                                               /*!< 同步强制结束当前有声书轮次 */
    PC_ARM_FOLLOWUP,                                                            /*!< 武装书流结束后的免唤醒开麦 */
    PC_CLEAR_FOLLOWUP,                                                          /*!< 取消书流结束后的开麦动作 */
    PC_UPLINK_BEGIN,                                                            /*!< 开始半双工上行阻塞窗口 */
    PC_UPLINK_CLEAR,                                                            /*!< 清除半双工上行阻塞窗口 */
    PC_REPLY_ALL_SENT,                                                          /*!< 标记普通 TTS 数据已全部入队 */
    PC_BOOK_ALL_SENT,                                                           /*!< 标记有声书章节数据已全部入队 */
    PC_SET_PREBUF,                                                              /*!< 更新有声书起播预缓冲门限 */
    PC_RECOVER,                                                                 /*!< 同步重建当前书流播放轮次 */
    PC_DRAIN_TIMEOUT,                                                           /*!< 处理播放排空确认超时 */
    PC_OTA_BEGIN,                                                               /*!< 清空播放状态并进入 OTA 静默 */
    PC_FACTORY_APPLY,                                                           /*!< 在播放 actor 内切换工厂音频模式 */
    PC_TEST_PCM_START,                                                          /*!< 声学测试切换为PCM并启动播放 */
    PC_TEST_PCM_FINISH,                                                         /*!< 声学测试标记EOF */
    PC_TEST_PCM_STOP,                                                           /*!< 声学测试中断并恢复MP3 */
    PC_TEST_LOCAL_RESET,                                                        /*!< 仅同步清理测试播放actor状态 */
};

/* ── 公共 API ─────────────────────────────────────────────────────────── */
/**
 * @brief 初始化 US673 链路、UART2、任务、缓冲区并上电。
 * @param[in] config 驱动配置及回调集合。
 * @return ESP_OK 表示成功；其他错误码表示初始化失败原因。
 */
esp_err_t drv_us673_init(const drv_us673_config_t *config);

/**
 * @brief 关闭链路并释放全部资源。
 * @return 无。
 */
void drv_us673_deinit(void);

/* ── 提示音播放（最高优先级生产者）─────────────────────────────────────── */

/**
 * @brief 注册提示音/书流仲裁回调。
 * @param[in] takeover 提示音抢占前回调；可为 NULL。
 * @param[in] done 提示音终态回调；可为 NULL。
 * @param[in] ctx 调用方上下文指针。
 * @return 无。
 */
void drv_us673_set_prompt_callbacks(drv_us673_prompt_takeover_cb_t takeover,
                                    drv_us673_prompt_done_cb_t done,
                                    void *ctx);

/**
 * @brief 将本地提示音加入播放队列，并抢占当前播放。
 * @param[in] name voice 挂载点下的提示音裸文件名。
 * @return true 表示已入队；false 表示参数、状态或队列容量不允许。
 */
bool drv_us673_play_prompt(const char *name);

/**
 * @brief 等待本次调用前已接受的所有提示音进入终态。
 * @param[in] timeout_ms 最长等待时间，单位为毫秒。
 * @return true 表示已全部进入终态；false 表示超时或未初始化。
 */
bool drv_us673_wait_prompts_idle(uint32_t timeout_ms);

/* ── 流式生产者（云端 TTS/有声书）──────────────────────────────────────── */

/**
 * @brief 将云端 TTS MP3 写入环形缓冲区（分块不超过 DRV_US673_FEED_MAX_LEN）。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return 无。
 */
void drv_us673_play_feed(const uint8_t *data,
                         int len);                                              /*!< 将云端 TTS MP3 写入环形缓冲区（分块不超过 DRV_US673_FEED_MAX_LEN） */
/**
 * @brief 有声书 MP3 成功进入播放队列时返回 true。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool drv_us673_play_feed_book(const uint8_t *data, int len);                    /*!< 有声书 MP3 成功进入播放队列时返回 true */
/**
 * @brief 通知当前流结束。
 * @return 无。
 */
void drv_us673_play_end(void);                                                  /*!< 通知当前流结束 */
/**
 * @brief 清空下行环形缓冲区。
 * @return 无。
 */
void drv_us673_play_reset(void);                                                /*!< 清空下行环形缓冲区 */
/**
 * @brief 自愈：为当前书流轮次重启 US673 播放引擎（ai_book 未排空看门狗）。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool drv_us673_book_recover(void);                                              /*!< 自愈：为当前书流轮次重启 US673 播放引擎（ai_book 未排空看门狗） */
/**
 * @brief 仅在当前书流轮次仍拥有播放器时原子复位并结束。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool drv_us673_book_force_end(void);                                            /*!< 仅在当前书流轮次仍拥有播放器时原子复位并结束 */
/**
 * @brief 有声书 EOF 控制入队成功时返回 true。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool drv_us673_book_all_sent(void);                                             /*!< 有声书 EOF 控制入队成功时返回 true */
/**
 * @brief 单次读取：会话中途 US673 是否重新初始化（主动上报 0x050C）。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool drv_us673_book_restart_pending(void);                                      /*!< 单次读取：会话中途 US673 是否重新初始化（主动上报 0x050C） */
/**
 * @brief 非消费读取：唤醒 RX 已到达但延迟所有权复位尚未完成。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool drv_us673_wake_pending(void);                                              /*!< 非消费读取：唤醒 RX 已到达但延迟所有权复位尚未完成 */
/**
 * @brief 仲裁/事件处理主动放弃所有权复位时清除唤醒锁存。
 * @return 无。
 */
void drv_us673_wake_acknowledge(void);                                          /*!< 仲裁/事件处理主动放弃所有权复位时清除唤醒锁存 */
/**
 * @brief 当前书流排空是否被看门狗强制置为空闲。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool drv_us673_book_drain_timed_out(void);                                      /*!< 当前书流排空是否被看门狗强制置为空闲 */
/**
 * @brief 唤醒/插话时将播放器所有权复位为 IDLE。
 * @return 无。
 */
void drv_us673_reset_owner(void);                                               /*!< 唤醒/插话时将播放器所有权复位为 IDLE */
/**
 * @brief US673 仍有音频待播放时返回 true。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool drv_us673_is_playing(void);                                                /*!< US673 仍有音频待播放时返回 true */
/**
 * @brief 返回已缓冲但尚未拉取的字节数，用于背压。
 * @return 返回已缓冲但尚未拉取的字节数。
 */
int drv_us673_pending_bytes(void);                                              /*!< 返回已缓冲但尚未拉取的字节数，用于背压 */
/**
 * @brief 书流模式控制成功入队时返回 true。
 * @param[in] is_book 是否启用有声书模式。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool drv_us673_set_book(bool is_book);                                          /*!< 书流模式控制成功入队时返回 true */
/**
 * @brief 设置有声书起播前 ESP 侧可播放字节门限。
 * @param[in] bytes 起播前的预缓冲字节门限。
 * @return 无。
 */
void drv_us673_set_book_prebuffer_bytes(int bytes);                             /*!< 设置有声书起播前 ESP 侧可播放字节门限 */
/**
 * @brief 当前轮次为有声书时返回 true。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool drv_us673_is_book(void);                                                   /*!< 当前轮次为有声书时返回 true */
/**
 * @brief 仅当前书流轮次拥有活动播放器时返回 true。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool drv_us673_book_owns_player(void);                                          /*!< 仅当前书流轮次拥有活动播放器时返回 true */
/**
 * @brief 使能书流后续回复完成后的 MIC 开启。
 * @return 无。
 */
void drv_us673_arm_book_followup(void);                                         /*!< 使能书流后续回复完成后的 MIC 开启 */
/**
 * @brief 书流周期被抢占时取消已使能的 MIC 开启。
 * @return 无。
 */
void drv_us673_clear_book_followup(void);                                       /*!< 书流周期被抢占时取消已使能的 MIC 开启 */

/* ── 半双工上行门控及回复完成信号 ───────────────────────────────────────── */

/**
 * @brief 单轮 ASR 结束后禁止上行，直至回复播完。
 * @return 无。
 */
void drv_us673_uplink_block_begin(void);                                        /*!< 单轮 ASR 结束后禁止上行，直至回复播完 */
/**
 * @brief TTS 已完成入队；环形缓冲区排空后结束回复。
 * @return 无。
 */
void drv_us673_reply_all_sent(void);                                            /*!< TTS 已完成入队；环形缓冲区排空后结束回复 */
/**
 * @brief 唤醒/退出时强制解除上行禁止。
 * @return 无。
 */
void drv_us673_uplink_block_clear(void);                                        /*!< 唤醒/退出时强制解除上行禁止 */

/**
 * @brief 将当前对话会话状态下推到驱动。
 * @param[in] active 对话会话是否活跃。
 * @return 无。
 */
void drv_us673_set_chat_active(bool active);

/**
 * @brief 查询当前对话是否全双工（多轮）。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool drv_us673_is_multi_dialogue(void);

/**
 * @brief 运行时覆盖全双工/单轮模式。
 * @param[in] multi 是否启用全双工多轮模式。
 * @return 无。
 */
void drv_us673_set_multi_dialogue(bool multi);

/* ── 本地声学测试 ─────────────────────────────────────────────────────────
 * 录音模块独占 US673 测试录音资源；控制 API 在服务控制任务调用，PCM 接收由
 * CIAS RX 任务非阻塞投递，调用方通过 recv 从私有队列取走完整帧。 */

/**
 * @brief 原子占用测试模式。
 * @return ESP_OK 表示成功；其他错误码表示失败原因。
 */
esp_err_t drv_us673_record_reserve(void);

/**
 * @brief 测试模式完全退出后释放占用。
 * @return 无。
 */
void drv_us673_record_release(void);

/**
 * @brief 获取测试模式占用状态的临界区同步快照。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool drv_us673_record_reserved(void);

/**
 * @brief 打开一轮测试会话并清空稳定帧队列。
 * @return ESP_OK 表示成功；其他错误码表示失败原因。
 */
esp_err_t drv_us673_record_open(void);

/**
 * @brief 关闭接收门并复位队列，不释放运行期资源。
 * @return 无。
 */
void drv_us673_record_close(void);

/**
 * @brief 发送 0x011A 并同步等待确认。
 * @param[in] mode 目标工作模式。
 * @param[in] timeout_ms 最长等待时间，单位为毫秒。
 * @return ESP_OK 表示成功；其他错误码表示失败原因。
 */
esp_err_t drv_us673_record_start(drv_us673_record_mode_t mode, uint32_t timeout_ms);

/**
 * @brief 发送 0x011B 并同步等待确认。
 * @param[in] timeout_ms 最长等待时间，单位为毫秒。
 * @return ESP_OK 表示成功；其他错误码表示失败原因。
 */
esp_err_t drv_us673_record_stop(uint32_t timeout_ms);

/**
 * @brief 从测试队列取出一帧 PCM。
 * @param[out] frame 接收完整 PCM 帧的输出缓冲区。
 * @param[in] timeout_ms 最长等待时间，单位为毫秒。
 * @return 成功时返回帧字节数；超时或状态异常时返回非正值。
 */
int drv_us673_record_recv(drv_us673_record_frame_t *frame, uint32_t timeout_ms);

/**
 * @brief 获取 RX 热路径因队列满累计的丢帧数。
 * @return 返回累计丢帧数。
 */
uint32_t drv_us673_record_queue_drops(void);

/**
 * @brief 将播放 actor 切换到 16 kHz PCM 测试源。
 * @return ESP_OK 表示成功；其他错误码表示失败原因。
 */
esp_err_t drv_us673_test_play_start(void);

/**
 * @brief 有界投递一块单声道 PCM。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool drv_us673_test_play_feed(const uint8_t *data, int len);

/**
 * @brief 标记测试 PCM 结束并等待 0x020D 排空确认。
 * @param[in] timeout_ms 最长等待时间，单位为毫秒。
 * @return ESP_OK 表示成功；其他错误码表示失败原因。
 */
esp_err_t drv_us673_test_play_finish(uint32_t timeout_ms);

/**
 * @brief 中断测试播放并恢复 MP3 解码。
 * @param[in] timeout_ms 最长等待时间，单位为毫秒。
 * @return ESP_OK 表示成功；其他错误码表示失败原因。
 */
esp_err_t drv_us673_test_play_stop(uint32_t timeout_ms);

/**
 * @brief 异常恢复时硬复位 US673 并严格确认重新就绪。
 * @return ESP_OK 表示成功；其他错误码表示失败原因。
 */
esp_err_t drv_us673_record_force_reset(void);

/* ── 上行（录音）opus ───────────────────────────────────────────────────── */

/**
 * @brief 阻塞读取一个 US673 上行队列中的 opus 包，支持超时。
 * @param[in] buf 数据缓冲区。
 * @param[in] buf_len 目标缓冲区容量，单位为字节。
 * @param[in] timeout_ms 最长等待时间，单位为毫秒。
 * @return 返回已复制字节数；超时返回 0。
 */
int drv_us673_recv_encode(uint8_t *buf, int buf_len, int timeout_ms);
/**
 * @brief 清空上行 opus 队列。
 * @return 无。
 */
void drv_us673_encode_reset(void);                                              /*!< 清空上行 opus 队列 */

/* ── 控制/电源 ──────────────────────────────────────────────────────────── */

/**
 * @brief 将 0..100 音量透传给 US673，拒绝大于 100。
 * @param[in] volume_100 目标音量，范围为 0～100。
 * @return 无。
 */
esp_err_t drv_us673_set_volume(uint8_t volume_100);                             /*!< 将 0..100 音量透传给 US673，拒绝大于 100 */
/**
 * @brief 设置 US673 扬声器静音状态，并等待 0x0119 返回实际标记。
 * @param[in] muted true 表示静音，false 表示解除静音。
 * @return ESP_OK 表示状态已确认；其他值表示发送失败、超时或状态不一致。
 */
esp_err_t drv_us673_set_speaker_muted(bool muted);
/**
 * @brief 通过 0x0119 查询 US673 当前扬声器静音标记。
 * @param[out] muted 接收当前静音状态，不得为空。
 * @return ESP_OK 表示查询成功；其他值表示参数、发送或应答错误。
 */
esp_err_t drv_us673_get_speaker_muted(bool *muted);
/**
 * @brief 设置 US673 MIC/AEC 模拟增益（0..19，4 级为 0dB）。
 * @param[in] mic_gain MIC 模拟增益，范围为 0～19。
 * @param[in] aec_gain AEC 模拟增益，范围为 0～19。
 * @return 无。
 */
void drv_us673_set_mic_aec_gain(uint8_t mic_gain,
                                uint8_t aec_gain);                              /*!< 设置 US673 MIC/AEC 模拟增益（0..19，4 级为 0dB） */
/**
 * @brief false 时禁止 US673 KWS 唤醒。
 * @param[in] enable 是否启用本地唤醒。
 * @return 无。
 */
esp_err_t drv_us673_set_wake_enable(bool enable);                               /*!< false 时禁止 US673 KWS 唤醒 */
/**
 * @brief 返回当前 MIC/唤醒使能状态（audio_enable 唯一真值源）。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool drv_us673_get_wake_enable(void);                                           /*!< 返回当前 MIC/唤醒使能状态（audio_enable 唯一真值源） */
/**
 * @brief MCU OTA 结束后恢复唤醒开关。
 * @return 无。
 */
void drv_us673_ota_resume(void);                                                /*!< MCU OTA 结束后恢复唤醒开关 */
/**
 * @brief 返回 0x0102 唤醒能量 RMS（归一化 0..1）；US673 未发送则为 false。
 * @param[out] rms 接收归一化唤醒能量的输出指针。
 * @return true 表示已输出有效值；false 表示尚未收到唤醒能量。
 */
bool drv_us673_get_last_wake_rms(float *rms);                                   /*!< 返回 0x0102 唤醒能量 RMS（归一化 0..1）；US673 未发送则为 false */
/**
 * @brief 独占静默 CIAS 音频并进入 US673 OTA 模式。
 * @return ESP_OK 表示成功；其他错误码表示失败原因。
 */
esp_err_t drv_us673_ota_begin(void);                                            /*!< 独占静默 CIAS 音频并进入 US673 OTA 模式 */
/**
 * @brief OTA 任务未启动时解除通道占用。
 * @return 无。
 */
void drv_us673_ota_abort(void);                                                 /*!< OTA 任务未启动时解除通道占用 */
/**
 * @brief 返回当前 OTA 进行状态，RX 路径无锁读取。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool drv_us673_is_ota_running(void);                                            /*!< 返回当前 OTA 进行状态，RX 路径无锁读取 */
/**
 * @brief 排队 CIAS EXIT_WAKE_UP，从源头停止录音。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool drv_us673_mic_stop(void);                                                  /*!< 排队 CIAS EXIT_WAKE_UP，从源头停止录音 */
/**
 * @brief 使 US673 上电。
 * @return 无。
 */
void drv_us673_power_on(void);                                                  /*!< IO9 拉低，上电 */
/**
 * @brief 使 US673 下电。
 * @return 无。
 */
void drv_us673_power_off(void);                                                 /*!< IO9 拉高，下电并在深度睡眠期间锁存 */

/* ── 产线音频测试 ──────────────────────────────────────────────────────────
 *
 * 驱动 US673 扬声器/MIC 进行产线测试；US673 通过 GET 拉取时按需生成音调/回环数据。
 * 产线模式启用期间禁止唤醒上报。
 */

/**
 * @brief 进入或退出产线音频测试模式。
 * @param[in] mode 目标工作模式。
 * @return 无。
 */
void drv_us673_factory_audio(int mode);

/* ── US673 固件 OTA 帧桥接（依赖倒置）─────────────────────────────────────
 *
 * US673 升级复用 CIAS/UART2 链路（0x05xx）。OTA 状态机位于 iot_us673_ota；
 * 本驱动仅提供原始帧通道（发送原始 CIAS 帧，并将入站 0x05xx 路由到已注册处理函数），
 * 从而不引入 esp_ota/分区/OTA 任务依赖。
 */

/**
 * @brief 发送原始 CIAS 帧，供 US673 OTA 引擎使用。
 * @param[in] cmd CIAS 命令字。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return 无。
 */
void drv_us673_cias_send_raw(uint16_t cmd, const uint8_t *data, uint16_t len);

/**
 * @brief 注册入站 0x05xx OTA 帧处理函数。
 * @param[in] cb 待注册的回调；传 NULL 表示注销。
 * @param[in] ctx 调用方上下文指针。
 * @return 无。
 */
void drv_us673_set_ota_frame_handler(drv_us673_ota_frame_cb_t cb, void *ctx);

/* ── US673 本地刷机桥接（透传）─────────────────────────────────────────────
 *
 * ESP32 在 PC 工具（drv_at_uart 原生 USB）与 US673（UART2）之间透传原始字节。
 * 桥接期间关闭 ESP32 日志并暂停 CIAS 分帧；空闲约 30 秒或收到 8 字节退出魔数后重启退出。
 */

/**
 * @brief 进入透传并关闭日志、清空发送队列。
 * @return 无。
 */
void drv_us673_bridge_enter(void);                                              /*!< 进入透传并关闭日志、清空发送队列 */
/**
 * @brief 返回当前是否处于桥接状态。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool drv_us673_bridge_active(void);                                             /*!< 返回当前是否处于桥接状态 */
/**
 * @brief 向 US673 转发 PC 数据并匹配退出魔数。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return 无。
 */
void drv_us673_bridge_forward(const uint8_t *data, int len);                    /*!< 向 US673 转发 PC 数据并匹配退出魔数 */
/**
 * @brief 注册 US673 至 PC 的数据回调。
 * @param[in] cb 待注册的回调；传 NULL 表示注销。
 * @return 无。
 */
void drv_us673_set_bridge_host_sink(drv_us673_host_sink_cb_t cb);               /*!< 注册 US673 至 PC 的数据回调 */

/* ── 内部函数 ────────────────────────────────────────────────────────── */
/* 扬声器静音模块内部接口（定义在 drv_us673_speaker.c）。 */
/**
 * @brief 创建扬声器静音事务同步对象。
 * @return ESP_OK 表示成功；ESP_ERR_NO_MEM 表示资源不足。
 */
esp_err_t us673_speaker_init(void);
/**
 * @brief 释放扬声器静音事务同步对象。
 * @return 无。
 */
void us673_speaker_deinit(void);
/**
 * @brief 接收 0x0119 返回的当前静音标记。
 * @param[in] data 应答负载起始地址。
 * @param[in] len 应答负载长度。
 * @return 无。
 */
void us673_speaker_on_mute_response(const uint8_t *data, uint16_t len);

/* 播放模块内部接口（定义在 drv_us673_play.c）。 */
/**
 * @brief 创建播放器缓冲、队列和定时器。
 * @return ESP_OK 表示成功；其他错误码表示失败原因。
 */
esp_err_t us673_play_init(void);                                                /*!< 创建播放器缓冲、队列和定时器 */
/**
 * @brief 启动唯一播放引擎任务。
 * @return ESP_OK 表示成功；其他错误码表示失败原因。
 */
esp_err_t us673_play_start(void);                                               /*!< 启动唯一播放引擎任务 */
/**
 * @brief 停止任务并释放播放器资源。
 * @return 无。
 */
void us673_play_deinit(void);                                                   /*!< 停止任务并释放播放器资源 */
/**
 * @brief 转发0x020A取数事件。
 * @return 无。
 */
void us673_play_on_get(void);                                                   /*!< 转发0x020A取数事件 */
/**
 * @brief 转发0x020D播放确认。
 * @return 无。
 */
void us673_play_on_tts_end(void);                                               /*!< 转发0x020D播放确认 */
/**
 * @brief 通知播放器进入OTA静默。
 * @return 无。
 */
void us673_play_ota_begin(void);                                                /*!< 通知播放器进入OTA静默 */

/* 提示音模块内部接口（定义在 drv_us673_prompt.c）。 */
/**
 * @brief 创建提示音队列、缓冲与同步对象。
 * @return ESP_OK 表示成功；其他错误码表示失败原因。
 */
esp_err_t us673_prompt_init(void);                                              /*!< 创建提示音队列、缓冲与同步对象 */
/**
 * @brief 释放提示音模块全部资源。
 * @return 无。
 */
void us673_prompt_deinit(void);                                                 /*!< 释放提示音模块全部资源 */
/**
 * @brief 查询提示音状态机是否占用播放器。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool us673_prompt_active(void);                                                 /*!< 查询提示音状态机是否占用播放器 */
/**
 * @brief 查询提示音是否正在等待 0x020D。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool us673_prompt_waiting_end(void);                                            /*!< 查询提示音是否正在等待 0x020D */
/**
 * @brief 标记提示音结束后继续普通数据流。
 * @return 无。
 */
void us673_prompt_mark_follow_feed(void);                                       /*!< 标记提示音结束后继续普通数据流 */
/**
 * @brief 清除连续提示音和续流状态。
 * @return 无。
 */
void us673_prompt_clear_continuation(void);                                     /*!< 清除连续提示音和续流状态 */
/**
 * @brief 在播放 actor 中接收提示音请求。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return 无。
 */
void us673_prompt_engine_request(const uint8_t *data, uint16_t len);            /*!< 在播放 actor 中接收提示音请求 */
/**
 * @brief 处理提示音阶段的取数请求。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_prompt_on_get(void);                                                 /*!< 处理提示音阶段的取数请求 */
/**
 * @brief 处理提示音阶段的播放结束确认。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_prompt_on_tts_end(void);                                             /*!< 处理提示音阶段的播放结束确认 */
/**
 * @brief 取消当前及排队中的全部提示音。
 * @return 无。
 */
void us673_prompt_cancel_all(void);                                             /*!< 取消当前及排队中的全部提示音 */
/**
 * @brief 执行提示音状态机超时检查。
 * @return 无。
 */
void us673_prompt_tick(void);                                                   /*!< 执行提示音状态机超时检查 */

/* 播放引擎提供给提示音模块的窄语义接口。 */
/**
 * @brief 投递提示音请求。
 * @param[in] request 提示音请求缓冲区。
 * @param[in] len 数据字节数。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_play_prompt_enqueue(const uint8_t *request, uint16_t len);           /*!< 投递提示音请求 */
/**
 * @brief 建立提示音轮次并保存书流恢复条件。
 * @param[in] owner_gen 播放所有者代际编号。
 * @param[in] took_book 是否抢占了有声书播放。
 * @param[out] resume_book 是否需要恢复有声书的输入或输出标志。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_play_prompt_prepare(uint32_t owner_gen,
                               bool took_book,
                               bool *resume_book);                              /*!< 建立提示音轮次并保存书流恢复条件 */
/**
 * @brief 发送一块提示音数据。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_play_prompt_send_chunk(const uint8_t *data, int len);                /*!< 发送一块提示音数据 */
/**
 * @brief 发送提示音数据结束帧。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_play_prompt_send_end(void);                                          /*!< 发送提示音数据结束帧 */
/**
 * @brief 处理提示音排空确认。
 * @return 无。
 */
void us673_play_prompt_drained(void);                                           /*!< 处理提示音排空确认 */
/**
 * @brief 完成提示音并按需恢复被抢占数据源。
 * @param[in] resume_book 是否需要恢复有声书的输入或输出标志。
 * @param[in] follow_feed 提示音结束后是否继续普通数据流。
 * @return 无。
 */
void us673_play_prompt_complete(bool resume_book, bool follow_feed);            /*!< 完成提示音并按需恢复被抢占数据源 */
/**
 * @brief 收口提示音失败并按参数恢复现场。
 * @param[in] resume_book 是否需要恢复有声书的输入或输出标志。
 * @param[in] reset_ring 失败收口时是否复位播放环。
 * @return 无。
 */
void us673_play_prompt_failed(bool resume_book, bool reset_ring);               /*!< 收口提示音失败并按参数恢复现场 */
/**
 * @brief 处理提示音阶段超时。
 * @param[in] reason 提示音超时原因文本。
 * @return 无。
 */
void us673_play_prompt_timeout(const char *reason);                             /*!< 处理提示音阶段超时 */
/**
 * @brief 投递工厂回环 PCM。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_play_factory_feed(const uint8_t *data, uint16_t len);                /*!< 投递工厂回环 PCM */
/**
 * @brief 查询半双工回复是否阻塞上行。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool play_uplink_blocked(void);                                                 /*!< 查询半双工回复是否阻塞上行 */

/**
 * @brief 查询当前对话活动状态。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool cb_chat_active(void);                                                      /*!< 查询当前对话活动状态 */
/**
 * @brief 查询当前播放器所有者代际。
 * @return 返回操作产生的字节数或状态值。
 */
uint32_t play_owner_generation(void);                                           /*!< 查询当前播放器所有者代际 */
/**
 * @brief 复位工厂模式占用的播放器状态。
 * @return 无。
 */
void play_factory_reset(void);                                                  /*!< 复位工厂模式占用的播放器状态 */
/**
 * @brief 查询驱动任务和资源是否已经启动。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool us673_running(void);                                                       /*!< 查询驱动任务和资源是否已经启动 */
/**
 * @brief 查询是否正在执行跨模式切换。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool us673_transitioning(void);                                                 /*!< 查询是否正在执行跨模式切换 */
/**
 * @brief 锁存US673重启上报。
 * @return 无。
 */
void us673_mark_restarted(void);                                                /*!< 锁存US673重启上报 */
/**
 * @brief 锁存待处理唤醒事件。
 * @return 无。
 */
void us673_mark_wake_pending(void);                                             /*!< 锁存待处理唤醒事件 */
/**
 * @brief 清除US673重启锁存。
 * @return 无。
 */
void us673_clear_restarted(void);                                               /*!< 清除US673重启锁存 */
/**
 * @brief 清除待处理唤醒锁存。
 * @return 无。
 */
void us673_clear_wake_pending(void);                                            /*!< 清除待处理唤醒锁存 */
/**
 * @brief 复位OTA模块私有状态。
 * @return 无。
 */
void us673_ota_reset(void);                                                     /*!< 复位OTA模块私有状态 */
/**
 * @brief 在TX锁内接管CIAS通道。
 * @return ESP_OK 表示成功；其他错误码表示失败原因。
 */
esp_err_t us673_ota_takeover_locked(void);                                      /*!< 在TX锁内接管CIAS通道 */
/**
 * @brief 释放OTA通道并返回原运行状态。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_ota_release(void);                                                   /*!< 释放OTA通道并返回原运行状态 */
/**
 * @brief 转发OTA协议帧。
 * @param[in] cmd CIAS 命令字。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return 无。
 */
void us673_ota_dispatch_frame(uint16_t cmd, const uint8_t *data, uint16_t len); /*!< 转发OTA协议帧 */
/* 工厂音频模块内部接口（定义在 drv_us673_factory.c）。 */
/**
 * @brief 创建工厂模式锁和控制同步对象。
 * @return ESP_OK 表示成功；其他错误码表示失败原因。
 */
esp_err_t us673_factory_init(void);                                             /*!< 创建工厂模式锁和控制同步对象 */
/**
 * @brief 释放工厂模式全部资源。
 * @return 无。
 */
void us673_factory_deinit(void);                                                /*!< 释放工厂模式全部资源 */
/**
 * @brief 查询工厂模块是否完成初始化。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool factory_audio_ready(void);                                                 /*!< 查询工厂模块是否完成初始化 */
/**
 * @brief 查询任一工厂音频模式是否生效。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool factory_audio_active(void);                                                /*!< 查询任一工厂音频模式是否生效 */
/**
 * @brief 查询当前是否为 MIC 到扬声器回环。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool factory_audio_loopback(void);                                              /*!< 查询当前是否为 MIC 到扬声器回环 */
/**
 * @brief 在产测模式消费唤醒事件。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool factory_audio_handle_wake(void);                                           /*!< 在产测模式消费唤醒事件 */
/**
 * @brief 在回环模式消费上行 PCM。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool factory_audio_handle_pcm(const uint8_t *data, int len);                    /*!< 在回环模式消费上行 PCM */
/**
 * @brief 生成音调或静音 PCM。
 * @param[out] buf 数据缓冲区。
 * @param[in] cap 输出缓冲区容量，单位为字节。
 * @return 返回实际生成的 PCM 字节数。
 */
int factory_audio_fill_pcm(uint8_t *buf, int cap);                              /*!< 生成音调或静音 PCM */
/**
 * @brief 强制清除工厂模式标志。
 * @return 无。
 */
void factory_audio_force_off(void);                                             /*!< 强制清除工厂模式标志 */
/**
 * @brief 同步请求播放 actor 切换工厂模式。
 * @param[in] mode 目标工作模式。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_factory_request(int mode);                                           /*!< 同步请求播放 actor 切换工厂模式 */
/**
 * @brief 在播放 actor 中应用工厂模式。
 * @param[in] mode 目标工作模式。
 * @return 无。
 */
void us673_factory_apply(int mode);                                             /*!< 在播放 actor 中应用工厂模式 */
/**
 * @brief 回填工厂控制结果。
 * @param[in] seq 控制请求序号。
 * @param[in] status 操作或芯片确认状态。
 * @return 无。
 */
void us673_factory_ctrl_complete(uint32_t seq, bool status);                    /*!< 回填工厂控制结果 */
/**
 * @brief 投递工厂控制消息到播放 actor。
 * @param[in] mode 目标工作模式。
 * @param[in] sync_id 同步控制请求标识。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_play_factory_post_ctrl(int mode, uint32_t sync_id);                  /*!< 投递工厂控制消息到播放 actor */

/* 普通麦克风上行模块内部接口（定义在 drv_us673_mic.c）。 */
/**
 * @brief 清空麦克风模块私有状态。
 * @return 无。
 */
void us673_mic_reset(void);                                                     /*!< 清空麦克风模块私有状态 */
/**
 * @brief 处理唤醒上报。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return 无。
 */
void us673_mic_handle_wake(const uint8_t *data, uint16_t len);                  /*!< 处理唤醒上报 */
/**
 * @brief 处理 VAD 开始通知。
 * @return 无。
 */
void us673_mic_handle_vad_start(void);                                          /*!< 处理 VAD 开始通知 */
/**
 * @brief 处理普通上行编码帧。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return 无。
 */
void us673_mic_handle_pcm(const uint8_t *data, uint16_t len);                   /*!< 处理普通上行编码帧 */
/**
 * @brief 处理离线识别超时。
 * @return 无。
 */
void us673_mic_handle_asr_timeout(void);                                        /*!< 处理离线识别超时 */
/**
 * @brief 处理离线命令词。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return 无。
 */
void us673_mic_handle_keyword(const uint8_t *data, uint16_t len);               /*!< 处理离线命令词 */

/* 声学测试录音模块内部接口；on_* 仅由 CIAS RX 任务调用且不得阻塞。 */
/**
 * @brief 在 RX 任务启动前创建运行期稳定的 PCM 队列和确认信号量。
 * @return ESP_OK 表示成功；其他错误码表示失败原因。
 */
esp_err_t us673_record_init(void);

/**
 * @brief 在 RX 任务删除后释放录音队列和确认信号量。
 * @return 无。
 */
void us673_record_deinit(void);

/**
 * @brief 查询 RX 热路径当前是否接受 0x0123 数据。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool us673_record_active(void);

/**
 * @brief 在复位前同步清空播放 actor 的本地测试状态。
 * @param[in] timeout_ms 最长等待时间，单位为毫秒。
 * @return ESP_OK 表示成功；其他错误码表示失败原因。
 */
esp_err_t us673_play_test_force_idle(uint32_t timeout_ms);

/**
 * @brief 在复位边界关闭会话、作废确认并丢弃队列残留。
 * @return 无。
 */
void us673_record_force_idle(void);

/**
 * @brief 在硬复位恢复成功后解除旧确认隔离。
 * @return 无。
 */
void us673_record_recovery_complete(void);

/**
 * @brief 消费录音启动确认。
 * @param[in] status 操作或芯片确认状态。
 * @param[in] mode 目标工作模式。
 * @return 无。
 */
void us673_record_on_start_ack(uint8_t status, uint8_t mode);

/**
 * @brief 消费录音停止确认。
 * @param[in] status 操作或芯片确认状态。
 * @return 无。
 */
void us673_record_on_stop_ack(uint8_t status);

/**
 * @brief 非阻塞接收一帧测试 PCM。
 * @param[in] sequence CIAS fill_data 携带的连续帧序号。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return 无。
 */
void us673_record_on_pcm(uint32_t sequence, const uint8_t *data, uint16_t len);

/* CIAS 协议层(定义在 drv_us673_cias.c) */
/**
 * @brief 复位协议层私有运行状态。
 * @return 无。
 */
void cias_runtime_reset(void);                                                  /*!< 复位协议层私有运行状态 */
/**
 * @brief 组装 CIAS 帧并排入 UART 发送队列。
 * @param[in] cmd CIAS 命令字。
 * @param[in] fill 写入 CIAS 帧头的 fill_data 标记。
 * @param[in] len 数据字节数。
 * @param[in] buf 数据缓冲区。
 * @param[in] options 发送策略；传 NULL 使用默认策略。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool cias_send(uint16_t cmd, uint32_t fill, int len, const uint8_t *buf, const cias_send_options_t *options);
/**
 * @brief 请求 RX 任务清空分帧状态并同步等待完成。
 * @param[in] timeout_ms 最长等待时间，单位为毫秒。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool cias_parser_reset_sync(uint32_t timeout_ms);

/**
 * @brief 设置强制复位窗口的链路静默门禁。
 * @param[in] quiesced 是否启用链路静默门禁。
 * @return 无。
 */
void cias_set_link_quiesced(bool quiesced);

/**
 * @brief 冷启动或工厂恢复时按历史容错策略尝试排入默认配置。
 * @return 无。
 */
void cias_config_after_ready(void);

/**
 * @brief 录音强制复位时严格执行握手和恢复配置。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool cias_recovery_config_after_ready(void);
/**
 * @brief 运行 CIAS TX 任务。
 * @param[in] arg 任务入口参数。
 * @return 无。
 */
void cias_tx_task(void *arg);                                                   /*!< 运行 CIAS TX 任务 */
/**
 * @brief 运行 CIAS RX 任务。
 * @param[in] arg 任务入口参数。
 * @return 无。
 */
void cias_rx_task(void *arg);                                                   /*!< 运行 CIAS RX 任务 */
/**
 * @brief 使 US673 上电。
 * @return 无。
 */
void drv_us673_power_on(void);                                                  /*!< 使 US673 上电 */
/**
 * @brief 使 US673 下电。
 * @return 无。
 */
void drv_us673_power_off(void);                                                 /*!< 使 US673 下电 */

/* 有声书模块内部接口（定义在 drv_us673_book.c）。 */
/**
 * @brief 创建书流缓存和控制同步对象。
 * @return ESP_OK 表示成功；其他错误码表示失败原因。
 */
esp_err_t us673_book_init(void);                                                /*!< 创建书流缓存和控制同步对象 */
/**
 * @brief 释放书流模块全部资源。
 * @return 无。
 */
void us673_book_deinit(void);                                                   /*!< 释放书流模块全部资源 */
/**
 * @brief 处理流首对齐并写入播放环。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return 返回流首对齐后写入播放环的字节数。
 */
int us673_book_write_lead(const uint8_t *data, int len);                        /*!< 处理流首对齐并写入播放环 */
/**
 * @brief 查询流首是否仍待对齐。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool us673_book_lead_pending(void);                                             /*!< 查询流首是否仍待对齐 */
/**
 * @brief 查询章节数据是否已全部入队。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool us673_book_eof(void);                                                      /*!< 查询章节数据是否已全部入队 */
/**
 * @brief 判断当前 GET 是否应继续等待预缓冲。
 * @param[in] ring_used 播放环当前已用字节数。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool us673_book_prebuffer_hold(int ring_used);                                  /*!< 判断当前 GET 是否应继续等待预缓冲 */
/**
 * @brief 记录章节未结束时的欠载。
 * @return 无。
 */
void us673_book_on_empty(void);                                                 /*!< 记录章节未结束时的欠载 */
/**
 * @brief 清除已恢复供数的欠载状态。
 * @return 无。
 */
void us673_book_on_data_sent(void);                                             /*!< 清除已恢复供数的欠载状态 */
/**
 * @brief 处理书流重新打开。
 * @return 无。
 */
void us673_book_on_stream_reopened(void);                                       /*!< 处理书流重新打开 */
/**
 * @brief 处理书流开始供数。
 * @return 无。
 */
void us673_book_on_stream_started(void);                                        /*!< 处理书流开始供数 */
/**
 * @brief 在 actor 中切换书流模式。
 * @param[in] is_book 是否启用有声书模式。
 * @return 无。
 */
void us673_book_ctrl_set(bool is_book);                                         /*!< 在 actor 中切换书流模式 */
/**
 * @brief 在 actor 中标记章节 EOF。
 * @return 无。
 */
void us673_book_ctrl_all_sent(void);                                            /*!< 在 actor 中标记章节 EOF */
/**
 * @brief 在 actor 中更新预缓冲门限。
 * @param[in] bytes 起播前的预缓冲字节门限。
 * @return 无。
 */
void us673_book_ctrl_set_prebuffer(uint32_t bytes);                             /*!< 在 actor 中更新预缓冲门限 */
/**
 * @brief 在 actor 中强制结束书流。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_book_ctrl_force_end(void);                                           /*!< 在 actor 中强制结束书流 */
/**
 * @brief 在 actor 中按所有者代次恢复书流。
 * @param[in] owner_gen 播放所有者代际编号。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_book_ctrl_recover(uint32_t owner_gen);                               /*!< 在 actor 中按所有者代次恢复书流 */
/**
 * @brief 回填同步书流控制结果。
 * @param[in] seq 控制请求序号。
 * @param[in] status 操作或芯片确认状态。
 * @return 无。
 */
void us673_book_ctrl_complete(uint32_t seq, bool status);                       /*!< 回填同步书流控制结果 */
/**
 * @brief 武装书后免唤醒开麦。
 * @return 无。
 */
void us673_book_ctrl_arm_followup(void);                                        /*!< 武装书后免唤醒开麦 */
/**
 * @brief 取消书后免唤醒开麦。
 * @return 无。
 */
void us673_book_ctrl_clear_followup(void);                                      /*!< 取消书后免唤醒开麦 */
/**
 * @brief 所有者重置时清理书流状态。
 * @return 无。
 */
void us673_book_on_owner_reset(void);                                           /*!< 所有者重置时清理书流状态 */
/**
 * @brief 普通播放结束时清理书流 EOF。
 * @return 无。
 */
void us673_book_on_play_end(void);                                              /*!< 普通播放结束时清理书流 EOF */
/**
 * @brief 上行阻塞开始时清理书流 EOF。
 * @return 无。
 */
void us673_book_on_uplink_begin(void);                                          /*!< 上行阻塞开始时清理书流 EOF */
/**
 * @brief 上行阻塞结束时清理书流跟随状态。
 * @return 无。
 */
void us673_book_on_uplink_clear(void);                                          /*!< 上行阻塞结束时清理书流跟随状态 */
/**
 * @brief 处理播放结束并判断是否需要开麦。
 * @param[in] cloud_done 普通云端 TTS 是否已完成。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_book_on_tts_end(bool cloud_done);                                    /*!< 处理播放结束并判断是否需要开麦 */
/**
 * @brief 锁存书流排空超时。
 * @return 无。
 */
void us673_book_on_drain_timeout(void);                                         /*!< 锁存书流排空超时 */
/**
 * @brief OTA 接管时清空书流状态。
 * @return 无。
 */
void us673_book_on_ota_begin(void);                                             /*!< OTA 接管时清空书流状态 */
/**
 * @brief 提示音抢占前保存书流恢复条件。
 * @param[in] took_book 是否抢占了有声书播放。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_book_prompt_prepare(bool took_book);                                 /*!< 提示音抢占前保存书流恢复条件 */
/**
 * @brief 提示音结束后恢复书流。
 * @param[in] resume_book 是否需要恢复有声书的输入或输出标志。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_book_prompt_restore(bool resume_book);                               /*!< 提示音结束后恢复书流 */
/**
 * @brief 提示音排空后重置书流预缓冲计时。
 * @return 无。
 */
void us673_book_prompt_drained(void);                                           /*!< 提示音排空后重置书流预缓冲计时 */

/* 播放引擎提供给有声书模块的窄 host 接口，不暴露 s_play。 */
/**
 * @brief 投递异步书流控制消息。
 * @param[in] ctrl 播放控制码。
 * @param[in] arg 任务入口参数。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_play_book_post_ctrl(uint16_t ctrl, uint32_t arg);                    /*!< 投递异步书流控制消息 */
/**
 * @brief 投递带完成序号的书流控制消息。
 * @param[in] ctrl 播放控制码。
 * @param[in] arg 任务入口参数。
 * @param[in] sync_id 同步控制请求标识。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_play_book_post_ctrl_sync(uint16_t ctrl, uint32_t arg, uint32_t sync_id); /*!< 投递带完成序号的书流控制消息 */
/**
 * @brief 投递一块书流数据。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_play_book_post_feed(const uint8_t *data, uint16_t len);              /*!< 投递一块书流数据 */
/**
 * @brief 查询播放器当前是否归书流所有。
 * @return true 表示条件成立；false 表示条件不成立。
 */
bool us673_play_book_channel_owned(void);                                       /*!< 查询播放器当前是否归书流所有 */
/**
 * @brief 查询书流播放环已用字节数。
 * @return 返回播放环已用字节数。
 */
int us673_play_book_ring_used(void);                                            /*!< 查询书流播放环已用字节数 */
/**
 * @brief 向书流播放环写入数据。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return 无。
 */
void us673_play_book_ring_write(const uint8_t *data, int len);                  /*!< 向书流播放环写入数据 */
/**
 * @brief 查看但不消费书流头部数据。
 * @param[out] buf 数据缓冲区。
 * @param[in] max_len 最多读取的字节数。
 * @return 返回实际查看但未消费的字节数。
 */
int us673_play_book_ring_peek(uint8_t *buf, int max_len);                       /*!< 查看但不消费书流头部数据 */
/**
 * @brief 丢弃书流头部指定字节数。
 * @param[in] len 数据字节数。
 * @return 无。
 */
void us673_play_book_ring_drop(int len);                                        /*!< 丢弃书流头部指定字节数 */
/**
 * @brief 向书流头部插入恢复前导。
 * @param[in] data 输入数据缓冲区。
 * @param[in] len 数据字节数。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_play_book_ring_prepend(const uint8_t *data, int len);                /*!< 向书流头部插入恢复前导 */
/**
 * @brief 累加书流输入统计。
 * @param[in] len 数据字节数。
 * @return 无。
 */
void us673_play_book_stat_add_in(int len);                                      /*!< 累加书流输入统计 */
/**
 * @brief 启动书流预缓冲超时。
 * @return 无。
 */
void us673_play_book_prebuffer_timer_arm(void);                                 /*!< 启动书流预缓冲超时 */
/**
 * @brief 停止书流预缓冲超时。
 * @return 无。
 */
void us673_play_book_prebuffer_timer_disarm(void);                              /*!< 停止书流预缓冲超时 */
/**
 * @brief 尝试响应已挂起的书流 GET。
 * @return 无。
 */
void us673_play_book_serve_get(void);                                           /*!< 尝试响应已挂起的书流 GET */
/**
 * @brief 在书流 EOF 后释放上行门控。
 * @return 无。
 */
void us673_play_book_release_uplink(void);                                      /*!< 在书流 EOF 后释放上行门控 */
/**
 * @brief 在 actor 内结束当前书流。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_play_book_force_end_core(void);                                      /*!< 在 actor 内结束当前书流 */
/**
 * @brief 在 actor 内重建书流播放轮次。
 * @param[in] owner_gen 播放所有者代际编号。
 * @return true 表示操作成功；false 表示操作失败或请求被拒绝。
 */
bool us673_play_book_recover_core(uint32_t owner_gen);                          /*!< 在 actor 内重建书流播放轮次 */
/**
 * @brief 在 actor 内恢复提示音抢占的书流。
 * @return 无。
 */
void us673_play_book_restore_core(void);                                        /*!< 在 actor 内恢复提示音抢占的书流 */

#ifdef __cplusplus
}
#endif
