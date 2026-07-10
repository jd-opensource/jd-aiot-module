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
#include "esp_wifi.h"      // [DBG] RSSI 探针
#include "esp_timer.h"

#include "joyinside_log.h"
#include "joyinside_err.h"
#include "joyinside_time.h"
#include "audio_message.h"
#include "cias_uart_codec.h"
#include "hal_http.h"

// 外部依赖
extern int  joyinside_book_ping(void);     // joyinside.c: 上行 AUDIO_BOOK_PING(用当前会话 mid)
extern void set_chat_timer(bool value);    // main.c: 刷新 15s 会话静默窗口
extern bool joyinside_reconnecting(void);  // main.c: WS 是否正在重连(重连中 book 不自终止, 让重连决定命运)

#define BOOK_PING_INTERVAL_MS   1000        // 心跳间隔(文档要求 ≤2s)
#define BOOK_TASK_STACK         (12*1024)   // HTTP(含 TLS)拉流栈, 放 PSRAM
// 音频池反压高水位: 缓冲到此暂停读 socket(TCP 自然反压), 使内存有界、不从 tail 丢音频。
// (原为"带宽假设"加的每块限速 pace 已移除: debug 坐实掉线窗口设备静默、非带宽争抢, 限速无效。)
#define BOOK_RING_HIGH_WATER    (256*1024)  // 反压高水位: 缓冲到此暂停下载(约>8s音频, 够盖网络抖动/续传空档)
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

// ── 播放控制状态机 ──
// 全部 4 个字段(state/pending/stop_req/stop_by_wake)由 _b.lock 保护, 因为它们被 4 个上下文并发访问:
//   WS 任务(audio_book_play/stop) · event 任务(audio_book_on_wake) · book_task · (state 另被 esp_timer
//   心跳回调只读)。所有"读-改-写"的状态迁移都必须在 _b.lock 内做, 才能让 play/stop/wake 相互原子可见,
//   关闭"开播请求已发但 book_task 尚未接手"这段窗口里的竞态(评审 P3/P4/P9/P10)。
// 例外(锁外访问, 均安全):
//   ① book_task 的下载/等待/收尾热路径(book_http_recv_cb / book_wait_until / book_task 内 abort/EOF 收尾段)
//      对 stop_req、stop_by_wake、state 是"轮询式只读", 用 volatile 免每块取锁; 最坏多轮询一次, 无害。
//      真正的迁移决策点(cycle-start / establish / cycle-end)才在锁内。
//   ② book_ping_timer_cb(esp_timer 任务)在判定 WS 会话死亡时会**无锁写** stop_req=true —— 这是 stop_req
//      唯一的锁外写入者。安全性依赖: 单个 volatile bool 的写天然原子(不撕裂), 且它只做单向置位(false→true),
//      由 book_task 在锁内 cycle-start 统一清零。据此推理锁纪律时务必把它算进来。
static struct {
    char *id;
    char *chapter_id;
    char *url;
    bool  include_tts;
    audio_message_t *msg;

    volatile book_state_t state;   // 见上: 迁移在 _b.lock 内写; 热路径/心跳只读(volatile)
    bool pending;                  // 有新章待播、book_task 尚未接手。stop/wake 可在接手前原子取消它(P3/P4)
    volatile bool stop_req;        // 请求中止本次播放(唤醒/服务端停播/切章)
    volatile bool stop_by_wake;    // 中止是否由唤醒触发: 唤醒时播放通道已被 wake_up_process 接管(闩锁, 见 book_task)
    int  ping_fail;                // 连续心跳发送失败次数(WS 断则递增), 达阈值判会话死亡停播
    uint64_t start_ms;             // 正文真正开播时刻(算进度)
    volatile uint32_t dl_total;    // [DBG] 累计已下载字节(recv_cb 递增, 探针算增量看下载有没有卡)

    // 心跳定时器: 用私有 esp_timer(单次, 每次发完在回调里续弹), 不挂到共享的 joyinside_timer
    // 链表上。原实现把它作为 joyinside_timer 节点, 由 WS 任务(audio_book_play)与 esp_timer 任务
    // (回调)并发 reset 同一节点, 而 joyinside_timer_reset 非线程安全, 会损坏那条被 chat_timer 等
    // 共用的全局链表(评审P2)。esp_timer 的 start_once/stop 自身线程安全, 从任意上下文调用均安全。
    esp_timer_handle_t ping_timer;
    SemaphoreHandle_t  start_sem;  // 触发 book 任务开始一次播放周期(仅唤醒作用; 是否真开播看 pending)
    SemaphoreHandle_t  lock;       // 保护上面的控制状态机 + id/chapter_id/url/msg/include_tts 换手
    TaskHandle_t       task;
    bool inited;
} _b;

