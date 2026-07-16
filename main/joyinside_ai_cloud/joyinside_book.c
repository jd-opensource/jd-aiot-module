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
#include "esp_wifi.h"      // 下载健康度日志的 RSSI
#include "esp_timer.h"

#include "joyinside_log.h"
#include "joyinside_err.h"
#include "joyinside_time.h"
#include "audio_message.h"
#include "cias_uart_codec.h"
#include "esp_http_client.h"   // 有声书 MP3 拉流改用 esp-idf 官方 HTTP 客户端(替代自撸 hal_http)
#include "esp_crt_bundle.h"    // https(360buyimg) TLS 证书校验用 IDF 内置证书 bundle

// 外部依赖
extern int  joyinside_book_ping(void);     // joyinside.c: 上行 AUDIO_BOOK_PING(用当前会话 mid)
extern void set_chat_timer(bool value);    // main.c: 刷新 15s 会话静默窗口
extern bool joyinside_reconnecting(void);  // main.c: WS 是否正在重连(重连中 book 不自终止, 让重连决定命运)

#define BOOK_PING_INTERVAL_MS   1000        // 心跳间隔(文档要求 ≤2s)
#define BOOK_TASK_STACK         (12*1024)   // HTTP(含 TLS)拉流栈, 放 PSRAM
#define BOOK_PING_TASK_STACK    (6*1024)    // 心跳任务栈(做 WS send_text/TLS 加密), 放 PSRAM; 与 WS 客户端任务同规格
// 音频池反压高水位: 缓冲到此暂停读 socket(TCP 自然反压), 使内存有界、不从 tail 丢音频。
// (原为"带宽假设"加的每块限速 pace 已移除: debug 坐实掉线窗口设备静默、非带宽争抢, 限速无效。)
// 反压高水位: 缓冲到此暂停下载(TCP自然反压), 使内存有界。播放环本身 2MB(PLAY_RING_BUF_SIZE)。
// 256KB ≈ 10s 音频(128kbps)——即"缓存约10秒"的稳态深度。须 > 预缓冲目标 CIAS_BOOK_PREBUF_BYTES(160KB),
// 否则反压会在预缓冲攒够前先暂停下载→死等。慢网卡顿的真正修复在预缓冲上限(700ms→3000ms), 非本值。
// 反压水位: ring 里未播字节到此就暂停下载(不读 socket → TCP 自然反压), 等 US673 消费再续, 使写不超过读。
// ★从 PLAY_RING_BUF_SIZE(cias_uart_codec.h, 缓冲深度唯一数据源)派生: 贴近容量、留 128KB 余量
//   (远大于单次读入 2KB, 绝不触发覆盖丢弃)。改 ring 大小只需改那一个宏, 这里自动适配。
// ★与"启播门槛"解耦: 开播只需攒够 CIAS_BOOK_PREBUF_BYTES(~10s)即放行(启播快); 之后一路下到把 ring 填满,
//   囤下深缓冲(2MB≈80s@128kbps), 网络卡顿(如单连接中途卡死数十秒)靠厚缓冲盖过去、不 underrun。
#define BOOK_RING_HIGH_WATER    (PLAY_RING_BUF_SIZE - 128*1024)
#define BOOK_TTS_WAIT_START_MS  5000        // 等串场词 TTS "开始播" 的最长时间
#define BOOK_TTS_WAIT_END_MS    60000       // 等串场词 TTS / 残留音频 "播完" 的最长时间
// EOF 后等 US673 播空 ring 的最长时间。★从 PLAY_RING_BUF_SIZE 派生, 自动跟随缓冲深度:
//   按最低码率 64kbps≈8KB/s 估排空满 ring 所需(ms) + 20s 余量。等太短会误判未排空→finish=false→
//   服务端不推进下一章。此为上限, 正常排空完(is_active=false)即提前返回; 期间可被唤醒/切章(stop_req)打断。
#define BOOK_DRAIN_WAIT_MS      ((PLAY_RING_BUF_SIZE / 8192) * 1000 + 20000)
#define BOOK_POLL_MS            100
#define BOOK_BACKPRESSURE_MAX   600         // 反压等待兜底: 600*100ms=60s, 防异常永久卡死
// 大文件流式播放必然遇到连接中断(CDN 慢客户端断连/网络抖动)。断开时用 HTTP Range 从已下位置重连续拉,
// ring 里的缓冲(反压高水位, ~十几秒音频)刚好盖住重连延迟, 做到无缝续播。
#define BOOK_DL_RESUME_DELAY_MS 300         // 断点续传重连前退避
#define BOOK_DL_MAX_STALL       3           // 连续"重连无进展"上限: 判定真失败(服务端无Range/网络已断)则放弃
// 卡死主动重连(保守触发): 缓冲近空 + 下载持续几乎无进展达 ABORT_MS → 主动掐当前连接交外层 Range 续传,
//   比干等 esp_http_client 15s 读超时快得多, 缩短卡死时的静音。触发条件严(必须缓冲已见底), 避免误杀
//   "被反压/弱网但仍够播" 的正常慢速。
#define BOOK_DL_STALL_ABORT_MS      4000        // 无实质进展持续这么久才判卡死
#define BOOK_DL_STALL_PROGRESS_MIN  (16*1024)   // 期间下载推进 < 此值(<4KB/s)才算"几乎无进展"
#define BOOK_DL_STALL_LOW_WATER     (16*1024)   // 且播放缓冲低于此水位(近 underrun)才触发, 否则是正常反压
#define BOOK_PING_FAIL_MAX      3           // 连续心跳发送失败上限: 达此判 WS 会话死亡, 停播(防空刷屏+防吊住会话)

