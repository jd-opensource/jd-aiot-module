#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"

#include "cias_uart_codec.h"
#include "cias_ota.h"
#include "joyinside_log.h"
#include "joyinside_event.h"

// ESP32 经 UART2 与 US673 语音协处理器通信(收发 CIAS 帧 + 播放仲裁)。
// 发送: 所有 CIAS 帧统一入 tx_queue, 由专用消费任务 cias_uart_tx_task 串行写 UART(唯一出口), 单写者天然无需互斥。
// 锁: play_mutex 保护全部播放仲裁状态。
// 并发契约/仲裁原则(提示音优先、is_book 锁内原子等)见 memory: cias-lock-order-toctou / cias-prompt-arbitration。

// ---- UART配置 ----
#define CIAS_UART_NUM           UART_NUM_2
#define CIAS_UART_TX_PIN        17
#define CIAS_UART_RX_PIN        18
#define CIAS_UART_BAUD          1000000
#define CIAS_UART_BUF_SIZE      2048

#define ENCODE_DATA_QUEUE_LEN   50
#define CIAS_TX_QUEUE_LEN       8    // TX 发送队列深度: 所有 CIAS 帧入队, cias_uart_tx_task 单消费者串行写出
// PLAY_RING_BUF_SIZE 定义在 cias_uart_codec.h。云超实时灌、US673 实时播, 差额缓冲于此;
// 2MB 约 5-6 分钟。击穿时从 tail 丢最旧数据, US673 下个 MP3 帧同步处重对齐跳过。

// 提示音: 从ESP32 /v分区读取mp3, 经PLAY_DATA链路发给US673播放
#define PROMPT_BUF_SIZE         (32 * 1024)   // 单个提示音mp3最大(现有素材最大约15KB)
#define PROMPT_QUEUE_LEN        4
#define PROMPT_PATH_MAX         96
// 提示音 START 后用"首个 GET"确认 US673 真开播; 等 GET 超时则重发 START, 连续 RETRY 次无 GET 放弃回 IDLE。
#define PROMPT_START_GET_WAIT_MS  1200
#define PROMPT_START_RETRY        3
// US673 播放引擎失联判定阈值: 连续这么多次收不到 0x020d 即告警(不自动复位); 收到任意 0x020d 清零。
#define CODEC_HANG_TIMEOUTS     6

// 有声书流头 MP3 帧长上限(覆盖 320kbps/44.1k = 1045B); 静音缓冲按此尺寸, 帧对扫描窗按 BOOK_LEAD_SCAN_MAX。
#define BOOK_MP3_FRAME_MAX      2048
// 流头帧对定位的跨 feed 累积扫描窗。JD 有声书头带 ~5.6KB ID3v2 标签跨多个喂块, 须累积到此窗口才能找到帧对。
#define BOOK_LEAD_SCAN_MAX      (2 * BOOK_MP3_FRAME_MAX + 4)

// US673编解码类型(init时各设一次): 下行mp3解码 / 上行opus编码
#define CIAS_DEC_TYPE_MP3       0x00000001
#define CIAS_ENC_TYPE_OPUS      0x00100000
#define CIAS_DEC_TYPE_PCM       0x00000100   // AUDIO_CODING_PCM (US673 audio_base.h): 产测放音用
#define CIAS_DEFAULT_MIC_GAIN   10
#define CIAS_DEFAULT_AEC_GAIN   10

// 产测放音模式(cias_factory_audio)
#define FACTORY_TONE_OFF        0
#define FACTORY_TONE_1KHZ       1
#define FACTORY_TONE_SILENCE    2
#define FACTORY_LOOPBACK        3   // MIC->SPK 回环(纯PCM直通)

// 统一播放状态机。三个 PROMPT_* 连续排列在末尾, play_is_prompt() 据此判"提示音是否占道"。
typedef enum {
    PLAY_IDLE = 0,      // 无播放, US673 空闲
    PLAY_CLOUD,         // 云流式播放, GET 时从环形缓冲喂
    PLAY_PROMPT_STOP,   // 已发 0x0217, 等 0x020d 停止确认后才 START
    PLAY_PROMPT_FEED,   // 提示音已 START, GET 时从 prompt.buf 喂数据
    PLAY_PROMPT_DRAIN,  // 提示音数据已发完(已发 0x020c), 等 US673 播完(0x020d)
} play_state_t;

static inline bool play_is_prompt(play_state_t s) { return s >= PLAY_PROMPT_STOP; }

enum { PARSE_STATE_MAGIC = 0, PARSE_STATE_HEADER, PARSE_STATE_DATA };

// ---- 全局状态 ----
// 字段按职责分组, 每组标注归属锁。改动任一字段前先确认它在哪个锁下。
static struct {
    bool running;

    // ── UART RX 帧解析 ── 仅 cias_uart_rx_task 单线程访问, 无需加锁
    struct {
        uint8_t  buf[CIAS_FRAME_BUF_LEN];
        uint16_t index;
        uint8_t  state;                 // PARSE_STATE_*
        cias_standard_head_t header;    // 当前帧头
    } parse;

    // ── 发送 ── 所有 CIAS 帧入 tx_queue, 由 cias_uart_tx_task 单消费者串行写 UART(唯一出口, 单写者无需互斥)
    QueueHandle_t tx_queue;

    // ── 上行 opus 编码 ── FreeRTOS 队列自带线程安全
    QueueHandle_t encode_queue;

    // ════ 播放仲裁: 以下全部由 play_mutex 保护 ════════════════════════════
    SemaphoreHandle_t play_mutex;
    play_state_t play;                  // 统一播放状态机
    bool play_started;                  // 是否已发 NET_PLAY_START (控制首轮发送)
    struct {                            // 下行 mp3 播放: PSRAM 环形缓冲, US673 拉取模式
        uint8_t *buf;
        int head;                       // 写位置
        int tail;                       // 读位置
        int used;                       // 已用字节数
    } ring;
    uint8_t *send_scratch;              // GET 应答拼包暂存 (锁内独占使用)
    struct { int in, out, drops; } stat;// 播放统计(调试, 每轮 play_started=true 时重置)
    struct {                            // 云答复收尾 + 半双工(单轮)上行抑制
        bool tts_done;                  // 云答复 TTS 已全部下发(TTS_COMPLETE)
        bool end_sent;                  // 本轮已发 0x020c 收尾帧(去重)
        bool parked_get;                // 有一次 US673 GET 在等数据(欠载, 未应答), 新数据到立刻喂
        bool hd_block;                  // 半双工上行抑制中(单轮)。写在锁内; PCM 热路径无锁读单 bool
        bool underrun;                  // 有声书欠载中(缓冲空且本章未下完), 仅日志
        bool is_book;                   // 本轮 PLAY_CLOUD 是有声书(ESP32 拉流)而非云 TTS; 决定欠载是否告警
        bool book_lead_pending;         // 有声书首块前置静音帧待消费(见 play_data_write)
        bool book_resume_scan;          // 提示音后 ring 为空的中途帧扫描；失败必须章头自愈，禁止 raw feed
        int  book_skip;                 // 流头 ID3v2 标签剩余待跳过字节(跨喂块); 0=不在跳过态
        bool prebuffering;              // 有声书开播预缓冲中: 攒够门槛前扣住 GET 不供数(见 play_serve_get_locked)
        bool followup_mic;              // 有声书结束后待"免唤醒开麦"(0x0114); 一次性, 唤醒/退出/新章开播即清
        bool prompt_resume_book;         // 当前提示音临时抢占书流，结束后需安全恢复
        bool expected_boot_report;        // 主动上电后等待 0x050C；用于区分正常启动与中途异常重启
        bool book_recover_pending;        // 书流需从章头自愈，book 任务在安全状态下一次性消费
    } cloud;
    struct {                            // US673 播放通路失联检测(仅告警)
        int  no_ack;                    // 连续收不到 0x020d 的次数, 收到任意 0x020d 清零
        bool reported;                  // 已报过"挂死"告警(避免刷屏), 收到 0x020d 清零
    } hang;
    esp_timer_handle_t drain_wdt;       // 发END后等0x020d的兜底看门狗(单次): 超时判挂死并本地复位本轮
    int factory_tone;                   // 产测放音: 0=off/1=1kHz/2=静音; 置位期间GET由factory分支生成PCM且屏蔽唤醒
    int factory_phase;                  // 1kHz正弦查表相位(0..15), 跨包连续
    // ══════════════════════════════════════════════════════════════════════

    // ── 提示音 mp3 缓冲 ── play_mutex 保护 len/read; buf 内容由串行播放保序(见 prompt_task)
    struct { uint8_t *buf; int len; int read; } prompt;

    // ── 线程间信号 (binary semaphore, 非数据锁) ──
    SemaphoreHandle_t audio_ready_sem;  // init: US673 SYS_READY 握手
    SemaphoreHandle_t prompt_stop_sem;  // RX -> prompt: 0x0217 停止确认
    SemaphoreHandle_t prompt_done_sem;  // RX -> prompt: 提示音播完(串行)
    SemaphoreHandle_t prompt_get_sem;   // RX -> prompt: 提示音START后US673来GET = 真开播(启动确认)
    QueueHandle_t     prompt_queue;     // 提示音请求队列(文件路径)

    // ── 任务句柄 ──
    TaskHandle_t rx_task;
    TaskHandle_t prompt_task;
    TaskHandle_t tx_task;
} _g;

typedef struct { int len; uint8_t data[ENCODE_DATA_MAX_LEN]; } encode_packet_t;

// TX 队列项: 生产者建好的完整 CIAS 帧 + 长度。cias_uart_tx_task 单消费者取出串行写 UART。
typedef struct { uint16_t total_len; uint8_t frame[CIAS_FRAME_BUF_LEN]; } cias_tx_frame_t;

// ---- 校验和 ----

static uint16_t cias_calculate_checksum(const uint8_t *data, uint16_t data_len)
{
    uint32_t sum = 0;
    for (int i = 0; i < data_len; i++) sum += data[i];
    return (uint16_t)(sum & 0xFFFF);
}

// ---- 帧日志(hex dump, 最多打印前32字节) ----

static void cias_log_frame(const char *dir, uint16_t cmd, const uint8_t *buf, int len)
{
    // US673 OTA进行中: 跳过OTA数据/应答等高频帧, 避免刷屏破坏进度条
    if (us673_ota_is_running() && cias_ota_is_progress_frame(cmd))
        return;
    if (len > 0 && buf) {
        char hex_str[128] = {0};
        int copy = len < 32 ? len : 32;
        for (int i = 0; i < copy; i++)
            snprintf(hex_str + i * 3, sizeof(hex_str) - i * 3, "%02X ", buf[i]);
        joyinside_log_info("<CIAS> %s cmd=0x%04X len=%d data=%s", dir, cmd, len, hex_str);
    } else {
        joyinside_log_info("<CIAS> %s cmd=0x%04X len=%d", dir, cmd, len);
    }
}

// ── US673 串口透传(本地烧录桥接) ───────────────────────────────────────────
// PC 经 ESP32 原生 USB 直连 US673 跑 CIAS OTA: ESP32 静音日志, UART2 与 USB 双向裸转发。
// 桥接期无字节活动超时即重启退出。30s 覆盖 US673 FINISH 校验/换 bank 的最坏静默期。
#define BRIDGE_IDLE_TIMEOUT_US  (30 * 1000000)
// PC 在 OTA 收尾后下发的"退出桥接"魔术字(8B): 转发路径扫到即重启退出, 使两端退出同步。
static const uint8_t BRIDGE_EXIT_MAGIC[8] = {0x5E, 0x71, 0x3D, 0xB0, 0x0B, 0xE1, 0x17, 0x99};
static volatile bool _bridge_active = false;
static volatile int64_t _bridge_last_us = 0;
static uint8_t _bridge_exit_match = 0;   // 已连续匹配的魔术字前缀长度(跨调用保持, split-safe)

static int _bridge_silent_vprintf(const char *fmt, va_list ap) { (void)fmt; (void)ap; return 0; }

void cias_bridge_enter(void)
{
    if (_bridge_active) return;
    // 透传期原生USB是纯CIAS字节流, 任何日志字节混入都会污染PC端帧解析: 堵死 joyinside_log 与 ESP_LOG 两条。
    joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_ERROR + 5);
    esp_log_level_set("*", ESP_LOG_NONE);
    esp_log_set_vprintf(_bridge_silent_vprintf);
    _bridge_last_us = esp_timer_get_time();
    _bridge_active = true;
    // 清掉已排队的 CIAS 帧, 配合消费任务写前复查 _bridge_active, 双保险防残帧污染透传字节流。
    if (_g.tx_queue) xQueueReset(_g.tx_queue);
}

