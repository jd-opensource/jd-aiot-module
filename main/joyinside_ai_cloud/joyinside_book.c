// ============================================================================
// 有声书播放 (AUDIO_BOOK) —— V2(US673)适配版
//
// 与 V1 的本质差异: V1 有 ESP32 本地 esp_audio 播放器, app_audio_play_mp3(url)
// 直接由 ESP32 拉流解码播放; V2 无本地播放器, 音频全部交给 US673 解码。故有声书的
// mp3 资源(audioURL)由 ESP32 用 hal_http 流式拉取, 逐块经 CIAS 的下行播放通道
// (cias_send_play_data / _end)喂给 US673 解码播放 —— 与云端 TTS 走同一条播放链路,
// 对 US673 而言二者都是 0x020b mp3 流。
//
// 关键时序(见 agent_v2 文档):
//   1. 服务端先下发"开播串场词TTS"(走正常TTS链路, 由US673播放), 再下发 AUDIO_BOOK_PLAY;
//   2. 端上等串场词TTS在US673上播完(单播放器不能与TTS并行), 再拉流播放有声书正文;
//   3. 收到 AUDIO_BOOK_PLAY 即开始 ≤2s 的上行心跳(AUDIO_BOOK_PING), 维持会话;
//   4. 播放中再次唤醒 → 停播 + 上报进度(finish=false); 正文播完 → 上报 finish=true(服务端续播)。
//
// 线程模型: 单个持久 book 任务(懒创建), 由 start_sem 触发一次播放周期。参数换手由
// _b_lock 保护; 播放周期开始时把 id/chapter_id/url 快照成本地副本, 避免播放中被新的
// set_params 释放(use-after-free)。
// ============================================================================

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "esp_heap_caps.h"

#include "joyinside_log.h"
#include "joyinside_err.h"
#include "joyinside_time.h"
#include "joyinside_timer.h"
#include "audio_message.h"
#include "cias_uart_codec.h"
#include "hal_http.h"

// 外部依赖
extern int  joyinside_book_ping(void);     // joyinside.c: 上行 AUDIO_BOOK_PING(用当前会话 mid)
extern void set_chat_timer(bool value);    // main.c: 刷新 15s 会话静默窗口

#define BOOK_PING_INTERVAL_MS   2000        // 心跳间隔(文档要求 ≤2s)
#define BOOK_TASK_STACK         (12*1024)   // HTTP(含 TLS)拉流栈, 放 PSRAM
// 音频池双水位 + 限速: 关键是不能让有声书拉流"猛冲"占满WiFi —— ESP32单天线半双工, 拉流大突发会把
// joyinside WS 的 ping/pong 挤到收发超时(偶发 no PONG 30s 掉线, 见反复调试)。
//  - 低于 PACE 水位: 全速下载, 尽快补足缓冲(开播/续传后)。
//  - PACE~HIGH 之间: 每块限速(见 BOOK_PACE_DELAY_MS), 把下载压到~real-time几倍, 给WS让出WiFi。
//  - 到 HIGH 水位: 暂停读 socket(TCP自然反压)。
#define BOOK_RING_HIGH_WATER    (256*1024)  // 反压高水位: 缓冲到此暂停下载(约>8s音频, 够盖网络抖动/续传空档)
#define BOOK_RING_PACE_WATER    (96*1024)   // 限速水位: 缓冲高于此就给下载降速, 给WS让出WiFi带宽
#define BOOK_PACE_DELAY_MS      10          // 限速时每块延时(~1024B/10ms≈100KB/s上限, 远高于real-time、远低于WiFi)
#define BOOK_TTS_WAIT_START_MS  5000        // 等串场词 TTS "开始播" 的最长时间
#define BOOK_TTS_WAIT_END_MS    60000       // 等串场词 TTS / 残留音频 "播完" 的最长时间
#define BOOK_DRAIN_WAIT_MS      30000       // EOF 后等 US673 播空内部缓冲的最长时间
#define BOOK_POLL_MS            100
#define BOOK_BACKPRESSURE_MAX   600         // 反压等待兜底: 600*100ms=60s, 防异常永久卡死
// 大文件流式播放必然遇到连接中断(CDN 慢客户端断连/网络抖动)。断开时用 HTTP Range 从已下位置重连续拉,
// ring 里的缓冲(反压高水位, ~十几秒音频)刚好盖住重连延迟, 做到无缝续播。
#define BOOK_DL_RESUME_DELAY_MS 300         // 断点续传重连前退避
#define BOOK_DL_MAX_STALL       3           // 连续"重连无进展"上限: 判定真失败(服务端无Range/网络已断)则放弃
#define BOOK_PING_FAIL_MAX      3           // 连续心跳发送失败上限: 达此判 WS 会话死亡, 停播(防空刷屏+防吊住会话)

