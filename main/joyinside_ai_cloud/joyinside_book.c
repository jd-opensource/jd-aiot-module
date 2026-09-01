// 有声书播放 (AUDIO_BOOK) V2(US673): ESP32 用 esp_http_client 流式拉 MP3, 逐块经 CIAS 下行
// 通道喂 US673 解码(与云 TTS 同链路)。单个持久 book 任务, start_sem 触发一次播放周期。
// 时序/唤醒续播/掉线诊断详见 memory: audiobook-v2-port / us673-chapter-get-pullloop-death。

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "esp_heap_caps.h"
#include "esp_wifi.h"      // 下载健康度日志的 RSSI
#include "esp_timer.h"

#include "joyinside_log.h"
#include "joyinside_err.h"
#include "joyinside_time.h"
#include "audio_message.h"
#include "cias_uart_codec.h"
#include "esp_http_client.h"   // 有声书 MP3 拉流
#include "esp_crt_bundle.h"    // https(360buyimg) TLS 用 IDF 内置证书 bundle

// 外部依赖
extern int  joyinside_book_ping(void);     // joyinside.c: 上行 AUDIO_BOOK_PING(用当前会话 mid)
extern void set_chat_timer(bool value);    // main.c: 刷新 15s 会话静默窗口
extern bool joyinside_reconnecting(void);  // main.c: WS 是否正在重连

#define BOOK_PING_INTERVAL_MS   1000        // 心跳间隔(文档要求 ≤2s)
#define BOOK_TASK_STACK         (12*1024)   // HTTP(含 TLS)拉流栈, 放 PSRAM
#define BOOK_PING_TASK_STACK    (6*1024)    // 心跳任务栈(做 WS send_text/TLS 加密), 放 PSRAM
// 突发下载滞回(hysteresis)双水位: 缓冲达高水位即收掉 HTTP 连接进入空闲(网络全空),
//   掉到低水位再 Range 续拉一口气 burst 补满 —— 取代原"钉满高水位 + 涓流常占网络", 把网络在两次 burst 间彻底空出。
// ★HIGH 从 PLAY_RING_BUF_SIZE 派生留 128KB 覆盖余量(整块喂完才判, 单块最多超冲 2KB, 余量足够吸收), 须 > 预缓冲门槛 CIAS_BOOK_PREBUF_BYTES;
//   LOW 须 < HIGH 且留足够播放余量覆盖"重连 + burst 补满"的延迟(512KB≈32s@16KB/s, 坏网也不易 underrun)。
#define BOOK_RING_HIGH_WATER    (PLAY_RING_BUF_SIZE - 128*1024)
#define BOOK_RING_LOW_WATER     (512*1024)
#define BOOK_TTS_WAIT_START_MS  5000        // 等串场词 TTS "开始播" 的最长时间
#define BOOK_TTS_WAIT_END_MS    60000       // 等串场词 TTS / 残留音频 "播完" 的最长时间
// EOF 后等 US673 播空 ring 的最长时间(上限, 排空完即提前返回)。★从 PLAY_RING_BUF_SIZE 派生跟随缓冲深度。
#define BOOK_DRAIN_WAIT_MS      ((PLAY_RING_BUF_SIZE / 8192) * 1000 + 20000)
#define BOOK_POLL_MS            100
#define BOOK_IDLE_NODRAIN_MS    15000       // 突发滞回空闲期无消耗告警间隔: 缓冲这么久不降只告警(不硬停, 防合法插播误杀), US673恢复拉取即自愈
#define BOOK_IDLE_RECOVER_MS    60000       // 空闲期缓冲这么久没有任何消耗 → 硬超时自愈(重启US673播放引擎+从头重播); 合法插播/提示音只持几秒,60s无任何消耗即解码器卡死
#define BOOK_RECOVER_MAX        2           // 每次空闲卡死episode最多自愈重播轮数, 超过放弃本章
#define BOOK_DL_RESUME_DELAY_MS 300         // 断点续传重连前退避
#define BOOK_DL_MAX_STALL       3           // 连续"重连无进展"上限: 判定真失败则放弃
// 卡死主动重连: 缓冲近空 + 下载持续几乎无进展达 ABORT_MS → 主动掐连接交外层 Range 续传, 缩短卡死静音。
#define BOOK_DL_STALL_ABORT_MS      4000        // 无实质进展持续这么久才判卡死
#define BOOK_DL_STALL_PROGRESS_MIN  (16*1024)   // 期间下载推进 < 此值(<4KB/s)才算"几乎无进展"
#define BOOK_DL_STALL_LOW_WATER     (16*1024)   // 且播放缓冲低于此水位(近 underrun)才触发, 否则是正常反压
#define BOOK_PING_FAIL_MAX      3           // 连续心跳发送失败上限: 达此判 WS 会话死亡, 停播

typedef enum {
    BOOK_IDLE = 0,
    BOOK_WAIT_TTS,     // 等串场词 TTS / 残留音频播完
    BOOK_STREAMING,    // 正在 HTTP 拉流播放正文
} book_state_t;

// ── 播放控制状态机 ──
// ★state/pending/stop_req/stop_by_wake 由 _b.lock 保护, 被 WS/event/book_task 多上下文并发访问,
//   所有状态迁移必须在锁内做, 否则 play/stop/wake 相互不可见会漏迁移。
// ★例外: book_task 热路径对这几个字段是 volatile 轮询式只读(免每块取锁, 最坏多轮询一次);
//   且 book_ping_task 判会话死亡时无锁写 stop_req=true(单 bool 单向置位, 原子, 由 cycle-start 清零)。
static struct {
    char *id;
    char *chapter_id;
    char *url;
    bool  include_tts;
    audio_message_t *msg;

    volatile book_state_t state;   // 迁移在 _b.lock 内写; 热路径/心跳只读(volatile)
    bool pending;                  // 有新章待播、book_task 尚未接手; stop/wake 可在接手前原子取消它
    volatile bool stop_req;        // 请求中止本次播放(唤醒/服务端停播/切章)
    volatile bool stop_by_wake;    // 中止是否由唤醒触发(唤醒时通道已被 wake_up_process 接管的闩锁)
    int  ping_fail;                // 连续心跳发送失败次数, 达阈值判会话死亡停播
    uint64_t start_ms;             // 正文真正开播时刻(算进度)