typedef enum {
    BOOK_IDLE = 0,
    BOOK_WAIT_TTS,     // 等串场词 TTS / 残留音频播完
    BOOK_STREAMING,    // 正在 HTTP 拉流播放正文
} book_state_t;

// ── 播放控制状态机 ──
// 全部 4 个字段(state/pending/stop_req/stop_by_wake)由 _b.lock 保护, 因为它们被 4 个上下文并发访问:
//   WS 任务(audio_book_play/stop) · event 任务(audio_book_on_wake) · book_task · (state 另被 book_ping
//   心跳任务只读)。所有"读-改-写"的状态迁移都必须在 _b.lock 内做, 才能让 play/stop/wake 相互原子可见,
//   关闭"开播请求已发但 book_task 尚未接手"这段窗口里的竞态(评审 P3/P4/P9/P10)。
// 例外(锁外访问, 均安全):
//   ① book_task 的下载/等待/收尾热路径(book_http_recv_cb / book_wait_until / book_task 内 abort/EOF 收尾段)
//      对 stop_req、stop_by_wake、state 是"轮询式只读", 用 volatile 免每块取锁; 最坏多轮询一次, 无害。
//      真正的迁移决策点(cycle-start / establish / cycle-end)才在锁内。
//   ② book_ping_task(心跳任务)在判定 WS 会话死亡时会**无锁写** stop_req=true —— 这是 stop_req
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

    // 心跳定时器: 用私有 esp_timer(单次, 每次发完在心跳任务里续弹), 不挂到共享的 joyinside_timer
    // 链表上。原实现把它作为 joyinside_timer 节点, 由 WS 任务(audio_book_play)与 esp_timer 任务
    // (回调)并发 reset 同一节点, 而 joyinside_timer_reset 非线程安全, 会损坏那条被 chat_timer 等
    // 共用的全局链表(评审P2)。esp_timer 的 start_once/stop 自身线程安全, 从任意上下文调用均安全。
    // ★心跳的 WS 写(esp_websocket_client_send_text 可阻塞达6s)不在 esp_timer 回调里做 —— 否则会独占
    //   全局唯一的 esp_timer 服务任务几秒, 连带把 chat_timer/重连退避/收尾看门狗等所有软定时器一起顺延
    //   (评审M1, 且恰在 WS 拥塞即最需要这些定时器时)。回调只 give ping_sem, 由专用 book_ping_task 取走
    //   后再做真正的 joyinside_book_ping()/ping_fail 判定/续弹, 保证 esp_timer 回调极短非阻塞。
    esp_timer_handle_t ping_timer;
    SemaphoreHandle_t  ping_sem;   // esp_timer 回调 give / book_ping_task 取: 把可阻塞的心跳 WS 写移出定时器任务
    SemaphoreHandle_t  start_sem;  // 触发 book 任务开始一次播放周期(仅唤醒作用; 是否真开播看 pending)
    SemaphoreHandle_t  lock;       // 保护上面的控制状态机 + id/chapter_id/url/msg/include_tts 换手
    TaskHandle_t       task;
    bool inited;

    // ── 断点续播(唤醒打断→对话结束后本地续播, 对齐 US673 的 COMPLETE 续播但从断点而非章头) ──
    long start_off;              // 本轮开播起始字节偏移: 0=从头, >0=Range 断点续拉。book_task cycle-start 读并清零。
    volatile long dl_pos;        // 累计下载位置(dctx->pos)。recv_cb(book_task)单写, on_wake(WS任务)只读;
                                 //   32位对齐 long 读写原子, 不撕裂, 故不入锁。cycle-start 清零。
                                 //   ★存原始下载位置而非"下载-积压": EOF 后 recv_cb 不再调用, 若存差值会冻结在
                                 //   EOF 那刻; 而 dl_pos 冻结在全长、pending 随排空变小, 唤醒时现算 dl_pos-pending 才准。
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
    // 书结束/停播(非唤醒打断)后, 云端常紧接着起一轮对话(如"已到最新一集, 要不要换一个")。arm 一次性
    //   "免唤醒开麦": 待该对话答复播完(0x020d)时由 CIAS 发 0x0114 让 US673 免KWS录音, 用户可直接回话。
    //   唤醒打断(stop_by_wake)不 arm: US673 已被 KWS 唤醒在录音, 无需重复。
    if (!_b.stop_by_wake) cias_arm_book_followup();
}