typedef enum {
    BOOK_IDLE = 0,
    BOOK_WAIT_TTS,     // 等串场词 TTS / 残留音频播完
    BOOK_STREAMING,    // 正在 HTTP 拉流播放正文
} book_state_t;

static struct {
    char *id;
    char *chapter_id;
    char *url;
    bool  include_tts;
    audio_message_t *msg;

    volatile book_state_t state;
    volatile bool stop_req;        // 请求中止本次播放(唤醒/服务端停播/切章)
    volatile bool stop_by_wake;    // 中止是否由唤醒触发: 唤醒时播放通道已被 wake_up_process 接管
    int  ping_fail;                // 连续心跳发送失败次数(WS 断则递增), 达阈值判会话死亡停播
    uint64_t start_ms;             // 正文真正开播时刻(算进度)

    joyinside_timer_t *ping_timer;
    SemaphoreHandle_t  start_sem;  // 触发 book 任务开始一次播放周期
    SemaphoreHandle_t  lock;       // 保护 id/chapter_id/url/msg/include_tts 换手
    TaskHandle_t       task;
    bool inited;
} _b;

// ---- 上行停播: 计算进度并发送 AUDIO_BOOK_STOP ----
static void book_send_stop(const char *id, const char *cid, bool finish)
{
    int progress = (int)((joyinside_get_tick_ms() - _b.start_ms) / 1000);
    if (progress < 0) progress = 0;
    audio_message_book_stop(_b.msg, (char *)id, (char *)cid, progress, finish);
}

// ---- HTTP 拉流回调: 逐块(≤PLAY_DATA_MAX_LEN)喂给 US673, 带反压与中止检查 ----
// param 指向 book_dl_ctx_t: 记录已下发字节数(续传断点)与总长, 供断开后按 Range 续拉。
typedef struct { long pos; int content_len; } book_dl_ctx_t;

static int book_http_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    book_dl_ctx_t *dctx = (book_dl_ctx_t *)param;
    int sent = 0;
    while (sent < len) {
        if (_b.stop_req) return -1;   // 被唤醒/停播: 中止拉流
        // 反压: 环形缓冲过高则等 US673 消耗(不读 socket → TCP 自然反压), 使内存有界、不丢音频
        int guard = 0;
        while (cias_play_pending_bytes() > BOOK_RING_HIGH_WATER) {
            if (_b.stop_req) return -1;
            vTaskDelay(pdMS_TO_TICKS(BOOK_POLL_MS));
            if (++guard > BOOK_BACKPRESSURE_MAX) break;
        }
        int chunk = (len - sent) > PLAY_DATA_MAX_LEN ? PLAY_DATA_MAX_LEN : (len - sent);
        cias_send_book_data(buf + sent, chunk);   // 有声书专用: 唤醒/停播后自动丢弃残留, 不喂US673(防杂音)
        sent += chunk;
        // 限速: 缓冲已够时给下载降速(不读socket→TCP反压→CDN放缓), 把拉流压到~100KB/s上限, 避免猛灌占满
        // 半双工WiFi把 joyinside WS 的 ping/pong 挤到超时(no PONG掉线)。缓冲不足时不降速, 尽快补足防播空。
        if (!_b.stop_req && cias_play_pending_bytes() > BOOK_RING_PACE_WATER) {
            vTaskDelay(pdMS_TO_TICKS(BOOK_PACE_DELAY_MS));
        }
    }
    if (dctx) {
        dctx->pos = (long)offset + len;   // offset=本块起始的累计偏移, 续传时从 Range 起点续增
        // 首块(offset=0)即得真实总长; 续传块 content_length 是剩余长度, 已设过则不覆盖
        if (dctx->content_len < 0) dctx->content_len = offset + content_length;
    }
    return 0;
}