bool cias_bridge_active(void) { return _bridge_active; }

void cias_bridge_forward_to_us673(const uint8_t *data, int len)
{
    if (!_bridge_active || len <= 0) return;
    // 扫"退出桥接"魔术字, 命中即重启退出。match 跨调用保持, 魔术字被拆到两次读也能拼上。
    for (int i = 0; i < len; i++) {
        if (data[i] == BRIDGE_EXIT_MAGIC[_bridge_exit_match]) {
            if (++_bridge_exit_match >= sizeof(BRIDGE_EXIT_MAGIC)) {
                esp_restart();
            }
        } else {
            _bridge_exit_match = (data[i] == BRIDGE_EXIT_MAGIC[0]) ? 1 : 0;
        }
    }
    uart_write_bytes(CIAS_UART_NUM, data, len);
    _bridge_last_us = esp_timer_get_time();
}

// ---- CIAS帧发送 ----

void cias_message_send(uint16_t cmd, cias_fill_type_t type, int len, const uint8_t *buf)
{
    if (!_g.running) return;
    if (_bridge_active) return;   // 透传期 UART2 专供 PC<->US673 裸字节, 禁 ESP32 自身 CIAS 帧混入
    int total_len = sizeof(cias_standard_head_t) + len;
    if (total_len > CIAS_FRAME_BUF_LEN) return;

    // 栈上建整帧后入队(校验和在生产者算, 分摊到各调用线程, 让消费任务保持精简)。UART 写收敛到 cias_uart_tx_task 单出口。
    cias_tx_frame_t pkt;
    cias_standard_head_t *head = (cias_standard_head_t *)pkt.frame;
    head->magic     = CIAS_STANDARD_MAGIC;
    head->type      = cmd;
    head->len       = len;
    head->version   = 0x01;
    head->fill_data = type;
    head->checksum  = 0;
    if (len > 0 && buf) {
        memcpy(pkt.frame + sizeof(cias_standard_head_t), buf, len);
        head->checksum = cias_calculate_checksum(buf, len);
    }
    pkt.total_len = total_len;

    // 严格非阻塞(timeout 0): 音频路径的 cias_message_send 在 play_mutex 内被调用, 阻塞会卡住 play_mutex。
    // 队满则丢帧+告警; US673 100ms 无应答自动重发 GET, ESP32 重新供数, 丢帧/抖动自愈(见工单协议安全论证)。
    if (xQueueSend(_g.tx_queue, &pkt, 0) != pdTRUE)
        joyinside_log_warn("<CIAS> TX 队满丢帧 cmd=0x%04X", cmd);
}

// TX 消费任务: 唯一的 CIAS 帧 UART 出口(bridge 裸转发除外)。从 tx_queue 取整帧串行写出, 帧完整/顺序由单写者 FIFO 保证。
// 收码超时且 !_g.running 时自行 vTaskDelete 退出; _bridge_active 期丢弃残帧(配合生产者早退, 双保险防污染透传)。
static void cias_uart_tx_task(void *arg)
{
    (void)arg;
    cias_tx_frame_t pkt;
    while (1) {
        if (xQueueReceive(_g.tx_queue, &pkt, pdMS_TO_TICKS(50)) != pdTRUE) {
            if (!_g.running) break;
            continue;
        }
        if (!_g.running) break;
        if (_bridge_active) continue;   // TOCTOU 复查: 透传期丢弃已排队的残帧, 不写 UART
        uart_write_bytes(CIAS_UART_NUM, pkt.frame, pkt.total_len);
        cias_standard_head_t *h = (cias_standard_head_t *)pkt.frame;
        if (h->type != BYLE_CODEC_PLAY_DATA_RECV)
            cias_log_frame("TX", h->type, pkt.frame + sizeof(cias_standard_head_t), h->len);
    }
    vTaskDelete(NULL);
}

// ---- 音量设置: 0~100 直接透传给 US673 ----
// US673 数字音量已改为真 100 档(dB 均匀), 故 1:1 透传。旧 16 档固件会 clamp 到 16。
#define US673_VOLUME_INPUT_MAX  100

void cias_set_volume(uint8_t volume_100)
{
    if (volume_100 > US673_VOLUME_INPUT_MAX) {
        joyinside_log_warn("cias_set_volume: invalid volume %d, max %d", volume_100, US673_VOLUME_INPUT_MAX);
        return;
    }
    uint8_t v = volume_100;   // US673 现为100档, 1:1 透传
    cias_message_send(BYLE_CODEC_SET_AUDIO_VOLUME, DEF_FILL, 1, &v);
}

// ---- Ring buffer辅助 (均需在 play_mutex 内调用) ----

static void play_ring_reset(void)
{
    _g.ring.head = 0;
    _g.ring.tail = 0;
    _g.ring.used = 0;
}

// 向ring buf写入len字节, 空间不足时丢弃旧数据
static void play_ring_write(const uint8_t *data, int len)
{
    if (_g.ring.used + len > PLAY_RING_BUF_SIZE) {
        int discard = _g.ring.used + len - PLAY_RING_BUF_SIZE;
        _g.ring.tail = (_g.ring.tail + discard) % PLAY_RING_BUF_SIZE;
        _g.ring.used -= discard;
        _g.stat.drops++;
        joyinside_log_warn("<CIAS> play ring overflow, discard %dB", discard);
    }
    int first = PLAY_RING_BUF_SIZE - _g.ring.head;
    if (first >= len) {
        memcpy(_g.ring.buf + _g.ring.head, data, len);
    } else {
        memcpy(_g.ring.buf + _g.ring.head, data, first);
        memcpy(_g.ring.buf, data + first, len - first);
    }
    _g.ring.head = (_g.ring.head + len) % PLAY_RING_BUF_SIZE;
    _g.ring.used += len;
}

// 从ring buf读取最多max_len字节到buf, 返回实际读取长度
static int play_ring_read(uint8_t *buf, int max_len)
{
    if (_g.ring.used == 0) return 0;
    int read_len = _g.ring.used > max_len ? max_len : _g.ring.used;
    int first = PLAY_RING_BUF_SIZE - _g.ring.tail;
    if (first >= read_len) {
        memcpy(buf, _g.ring.buf + _g.ring.tail, read_len);
    } else {
        memcpy(buf, _g.ring.buf + _g.ring.tail, first);
        memcpy(buf + first, _g.ring.buf, read_len - first);
    }
    _g.ring.tail = (_g.ring.tail + read_len) % PLAY_RING_BUF_SIZE;
    _g.ring.used -= read_len;
    return read_len;
}

static int play_ring_peek(uint8_t *buf, int max_len)
{
    int len = _g.ring.used > max_len ? max_len : _g.ring.used;
    int first = PLAY_RING_BUF_SIZE - _g.ring.tail;
    if (first >= len) {
        memcpy(buf, _g.ring.buf + _g.ring.tail, len);
    } else {
        memcpy(buf, _g.ring.buf + _g.ring.tail, first);
        memcpy(buf + first, _g.ring.buf, len - first);
    }
    return len;
}

static void play_ring_drop(int len)
{
    if (len > _g.ring.used) len = _g.ring.used;
    _g.ring.tail = (_g.ring.tail + len) % PLAY_RING_BUF_SIZE;
    _g.ring.used -= len;
}

static bool play_ring_prepend(const uint8_t *data, int len)
{
    if (len <= 0 || _g.ring.used + len > PLAY_RING_BUF_SIZE) return false;
    int tail = (_g.ring.tail - len + PLAY_RING_BUF_SIZE) % PLAY_RING_BUF_SIZE;
    int first = PLAY_RING_BUF_SIZE - tail;
    if (first >= len) {
        memcpy(_g.ring.buf + tail, data, len);
    } else {
        memcpy(_g.ring.buf + tail, data, first);
        memcpy(_g.ring.buf, data + first, len - first);
    }
    _g.ring.tail = tail;
    _g.ring.used += len;
    return true;
}

// 0x020d 超时累计, 达阈值判播放引擎挂死(仅告警, 不复位)。收到任意 0x020d 由 play_on_tts_end 清零。
static void play_ack_timeout_bump(const char *what)
{
    int n;
    bool report = false;
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    n = ++_g.hang.no_ack;
    if (n >= CODEC_HANG_TIMEOUTS && !_g.hang.reported) {
        _g.hang.reported = true;
        report = true;
    }
    xSemaphoreGive(_g.play_mutex);
    joyinside_log_warn("<CIAS> %s (no-ack=%d)", what, n);
    if (report)
        joyinside_log_err("<CIAS> US673 play engine unresponsive: %d consecutive play-acks (0x020d) lost, presumed hung; uplink/wake may still work, needs reset to recover",
                          CODEC_HANG_TIMEOUTS);
}

// 播放回到 IDLE 且云答复已全部下发(tts_done)时解除单轮上行抑制(hd_block), 让下一轮 PCM 能上行。
// 覆盖纯文本/被打断/提示音收尾等不经 CLOUD 态 0x020d 的路径。须在 play_mutex 内调用; 只在无音频在播时解除。
static void cloud_try_release_uplink(void)
{
    if (_g.play == PLAY_IDLE && _g.cloud.tts_done && _g.cloud.hd_block) {
        _g.cloud.hd_block = false;
        joyinside_log_info("<CIAS> 单轮MIC恢复 OFF(上行抑制): 答复完成且播放空闲");
    }
}

// ---- 下行mp3播放API ----
// 云播放收尾看门狗: 发 0x020c 后 arm, 收到 0x020d(或被打断/唤醒复位)时 stop。超时=US673 播放引擎挂死,
// 回调本地强制收尾本轮, 避免 play 永卡 CLOUD。25s 只在"已发END等播空内部缓冲"窗口计时, 故只在真挂死时触发。
#define CLOUD_DRAIN_WDT_US (25 * 1000 * 1000)

static void drain_wdt_arm_locked(void)   // 须持 play_mutex; 在云态发出END处调用
{
    if (!_g.drain_wdt) return;
    esp_timer_stop(_g.drain_wdt);         // 幂等重置: 未运行时返回错误, 忽略
    esp_timer_start_once(_g.drain_wdt, CLOUD_DRAIN_WDT_US);
}

static void drain_wdt_disarm(void)        // 收到0x020d / 打断 / 唤醒复位时调用; 幂等
{
    if (_g.drain_wdt) esp_timer_stop(_g.drain_wdt);
}

// 仲裁原则: 提示音优先。play 处于 PROMPT_* 期间, 云数据只写环形缓冲(当缓存), 不发命令、不被拉取, 待提示音播完续播。

// ── 唯一的"满足未决GET"出口 ──────────────────────────────────────────────
// GET 用标志 cloud.parked_get 记录(收到即置位, 见 play_on_data_get; 这里发数据/收尾即清位), 与 play 状态解耦不丢 GET。
// 有未决GET且当前音源有数据就发RECV并清位; 云已下发完且播空则发END; 无音源可喂则保留标志待数据就绪再喂。须持 play_mutex。
// 产测放音: 1kHz正弦(16kHz/16bit/单声道, 16样点/周期)查表, 相位跨包连续, 静音填0。
static const int16_t FACTORY_SINE_1K_16K[16] = {
    0, 12540, 23170, 30274, 32767, 30274, 23170, 12540,
    0, -12540, -23170, -30274, -32767, -30274, -23170, -12540,
};
static int factory_fill_pcm(uint8_t *buf, int cap)   // 生成一包PCM, 返回字节数
{
    int nsamp = cap / 2;
    int16_t *s = (int16_t *)buf;
    if (_g.factory_tone == FACTORY_TONE_SILENCE) {
        memset(buf, 0, nsamp * 2);
    } else {
        for (int i = 0; i < nsamp; i++) {
            s[i] = FACTORY_SINE_1K_16K[_g.factory_phase];
            _g.factory_phase = (_g.factory_phase + 1) & 15;
        }
    }
    return nsamp * 2;
}

// 有声书开播预缓冲门槛: ring 攒够这么多字节才放行供数(见 cloud.prebuffering), 盖住开头下载抖动。
// 160KB≈10s@128kbps。须 < 反压高水位(BOOK_RING_HIGH_WATER=256KB, joyinside_book.c), 否则反压先暂停下载→死等。
// 不设超时提前放行(慢网下提前放行反而更卡); 扣GET期间靠 US673 拉流看门狗兜底。详见 memory: us673-chapter-get-pullloop-death。
#define CIAS_BOOK_PREBUF_BYTES (160 * 1024)

