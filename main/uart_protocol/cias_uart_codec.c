#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "driver/uart.h"
#include "driver/gpio.h"

#include "cias_uart_codec.h"
#include "cias_ota.h"
#include "joyinside_log.h"
#include "joyinside_event.h"

// ---- UART配置 ----
#define CIAS_UART_NUM           UART_NUM_2
#define CIAS_UART_TX_PIN        17
#define CIAS_UART_RX_PIN        18
#define CIAS_UART_BAUD          1000000
#define CIAS_UART_BUF_SIZE      2048

#define ENCODE_DATA_QUEUE_LEN   50
#define PLAY_RING_BUF_SIZE      (2 * 1024 * 1024)  // 下行播放环形缓冲(PSRAM)。云以~15倍实时猛灌、
// US673实时播, 差额全缓冲于此; 2MB约可吃下~5-6分钟音频(如"数到450")。8MB PSRAM下余量充足。
// 仍被击穿时从tail丢最旧未播数据, US673在下个MP3帧同步处重对齐、干净跳过一小段(有overflow警告兜底)。

// 提示音: 从ESP32 /v分区读取mp3, 经PLAY_DATA链路发给US673播放
#define PROMPT_BUF_SIZE         (32 * 1024)   // 单个提示音mp3最大(现有素材最大约15KB)
#define PROMPT_QUEUE_LEN        4
#define PROMPT_PATH_MAX         96
// US673播放通路失联判定: 连续这么多次"发了0x0217/喂完数据却收不到0x020d"即判定US673播放
// 引擎挂死(其唤醒/上行可能仍活, 故不算串口断)。收到任意0x020d即清零。仅告警, 不自动复位。
#define CODEC_HANG_TIMEOUTS     6

// US673编解码类型(init时各设一次): 下行mp3解码 / 上行opus编码
#define CIAS_DEC_TYPE_MP3       0x00000001
#define CIAS_ENC_TYPE_OPUS      0x00100000

// 播放通道归属: 提示音优先, 云让位, 云绝不抢占提示音
typedef enum {
    PLAY_OWNER_NONE = 0,
    PLAY_OWNER_CLOUD,
    PLAY_OWNER_PROMPT,
} play_owner_t;

// 提示音播放阶段(仅在play_owner==PROMPT期间有意义, owner非PROMPT时恒为IDLE)
typedef enum {
    PROMPT_IDLE = 0,    // 无提示音活动
    PROMPT_STOPPING,    // 已发0x0217, 等0x020d停止确认后才START
    PROMPT_FEEDING,     // 已START, 正通过PLAY_DATA_GET喂数据
    PROMPT_DRAINING,    // 数据已发完, 等US673播完(0x020d)
} prompt_state_t;

enum { PARSE_STATE_MAGIC = 0, PARSE_STATE_HEADER, PARSE_STATE_DATA };