// 等待条件成立(或超时/被中止), 返回剩余是否被 stop_req 打断
static bool book_wait_until(bool want_active, int timeout_ms)
{
    int waited = 0;
    while (waited < timeout_ms && !_b.stop_req) {
        if (cias_play_is_active() == want_active) return false;
        vTaskDelay(pdMS_TO_TICKS(BOOK_POLL_MS));
        waited += BOOK_POLL_MS;
    }
    return _b.stop_req;
}

static void book_task(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(_b.start_sem, portMAX_DELAY);

        // 取本轮参数快照(锁内), 避免播放中被新的 set_params 释放
        char *url = NULL, *id = NULL, *cid = NULL;
        bool inc_tts;
        xSemaphoreTake(_b.lock, portMAX_DELAY);
        if (_b.url)        url = strdup(_b.url);
        if (_b.id)         id  = strdup(_b.id);
        if (_b.chapter_id) cid = strdup(_b.chapter_id);
        inc_tts = _b.include_tts;
        xSemaphoreGive(_b.lock);

        if (!url || !id || !cid) {
            free(url); free(id); free(cid);
            continue;
        }

        _b.stop_req = false;
        _b.stop_by_wake = false;
        _b.start_ms = joyinside_get_tick_ms();   // 兜底初值, 正文真正开播时再刷新, 避免用到上一轮陈旧值

        // 1) 等串场词 TTS / 任何残留音频在 US673 上播完, 再开播正文(V2 单播放器不能并行)
        _b.state = BOOK_WAIT_TTS;
        if (inc_tts) {
            book_wait_until(true, BOOK_TTS_WAIT_START_MS);   // 等 TTS 开始播(容忍未开始)
        }
        book_wait_until(false, BOOK_TTS_WAIT_END_MS);        // 等其播完

        if (_b.stop_req) {           // 开播前即被唤醒/停播中止: 正文未播, 进度记0
            _b.start_ms = joyinside_get_tick_ms();
            book_send_stop(id, cid, false);
            goto cycle_end;
        }

        // 2) 上行开播事件 + HTTP 流式拉取正文喂 US673
        _b.state    = BOOK_STREAMING;
        _b.start_ms = joyinside_get_tick_ms();
        // 播放中停端上收音(文档要求"停止收音直到再次唤醒")。若不停: US673 会边播书边持续录音,
        // 把书的声音经MIC回拾当"用户说话"以 ~50帧/秒 上传到云端 —— 既污染云端ASR, 又和有声书的
        // HTTP拉流下载抢 WS/网络带宽, 实测导致 WS 写超时(transport_poll_write=0)断连。
        // 仅靠 hd_block 不可靠: ①它会被"开播串场词TTS"的收尾 0x020D 在 play_on_tts_end 里清掉;
        // ②全双工(多轮)下 hd_block 被忽略。故直接发 EXIT_WAKE_UP 让 US673 在源头停止录音上传
        // (KWS 唤醒词识别不受影响, 唤醒仍能停书)。hd_block 保留作单轮下的双保险。
        cias_hd_block_begin();
        cias_message_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL);
        cias_play_set_book(true);   // 标记本轮播放为有声书: 使 CIAS 的欠载告警只针对有声书(区别于云TTS正常分段)
        audio_message_book_play(_b.msg, id, cid);
        joyinside_log_info("<BOOK> streaming: %s", url);

        // 断点续传拉流: 首次 offset=-1(普通GET), 中途断开则用 Range 从已下位置重连续拉。
        // 只要仍在推进(pos 增长)就一直续, 连续 BOOK_DL_MAX_STALL 次无进展(服务端不支持Range/网络真断)才放弃。
        book_dl_ctx_t dctx = { .pos = 0, .content_len = -1 };
        int ret = 0, stall = 0;
        while (!_b.stop_req) {
            long before = dctx.pos;
            int off = (dctx.pos == 0) ? -1 : (int)dctx.pos;
            ret = hal_http_download(url, 0, off, -1, book_http_recv_cb, &dctx);
            if (ret == 0 || _b.stop_req) break;                       // 整段下完 / 被中止
            if (dctx.content_len > 0 && dctx.pos >= dctx.content_len) { ret = 0; break; }
            if (dctx.pos > before) stall = 0; else stall++;           // 本次重连是否有进展
            if (stall >= BOOK_DL_MAX_STALL) {
                joyinside_log_warn("<BOOK> resume stalled at %ld/%d, give up", dctx.pos, dctx.content_len);
                break;
            }
            joyinside_log_warn("<BOOK> stream dropped at %ld/%d, resume by Range", dctx.pos, dctx.content_len);
            vTaskDelay(pdMS_TO_TICKS(BOOK_DL_RESUME_DELAY_MS));
        }

        if (_b.stop_req) {
            joyinside_log_info("<BOOK> aborted (by_wake=%d)", _b.stop_by_wake);
            // ★区分中止来源, 否则延迟返回的拉流任务会把 END/reset 打到已被新会话接管的通道上:
            //  - 唤醒中止: wake_up_process 已 cias_play_reset_owner 接管通道并可能已灌入新会话音频,
            //    book 绝不能再 reset ring / 发 END(会清掉新答复缓冲、发0x020c截断新答复)。
            //  - 服务端停播(无唤醒): 通道仍归本任务, 需自己清未播缓冲并发END, 否则残留ring既不播尽
            //    也无END, play卡在CLOUD、US673空等, 后续无声。
            if (!_b.stop_by_wake) {
                cias_play_data_reset();
                cias_send_play_data_end();
            }
            book_send_stop(id, cid, false);
        } else if (ret != 0) {
            // 续传重试仍失败(网络真断/服务端不支持Range/坏URL): 干净硬停 US673。
            // 不再 drain 已失败的流 —— 此时 US673 多半已 underrun 并重启了解码器, 继续喂残留的错位数据
            // 会被它当非帧对齐数据(error_hex_data=52)decode 成杂音。清缓冲 + 发END 让它干净停下。
            joyinside_log_warn("<BOOK> http download ret=%d, hard-stop US673 (not-finished)", ret);
            cias_play_data_reset();
            cias_send_play_data_end();
            book_send_stop(id, cid, false);
        } else {
            // 自然 EOF: 标记"数据已全部下发"。US673 通过 GET 把 ring 中剩余数据(反压高水位内最多~256KB)
            // 播尽后, play_serve_get_locked 见 ring 空且 tts_done 才发END → 播完内部缓冲回0x020d。
            // ★不能直接调 cias_send_play_data_end(): 它会立刻置 play=IDLE, 而IDLE态GET不再喂ring,
            //   会把EOF时仍缓冲在ring里的尾段(可达数十秒)永久截断。
            joyinside_log_info("<BOOK> download EOF, draining US673");
            cias_cloud_tts_done();
            book_wait_until(false, BOOK_DRAIN_WAIT_MS);
            book_send_stop(id, cid, !_b.stop_req);   // 未被中途打断则完播
        }

