#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_heap_caps.h"
#include "lwip/sockets.h"
#include "joyinside_log.h"
#include "esp_system.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "board.h"

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <sys/time.h>
#include <errno.h>

#include "udp_record.h"

#define UDP_REC_LOG_I(fmt, ...)   joyinside_log_info(fmt, ##__VA_ARGS__)
#define UDP_REC_LOG_W(fmt, ...)   joyinside_log_warn(fmt, ##__VA_ARGS__)
#define UDP_REC_LOG_E(fmt, ...)   joyinside_log_err(fmt, ##__VA_ARGS__)

#define UDP_REC_MALLOC(sz)        heap_caps_malloc((sz), MALLOC_CAP_SPIRAM)
#define UDP_REC_FREE(p)           heap_caps_free(p)
#define UDP_REC_NOW_MS()          ((uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS))

#define UDP_HEARTBEAT_PORT        3333
#define UDP_AUDIO_PORT_BASE       3334
#define UDP_HB_TIMEOUT_MS         3000
#define UDP_NO_RECORD_RESTART_MS  60000
#define UDP_HB_RECV_BUF           64
#define UDP_AUDIO_SNDBUF_BYTES    (64 * 1024)

/* 多通道音频包协议：
 *   [0..3] : uint32 LE 序列号
 *   [4]    : uint8  通道数（当前 MIC_CHANNELS）
 *   [5]    : uint8  保留
 *   [6..N] : TDM 交错 PCM int16 LE（ch0, ch1, ch2, ch3...）
 *   N = 6 + MIC_CHANNELS * MIC_CHUNK_SAMPLES * sizeof(int16_t) */
#define UDP_PKT_HDR_SIZE          6

/* 录音采集参数：与 board 中 ES7210 TDM 配置匹配 */
#define MIC_SAMPLE_RATE           16000
#define MIC_CHANNELS              4
#define MIC_CHUNK_SAMPLES         512   /* 每通道每次读取的样本数 = 32ms@16k */
#define UDP_MONO_MAX_BYTES        1024  /* 单 UDP 包最多承载的 mono PCM 字节数 */

#define RECORD_WIFI_SSID "1705大南山_2.4G"
#define RECORD_WIFI_PASS "12345678"

typedef struct {
    bool inited;
    volatile bool running;
    volatile bool enabled;
    volatile bool pc_recording;

    int audio_sock;
    int hb_sock;
    TaskHandle_t hb_task;
    TaskHandle_t cap_task;
    EventGroupHandle_t exit_events;

    struct sockaddr_in peer;
    bool peer_known;

    volatile uint32_t last_hb_ms;
    volatile uint32_t last_record_ms;

    uint32_t seq_raw;
    uint8_t *pkt_raw;
    int16_t *mic_buf;
    int16_t *ch0_buf;           /* ch0 监听：单通道 mono 缓冲 */
    volatile bool ch0_monitor;  /* PC 请求 ch0 从 SPK 输出 */
    /* 启动预热：从 STOP→START 后先空读 N 帧不发，给 lwIP 内存池就绪时间 */
    uint8_t warmup_frames;
} udp_record_ctx_t;

static udp_record_ctx_t g_ctx = {
    .audio_sock = -1,
    .hb_sock = -1,
};

#define EVT_HB_EXITED  (1 << 0)
#define EVT_CAP_EXITED (1 << 1)
#define EVT_ALL_EXITED (EVT_HB_EXITED | EVT_CAP_EXITED)

static void reset_session_state(void)
{
    g_ctx.peer_known = false;
    g_ctx.pc_recording = false;
    g_ctx.last_hb_ms = 0;
    /* last_record_ms 置当前时间：60s 无录音重启保护从 enabled=true 即开始计时，
     * 避免 PC 从未发 rec=1 时设备永远卡在录音模式。 */
    g_ctx.last_record_ms = UDP_REC_NOW_MS();
    g_ctx.seq_raw = 0;
    g_ctx.warmup_frames = 0;
    g_ctx.ch0_monitor = false;
}

#define WIFI_RECONNECT_MAX_MS  30000

