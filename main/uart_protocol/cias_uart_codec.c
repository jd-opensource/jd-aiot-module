#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"

#include "cias_uart_codec.h"
#include "cias_ota.h"
#include "joyinside_log.h"
#include "joyinside_event.h"

// ============================================================================
// 本模块: ESP32 经 UART2 与 US673 语音协处理器通信。
//
// 线程模型 (3 个并发上下文 + init):
//   - RX 任务   (cias_uart_rx_task): 收帧解析, 派发到 cias_command_handler。
//   - 提示音任务(cias_prompt_task) : 串行播放本地 mp3 提示音。
//   - 云生产线程(调用方)           : cias_send_play_data / _end / _tts_done /
//                                     _hd_block_* / _play_reset_owner。
//
// 锁模型 (2 互斥锁 + 3 二元信号量) —— 改这个文件前务必读懂这一段:
//
//   tx_mutex   : 只保护 send_buf + UART 写 (cias_message_send 内部)。最内层锁。
//   play_mutex : 保护"播放仲裁"的全部共享状态 —— play / play_started / ring /
//                send_scratch / stat / prompt.{len,read} / cloud.* / hang.*。
//                持锁期间会调 cias_message_send (再取 tx_mutex)。
//                ★ 锁序固定 play_mutex -> tx_mutex, 全局无反向, 不会死锁。
//
//   下面 3 个是"线程间信号"而非数据锁 (binary semaphore, 单纯 give/take 同步):
//   audio_ready_sem : init 握手, US673 回 SYS_READY 时给出。
//   prompt_stop_sem : RX -> 提示音任务, "你发的 0x0217 停止已被确认"。
//   prompt_done_sem : RX -> 提示音任务, "上一个提示音已真正播完", 用于串行播放。
//
// 播放仲裁原则: 提示音优先。提示音播放期间, 云数据只进环形缓冲(当缓存),
// 绝不向 US673 发播放控制命令、也不被拉取; 待提示音播完再续播。
// ============================================================================

// ---- UART配置 ----
#define CIAS_UART_NUM           UART_NUM_2
#define CIAS_UART_TX_PIN        17
#define CIAS_UART_RX_PIN        18
#define CIAS_UART_BAUD          1000000
#define CIAS_UART_BUF_SIZE      2048

#define ENCODE_DATA_QUEUE_LEN   50
// PLAY_RING_BUF_SIZE 定义在 cias_uart_codec.h(缓冲深度唯一数据源)。云以~15倍实时猛灌、
// US673实时播, 差额全缓冲于此; 2MB约可吃下~5-6分钟音频。8MB PSRAM下余量充足。
// 仍被击穿时从tail丢最旧未播数据, US673在下个MP3帧同步处重对齐、干净跳过一小段(有overflow警告兜底)。

// 提示音: 从ESP32 /v分区读取mp3, 经PLAY_DATA链路发给US673播放
#define PROMPT_BUF_SIZE         (32 * 1024)   // 单个提示音mp3最大(现有素材最大约15KB)
#define PROMPT_QUEUE_LEN        4
#define PROMPT_PATH_MAX         96
// 提示音 START 后用"首个 GET"确认 US673 真的开播(GET是它在播的唯一可靠信号)。发了START却在
// 此时长内收不到 GET, 说明 US673 没接受这次播放(在听/被唤醒/忙) → 重发 START 重试; 连续 RETRY
// 次仍无 GET 则放弃, 干净回 IDLE。正常情况下 US673 ~100ms 内就 GET, 确认立即返回, 对happy path零影响。
#define PROMPT_START_GET_WAIT_MS  1200
#define PROMPT_START_RETRY        3
// US673播放通路失联判定: 连续这么多次"发了0x0217/喂完数据却收不到0x020d"即判定US673播放
// 引擎挂死(其唤醒/上行可能仍活, 故不算串口断)。收到任意0x020d即清零。仅告警, 不自动复位。
#define CODEC_HANG_TIMEOUTS     6

// US673编解码类型(init时各设一次): 下行mp3解码 / 上行opus编码
#define CIAS_DEC_TYPE_MP3       0x00000001
#define CIAS_ENC_TYPE_OPUS      0x00100000
#define CIAS_DEC_TYPE_PCM       0x00000100   // AUDIO_CODING_PCM (US673 audio_base.h): 产测放音用

// 产测放音模式(cias_factory_audio)
#define FACTORY_TONE_OFF        0
#define FACTORY_TONE_1KHZ       1
#define FACTORY_TONE_SILENCE    2
#define FACTORY_LOOPBACK        3   // MIC->SPK 回环(纯PCM直通)

// 统一播放状态机: 取代原 play_owner(NONE/CLOUD/PROMPT) 与 prompt_state
// (IDLE/STOPPING/FEEDING/DRAINING) 的隐式交叉积。三个 PROMPT_* 状态连续排列在末尾,
// play_is_prompt() 据此一次判定"是否提示音在占用通道"。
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

    // ── 发送 ── tx_mutex 保护 (最内层锁)
    SemaphoreHandle_t tx_mutex;
    uint8_t send_buf[CIAS_FRAME_BUF_LEN];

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
        bool tts_done;                  // 云答复 TTS 已全部下发(TTS_COMPLETE, 单/多轮都置)
        bool end_sent;                  // 本轮云答复已发 0x020c 收尾帧(避免重复发)
        bool parked_get;                // 欠载时 US673 有一次 GET 在等数据(未应答), 新数据到立刻喂
        bool hd_block;                  // 半双工: 上行抑制中(单轮)。写在锁内; PCM 热路径只读(见注释)
        bool underrun;                  // 欠载中: US673 取数但环形缓冲已空且本轮未下发完(供数跟不上/即将播空), 仅日志
        bool is_book;                   // 本轮 PLAY_CLOUD 是有声书(ESP32从CDN拉流)而非云TTS(云端分段下发)。
                                        // 二者供数节奏不同: 云TTS分段间的短暂缓冲空是正常的(瞬间补齐), 不算欠载;
                                        // 有声书缓冲空=下载真跟不上=会播空。故 underrun 告警只在有声书时打, 避免误报。
        bool book_lead_pending;         // 有声书本轮首块待前置静音帧: set_book(true)置位, 首块写入时消费(见play_data_write)。
                                        // 让解码器起播/断点续播先锁干净静音帧, 吸收编码器delay/ID3, 消除启播一声杂音。
        bool prebuffering;              // 有声书开播预缓冲中: 攒够门槛前扣住US673的GET不供数(见play_serve_get_locked)。
                                        // 开头ring近空就开播时, 一遇网络抖动即欠载卡顿; 先攒一段再放行, 用缓冲盖住抖动。
        bool followup_mic;              // 有声书结束(非唤醒打断)后待"免唤醒开麦": 云端常紧接着起一轮对话(如"已到最新
                                        // 一集, 要不要换一个"), 该对话答复真正播完(0x020d)时发0x0114让US673免KWS录音,
                                        // 用户可直接回话AI的追问, 无需再喊唤醒词。一次性: 触发即清; 唤醒/退出对话/新章开播也清。
    } cloud;
    struct {                            // US673 播放通路失联检测(仅告警)
        int  no_ack;                    // 连续收不到 0x020d 的次数, 收到任意 0x020d 清零
        bool reported;                  // 已报过"挂死"告警(避免刷屏), 收到 0x020d 清零
    } hang;
    esp_timer_handle_t drain_wdt;       // 云态发END后等0x020d的兜底看门狗(单次): 超时判US673播放挂死并本地复位本轮
    int factory_tone;                   // 产测放音: 0=off/1=1kHz/2=静音; 置位期间GET由factory分支生成PCM且屏蔽唤醒
    int factory_phase;                  // 1kHz正弦查表相位(0..15), 跨包连续
    // ══════════════════════════════════════════════════════════════════════

    // ── 提示音 mp3 缓冲 ── play_mutex 保护 len/read; buf 内容由"串行播放+状态"保序(见 prompt_task)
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
} _g;