#define BOOK_DL_LOG_MS 2000   // 下载健康度日志间隔(时间驱动, 不随下载快慢刷屏)

// book_dl_ctx_t: 记录已下发字节数(续传断点)与总长, 供断开后按 Range 续拉。
typedef struct { long pos; int content_len; } book_dl_ctx_t;

// 一行直观的"下载健康度": 实时下载速率 / 播放缓冲余量与升降趋势 / WiFi 信号 / 进度, 约每 BOOK_DL_LOG_MS 一次。
// 怎么读: 下载速率高 + 缓冲"^充足"= 网络给力、稳播; 速率掉 + 缓冲"v告急"= 网络跟不上、即将卡顿播空。
//   缓冲趋势 ^=在涨(下载领先) =持平 v=在降(下载落后于播放)。缓冲到高水位会被反压顶住(健康态), 故常见"持平/充足"。
static void book_dl_health_log(const book_dl_ctx_t *dctx)
{
    static uint64_t last_ms = 0;
    static long     last_pos = 0;
    static int      last_used = -1;
    uint64_t now = joyinside_get_tick_ms();
    if (last_ms != 0 && now - last_ms < BOOK_DL_LOG_MS) return;

    uint64_t dt = now - last_ms;
    // pos 回退(delta<0)=换章/续传起点比上一拍小(静态 last_pos 跨章残留), 速率归0不显负值。
    long dpos = dctx->pos - last_pos;
    if (dpos < 0) dpos = 0;
    int kbps = (last_ms != 0 && dt > 0) ? (int)((long long)dpos * 1000 / 1024 / (long long)dt) : 0;
    int used = cias_play_pending_bytes();
    const char *trend  = (last_used < 0) ? "-" : (used > last_used + 4096 ? "^" : (used < last_used - 4096 ? "v" : "="));
    // 健康度按缓冲绝对量(≈可播秒数, ~16KB/s)判, 不按占反压水位百分比(水位已放大到~2MB, 用百分比会误报)。
    const char *health = (used >= 256*1024) ? "充足" : (used >= 96*1024 ? "偏低" : "告急");
    int prog = (dctx->content_len > 0) ? (int)((long long)dctx->pos * 100 / dctx->content_len) : -1;
    wifi_ap_record_t ap = {0};
    int rssi = (esp_wifi_sta_get_ap_info(&ap) == 0) ? ap.rssi : 0;

    last_ms = now; last_pos = dctx->pos; last_used = used;
    joyinside_log_info("<BOOK-NET> 进度 %d%% (%ld/%dKB) | 下载 %dKB/s | 缓冲 %dKB/%dKB %s%s | 信号 %ddBm",
            prog, dctx->pos / 1024, dctx->content_len / 1024,
            kbps, used / 1024, BOOK_RING_HIGH_WATER / 1024, trend, health, rssi);
}