static void book_ping_rearm(void);   // 心跳续弹(定义见下); book_task 与 audio_book_play 均用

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
        _b.dl_total += (uint32_t)chunk;            // [DBG] 累计下载量, 供探针算速率
    }
    if (dctx) {
        dctx->pos = (long)offset + len;   // offset=本块起始的累计偏移, 续传时从 Range 起点续增
        // 首块(offset=0)即得真实总长; 续传块 content_length 是剩余长度, 已设过则不覆盖
        if (dctx->content_len < 0) dctx->content_len = offset + content_length;
        // [DBG-DL] 下载进度: 每~64KB 打一次。pos=已下字节/total=总长(百分比), ring=播放池缓冲占用(领先播放多少)
        static long _dl_print_pos = -1;
        if (_dl_print_pos < 0 || dctx->pos < _dl_print_pos || dctx->pos - _dl_print_pos >= 65536) {
            _dl_print_pos = dctx->pos;
            int pct = (dctx->content_len > 0) ? (int)((long long)dctx->pos * 100 / dctx->content_len) : -1;
            joyinside_log_info("<BOOK-DL> pos=%ld/%d (%d%%) ring=%u",
                    dctx->pos, dctx->content_len, pct, (unsigned)cias_play_pending_bytes());
        }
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

        // ── cycle-start: 锁内原子接手一次播放请求 ──
        // start_sem 只表示"可能有活干", 真正的判据是 pending。在同一把 _b.lock 内:
        //   ① 只有 pending 为真才开工(否则本次 sem 是 stop/wake 取消 pending 后的空触发, 跳过);
        //   ② 立即 pending=false 抢下这次请求, stop_req/stop_by_wake 清零开新账,
        //   ③ 抢先把 state 置 WAIT_TTS(非IDLE)—— 使随后到来的 on_wake/stop 能原子观测到"本轮已在进行",
        //      从而正确地置 stop_req 而非落进"state 还是 IDLE → no-op"的盲区(评审P4)。
        //   ④ 锁内 strdup 参数快照, 避免播放中被新的 set_params 释放(use-after-free)。
        char *url = NULL, *id = NULL, *cid = NULL;
        bool inc_tts = true, go;
        xSemaphoreTake(_b.lock, portMAX_DELAY);
        go = _b.pending;
        if (go) {
            _b.pending      = false;
            _b.stop_req     = false;
            _b.stop_by_wake = false;
            _b.state        = BOOK_WAIT_TTS;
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

        // 心跳兜底: cycle-start 无条件再续弹一次。否则上一轮 cb 可能因观察到 IDLE/stop_req 而早退不再续弹
        // (切章时尤甚: play 先置 stop_req 再 rearm, cb 一 fire 即见 stop_req 早退), 导致新一章整章无心跳
        // → 服务端超时停播(评审PL2)。esp_timer start_once 幂等且线程安全, 与 audio_book_play 的 rearm 撞车无害。
        book_ping_rearm();

        // 1) 等串场词 TTS / 任何残留音频在 US673 上播完, 再开播正文(V2 单播放器不能并行)
        if (inc_tts) {
            book_wait_until(true, BOOK_TTS_WAIT_START_MS);   // 等 TTS 开始播(容忍未开始)
        }
        book_wait_until(false, BOOK_TTS_WAIT_END_MS);        // 等其播完

        // ── establish: 锁内原子"复检中止 + 提交 STREAMING", 再在锁外做 establish I/O ──
        // 把"确认未被中止"和"置 STREAMING"并成一步, 关闭原先"检查 stop_req 之后、发 EXIT_WAKE_UP 之前
        // 被唤醒"的 ms 级调度窗口(评审P10)。
        // ★残留窗口(已知, 未完全关闭): 解锁后到首个 UART 写(EXIT_WAKE_UP)之间仍夹着 hd_block_begin(取
        //   play_mutex)+ UART 发送, 是低毫秒级(非亚微秒)。若恰在此窗唤醒, book 仍会发 EXIT_WAKE_UP(可能掐掉
        //   新会话录音)+ set_book(true)(可能扣住新会话 TTS 的 GET), 表现"唤醒后需再次唤醒", 靠 15s chat 超时自愈。
        //   彻底关闭需把 book 控制锁(_b.lock)与通道锁(play_mutex, 含 wake_up_process 的 cias_play_reset_owner)
        //   统一到同一临界区, 属跨模块改动, 留作后续工单。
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
        } else if (dctx.pos == 0) {
            // 零字节完成(空URL / Content-Length:0 / 200 但无正文): 从未下发任何音频。绝不能报完播,
            // 否则服务端据 finish=true 推进下一章 = 跳章/静默跳过(评审P8)。判失败硬停即可: 未喂过
            // 数据, play 仍非 CLOUD, 无需 reset/END(也不置 tts_done, 免残留截断后续串场词TTS)。
            joyinside_log_warn("<BOOK> zero-byte download (empty/invalid URL), report not-finished");
            book_send_stop(id, cid, false);
        } else {
            // 自然 EOF: 标记"数据已全部下发"。US673 通过 GET 把 ring 中剩余数据(反压高水位内最多~256KB)
            // 播尽后, play_serve_get_locked 见 ring 空且 tts_done 才发END → 播完内部缓冲回0x020d。
            // ★不能直接调 cias_send_play_data_end(): 它会立刻置 play=IDLE, 而IDLE态GET不再喂ring,
            //   会把EOF时仍缓冲在ring里的尾段(可达数十秒)永久截断。
            joyinside_log_info("<BOOK> download EOF, draining US673");
            cias_cloud_tts_done();
            book_wait_until(false, BOOK_DRAIN_WAIT_MS);
            // finish 以"真排空"为据, 而非只看是否被中止(评审P8/drain): book_wait_until 对"真排空"和"超时未排空"
            // 都返回 false, 无法区分; 故直接查 cias_play_is_active()——仍 active 说明 US673 挂死没播完(30s 超时到),
            // 此时报 finish=false 避免服务端据完播跳章。正常几秒内排空则 is_active=false → 完播。
            bool drained = !cias_play_is_active();
            book_send_stop(id, cid, drained && !_b.stop_req);
        }

cycle_end:
        cias_play_set_book(false);   // 离开有声书态: 后续云TTS的正常分段空缓冲不再报欠载
        xSemaphoreTake(_b.lock, portMAX_DELAY);
        _b.state = BOOK_IDLE;        // 锁内落定; 心跳回调下次见 IDLE 自然停摆, 且与 play/stop/wake 的状态判读一致
        xSemaphoreGive(_b.lock);
        free(url); free(id); free(cid);
    }
}

