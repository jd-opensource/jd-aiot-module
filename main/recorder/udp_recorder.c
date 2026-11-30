/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/ringbuf.h"

#include "esp_heap_caps.h"
#include "lwip/sockets.h"

#include "joyinside_log.h"
#include "wifi_manager.h"

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <sys/time.h>

#include "udp_recorder.h"

#define REC_LOG_I(fmt, ...)   joyinside_log_info(fmt, ##__VA_ARGS__)
#define REC_LOG_W(fmt, ...)   joyinside_log_warn(fmt, ##__VA_ARGS__)
#define REC_LOG_E(fmt, ...)   joyinside_log_err(fmt, ##__VA_ARGS__)

#define REC_NOW_MS()          ((uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS))

#define HB_PORT               3333
#define AUDIO_PORT            3334
#define HB_TIMEOUT_MS         3000          /* 超过此时间没收到心跳即视为停录 */
#define HB_RECV_BUF           64
#define AUDIO_SNDBUF_BYTES    (64 * 1024)
#define RINGBUF_BYTES         (64 * 1024)   /* PSRAM 发送环形缓冲 */

/* 音频包头（8 字节），与 PC 工具对齐：
 *   [0..3] uint32 LE seq（每路独立）
 *   [4]    stream_id：0=raw  1=afe
 *   [5]    channels
 *   [6]    flags：bit0=本包含唤醒标记
 *   [7]    保留=0 */
#define PKT_HDR_SIZE          8
#define STREAM_RAW            0
#define STREAM_AFE            1
#define FLAG_WAKEUP           0x01

typedef struct {
    bool inited;
    volatile bool peer_known;
    volatile bool pc_recording;
    volatile uint32_t last_hb_ms;

    int audio_sock;
    int hb_sock;
    struct sockaddr_in peer;

    RingbufHandle_t ringbuf;

    uint32_t seq_raw;
    uint32_t seq_afe;
    volatile bool wakeup_pending;

    /* 两路各自的组包暂存，分别只被一个任务（feed_Task / w_detect_Task）访问，无需加锁 */
    uint8_t *raw_pkt;
    int raw_pkt_cap;
    uint8_t *afe_pkt;
    int afe_pkt_cap;
} recorder_ctx_t;

static recorder_ctx_t g_rec = {
    .audio_sock = -1,
    .hb_sock = -1,
};

bool udp_recorder_is_recording(void)
{
    if (!g_rec.inited || !g_rec.peer_known || !g_rec.pc_recording) {
        return false;
    }
    if ((REC_NOW_MS() - g_rec.last_hb_ms) >= HB_TIMEOUT_MS) {
        return false;
    }
    return true;
}

/* 确保暂存缓冲够大，按需在 PSRAM 上扩容（feed 帧大小一次运行内固定，几乎只分配一次）。 */
static uint8_t *ensure_cap(uint8_t **pbuf, int *pcap, int need)
{
    if (*pbuf && *pcap >= need) {
        return *pbuf;
    }
    if (*pbuf) {
        heap_caps_free(*pbuf);
        *pbuf = NULL;
        *pcap = 0;
    }
    *pbuf = (uint8_t *)heap_caps_malloc(need, MALLOC_CAP_SPIRAM);
    if (*pbuf) {
        *pcap = need;
    }
    return *pbuf;
}

static void send_to_ringbuf(const uint8_t *pkt, int len)
{
    /* 非阻塞写入：满则直接丢，绝不阻塞实时音频任务 */
    if (xRingbufferSend(g_rec.ringbuf, pkt, len, 0) != pdTRUE) {
        static uint32_t last_log = 0;
        uint32_t now = REC_NOW_MS();
        if (now - last_log >= 2000) {
            REC_LOG_W("udp_recorder: ringbuf full, drop pkt(%d)", len);
            last_log = now;
        }
    }
}

void udp_recorder_feed_raw(const int16_t *buf, int samples_per_ch, int channels)
{
    if (!udp_recorder_is_recording()) {
        return;
    }
    int payload = samples_per_ch * channels * (int)sizeof(int16_t);
    int total = PKT_HDR_SIZE + payload;
    uint8_t *pkt = ensure_cap(&g_rec.raw_pkt, &g_rec.raw_pkt_cap, total);
    if (!pkt) {
        return;
    }
    uint32_t seq = g_rec.seq_raw++;
    memcpy(pkt, &seq, sizeof(seq));
    pkt[4] = STREAM_RAW;
    pkt[5] = (uint8_t)channels;
    pkt[6] = 0;
    pkt[7] = 0;
    memcpy(pkt + PKT_HDR_SIZE, buf, payload);
    send_to_ringbuf(pkt, total);
}

void udp_recorder_feed_afe(const int16_t *buf, int bytes)
{
    if (!udp_recorder_is_recording()) {
        return;
    }
    int total = PKT_HDR_SIZE + bytes;
    uint8_t *pkt = ensure_cap(&g_rec.afe_pkt, &g_rec.afe_pkt_cap, total);
    if (!pkt) {
        return;
    }
    uint32_t seq = g_rec.seq_afe++;
    memcpy(pkt, &seq, sizeof(seq));
    pkt[4] = STREAM_AFE;
    pkt[5] = 1;
    pkt[6] = 0;
    if (g_rec.wakeup_pending) {
        g_rec.wakeup_pending = false;
        pkt[6] = FLAG_WAKEUP;
    }
    pkt[7] = 0;
    memcpy(pkt + PKT_HDR_SIZE, buf, bytes);
    send_to_ringbuf(pkt, total);
}