// ---- HTTP 拉流回调: 逐块(≤PLAY_DATA_MAX_LEN)喂给 US673, 带反压与中止检查 ----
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
            if (dctx) book_dl_health_log(dctx);   // 反压/卡顿期也照常出日志(此时会看到 下载 0KB/s、缓冲满)
            vTaskDelay(pdMS_TO_TICKS(BOOK_POLL_MS));
            if (++guard > BOOK_BACKPRESSURE_MAX) break;
        }
        int chunk = (len - sent) > PLAY_DATA_MAX_LEN ? PLAY_DATA_MAX_LEN : (len - sent);
        cias_send_book_data(buf + sent, chunk);   // 有声书专用: 唤醒/停播后自动丢弃残留, 不喂US673(防杂音)
        sent += chunk;
    }
    if (dctx) {
        dctx->pos = (long)offset + len;   // offset=本块起始的累计偏移, 续传时从 Range 起点续增
        // 只存原始下载位置。播放断点(=dl_pos-环内未送出)延后到 on_wake 现算: EOF 后本回调不再触发,
        //   若在此存差值会冻结在 EOF 那刻(US673 仍在排空、真实播放位置继续前进), 唤醒续播会倒带重播。
        _b.dl_pos = dctx->pos;
        // 首块(offset=0)即得真实总长; 续传块 content_length 是剩余长度, 已设过则不覆盖
        if (dctx->content_len < 0) dctx->content_len = offset + content_length;
        book_dl_health_log(dctx);

        // 卡死主动重连: 缓冲近空 且 下载持续几乎无进展 → 主动中止(非 stop_req), 外层按 Range 续传重连,
        //   省掉干等 esp_http_client 15s 读超时的那段静音。触发条件严, 只在"真要播空"时才动。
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
    return 0;
}