typedef struct { int len; uint8_t data[ENCODE_DATA_MAX_LEN]; } encode_packet_t;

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
// PC 经ESP32原生USB直连US673跑CIAS OTA: ESP32静音日志, RX任务把UART2字节裸转发到USB, usj任务把
// USB字节裸写UART2, PC直接跑CIAS OTA协议。桥接期无字节活动超此时长即重启退出——烧完US673自重启后
// 静默、或用户中途关工具, 都靠此恢复正常运行。30s 足够覆盖 US673 FINISH 校验/换bank的最坏静默期。
#define BRIDGE_IDLE_TIMEOUT_US  (30 * 1000000)
// PC 在 OTA 收尾后下发的"退出桥接"魔术字(8B): ESP32 转发路径扫到即重启退出。让两端退出同步——
// 否则 US673 升级成功后自重启吐出的 CIAS 裸字节会在 ESP32 退出前泄露给已切回文本模式的 PC(乱码)。
static const uint8_t BRIDGE_EXIT_MAGIC[8] = {0x5E, 0x71, 0x3D, 0xB0, 0x0B, 0xE1, 0x17, 0x99};
static volatile bool _bridge_active = false;
static volatile int64_t _bridge_last_us = 0;
static uint8_t _bridge_exit_match = 0;   // 已连续匹配的魔术字前缀长度(跨多次转发调用保持, split-safe)

static int _bridge_silent_vprintf(const char *fmt, va_list ap) { (void)fmt; (void)ap; return 0; }

void cias_bridge_enter(void)
{
    if (_bridge_active) return;
    // 透传期原生USB是纯CIAS字节流: 任何日志字节混入都会污染PC端帧解析。joyinside_log走自带printf函数指针、
    // IDF的ESP_LOG走vprintf hook, 两条都堵死; 桥接以重启退出, 无需恢复。残留裸printf极少且PC靠magic重同步。
    joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_ERROR + 5);
    esp_log_level_set("*", ESP_LOG_NONE);
    esp_log_set_vprintf(_bridge_silent_vprintf);
    _bridge_last_us = esp_timer_get_time();
    _bridge_active = true;
}

bool cias_bridge_active(void) { return _bridge_active; }

void cias_bridge_forward_to_us673(const uint8_t *data, int len)
{
    if (!_bridge_active || len <= 0) return;
    // 扫描"退出桥接"魔术字(PC在OTA收尾后下发): 命中即重启退出。魔术字一并转给US673无妨(其已在重启/
    // 启动中, CIAS解析器遇非magic自会丢弃)。match状态跨调用保持, 魔术字被拆到两次读也能拼上。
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
    if (_bridge_active) return;   // 透传期UART2专供PC<->US673裸字节, 禁止ESP32自身CIAS帧混入污染烧录流
    int total_len = sizeof(cias_standard_head_t) + len;
    if (total_len > CIAS_FRAME_BUF_LEN) return;

    xSemaphoreTake(_g.tx_mutex, portMAX_DELAY);
    cias_standard_head_t *head = (cias_standard_head_t *)_g.send_buf;
    head->magic     = CIAS_STANDARD_MAGIC;
    head->type      = cmd;
    head->len       = len;
    head->version   = 0x01;
    head->fill_data = type;
    head->checksum  = 0;
    if (len > 0 && buf) {
        memcpy(_g.send_buf + sizeof(cias_standard_head_t), buf, len);
        head->checksum = cias_calculate_checksum(buf, len);
    }
    uart_write_bytes(CIAS_UART_NUM, _g.send_buf, total_len);
    xSemaphoreGive(_g.tx_mutex);

    if (cmd != BYLE_CODEC_PLAY_DATA_RECV)
        cias_log_frame("TX", cmd, buf, len);
}

// ---- 音量设置: 0~100 直接透传给 US673(其数字音量已改为真100档, dB均匀) ----
// US673 SET_AUDIO_VOLUME 的字节被当"音量档位"用, 档数=get_max_sys_vol()。US673侧已把硬件数字音量表
// hw_dig_vol_table 扩为101项(档0~100, dB均匀 -45~0dB)、SYS_MAX_VOL(MAX_DIG_VOL)=100, 故这里1:1透传
// 0~100即可, 每格约0.45dB、听感均匀。(若配的是旧16档US673固件, 发>16会被其clamp到16, 不报错但只到16档。)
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

// US673播放确认(0x020d)超时累计: 达阈值则判定播放引擎挂死, 仅打一条错误日志(不自动复位)。
// 收到任意0x020d时由 play_on_tts_end 清零。计数用play_mutex保护(与RX任务的清零互斥)。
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

// 单轮上行抑制(hd_block)释放守卫: 当播放回到空闲(IDLE)且云答复文本已全部下发(tts_done)时,
// 本轮答复彻底结束 → 解除 hd_block, 让下一轮用户语音的 PCM 能上行。
// 覆盖"答复无音频/纯文本""答复被INTERRUPT收尾""提示音收尾到空闲"等不经过 CLOUD 态 0x020d
// 收尾的路径, 避免 hd_block 永久卡 true 致后续无响应、最终超时退出。须在 play_mutex 内调用。
// 仅在"答复已完成 且 无音频在播"时解除, 绝不会在播放中提前开麦。
static void cloud_try_release_uplink(void)
{
    if (_g.play == PLAY_IDLE && _g.cloud.tts_done && _g.cloud.hd_block) {
        _g.cloud.hd_block = false;
        joyinside_log_info("<CIAS> 单轮MIC恢复 OFF(上行抑制): 答复完成且播放空闲");
    }
}