    // 心跳定时器: 用私有 esp_timer(单次, 每次发完续弹), 不挂共享 joyinside_timer 链表。
    // ★esp_timer 回调只 give ping_sem, 不在回调里做可阻塞的 WS 写 —— 否则独占全局 esp_timer 服务
    //   任务几秒, 拖垮 chat_timer/重连退避/收尾看门狗等全部软定时器。
    esp_timer_handle_t ping_timer;
    SemaphoreHandle_t  ping_sem;   // esp_timer 回调 give / book_ping_task 取: 把可阻塞的心跳 WS 写移出定时器任务
    SemaphoreHandle_t  start_sem;  // 触发 book 任务开始一次播放周期(仅唤醒作用; 是否真开播看 pending)
    SemaphoreHandle_t  lock;       // 保护上面的控制状态机 + id/chapter_id/url/msg/include_tts 换手
    TaskHandle_t       task;
    bool inited;

    // ── 断点续播(唤醒打断→对话结束后本地从断点续拉, 而非章头) ──
    long start_off;              // 本轮开播起始字节偏移: 0=从头, >0=Range 断点续拉。cycle-start 读并清零。
    volatile long dl_pos;        // 累计下载位置。recv_cb 单写、on_wake 只读(long 读写原子, 不入锁)。
                                 //   ★存原始下载位置而非"下载-积压": EOF 后 recv_cb 不再调用, 存差值会冻结在
                                 //   EOF 那刻; 唤醒时现算 dl_pos-pending 才是真实播放位置。
    bool  dl_paused;             // 突发下载滞回: recv_cb 缓冲达高水位置真、book_task 消费后清零。仅 book_task 上下文读写, 无需锁。
    bool  restart_req;           // US673 中途重启/恢复对齐失败：终止当前HTTP并从章头自愈
    bool  resume_pending;        // 唤醒中止后待续播(下面 3 串 + off 一并由 _b.lock 保护)
    char *resume_url;            // 续播上下文快照: 唤醒时锁内 strdup, resume 时移交给 _b.url(不再 strdup)
    char *resume_id;
    char *resume_cid;
    long  resume_off;            // 续播起始字节偏移(= 唤醒瞬间现算的 dl_pos - 环内积压)
} _b;

static void book_ping_rearm(void);   // 心跳续弹(定义见下); book_task 与 audio_book_play 均用

// ---- 上行停播: 计算进度并发送 AUDIO_BOOK_STOP ----
static void book_send_stop(const char *id, const char *cid, bool finish)
{
    int progress = (int)((joyinside_get_tick_ms() - _b.start_ms) / 1000);
    if (progress < 0) progress = 0;
    audio_message_book_stop(_b.msg, (char *)id, (char *)cid, progress, finish);
    // arm 一次性"免唤醒开麦": 书停后云端常紧接一轮对话, 待其答复播完(0x020d)由 CIAS 发 0x0114 让
    //   US673 免 KWS 录音。唤醒打断(stop_by_wake)不 arm: US673 已被 KWS 唤醒在录音。
    if (!_b.stop_by_wake) cias_arm_book_followup();
}

#define BOOK_DL_LOG_MS 2000   // 下载健康度日志间隔(时间驱动, 不随下载快慢刷屏)

// book_dl_ctx_t: 记录已下发字节数(续传断点)与总长, 供断开后按 Range 续拉。
typedef struct { long pos; int content_len; } book_dl_ctx_t;

// 一行"下载健康度"日志: 实时速率 / 缓冲余量与升降趋势 / WiFi 信号 / 进度, 约每 BOOK_DL_LOG_MS 一次。
static void book_dl_health_log(const book_dl_ctx_t *dctx)
{
    static uint64_t last_ms = 0;
    static long     last_pos = 0;
    static int      last_used = -1;
    uint64_t now = joyinside_get_tick_ms();
    if (last_ms != 0 && now - last_ms < BOOK_DL_LOG_MS) return;

    uint64_t dt = now - last_ms;
    // pos 回退(delta<0)=换章/续传起点比上一拍小, 速率归0不显负值。
    long dpos = dctx->pos - last_pos;
    if (dpos < 0) dpos = 0;
    int kbps = (last_ms != 0 && dt > 0) ? (int)((long long)dpos * 1000 / 1024 / (long long)dt) : 0;
    int used = cias_play_pending_bytes();
    const char *trend  = (last_used < 0) ? "-" : (used > last_used + 4096 ? "^" : (used < last_used - 4096 ? "v" : "="));
    // 健康度按缓冲绝对量(≈可播秒数)判, 不按占反压水位百分比(水位已放大到~2MB, 百分比会误报)。
    const char *health = (used >= 256*1024) ? "充足" : (used >= 96*1024 ? "偏低" : "告急");
    int prog = (dctx->content_len > 0) ? (int)((long long)dctx->pos * 100 / dctx->content_len) : -1;
    // 播放进度: 已发 US673 字节(= 下载位 - 环内未播 pending)占总长; 下载常抢跑在前, 播放在后。
    long played = dctx->pos - used;
    if (played < 0) played = 0;
    int play_prog = (dctx->content_len > 0) ? (int)((long long)played * 100 / dctx->content_len) : -1;
    wifi_ap_record_t ap = {0};
    int rssi = (esp_wifi_sta_get_ap_info(&ap) == 0) ? ap.rssi : 0;

    last_ms = now; last_pos = dctx->pos; last_used = used;
    joyinside_log_info("<BOOK-NET> 下载%d%% 播放%d%% (%ld/%dKB) | 下载 %dKB/s | 缓冲 %dKB/%dKB %s%s | 信号 %ddBm",
            prog, play_prog, dctx->pos / 1024, dctx->content_len / 1024,
            kbps, used / 1024, BOOK_RING_HIGH_WATER / 1024, trend, health, rssi);
}