cycle_end:
        cias_play_set_book(false);   // 离开有声书态: 后续云TTS的正常分段空缓冲不再报欠载
        _b.state = BOOK_IDLE;        // 心跳定时器下次触发时见 IDLE 自然停摆
        free(url); free(id); free(cid);
    }
}

// 心跳: 收到开播事件后每 ≤2s 上行一次, 并维持会话静默窗口。停播后自然停摆。
static void book_ping_timer_cb(joyinside_timer_t *timer, void *ptr)
{
    (void)ptr;
    if (_b.state == BOOK_IDLE) return;   // 已停播: 不再心跳
    if (joyinside_book_ping() == 0) {
        _b.ping_fail = 0;
        set_chat_timer(true);            // 仅在心跳真正发出去时才续会话(否则会把死会话吊住)
        joyinside_timer_reset(timer, BOOK_PING_INTERVAL_MS);
    } else if (++_b.ping_fail >= BOOK_PING_FAIL_MAX) {
        // WS 写失败 = 会话已断。连续多次即判会话死亡: 停有声书, 且不再 reset 定时器/不再 set_chat_timer。
        // 否则 book 每 2s 空刷屏, 且 set_chat_timer(true) 会把 chat_status 一直吊住 → 断连路径永远重连、
        // book 永远 active, 陷入自维持死循环(见 15:44~15:54 反复断连日志的根因)。
        joyinside_log_warn("<BOOK> ping failed x%d, WS session dead -> stop book", _b.ping_fail);
        _b.stop_req = true;              // book 任务据此收尾 -> state IDLE, 定时器就此停摆
    } else {
        joyinside_timer_reset(timer, BOOK_PING_INTERVAL_MS);   // 容忍短暂抖动, 继续试(不续会话)
    }
}