// ---- 下行mp3播放API ----
// 云播放收尾看门狗: 发出0x020c后启动, 收到0x020d(或被打断/唤醒复位)时停。超时=US673播放引擎挂死,
// 由回调本地强制收尾本轮, 避免 play 永卡 CLOUD 致 chat_timeout 无限续期、永久无响应需断电重启。
// 25s: 只在"已发END、只等US673播空其~40KB内部缓冲(最多约20s)回0x020d"的窗口计时, 远大于正常drain,
// 故只会在真挂死时触发, 绝不切正常尾音(AI正常讲话/长答复期间未发END, 看门狗根本没启动)。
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

// 仲裁原则: 提示音优先。play 处于 PROMPT_* 期间, 云数据只写入环形缓冲(当缓存),
// 绝不向US673发任何播放控制命令, 也不被US673拉取; 待提示音播完再续播。

// ── 唯一的"满足未决GET"出口 ──────────────────────────────────────────────
// US673 的 GET 用一个标志 cloud.parked_get 记录(收到GET即置位, 见play_on_data_get; 这里发出
// 数据/收尾即清位)——把"US673要数据"这件事与 play 状态解耦, GET 不会因为收到时 play 状态不对
// (如刚被唤醒重置成IDLE)而被丢。有未决GET且当前音源(提示音/云环形缓冲)有数据就发RECV并清位;
// 云已下发完且播空则发END收尾; 当前无音源可喂(IDLE/STOP/DRAIN/欠载)则保留标志, 待数据就绪
// (cias_send_play_data写入云数据 / US673下次重试GET落到FEED)再喂。须持 play_mutex 调用。
// 产测放音: 1kHz正弦(16kHz/16bit/单声道, 恰好16样点/周期)一周期查表; 相位跨包连续, 静音填0。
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

// 有声书开播预缓冲门槛: ring 攒够这么多字节才放行供数(见 cloud.prebuffering)。
// 按典型有声书码率约相当于 ~10 秒音频(64kbps≈20s / 128kbps≈10s), 用于盖住开头下载抖动/续传空档。
// 须 < 反压高水位(BOOK_RING_HIGH_WATER=256KB, 见 joyinside_book.c), 否则反压会在攒够前先暂停下载→死等。
// 160KB≈10s@128kbps: 恢复"缓冲10秒"手感。攒够(或已到EOF/短章)才放行, 不设超时上限提前放行——慢网下
//   提前放行会攒不到缓冲、立刻又欠载, 反而更卡; 扣GET期间 US673 侧靠其拉流看门狗(WATCHDOG_MAX_REARM=30
//   ≈30s, 见 us673 byle_uart_codec.c)兜底, 只要下载在推进, 新数据到达即重评估续攒直到攒够放行。
// 想改缓存深度: 边播边攒的"稳态"缓存改 BOOK_RING_HIGH_WATER(joyinside_book.c); 开播/再缓冲前的"起始垫子"
//   改本 CIAS_BOOK_PREBUF_BYTES。二者须满足 PREBUF_BYTES < HIGH_WATER。
#define CIAS_BOOK_PREBUF_BYTES (160 * 1024)

static void play_serve_get_locked(void)
{
    if (!_g.cloud.parked_get) return;
    // 产测放音/回环: 每个GET现场应答一包PCM, US673持续拉取即持续发声; 与云播放通路互斥。
    if (_g.factory_tone == FACTORY_LOOPBACK) {
        // MIC->SPK 回环: 从ring读出MIC回灌的PCM喂喇叭; ring空(MIC欠载)则保留parked_get待数据到再服务。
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
    // US673 固件恒请求 1024 字节(见 byle get_play_data 固定发 dta=0x00000400), 故不解析其请求长度,
    // 一律按单帧上限 CIAS_MAX_DATA_LEN 截断发送。提示音末包不超发由下面 send_len=min(remain,req) 保证。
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
        // 有声书开播预缓冲: 攒够门槛前扣住GET不供数(保留parked_get, 待下一块数据到再评估),
        // 避免开头ring近空就开播、一遇网络抖动即欠载卡顿。攒够、或已到EOF(短章不足门槛)才放行。
        // 云TTS不预缓冲(prebuffering恒false, 分段下发本就是正常节奏)。
        if (_g.cloud.prebuffering) {
            // 攒够门槛(或已到EOF/短章 tts_done)才放行供数; 之前一律扣住GET(保留parked_get, 待新数据到再评估)。
            // 不设"超时上限提前放行": 慢网下提前放行往往一个字节没攒到就放, 立刻又欠载, 反而更卡(实测)。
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
            // 答复已全部下发且已播空 → 用结束帧应答, US673播完内部缓冲回0x020d。
            _g.cloud.end_sent = true;
            send_end = true;
            drain_wdt_arm_locked();   // 已定为发END: 启动等0x020d兜底看门狗
        } else if (!_g.cloud.tts_done && _g.cloud.is_book && !_g.cloud.underrun) {
            // 真·欠载(仅有声书): 环形缓冲已空且本章还没下完 → CDN供流跟不上, US673即将播空。
            // ★重新进入预缓冲: 扣住GET不供数, 直到 ring 重新攒够 CIAS_BOOK_PREBUF_BYTES(~10s)才放行续播。
            // 否则(旧行为)一有一包数据就立刻喂 → 网差时反复"播空→喂一点→又播空", underrun/recover 每秒刷几十次、
            // 听感断断续续。改为"卡了就重新缓冲够再续", 用一次几秒静默换后面一段平顺(与开播预缓冲同门槛, 类似视频重缓冲)。
            _g.cloud.underrun = true;
            _g.cloud.prebuffering = true;
            joyinside_log_warn("<CIAS> 有声书播放池欠载(underrun): 缓冲空且本章未下完, 重新预缓冲 %dKB 再续播",
                               CIAS_BOOK_PREBUF_BYTES / 1024);
        }
        // 否则: 欠载(答复未发完), 保留parked_get, 待cias_send_play_data来新数据再喂。
    }
    // PROMPT_STOP / PROMPT_DRAIN / IDLE: 当前无音源 → 保留parked_get, 不丢, 待数据就绪再喂。

    if (send_len > 0) {
        _g.cloud.parked_get = false;     // 唯一清位①: 已发音频数据
        cias_message_send(BYLE_CODEC_PLAY_DATA_RECV, MP3_FILL, send_len, _g.send_scratch);
    }
    if (send_end) {
        _g.cloud.parked_get = false;     // 唯一清位②: END也算应答了本次GET(US673据此停止重试)
        cias_message_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL);
    }
}

// 下行播放数据写入(见定义): require_book 标记调用方是否为有声书, 供锁内复检 is_book。
static void play_data_write(const uint8_t *data, int len, bool require_book);
static int mp3_frame_len(const uint8_t *h);   // 前向声明(定义在后), 供 book_write_silence_lead 用