// ---- 全局状态 ----
static struct {
    bool running;
    bool play_started;                  // 是否已发NET_PLAY_START(控制首轮发送)
    uint8_t frame_buf[CIAS_FRAME_BUF_LEN];
    uint16_t frame_index;
    uint8_t parse_state;
    cias_standard_head_t current_header;
    QueueHandle_t encode_data_queue;
    // 下行mp3播放: PSRAM环形缓冲, US673拉取模式
    uint8_t *play_ring_buf;
    int play_ring_head;                 // 写位置
    int play_ring_tail;                 // 读位置
    int play_ring_used;                 // 已用字节数
    // 播放统计(调试用, 每轮play_started=true时重置)
    int stat_in_bytes, stat_out_bytes, stat_drops;
    TaskHandle_t rx_task_handle;
    SemaphoreHandle_t tx_mutex;
    SemaphoreHandle_t audio_ready_sem;
    uint8_t *play_send_buf;
    uint8_t send_buf[CIAS_FRAME_BUF_LEN];
    // 播放仲裁(提示音 vs 云)
    SemaphoreHandle_t play_mutex;       // 保护play_owner/prompt缓冲/环形缓冲的跨线程访问
    play_owner_t play_owner;
    // 提示音(本地mp3经串口播放)
    uint8_t *prompt_buf;                // PSRAM, 缓存单个提示音mp3
    int prompt_len;                     // 已加载字节数
    int prompt_read;                    // 已发给US673字节数
    prompt_state_t prompt_state;        // 提示音播放阶段(替代原prompt_draining/prompt_starting/stop_confirm_pending)
    SemaphoreHandle_t prompt_stop_sem;  // PLAY_TTS_END确认"停止成功"时给出
    SemaphoreHandle_t prompt_done_sem;  // 提示音播放完成(play-done 0x020d)时给出, 用于串行播放
    QueueHandle_t prompt_queue;         // 提示音请求队列(文件路径)
    TaskHandle_t prompt_task_handle;
    // 半双工(单轮)上行抑制 + 云播放收尾
    bool hd_block;                      // 半双工: 上行抑制中(单轮)
    bool cloud_tts_done;                // 云答复TTS已全部下发(TTS_COMPLETE, 单/多轮都置)
    bool cloud_end_sent;                // 本轮云答复已发0x020c收尾帧(避免重复发)
    bool cloud_get_pending;             // 欠载时US673有一次GET在等数据(未应答), 新数据到立刻喂
    int  cloud_pending_req;             // 该挂起GET请求的字节数(应答时不超发, 见US673请求长度坑)
    // US673播放通路失联检测(仅告警)
    int  codec_no_ack;                  // 连续收不到0x020d的次数, 收到任意0x020d清零
    bool codec_hang_reported;           // 已报过"挂死"告警(避免刷屏), 收到0x020d清零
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

// ---- CIAS帧发送 ----

void cias_message_send(uint16_t cmd, cias_fill_type_t type, int len, const uint8_t *buf)
{
    if (!_g.running) return;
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

// ---- 音量设置: 0~100映射到US673 0~15 ----

#define US673_VOLUME_MAX        15
#define US673_VOLUME_INPUT_MAX  100

void cias_set_volume(uint8_t volume_100)
{
    if (volume_100 > US673_VOLUME_INPUT_MAX) {
        joyinside_log_warn("cias_set_volume: invalid volume %d, max %d", volume_100, US673_VOLUME_INPUT_MAX);
        return;
    }
    uint8_t v = (uint8_t)((volume_100 * US673_VOLUME_MAX) / US673_VOLUME_INPUT_MAX);
    cias_message_send(BYLE_CODEC_SET_AUDIO_VOLUME, DEF_FILL, 1, &v);
}

// ---- Ring buffer辅助 ----

static void play_ring_reset(void)
{
    _g.play_ring_head = 0;
    _g.play_ring_tail = 0;
    _g.play_ring_used = 0;
}

// 向ring buf写入len字节, 空间不足时丢弃旧数据
static void play_ring_write(const uint8_t *data, int len)
{
    if (_g.play_ring_used + len > PLAY_RING_BUF_SIZE) {
        int discard = _g.play_ring_used + len - PLAY_RING_BUF_SIZE;
        _g.play_ring_tail = (_g.play_ring_tail + discard) % PLAY_RING_BUF_SIZE;
        _g.play_ring_used -= discard;
        _g.stat_drops++;
        joyinside_log_warn("<CIAS> play ring overflow, discard %dB", discard);
    }
    int first = PLAY_RING_BUF_SIZE - _g.play_ring_head;
    if (first >= len) {
        memcpy(_g.play_ring_buf + _g.play_ring_head, data, len);
    } else {
        memcpy(_g.play_ring_buf + _g.play_ring_head, data, first);
        memcpy(_g.play_ring_buf, data + first, len - first);
    }
    _g.play_ring_head = (_g.play_ring_head + len) % PLAY_RING_BUF_SIZE;
    _g.play_ring_used += len;
}

// 从ring buf读取最多max_len字节到buf, 返回实际读取长度
static int play_ring_read(uint8_t *buf, int max_len)
{
    if (_g.play_ring_used == 0) return 0;
    int read_len = _g.play_ring_used > max_len ? max_len : _g.play_ring_used;
    int first = PLAY_RING_BUF_SIZE - _g.play_ring_tail;
    if (first >= read_len) {
        memcpy(buf, _g.play_ring_buf + _g.play_ring_tail, read_len);
    } else {
        memcpy(buf, _g.play_ring_buf + _g.play_ring_tail, first);
        memcpy(buf + first, _g.play_ring_buf, read_len - first);
    }
    _g.play_ring_tail = (_g.play_ring_tail + read_len) % PLAY_RING_BUF_SIZE;
    _g.play_ring_used -= read_len;
    return read_len;
}

// ---- 下行mp3播放API ----
// 仲裁原则: 提示音优先。owner==PROMPT期间, 云数据只写入环形缓冲(当缓存),
// 绝不向US673发任何播放控制命令, 也不被US673拉取; 待提示音播完再续播。

void cias_send_play_data(const uint8_t *data, int len)
{
    if (!_g.play_ring_buf || len <= 0 || len > PLAY_DATA_MAX_LEN) return;

    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);

    if (_g.play_owner == PLAY_OWNER_PROMPT) {
        // 提示音正在播: 云数据缓存到环形缓冲, 不发START、不被拉取
        play_ring_write(data, len);
        _g.stat_in_bytes += len;
        xSemaphoreGive(_g.play_mutex);
        return;
    }

    _g.play_owner = PLAY_OWNER_CLOUD;
    if (!_g.play_started) {
        _g.play_started = true;
        _g.stat_in_bytes = _g.stat_out_bytes = _g.stat_drops = 0;
        cias_message_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
    }
    play_ring_write(data, len);
    _g.stat_in_bytes += len;

    // 有被挂起的GET在等数据(欠载时记下的): 立刻读出应答, 让US673接着拉、声音续上。
    // US673是1对1请求: 挂起期间不会再来GET, 故此处独占play_send_buf, 无竞争。
    if (_g.cloud_get_pending) {
        int req = _g.cloud_pending_req > 0 ? _g.cloud_pending_req : CIAS_MAX_DATA_LEN;
        int n = play_ring_read(_g.play_send_buf, req);
        if (n > 0) {
            _g.cloud_get_pending = false;
            _g.stat_out_bytes += n;
            cias_message_send(BYLE_CODEC_PLAY_DATA_RECV, MP3_FILL, n, _g.play_send_buf);
        }
    }

    xSemaphoreGive(_g.play_mutex);
}

void cias_send_play_data_end(void)
{
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    // 提示音播放期间, 云会话结束不向US673发命令(避免打断提示音);
    // 缓存的云数据保留, 待提示音播完后续播。
    if (_g.play_owner == PLAY_OWNER_PROMPT) {
        _g.play_started = false;
        xSemaphoreGive(_g.play_mutex);
        return;
    }
    joyinside_log_info("<CIAS> play stats: in=%dB out=%dB drops=%d",
        _g.stat_in_bytes, _g.stat_out_bytes, _g.stat_drops);
    _g.play_started = false;
    if (_g.play_owner == PLAY_OWNER_CLOUD) {
        _g.play_owner = PLAY_OWNER_NONE;
        // 结束/打断本轮云播放: 复位收尾状态, 否则遗留标志(尤其cloud_get_pending)会影响下一轮。
        // 多轮打断(INTERRUPT)与退出对话都走此路径; 不清的话, 下一轮答复开头可能被陈旧的
        // "挂起GET"误推一帧、或收尾状态错乱。
        _g.cloud_tts_done = false;
        _g.cloud_end_sent = false;
        _g.cloud_get_pending = false;
    }
    cias_message_send(BYLE_CODEC_NET_PLAY_STOP, DEF_FILL, 0, NULL);
    cias_message_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL);
    // 在锁内发送: 保证"置NONE → 发STOP"原子。否则放锁后提示音任务可能插入抢占
    // (置PROMPT并已发START), 这两条命令后到会把刚开始的提示音误停。
    // 锁顺序 play_mutex -> tx_mutex(cias_message_send内部), 全局无反向, 不会死锁。
    cias_message_send(BYLE_CODEC_NET_PLAY_STOP, DEF_FILL, 0, NULL);
    cias_message_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL);
    xSemaphoreGive(_g.play_mutex);
}