static void udp_record_wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    static int reconnect_count = 0;

    if (event_base == WIFI_EVENT) {
        if (event_id == WIFI_EVENT_STA_START) {
            UDP_REC_LOG_I("record wifi sta start");
            reconnect_count = 0;
            esp_wifi_connect();
        } else if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
            wifi_event_sta_disconnected_t *event = (wifi_event_sta_disconnected_t *)event_data;
            int delay_ms = 1000 << reconnect_count;
            if (delay_ms > WIFI_RECONNECT_MAX_MS) delay_ms = WIFI_RECONNECT_MAX_MS;
            reconnect_count++;
            UDP_REC_LOG_W("record wifi disconnected, reason=%d, reconnect in %d ms (attempt %d)",
                          event ? event->reason : -1, delay_ms, reconnect_count);
            vTaskDelay(pdMS_TO_TICKS(delay_ms));
            esp_wifi_connect();
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        reconnect_count = 0;
        UDP_REC_LOG_I("record wifi got ip: " IPSTR, IP2STR(&event->ip_info.ip));
    }
}

void udp_record_wifi_start(void)
{
    esp_netif_init();
    esp_event_loop_create_default();
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &udp_record_wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &udp_record_wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));

    wifi_config_t wifi_config = {0};
    strncpy((char *)wifi_config.sta.ssid, RECORD_WIFI_SSID, sizeof(wifi_config.sta.ssid) - 1);
    strncpy((char *)wifi_config.sta.password, RECORD_WIFI_PASS, sizeof(wifi_config.sta.password) - 1);
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
}

static inline bool audio_link_active(void)
{
    if (!g_ctx.inited) { return false; }
    if (!g_ctx.enabled) { return false; }
    if (!g_ctx.peer_known) { return false; }
    if (!g_ctx.pc_recording) { return false; }
    uint32_t elapsed = UDP_REC_NOW_MS() - g_ctx.last_hb_ms;
    if (elapsed >= UDP_HB_TIMEOUT_MS) { return false; }
    return true;
}

static void heartbeat_task(void *arg)
{
    (void)arg;

    char buf[UDP_HB_RECV_BUF];
    struct sockaddr_in src;
    socklen_t slen = sizeof(src);

    while (g_ctx.running) {
        int n = recvfrom(g_ctx.hb_sock, buf, sizeof(buf), 0, (struct sockaddr *)&src, &slen);
        if (n < 0 && (errno == EBADF || errno == ENOTSOCK)) {
            break;
        }

        if (g_ctx.enabled) {
            if ((UDP_REC_NOW_MS() - g_ctx.last_record_ms) >= UDP_NO_RECORD_RESTART_MS) {
                UDP_REC_LOG_W("udp_record: no record over %d ms, reboot", UDP_NO_RECORD_RESTART_MS);
                esp_restart();
            }
        }

        if (n <= 0 || !g_ctx.enabled) {
            continue;
        }

        bool ip_changed = !g_ctx.peer_known || (g_ctx.peer.sin_addr.s_addr != src.sin_addr.s_addr);
        g_ctx.peer.sin_family = AF_INET;
        g_ctx.peer.sin_addr.s_addr = src.sin_addr.s_addr;
        g_ctx.peer.sin_port = htons(UDP_AUDIO_PORT_BASE);
        g_ctx.peer_known = true;
        g_ctx.last_hb_ms = UDP_REC_NOW_MS();

        if (ip_changed) {
            UDP_REC_LOG_I("udp_record: PC locked %s -> :%d", inet_ntoa(src.sin_addr), UDP_AUDIO_PORT_BASE);
        }

        /* 回复心跳确认：1 字节 0xAA，让 PC 知道通信已建立 */
        uint8_t ack = 0xAA;
        sendto(g_ctx.hb_sock, &ack, 1, 0, (struct sockaddr *)&src, slen);

        /* 心跳包协议（最小 2 字节）：
         *   buf[0] : 保留
         *   buf[1] : 录音开关（0=停，非 0=录）
         *   buf[2] : 重启命令（非 0=立即重启）
         *   buf[3] : ch0 监听开关（非 0=ch0 从 SPK 输出） */
        if (n > 1) {
            bool rec = (buf[1] != 0);
            if (rec) {
                g_ctx.last_record_ms = UDP_REC_NOW_MS();
            }
            if (rec != g_ctx.pc_recording) {
                g_ctx.pc_recording = rec;
                if (rec) {
                    g_ctx.warmup_frames = 2;   /* 约 64ms 预热，消除 lwIP 启动抖动 */
                }
                UDP_REC_LOG_I("udp_record: pc %s (enabled=%d inited=%d peer=%s)",
                              rec ? "START" : "STOP", g_ctx.enabled, g_ctx.inited,
                              inet_ntoa(g_ctx.peer.sin_addr));
            }
        }

        if (n > 3) {
            g_ctx.ch0_monitor = (buf[3] != 0);
        }

        if (n > 2 && buf[2] != 0) {
            UDP_REC_LOG_W("udp_record: reboot by gui heartbeat cmd");
            esp_restart();
        }
    }

    xEventGroupSetBits(g_ctx.exit_events, EVT_HB_EXITED);
    vTaskDelete(NULL);
}