// ---- HTTP 拉流回调: 逐块(≤PLAY_DATA_MAX_LEN)喂给 US673, 带反压与中止检查 ----
static int book_http_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    book_dl_ctx_t *dctx = (book_dl_ctx_t *)param;
    int sent = 0;
    while (sent < len) {
        if (cias_book_restart_pending()) {
            _b.restart_req = true;
            return -1;
        }
        if (_b.stop_req) return -1;   // 被唤醒/停播: 中止拉流
        int chunk = (len - sent) > PLAY_DATA_MAX_LEN ? PLAY_DATA_MAX_LEN : (len - sent);
        cias_send_book_data(buf + sent, chunk);   // 有声书专用: 唤醒/停播后自动丢弃残留, 不喂US673(防杂音)
        sent += chunk;
    }
    if (dctx) {
        dctx->pos = (long)offset + len;   // offset=本块起始的累计偏移, 续传时从 Range 起点续增
        // ★只存原始下载位置, 播放断点延后到 on_wake 现算: EOF 后本回调不再触发, 在此存差值会冻结在
        //   EOF 那刻(US673 仍在排空), 续播会倒带重播。
        _b.dl_pos = dctx->pos;
        // 首块(offset=0)即得真实总长; 续传块 content_length 是剩余长度, 已设过则不覆盖
        if (dctx->content_len < 0) dctx->content_len = offset + content_length;
        book_dl_health_log(dctx);

        // 卡死主动重连: 缓冲近空 且 下载持续几乎无进展 → 主动中止(非 stop_req), 外层按 Range 续传重连。
        static uint64_t s_prog_ms = 0;
        static long     s_prog_pos = 0;
        uint64_t now = joyinside_get_tick_ms();
        if (dctx->pos < s_prog_pos || (dctx->pos - s_prog_pos) >= BOOK_DL_STALL_PROGRESS_MIN) {
            s_prog_pos = dctx->pos;   // 有实质进展(或换章/续传起点回退)→ 刷新基线
            s_prog_ms = now;
        } else if (s_prog_ms && (now - s_prog_ms) >= BOOK_DL_STALL_ABORT_MS &&
                   cias_play_pending_bytes() < BOOK_DL_STALL_LOW_WATER) {
            joyinside_log_warn("<BOOK> stall detected (buf near-empty, ~no progress %llums), abort & resume by Range",
                               (unsigned long long)(now - s_prog_ms));
            s_prog_pos = dctx->pos; s_prog_ms = now;   // 重置基线, 避免重连后立刻又触发
            return -1;   // 非 stop_req 的中止 → book_task 走 Range 续传(见其 ret!=0 && !stop_req 分支)
        }
    }
    // 突发下载滞回: 缓冲达高水位 → 置暂停标志、收掉连接进入空闲; book_task 据 dl_paused 等掉到低水位再 Range burst。
    //   整块喂完才判(最多超冲一块 ≤2KB, HIGH 的 128KB 余量足够吸收)。区别于 stop/stall, book_task 不计 drop。
    if (cias_play_pending_bytes() >= BOOK_RING_HIGH_WATER) {
        _b.dl_paused = true;
        return -1;
    }
    return 0;
}