// 有声书首块前置静音帧(同 prompt_load_file 原理): 在首个MP3帧前插 N 帧静音, 让 US673 解码器起播/断点续播时
// 先锁定干净静音帧、吸收编码器delay/ID3, 避免把半帧/ID3当音频吐出"启播一声杂音"(error_hex_data=52同族)。
// 帧头复制自本流首帧(自适应任意采样率/码率), 负载全0=静音。必须在 play_mutex 内调用(内部用 play_ring_write)。
// 返回写入 ring 的总字节。找不到帧同步头(如大ID3跨块)则原样写入、不前置。
#define BOOK_SILENCE_FRAMES 3
static int book_write_silence_lead(const uint8_t *data, int len)
{
    int fs = 0;
    while (fs < len - 1 && !(data[fs] == 0xFF && (data[fs + 1] & 0xE0) == 0xE0)) { fs++; }
    if (fs > len - 4) { play_ring_write(data, len); return len; }        // 本块无同步头: 原样写
    int frlen = mp3_frame_len(data + fs);
    if (frlen <= 0 || frlen > 1024) { play_ring_write(data, len); return len; }
    if (fs > 0) { play_ring_write(data, fs); }                            // 首帧前引导字节(ID3/半帧)原样保留
    static uint8_t sil[1024];                                            // play_mutex 内独占, 静态省栈
    memcpy(sil, data + fs, 4);                                           // 帧头 copy 自本流首帧
    memset(sil + 4, 0, frlen - 4);                                       // 负载清零=静音
    for (int i = 0; i < BOOK_SILENCE_FRAMES; i++) { play_ring_write(sil, frlen); }
    play_ring_write(data + fs, len - fs);                                // 首帧起的真实帧数据
    return len + frlen * BOOK_SILENCE_FRAMES;
}

// 有声书专用下行发送: 与云TTS区分开。发之前检查有声书是否仍是当前播放归属(is_book)——唤醒/停播时
// cias_play_reset_owner / cias_play_set_book(false) 会把 is_book 清零, 此后有声书任务哪怕还漏喂几个
// 残留chunk(它停下来有~几十ms延迟), 这里也直接丢弃、不再发给US673。否则残留的"流中间"数据会被US673
// 当新流首帧解码 → error_hex_data=52 杂音(见 docs/us673杂音.txt 定位)。云TTS仍走 cias_send_play_data 不受影响。
// ★is_book 判定必须与 START/ring 写入在同一把 play_mutex 内原子完成(下面 play_data_write 的 require_book):
//   否则"读 is_book==true →(被唤醒抢占, reset_owner 在锁内清 is_book/play_started)→ 见 play_started==false
//   发 NET_PLAY_START + 写残留chunk"这段 TOCTOU 会绕过防线, 自发的 START 还会清掉 US673 的 g_ignore(评审P5)。
void cias_send_book_data(const uint8_t *data, int len)
{
    if (!_g.cloud.is_book) return;   // 快速预判(无锁): 已中止就省去取锁; 真正的原子判定在 play_data_write 内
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
        // 有声书已被唤醒/停播中止(reset_owner/set_book(false) 在锁内清了 is_book): 原子丢弃残留chunk,
        // 不发START、不写ring, 防被US673当新流首帧解码出杂音(评审P5)。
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
    // 新一轮云数据到来却遗留上一轮 end_sent(其0x020d未到且未经打断/退出复位): 视为进入新一轮,
    // 主动解除陈旧收尾看门狗并清收尾标志, 使解除不单依赖 INTERRUPT/0x020d 到达, 防旧看门狗误切新轮。
    // 正常轮内 end_sent 恒为假(仅答复末尾才置真), 故此判定对正常流是空操作, 无回归。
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
        // 有声书本轮首块: 前置静音帧(消除启播/续播一声杂音), 只做一次。
        _g.cloud.book_lead_pending = false;
        _g.stat.in += book_write_silence_lead(data, len);
    } else {
        play_ring_write(data, len);
        _g.stat.in += len;
    }
    // 有未决GET(欠载时US673在等数据): 立刻用刚到的云数据满足它, 让US673接着拉、声音续上。
    play_serve_get_locked();

    xSemaphoreGive(_g.play_mutex);
}

void cias_send_play_data_end(void)
{
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    drain_wdt_disarm();   // 本轮云播放被结束/打断: 停收尾看门狗(幂等)
    // 提示音播放期间, 云会话结束不向US673发命令(避免打断提示音);
    // 缓存的云数据保留, 待提示音播完后续播。
    if (play_is_prompt(_g.play)) {
        _g.play_started = false;
        xSemaphoreGive(_g.play_mutex);
        return;
    }
    joyinside_log_info("<CIAS> play stats: in=%dB out=%dB drops=%d",
        _g.stat.in, _g.stat.out, _g.stat.drops);
    _g.play_started = false;
    // 仅当本轮云播放确在进行(CLOUD)且尚未发过收尾END时才发0x020c, 避免重复END。
    // 重复END场景: play_serve_get_locked 已发过END(end_sent置位), 或0x020d已回使play转IDLE后,
    // 本函数(打断/退出/断连触发)又无条件补发一帧END, 会落到US673新一轮把其TTS_END提前置位、截断新答复。
    bool send_end = (_g.play == PLAY_CLOUD) && !_g.cloud.end_sent;
    if (_g.play == PLAY_CLOUD) {
        _g.play = PLAY_IDLE;
        // 结束/打断本轮云播放: 复位收尾状态, 否则遗留标志(尤其parked_get)会影响下一轮。
        // 多轮打断(INTERRUPT)与退出对话都走此路径; 不清的话, 下一轮答复开头可能被陈旧的
        // "挂起GET"误推一帧、或收尾状态错乱。
        cloud_try_release_uplink();   // 若收尾发生在答复下发完之后, 一并解除单轮上行抑制
        _g.cloud.tts_done = false;
        _g.cloud.end_sent = false;
        _g.cloud.parked_get = false;
    }
    // 在锁内发送: 保证"置IDLE → 发END"原子。否则放锁后提示音任务可能插入抢占
    // (置PROMPT并已发START), END 后到会把刚开始的提示音误停。
    // 锁顺序 play_mutex -> tx_mutex(cias_message_send内部), 全局无反向, 不会死锁。
    if (send_end)
        cias_message_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL);
    xSemaphoreGive(_g.play_mutex);
}