void cias_play_data_reset(void)
{
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    play_ring_reset();
    xSemaphoreGive(_g.play_mutex);
}

// 唤醒/打断时复位播放归属权: US673收到唤醒即停止当前播放转为聆听, 我方必须同步把
// play_owner/prompt_state归零, 并放行可能正卡在"等上一提示音播完(0x020d)"的prompt任务。
// 否则若上一段播放(提示音或云)因被唤醒打断而US673没回0x020d, play_owner会永久卡在非NONE态
// ——此后云答复音频只会被写入环形缓冲却永不下发(见cias_send_play_data的owner==PROMPT分支),
// 也不再发NET_PLAY_START让US673拉取, 表现为"用着用着彻底没声音, 需断电重启"。
void cias_play_reset_owner(void)
{
    bool waiting_prompt;
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    waiting_prompt  = (_g.play_owner == PLAY_OWNER_PROMPT);
    _g.play_owner   = PLAY_OWNER_NONE;
    _g.play_started = false;
    _g.prompt_state = PROMPT_IDLE;
    _g.prompt_len   = 0;
    _g.prompt_read  = 0;
    xSemaphoreGive(_g.play_mutex);
    // prompt任务可能正卡在"等上一提示音0x020d"(最多3s), 放行避免本次唤醒提示音被无谓串行等待。
    if (waiting_prompt) xSemaphoreGive(_g.prompt_done_sem);
}

// US673播放确认(0x020d)超时累计: 达阈值则判定播放引擎挂死, 仅打一条错误日志(不自动复位)。
// 收到任意0x020d时由PLAY_TTS_END处理清零。计数用play_mutex保护(与RX任务的清零互斥)。
static void codec_ack_timeout_bump(const char *what)
{
    int n;
    bool report = false;
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    n = ++_g.codec_no_ack;
    if (n >= CODEC_HANG_TIMEOUTS && !_g.codec_hang_reported) {
        _g.codec_hang_reported = true;
        report = true;
    }
    xSemaphoreGive(_g.play_mutex);
    joyinside_log_warn("<CIAS> %s (no-ack=%d)", what, n);
    if (report)
        joyinside_log_err("<CIAS> US673 play engine unresponsive: %d consecutive play-acks (0x020d) lost, presumed hung; uplink/wake may still work, needs reset to recover",
                          CODEC_HANG_TIMEOUTS);
}