// esp_http_client 流式下载: 从 range_start 断点续传拉 MP3, 每读一块喂 book_http_recv_cb。
// 返回 0=本段干净下完; <0 = 连接失败/读错误/被回调中止 → 交外层 Range 续传重连。
#define BOOK_DL_READ_BUF   2048
static int book_http_download(const char *url, long range_start, book_dl_ctx_t *dctx)
{
    esp_http_client_config_t cfg = {
        .url               = url,
        .timeout_ms        = 15000,
        .buffer_size       = BOOK_DL_READ_BUF,
        .crt_bundle_attach = esp_crt_bundle_attach,    // 用 IDF 证书 bundle 校验 https(360buyimg)
        .keep_alive_enable = false,                    // 每段一条连接
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return -1;

    char *buf = heap_caps_malloc(BOOK_DL_READ_BUF, MALLOC_CAP_SPIRAM);
    int ret = -1;
    if (!buf) goto cleanup;

    if (range_start > 0) {
        char range[40];
        snprintf(range, sizeof(range), "bytes=%ld-", range_start);
        esp_http_client_set_header(client, "Range", range);
    }

    if (esp_http_client_open(client, 0) != ESP_OK) goto cleanup;

    int64_t clen = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300) {
        joyinside_log_warn("<BOOK-NET> http status=%d (from=%ld)", status, range_start);
        goto cleanup;
    }
    // ★续传必须命中 206: 服务端忽略 Range 从头发(200)会与已下字节错位, 判失败让外层放弃。
    if (range_start > 0 && status != 206) {
        joyinside_log_warn("<BOOK-NET> resume expected 206 but got %d, abort", status);
        goto cleanup;
    }
    if (clen <= 0) {   // 无 Content-Length(chunked/未知): 判失败
        joyinside_log_warn("<BOOK-NET> no Content-Length (clen=%lld), abort", (long long)clen);
        goto cleanup;
    }

    long cur = (range_start > 0) ? range_start : 0;
    while (1) {
        if (_b.stop_req) goto cleanup;                 // 被唤醒/停播: 立刻中止
        int r = esp_http_client_read(client, buf, BOOK_DL_READ_BUF);
        if (r < 0) goto cleanup;                       // 读错误/超时
        if (r == 0) {                                  // 连接结束: 数据齐=干净下完; 否则=中途断开
            ret = esp_http_client_is_complete_data_received(client) ? 0 : -1;
            goto cleanup;
        }
        if (book_http_recv_cb(dctx, (unsigned char *)buf, r, (int)cur, (int)clen) != 0)
            goto cleanup;                              // 回调要求中止(唤醒/停播)
        cur += r;
    }

cleanup:
    free(buf);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ret;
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

        // ── cycle-start: 锁内原子接手一次播放请求 ──
        // start_sem 只表示"可能有活干", 真正判据是 pending。同一把 _b.lock 内:
        //   ①仅 pending 为真才开工(否则是 stop/wake 取消 pending 后的空触发);②立即 pending=false 抢下请求,
        //   清 stop_req/stop_by_wake;③抢先置 state=WAIT_TTS(非IDLE), 使随后的 on_wake/stop 能原子观测到
        //   "本轮已在进行"而正确置 stop_req;④锁内 strdup 参数快照, 防播放中被 set_params 释放(UAF)。
        char *url = NULL, *id = NULL, *cid = NULL;
        bool inc_tts = true, go;
        long start_off = 0;   // 本轮起始偏移(续播时>0), cycle-start 锁内取出
        xSemaphoreTake(_b.lock, portMAX_DELAY);
        go = _b.pending;
        if (go) {
            _b.pending      = false;
            _b.stop_req     = false;
            _b.stop_by_wake = false;
            _b.state        = BOOK_WAIT_TTS;
            start_off       = _b.start_off;   // 续播断点(普通开播为0)
            _b.start_off    = 0;
            _b.dl_pos       = 0;              // 新一轮从0重新累计下载位置
            _b.dl_paused    = false;          // 清突发滞回暂停标志(防上轮残留)
            if (_b.url)        url = strdup(_b.url);
            if (_b.id)         id  = strdup(_b.id);
            if (_b.chapter_id) cid = strdup(_b.chapter_id);
            inc_tts = _b.include_tts;
        }
        xSemaphoreGive(_b.lock);

        if (!go) continue;   // pending 已被 stop/wake 取消: 空触发, 不开播

        if (!url || !id || !cid) {
            free(url); free(id); free(cid);
            xSemaphoreTake(_b.lock, portMAX_DELAY);
            _b.state = BOOK_IDLE;
            xSemaphoreGive(_b.lock);
            continue;
        }

        // ★心跳兜底: cycle-start 无条件再续弹一次。否则上一轮 cb 可能因观察到 IDLE/stop_req 早退不再续弹
        //   (切章尤甚), 导致新章整章无心跳→服务端超时停播。start_once 幂等且线程安全。
        book_ping_rearm();

        // 1) 等串场词 TTS / 任何残留音频在 US673 上播完, 再开播正文(V2 单播放器不能并行)
        if (inc_tts) {
            book_wait_until(true, BOOK_TTS_WAIT_START_MS);   // 等 TTS 开始播(容忍未开始)
        }
        book_wait_until(false, BOOK_TTS_WAIT_END_MS);        // 等其播完

        // ── establish: 锁内原子"复检中止 + 提交 STREAMING" ──
        // ★把"确认未中止"与"置 STREAMING"并成一步, 关闭"检查 stop_req 后、发 EXIT_WAKE_UP 前被唤醒"的窗口。
        //   仍存低毫秒级残留窗口(解锁后到首个 UART 写之间): 恰在此窗唤醒会误发 EXIT_WAKE_UP+set_book,
        //   表现"需再次唤醒", 靠 15s chat 超时自愈; 彻底关闭需 _b.lock 与 play_mutex 统一临界区, 留后续工单。
        bool aborted_early;
        xSemaphoreTake(_b.lock, portMAX_DELAY);
        aborted_early = _b.stop_req;
        if (!aborted_early) _b.state = BOOK_STREAMING;
        xSemaphoreGive(_b.lock);

        if (aborted_early) {   // 开播前(仍在等TTS)即被唤醒/停播: 正文未播、通道仍归TTS/新会话, 不碰通道, 进度记0
            _b.start_ms = joyinside_get_tick_ms();
            book_send_stop(id, cid, false);
            goto cycle_end;
        }

        // 2) 上行开播事件 + HTTP 流式拉取正文喂 US673
        _b.start_ms = joyinside_get_tick_ms();
        // ★发 EXIT_WAKE_UP 让 US673 在源头停止录音上传: 否则它边播书边把书声经 MIC 当"用户说话"以 ~50帧/秒
        //   上云, 既污染 ASR 又抢 WS/网络带宽致 WS 写超时断连。仅靠 hd_block 不可靠(会被串场词 TTS 收尾清掉、
        //   全双工下被忽略), hd_block 仅作单轮双保险。(KWS 唤醒不受影响, 唤醒仍能停书。)
        cias_hd_block_begin();
        cias_message_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL);
        cias_play_set_book(true);   // 标记本轮为有声书: 欠载告警只针对有声书(区别于云TTS正常分段)
        audio_message_book_play(_b.msg, id, cid);
        joyinside_log_info("<BOOK> streaming: %s", url);

        // 断点续传拉流: 中途断开则用 Range 从已下位置重连续拉; 连续 BOOK_DL_MAX_STALL 次无进展才放弃。
        book_dl_ctx_t dctx = { .pos = start_off, .content_len = -1 };
        int ret = 0, stall = 0, attempts = 0, drops = 0, restart_recovers = 0;
        _b.restart_req = false;
        uint64_t dl_start = joyinside_get_tick_ms();