static void play_serve_get_locked(void)
{
    if (!_g.cloud.parked_get) return;
    // 产测放音/回环: 每个GET现场应答一包PCM, US673持续拉取即持续发声; 与云播放通路互斥。
    if (_g.factory_tone == FACTORY_LOOPBACK) {
        // MIC->SPK 回环: 从ring读出MIC回灌的PCM喂喇叭; ring空则保留parked_get待数据到再服务。
        int n = play_ring_read(_g.send_scratch, CIAS_MAX_DATA_LEN);
        if (n > 0) {
            _g.cloud.parked_get = false;
            cias_message_send(BYLE_CODEC_PLAY_DATA_RECV, MP3_FILL, n, _g.send_scratch);
        }
        return;
    }
    if (_g.factory_tone) {   // 1kHz / 静音: 现场生成
        int n = factory_fill_pcm(_g.send_scratch, CIAS_MAX_DATA_LEN);
        _g.cloud.parked_get = false;
        cias_message_send(BYLE_CODEC_PLAY_DATA_RECV, MP3_FILL, n, _g.send_scratch);
        return;
    }
    // US673 固件恒请求 1024 字节, 故不解析其请求长度, 一律按单帧上限 CIAS_MAX_DATA_LEN 截断发送。
    // ★契约: 若 US673 改为下发可变请求长度(<1024), 需恢复在 play_on_data_get 里解析并按其上限发送。
    int req = CIAS_MAX_DATA_LEN;
    int  send_len = 0;
    bool send_end = false;

    if (_g.play == PLAY_PROMPT_FEED) {
        int remain = _g.prompt.len - _g.prompt.read;
        if (remain > 0) {
            send_len = remain > req ? req : remain;
            memcpy(_g.send_scratch, _g.prompt.buf + _g.prompt.read, send_len);
            _g.prompt.read += send_len;
            if (_g.prompt.read >= _g.prompt.len) {
                _g.play = PLAY_PROMPT_DRAIN;
                send_end = true;   // 末包已发, 随后通知US673数据结束
            }
        }
    } else if (_g.play == PLAY_CLOUD) {
        // 有声书开播预缓冲: 攒够门槛(或已到EOF/短章 tts_done)前扣住GET不供数(保留parked_get待下块数据再评估)。
        // 云TTS不预缓冲(prebuffering 恒 false)。
        if (_g.cloud.prebuffering) {
            if (_g.ring.used < CIAS_BOOK_PREBUF_BYTES && !_g.cloud.tts_done) return;
            _g.cloud.prebuffering = false;
            joyinside_log_info("<CIAS> 有声书预缓冲完成(%d字节), 开始供数", _g.ring.used);
        }
        send_len = play_ring_read(_g.send_scratch, req);
        if (send_len > 0) {
            _g.stat.out += send_len;
            if (_g.cloud.underrun) {   // 从欠载恢复: 又有数据可喂了(仅有声书会置 underrun)
                _g.cloud.underrun = false;
                joyinside_log_info("<CIAS> 有声书播放池恢复供数(underrun结束)");
            }
        } else if (_g.cloud.tts_done && !_g.cloud.end_sent) {
            // 答复已全部下发且已播空 → 发END, US673播完内部缓冲回0x020d。
            _g.cloud.end_sent = true;
            send_end = true;
            drain_wdt_arm_locked();   // 已定为发END: 启动等0x020d兜底看门狗
        } else if (!_g.cloud.tts_done && _g.cloud.is_book && !_g.cloud.underrun) {
            // 有声书真·欠载(缓冲空且本章未下完): 重新进入预缓冲, 攒够 CIAS_BOOK_PREBUF_BYTES 再续播,
            // 而非"一有一包就喂"反复播空(类似视频重缓冲, 用一次几秒静默换后面一段平顺)。
            _g.cloud.underrun = true;
            _g.cloud.prebuffering = true;
            joyinside_log_warn("<CIAS> 有声书播放池欠载(underrun): 缓冲空且本章未下完, 重新预缓冲 %dKB 再续播",
                               CIAS_BOOK_PREBUF_BYTES / 1024);
        }
        // 否则: 欠载(答复未发完), 保留parked_get, 待cias_send_play_data来新数据再喂。
    }
    // PROMPT_STOP / PROMPT_DRAIN / IDLE: 当前无音源 → 保留parked_get, 不丢, 待数据就绪再喂。

    if (send_len > 0) {
        _g.cloud.parked_get = false;     // 清位①: 已发音频数据
        cias_message_send(BYLE_CODEC_PLAY_DATA_RECV, MP3_FILL, send_len, _g.send_scratch);
    }
    if (send_end) {
        _g.cloud.parked_get = false;     // 清位②: END也算应答了本次GET(US673据此停止重试)
        cias_message_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL);
    }
}

// 下行播放数据写入(见定义): require_book 标记调用方是否为有声书, 供锁内复检 is_book。
static void play_data_write(const uint8_t *data, int len, bool require_book);
static int mp3_frame_len(const uint8_t *h);   // 前向声明(定义在后)

// 有声书流头状态(play_mutex 内): 帧对扫描的跨喂块累积缓冲, 由 book_lead_feed 喂入,
// 由 set_book(true) / book_recover 复位。整轮一条流只复位一次, 标签字节经 book_skip 单独跳过。
static uint8_t book_lead_buf[BOOK_LEAD_SCAN_MAX];
static int     book_lead_len;

// 有声书首块前置静音帧: 首个MP3帧前插 N 帧静音, 让 US673 解码器起播/续播先锁干净静音帧, 消除启播一声杂音。
// 帧头复制自本流首帧(自适应采样率/码率), 负载全0=静音。须在 play_mutex 内调用。
// 单帧候选须靠"下一帧(跨过 frlen)也是同 ver/layer/采样率的合法帧"交叉确认才信, 否则 ID3 标签里
// 偶发 0xFFEx 会被误当帧头错锁码率(慢放/变调)。确认边界前的引导字节(ID3/半帧)丢而不喂,
// 让 US673 首个字节就是带真帧头的静音帧。跨喂块有状态: 流头 ID3v2 标签(JD 有声书 ~5.6KB)
// 解析一次后经 book_skip 跳过; 帧对扫描累积进 book_lead_buf 直至命中(窗口 BOOK_LEAD_SCAN_MAX)。
#define BOOK_SILENCE_FRAMES 3
// 在给定窗口内定位"自相洽帧对", 命中返回首帧长并把帧头偏移写进 *out_fs; 找不到返回 0。
static int book_find_frame_pair(const uint8_t *buf, int len, int *out_fs)
{
    int fs = 0;
    while (fs < len - 1) {
        if (!(buf[fs] == 0xFF && (buf[fs + 1] & 0xE0) == 0xE0)) { fs++; continue; }
        if (fs > len - 4) { break; }                                   // 此处凑不齐一个帧头
        int f1 = mp3_frame_len(buf + fs);
        if (f1 <= 0 || f1 > BOOK_MP3_FRAME_MAX) { fs++; continue; }
        // 第二帧头须也在本窗口内才能交叉验证; 候选贴窗尾证实不了 → 跳过, 不赌单帧(正是误锁的那个bug)。
        if (fs + f1 + 3 > len) { fs++; continue; }
        const uint8_t *h2 = buf + fs + f1;
        if (h2[0] != 0xFF || (h2[1] & 0xE0) != 0xE0) { fs++; continue; }
        if (mp3_frame_len(h2) <= 0) { fs++; continue; }
        // 跨帧恒定字段: ver+layer(h[1]&0x1E) 与 采样率索引(h[2]&0x0C); 码率/填充可随 VBR 变。
        if (((buf[fs + 1] & 0x1E) != (h2[1] & 0x1E)) ||
            ((buf[fs + 2] & 0x0C) != (h2[2] & 0x0C))) { fs++; continue; }
        *out_fs = fs;
        return f1;   // 两帧自相洽: 确认是真帧界
    }
    return 0;
}

// 流头 ID3v2 标签总长(含 10B 头 + v2.4 可选 10B footer), 非 ID3v2 返回 0。
// v2.2 的 3 字节大小在 4 字节 syncsafe 解析下读法一致(其第 4 个 size 字节是保留 0)。
static int book_id3v2_len(const uint8_t *data, int len)
{
    if (len < 10 || data[0] != 'I' || data[1] != 'D' || data[2] != '3') {
        return 0;
    }
    if (data[3] == 0xFF || data[3] < 2) {
        return 0;
    }
    int size = ((data[6] & 0x7F) << 21) | ((data[7] & 0x7F) << 14) |
               ((data[8] & 0x7F) << 7) | (data[9] & 0x7F);
    int total = 10 + size;
    if (data[5] & 0x10) {
        total += 10;   // v2.4 有 footer
    }
    return total;
}

// 有声书流头有状态处理(play_mutex 内, book 下行路径调用)。返回实际入环字节(含静音帧);
// 跳过的标签字节不计入。
static int book_lead_feed(const uint8_t *data, int len)
{
    int written = 0;

    // 1) 流头: 解析一次 ID3v2 标签并入队待跳过。
    if (_g.cloud.book_skip == 0 && book_lead_len == 0 && len >= 10) {
        int tag = book_id3v2_len(data, len);
        if (tag > 0) {
            _g.cloud.book_skip = tag;
            joyinside_log_info("<CIAS> 有声书 ID3v2 标签 %d 字节, 跳过", _g.cloud.book_skip);
        }
    }
    // 2) 跳过标签字节(可跨多个喂块)。
    if (_g.cloud.book_skip > 0) {
        int skip = len > _g.cloud.book_skip ? _g.cloud.book_skip : len;
        data += skip;
        len -= skip;
        _g.cloud.book_skip -= skip;
        if (len == 0) {
            return 0;   // 本块全是标签
        }
    }
    // 3) 累积进扫描窗直至命中帧对; 命中则丢前缀、前置静音帧、把余下入环。
    while (_g.cloud.book_lead_pending && len > 0) {
        int room = BOOK_LEAD_SCAN_MAX - book_lead_len;
        if (room <= 0) {
            if (_g.cloud.book_resume_scan) {
                joyinside_log_warn("<CIAS> 有声书插播恢复扫描窗耗尽未命中帧对, 转章头自愈");
                book_lead_len = 0;
                _g.cloud.book_lead_pending = false;
                _g.cloud.book_resume_scan = false;
                _g.cloud.book_recover_pending = true;
                return written;
            }
            // 正常章头异常仍沿用旧策略；no-drain 自愈兜底。
            joyinside_log_warn("<CIAS> 有声书流头扫描窗耗尽未命中帧对, 原样喂(依赖no-drain自愈兜底)");
            play_ring_write(book_lead_buf, book_lead_len);
            written += book_lead_len;
            book_lead_len = 0;
            _g.cloud.book_lead_pending = false;
            break;
        }
        int n = len > room ? room : len;
        memcpy(book_lead_buf + book_lead_len, data, n);
        book_lead_len += n;
        data += n;
        len -= n;
        int fs = 0;
        int frlen = book_find_frame_pair(book_lead_buf, book_lead_len, &fs);
        if (frlen > 0) {
            // 丢 data[0..fs): 不喂, 让 US673 从带真帧头的静音帧起锁正确码率。
            static uint8_t sil[BOOK_MP3_FRAME_MAX];   // play_mutex 内独占, 静态省栈
            memcpy(sil, book_lead_buf + fs, 4);
            memset(sil + 4, 0, frlen - 4);
            for (int i = 0; i < BOOK_SILENCE_FRAMES; i++) {
                play_ring_write(sil, frlen);
                written += frlen;
            }
            play_ring_write(book_lead_buf + fs, book_lead_len - fs);
            written += book_lead_len - fs;
            book_lead_len = 0;
            _g.cloud.book_lead_pending = false;
            _g.cloud.book_resume_scan = false;
        }
    }
    // 4) 余下字节直接入环。
    if (len > 0) {
        play_ring_write(data, len);
        written += len;
    }
    return written;
}