bool cias_play_is_active(void)
{
    // owner非NONE即视为"US673仍在播": 云播放从NET_PLAY_START起owner=CLOUD, 直到发0x020c
    // 收尾后US673播尽内部缓冲回0x020d才置NONE——这才覆盖US673真实播放(含其40KB内部缓冲)。
    // 不能只看环形缓冲(ring_used>0): 我方ring排空时US673内部还在播, 否则会提前判定"没在播"
    // 而被chat_timeout切掉尾音(如数到100只播到97)。
    return _g.play_owner != PLAY_OWNER_NONE || _g.play_ring_used > 0;
}

// 半双工(单轮)上行抑制 + 云播放收尾控制 ----
// 用户问完(ASR_FINAL, 单轮)调用: 进入上行抑制 + 复位本轮云播放收尾状态
void cias_hd_block_begin(void)
{
    _g.hd_block = true;
    _g.cloud_tts_done = false;
    _g.cloud_end_sent = false;
    _g.cloud_get_pending = false;
}
// 云答复TTS全部下发(TTS_COMPLETE)调用, 单/多轮都需要: 标记可在播空后发0x020c收尾。
void cias_cloud_tts_done(void)
{
    bool finalize = false;
    xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
    _g.cloud_tts_done = true;
    // 若恰有挂起的GET且已无数据可喂: 此即真正结束, 用0x020c应答这次GET(否则US673会一直等),
    // US673播完内部缓冲回0x020d收尾。
    if (_g.cloud_get_pending && _g.play_ring_used == 0 && !_g.cloud_end_sent) {
        _g.cloud_get_pending = false;
        _g.cloud_end_sent = true;
        finalize = true;
    }
    xSemaphoreGive(_g.play_mutex);
    if (finalize) cias_message_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL);
}
// 强制解除(唤醒/退出对话时): 立即恢复上行 + 放弃本轮云播放收尾状态
void cias_hd_block_clear(void)
{
    _g.hd_block = false;
    _g.cloud_tts_done = false;
    _g.cloud_end_sent = false;
    _g.cloud_get_pending = false;
}

// ---- 上行opus编码API ----

int cias_recv_encode_data(uint8_t *buf, int buf_len, int timeout_ms)
{
    encode_packet_t pkt;
    if (xQueueReceive(_g.encode_data_queue, &pkt, pdMS_TO_TICKS(timeout_ms)) != pdPASS) return 0;
    int copy_len = pkt.len > buf_len ? buf_len : pkt.len;
    memcpy(buf, pkt.data, copy_len);
    return copy_len;
}