restart_download:
        while (!_b.stop_req) {
            long before = dctx.pos;
            attempts++;
            uint64_t seg_t0 = joyinside_get_tick_ms();
            joyinside_log_info("<BOOK-NET> GET#%d start from=%ld/%d", attempts, before, dctx.content_len);
            ret = book_http_download(url, (dctx.pos == 0) ? 0 : dctx.pos, &dctx);
            uint64_t seg_ms = joyinside_get_tick_ms() - seg_t0;
            long seg_bytes = dctx.pos - before;
            int seg_kbps = (seg_ms > 0) ? (int)((long long)seg_bytes * 1000 / 1024 / (long long)seg_ms) : 0;
            // 本次连接结果: ret=0 干净下完; ret!=0 = 断开/失败。附本段增量/耗时/速率。
            joyinside_log_info("<BOOK-NET> GET#%d end ret=%d +%ldB in %llums (%dKB/s) pos=%ld/%d",
                    attempts, ret, seg_bytes, (unsigned long long)seg_ms, seg_kbps, dctx.pos, dctx.content_len);
            if (_b.restart_req) {
                _b.restart_req = false;
                if (restart_recovers >= BOOK_RECOVER_MAX) {
                    joyinside_log_err("<BOOK> US673重启自愈已达上限(%d), 放弃本轮", BOOK_RECOVER_MAX);
                    _b.stop_req = true;
                    break;
                }
                joyinside_log_warn("<BOOK> US673中途重启, 尝试自愈#%d: 重启播放引擎并从章头重播",
                                   restart_recovers + 1);
                if (cias_book_recover()) {
                    restart_recovers++;
                    dctx.pos = 0;
                    _b.dl_pos = 0;
                    stall = 0;
                    continue;
                }
                if (cias_book_restart_pending()) {
                    restart_recovers++;   // 非提示音瞬时抢道，确实完成了一次失败尝试
                }
                if (restart_recovers >= BOOK_RECOVER_MAX || !cias_play_is_book()) {
                    joyinside_log_err("<BOOK> US673重启自愈失败(%d/%d), 放弃本轮",
                                       restart_recovers, BOOK_RECOVER_MAX);
                    _b.stop_req = true;
                    break;
                }
                joyinside_log_warn("<BOOK> US673自愈被提示音/瞬时占道延后");
                vTaskDelay(pdMS_TO_TICKS(BOOK_POLL_MS));
                continue;
            }
            if (ret == 0 || _b.stop_req) break;                       // 整段下完 / 被中止
            if (dctx.content_len > 0 && dctx.pos >= dctx.content_len) { ret = 0; break; }
            if (_b.dl_paused) {                                       // 突发滞回暂停(非断开): 空出网络, 等消耗到低水位再 burst
                _b.dl_paused = false;
                joyinside_log_info("<BOOK-NET> buffer full, pause DL; idle until low-water %dKB", BOOK_RING_LOW_WATER / 1024);
                // 无"缓冲降到低水位"事件源, 轮询是既有模式(同 book_wait_until, BOOK_POLL_MS 节拍)。
                //   无消耗看门狗: 缓冲 BOOK_IDLE_NODRAIN_MS 内不下降先告警(不硬停,防合法插播误杀);
                //   达 BOOK_IDLE_RECOVER_MS 仍无任何消耗 → 硬超时自愈: 重启 US673 播放引擎并从头重播(最多 BOOK_RECOVER_MAX 次,
                //   合法插播/提示音只持几秒,60s零消耗即解码器卡死)。15s告警节流与最后排空计时拆分, 保证硬超时不被告警刷新破坏。
                long     idle_ref = cias_play_pending_bytes();
                uint64_t idle_ms  = joyinside_get_tick_ms();   // 最后一次真实消耗时刻(仅进度刷新)
                uint64_t last_warn = 0;                        // 15s 告警节流
                uint64_t last_plog = 0;
                int      recovers = 0;                          // 本次普通 no-drain episode 的恢复次数
                while (!_b.stop_req && cias_play_pending_bytes() > BOOK_RING_LOW_WATER) {
                    long p = cias_play_pending_bytes();
                    uint64_t now = joyinside_get_tick_ms();
                    if (cias_book_restart_pending()) {
                        if (restart_recovers >= BOOK_RECOVER_MAX) {
                            joyinside_log_err("<BOOK> US673重启自愈已达上限(%d), 放弃本轮", BOOK_RECOVER_MAX);
                            _b.stop_req = true;
                            break;
                        }
                        joyinside_log_warn("<BOOK> US673中途重启, 尝试自愈#%d: 重启播放引擎并从章头重播",
                                           restart_recovers + 1);
                        if (cias_book_recover()) {
                            restart_recovers++;
                            dctx.pos = 0;
                            _b.dl_pos = 0;
                            stall = 0;
                            idle_ms = now;
                            last_warn = now;
                            last_plog = 0;
                            break;
                        }
                        if (cias_book_restart_pending()) restart_recovers++;
                        if (restart_recovers >= BOOK_RECOVER_MAX || !cias_play_is_book()) {
                            joyinside_log_err("<BOOK> US673重启自愈失败(%d/%d), 放弃本轮",
                                               restart_recovers, BOOK_RECOVER_MAX);
                            _b.stop_req = true;
                            break;
                        }
                        vTaskDelay(pdMS_TO_TICKS(BOOK_POLL_MS));
                        continue;
                    }
                    if (p < idle_ref) {                              // 有消耗: 刷新基线
                        idle_ref = p; idle_ms = now;
                    } else if (now - idle_ms >= BOOK_IDLE_NODRAIN_MS && now - last_warn >= BOOK_IDLE_NODRAIN_MS) {
                        // 缓冲长时间不降: US673 暂时没在拉 book ring —— 可能挂死, 也可能被提示音/插播等更高优先级源
                        //   合法占用播放器。★告警但不刷新"最后消耗"基线(只刷新告警节流), 让 RECOVER 硬超时语义稳定; 15s只告警。
                        joyinside_log_warn("<BOOK> idle no-drain %llums (buf ~%ldKB held: US673 stalled or prompt busy), keep waiting",
                                           (unsigned long long)(now - idle_ms), (long)(p / 1024));
                        last_warn = now;
                    }
                    // 硬超时自愈: 60s 缓冲没任何真实消耗 → 重启 US673 播放引擎 + 从头重播本章。
                    //   ★从头而非精确断点: 卡死点常落在 ID3v2 标签中间流头, 精确续播会重喂标签残留再卡;
                    //   标签只几KB, 重下载代价近零, 驱动会重新剥除(book_lead_feed)。
                    if (now - idle_ms >= BOOK_IDLE_RECOVER_MS) {
                        if (recovers >= BOOK_RECOVER_MAX) {
                            joyinside_log_err("<BOOK> idle no-drain 自愈已达上限(%d), 放弃本轮", BOOK_RECOVER_MAX);
                            _b.stop_req = true;
                            break;
                        }
                        recovers++;
                        joyinside_log_warn("<BOOK> idle no-drain %llums, 自愈#%d: 重启US673播放引擎并从头重播本章",
                                           (unsigned long long)(now - idle_ms), recovers);
                        if (cias_book_recover()) {
                            dctx.pos = 0;
                            _b.dl_pos = 0;
                            stall = 0;
                            idle_ms = now;
                            last_warn = now;
                            last_plog = 0;
                            break;                                   // 出 idle 环 → 外层 while 从 pos=0 重新 GET
                        }
                        joyinside_log_err("<BOOK> book recover 失败(%d/%d): US673无响应/道被占, 放弃本轮",
                                          recovers, BOOK_RECOVER_MAX);
                        _b.stop_req = true;
                        break;
                    }
                    // 空闲期下载暂停、只有播放在推进: 定期打播放进度(与下载健康日志同 BOOK_DL_LOG_MS 节拍), 否则空闲期无任何进度可见。
                    if (now - last_plog >= BOOK_DL_LOG_MS) {
                        last_plog = now;
                        long played = dctx.pos - p;
                        if (played < 0) played = 0;
                        int pp = (dctx.content_len > 0) ? (int)((long long)played * 100 / dctx.content_len) : -1;
                        joyinside_log_info("<BOOK-NET> 空闲(下载暂停) 播放%d%% (%ldKB) | 缓冲 %ldKB→放至低水位%dKB再续",
                                           pp, played / 1024, (long)(p / 1024), BOOK_RING_LOW_WATER / 1024);
                    }
                    vTaskDelay(pdMS_TO_TICKS(BOOK_POLL_MS));
                }
                continue;                                            // 掉到低水位(或被 stop_req): 重开 Range burst / 交外层收尾
            }
            if (dctx.pos > before) stall = 0; else stall++;           // 本次重连是否有进展
            drops++;                                                  // 一次真实断开
            if (stall >= BOOK_DL_MAX_STALL) {
                joyinside_log_warn("<BOOK> resume stalled at %ld/%d, give up (drops=%d)", dctx.pos, dctx.content_len, drops);
                break;
            }
            joyinside_log_warn("<BOOK> stream dropped at %ld/%d, resume by Range (drop#%d)", dctx.pos, dctx.content_len, drops);
            vTaskDelay(pdMS_TO_TICKS(BOOK_DL_RESUME_DELAY_MS));
        }
        // 整章下载汇总: 总字节/总长、尝试次数、断开次数、总耗时、平均吞吐、终态。
        uint64_t dl_ms = joyinside_get_tick_ms() - dl_start;
        int avg_kbps = (dl_ms > 0) ? (int)((long long)dctx.pos * 1000 / 1024 / (long long)dl_ms) : 0;
        joyinside_log_info("<BOOK-NET> chapter summary: %ld/%dB attempts=%d drops=%d in %llums avg=%dKB/s ret=%d aborted=%d",
                dctx.pos, dctx.content_len, attempts, drops, (unsigned long long)dl_ms, avg_kbps, ret, _b.stop_req);

        if (_b.stop_req) {
            joyinside_log_info("<BOOK> aborted (by_wake=%d)", _b.stop_by_wake);
            // ★区分中止来源, 否则延迟返回的拉流任务会把 END/reset 打到已被新会话接管的通道上:
            //  - 唤醒中止: wake_up_process 已接管通道(可能已灌新会话音频), book 绝不能 reset ring/发 END。
            //  - 服务端停播: 通道仍归本任务, 需自清未播缓冲并发 END, 否则 play 卡在 CLOUD、US673 空等致后续无声。
            if (!_b.stop_by_wake) {
                cias_play_data_reset();
                cias_send_play_data_end();
                book_send_stop(id, cid, false);
            }
            // ★唤醒中止时【不上报 AUDIO_BOOK_STOP】: 让智能体据用户话音意图决定后续(停播/闲聊续播/下一章)。
        } else if (ret != 0) {
            // ★续传重试仍失败(网络真断/不支持Range/坏URL): 干净硬停 US673, 不再 drain 已失败的流 ——
            //   此时 US673 多半已 underrun 重启解码器, 继续喂错位残留会被当非帧数据(error_hex_data=52)解成杂音。
            joyinside_log_warn("<BOOK> http download ret=%d, hard-stop US673 (not-finished)", ret);
            cias_play_data_reset();
            cias_send_play_data_end();
            book_send_stop(id, cid, false);
        } else if (dctx.pos == 0) {
            // ★零字节完成(空URL / Content-Length:0 / 200 无正文): 绝不能报完播, 否则服务端据 finish=true
            //   推进下一章=跳章。判失败硬停; 未喂过数据, play 仍非 CLOUD, 无需 reset/END。
            joyinside_log_warn("<BOOK> zero-byte download (empty/invalid URL), report not-finished");
            book_send_stop(id, cid, false);
        } else {
            // 自然 EOF: 标记数据已全下发, 等 US673 通过 GET 把 ring 剩余播尽后自行发 END。
            // ★不能直接 cias_send_play_data_end(): 它立刻置 play=IDLE, IDLE 态 GET 不再喂 ring, 会永久截断
            //   EOF 时仍缓冲在 ring 里的尾段(可达数十秒)。
            joyinside_log_info("<BOOK> download EOF, draining US673");
            cias_cloud_tts_done();
            uint64_t drain_start = joyinside_get_tick_ms();
            bool restart_drain = false;
            while (!_b.stop_req && cias_play_is_active() &&
                   joyinside_get_tick_ms() - drain_start < BOOK_DRAIN_WAIT_MS) {
                if (cias_book_restart_pending()) {
                    if (restart_recovers >= BOOK_RECOVER_MAX) {
                        joyinside_log_err("<BOOK> EOF排空期 US673自愈已达上限(%d)", BOOK_RECOVER_MAX);
                        _b.stop_req = true;
                        break;
                    }
                    joyinside_log_warn("<BOOK> EOF排空期检测到US673重启, 尝试自愈#%d", restart_recovers + 1);
                    if (cias_book_recover()) {
                        restart_recovers++;
                        dctx.pos = 0;
                        _b.dl_pos = 0;
                        stall = 0;
                        ret = -1;
                        restart_drain = true;
                        break;
                    }
                    if (cias_book_restart_pending()) restart_recovers++;
                    if (restart_recovers >= BOOK_RECOVER_MAX || !cias_play_is_book()) {
                        _b.stop_req = true;
                        break;
                    }
                }
                vTaskDelay(pdMS_TO_TICKS(BOOK_POLL_MS));
            }
            if (restart_drain) goto restart_download;
            if (_b.stop_by_wake) {
                // ★排空期被唤醒打断: 同 abort 分支, 通道已被新会话接管, 绝不上报 STOP,
                //   交智能体据用户语音意图决定(停/续/下一章)。深缓冲+burst 下下载早完、排空期长, 唤醒极易落此处,
                //   故此分支必须与 abort(:424-429)一致做唤醒守卫, 否则会抢在语音意图之前发主动 STOP。
            } else {
                // ★finish 以"真排空"为据: book_wait_until 对真排空/超时未排空都返回 false 无法区分, 故直接查
                //   cias_play_is_active()——仍 active 说明 US673 挂死没播完, 报 finish=false 避免服务端据完播跳章。
                bool drained = !cias_play_is_active();
                book_send_stop(id, cid, drained && !_b.stop_req);   // 自然播完 / 服务端停播才上报
            }
        }