// 向US673下发就绪探针 + 编解码配置。开机 与 产测退出断电重启后 复用, 保证配置一致。
// US673从不主动发0x0601就绪信号, 故轮询GET_VERSION探就绪: 每250ms发一次, 收到响应(0x0516/0x0601任一
// → audio_ready_sem)即判就绪立即继续, 不硬等固定时长; 总上限5s兜底(仍超时则继续下发配置)。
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
    if (!us673_ota_is_running())
        cias_message_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL);
    // 同步唤醒使能状态: US673 (重)启后默认恢复正常唤醒, 若此刻用户处于关麦态需补发抑制,
    // 否则关麦期间 US673 一重启就又能被唤醒打断有声书。
    extern bool get_audio_enable(void);
    cias_set_wake_enable(get_audio_enable());
}

// 产测放音: mode 0=停止(断电重启US673彻底收尾) / 1=播1kHz正弦 / 2=播静音(测底噪) / 3=MIC->SPK回环。
// 放音/回环靠 US673 GET 拉取现场应答PCM(见 play_serve_get_locked 的 factory 分支), 持续到收到停止;
// 放音期间 WAKE_UP 被屏蔽(见 cias_command_handler)。产测态设备不在对话, 与云播放互斥。
void cias_factory_audio(int mode)
{
    if (mode == FACTORY_TONE_OFF) {
        // 停止: 复位本地状态后直接断电重启US673。US673无干净的停止命令(END仅在其解码缓冲恰好为空时
        // 才关解码器, 回环/放音时通常非空 → 解码器卡在PCM态致后续无声), 断电重启是唯一可靠的收尾方式。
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
        // MIC->SPK 回环: MIC也切PCM编码(PCM_MIDDLE携带原始PCM), 发0x0114启动MIC采集(不经KWS唤醒),
        // 发START让喇叭拉取。MIC上来的PCM在PCM_MIDDLE处写入ring, 喇叭GET时从ring读出回放。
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

// 标记本轮下行播放是否为有声书(ESP32从CDN拉流)。有声书任务开播时置1、收尾/中止时置0。
// 仅用于区分"有声书欠载(真会播空,需告警)"与"云TTS分段间瞬时空缓冲(正常,不告警)"。
void cias_play_set_book(bool is_book)
{
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    _g.cloud.is_book = is_book;
    _g.cloud.prebuffering = is_book;   // 有声书: 进入开播预缓冲; 退出有声书态: 清
    _g.cloud.book_lead_pending = is_book;   // 有声书本轮首块前置静音帧(消除启播/续播杂音); 退出态清零
    if (!is_book) _g.cloud.underrun = false;   // 退出有声书: 清欠载日志状态
    if (is_book) _g.cloud.followup_mic = false;   // 新一章正文开播(非对话): 撤销待免唤醒开麦, 免章间误开麦
    xSemaphoreGive(_g.play_mutex);
}

// 有声书结束/停播(非唤醒打断)时 arm: 标记"下一段云对话答复播完后免唤醒开麦"。由 joyinside_book.c
// 的 book_send_stop 调用。真正开麦发生在 play_on_tts_end 的 CLOUD 分支(见那里的 0x0114)。
void cias_arm_book_followup(void)
{
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    _g.cloud.followup_mic = true;
    xSemaphoreGive(_g.play_mutex);
}

// 当前下行播放是否为有声书(ESP32从CDN拉流)。掉线自动重连时据此决定是否清播放缓冲:
// 有声书播放中掉线, book 任务并未停(CDN 独立连接照拉), ring 里还有缓冲够盖住重连间隙,
// 不该清; 云TTS则仍需清(答复已被打断)。
bool cias_play_is_book(void)
{
    return _g.cloud.is_book;
}

// 关麦/开麦: 下发唤醒使能给 US673。en=false → US673 抑制 KWS 唤醒(收到唤醒词也不拆解码器/不录音/不上报),
// 关麦期间当前播放(有声书)不被打断、继续播; en=true 恢复正常唤醒。仅一条控制帧, 无需持 play_mutex。
void cias_set_wake_enable(bool en)
{
    uint8_t v = en ? 1 : 0;
    cias_message_send(BYLE_CODEC_SET_WAKE_ENABLE, DEF_FILL, 1, &v);
}

// 唤醒/打断时复位播放状态: US673收到唤醒即停止当前播放转为聆听, 我方必须同步把 play 归零,
// 并放行可能正卡在"等上一提示音播完(0x020d)"的prompt任务。
// 否则若上一段播放(提示音或云)因被唤醒打断而US673没回0x020d, play会永久卡在非IDLE态
// ——此后云答复音频只会被写入环形缓冲却永不下发(见cias_send_play_data的PROMPT分支),
// 也不再发NET_PLAY_START让US673拉取, 表现为"用着用着彻底没声音, 需断电重启"。
void cias_play_reset_owner(void)
{
    bool waiting_prompt;
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    waiting_prompt   = play_is_prompt(_g.play);
    _g.play          = PLAY_IDLE;
    _g.play_started  = false;
    _g.prompt.len    = 0;
    _g.prompt.read   = 0;
    // 一并清环形缓冲: 复位归属权时若残留旧答复数据, 下一轮云答复会把新数据追加在其后,
    // US673 解码出"上一轮残留+本轮"的拼接音频。当前调用方(唤醒走app_audio_play_reset、
    // 每轮走e_interrupt_func)都已先清ring, 此处折叠进来做纵深防御, 不再依赖调用方记得清。
    play_ring_reset();
    drain_wdt_disarm();   // 唤醒/打断复位: 停云态收尾看门狗(幂等)
    _g.cloud.is_book = false;   // 唤醒即离开有声书态: 清标记, 避免唤醒后新TTS被误判为有声书欠载
    _g.cloud.prebuffering = false;   // 离开有声书态: 清预缓冲, 避免残留门槛扣住后续云TTS的GET
    _g.cloud.underrun = false;
    _g.cloud.followup_mic = false;   // 唤醒打断: US673 已被KWS唤醒在录音, 撤销待免唤醒开麦(免重复发0x0114)
    xSemaphoreGive(_g.play_mutex);
    // prompt任务可能正卡在"等上一提示音0x020d"(最多3s), 放行避免本次唤醒提示音被无谓串行等待。
    if (waiting_prompt) xSemaphoreGive(_g.prompt_done_sem);
    // 也放行可能正卡在"等START后首个GET确认"的prompt任务, 使本次唤醒能及时接管。
    xSemaphoreGive(_g.prompt_get_sem);
}

bool cias_play_is_active(void)
{    // play非IDLE即视为"US673仍在播": 云播放从NET_PLAY_START起置CLOUD, 直到发0x020c
    // 收尾后US673播尽内部缓冲回0x020d才置IDLE——这才覆盖US673真实播放(含其40KB内部缓冲)。
    // 不能只看环形缓冲(ring.used>0): 我方ring排空时US673内部还在播, 否则会提前判定"没在播"
    // 而被chat_timeout切掉尾音(如数到100只播到97)。
    return _g.play != PLAY_IDLE || _g.ring.used > 0;
}

// 下行播放环形缓冲中"已缓存但US673尚未拉取"的字节数。有声书HTTP拉流用它做反压节流:
// HTTP以远超实时的速率下载, 若不加节流会瞬间灌满2MB环形缓冲并从tail丢数据。拉流侧据此
// 在缓冲超阈值时暂停读socket(TCP自然反压), 使内存占用有界、且不丢有声书音频。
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

// 用户问完(ASR_FINAL, 单轮)调用: 进入上行抑制 + 复位本轮云播放收尾状态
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

// 云答复TTS全部下发(TTS_COMPLETE)调用, 单/多轮都需要: 标记可在播空后发0x020c收尾。
void cias_cloud_tts_done(void)
{
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    _g.cloud.tts_done = true;
    // 答复已全部下发。交统一出口 play_serve_get_locked 按 ring 决定: 有挂起GET且 ring 有尾段 → 放行预缓冲
    // 并喂尾段(US673 收到 RECV 即经 codec_dec_cbuf_recv→get_play_data 重启 GET 循环逐帧拉尽, 拉空后 serve 再发END);
    // ring 已空 → 直接发END(US673 播完内部缓冲回0x020d)。
    // ★不能像旧实现只处理 ring.used==0: 欠载/再预缓冲态下 GET 被扣住(parked_get 保留)、ring 仍有尾段却发不出去,
    //   US673 又因 cmd_repeat 过期停发 GET → 只有 serve 能在 tts_done 下放行预缓冲把尾段喂完并最终发END。
    //   否则尾音截断 + book 卡满30s排空等待 + 误报未完播(finish=false, 服务端可能重播/跳章)。见评审H3。
    play_serve_get_locked();
    // 纯文本/无音频答复: 本轮根本不会有播放完成的0x020d来解除上行抑制, 在此(答复已下发完
    // 且无音频在播)直接解除, 否则单轮下 hd_block 卡死致后续无响应。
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
    _g.cloud.followup_mic = false;   // 退出对话: 撤销待免唤醒开麦(书结束后没等到用户接话即超时退出的情形)
    drain_wdt_disarm();   // 退出对话/强制解除: 一并停陈旧收尾看门狗, 防其在下一轮误复位(见评审M1)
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

// URI -> SPIFFS路径并强制.mp3后缀。例: "file://v/d/I_here2.wav" -> "/v/d/I_here2.mp3"
// 返回false表示无法构造合法路径。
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

// 异步触发: 仅把路径投入队列, 不做文件IO, 不阻塞调用线程。
bool cias_play_wav_prompt(const char *uri, cias_wav_prompt_cb_t cb)
{
    (void)cb;  // US673本地播放无回调, 保留参数兼容
    if (!_g.running || !_g.prompt_queue) return false;
    // OTA 进行中不播提示音: 提示音流(0x0217/START/RECV)会与 OTA 数据帧抢占 UART, 干扰固件接收。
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

// 从/v分区把整个mp3读入prompt.buf, 并在第一帧前自动插入几帧静音。成功返回字节数, 失败<=0。
// 为何插静音: 缺Xing/LAME信息帧的mp3, US673流式解码会把编码器延迟(encoder delay)当成
// 真实音频播出来, 造成提示音开头"叠音/发虚"。这里在固件侧统一兜底——静音帧帧头复制自文件
// 自身第一帧(自动适配任意采样率/码率), 负载全0即为静音, 让那段priming落在静音上。
// 这样客户更换任意mp3(无论是否带信息帧)都不会叠音, 无需对文件做任何处理。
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
        // 串行但不误伤打断: 仅当"当前确有提示音在播"时才先等它播完(避免后一个提示音
        // 切掉前一个, 如"我在呢"被s.mp3切掉"呢"); 若当前是云/空闲则不等, 立即抢占,
        // 保证 barge-in 能及时停掉AI。注意必须等到上一个提示音播完才能覆写prompt.buf。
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
        if (_g.play == PLAY_CLOUD) {
            // 云正在播: 丢弃当前云缓冲, 提示音抢占
            play_ring_reset();
            _g.play_started = false;
        }
        // 正常情况下上一个提示音已播完(IDLE或CLOUD); 仍处 PROMPT_* 仅在上一个的play-done
        // 超时时出现, 此时也保留环形缓冲(云缓存)。
        _g.play = PLAY_PROMPT_STOP;
        _g.prompt.len = len;
        _g.prompt.read = 0;
        // 每次播放提示音前都先停止US673当前播放并等待确认, 再START。
        // 即使我方认为空闲, US673解码缓冲可能仍有上一段残留, 不清会和提示音开头叠音。
        // STOP期间收到的0x020d按"停止确认"处理, 不会被误判为播放完成。
        xSemaphoreGive(_g.play_mutex);

        // 按US673原厂建议: 发0x0217中断当前播放, 等0x020d(PLAY_TTS_END)确认停止成功再START
        xSemaphoreTake(_g.prompt_stop_sem, 0);  // 清除可能的陈旧信号
        cias_message_send(BYLE_CODEC_INTERRUPT_TTS_PLAY, DEF_FILL, 0, NULL);
        if (xSemaphoreTake(_g.prompt_stop_sem, pdMS_TO_TICKS(400)) != pdTRUE) {
            // 超时(US673可能确实空闲、无可停止内容): 直接START。迟到的停止确认会落在
            // FEED/DRAIN态按各自规则处理(杂散忽略或当播放完成), 不会卡死。
            play_ack_timeout_bump("prompt stop confirm timeout, start anyway");
        }
        xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
        _g.play = PLAY_PROMPT_FEED;
        xSemaphoreGive(_g.play_mutex);

        // 开启提示音会话, 并用"首个GET"确认US673真的开播(GET是它在播的唯一可靠信号)。
        // 正常下US673~100ms内就GET、确认立即返回; 若发了START却收不到GET(US673在听/被唤醒/忙,
        // 没接受这次播放), 重发START重试; 连续PROMPT_START_RETRY次仍无GET则放弃、干净回IDLE,
        // 避免出现"发了START却零GET、整轮没声音"且不卡死。不阻塞等播完(播完由play_on_tts_end处理)。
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
                _g.play         = PLAY_IDLE;
                _g.play_started = false;
                _g.prompt.len   = 0;
                _g.prompt.read  = 0;
                play_ring_reset();               // US673没拉数据, 清掉缓存安全, 不丢正在播的音频
            }
            xSemaphoreGive(_g.play_mutex);
        }
    }
    vTaskDelete(NULL);
}