void udp_recorder_mark_wakeup(void)
{
    if (!g_rec.inited) {
        return;
    }
    g_rec.wakeup_pending = true;
}

static void sender_task(void *arg)
{
    (void)arg;
    while (1) {
        size_t len = 0;
        uint8_t *item = (uint8_t *)xRingbufferReceive(g_rec.ringbuf, &len, pdMS_TO_TICKS(500));
        if (!item) {
            continue;
        }
        if (g_rec.peer_known) {
            int r = sendto(g_rec.audio_sock, item, len, 0,
                           (struct sockaddr *)&g_rec.peer, sizeof(g_rec.peer));
            if (r < 0) {
                static uint32_t last_log = 0;
                uint32_t now = REC_NOW_MS();
                if (now - last_log >= 2000) {
                    REC_LOG_W("udp_recorder: sendto fail errno=%d", errno);
                    last_log = now;
                }
            }
        }
        vRingbufferReturnItem(g_rec.ringbuf, item);
    }
}

static bool sockets_init(void)
{
    g_rec.audio_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (g_rec.audio_sock < 0) {
        REC_LOG_E("udp_recorder: audio socket fail %d", errno);
        return false;
    }
    int sndbuf = AUDIO_SNDBUF_BYTES;
    setsockopt(g_rec.audio_sock, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));

    g_rec.hb_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (g_rec.hb_sock < 0) {
        REC_LOG_E("udp_recorder: hb socket fail %d", errno);
        return false;
    }
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_port = htons(HB_PORT),
    };
    if (bind(g_rec.hb_sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        REC_LOG_E("udp_recorder: hb bind fail %d", errno);
        return false;
    }
    struct timeval tv = {.tv_sec = 0, .tv_usec = 300 * 1000};
    setsockopt(g_rec.hb_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return true;
}

static void manager_task(void *arg)
{
    (void)arg;

    /* 等 WiFi 就绪后再建 socket（业务网络栈已起来，复用即可） */
    while (!wifi_manager_is_connected()) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    if (!sockets_init()) {
        REC_LOG_E("udp_recorder: sockets_init failed, recorder disabled");
        vTaskDeleteWithCaps(NULL);
        return;
    }

    g_rec.ringbuf = xRingbufferCreateWithCaps(RINGBUF_BYTES, RINGBUF_TYPE_NOSPLIT, MALLOC_CAP_SPIRAM);
    if (!g_rec.ringbuf) {
        REC_LOG_E("udp_recorder: ringbuf create failed");
        vTaskDeleteWithCaps(NULL);
        return;
    }

    /* 任务栈放 PSRAM，省内部 RAM */
    if (xTaskCreatePinnedToCoreWithCaps(sender_task, "rec_send", 4096, NULL, 4, NULL,
                                        tskNO_AFFINITY, MALLOC_CAP_SPIRAM) != pdPASS) {
        REC_LOG_E("udp_recorder: create sender task failed");
        vTaskDeleteWithCaps(NULL);
        return;
    }

    g_rec.inited = true;
    REC_LOG_I("udp_recorder: ready, listening heartbeat on :%d", HB_PORT);

    /* 心跳监听循环 */
    char buf[HB_RECV_BUF];
    struct sockaddr_in src;
    socklen_t slen = sizeof(src);
    while (1) {
        int n = recvfrom(g_rec.hb_sock, buf, sizeof(buf), 0, (struct sockaddr *)&src, &slen);
        if (n <= 0) {
            continue;
        }

        bool ip_changed = !g_rec.peer_known || (g_rec.peer.sin_addr.s_addr != src.sin_addr.s_addr);
        g_rec.peer.sin_family = AF_INET;
        g_rec.peer.sin_addr.s_addr = src.sin_addr.s_addr;
        g_rec.peer.sin_port = htons(AUDIO_PORT);
        g_rec.peer_known = true;
        g_rec.last_hb_ms = REC_NOW_MS();

        if (ip_changed) {
            REC_LOG_I("udp_recorder: PC locked %s -> :%d", inet_ntoa(src.sin_addr), AUDIO_PORT);
        }

        /* 回 1 字节 0xAA，让 PC 知道通信已建立 */
        uint8_t ack = 0xAA;
        sendto(g_rec.hb_sock, &ack, 1, 0, (struct sockaddr *)&src, slen);

        /* 心跳：buf[1] 录音开关（0=停，非 0=录） */
        if (n > 1) {
            bool rec = (buf[1] != 0);
            if (rec != g_rec.pc_recording) {
                g_rec.pc_recording = rec;
                if (rec) {
                    /* 开录：复位序号与唤醒标记 */
                    g_rec.seq_raw = 0;
                    g_rec.seq_afe = 0;
                    g_rec.wakeup_pending = false;
                }
                REC_LOG_I("udp_recorder: %s", rec ? "录音启动" : "录音停止");
            }
        }
    }
}

void udp_recorder_init(void)
{
    static bool started = false;
    if (started) {
        return;
    }
    started = true;
    /* 任务栈放 PSRAM，省内部 RAM */
    if (xTaskCreatePinnedToCoreWithCaps(manager_task, "rec_mgr", 8192, NULL, 4, NULL,
                                        tskNO_AFFINITY, MALLOC_CAP_SPIRAM) != pdPASS) {
        REC_LOG_E("udp_recorder: create manager task failed");
        started = false;
    }
}