// 提示音临时抢占书流后，ring 尾通常落在 MP3 帧中间。恢复前重新找双帧边界并补静音帧，
// 避免 US673 在新的 0x0201 后用随机载荷建解码器而异常复位。须持 play_mutex。
static bool book_ring_align_resume(void)
{
    int scan_len = _g.ring.used;
    if (scan_len > BOOK_LEAD_SCAN_MAX) scan_len = BOOK_LEAD_SCAN_MAX;
    if (scan_len < 8) return false;

    scan_len = play_ring_peek(_g.prompt.buf, scan_len);
    int fs = 0;
    int frame_len = book_find_frame_pair(_g.prompt.buf, scan_len, &fs);
    if (frame_len <= 0) {
        joyinside_log_warn("<CIAS> 有声书插播恢复未找到MP3帧对, 转章头自愈");
        return false;
    }

    uint8_t hdr[4];
    memcpy(hdr, _g.prompt.buf + fs, sizeof(hdr));
    play_ring_drop(fs);

    int silence_len = frame_len * BOOK_SILENCE_FRAMES;
    for (int i = 0; i < BOOK_SILENCE_FRAMES; i++) {
        uint8_t *frame = _g.prompt.buf + i * frame_len;
        memcpy(frame, hdr, sizeof(hdr));
        memset(frame + sizeof(hdr), 0, frame_len - sizeof(hdr));
    }
    if (!play_ring_prepend(_g.prompt.buf, silence_len)) {
        joyinside_log_warn("<CIAS> 有声书插播恢复静音帧插入失败, 已保留帧对齐");
    } else {
        _g.stat.in += silence_len;
    }
    joyinside_log_info("<CIAS> 有声书插播恢复已对齐: 丢弃%dB 帧长%dB 静音%d帧",
                       fs, frame_len, BOOK_SILENCE_FRAMES);
    return true;
}

// 有声书专用下行发送(与云TTS区分)。中止(唤醒/停播清 is_book)后残留 chunk 直接丢弃, 不发给 US673。
// ★is_book 判定必须与 START/ring 写入在同一把 play_mutex 内原子完成(见 play_data_write 的 require_book),
//   否则 TOCTOU 会绕过防线致杂音。详见 memory: cias-lock-order-toctou / us673-noise-stale-decoder-0x0201。
void cias_send_book_data(const uint8_t *data, int len)
{
    if (!_g.cloud.is_book) return;   // 快速预判(无锁)省取锁; 真正的原子判定在 play_data_write 内
    play_data_write(data, len, true);
}

void cias_send_play_data(const uint8_t *data, int len)
{
    play_data_write(data, len, false);
}

// 下行播放数据写入的统一实现。require_book=true 时(有声书)在锁内复检 is_book, 已被唤醒/停播清零则原子丢弃。
static void play_data_write(const uint8_t *data, int len, bool require_book)
{
    if (!_g.ring.buf || len <= 0 || len > PLAY_DATA_MAX_LEN) return;

    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);

    if (require_book && !_g.cloud.is_book) {
        // 有声书已被唤醒/停播中止: 原子丢弃残留chunk, 不发START、不写ring, 防被当新流首帧解码出杂音。
        xSemaphoreGive(_g.play_mutex);
        return;
    }

    if (play_is_prompt(_g.play)) {
        // 提示音正在播: 云数据缓存到环形缓冲, 不发START、不被拉取
        play_ring_write(data, len);
        _g.stat.in += len;
        xSemaphoreGive(_g.play_mutex);
        return;
    }

    _g.play = PLAY_CLOUD;
    // 遗留上一轮 end_sent(其0x020d未到): 视为进入新一轮, 解除陈旧收尾看门狗并清收尾标志, 防旧看门狗误切新轮。
    if (_g.cloud.end_sent) {
        _g.cloud.end_sent = false;
        _g.cloud.tts_done = false;
        drain_wdt_disarm();
    }
    if (!_g.play_started) {
        _g.play_started = true;
        _g.stat.in = _g.stat.out = _g.stat.drops = 0;
        _g.cloud.underrun = false;   // 新一轮播放: 复位欠载日志状态
        cias_message_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
    }
    if (require_book && _g.cloud.book_lead_pending) {
        // 有声书流头处理(跨喂块有状态: 跳ID3v2标签 + 帧对定位 + 前置静音), 别再预清 pending, 交 feed 状态机自身管理。
        _g.stat.in += book_lead_feed(data, len);
    } else {
        play_ring_write(data, len);
        _g.stat.in += len;
    }
    // 有未决GET(欠载时US673在等数据): 立刻用刚到的数据满足它, 声音续上。
    play_serve_get_locked();

    xSemaphoreGive(_g.play_mutex);
}

void cias_send_play_data_end(void)
{
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    drain_wdt_disarm();   // 本轮云播放被结束/打断: 停收尾看门狗(幂等)
    // 提示音播放期间, 云会话结束不向US673发命令(避免打断提示音); 缓存的云数据保留, 待提示音播完续播。
    if (play_is_prompt(_g.play)) {
        _g.play_started = false;
        xSemaphoreGive(_g.play_mutex);
        return;
    }
    joyinside_log_info("<CIAS> play stats: in=%dB out=%dB drops=%d",
        _g.stat.in, _g.stat.out, _g.stat.drops);
    _g.play_started = false;
    // 仅当本轮确在 CLOUD 且未发过END时才发0x020c, 避免重复END(重复END会落到US673新一轮截断新答复)。
    bool send_end = (_g.play == PLAY_CLOUD) && !_g.cloud.end_sent;
    if (_g.play == PLAY_CLOUD) {
        _g.play = PLAY_IDLE;
        // 结束/打断本轮云播放: 复位收尾状态, 否则遗留标志(尤其parked_get)会影响下一轮。
        cloud_try_release_uplink();   // 若收尾发生在答复下发完之后, 一并解除单轮上行抑制
        _g.cloud.tts_done = false;
        _g.cloud.end_sent = false;
        _g.cloud.parked_get = false;
    }
    // 在锁内发送: 保证"置IDLE → 发END"原子(否则放锁后提示音任务可能抢占, 晚到的END误停提示音)。详见 memory: cias-lock-order-toctou。
    if (send_end)
        cias_message_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL);
    xSemaphoreGive(_g.play_mutex);
}

// 向US673下发就绪探针 + 编解码配置(开机与产测退出重启复用)。US673 从不主动发就绪信号, 故轮询
// GET_VERSION 探就绪: 每250ms一次, 收到响应即继续, 总上限5s兜底。
static void cias_us673_config_after_ready(void)
{
    bool ready = false;
    for (int i = 0; i < 20; i++) {                   // 20 * 250ms = 5s 上限
        xSemaphoreTake(_g.audio_ready_sem, 0);       // 排掉陈旧就绪信号, 确保等的是本次响应
        cias_message_send(BYLE_CODEC_CIAS_GET_VERSION, DEF_FILL, 0, NULL);
        if (xSemaphoreTake(_g.audio_ready_sem, pdMS_TO_TICKS(250)) == pdTRUE) {
            ready = true;
            break;
        }
    }
    if (ready)
        joyinside_log_info("<CIAS> US673 开机就绪");
    else
        joyinside_log_warn("<CIAS> US673 5s内始终未响应版本查询, 仍继续下发配置");
    uint32_t dec = CIAS_DEC_TYPE_MP3;
    cias_message_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, 4, (uint8_t *)&dec);
    uint32_t enc = CIAS_ENC_TYPE_OPUS;
    cias_message_send(BYLE_CODEC_SET_ENC_TYPE, DEF_FILL, 4, (uint8_t *)&enc);
    uint8_t mic_aec_gain[2] = { CIAS_DEFAULT_MIC_GAIN, CIAS_DEFAULT_AEC_GAIN };
    cias_message_send(BYLE_CODEC_SET_MIC_AEC_GAIN, DEF_FILL, sizeof(mic_aec_gain), mic_aec_gain);
    if (!us673_ota_is_running())
        cias_message_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL);
    // 同步唤醒使能: US673 (重)启后默认恢复正常唤醒, 若此刻用户处于关麦态需补发抑制。
    extern bool get_audio_enable(void);
    cias_set_wake_enable(get_audio_enable());
    // 已完成最长5s握手窗口仍未见0x050C时撤销预期标志，避免永久吞掉下一次真实重启。
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    bool missed_boot_report = _g.cloud.expected_boot_report;
    _g.cloud.expected_boot_report = false;
    xSemaphoreGive(_g.play_mutex);
    if (missed_boot_report)
        joyinside_log_warn("<CIAS> 主动上电未收到0x050C启动报告, 已关闭预期窗口");
}

// 产测放音: mode 0=停止(断电重启US673) / 1=1kHz正弦 / 2=静音(测底噪) / 3=MIC->SPK回环。
// 放音/回环靠 US673 GET 拉取现场应答PCM(见 play_serve_get_locked 的 factory 分支), 期间屏蔽唤醒。
void cias_factory_audio(int mode)
{
    if (mode == FACTORY_TONE_OFF) {
        // 停止: 复位本地状态后断电重启US673(其无干净停止命令, 断电重启是唯一可靠收尾, 见开机重启注释)。
        xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
        _g.factory_tone  = FACTORY_TONE_OFF;
        _g.factory_phase = 0;
        _g.play          = PLAY_IDLE;
        _g.play_started  = false;
        _g.cloud.parked_get = false;
        play_ring_reset();
        xSemaphoreGive(_g.play_mutex);   // 放锁再做耗时的断电重启, 不长时间占用play_mutex

        joyinside_log_info("<CIAS> 产测退出: 断电重启US673");
        cias_us673_power_off();
        vTaskDelay(pdMS_TO_TICKS(300));
        cias_us673_power_on();
        vTaskDelay(pdMS_TO_TICKS(500));           // 等US673上电启动
        cias_us673_config_after_ready();          // 重新握手+下发MP3/OPUS配置, 回到正常态
        joyinside_log_info("<CIAS> 产测退出: US673已重启并恢复配置");
        return;
    }

    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    // 通用启动: 复位 + 喇叭切PCM解码(16kHz/16bit/单声道)
    _g.factory_phase = 0;
    _g.play          = PLAY_IDLE;   // 不占用云态; GET 由 factory 分支直接服务
    _g.play_started  = false;
    _g.cloud.parked_get = false;
    play_ring_reset();
    uint8_t cfg[12] = {0};
    uint32_t pcm = CIAS_DEC_TYPE_PCM;
    uint32_t sr  = 16000;
    memcpy(cfg,     &pcm, 4);
    memcpy(cfg + 4, &sr,  4);       // bit_rate 保持0: US673 PCM 按16bit单声道
    cias_message_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, sizeof(cfg), cfg);

    if (mode == FACTORY_LOOPBACK) {
        // MIC->SPK 回环: MIC切PCM编码, 发0x0114启动MIC采集(不经KWS), 发START让喇叭拉取;
        // MIC上来的PCM在PCM_MIDDLE写入ring, 喇叭GET时读出回放。
        _g.factory_tone = FACTORY_LOOPBACK;
        memset(cfg, 0, sizeof(cfg));
        memcpy(cfg,     &pcm, 4);
        memcpy(cfg + 4, &sr,  4);
        cias_message_send(BYLE_CODEC_SET_ENC_TYPE, DEF_FILL, sizeof(cfg), cfg);
        cias_message_send(BYLE_CODEC_SET_ENTER_WAKE_UP, DEF_FILL, 0, NULL);   // 启动MIC采集
        cias_message_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
        xSemaphoreGive(_g.play_mutex);
        joyinside_log_info("<CIAS> 产测 MIC->SPK 回环启动");
        return;
    }

    // 1kHz / 静音
    _g.factory_tone = (mode == FACTORY_TONE_SILENCE) ? FACTORY_TONE_SILENCE : FACTORY_TONE_1KHZ;
    cias_message_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
    xSemaphoreGive(_g.play_mutex);
    joyinside_log_info("<CIAS> 产测放音启动: %s", _g.factory_tone == FACTORY_TONE_1KHZ ? "1kHz" : "静音");
}

void cias_play_data_reset(void)
{
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    play_ring_reset();
    xSemaphoreGive(_g.play_mutex);
}