cycle_end:
        cias_play_set_book(false);   // 离开有声书态: 后续云TTS的正常分段空缓冲不再报欠载
        xSemaphoreTake(_b.lock, portMAX_DELAY);
        _b.state = BOOK_IDLE;        // 锁内落定, 心跳回调下次见 IDLE 自然停摆
        xSemaphoreGive(_b.lock);
        free(url); free(id); free(cid);
    }
}

// 续弹心跳(单次 esp_timer, 每次发完再弹)。★从任意上下文调用均安全(esp_timer stop/start_once 自带锁,
// 不像 joyinside_timer_reset 并发会损坏链表); "发完再续"保证下次心跳总在上次 WS 写返回之后, 不叠着重入。
static void book_ping_rearm(void)
{
    esp_timer_stop(_b.ping_timer);   // 幂等: 未运行时返回错误, 忽略
    esp_timer_start_once(_b.ping_timer, (uint64_t)BOOK_PING_INTERVAL_MS * 1000);
}

// esp_timer 回调(运行在全局 esp_timer 服务任务): ★必须极短非阻塞, 只 give ping_sem 唤醒 book_ping_task,
// 绝不在此直接做可阻塞的心跳 WS 写。
static void book_ping_timer_cb(void *arg)
{
    (void)arg;
    if (_b.ping_sem) xSemaphoreGive(_b.ping_sem);
}