// 懒初始化(首次开播时创建资源)。set_params 与 play 均由 WS 事件任务顺序调用, 无并发, 安全。
static int book_lazy_init(void)
{
    if (_b.inited) return 0;
    _b.lock      = xSemaphoreCreateMutex();
    _b.start_sem = xSemaphoreCreateBinary();
    _b.ping_timer = joyinside_timer_create("book_ping", 0, book_ping_timer_cb, NULL);
    if (!_b.lock || !_b.start_sem || !_b.ping_timer) {
        joyinside_log_err("<BOOK> lazy init failed");
        return -1;
    }
    // 优先级 4: 必须低于 joyinside WS 客户端任务(task_prio=5)。否则二者同级, 有声书拉流的
    // TLS 解密/CIAS 喂数据会与 WS 收发抢 CPU, 使 WS 的 ping/pong 与收包被饿死(日志表现为心跳
    // 响应先出现数秒空档再批量补齐), 极端时连续 30s 收不到 PONG → WS 掉线。降到 4 让 WS 收发
    // 始终抢占有声书下载; 有声书有 256KB 环形缓冲+反压兜底, 让出 CPU 不会欠载(WS 平时很闲)。
    BaseType_t r = xTaskCreatePinnedToCoreWithCaps(book_task, "book", BOOK_TASK_STACK,
            NULL, 4, &_b.task, tskNO_AFFINITY, MALLOC_CAP_SPIRAM);
    if (r != pdPASS || !_b.task) {
        joyinside_log_err("<BOOK> create task failed");
        return -1;
    }
    _b.inited = true;
    return 0;
}

// ---- 对外接口 ----

// 缓存开播参数(由 joyinside.c 的 b_play_func 在解析下行 AUDIO_BOOK_PLAY 时调用)
int audio_book_set_params(audio_message_t *msg, const char *id, const char *chapter_id,
                          const char *audio_url, bool include_tts)
{
    if (!id || !chapter_id || !audio_url) return JOYINSIDE_ERR_FAIL;
    if (book_lazy_init() != 0) return JOYINSIDE_ERR_FAIL;

    xSemaphoreTake(_b.lock, portMAX_DELAY);
    free(_b.id); free(_b.chapter_id); free(_b.url);
    _b.id          = strdup(id);
    _b.chapter_id  = strdup(chapter_id);
    _b.url         = strdup(audio_url);
    _b.msg         = msg;
    _b.include_tts = include_tts;
    xSemaphoreGive(_b.lock);
    return JOYINSIDE_ERR_OK;
}

// 开播(JOYINSIDE_CLOUD_BOOK_PLAY 事件): 起心跳 + 触发 book 任务
int audio_book_play(void)
{
    if (book_lazy_init() != 0) return JOYINSIDE_ERR_FAIL;
    // 若正在播上一章(播控切换资源): 请求其尽快收尾, 随后本次 start_sem 触发新一章
    if (_b.state != BOOK_IDLE) {
        _b.stop_req = true;
    }
    joyinside_timer_reset(_b.ping_timer, BOOK_PING_INTERVAL_MS);   // 收到开播事件即开始心跳
    _b.ping_fail = 0;
    xSemaphoreGive(_b.start_sem);
    return JOYINSIDE_ERR_OK;
}

// 服务端停播(JOYINSIDE_CLOUD_BOOK_STOP 事件): 请求中止, book 任务自行清缓冲收尾并上报进度
int audio_book_stop(void)
{
    if (_b.inited && _b.state != BOOK_IDLE) {
        _b.stop_by_wake = false;   // 非唤醒: 通道仍归 book 任务, abort 时需自己 reset+END
        _b.stop_req = true;
    }
    return JOYINSIDE_ERR_OK;
}

// 唤醒停播: 由 wake_up_process 调用。US673 播放已被 cias_play_reset_owner 停掉且通道即将被新会话接管,
// book 任务中止拉流并上报 finish=false, 但绝不再触碰播放通道(见 book_task abort 分支)。
void audio_book_on_wake(void)
{
    if (_b.inited && _b.state != BOOK_IDLE) {
        _b.stop_by_wake = true;    // 唤醒: 通道已被接管, abort 时不得 reset/END
        _b.stop_req = true;
    }
}