// esp-idf 官方 esp_http_client 流式下载(替代自撸的 hal_http): 从 range_start 断点续传拉 MP3,
// 每读到一块就喂 book_http_recv_cb(其内再切块经 CIAS 喂 US673, 并做反压/中止)。
// 返回 0=本段干净下完(EOF 且数据完整); <0 = 连接失败/读错误/被回调中止 → 交外层 Range 续传重连。
// 用 open/read 而非 perform: 便于按块转发与随时中止; 读缓冲 2KB, 兼顾转发时延与吞吐。
#define BOOK_DL_READ_BUF   2048
static int book_http_download(const char *url, long range_start, book_dl_ctx_t *dctx)
{
    esp_http_client_config_t cfg = {
        .url               = url,
        .timeout_ms        = 15000,                    // 与旧实现读超时(HTTP_DEFAULT_TIMEOUT*3)对齐
        .buffer_size       = BOOK_DL_READ_BUF,
        .crt_bundle_attach = esp_crt_bundle_attach,    // 用 IDF 证书 bundle 校验 https(360buyimg)
        .keep_alive_enable = false,                    // 每段一条连接, 与旧行为一致
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return -1;

    char *buf = malloc(BOOK_DL_READ_BUF);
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
    // 续传必须命中 206: 若服务端忽略 Range 从头发(200), 数据会与已下字节错位, 判失败让外层放弃(避免叠加损坏)。
    if (range_start > 0 && status != 206) {
        joyinside_log_warn("<BOOK-NET> resume expected 206 but got %d, abort", status);
        goto cleanup;
    }
    if (clen <= 0) {   // 无 Content-Length(chunked/未知): 旧实现同样要求必须有, 判失败
        joyinside_log_warn("<BOOK-NET> no Content-Length (clen=%lld), abort", (long long)clen);
        goto cleanup;
    }

    long cur = (range_start > 0) ? range_start : 0;
    while (1) {
        if (_b.stop_req) goto cleanup;                 // 被唤醒/停播: 立刻中止(recv_cb 内也会判)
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
        // start_sem 只表示"可能有活干", 真正的判据是 pending。在同一把 _b.lock 内:
        //   ① 只有 pending 为真才开工(否则本次 sem 是 stop/wake 取消 pending 后的空触发, 跳过);
        //   ② 立即 pending=false 抢下这次请求, stop_req/stop_by_wake 清零开新账,
        //   ③ 抢先把 state 置 WAIT_TTS(非IDLE)—— 使随后到来的 on_wake/stop 能原子观测到"本轮已在进行",
        //      从而正确地置 stop_req 而非落进"state 还是 IDLE → no-op"的盲区(评审P4)。
        //   ④ 锁内 strdup 参数快照, 避免播放中被新的 set_params 释放(use-after-free)。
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
        // [DBG-NET] 每次 hal_http_download(=一次 TCP 连接尝试)前后各打一行, 附本段字节/耗时/吞吐, 便于看
        //   每次下载成功/断开、断开(drop)频率与实时网速; 收尾再打一行整章汇总。grep "<BOOK-NET>" 看全貌。
        book_dl_ctx_t dctx = { .pos = start_off, .content_len = -1 };
        int ret = 0, stall = 0, attempts = 0, drops = 0;
        uint64_t dl_start = joyinside_get_tick_ms();
        while (!_b.stop_req) {
            long before = dctx.pos;
            attempts++;
            uint64_t seg_t0 = joyinside_get_tick_ms();
            joyinside_log_info("<BOOK-NET> GET#%d start from=%ld/%d", attempts, before, dctx.content_len);
            ret = book_http_download(url, (dctx.pos == 0) ? 0 : dctx.pos, &dctx);
            uint64_t seg_ms = joyinside_get_tick_ms() - seg_t0;
            long seg_bytes = dctx.pos - before;
            int seg_kbps = (seg_ms > 0) ? (int)((long long)seg_bytes * 1000 / 1024 / (long long)seg_ms) : 0;
            // 本次连接结果: ret=0 干净下完; ret!=0 = 断开/失败(网络抖动/CDN断连/被中止)。附本段增量/耗时/速率。
            joyinside_log_info("<BOOK-NET> GET#%d end ret=%d +%ldB in %llums (%dKB/s) pos=%ld/%d",
                    attempts, ret, seg_bytes, (unsigned long long)seg_ms, seg_kbps, dctx.pos, dctx.content_len);
            if (ret == 0 || _b.stop_req) break;                       // 整段下完 / 被中止
            if (dctx.content_len > 0 && dctx.pos >= dctx.content_len) { ret = 0; break; }
            if (dctx.pos > before) stall = 0; else stall++;           // 本次重连是否有进展
            drops++;                                                  // 一次真实断开(下面重连或放弃)
            if (stall >= BOOK_DL_MAX_STALL) {
                joyinside_log_warn("<BOOK> resume stalled at %ld/%d, give up (drops=%d)", dctx.pos, dctx.content_len, drops);
                break;
            }
            joyinside_log_warn("<BOOK> stream dropped at %ld/%d, resume by Range (drop#%d)", dctx.pos, dctx.content_len, drops);
            vTaskDelay(pdMS_TO_TICKS(BOOK_DL_RESUME_DELAY_MS));
        }
        // [DBG-NET] 整章下载汇总: 总字节/总长、连接尝试次数、断开次数(=失败频率)、总耗时、平均吞吐、终态。
        uint64_t dl_ms = joyinside_get_tick_ms() - dl_start;
        int avg_kbps = (dl_ms > 0) ? (int)((long long)dctx.pos * 1000 / 1024 / (long long)dl_ms) : 0;
        joyinside_log_info("<BOOK-NET> chapter summary: %ld/%dB attempts=%d drops=%d in %llums avg=%dKB/s ret=%d aborted=%d",
                dctx.pos, dctx.content_len, attempts, drops, (unsigned long long)dl_ms, avg_kbps, ret, _b.stop_req);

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
                book_send_stop(id, cid, false);
            }
            // 实验C(唤醒不擅自宣布停): 唤醒中止时【不上报 AUDIO_BOOK_STOP】——不告诉服务端"书已停",
            //   让智能体据用户话音意图决定: "停止播放"→服务端下发 AUDIO_BOOK_STOP(b_stop_func→audio_book_stop
            //   清 resume_pending, 书真停) ; 闲聊→COMPLETE 触发本地断点续播 ; "下一章"→服务端下发 AUDIO_BOOK_PLAY。
            //   代价: 唤醒瞬间不再同步进度(进度改由真正停或续播承担); 待上板验证服务端是否据此下发停播指令。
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

// esp_timer 回调(运行在全局 esp_timer 服务任务): 必须极短非阻塞 —— 只 give ping_sem 唤醒 book_ping_task,
// 真正可阻塞的心跳 WS 写在那个任务里做(评审M1)。绝不在此直接 joyinside_book_ping()。
static void book_ping_timer_cb(void *arg)
{
    (void)arg;
    if (_b.ping_sem) xSemaphoreGive(_b.ping_sem);
}

// 心跳任务: 每次被 esp_timer 回调 give 唤醒, 做一次上行心跳并维持会话静默窗口, 然后续弹 esp_timer。
// 用独立任务(而非 esp_timer 回调)承载, 是因为 joyinside_book_ping()→WS send_text 可阻塞达 6s, 放在
// esp_timer 回调里会饿死全系统软定时器(评审M1)。停播/中止后不再续弹, 心跳自然停摆。
// 收到开播事件每 ≤2s 上行一次(见 book_ping_rearm 的 BOOK_PING_INTERVAL_MS)。
static void book_ping_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (xSemaphoreTake(_b.ping_sem, portMAX_DELAY) != pdTRUE) continue;
        // 心跳停摆条件: 书真的结束(IDLE 且无待播章)或真·中止(stop_req 且无待播章)。
        //   ★切章时 audio_book_play 会同时置 stop_req=true + pending=true —— 此时**不能**停心跳,
        //     否则从旧章收尾到新章 cycle-start 重启心跳之间(旧章 drain 可达数秒)会 >2s 无心跳, 被服务端
        //     判失联而 close(实测 <BPING> 4143ms + 服务端主动 close)。故仅在 !pending 时才真正停。
        if ((_b.state == BOOK_IDLE || _b.stop_req) && !_b.pending) continue;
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
    // 优先级 4: 必须低于 joyinside WS 客户端任务(task_prio=5)。否则二者同级, 有声书拉流的
    // TLS 解密/CIAS 喂数据会与 WS 收发抢 CPU, 使 WS 的 ping/pong 与收包被饿死(日志表现为心跳
    // 响应先出现数秒空档再批量补齐), 极端时连续 45s 收不到 PONG → WS 掉线。降到 4 让 WS 收发
    // 始终抢占有声书下载; 有声书有 256KB 环形缓冲+反压兜底, 让出 CPU 不会欠载(WS 平时很闲)。
    BaseType_t r = xTaskCreatePinnedToCoreWithCaps(book_task, "book", BOOK_TASK_STACK,
            NULL, 4, &_b.task, tskNO_AFFINITY, MALLOC_CAP_SPIRAM);
    if (r != pdPASS || !_b.task) {
        joyinside_log_err("<BOOK> create task failed");
        return -1;
    }
    // 心跳任务: 承载可阻塞的 WS 写(见 book_ping_task/评审M1)。优先级 5(与 WS 客户端任务同级), 高于 book
    // 下载任务(4), 使心跳不被 prio-4 拉流饿死; 平时阻塞在 ping_sem 上, 仅被 esp_timer 回调唤醒时才跑。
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

// 开播(JOYINSIDE_CLOUD_BOOK_PLAY 事件): 起心跳 + 触发 book 任务
// 只登记"有新章待播"(pending) 并唤醒 book_task; 是否真开播、播哪一章都由 book_task 在锁内接手时决定。
// 这样 stop/wake 在 book_task 接手前到达也能原子取消(见 audio_book_stop / audio_book_on_wake)。
int audio_book_play(void)
{
    if (book_lazy_init() != 0) return JOYINSIDE_ERR_FAIL;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    if (_b.pending)   // 上一次 pending 尚未被 book_task 接手就又来一章(App 快速切章): 后者覆盖前者(评审P9)
        joyinside_log_warn("<BOOK> new play supersedes a not-yet-started chapter");
    book_resume_ctx_clear_locked();   // 服务端明确开播新章 → 作废任何待续播(防和续播打架)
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
    book_resume_ctx_clear_locked();   // 显式停播(如"停止播放"指令) → 作废待续播, 不再自动回到书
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
        // 快照续播上下文: 对话结束(COMPLETE)后 audio_book_resume 据此从断点续播。断点=真实播放位置,
        //   此刻现算 dl_pos-环内未送出(而非用采样值): EOF 后 recv_cb 早停、US673 仍在排空, 只有现算才准,
        //   否则续播会从 EOF 那刻的旧位置倒带重播(下载已100%却又从66%重下即此bug)。url/id/chapter_id 为当前章。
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

// 断点续播: 由 e_complete_func(对话 COMPLETE)调用。若之前唤醒打断过书(resume_pending 为真且未被
// 新书/显式停播作废), 把快照上下文塞回播放槽, 从断点(resume_off)不带串场词续拉, 走正常 book_task 周期
// (会先等对话残留 TTS 播完再从断点 Range 续拉)。非续播场景(resume_pending=false)为纯 no-op。
int audio_book_resume(void)
{
    if (!_b.inited) return JOYINSIDE_ERR_OK;
    long off = 0; int trig = 0;
    xSemaphoreTake(_b.lock, portMAX_DELAY);
    if (_b.resume_pending && _b.resume_url && _b.resume_id && _b.resume_cid) {
        free(_b.url); free(_b.id); free(_b.chapter_id);
        _b.url = _b.resume_url; _b.id = _b.resume_id; _b.chapter_id = _b.resume_cid;  // 移交所有权, 不再 strdup
        _b.resume_url = _b.resume_id = _b.resume_cid = NULL;
        _b.start_off   = _b.resume_off;   // book_task cycle-start 取此值 → 首个 GET 用 Range 从断点续拉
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