// 续弹心跳(单次 esp_timer, 每次发完再弹一次)。从任意上下文调用均安全: esp_timer 的 stop/start_once
// 自带锁, 不像 joyinside_timer_reset 那样并发会损坏链表。用"发完再续"而非周期定时器: 保证下一次心跳
// 总在上一次 WS 写返回之后, 避免 WS 写偶发拥塞时心跳在 esp_timer 线程上叠着重入。
static void book_ping_rearm(void)
{
    esp_timer_stop(_b.ping_timer);   // 幂等: 未运行时返回错误, 忽略
    esp_timer_start_once(_b.ping_timer, (uint64_t)BOOK_PING_INTERVAL_MS * 1000);
}

// 心跳: 收到开播事件后每 ≤2s 上行一次, 并维持会话静默窗口。停播/中止后自然停摆(见早退条件)。
static void book_ping_timer_cb(void *arg)
{
    (void)arg;
    if (_b.state == BOOK_IDLE || _b.stop_req) return;   // 已停播/正在中止: 不再心跳, 也不再续弹(评审P7)
    // [DBG-HEAP] 挂机掉线定位: 每~10s 打一次内部RAM(TLS/socket都吃内部堆) + RSSI + 下载增量。
    //   free=当前空闲 min=开机至今最低水位 largest=最大连续块(已证实全程平线, 内存非根因, 保留做基线)。
    static int _heap_tick = 0;
    static uint32_t _dl_last = 0;
    if (++_heap_tick >= 5) {             // 5 * 2s ≈ 10s(取样够密, 能抓到掉线前那几秒下载/RSSI的变化)
        _heap_tick = 0;
        // [DBG] no-PONG 掉线分层定位: 同时看 RSSI(WiFi信号) + 这~10s下载增量(书CDN路径通不通)。
        //   掉线那刻: RSSI骤降=WiFi链路问题; RSSI正常但下载=0=上游路径抖动; RSSI正常+下载照常+只joyinside哑=joyinside服务端特有。
        wifi_ap_record_t ap = {0};
        int rssi = (esp_wifi_sta_get_ap_info(&ap) == 0) ? ap.rssi : 0;
        uint32_t dl = _b.dl_total, dl_delta = dl - _dl_last;
        _dl_last = dl;
        joyinside_log_info("<DBG-HEAP> internal free=%u min=%u largest=%u | spiram free=%u | rssi=%d dl+%uB",
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
            (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
            (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
            rssi, (unsigned)dl_delta);
    }
    if (joyinside_book_ping() == 0) {
        _b.ping_fail = 0;
        set_chat_timer(true);            // 仅在心跳真正发出去时才续会话(否则会把死会话吊住)
    } else if (!joyinside_reconnecting() && ++_b.ping_fail >= BOOK_PING_FAIL_MAX) {
        // WS 写失败 = 会话已断。连续多次即判会话死亡: 停有声书, 且不再续弹定时器/不再 set_chat_timer。
        // 否则 book 每 2s 空刷屏, 且 set_chat_timer(true) 会把 chat_status 一直吊住 → 断连路径永远重连、
        // book 永远 active, 陷入自维持死循环(见 15:44~15:54 反复断连日志的根因)。
        // 注: 重连进行中(joyinside_reconnecting)不在此自终止 —— 否则重连若比阈值(~6s)慢, book 会在重连
        // 完成前自杀、导致续播失败(见 15:13:53 掉线 8s 才重连成功、book 却 6s 就 abort 的案例)。重连的
        // 成功/放弃由 main.c 决定命运(成功→书继续; 放弃→set_chat_status(false)→audio_book_stop 停书)。
        joyinside_log_warn("<BOOK> ping failed x%d, WS session dead -> stop book", _b.ping_fail);
        _b.stop_req = true;              // book 任务据此收尾 -> state IDLE; 本函数返回不续弹, 定时器停摆
        return;
    }
    book_ping_rearm();   // 成功 / 短暂抖动 / 重连中: 1s 后再试一次
}

// 懒初始化(首次开播时创建资源)。set_params 与 play 均由 WS 事件任务顺序调用, 无并发, 安全。
static int book_lazy_init(void)
{
    if (_b.inited) return 0;
    _b.lock      = xSemaphoreCreateMutex();
    _b.start_sem = xSemaphoreCreateBinary();
    esp_timer_create_args_t ping_args = { .callback = book_ping_timer_cb, .name = "book_ping" };
    if (!_b.lock || !_b.start_sem ||
        esp_timer_create(&ping_args, &_b.ping_timer) != ESP_OK) {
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
// 只登记"有新章待播"(pending) 并唤醒 book_task; 是否真开播、播哪一章都由 book_task 在锁内接手时决定。
// 这样 stop/wake 在 book_task 接手前到达也能原子取消(见 audio_book_stop / audio_book_on_wake)。
int audio_book_play(void)
{
    if (book_lazy_init() != 0) return JOYINSIDE_ERR_FAIL;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    if (_b.pending)   // 上一次 pending 尚未被 book_task 接手就又来一章(App 快速切章): 后者覆盖前者(评审P9)
        joyinside_log_warn("<BOOK> new play supersedes a not-yet-started chapter");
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
    _b.pending = false;   // 取消尚未开播的待播章: 防"PLAY(B) 紧跟 STOP 却仍播 B"(评审P3)
    if (_b.state != BOOK_IDLE) {
        // ★不碰 stop_by_wake: 它是"通道已被唤醒接管"的闩锁, 只由 book_task 每轮开头清零(见 book_task)。
        //   若这里写 false, 会抹掉先到的唤醒来源 → abort 分支误对已被新会话接管的通道 reset+END,
        //   截断新答复、吞掉唤醒首句(评审P1)。非唤醒停播时 stop_by_wake 本就是 false(本轮开头清过), 无需再写。
        _b.stop_req = true;
    }
    xSemaphoreGive(_b.lock);
    return JOYINSIDE_ERR_OK;
}

// 唤醒停播: 由 wake_up_process 调用。US673 播放已被 cias_play_reset_owner 停掉且通道即将被新会话接管,
// book 任务中止拉流并上报 finish=false, 但绝不再触碰播放通道(见 book_task abort 分支)。
void audio_book_on_wake(void)
{
    if (!_b.inited) return;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    _b.pending = false;   // 取消尚未开播的待播章: 唤醒后通道归新会话, 不再自动开播(评审P4)
    if (_b.state != BOOK_IDLE) {
        // 先置 stop_by_wake 再置 stop_req: 保证任何"看到 stop_req"的观察者也必然看到 stop_by_wake,
        // abort 分支据此绝不 reset/END 已被接管的通道。
        _b.stop_by_wake = true;
        _b.stop_req     = true;
    }
    xSemaphoreGive(_b.lock);
}