void cias_encode_data_reset(void)
{
    if (!_g.encode_data_queue) return;
    encode_packet_t pkt;
    while (xQueueReceive(_g.encode_data_queue, &pkt, 0) == pdPASS);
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

// 从/v分区把整个mp3读入prompt_buf, 并在第一帧前自动插入几帧静音。成功返回字节数, 失败<=0。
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
    int flen = fread(_g.prompt_buf, 1, PROMPT_BUF_SIZE, fp);
    fclose(fp);
    if (flen <= 0) return -1;
    if (flen >= PROMPT_BUF_SIZE)
        joyinside_log_warn("<CIAS> prompt %s >= %dB, truncated", path, PROMPT_BUF_SIZE);

    // 定位第一个MP3帧同步头
    int fs = 0;
    while (fs < flen - 1 && !(_g.prompt_buf[fs] == 0xFF && (_g.prompt_buf[fs + 1] & 0xE0) == 0xE0))
        fs++;
    int frlen = (fs <= flen - 4) ? mp3_frame_len(_g.prompt_buf + fs) : 0;
    if (frlen <= 0) return flen;   // 解析不出帧则原样返回, 不前置静音

    int sil = frlen * PROMPT_SILENCE_FRAMES;
    if (flen + sil > PROMPT_BUF_SIZE) return flen;   // 放不下(极少见)则不前置

    uint8_t hdr[4];
    memcpy(hdr, _g.prompt_buf + fs, 4);
    memmove(_g.prompt_buf + fs + sil, _g.prompt_buf + fs, flen - fs);   // 帧数据后移
    for (int i = 0; i < PROMPT_SILENCE_FRAMES; i++) {                   // 前置N帧静音
        uint8_t *f = _g.prompt_buf + fs + i * frlen;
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
        // 保证 barge-in 能及时停掉AI。注意必须等到上一个提示音播完才能覆写prompt_buf。
        xSemaphoreTake(_g.prompt_done_sem, 0);   // 清除陈旧信号
        xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
        bool busy = (_g.play_owner == PLAY_OWNER_PROMPT);
        xSemaphoreGive(_g.play_mutex);
        if (busy && xSemaphoreTake(_g.prompt_done_sem, pdMS_TO_TICKS(3000)) != pdTRUE)
            codec_ack_timeout_bump("prev prompt play-done timeout");

        int len = prompt_load_file(path);
        if (len <= 0) continue;  // 文件不存在/读失败: 不改变当前播放, 优雅跳过

        joyinside_log_info("<CIAS> prompt play: %s (%dB)", path, len);

        xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
        play_owner_t prev_owner = _g.play_owner;
        if (prev_owner == PLAY_OWNER_CLOUD) {
            // 云正在播: 丢弃当前云缓冲, 提示音抢占
            play_ring_reset();
            _g.play_started = false;
        }
        // 正常情况下上一个提示音已播完(owner为NONE或CLOUD); owner==PROMPT仅在
        // 上一个的play-done超时时出现, 此时也保留环形缓冲(云缓存)
        _g.play_owner = PLAY_OWNER_PROMPT;
        _g.prompt_len = len;
        _g.prompt_read = 0;
        // 每次播放提示音前都先停止US673当前播放并等待确认, 再START。
        // 即使我方认为空闲, US673解码缓冲可能仍有上一段残留, 不清会和提示音开头叠音。
        // STOPPING期间收到的0x020d按"停止确认"处理, 不会被误判为播放完成。
        _g.prompt_state = PROMPT_STOPPING;
        xSemaphoreGive(_g.play_mutex);

        // 按US673原厂建议: 发0x0217中断当前播放, 等0x020d(PLAY_TTS_END)确认停止成功再START
        xSemaphoreTake(_g.prompt_stop_sem, 0);  // 清除可能的陈旧信号
        cias_message_send(BYLE_CODEC_INTERRUPT_TTS_PLAY, DEF_FILL, 0, NULL);
        if (xSemaphoreTake(_g.prompt_stop_sem, pdMS_TO_TICKS(400)) != pdTRUE) {
            // 超时(US673可能确实空闲、无可停止内容): 直接START。迟到的停止确认会落在
            // FEEDING/DRAINING态按各自规则处理(杂散忽略或当播放完成), 不会卡死。
            codec_ack_timeout_bump("prompt stop confirm timeout, start anyway");
        }
        xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
        _g.prompt_state = PROMPT_FEEDING;
        xSemaphoreGive(_g.play_mutex);

        // 开启提示音会话; US673随后通过PLAY_DATA_GET拉取。
        // 不在此阻塞等待播完——下一个提示音在循环开头按owner判断是否需要等,
        // 这样"提示音抢占云"立即生效, 只有"提示音接提示音"才串行等待。
        cias_message_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
    }
    vTaskDelete(NULL);
}

// ---- US673命令处理 ----

extern void joyinside_cloud_audio_send_start(void);
extern void joyinside_cloud_audio_send_stop(void);
extern bool multi_dialogue_is_enable(void);
extern void set_chat_timer(bool value);   // 云播放真正结束时刷新15s静默窗口