// 有声书 no-drain 自愈: 本轮 ring 长时间不被 US673 拉取(缓冲不降)时, 重启其播放引擎让解码器
// 重新从干净 0x0201 锁定(常因流头喂进了 ID3v2 标签残留卡死解码器, 见 book_lead_feed)。流程:
//   前置(锁内) 仅当书轮仍持道，或 recover pending 且已回到 IDLE 时才接手；提示音占道则保留 pending 延后;
//   复位本地道(play/ring/收尾/预缓冲/流头跳过态清空) → 书回放到头会被 set_book 重新arm;
//   握手免锁(与提示音任务同套信号量; 若提示音抢道赢, 后置复查检出并报告失败, 不跨道喂数)。
// 返回 true=引擎已重启(书任务接着从头重播), false=本轮已不持道/握手失败(放弃本轮)。
bool cias_book_recover(void)
{
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    bool pending_recover = _g.cloud.book_recover_pending;
    bool owns_book = _g.cloud.is_book &&
                     (_g.play == PLAY_CLOUD || (pending_recover && _g.play == PLAY_IDLE));
    if (!owns_book) {
        int p = _g.play;
        bool bk = _g.cloud.is_book;
        xSemaphoreGive(_g.play_mutex);
        joyinside_log_warn("<CIAS> book recover 延后: 道不在书轮(play=%d is_book=%d)", p, bk);
        return false;
    }
    // 只有真正接手恢复后才消费 pending，避免提示音在查询与 recover 之间抢道导致事件丢失。
    _g.cloud.book_recover_pending = false;
    // 复位本地道状态(保持 is_book, 让书任务能继续); 重arm预缓冲+流头跳过, 回放会重走剥标签/静音前置。
    _g.play = PLAY_IDLE;
    _g.play_started = false;
    play_ring_reset();
    drain_wdt_disarm();
    _g.cloud.parked_get = false;
    _g.cloud.end_sent = false;
    _g.cloud.tts_done = false;
    _g.cloud.underrun = false;
    _g.cloud.prompt_resume_book = false;
    _g.cloud.prebuffering = true;   // 重arm: 回放前重新预缓冲
    _g.cloud.book_skip = 0;         // 重新解析流头(ID3v2 标签)
    book_lead_len = 0;
    _g.cloud.book_lead_pending = true;
    _g.cloud.book_resume_scan = false;
    xSemaphoreGive(_g.play_mutex);

    joyinside_log_info("<CIAS> book recover: 重启 US673 播放引擎(等TTS停止确认+START握手)");
    xSemaphoreTake(_g.prompt_stop_sem, 0);   // 清陈旧
    cias_message_send(BYLE_CODEC_INTERRUPT_TTS_PLAY, DEF_FILL, 0, NULL);
    if (xSemaphoreTake(_g.prompt_stop_sem, pdMS_TO_TICKS(400)) != pdTRUE) {
        joyinside_log_warn("<CIAS> book recover: 未收TTS停止确认, 仍尝试START");
    }
    bool started = false;
    for (int attempt = 0; attempt < PROMPT_START_RETRY; attempt++) {
        xSemaphoreTake(_g.prompt_get_sem, 0);   // 清陈旧
        cias_message_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
        if (xSemaphoreTake(_g.prompt_get_sem, pdMS_TO_TICKS(PROMPT_START_GET_WAIT_MS)) == pdTRUE) {
            started = true;
            break;
        }
        joyinside_log_warn("<CIAS> book recover: START无GET确认, 重发START(第%d次)", attempt + 1);
    }
    // 后置复查(锁内): 握手免锁期间若被提示音抢道(play_is_prompt)或书轮被唤醒/停播中止(is_book清),
    // 报告失败让书任务停止喂数(不跨道喂)。
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    bool ok = started && !play_is_prompt(_g.play) && _g.cloud.is_book;
    if (!ok && _g.cloud.is_book) _g.cloud.book_recover_pending = true;
    xSemaphoreGive(_g.play_mutex);
    if (!ok) {
        joyinside_log_warn("<CIAS> book recover: 握手%s但道被抢占/未响应, 保留pending等待重试",
                           started ? "成功" : "失败");
    } else {
        joyinside_log_info("<CIAS> book recover: 播放引擎已重启");
    }
    return ok;
}

bool cias_book_restart_pending(void)
{
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    bool pending = _g.cloud.book_recover_pending &&
                   _g.cloud.is_book && !play_is_prompt(_g.play);
    xSemaphoreGive(_g.play_mutex);
    return pending;
}

// 标记本轮下行播放是否为有声书(ESP32从CDN拉流)。开播置1、收尾/中止置0; 用于区分有声书欠载与云TTS瞬时空缓冲。
void cias_play_set_book(bool is_book)
{
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    _g.cloud.is_book = is_book;
    _g.cloud.prebuffering = is_book;   // 有声书: 进入开播预缓冲; 退出有声书态: 清
    _g.cloud.book_lead_pending = is_book;   // 有声书本轮首块前置静音帧(消除启播/续播杂音); 退出态清零
    _g.cloud.book_resume_scan = false;
    _g.cloud.prompt_resume_book = false;
    _g.cloud.book_recover_pending = false;
    if (is_book) {
        _g.cloud.book_skip = 0;              // 新一轮: 复位流头ID3v2跳过状态, 重扫流头
        book_lead_len = 0;
    }
    if (!is_book) _g.cloud.underrun = false;   // 退出有声书: 清欠载日志状态
    if (is_book) _g.cloud.followup_mic = false;   // 新一章正文开播(非对话): 撤销待免唤醒开麦, 免章间误开麦
    xSemaphoreGive(_g.play_mutex);
}

// 有声书结束/停播(非唤醒打断)时 arm: 标记"下一段云对话答复播完后免唤醒开麦"。开麦发生在 play_on_tts_end 的 CLOUD 分支。
void cias_arm_book_followup(void)
{
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    _g.cloud.followup_mic = true;
    xSemaphoreGive(_g.play_mutex);
}

// 当前下行播放是否为有声书。掉线自动重连时据此决定是否清播放缓冲: 有声书 book 任务未停(CDN 独立拉流)、
// ring 缓冲够盖住重连间隙, 不清; 云TTS则需清(答复已被打断)。
bool cias_play_is_book(void)
{
    return _g.cloud.is_book;
}

// 关麦/开麦: 下发唤醒使能给 US673。en=false → US673 抑制 KWS 唤醒(不打断当前播放); en=true 恢复。
void cias_set_wake_enable(bool en)
{
    uint8_t v = en ? 1 : 0;
    cias_message_send(BYLE_CODEC_SET_WAKE_ENABLE, DEF_FILL, 1, &v);
}

// 唤醒/打断时复位播放状态: US673 收到唤醒即停播转聆听, 我方必须同步把 play 归零, 并放行可能卡在
// "等上一提示音播完"的 prompt 任务。否则 play 永卡非IDLE → 后续云音频只进ring不下发, 表现为"没声音需重启"。
void cias_play_reset_owner(void)
{
    bool waiting_prompt;
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    waiting_prompt   = play_is_prompt(_g.play);
    _g.play          = PLAY_IDLE;
    _g.play_started  = false;
    _g.prompt.len    = 0;
    _g.prompt.read   = 0;
    // 一并清环形缓冲: 残留旧答复数据会与下一轮拼接被解码出错乱音频。调用方虽已先清, 此处折叠做纵深防御。
    play_ring_reset();
    drain_wdt_disarm();   // 唤醒/打断复位: 停云态收尾看门狗(幂等)
    _g.cloud.is_book = false;   // 唤醒即离开有声书态: 清标记, 避免后续新TTS被误判为有声书欠载
    _g.cloud.prebuffering = false;   // 离开有声书态: 清预缓冲, 避免残留门槛扣住后续云TTS的GET
    _g.cloud.underrun = false;
    _g.cloud.followup_mic = false;   // 唤醒打断: US673 已在录音, 撤销待免唤醒开麦
    _g.cloud.prompt_resume_book = false;
    _g.cloud.book_resume_scan = false;
    _g.cloud.book_recover_pending = false;
    xSemaphoreGive(_g.play_mutex);
    // prompt任务可能正卡在"等上一提示音0x020d"(最多3s), 放行避免本次唤醒提示音被无谓串行等待。
    if (waiting_prompt) xSemaphoreGive(_g.prompt_done_sem);
    // 也放行可能正卡在"等START后首个GET确认"的prompt任务, 使本次唤醒能及时接管。
    xSemaphoreGive(_g.prompt_get_sem);
}

bool cias_play_is_active(void)
{    // play非IDLE或ring非空即视为"US673仍在播"(覆盖其内部缓冲)。不能只看ring: ring排空时US673内部还在播,
    // 提前判"没在播"会被chat_timeout切掉尾音。
    return _g.play != PLAY_IDLE || _g.ring.used > 0;
}

// 下行环形缓冲中"已缓存但US673未拉取"的字节数。有声书HTTP拉流用它做反压: 缓冲超阈值时暂停读socket(TCP反压),
// 使内存有界、不丢音频。
int cias_play_pending_bytes(void)
{
    int used;
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    used = _g.ring.used;
    xSemaphoreGive(_g.play_mutex);
    return used;
}

// ---- 半双工(单轮)上行抑制 + 云播放收尾控制 ----
// 这三个入口改的 cloud.* 字段在 RX/GET 路径也被改, 故统一在 play_mutex 内操作。

// 用户问完(ASR_FINAL, 单轮): 进入上行抑制 + 复位本轮收尾状态
void cias_hd_block_begin(void)
{
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    _g.cloud.hd_block = true;
    _g.cloud.tts_done = false;
    _g.cloud.end_sent = false;
    _g.cloud.parked_get = false;
    drain_wdt_disarm();   // 进入新一轮: 停上一轮可能遗留的收尾看门狗
    xSemaphoreGive(_g.play_mutex);
}

// 云答复TTS全部下发(TTS_COMPLETE), 单/多轮都需要: 标记可在播空后发0x020c收尾。
void cias_cloud_tts_done(void)
{
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    _g.cloud.tts_done = true;
    // 交统一出口按 ring 决定: 有挂起GET且ring有尾段 → 放行预缓冲并喂尾段(拉空后 serve 再发END); ring已空 → 直接发END。
    // ★不能像旧实现只处理 ring.used==0: 欠载/再预缓冲态下 GET 被扣住、ring 仍有尾段却发不出, 只有 serve 能放行喂完。详见 memory: us673-chapter-get-pullloop-death。
    play_serve_get_locked();
    // 纯文本/无音频答复: 无 0x020d 来解除上行抑制, 在此(已下发完且无音频在播)直接解除, 否则单轮 hd_block 卡死。
    cloud_try_release_uplink();
    xSemaphoreGive(_g.play_mutex);
}

// 强制解除(唤醒/退出对话时): 立即恢复上行 + 放弃本轮云播放收尾状态
void cias_hd_block_clear(void)
{
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    _g.cloud.hd_block = false;
    _g.cloud.tts_done = false;
    _g.cloud.end_sent = false;
    _g.cloud.parked_get = false;
    _g.cloud.followup_mic = false;   // 退出对话: 撤销待免唤醒开麦
    _g.cloud.prompt_resume_book = false;
    drain_wdt_disarm();   // 退出对话/强制解除: 停陈旧收尾看门狗, 防其下一轮误复位
    xSemaphoreGive(_g.play_mutex);
}

// ---- 上行opus编码API ----

int cias_recv_encode_data(uint8_t *buf, int buf_len, int timeout_ms)
{
    encode_packet_t pkt;
    if (xQueueReceive(_g.encode_queue, &pkt, pdMS_TO_TICKS(timeout_ms)) != pdPASS) return 0;
    int copy_len = pkt.len > buf_len ? buf_len : pkt.len;
    memcpy(buf, pkt.data, copy_len);
    return copy_len;
}

void cias_encode_data_reset(void)
{
    if (!_g.encode_queue) return;
    encode_packet_t pkt;
    while (xQueueReceive(_g.encode_queue, &pkt, 0) == pdPASS);
}

// ---- 提示音: 读取/v分区mp3, 经PLAY_DATA链路发US673播放(提示音优先) ----

// URI -> SPIFFS路径并强制.mp3后缀。例: "file://v/d/I_here2.wav" -> "/v/d/I_here2.mp3"。返回false=无法构造。
static bool prompt_uri_to_path(const char *uri, char *out, int out_size)
{
    if (!uri) return false;
    const char *path = uri;
    if (strncmp(uri, "file://", 7) == 0) path = uri + 6;  // 跳过"file:/", 保留前导'/'
    if (path[0] != '/') return false;

    int n = strlen(path);
    // 去掉已有扩展名(最后一个'.'之后)
    const char *dot = strrchr(path, '.');
    if (dot) n = dot - path;
    if (n + 4 >= out_size) return false;  // 为".mp3"预留
    memcpy(out, path, n);
    memcpy(out + n, ".mp3", 5);  // 含结尾'\0'
    return true;
}