// ---- US673命令处理 ----

extern void joyinside_cloud_audio_send_start(void);
extern void joyinside_cloud_audio_send_stop(void);
extern bool multi_dialogue_is_enable(void);
extern bool get_chat_status(void);         // 是否已进入唤醒会话: 未唤醒不上行(挡US673残留开麦)
extern void set_chat_timer(bool value);   // 云播放真正结束时刷新15s静默窗口

// PLAY_DATA_GET (0x020a): US673拉取下行mp3数据。GET负载是4字节请求长度, 但US673固件恒为1024,
// 故这里不再解析(详见 play_serve_get_locked 的契约说明), 统一按 CIAS_MAX_DATA_LEN 截断喂数据。
// 全程持play_mutex, 发送也在锁内: 保证send_scratch不被并发改写(与续喂路径一致)。
static void play_on_data_get(void)
{
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    // ── 唯一置位: 收到GET即记下"US673要数据", 与play状态解耦, 绝不因状态不对而丢GET ──
    _g.cloud.parked_get = true;
    // 收到GET = US673在拉数据 → 提示音启动确认(不依赖play状态, 修"GET落在IDLE被丢"的竞态)。
    xSemaphoreGive(_g.prompt_get_sem);
    // 观察日志: GET 落在 IDLE(我方认为无播放、US673 却来拉数据)——通常是唤醒/打断复位与播放
    // 启动的竞态。现已"记下待喂"而非丢弃; 保留此行用于观察"没声音"类问题是否复发及GET落点。
    // (DRAIN 态的在途 GET 是收尾后的正常重试, 不打印, 免刷屏。)
    if (_g.play == PLAY_IDLE && !_g.factory_tone)
        joyinside_log_warn("<CIAS> RX GET 落在IDLE(已记下待喂, 非丢弃)");
    // 统一出口: 当前音源有数据就喂并清位, 否则保留parked_get待数据就绪再喂。
    play_serve_get_locked();
    xSemaphoreGive(_g.play_mutex);
}