// 心跳任务: 被 esp_timer 回调 give 唤醒, 做一次上行心跳并维持会话静默窗口, 然后续弹。
// ★用独立任务(而非 esp_timer 回调)承载, 因 joyinside_book_ping()→WS send_text 可阻塞达 6s, 放回调里会
//   饿死全系统软定时器。停播/中止后不再续弹, 心跳自然停摆。
static void book_ping_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (xSemaphoreTake(_b.ping_sem, portMAX_DELAY) != pdTRUE) continue;
        // ★心跳停摆条件: 书真结束(IDLE 无待播章)或真·中止(stop_req 无待播章)。切章时 audio_book_play 会
        //   同时置 stop_req+pending, 此时不能停(否则旧章 drain 到新章重启心跳间 >2s 无心跳被服务端 close),
        //   故仅 !pending 才真停。
        if ((_b.state == BOOK_IDLE || _b.stop_req) && !_b.pending) continue;
        int _pr = joyinside_book_ping();
        if (_pr == 0) {
            _b.ping_fail = 0;
            set_chat_timer(true);            // 仅心跳真发出去才续会话(否则会把死会话吊住)
        } else if (!joyinside_reconnecting() && ++_b.ping_fail >= BOOK_PING_FAIL_MAX) {
            // ★WS 写连续多次失败=会话已断: 停书且不再续弹/不再 set_chat_timer。否则 set_chat_timer(true) 把
            //   chat_status 吊住→断连路径永远重连、book 永远 active, 陷自维持死循环。
            // ★重连进行中(joyinside_reconnecting)不在此自终止: 否则重连比阈值慢时 book 会在重连完成前自杀致
            //   续播失败。重连成功/放弃由 main.c 决定命运。
            joyinside_log_warn("<BOOK> ping failed x%d, WS session dead -> stop book", _b.ping_fail);
            _b.stop_req = true;              // book 任务据此收尾 -> state IDLE; 不续弹, 心跳停摆
            continue;
        }
        book_ping_rearm();   // 成功 / 短暂抖动 / 重连中: 1s 后再触发一次
    }
}