// cias_play_wav_prompt: 异步触发, 仅把路径投入队列, 不做文件IO, 不阻塞调用线程。
bool cias_play_wav_prompt(const char *uri, cias_wav_prompt_cb_t cb)
{
    (void)cb;  // US673本地播放无回调, 保留参数兼容
    if (!_g.running || !_g.prompt_queue) return false;
    // OTA 进行中不播提示音: 提示音流会与 OTA 数据帧抢 UART, 干扰固件接收。
    if (us673_ota_is_running()) {
        joyinside_log_warn("<CIAS> OTA进行中, 丢弃提示音: %s", uri ? uri : "(null)");
        return false;
    }

    char path[PROMPT_PATH_MAX];
    if (!prompt_uri_to_path(uri, path, sizeof(path))) {
        joyinside_log_warn("<CIAS> prompt bad uri: %s", uri ? uri : "(null)");
        return false;
    }

    if (xQueueSend(_g.prompt_queue, path, 0) != pdPASS) {
        joyinside_log_warn("<CIAS> prompt queue full, drop: %s", path);
        return false;
    }
    return true;
}

// 计算MP3帧长(字节)。h指向4字节帧头, 返回0表示非法/无法解析。
static int mp3_frame_len(const uint8_t *h)
{
    if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0) return 0;
    int ver   = (h[1] >> 3) & 3;   // 3=MPEG1, 2=MPEG2, 0=MPEG2.5, 1=保留
    int layer = (h[1] >> 1) & 3;   // 1=Layer III
    int bri   = (h[2] >> 4) & 0xF;
    int sri   = (h[2] >> 2) & 3;
    int pad   = (h[2] >> 1) & 1;
    if (ver == 1 || layer != 1 || bri == 0 || bri == 15 || sri == 3) return 0;
    static const int br1[16]  = {0,32,40,48,56,64,80,96,112,128,160,192,224,256,320,0};
    static const int br2[16]  = {0,8,16,24,32,40,48,56,64,80,96,112,128,144,160,0};
    static const int sr1[4]   = {44100,48000,32000,0};
    static const int sr2[4]   = {22050,24000,16000,0};
    static const int sr25[4]  = {11025,12000,8000,0};
    int br = (ver == 3 ? br1[bri] : br2[bri]) * 1000;
    int sr = (ver == 3 ? sr1[sri] : (ver == 2 ? sr2[sri] : sr25[sri]));
    if (br == 0 || sr == 0) return 0;
    int coef = (ver == 3) ? 144 : 72;   // Layer III
    return coef * br / sr + pad;
}

// 从/v分区把整个mp3读入prompt.buf, 并在第一帧前插几帧静音(消除缺Xing/LAME帧导致的提示音开头叠音)。
// 静音帧帧头复制自文件首帧(自适应采样率/码率), 负载全0=静音。成功返回字节数, 失败<=0。
#define PROMPT_SILENCE_FRAMES 3
static int prompt_load_file(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        joyinside_log_warn("<CIAS> prompt file not found: %s", path);
        return -1;
    }
    int flen = fread(_g.prompt.buf, 1, PROMPT_BUF_SIZE, fp);
    fclose(fp);
    if (flen <= 0) return -1;
    if (flen >= PROMPT_BUF_SIZE)
        joyinside_log_warn("<CIAS> prompt %s >= %dB, truncated", path, PROMPT_BUF_SIZE);

    // 定位第一个MP3帧同步头
    int fs = 0;
    while (fs < flen - 1 && !(_g.prompt.buf[fs] == 0xFF && (_g.prompt.buf[fs + 1] & 0xE0) == 0xE0))
        fs++;
    int frlen = (fs <= flen - 4) ? mp3_frame_len(_g.prompt.buf + fs) : 0;
    if (frlen <= 0) return flen;   // 解析不出帧则原样返回, 不前置静音

    int sil = frlen * PROMPT_SILENCE_FRAMES;
    if (flen + sil > PROMPT_BUF_SIZE) return flen;   // 放不下(极少见)则不前置

    uint8_t hdr[4];
    memcpy(hdr, _g.prompt.buf + fs, 4);
    memmove(_g.prompt.buf + fs + sil, _g.prompt.buf + fs, flen - fs);   // 帧数据后移
    for (int i = 0; i < PROMPT_SILENCE_FRAMES; i++) {                   // 前置N帧静音
        uint8_t *f = _g.prompt.buf + fs + i * frlen;
        memcpy(f, hdr, 4);
        memset(f + 4, 0, frlen - 4);
    }
    return flen + sil;
}

static void cias_prompt_task(void *arg)
{
    char path[PROMPT_PATH_MAX];
    while (_g.running) {
        if (xQueueReceive(_g.prompt_queue, path, portMAX_DELAY) != pdPASS) continue;
        // 串行但不误伤打断: 仅当"当前确有提示音在播"时才先等它播完(避免后一个切掉前一个,
        // 如"我在呢"被s.mp3切掉"呢"); 云/空闲则立即抢占以保证 barge-in 及时停AI。
        xSemaphoreTake(_g.prompt_done_sem, 0);   // 清除陈旧信号
        xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
        bool busy = play_is_prompt(_g.play);
        xSemaphoreGive(_g.play_mutex);
        if (busy && xSemaphoreTake(_g.prompt_done_sem, pdMS_TO_TICKS(3000)) != pdTRUE)
            play_ack_timeout_bump("prev prompt play-done timeout");

        int len = prompt_load_file(path);
        if (len <= 0) continue;  // 文件不存在/读失败: 不改变当前播放, 优雅跳过

        joyinside_log_info("<CIAS> prompt play: %s (%dB)", path, len);

        xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
        bool resume_book = _g.cloud.is_book;
        _g.cloud.prompt_resume_book = resume_book;
        if (resume_book) {
            _g.cloud.prebuffering = true;
        }
        if (_g.play == PLAY_CLOUD) {
            // 云TTS被提示音抢占后丢弃旧答复；有声书则保留 ring，提示音结束后从帧边界恢复。
            if (!resume_book) play_ring_reset();
            _g.play_started = false;
        }
        // 正常上一个提示音已播完(IDLE或CLOUD); 仍处 PROMPT_* 仅在其 play-done 超时时出现, 此时也保留云缓存。
        _g.play = PLAY_PROMPT_STOP;
        _g.prompt.len = len;
        _g.prompt.read = 0;
        // 播提示音前先停US673当前播放并等确认再START: 即使我方以为空闲, US673解码缓冲可能有残留, 不清会与提示音开头叠音。
        xSemaphoreGive(_g.play_mutex);

        // 发0x0217中断当前播放, 等0x020d确认停止成功再START
        xSemaphoreTake(_g.prompt_stop_sem, 0);  // 清除可能的陈旧信号
        cias_message_send(BYLE_CODEC_INTERRUPT_TTS_PLAY, DEF_FILL, 0, NULL);
        if (xSemaphoreTake(_g.prompt_stop_sem, pdMS_TO_TICKS(400)) != pdTRUE) {
            // 超时(US673可能确实空闲): 直接START。迟到的停止确认会落在 FEED/DRAIN 态按各自规则处理, 不卡死。
            play_ack_timeout_bump("prompt stop confirm timeout, start anyway");
        }
        xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
        _g.play = PLAY_PROMPT_FEED;
        xSemaphoreGive(_g.play_mutex);

        // 开启提示音会话, 用"首个GET"确认US673真开播; 无GET则重发START, 连续RETRY次仍无GET则放弃回IDLE。
        // 不阻塞等播完(播完由play_on_tts_end处理)。
        bool started = false;
        for (int attempt = 0; attempt < PROMPT_START_RETRY; attempt++) {
            xSemaphoreTake(_g.prompt_get_sem, 0);   // 清陈旧
            cias_message_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
            if (xSemaphoreTake(_g.prompt_get_sem, pdMS_TO_TICKS(PROMPT_START_GET_WAIT_MS)) == pdTRUE) {
                started = true;
                break;
            }
            joyinside_log_warn("<CIAS> 提示音START后无GET确认, 重发START(第%d次)", attempt + 1);
        }
        if (!started) {
            joyinside_log_warn("<CIAS> 提示音START连续无GET, US673未接受播放, 放弃回IDLE");
            xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
            if (_g.play == PLAY_PROMPT_FEED) {   // 仅当仍是本次启动(未被wake/新请求改写)才复位
                bool recover_book = _g.cloud.prompt_resume_book && _g.cloud.is_book;
                _g.play = recover_book ? PLAY_CLOUD : PLAY_IDLE;
                _g.play_started = false;
                _g.prompt.len = 0;
                _g.prompt.read = 0;
                _g.cloud.prompt_resume_book = false;
                if (recover_book) {
                    _g.cloud.book_recover_pending = true;
                } else {
                    play_ring_reset();
                }
            }
            xSemaphoreGive(_g.play_mutex);
        }
    }
    vTaskDeleteWithCaps(NULL);
}

// ---- US673命令处理 ----

extern void joyinside_cloud_audio_send_start(void);
extern void joyinside_cloud_audio_send_stop(void);
extern bool multi_dialogue_is_enable(void);
extern bool get_chat_status(void);         // 是否已进入唤醒会话: 未唤醒不上行
extern void set_chat_timer(bool value);   // 云播放真正结束时刷新15s静默窗口

// PLAY_DATA_GET (0x020a): US673 拉取下行mp3数据。请求长度恒1024故不解析(见 play_serve_get_locked 契约), 全程持 play_mutex。
static void play_on_data_get(void)
{
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    // 收到GET即记下"US673要数据", 与play状态解耦, 绝不因状态不对而丢GET。
    _g.cloud.parked_get = true;
    // 收到GET = US673在拉数据 → 提示音启动确认(不依赖play状态, 修"GET落在IDLE被丢"的竞态)。
    xSemaphoreGive(_g.prompt_get_sem);
    // 观察日志: GET 落在 IDLE(通常是唤醒/打断复位与播放启动的竞态)。现已"记下待喂"而非丢弃。
    if (_g.play == PLAY_IDLE && !_g.factory_tone)
        joyinside_log_warn("<CIAS> RX GET 落在IDLE(已记下待喂, 非丢弃)");
    // 统一出口: 当前音源有数据就喂并清位, 否则保留parked_get待数据就绪再喂。
    play_serve_get_locked();
    xSemaphoreGive(_g.play_mutex);
}