/* 从 mic_buf 提取音频并构建 UDP 包。
 * board_input_data 返回的已经是 TDM 交错格式（ch0, ch1, ..., ch0, ch1, ...），
 * 直接 memcpy 即可；如果将来 board 层格式变化，只需改此函数。 */
static void udp_record_build_audio_pkt(uint8_t *pkt, const int16_t *mic_buf,
                                       uint32_t seq)
{
    /* 包头：4 字节 seq LE + 1 字节 channels + 1 字节保留 */
    memcpy(pkt, &seq, sizeof(seq));
    pkt[4] = MIC_CHANNELS;
    pkt[5] = 0;

    /* board_input_data 已返回 TDM 交错 PCM，直接拷贝到 payload */
    memcpy(pkt + UDP_PKT_HDR_SIZE, mic_buf,
           MIC_CHANNELS * MIC_CHUNK_SAMPLES * sizeof(int16_t));
}

static void capture_task(void *arg)
{
    (void)arg;
    const int frame_bytes = MIC_CHUNK_SAMPLES * MIC_CHANNELS * (int)sizeof(int16_t);
    const int payload_bytes = UDP_PKT_HDR_SIZE + MIC_CHANNELS * MIC_CHUNK_SAMPLES * (int)sizeof(int16_t);

    UDP_REC_LOG_I("udp_record: capture_task running, frame=%d bytes, payload=%d, channels=%d",
                  frame_bytes, payload_bytes, MIC_CHANNELS);

    while (g_ctx.running) {
        int rd = board_input_data(g_ctx.mic_buf, frame_bytes);
        if (rd != 0) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }

        /* ch0 监听：从 TDM 交错中提取 ch0 送 SPK */
        if (g_ctx.ch0_monitor) {
            for (int i = 0; i < MIC_CHUNK_SAMPLES; i++) {
                g_ctx.ch0_buf[i] = g_ctx.mic_buf[i * MIC_CHANNELS];
            }
            board_output_data(g_ctx.ch0_buf, MIC_CHUNK_SAMPLES * sizeof(int16_t));
        }

        if (!audio_link_active()) {
            static uint32_t last_log = 0;
            uint32_t now = UDP_REC_NOW_MS();
            if (now - last_log >= 2000) {
                UDP_REC_LOG_W("audio_link inactive: inited=%d enabled=%d peer_known=%d pc_rec=%d hb_elapsed=%u",
                              g_ctx.inited, g_ctx.enabled, g_ctx.peer_known, g_ctx.pc_recording,
                              (unsigned)(now - g_ctx.last_hb_ms));
                last_log = now;
            }
            continue;
        }

        if (g_ctx.warmup_frames > 0) {
            g_ctx.warmup_frames--;
            continue;
        }

        /* 构建音频包 */
        udp_record_build_audio_pkt(g_ctx.pkt_raw, g_ctx.mic_buf, g_ctx.seq_raw);

        int rr = sendto(g_ctx.audio_sock, g_ctx.pkt_raw, payload_bytes, 0,
                        (struct sockaddr *)&g_ctx.peer, sizeof(g_ctx.peer));
        if (rr < 0) {
            UDP_REC_LOG_W("udp_record sendto fail errno=%d", errno);
        }

        g_ctx.seq_raw++;
    }

    xEventGroupSetBits(g_ctx.exit_events, EVT_CAP_EXITED);
    vTaskDelete(NULL);
}