static void cias_command_handler(uint16_t cmd, const uint8_t *data, uint16_t len)
{
    if (cmd != BYLE_CODEC_PCM_MIDDLE && cmd != BYLE_CODEC_PLAY_DATA_GET)
        cias_log_frame("RX", cmd, data, len);

    switch (cmd) {
    case BYLE_CODEC_WAKE_UP: {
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
        if (len > ENCODE_DATA_MAX_LEN) break;
        // 单轮/半双工: 用户问完(ASR_FINAL置hd_block)到AI答复"真正播完"(US673回0x020d)
        // 期间丢弃上行PCM, 使答复不可被语音打断, 也防止AI喇叭声被麦回拾自我打断。
        // 解除时机交给真实播放结束(见PLAY_DATA_GET收尾+0x020d), 不能用环形缓冲空判定:
        // US673内部缓冲大、取数远快于实际播放, 缓冲空时声音还在播, 提前解除会漏回声。
        // 多轮/全双工: hd_block恒为假, 不拦截, 维持可打断(barge-in)。
        if (!multi_dialogue_is_enable() && _g.hd_block) break;
        encode_packet_t pkt;
        pkt.len = len; memcpy(pkt.data, data, len);
        if (xQueueSend(_g.encode_data_queue, &pkt, 0) == pdPASS)
            joyinside_cloud_audio_send_start();
        break;
    }
    case BYLE_CODEC_PCM_FINISH:
        joyinside_cloud_audio_send_stop();
        break;
    case BYLE_CODEC_VAD_END:
    case BYLE_CODEC_EXIT_WAKE_UP:
        break;
    case BYLE_CODEC_PLAY_DATA_GET: {
        int send_len = 0;
        bool prompt_end = false;
        bool cloud_end = false;
        // US673在GET里带4字节请求长度(小端): 它本次想要多少数据。
        // 之前忽略此值、固定发≤1024; 提示音(prompt_buf始终≥1024)会每包超发US673所需,
        // 多出的字节被US673当额外片段解码, 造成开头叠音/发虚。这里按请求长度上限发送。
        int req = CIAS_MAX_DATA_LEN;
        if (data && len >= 4) {
            uint32_t r = data[0] | (data[1] << 8) | (data[2] << 16) | ((uint32_t)data[3] << 24);
            if (r > 0 && r < (uint32_t)CIAS_MAX_DATA_LEN) req = (int)r;
        }
        xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
        if (_g.play_owner == PLAY_OWNER_PROMPT) {
            // 仅FEEDING态喂数据: STOPPING(等停止确认)和DRAINING(已发完)都不喂
            if (_g.prompt_state == PROMPT_FEEDING) {
                int remain = _g.prompt_len - _g.prompt_read;
                if (remain > 0) {
                    send_len = remain > req ? req : remain;
                    memcpy(_g.play_send_buf, _g.prompt_buf + _g.prompt_read, send_len);
                    _g.prompt_read += send_len;
                    if (_g.prompt_read >= _g.prompt_len) {
                        _g.prompt_state = PROMPT_DRAINING;
                        prompt_end = true;  // 末包已发, 随后通知US673数据结束
                    }
                }
            }
        } else {
            // 云(或空闲): 从环形缓冲喂(同样按请求长度上限)
            send_len = play_ring_read(_g.play_send_buf, req);
            if (send_len > 0) {
                _g.stat_out_bytes += send_len;
            } else if (_g.play_owner == PLAY_OWNER_CLOUD) {
                // 环形缓冲取空(欠载)。US673是1对1请求: 这次GET不应答它就一直等、不发下一次GET。
                if (!_g.cloud_tts_done) {
                    // 答复尚未发完(分段合成间隙): 不应答、不回空包, 仅记下这次GET及请求长度;
                    // 待新数据到达(cias_send_play_data)立刻喂给它, 声音随即续上。
                    _g.cloud_get_pending = true;
                    _g.cloud_pending_req = req;
                } else if (!_g.cloud_end_sent) {
                    // 答复已全部下发且已播空 → 用结束帧应答这次GET, US673播完内部缓冲回0x020d。
                    cloud_end = true;
                    _g.cloud_end_sent = true;
                }
            }
        }
        // 在锁内发送: 保证play_send_buf不被并发改写(与cias_send_play_data续喂路径一致, 不再依赖
        // "US673严格1对1所以不会并发"这一脆弱前提)。锁序 play_mutex -> tx_mutex(cias_message_send
        // 内部), 全局无反向, 不会死锁。
        if (send_len > 0)
            cias_message_send(BYLE_CODEC_PLAY_DATA_RECV, MP3_FILL, send_len, _g.play_send_buf);
        if (prompt_end || cloud_end)
            cias_message_send(BYLE_CODEC_PLAY_DATA_END, DEF_FILL, 0, NULL);
        xSemaphoreGive(_g.play_mutex);
        break;
    }
    case BYLE_CODEC_PLAY_TTS_END: {
        // 0x020d既是"播放完成"也是0x0217的"停止确认", 用prompt_state区分:
        // STOPPING态收到的当停止确认(唤醒prompt任务去START); DRAINING态(数据已发完)
        // 才是真正的播放完成; FEEDING态(数据未发完)收到视为杂散, 忽略。
        bool start_cloud = false;
        bool stop_confirmed = false;
        bool prompt_done = false;
        bool cloud_done = false;
        xSemaphoreTake(_g.play_mutex, portMAX_DELAY);
        // 收到0x020d即证明US673播放确认通路仍活: 清失联计数与已报标志。
        _g.codec_no_ack = 0;
        _g.codec_hang_reported = false;
        if (_g.prompt_state == PROMPT_STOPPING) {
            stop_confirmed = true;  // 唤醒等待的prompt任务(陈旧give无害)
        } else if (_g.prompt_state == PROMPT_DRAINING) {
            // 提示音正常播完: 有缓存的云数据则续播, 否则置空闲
            _g.prompt_len = 0;
            _g.prompt_read = 0;
            _g.prompt_state = PROMPT_IDLE;
            prompt_done = true;  // 通知prompt任务可以播下一个了
            if (_g.play_ring_used > 0) {
                _g.play_owner = PLAY_OWNER_CLOUD;
                _g.play_started = true;
                start_cloud = true;
            } else {
                _g.play_owner = PLAY_OWNER_NONE;
                _g.play_started = false;
            }
        } else if (_g.play_owner == PLAY_OWNER_PROMPT) {
            // FEEDING但数据尚未发完却收到结束, 视为杂散事件, 忽略
        } else {
            if (_g.play_owner == PLAY_OWNER_CLOUD) cloud_done = true;  // 云答复真正播完
            _g.play_started = false;
            play_ring_reset();
            _g.play_owner = PLAY_OWNER_NONE;
            // 云答复真正播完(0x020c后US673播尽内部缓冲): 复位收尾状态, 并解除半双工上行抑制,
            // 故AI说完的15s静默窗口内可免唤醒继续来回对话。
            _g.cloud_tts_done = false;
            _g.cloud_end_sent = false;
            _g.cloud_get_pending = false;
            _g.hd_block = false;
        }
        xSemaphoreGive(_g.play_mutex);

        if (stop_confirmed) xSemaphoreGive(_g.prompt_stop_sem);
        if (prompt_done) xSemaphoreGive(_g.prompt_done_sem);
        if (start_cloud)
            cias_message_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL);
        // 云答复真正播完才从此刻起重新计15s静默窗口: TTS_COMPLETE可能远早于实际播完
        // (如数到100), 不能用它计时; 用真实播放结束(0x020d)刷新, 用户才有完整15s接话。
        if (cloud_done) set_chat_timer(true);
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
        switch (_g.parse_state) {
        case PARSE_STATE_MAGIC:
            _g.frame_buf[_g.frame_index++] = buf[i++];
            if (_g.frame_index == 4) {
                // 线上小端序: A5 A5 5A 5A (= CIAS_STANDARD_MAGIC)。按字节比较避免未对齐32位读取
                static const uint8_t magic_le[4] = {0xA5, 0xA5, 0x5A, 0x5A};
                if (memcmp(_g.frame_buf, magic_le, 4) == 0) {
                    _g.parse_state = PARSE_STATE_HEADER;
                } else {
                    bool found = false;
                    for (int k = 1; k < 4; k++) {
                        if (_g.frame_buf[k] == 0xA5 || _g.frame_buf[k] == 0x5A) {
                            int new_len = 4 - k;
                            memmove(_g.frame_buf, &_g.frame_buf[k], new_len);
                            _g.frame_index = new_len;
                            found = true; break;
                        }
                    }
                    if (!found) {
                        // 失步: 4字节都不含魔术字, 丢弃重新找。仅异常时打印, 正常不触发。
                        joyinside_log_warn("<CIAS> RX resync drop %02X %02X %02X %02X (state=MAGIC)",
                            _g.frame_buf[0], _g.frame_buf[1], _g.frame_buf[2], _g.frame_buf[3]);
                        _g.frame_index = 0;
                    }
                }
            }
            break;
        case PARSE_STATE_HEADER:
            _g.frame_buf[_g.frame_index++] = buf[i++];
            if (_g.frame_index == sizeof(cias_standard_head_t)) {
                memcpy(&_g.current_header, _g.frame_buf, sizeof(cias_standard_head_t));
                if (_g.current_header.len > CIAS_MAX_DATA_LEN) {
                    // 头部长度非法(多因失步): 丢弃重新同步。打印cmd/len便于定位。
                    joyinside_log_warn("<CIAS> RX drop bad len=%u cmd=0x%04X (state=HEADER), resync",
                        _g.current_header.len, _g.current_header.type);
                    _g.parse_state = PARSE_STATE_MAGIC; _g.frame_index = 0;   // 非法长度, 丢弃重新同步
                } else if (_g.current_header.len > 0) {
                    _g.parse_state = PARSE_STATE_DATA;
                } else {
                    cias_command_handler(_g.current_header.type, NULL, 0);
                    _g.parse_state = PARSE_STATE_MAGIC; _g.frame_index = 0;
                }
            }
            break;
        case PARSE_STATE_DATA: {
            int frame_total = sizeof(cias_standard_head_t) + _g.current_header.len;
            int need  = frame_total - _g.frame_index;
            int avail = len - i;
            int take  = need < avail ? need : avail;
            memcpy(_g.frame_buf + _g.frame_index, &buf[i], take);
            _g.frame_index += take;
            i += take;
            if (_g.frame_index >= frame_total) {
                uint8_t *data_ptr = _g.frame_buf + sizeof(cias_standard_head_t);
                uint16_t calc = cias_calculate_checksum(data_ptr, _g.current_header.len);
                if (calc == _g.current_header.checksum)
                    cias_command_handler(_g.current_header.type, data_ptr, _g.current_header.len);
                else
                    // 收到完整帧却校验失败被丢弃: 这是"帧到了却看不见"的关键盲区, 务必打印。
                    joyinside_log_warn("<CIAS> RX drop checksum cmd=0x%04X len=%u calc=0x%04X hdr=0x%04X (state=DATA)",
                        _g.current_header.type, _g.current_header.len, calc, _g.current_header.checksum);
                _g.parse_state = PARSE_STATE_MAGIC; _g.frame_index = 0;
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
        if (len > 0) cias_frame_feed(rx_buf, len);
    }
    free(rx_buf); vTaskDelete(NULL);
}

// 释放init分配的所有资源(信号量/队列/缓冲/UART驱动)。init失败和deinit共用, 避免两处清理逻辑分叉。
// NULL检查 + 释放后置NULL: 可安全重复调用; 任务句柄不在此处理(fail时尚未创建)。
static void cias_free_resources(void)
{
    if (_g.prompt_done_sem)  { vSemaphoreDelete(_g.prompt_done_sem);  _g.prompt_done_sem = NULL; }
    if (_g.prompt_stop_sem)  { vSemaphoreDelete(_g.prompt_stop_sem);  _g.prompt_stop_sem = NULL; }
    if (_g.prompt_queue)     { vQueueDelete(_g.prompt_queue);         _g.prompt_queue = NULL; }
    if (_g.prompt_buf)       { heap_caps_free(_g.prompt_buf);         _g.prompt_buf = NULL; }
    if (_g.play_mutex)       { vSemaphoreDelete(_g.play_mutex);       _g.play_mutex = NULL; }
    if (_g.play_send_buf)    { heap_caps_free(_g.play_send_buf);      _g.play_send_buf = NULL; }
    if (_g.audio_ready_sem)  { vSemaphoreDelete(_g.audio_ready_sem);  _g.audio_ready_sem = NULL; }
    if (_g.tx_mutex)         { vSemaphoreDelete(_g.tx_mutex);         _g.tx_mutex = NULL; }
    if (_g.play_ring_buf)    { heap_caps_free(_g.play_ring_buf);      _g.play_ring_buf = NULL; }
    if (_g.encode_data_queue){ vQueueDelete(_g.encode_data_queue);    _g.encode_data_queue = NULL; }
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

    _g.encode_data_queue = xQueueCreate(ENCODE_DATA_QUEUE_LEN, sizeof(encode_packet_t));
    _g.play_ring_buf = heap_caps_malloc(PLAY_RING_BUF_SIZE, MALLOC_CAP_SPIRAM);
    _g.tx_mutex = xSemaphoreCreateMutex();
    _g.audio_ready_sem = xSemaphoreCreateBinary();
    _g.play_send_buf = heap_caps_malloc(CIAS_MAX_DATA_LEN, MALLOC_CAP_SPIRAM);
    _g.play_mutex = xSemaphoreCreateMutex();
    _g.prompt_buf = heap_caps_malloc(PROMPT_BUF_SIZE, MALLOC_CAP_SPIRAM);
    _g.prompt_queue = xQueueCreate(PROMPT_QUEUE_LEN, PROMPT_PATH_MAX);
    _g.prompt_stop_sem = xSemaphoreCreateBinary();
    _g.prompt_done_sem = xSemaphoreCreateBinary();
    if (!_g.encode_data_queue || !_g.play_ring_buf || !_g.tx_mutex ||
        !_g.audio_ready_sem || !_g.play_send_buf || !_g.play_mutex ||
        !_g.prompt_buf || !_g.prompt_queue || !_g.prompt_stop_sem ||
        !_g.prompt_done_sem) goto fail;

    _g.running = true;
    xTaskCreatePinnedToCore(cias_uart_rx_task, "cias_rx", 6144, NULL, 8, &_g.rx_task_handle, 1);
    xTaskCreatePinnedToCore(cias_prompt_task, "cias_prompt", 4096, NULL, 6, &_g.prompt_task_handle, tskNO_AFFINITY);

    joyinside_log_info("<CIAS> init OK (UART2, 1Mbps)");
    xSemaphoreTake(_g.audio_ready_sem, pdMS_TO_TICKS(3000));

    uint32_t dec = CIAS_DEC_TYPE_MP3;
    cias_message_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, 4, (uint8_t *)&dec);
    uint32_t enc = CIAS_ENC_TYPE_OPUS;
    cias_message_send(BYLE_CODEC_SET_ENC_TYPE, DEF_FILL, 4, (uint8_t *)&enc);
    // 查询US673版本号(响应在cias_command_handler中打印)
    cias_message_send(BYLE_CODEC_CIAS_GET_VERSION, DEF_FILL, 0, NULL);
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
    if (_g.rx_task_handle)     { vTaskDelete(_g.rx_task_handle);     _g.rx_task_handle = NULL; }
    if (_g.prompt_task_handle) { vTaskDelete(_g.prompt_task_handle); _g.prompt_task_handle = NULL; }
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
    us673_power_gpio_init();
    gpio_set_level(US673_POWER_PIN, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(US673_POWER_PIN, 1);
}

void cias_us673_power_off(void)
{
    us673_power_gpio_init();
    gpio_set_level(US673_POWER_PIN, 0);
    vTaskDelay(pdMS_TO_TICKS(5000));
    gpio_set_level(US673_POWER_PIN, 1);
}