// 懒初始化(首次开播时创建资源)。set_params 与 play 均由 WS 事件任务顺序调用, 无并发, 安全。
static int book_lazy_init(void)
{
    if (_b.inited) return 0;
    _b.lock      = xSemaphoreCreateMutex();
    _b.start_sem = xSemaphoreCreateBinary();
    _b.ping_sem  = xSemaphoreCreateBinary();
    esp_timer_create_args_t ping_args = { .callback = book_ping_timer_cb, .name = "book_ping" };
    if (!_b.lock || !_b.start_sem || !_b.ping_sem ||
        esp_timer_create(&ping_args, &_b.ping_timer) != ESP_OK) {
        joyinside_log_err("<BOOK> lazy init failed");
        return -1;
    }
    // ★优先级 4, 必须低于 joyinside WS 客户端任务(prio=5): 否则拉流的 TLS 解密/喂数据与 WS 收发抢 CPU,
    //   饿死 WS ping/pong 与收包, 极端时连续数十秒收不到 PONG→WS 掉线。降到 4 让 WS 始终抢占下载,
    //   book 有环形缓冲+反压兜底, 让出 CPU 不欠载。
    BaseType_t r = xTaskCreatePinnedToCoreWithCaps(book_task, "book", BOOK_TASK_STACK,
            NULL, 4, &_b.task, tskNO_AFFINITY, MALLOC_CAP_SPIRAM);
    if (r != pdPASS || !_b.task) {
        joyinside_log_err("<BOOK> create task failed");
        return -1;
    }
    // 心跳任务: 承载可阻塞的 WS 写。优先级 5(与 WS 客户端同级)高于 book 下载(4), 使心跳不被拉流饿死。
    BaseType_t pr = xTaskCreatePinnedToCoreWithCaps(book_ping_task, "book_ping", BOOK_PING_TASK_STACK,
            NULL, 5, NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM);
    if (pr != pdPASS) {
        joyinside_log_err("<BOOK> create ping task failed");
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

// 清续播上下文(新书/显式停播会 supersede 掉待续播)。必须在 _b.lock 内调用。
static void book_resume_ctx_clear_locked(void)
{
    if (!_b.resume_pending && !_b.resume_url && !_b.resume_id && !_b.resume_cid) return;
    free(_b.resume_url); free(_b.resume_id); free(_b.resume_cid);
    _b.resume_url = _b.resume_id = _b.resume_cid = NULL;
    _b.resume_pending = false;
}

// 开播(JOYINSIDE_CLOUD_BOOK_PLAY 事件): 起心跳 + 触发 book 任务。只登记 pending 并唤醒 book_task,
// 是否真开播/播哪章由 book_task 锁内接手时决定, 使 stop/wake 在接手前到达也能原子取消。
int audio_book_play(void)
{
    if (book_lazy_init() != 0) return JOYINSIDE_ERR_FAIL;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    if (_b.pending)   // 上一 pending 未被接手就又来一章(快速切章): 后者覆盖前者
        joyinside_log_warn("<BOOK> new play supersedes a not-yet-started chapter");
    book_resume_ctx_clear_locked();   // 服务端明确开播新章 → 作废任何待续播
    _b.pending = true;
    if (_b.state != BOOK_IDLE)   // 正在播上一章: 请求其尽快收尾, 随后本 pending 触发新章
        _b.stop_req = true;
    xSemaphoreGive(_b.lock);

    _b.ping_fail = 0;
    book_ping_rearm();   // 收到开播事件即开始心跳(esp_timer, 线程安全)
    xSemaphoreGive(_b.start_sem);
    return JOYINSIDE_ERR_OK;
}

// 服务端停播(JOYINSIDE_CLOUD_BOOK_STOP 事件): 取消待播章 + 中止在播章, book 任务自行清缓冲收尾并上报进度
int audio_book_stop(void)
{
    if (!_b.inited) return JOYINSIDE_ERR_OK;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    _b.pending = false;   // 取消尚未开播的待播章: 防"PLAY(B) 紧跟 STOP 却仍播 B"
    book_resume_ctx_clear_locked();   // 显式停播 → 作废待续播, 不再自动回到书
    if (_b.state != BOOK_IDLE) {
        // ★不碰 stop_by_wake: 它是"通道已被唤醒接管"的闩锁, 只由 book_task 每轮开头清零。若这里写 false 会
        //   抹掉先到的唤醒来源→abort 分支误对已被新会话接管的通道 reset+END, 截断新答复、吞掉唤醒首句。
        _b.stop_req = true;
    }
    xSemaphoreGive(_b.lock);
    return JOYINSIDE_ERR_OK;
}

// 唤醒停播: 由 wake_up_process 调用, ★必须在 cias_play_reset_owner 之前(它清 ring 会让下面 dl_pos-pending 断点退化成下载位)。
// book 任务中止拉流并上报进度, 但绝不再触碰播放通道(通道随后由 reset 接管给新会话; 见 book_task abort 分支)。
void audio_book_on_wake(void)
{
    if (!_b.inited) return;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    _b.pending = false;   // 取消尚未开播的待播章: 唤醒后通道归新会话, 不再自动开播
    if (_b.state != BOOK_IDLE) {
        // ★先置 stop_by_wake 再置 stop_req: 保证任何"看到 stop_req"的观察者也必然看到 stop_by_wake,
        //   abort 分支据此绝不 reset/END 已被接管的通道。
        _b.stop_by_wake = true;
        _b.stop_req     = true;
        // 快照续播上下文, 供 COMPLETE 后 audio_book_resume 从断点续播。
        // ★断点=真实播放位置, 现算 dl_pos-环内未送出(而非采样值): EOF 后 recv_cb 早停、US673 仍在排空,
        //   只有现算才准, 否则续播从 EOF 那刻旧位置倒带重播。
        free(_b.resume_url); free(_b.resume_id); free(_b.resume_cid);
        _b.resume_url = _b.url        ? strdup(_b.url)        : NULL;
        _b.resume_id  = _b.id         ? strdup(_b.id)         : NULL;
        _b.resume_cid = _b.chapter_id ? strdup(_b.chapter_id) : NULL;
        long pp = _b.dl_pos - cias_play_pending_bytes();
        _b.resume_off = (pp > 0) ? pp : 0;
        _b.resume_pending = (_b.resume_url && _b.resume_id && _b.resume_cid);
    }
    xSemaphoreGive(_b.lock);
}

// 断点续播: 由 e_complete_func(对话 COMPLETE)调用。若之前唤醒打断过书(resume_pending 且未被作废),
// 把快照上下文塞回播放槽, 从断点(resume_off)不带串场词续拉, 走正常 book_task 周期。非续播场景为 no-op。
int audio_book_resume(void)
{
    if (!_b.inited) return JOYINSIDE_ERR_OK;
    long off = 0; int trig = 0;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    if (_b.resume_pending && _b.resume_url && _b.resume_id && _b.resume_cid) {
        free(_b.url); free(_b.id); free(_b.chapter_id);
        _b.url = _b.resume_url; _b.id = _b.resume_id; _b.chapter_id = _b.resume_cid;  // 移交所有权, 不再 strdup
        _b.resume_url = _b.resume_id = _b.resume_cid = NULL;
        _b.start_off   = _b.resume_off;   // cycle-start 取此值 → 首个 GET 用 Range 从断点续拉
        _b.include_tts = false;           // 本地续播无服务端串场词 TTS, 不必等 TTS 开始
        _b.pending     = true;
        if (_b.state != BOOK_IDLE) _b.stop_req = true;   // 兜底: 唤醒后此刻通常已 IDLE
        _b.resume_pending = false;
        off = _b.start_off; trig = 1;
    }
    xSemaphoreGive(_b.lock);
    if (trig) {
        _b.ping_fail = 0;
        book_ping_rearm();            // 续播即重启心跳(esp_timer, 线程安全)
        xSemaphoreGive(_b.start_sem);
        joyinside_log_info("<BOOK> resume from off=%ld", off);
    }
    return JOYINSIDE_ERR_OK;
}