// PLAY_TTS_END (0x020d): 既是"播放完成"也是0x0217的"停止确认", 用 play 状态区分:
//   PROMPT_STOP  → 停止确认, 唤醒prompt任务去START;
//   PROMPT_DRAIN → 提示音真正播完, 续播云缓存或转空闲;
//   PROMPT_FEED  → 数据未发完却收到, 杂散, 忽略;
//   CLOUD/IDLE   → 云答复真正播完 / 或迟到的停止确认。
static void play_on_tts_end(void)
{
    bool stop_confirmed = false;   // 唤醒等待的prompt任务
    bool prompt_done    = false;   // 通知prompt任务可以播下一个
    bool start_cloud    = false;   // 提示音播完后续播云缓存
    bool cloud_done     = false;   // 云答复真正播完 → 刷新15s静默窗口
    bool open_followup_mic = false; // 有声书结束后AI追问答复播完 → 发0x0114免唤醒开麦

    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    // 收到0x020d即证明US673播放确认通路仍活: 清失联计数与已报标志。
    _g.hang.no_ack = 0;
    _g.hang.reported = false;
    drain_wdt_disarm();   // 已收到0x020d, 停云态收尾看门狗

    switch (_g.play) {
    case PLAY_PROMPT_STOP:
        stop_confirmed = true;   // 陈旧give无害
        break;
    case PLAY_PROMPT_DRAIN: {
        // 提示音正常播完: 书流仅在确认仍有效且完成帧对齐后恢复；普通云TTS维持原续播语义。
        bool resume_book = _g.cloud.prompt_resume_book && _g.cloud.is_book;
        _g.cloud.prompt_resume_book = false;
        _g.prompt.len = 0;
        _g.prompt.read = 0;
        prompt_done = true;
        if (resume_book && _g.ring.used > 0) {
            if (book_ring_align_resume()) {
                _g.play = PLAY_CLOUD;
                _g.play_started = true;
                // 状态提交与 START 入队保持同一临界区，避免 wake/STOP 插入陈旧恢复帧。
                cias_message_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
            } else {
                _g.play = PLAY_CLOUD;
                _g.play_started = false;
                _g.cloud.book_recover_pending = true;
            }
        } else if (resume_book) {
            // 插播期间尚无新书数据：下一批数据重新走帧对扫描，禁止从任意字节直接续播。
            _g.play = PLAY_IDLE;
            _g.play_started = false;
            _g.cloud.prebuffering = true;
            _g.cloud.book_skip = 0;
            _g.cloud.book_lead_pending = true;
            _g.cloud.book_resume_scan = true;
            book_lead_len = 0;
        } else if (_g.ring.used > 0) {
            _g.play = PLAY_CLOUD;
            _g.play_started = true;
            start_cloud = true;
        } else {
            _g.play = PLAY_IDLE;
            _g.play_started = false;
            cloud_try_release_uplink();
        }
        break;
    }
    case PLAY_PROMPT_FEED:
        // 数据尚未发完却收到结束, 视为杂散事件, 忽略
        break;
    case PLAY_CLOUD:
    case PLAY_IDLE:
    default:
        if (_g.play == PLAY_CLOUD) cloud_done = true;   // 云答复真正播完
        _g.play_started = false;
        play_ring_reset();
        _g.play = PLAY_IDLE;
        // 云答复真正播完: 复位收尾状态并解除半双工上行抑制, 故15s静默窗口内可免唤醒继续对话。
        _g.cloud.tts_done = false;
        _g.cloud.end_sent = false;
        _g.cloud.parked_get = false;
        _g.cloud.hd_block = false;
        // 有声书结束后云端紧接的对话答复(!is_book)播完 → 发0x0114免唤醒开麦, 使追问可直接回话。
        //   书自然结束这条路 US673 从没被唤醒, 15s窗口内不录音, 用户接不上; 仅书结束场景 arm(followup_mic)。
        if (cloud_done && _g.cloud.followup_mic && !_g.cloud.is_book) {
            _g.cloud.followup_mic = false;
            open_followup_mic = true;
        }
        break;
    }
    xSemaphoreGive(_g.play_mutex);

    if (stop_confirmed) xSemaphoreGive(_g.prompt_stop_sem);
    if (prompt_done)    xSemaphoreGive(_g.prompt_done_sem);
    if (start_cloud)    cias_message_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
    // 有声书结束后AI追问的答复已播完: 免唤醒开麦, 用户可直接回话。
    if (open_followup_mic) {
        cias_message_send(BYLE_CODEC_SET_ENTER_WAKE_UP, DEF_FILL, 0, NULL);
        joyinside_log_info("<CIAS> 有声书结束后AI追问: 免唤醒开麦(0x0114), 用户可直接回话");
    }
    // 云答复真正播完(0x020d)才刷新15s静默窗口: TTS_COMPLETE 可能远早于实际播完, 不能用它计时。
    if (cloud_done) set_chat_timer(true);
}

// 云播放收尾看门狗超时: 发END后 CLOUD_DRAIN_WDT_US 仍无0x020d, 判US673播放挂死, 本地强制收尾本轮
// (等效 play_on_tts_end 的 CLOUD 分支)并刷新15s静默窗口, 避免 play 永卡 CLOUD。运行于 esp_timer 任务:
//  - 用带超时的取锁, 取不到说明有任务正在操作play状态, 本次放弃2s后重试(不阻塞esp_timer任务)。
//  - 二次校验(仍 CLOUD 且 end_sent)是最后防线; 各轮边界均已 disarm, 迟到误触发窗口极窄。
static void drain_wdt_cb(void *arg)
{
    (void)arg;
    bool recovered = false;
    if (xSemaphoreTake(_g.play_mutex, pdMS_TO_TICKS(200)) != pdTRUE) {
        if (_g.drain_wdt) esp_timer_start_once(_g.drain_wdt, 2 * 1000 * 1000);  // 没抢到锁: 2s后重试, 不阻塞esp_timer任务
        return;
    }
    if (_g.play == PLAY_CLOUD && _g.cloud.end_sent) {
        play_ring_reset();
        _g.play = PLAY_IDLE;
        _g.play_started = false;
        _g.cloud.tts_done = false;
        _g.cloud.end_sent = false;
        _g.cloud.parked_get = false;
        _g.cloud.hd_block = false;
        _g.hang.no_ack = 0;        // 与 play_on_tts_end 收尾保持一致
        _g.hang.reported = false;
        recovered = true;
    }
    xSemaphoreGive(_g.play_mutex);
    if (recovered) {
        joyinside_log_err("<CIAS> 云播放收尾超时: 发END后%ds未收0x020d, 判US673播放挂死, 本地强制复位本轮",
                          CLOUD_DRAIN_WDT_US / 1000000);
        set_chat_timer(true);   // 视为本轮已结束, 刷新15s静默窗口, 对话优雅继续
    }
}

static void cias_command_handler(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    if (cmd != BYLE_CODEC_PCM_MIDDLE && cmd != BYLE_CODEC_PLAY_DATA_GET)
        cias_log_frame("RX", cmd, data, len);

    switch (cmd) {
    case BYLE_CODEC_WAKE_UP: {
        // 产测放音期间屏蔽唤醒: 放音(1kHz/静音)回EXIT_WAKE_UP让US673别录音; 回环需保持MIC采集, 忽略唤醒即可。
        if (_g.factory_tone) {
            if (_g.factory_tone != FACTORY_LOOPBACK)
                cias_message_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL);
            break;
        }
        // US673 OTA 进行中: 忽略唤醒, 不连云不播提示音(避免播放帧与OTA数据抢UART), 也不回EXIT_WAKE_UP。
        if (us673_ota_is_running()) {
            joyinside_log_warn("<CIAS> OTA进行中, 忽略唤醒");
            break;
        }
        extern bool get_audio_enable(void);
        if (!get_audio_enable()) {
            // 语音已关闭，直接通知 US673 退出唤醒
            cias_message_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL);
            break;
        }
        joyinside_set_event(JOYINSIDE_WAKEUP_EVENT);
        break;
    }
    case BYLE_CODEC_VAD_START:
        cias_encode_data_reset();
        break;
    case BYLE_CODEC_PCM_MIDDLE: {
        // MIC->SPK 回环: MIC上来的原始PCM写入播放ring, 喇叭GET时读出回放。放最前, 绕过下面门控(纯PCM直通不走云上行)。
        if (_g.factory_tone == FACTORY_LOOPBACK) {
            xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
            play_ring_write(data, len);
            play_serve_get_locked();   // 有待应答的GET则立即回灌
            xSemaphoreGive(_g.play_mutex);
            break;
        }
        if (len > ENCODE_DATA_MAX_LEN) break;
        // 未进入唤醒会话即丢弃上行: 兜底"US673开麦态跨ESP32重启残留"——我方复位而US673未复位时它会持续上传PCM,
        // 照发会致云端无唤醒下自动起对话+回声自激。RX热路径无锁只读单bool(字宽原子)。
        if (!get_chat_status()) break;
        // 单轮/半双工: 用户问完(hd_block)到答复真正播完(0x020d)期间丢弃上行, 使答复不可打断, 也防AI喇叭声被麦回拾自打断。
        // 解除交给真实播放结束(见play_on_tts_end), 不能用ring空判定(US673内部缓冲还在播)。多轮/全双工: hd_block恒假, 维持barge-in。
        // hd_block在play_mutex内写, 此处RX热路径无锁只读单bool(字宽原子): 最坏漏判一帧无害, 换取不在每帧PCM上抢锁。
        if (!multi_dialogue_is_enable() && _g.cloud.hd_block) break;
        encode_packet_t pkt;
        pkt.len = len; memcpy(pkt.data, data, len);
        if (xQueueSend(_g.encode_queue, &pkt, 0) == pdPASS)
            joyinside_cloud_audio_send_start();
        break;
    }
    case BYLE_CODEC_PCM_FINISH:
        joyinside_cloud_audio_send_stop();
        break;
    case BYLE_CODEC_VAD_END:
    case BYLE_CODEC_EXIT_WAKE_UP:
        break;
    case BYLE_CODEC_PLAY_DATA_GET:
        play_on_data_get();
        break;
    case BYLE_CODEC_PLAY_TTS_END:
        play_on_tts_end();
        break;
    case BYLE_CODEC_CIAS_AT_VERSION: {
        bool expected;
        bool book_active;
        xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
        expected = _g.cloud.expected_boot_report;
        book_active = _g.cloud.is_book;
        _g.cloud.expected_boot_report = false;
        if (!expected && book_active) {
            _g.cloud.book_recover_pending = true;
        }
        xSemaphoreGive(_g.play_mutex);
        if (!expected) {
            joyinside_log_warn("<CIAS> US673 中途重新初始化(0x050C)%s",
                               book_active ? ", 有声书等待自愈" : "");
        }
        break;
    }
    case BYLE_CODEC_CIAS_AUDIO_SYS_READY:
        if (_g.audio_ready_sem) xSemaphoreGive(_g.audio_ready_sem);
        break;
    case BYLE_CODEC_CIAS_GET_VERSION:
        // US673版本号响应, 打印ASCII字符串
        if (len > 0) {
            char ver[64] = {0};
            int copy = len < (int)sizeof(ver) - 1 ? len : (int)sizeof(ver) - 1;
            memcpy(ver, data, copy);
            joyinside_log_info("<CIAS> US673 version: %s", ver);
        }
        // 版本响应兼作开机就绪信号(US673从不发0x0601), 放行init的就绪等待。
        if (_g.audio_ready_sem) xSemaphoreGive(_g.audio_ready_sem);
        break;
    default:
        // OTA相关帧(0x05xx)转发给cias_ota模块
        if (cias_ota_owns_frame(cmd)) {
            cias_ota_on_rx_frame(cmd, data, len);
            break;
        }
        break;
    }
}

// ---- 帧解析 ----

// 处理一段接收缓冲。MAGIC/HEADER需逐字节(magic要滑窗resync), DATA整块拷贝(数据是大头, 提速)。
static void cias_frame_feed(const uint8_t *buf, int len)
{
    int i = 0;
    while (i < len) {
        switch (_g.parse.state) {
        case PARSE_STATE_MAGIC:
            _g.parse.buf[_g.parse.index++] = buf[i++];
            if (_g.parse.index == 4) {
                // 线上小端序: A5 A5 5A 5A (= CIAS_STANDARD_MAGIC)。按字节比较避免未对齐32位读取
                static const uint8_t magic_le[4] = {0xA5, 0xA5, 0x5A, 0x5A};
                if (memcmp(_g.parse.buf, magic_le, 4) == 0) {
                    _g.parse.state = PARSE_STATE_HEADER;
                } else {
                    bool found = false;
                    for (int k = 1; k < 4; k++) {
                        if (_g.parse.buf[k] == 0xA5 || _g.parse.buf[k] == 0x5A) {
                            int new_len = 4 - k;
                            memmove(_g.parse.buf, &_g.parse.buf[k], new_len);
                            _g.parse.index = new_len;
                            found = true; break;
                        }
                    }
                    if (!found) {
                        // 失步: 4字节都不含魔术字, 丢弃重新找。仅异常时打印, 正常不触发。
                        //joyinside_log_warn("<CIAS> RX resync drop %02X %02X %02X %02X (state=MAGIC)",
                        //    _g.parse.buf[0], _g.parse.buf[1], _g.parse.buf[2], _g.parse.buf[3]);
                        _g.parse.index = 0;
                    }
                }
            }
            break;
        case PARSE_STATE_HEADER:
            _g.parse.buf[_g.parse.index++] = buf[i++];
            if (_g.parse.index == sizeof(cias_standard_head_t)) {
                memcpy(&_g.parse.header, _g.parse.buf, sizeof(cias_standard_head_t));
                if (_g.parse.header.len > CIAS_MAX_DATA_LEN) {
                    // 头部长度非法(多因失步): 丢弃重新同步。打印cmd/len便于定位。
                    joyinside_log_warn("<CIAS> RX drop bad len=%u cmd=0x%04X (state=HEADER), resync",
                        _g.parse.header.len, _g.parse.header.type);
                    _g.parse.state = PARSE_STATE_MAGIC; _g.parse.index = 0;
                } else if (_g.parse.header.len > 0) {
                    _g.parse.state = PARSE_STATE_DATA;
                } else {
                    cias_command_handler(_g.parse.header.type, NULL, 0);
                    _g.parse.state = PARSE_STATE_MAGIC; _g.parse.index = 0;
                }
            }
            break;
        case PARSE_STATE_DATA: {
            int frame_total = sizeof(cias_standard_head_t) + _g.parse.header.len;
            int need  = frame_total - _g.parse.index;
            int avail = len - i;
            int take  = need < avail ? need : avail;
            memcpy(_g.parse.buf + _g.parse.index, &buf[i], take);
            _g.parse.index += take;
            i += take;
            if (_g.parse.index >= frame_total) {
                uint8_t *data_ptr = _g.parse.buf + sizeof(cias_standard_head_t);
                uint16_t calc = cias_calculate_checksum(data_ptr, _g.parse.header.len);
                if (calc == _g.parse.header.checksum)
                    cias_command_handler(_g.parse.header.type, data_ptr, _g.parse.header.len);
                else
                    // 收到完整帧却校验失败被丢弃: 这是"帧到了却看不见"的关键盲区, 务必打印。
                    joyinside_log_warn("<CIAS> RX drop checksum cmd=0x%04X len=%u calc=0x%04X hdr=0x%04X (state=DATA)",
                        _g.parse.header.type, _g.parse.header.len, calc, _g.parse.header.checksum);
                _g.parse.state = PARSE_STATE_MAGIC; _g.parse.index = 0;
            }
            break;
        }
        }
    }
}