// PLAY_TTS_END (0x020d): 既是"播放完成"也是0x0217的"停止确认", 用 play 状态区分:
//   PROMPT_STOP  → 停止确认, 唤醒prompt任务去START;
//   PROMPT_DRAIN → 提示音真正播完(数据已发完), 续播云缓存或转空闲;
//   PROMPT_FEED  → 数据未发完却收到, 视为杂散, 忽略;
//   CLOUD/IDLE   → 云答复真正播完(0x020c后US673播尽内部缓冲)/或迟到的停止确认。
static void play_on_tts_end(void)
{
    bool stop_confirmed = false;   // 唤醒等待的prompt任务
    bool prompt_done    = false;   // 通知prompt任务可以播下一个
    bool start_cloud    = false;   // 提示音播完后续播云缓存
    bool cloud_done     = false;   // 云答复真正播完 → 刷新15s静默窗口
    bool open_followup_mic = false; // 有声书结束后AI追问答复播完 → 发0x0114免唤醒开麦让用户直接回话

    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    // 收到0x020d即证明US673播放确认通路仍活: 清失联计数与已报标志。
    _g.hang.no_ack = 0;
    _g.hang.reported = false;
    drain_wdt_disarm();   // 已收到0x020d, 停云态收尾看门狗

    switch (_g.play) {
    case PLAY_PROMPT_STOP:
        stop_confirmed = true;   // 陈旧give无害
        break;
    case PLAY_PROMPT_DRAIN:
        // 提示音正常播完: 有缓存的云数据则续播, 否则置空闲
        _g.prompt.len = 0;
        _g.prompt.read = 0;
        prompt_done = true;
        if (_g.ring.used > 0) {
            _g.play = PLAY_CLOUD;
            _g.play_started = true;
            start_cloud = true;
        } else {
            _g.play = PLAY_IDLE;
            _g.play_started = false;
            // 提示音收尾后已无云缓存: 若该轮云答复已下发完(tts_done), 本轮再无音频, 解除上行抑制
            cloud_try_release_uplink();
        }
        break;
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
        // 云答复真正播完(0x020c后US673播尽内部缓冲): 复位收尾状态, 并解除半双工上行抑制,
        // 故AI说完的15s静默窗口内可免唤醒继续来回对话。
        _g.cloud.tts_done = false;
        _g.cloud.end_sent = false;
        _g.cloud.parked_get = false;
        _g.cloud.hd_block = false;
        // 有声书刚结束、云端紧接着起的这轮对话答复(is_book=false, 非书正文)播完 → 免唤醒开麦:
        //   书自然结束这条路 US673 从没被唤醒过(唤醒续听窗早已过期), 15s 窗口内它并不录音, 用户接不上话。
        //   在此发 0x0114 让 US673 免KWS进录音态(复用其KWS唤醒同一条 vad_audio_start 管线, 自带两阶段VAD门控),
        //   使书结束后的追问可直接回话。仅书结束场景 arm(followup_mic), 且必为对话答复(!is_book), 不误触章间续播。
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
    // 有声书结束后AI追问的答复已播完: 免唤醒开麦, 用户可直接回话(无需再喊唤醒词)。
    if (open_followup_mic) {
        cias_message_send(BYLE_CODEC_SET_ENTER_WAKE_UP, DEF_FILL, 0, NULL);
        joyinside_log_info("<CIAS> 有声书结束后AI追问: 免唤醒开麦(0x0114), 用户可直接回话");
    }
    // 云答复真正播完才从此刻起重新计15s静默窗口: TTS_COMPLETE可能远早于实际播完
    // (如数到100), 不能用它计时; 用真实播放结束(0x020d)刷新, 用户才有完整15s接话。
    if (cloud_done) set_chat_timer(true);
}

// 云播放收尾看门狗超时: 发END后 CLOUD_DRAIN_WDT_US 仍未收到0x020d, 判US673播放引擎挂死。
// 本地强制收尾本轮(等效 play_on_tts_end 的 CLOUD 分支): 复位播放状态机、解除半双工上行抑制,
// 并刷新15s静默窗口让对话优雅继续, 而非 play 永卡 CLOUD 致 chat_timeout 无限续期、永久无响应需重启。
// 运行于全局 esp_timer 任务上下文:
//  - 不用 portMAX_DELAY 取 play_mutex(否则某持锁路径的 UART 写偶发变长会阻塞整个 esp_timer 任务,
//    拖累系统所有定时器); 取不到锁说明有任务正在操作play状态, 本次放弃并2s后重试, 真挂死不会漏。
//  - 二次校验(仍 CLOUD 且 end_sent)是最后防线; 各轮边界(hd_block begin/clear、新数据到达、打断/
//    唤醒复位)均已 disarm, 陈旧定时器来源已基本消除, 故迟到误触发窗口极窄。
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
        // 产测放音期间屏蔽唤醒: 放音(1kHz/静音)顺带回EXIT_WAKE_UP让US673别录音;
        // 回环(3)必须保持MIC采集, 不能发EXIT_WAKE_UP(会停MIC), 忽略唤醒即可。
        if (_g.factory_tone) {
            if (_g.factory_tone != FACTORY_LOOPBACK)
                cias_message_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL);
            break;
        }
        // US673 OTA 进行中: 忽略唤醒, 不连云、不播提示音, 避免播放控制帧(0x0217/START/RECV)
        // 与 OTA 数据帧抢占同一条 UART 干扰固件接收。此时也不回 EXIT_WAKE_UP(同样是 UART 流量),
        // 静默丢弃即可; OTA 期间 US673 正常也不应上报唤醒。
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
        // MIC->SPK 回环: 把MIC上来的原始PCM写入播放ring, 喇叭GET时从ring读出回放(见play_serve_get_locked)。
        // 放最前, 绕过下面的"未唤醒不上行"门控与opus长度限制(回环是纯PCM直通, 不走云上行)。
        if (_g.factory_tone == FACTORY_LOOPBACK) {
            xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
            play_ring_write(data, len);
            play_serve_get_locked();   // 有待应答的GET则立即回灌
            xSemaphoreGive(_g.play_mutex);
            break;
        }
        if (len > ENCODE_DATA_MAX_LEN) break;
        // 未进入唤醒会话(chat_status=false)即丢弃上行, 不入队不上云。兜底"US673开麦态跨ESP32
        // 重启残留"等异常: 我方复位而US673未复位时它会持续上传PCM, 若照发会导致云端在无唤醒
        // 下自动起对话+回声自激。此处源头丢弃, 与下方hd_block同为RX热路径无锁只读单bool(字宽原子)。
        if (!get_chat_status()) break;
        // 单轮/半双工: 用户问完(ASR_FINAL置hd_block)到AI答复"真正播完"(US673回0x020d)
        // 期间丢弃上行PCM, 使答复不可被语音打断, 也防止AI喇叭声被麦回拾自我打断。
        // 解除时机交给真实播放结束(见play_on_tts_end), 不能用环形缓冲空判定:
        // US673内部缓冲大、取数远快于实际播放, 缓冲空时声音还在播, 提前解除会漏回声。
        // 多轮/全双工: hd_block恒为假, 不拦截, 维持可打断(barge-in)。
        // hd_block在play_mutex内写, 此处RX热路径无锁只读单个bool(字宽原子): 最坏漏判一帧
        // 无害, 换取不在每帧PCM上抢play_mutex。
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