static bool udp_record_socket_init(void)
{
    g_ctx.audio_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (g_ctx.audio_sock < 0) {
        UDP_REC_LOG_E("udp_record: audio socket fail %d", errno);
        return false;
    }
    int sndbuf = UDP_AUDIO_SNDBUF_BYTES;
    setsockopt(g_ctx.audio_sock, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));

    g_ctx.hb_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (g_ctx.hb_sock < 0) {
        UDP_REC_LOG_E("udp_record: hb socket fail %d", errno);
        return false;
    }

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_port = htons(UDP_HEARTBEAT_PORT),
    };
    if (bind(g_ctx.hb_sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        UDP_REC_LOG_E("udp_record: hb bind fail %d", errno);
        return false;
    }

    struct timeval tv = {.tv_sec = 0, .tv_usec = 200 * 1000};
    setsockopt(g_ctx.hb_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return true;
}

static bool udp_record_tasks_start(void)
{
    g_ctx.running = true;
    if (xTaskCreate(heartbeat_task, "udp_hb", 3072, NULL, 5, &g_ctx.hb_task) != pdPASS) {
        UDP_REC_LOG_E("udp_record: create hb task fail");
        return false;
    }
    if (xTaskCreate(capture_task, "udp_cap", 4096, NULL, 6, &g_ctx.cap_task) != pdPASS) {
        UDP_REC_LOG_E("udp_record: create capture task fail");
        return false;
    }
    return true;
}

static void udp_record_close_resources(void);

static void udp_record_join_tasks(void)
{
    /* 让两个任务自己跑完循环退出：设 running=false + 关 hb socket 唤醒 recvfrom。
     * capture_task 没有阻塞 syscall，靠 running 标志自然退出。
     * 初始化失败路径可能没有任务在跑，需防御性检查。 */
    g_ctx.running = false;
    if (g_ctx.hb_sock >= 0) { close(g_ctx.hb_sock); g_ctx.hb_sock = -1; }

    if (g_ctx.exit_events && (g_ctx.hb_task || g_ctx.cap_task)) {
        EventBits_t bits = xEventGroupWaitBits(g_ctx.exit_events, EVT_ALL_EXITED,
                                               pdTRUE, pdTRUE, pdMS_TO_TICKS(1000));
        if ((bits & EVT_ALL_EXITED) != EVT_ALL_EXITED) {
            UDP_REC_LOG_W("udp_record: tasks did not exit in time (bits=0x%x)", (unsigned)bits);
        }
    }
    g_ctx.hb_task = NULL;
    g_ctx.cap_task = NULL;
}

static bool udp_record_open_resources(void)
{
    UDP_REC_LOG_I("open_resources: inited=%d enabled=%d", g_ctx.inited, g_ctx.enabled);
    if (g_ctx.inited) return true;

    if (g_ctx.exit_events) { vEventGroupDelete(g_ctx.exit_events); }
    g_ctx.exit_events = xEventGroupCreate();
    if (!g_ctx.exit_events) {
        UDP_REC_LOG_E("udp_record: OOM at exit_events");
        return false;
    }

    g_ctx.pkt_raw = (uint8_t *)UDP_REC_MALLOC(UDP_PKT_HDR_SIZE + MIC_CHANNELS * MIC_CHUNK_SAMPLES * sizeof(int16_t));
    if (!g_ctx.pkt_raw) {
        UDP_REC_LOG_E("udp_record: OOM at pkt_raw");
        udp_record_close_resources();
        return false;
    }
    g_ctx.mic_buf = (int16_t *)UDP_REC_MALLOC(MIC_CHUNK_SAMPLES * MIC_CHANNELS * sizeof(int16_t));
    if (!g_ctx.mic_buf) {
        UDP_REC_LOG_E("udp_record: OOM at mic_buf");
        udp_record_close_resources();
        return false;
    }
    g_ctx.ch0_buf = (int16_t *)UDP_REC_MALLOC(MIC_CHUNK_SAMPLES * sizeof(int16_t));
    if (!g_ctx.ch0_buf) {
        UDP_REC_LOG_E("udp_record: OOM at ch0_buf");
        udp_record_close_resources();
        return false;
    }

    if (!udp_record_socket_init()) {
        udp_record_close_resources();
        return false;
    }

    if (!udp_record_tasks_start()) {
        udp_record_close_resources();
        return false;
    }

    g_ctx.inited = true;
    UDP_REC_LOG_I("udp_record: resources ready (waiting PC heartbeat)");
    return true;
}

static void udp_record_close_resources(void)
{
    UDP_REC_LOG_I("close_resources: inited=%d enabled=%d", g_ctx.inited, g_ctx.enabled);

    udp_record_join_tasks();

    if (g_ctx.audio_sock >= 0) { close(g_ctx.audio_sock); g_ctx.audio_sock = -1; }
    if (g_ctx.pkt_raw) { UDP_REC_FREE(g_ctx.pkt_raw); g_ctx.pkt_raw = NULL; }
    if (g_ctx.mic_buf) { UDP_REC_FREE(g_ctx.mic_buf); g_ctx.mic_buf = NULL; }
    if (g_ctx.ch0_buf) { UDP_REC_FREE(g_ctx.ch0_buf); g_ctx.ch0_buf = NULL; }
    if (g_ctx.exit_events) { vEventGroupDelete(g_ctx.exit_events); g_ctx.exit_events = NULL; }

    g_ctx.inited = false;
}

/* NVS：持久化"录音模式接管"标志。
 * 用独立 namespace，不和业务 KV 共用，避免任何耦合。 */
#define UDP_REC_NVS_NS   "udp_rec"
#define UDP_REC_NVS_KEY  "takeover"

static bool udp_record_nvs_read_takeover(void)
{
    nvs_handle_t h;
    if (nvs_open(UDP_REC_NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    uint8_t v = 0;
    esp_err_t r = nvs_get_u8(h, UDP_REC_NVS_KEY, &v);
    nvs_close(h);
    return (r == ESP_OK) && (v != 0);
}

static void udp_record_nvs_write_takeover(bool on)
{
    nvs_handle_t h;
    if (nvs_open(UDP_REC_NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, UDP_REC_NVS_KEY, on ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
}

bool udp_record_should_takeover(void)
{
    /* 业务 main 在调用 nvs_flash_init 之前会先问一次，这里自己保证 NVS 初始化一次 */
    static bool nvs_ready = false;
    if (!nvs_ready) {
        esp_err_t ret = nvs_flash_init();
        if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
            nvs_flash_erase();
            nvs_flash_init();
        }
        nvs_ready = true;
    }
    return udp_record_nvs_read_takeover();
}

void udp_record_set_enable(bool enable)
{
    /* 无论 enable 还是 disable，最终都走 esp_restart()：
     *  enable  -> 写 NVS 标志后重启进纯录音模式；
     *  disable -> 清 NVS 标志后重启回到正常业务。
     * 录音模式下不可能在运行中优雅关闭资源再回到业务——直接重启最简单可靠。 */
    udp_record_nvs_write_takeover(enable);
    UDP_REC_LOG_W("udp_record: set_enable(%d) -> flag persisted, reboot", enable);
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
}

/* 仅供本文件内 app_main 路径使用：真正去打资源、起任务。 */
static void udp_record_enable_locally(void)
{
    if (g_ctx.enabled) return;
    if (!udp_record_open_resources()) {
        return;
    }
    reset_session_state();
    g_ctx.enabled = true;
    UDP_REC_LOG_I("udp_record: ENABLED (record-only)");
}

void udp_record_init(void)
{
    udp_record_wifi_start();
    udp_record_enable_locally();
}

void udp_record_app_main(void)
{
    UDP_REC_LOG_I("udp_record: record-only app_main start");

    /* NVS：WiFi 驱动需要 */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    /* 进入录音模式立即清掉接管标志：
     * 任何方式下一次重启（断电、60s 无录音、手动）都回到正常业务，
     * 避免一旦串口触发就反复回到录音模式。 */
    udp_record_nvs_write_takeover(false);

    board_init();
    board_start();

    udp_record_wifi_start();

    /* only-mode 入口本身就意味着开机即录，本地直接打开资源（不能再调
     * udp_record_set_enable(true)，否则会陷入 reboot 循环）。 */
    udp_record_enable_locally();

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}