// ---- RX任务 + init/deinit ----

static void cias_uart_rx_task(void *arg)
{
    uint8_t *rx_buf = malloc(CIAS_UART_BUF_SIZE);
    if (!rx_buf) { vTaskDelete(NULL); return; }
    while (_g.running) {
        int len = uart_read_bytes(CIAS_UART_NUM, rx_buf, CIAS_UART_BUF_SIZE, pdMS_TO_TICKS(10));
        if (_bridge_active) {
            // 桥接 US673->PC 方向: UART2收到的裸字节直接写原生USB, 不解析。无字节活动超时即重启退出。
            if (len > 0) {
                usb_serial_jtag_write_bytes(rx_buf, len, pdMS_TO_TICKS(100));
                _bridge_last_us = esp_timer_get_time();
            } else if (esp_timer_get_time() - _bridge_last_us > BRIDGE_IDLE_TIMEOUT_US) {
                esp_restart();
            }
            continue;
        }
        if (len > 0) cias_frame_feed(rx_buf, len);
    }
    free(rx_buf); vTaskDelete(NULL);
}

/* 待机低功耗: 挂起(true)/恢复(false) cias 的 rx + tx 两个任务。待机期 US673 已断电:
 *   rx 每 10ms 空读超时、tx 每 50ms 空等队列超时, 都在把 CPU 从 light sleep 唤醒 → 挂起省电。
 * 唤醒(恢复供电)前 resume, rx 才能接 US673 上报、tx 才能发配置帧。从 app_enter/exit_standby 调用。
 * 挂起时任务阻塞在各自 read/queue(rx 仅握 UART2 rx_mux, 待机期无人再读该口; tx 阻塞在队列不持锁),
 * 不死锁; resume 后自行重入循环。 */
void cias_uart_rx_suspend(bool suspend)
{
    if (suspend) {
        if (_g.rx_task) vTaskSuspend(_g.rx_task);
        if (_g.tx_task) vTaskSuspend(_g.tx_task);
    } else {
        if (_g.tx_task) vTaskResume(_g.tx_task);   // 先恢复 tx: resume 后可能立即有配置帧要发
        if (_g.rx_task) vTaskResume(_g.rx_task);
    }
}

// 释放init分配的所有资源(信号量/队列/缓冲/UART驱动)。init失败和deinit共用。NULL检查+释放后置NULL, 可重复调用。
static void cias_free_resources(void)
{
    if (_g.drain_wdt)        { esp_timer_stop(_g.drain_wdt); esp_timer_delete(_g.drain_wdt); _g.drain_wdt = NULL; }
    if (_g.prompt_done_sem)  { vSemaphoreDelete(_g.prompt_done_sem);  _g.prompt_done_sem = NULL; }
    if (_g.prompt_stop_sem)  { vSemaphoreDelete(_g.prompt_stop_sem);  _g.prompt_stop_sem = NULL; }
    if (_g.prompt_get_sem)   { vSemaphoreDelete(_g.prompt_get_sem);   _g.prompt_get_sem = NULL; }
    if (_g.prompt_queue)     { vQueueDelete(_g.prompt_queue);         _g.prompt_queue = NULL; }
    if (_g.prompt.buf)       { heap_caps_free(_g.prompt.buf);         _g.prompt.buf = NULL; }
    if (_g.play_mutex)       { vSemaphoreDelete(_g.play_mutex);       _g.play_mutex = NULL; }
    if (_g.send_scratch)     { heap_caps_free(_g.send_scratch);       _g.send_scratch = NULL; }
    if (_g.audio_ready_sem)  { vSemaphoreDelete(_g.audio_ready_sem);  _g.audio_ready_sem = NULL; }
    if (_g.tx_queue)         { vQueueDeleteWithCaps(_g.tx_queue);     _g.tx_queue = NULL; }
    if (_g.ring.buf)         { heap_caps_free(_g.ring.buf);           _g.ring.buf = NULL; }
    if (_g.encode_queue)     { vQueueDeleteWithCaps(_g.encode_queue);  _g.encode_queue = NULL; }
    uart_driver_delete(CIAS_UART_NUM);
}

void cias_uart_codec_init(void)
{
    if (_g.running) return;
    memset(&_g, 0, sizeof(_g));

    uart_config_t cfg = {
        .baud_rate = CIAS_UART_BAUD, .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE, .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT,
    };
    // TX buffer=CIAS_UART_BUF_SIZE(异步ISR): cias_uart_tx_task 的 uart_write_bytes 拷进 TX ring 即返回, ISR 后台搬 FIFO,
    //   使单消费任务写不阻塞 → 快速排空 tx_queue、降低队满丢帧概率。(队列已把写移出所有锁; 此处 async 仅为消费者自身不被 FIFO 阻塞)
    if (uart_driver_install(CIAS_UART_NUM, CIAS_UART_BUF_SIZE*2, CIAS_UART_BUF_SIZE, 0, NULL, 0) != ESP_OK ||
        uart_param_config(CIAS_UART_NUM, &cfg) != ESP_OK ||
        uart_set_pin(CIAS_UART_NUM, CIAS_UART_TX_PIN, CIAS_UART_RX_PIN, -1, -1) != ESP_OK) goto fail;

    // encode_queue 存储放 PSRAM(50×260≈13KB): 仅 rx_task/云线程访问, 无 ISR, 省内部RAM。释放须用 vQueueDeleteWithCaps。
    _g.encode_queue = xQueueCreateWithCaps(ENCODE_DATA_QUEUE_LEN, sizeof(encode_packet_t), MALLOC_CAP_SPIRAM);
    _g.ring.buf = heap_caps_malloc(PLAY_RING_BUF_SIZE, MALLOC_CAP_SPIRAM);
    // tx_queue 存储放 PSRAM(8×1058≈8.5KB): 生产者入队、cias_uart_tx_task 单消费者出队, 无 ISR。释放须用 vQueueDeleteWithCaps。
    _g.tx_queue = xQueueCreateWithCaps(CIAS_TX_QUEUE_LEN, sizeof(cias_tx_frame_t), MALLOC_CAP_SPIRAM);
    _g.audio_ready_sem = xSemaphoreCreateBinary();
    _g.send_scratch = heap_caps_malloc(CIAS_MAX_DATA_LEN, MALLOC_CAP_SPIRAM);
    _g.play_mutex = xSemaphoreCreateMutex();
    _g.prompt.buf = heap_caps_malloc(PROMPT_BUF_SIZE, MALLOC_CAP_SPIRAM);
    _g.prompt_queue = xQueueCreate(PROMPT_QUEUE_LEN, PROMPT_PATH_MAX);
    _g.prompt_stop_sem = xSemaphoreCreateBinary();
    _g.prompt_done_sem = xSemaphoreCreateBinary();
    _g.prompt_get_sem = xSemaphoreCreateBinary();
    if (!_g.encode_queue || !_g.ring.buf || !_g.tx_queue ||
        !_g.audio_ready_sem || !_g.send_scratch || !_g.play_mutex ||
        !_g.prompt.buf || !_g.prompt_queue || !_g.prompt_stop_sem ||
        !_g.prompt_done_sem || !_g.prompt_get_sem) goto fail;

    // 云播放收尾看门狗(单次定时器)。非关键: 创建失败则 drain_wdt=NULL, arm/disarm 自动空转, 不影响主流程。
    esp_timer_create_args_t drain_wdt_args = { .callback = drain_wdt_cb, .name = "cias_drain_wdt" };
    esp_timer_create(&drain_wdt_args, &_g.drain_wdt);

    _g.running = true;
    xTaskCreatePinnedToCore(cias_uart_rx_task, "cias_rx", 6144, NULL, 8, &_g.rx_task, 1);
    xTaskCreatePinnedToCoreWithCaps(cias_prompt_task, "cias_prompt", 4096,
            NULL, 6, &_g.prompt_task, tskNO_AFFINITY, MALLOC_CAP_SPIRAM);
    // TX 消费任务: 优先级 9(略高于 rx 的 8)保证发帧及时。必须在下面 config_after_ready 发配置帧之前创建, 否则配置帧入队后无人消费。
    // 栈 4096: 循环内有 cias_tx_frame_t(~1058B)局部, 叠加 cias_log_frame 的 snprintf, 3072 偏薄, 留足余量防栈溢出。
    xTaskCreatePinnedToCore(cias_uart_tx_task, "cias_tx", 4096, NULL, 9, &_g.tx_task, 1);

    joyinside_log_info("<CIAS> init OK (UART2, 1Mbps)");
    // 开机无条件断电重启US673: ESP32单独复位时US673不跟着复位, 若复位落在其唤醒/上行活跃态会被孤立装死(开机无声);
    // 断电重启强制它与ESP32同步冷启动, 是唯一可靠收尾(见 memory: us673-boot-silent-orphaned-wake)。
    cias_us673_power_off();
    vTaskDelay(pdMS_TO_TICKS(100));         // 保证US673彻底掉电
    cias_us673_power_on();
    // US673 从不主动发就绪信号, 走 cias_us673_config_after_ready 轮询探就绪 + 下发编解码配置(与产测退出重启复用)。
    cias_us673_config_after_ready();
    return;

fail:
    joyinside_log_err("<CIAS> init failed");
    _g.running = false;
    cias_free_resources();
}

void cias_uart_codec_deinit(void)
{
    if (!_g.running) return;
    _g.running = false;
    vTaskDelay(pdMS_TO_TICKS(80));   // > tx_task 的 50ms 收码超时: 让 tx_task 观察到 !_g.running 后自行 vTaskDelete 退出
    if (_g.rx_task)     { vTaskDelete(_g.rx_task);     _g.rx_task = NULL; }
    if (_g.prompt_task) { vTaskDeleteWithCaps(_g.prompt_task); _g.prompt_task = NULL; }
    _g.tx_task = NULL;   // tx_task 靠 xQueueReceive 超时 + !_g.running 自退, 此处仅清句柄(按现有 rx/prompt 风格)
    cias_free_resources();
}

#define US673_POWER_PIN  GPIO_NUM_9

static void us673_power_gpio_init(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = 1ULL << US673_POWER_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
}

void cias_us673_power_on(void)
{
    // 在释放电源前武装启动报告窗口，避免 0x050C 早于版本查询到达而被误判为中途重启。
    if (_g.play_mutex) {
        xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
        _g.cloud.expected_boot_report = true;
        xSemaphoreGive(_g.play_mutex);
    }
    // 新固件: US673_POWER_PIN 低=开机 / 高=关机。开机 = 一直拉低并保持。
    gpio_hold_dis(US673_POWER_PIN);         // 释放深睡电平锁存(深睡唤醒重启后 IO9 仍被 latch 在高)
    us673_power_gpio_init();
    gpio_set_level(US673_POWER_PIN, 0);     // 低 = 开机
}

void cias_us673_power_off(void)
{
    // 新固件: 拉高 = 关机；深睡期间用 GPIO hold 维持高电平, 否则引脚失锁可能误开机。
    us673_power_gpio_init();
    gpio_set_level(US673_POWER_PIN, 1);     // 高 = 关机
    gpio_hold_en(US673_POWER_PIN);          // 锁存当前电平(高)
    gpio_deep_sleep_hold_en();              // 深睡期间维持锁存, 保证 IO9 一直是高
}