// 释放init分配的所有资源(信号量/队列/缓冲/UART驱动)。init失败和deinit共用, 避免两处清理逻辑分叉。
// NULL检查 + 释放后置NULL: 可安全重复调用; 任务句柄不在此处理(fail时尚未创建)。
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
    if (_g.tx_mutex)         { vSemaphoreDelete(_g.tx_mutex);         _g.tx_mutex = NULL; }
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
    if (uart_driver_install(CIAS_UART_NUM, CIAS_UART_BUF_SIZE*2, 0, 0, NULL, 0) != ESP_OK ||
        uart_param_config(CIAS_UART_NUM, &cfg) != ESP_OK ||
        uart_set_pin(CIAS_UART_NUM, CIAS_UART_TX_PIN, CIAS_UART_RX_PIN, -1, -1) != ESP_OK) goto fail;

    // encode_queue 存储放 PSRAM(50×260≈13KB): 仅 rx_task/云线程访问, 无 ISR, 可安全外置, 省内部RAM。
    // WithCaps 建的队列必须用 vQueueDeleteWithCaps 释放(见 cias_free_resources)。
    _g.encode_queue = xQueueCreateWithCaps(ENCODE_DATA_QUEUE_LEN, sizeof(encode_packet_t), MALLOC_CAP_SPIRAM);
    _g.ring.buf = heap_caps_malloc(PLAY_RING_BUF_SIZE, MALLOC_CAP_SPIRAM);
    _g.tx_mutex = xSemaphoreCreateMutex();
    _g.audio_ready_sem = xSemaphoreCreateBinary();
    _g.send_scratch = heap_caps_malloc(CIAS_MAX_DATA_LEN, MALLOC_CAP_SPIRAM);
    _g.play_mutex = xSemaphoreCreateMutex();
    _g.prompt.buf = heap_caps_malloc(PROMPT_BUF_SIZE, MALLOC_CAP_SPIRAM);
    _g.prompt_queue = xQueueCreate(PROMPT_QUEUE_LEN, PROMPT_PATH_MAX);
    _g.prompt_stop_sem = xSemaphoreCreateBinary();
    _g.prompt_done_sem = xSemaphoreCreateBinary();
    _g.prompt_get_sem = xSemaphoreCreateBinary();
    if (!_g.encode_queue || !_g.ring.buf || !_g.tx_mutex ||
        !_g.audio_ready_sem || !_g.send_scratch || !_g.play_mutex ||
        !_g.prompt.buf || !_g.prompt_queue || !_g.prompt_stop_sem ||
        !_g.prompt_done_sem || !_g.prompt_get_sem) goto fail;

    // 云播放收尾看门狗(单次定时器)。非关键: 创建失败则 drain_wdt=NULL, arm/disarm 自动空转, 不影响主流程。
    esp_timer_create_args_t drain_wdt_args = { .callback = drain_wdt_cb, .name = "cias_drain_wdt" };
    esp_timer_create(&drain_wdt_args, &_g.drain_wdt);

    _g.running = true;
    xTaskCreatePinnedToCore(cias_uart_rx_task, "cias_rx", 6144, NULL, 8, &_g.rx_task, 1);
    xTaskCreatePinnedToCore(cias_prompt_task, "cias_prompt", 4096, NULL, 6, &_g.prompt_task, tskNO_AFFINITY);

    joyinside_log_info("<CIAS> init OK (UART2, 1Mbps)");
    // 开机无条件断电重启US673: ESP32单独复位(如烧录重启)时US673不跟着复位, 若复位恰好打断其唤醒/ASR上行
    // 等活跃态, US673会被孤立在该态里持续上行、对命令装死(不应答版本查询、不服务播放GET), 表现为开机直接
    // 无声。断电重启强制它与ESP32同步冷启动, 是唯一可靠的收尾(见 cias_factory_audio 注释)。
    cias_us673_power_off();
    vTaskDelay(pdMS_TO_TICKS(100));         // 保证US673彻底掉电
    cias_us673_power_on();
    // US673 从不主动发 SYS_READY(0x0601), 靠轮询 GET_VERSION 探就绪(US673一应答即继续, 不硬等) + 下发
    // MP3解码/OPUS编码 + 复位残留VAD, 统一走 cias_us673_config_after_ready(与产测退出重启复用)。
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
    vTaskDelay(pdMS_TO_TICKS(50));
    if (_g.rx_task)     { vTaskDelete(_g.rx_task);     _g.rx_task = NULL; }
    if (_g.prompt_task) { vTaskDelete(_g.prompt_task); _g.prompt_task = NULL; }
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
