/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <string.h>
#include <unistd.h>
#include <stdlib.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <esp_random.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "joyinside_timer.h"
#include "joyinside_log.h"
#include "prox_wakeup_udp.h"
#include "prox_wakeup_udp_dev.h"
#include "prox_wakeup_mic.h"

#define PROX_UDP_TTL (1)

#define DEV_TYPE_S3_SCORE (20)
#define DEV_TYPE_P2_SCORE (30)
#define DEV_TYPE_P5_SCORE (40)

#define NET_AVAI_SCORE (40)

#define NGE_MSG_ID (0x10)

#define DET_TIME_SUB_MS (0)

#define DEV_DEL_TIME_OUT_LONG_MS (3000)
#define DEV_DEL_TIME_OUT_SHORT_MS (2000)

#define UDP_RX_BUF_SIZE (32)

static struct {
    bool wakeup_udp_inited;
    int send_fd;
    int recv_fd;
    bool det_timer_started;
    uint8_t local_priority;
    float local_rms;
    uint8_t my_priority_to_compare;
    int32_t my_rms_to_compare;
    joyinside_timer_t *det_timer;
    joyinside_timer_t *del_timer;
    det_result_cb_t cb;
} s_prox_udp_params;

// 强制转换为大端字节序
static void put_be32_int(int32_t value, uint8_t buf[4])
{
    uint32_t uvalue = (uint32_t)value;

    buf[0] = (uvalue >> 24) & 0xFF;  // 最高字节
    buf[1] = (uvalue >> 16) & 0xFF;
    buf[2] = (uvalue >> 8) & 0xFF;
    buf[3] = uvalue & 0xFF;          // 最低字节
}

int32_t get_be32_int(const uint8_t buf[4]) 
{
    uint32_t uvalue = ((uint32_t)buf[0] << 24) |
                      ((uint32_t)buf[1] << 16) |
                      ((uint32_t)buf[2] << 8)  |
                      ((uint32_t)buf[3]);
    return (int32_t)uvalue;
}

static int udp_sender_init(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        joyinside_log_err("socket create failed\n");
        return -1;
    }

    // 设置组播TTL（控制组播数据包传播范围）
    unsigned char ttl = PROX_UDP_TTL;
    if (setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl)) < 0) {
        joyinside_log_err("setsockopt IP_MULTICAST_TTL failed\n");
        close(fd);
        return -1;
    }

    // 设置组播发送接口（可选，默认使用系统默认接口）
    struct in_addr local_iface;
    local_iface.s_addr = htonl(INADDR_ANY);
    if (setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &local_iface, sizeof(local_iface)) < 0) {
        joyinside_log_err("setsockopt IP_MULTICAST_IF failed\n");
        close(fd);
        return -1;
    }

    joyinside_log_info("UDP multicast sender initialized, target: %s:%d\n", MULTICAST_GROUP_IP, MULTICAST_PORT);
    return fd;
}

static int udp_sender_send(int fd, const uint8_t *data, size_t len)
{
    if (fd < 0 || data == NULL || len == 0) {
        joyinside_log_err("invalid send params, fd:%d, data:%p, len:%d\n", fd, data, len);
        return -1;
    }

    struct sockaddr_in dst_addr;
    memset(&dst_addr, 0, sizeof(dst_addr));
    dst_addr.sin_family = AF_INET;
    dst_addr.sin_port = htons(MULTICAST_PORT);
    dst_addr.sin_addr.s_addr = inet_addr(MULTICAST_GROUP_IP);

    ssize_t sent = sendto(fd, data, len, 0, (struct sockaddr *)&dst_addr, sizeof(dst_addr));
    if (sent < 0) {
        joyinside_log_err("sendto failed\n");
        return -1;
    }

    return (int)sent;
}

static void udp_sender_deinit(int fd)
{
    if (fd >= 0) {
        close(fd);
        joyinside_log_info("UDP multicast sender deinitialized\n");
    }
}

static int udp_receiver_init(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        joyinside_log_err("socket create failed\n");
        return -1;
    }

    // 绑定到组播端口
    struct sockaddr_in local_addr;
    memset(&local_addr, 0, sizeof(local_addr));
    local_addr.sin_family = AF_INET;
    local_addr.sin_port = htons(MULTICAST_PORT);
    local_addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(fd, (struct sockaddr *)&local_addr, sizeof(local_addr)) < 0) {
        joyinside_log_err("bind failed\n");
        close(fd);
        return -1;
    }

    // 加入组播组
    struct ip_mreq mreq;
    mreq.imr_multiaddr.s_addr = inet_addr(MULTICAST_GROUP_IP);
    mreq.imr_interface.s_addr = htonl(INADDR_ANY);
    if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0) {
        joyinside_log_err("setsockopt IP_ADD_MEMBERSHIP failed\n");
        close(fd);
        return -1;
    }

    joyinside_log_info("UDP multicast receiver initialized, joined group: %s:%d\n", MULTICAST_GROUP_IP, MULTICAST_PORT);
    return fd;
}

static int start_dev_del_timer(uint64_t to_ms)
{
    int rc = joyinside_timer_reset(s_prox_udp_params.del_timer, to_ms);
    if (rc == 0) {
        joyinside_log_info("dev del timer started\n");
    } else {
        joyinside_log_err("Start dev del timer failed, rc:%d.\n", rc);
    }

    return rc;
}

#define NEG_MSG_DATA_LEN (5)
#define PRIORITY_IDX (0)
#define VOL_VAL_IDX (1)
static void parse_nge_msg(const char *ip_addr, const uint8_t *data, uint8_t len)
{
    joyinside_log_info("recv nge data\n");

    if (len == NEG_MSG_DATA_LEN) {
        int32_t rms = get_be32_int(data + VOL_VAL_IDX);
        joyinside_log_info("get rms:%d\n", rms);

        prox_wakeup_udp_dev_t *dev = prox_wakeup_udp_dev_add(ip_addr, data[PRIORITY_IDX], rms);
        if (!dev) {
            joyinside_log_err("add prox dev failed\n");
            return;
        }

        start_dev_del_timer(DEV_DEL_TIME_OUT_LONG_MS);
    }
}

static void parse_msg(const char *ip_addr, uint8_t type, const uint8_t *data, uint8_t len)
{
    switch (type)
    {
        case NGE_MSG_ID:
            parse_nge_msg(ip_addr, data, len);
            break;
        
        default:
            break;
    }
}

#define TYPE_SIZE (1)
#define TYPE_IDX (0)
static void udp_recv_db(const uint8_t *data, size_t len, const char *src_ip, uint16_t src_port)
{
    uint8_t type = data[TYPE_IDX];
    parse_msg(src_ip, type, (data + TYPE_SIZE), (len - TYPE_SIZE));
}

static int udp_receiver_recv(int fd, const uint8_t *buf, uint16_t len)
{
    if (fd < 0) {
        joyinside_log_err("invalid recv fd:%d\n", fd);
        return -1;
    }

    struct sockaddr_in src_addr;
    socklen_t src_addr_len = sizeof(src_addr);

    ssize_t recv_len = recvfrom(fd, buf, len, 0, (struct sockaddr *)&src_addr, &src_addr_len);
    if (recv_len < 0) {
        joyinside_log_err("recvfrom failed\n");
        return -1;
    }

    if (recv_len > 0) {
        char src_ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &src_addr.sin_addr, src_ip, sizeof(src_ip));
        uint16_t src_port = ntohs(src_addr.sin_port);
        joyinside_log_info("UDP recv data from %s:%d\n", src_ip, src_port);
        udp_recv_db(buf, (size_t)recv_len, src_ip, src_port);
    }

    return (int)recv_len;
}

static void udp_receiver_deinit(int fd)
{
    if (fd >= 0) {
        // 离开组播组
        struct ip_mreq mreq;
        mreq.imr_multiaddr.s_addr = inet_addr(MULTICAST_GROUP_IP);
        mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        setsockopt(fd, IPPROTO_IP, IP_DROP_MEMBERSHIP, &mreq, sizeof(mreq));

        close(fd);
        joyinside_log_info("UDP multicast receiver deinitialized\n");
    }
}

static void del_timer_cb(joyinside_timer_t *, void *)
{
    joyinside_log_info("dev del timer timeout\n");
    prox_wakeup_udp_dev_del_all();
}

static void get_wakeup_dev(prox_wakeup_udp_dev_t *dev, void *arg)
{
    uint32_t *count = (uint32_t*)arg;
    joyinside_log_info("dev rms:%d, priority:%d", dev->rms, dev->priority);

    // 先比较rms
    if (s_prox_udp_params.my_rms_to_compare > dev->rms) {
        return;
    } else if (s_prox_udp_params.my_rms_to_compare < dev->rms) {
        *count += 1;
        return;
    }

    // rms相同，比较priority
    if (s_prox_udp_params.my_priority_to_compare > dev->priority) {
        return;
    } else if (s_prox_udp_params.my_priority_to_compare < dev->priority) {
        *count += 1;
        return;
    }

    // rms和priority都相同，认为本地节点最大
}

static bool need_local_need_wakeup(void)
{
    uint32_t count = 0;
    prox_wakeup_udp_dev_foreach(get_wakeup_dev, &count);
    return (count == 0);
}

static void wakeup_det_timer_cb(joyinside_timer_t *, void *)
{
    joyinside_log_info("det timer timeout, my rms:%d, priority:%d\n", s_prox_udp_params.my_rms_to_compare, s_prox_udp_params.my_priority_to_compare);

    s_prox_udp_params.det_timer_started = false;
    if (s_prox_udp_params.cb) {
        s_prox_udp_params.cb(need_local_need_wakeup());
    }

    prox_wakeup_udp_dev_del_all();

    start_dev_del_timer(DEV_DEL_TIME_OUT_SHORT_MS);
}

void udp_task(void *arg)
{
    uint8_t rx_buf[UDP_RX_BUF_SIZE];
    while(s_prox_udp_params.wakeup_udp_inited) {
        udp_receiver_recv(s_prox_udp_params.recv_fd, rx_buf, sizeof(rx_buf));
    }

    vTaskDeleteWithCaps(NULL);
}

int prox_wakeup_udp_init(void)
{
    if (s_prox_udp_params.wakeup_udp_inited) {
        joyinside_log_info("prox wakeup udp already inited\n");
        return 0;
    }

    joyinside_log_info("prox wakeup udp init start!\n");

    s_prox_udp_params.send_fd = -1;
    s_prox_udp_params.recv_fd = -1;

    s_prox_udp_params.send_fd = udp_sender_init();
    if (s_prox_udp_params.send_fd < 0) {
        joyinside_log_err("udp send init failed\n");
        goto err;
    }

    s_prox_udp_params.recv_fd = udp_receiver_init();
    if (s_prox_udp_params.recv_fd < 0) {
        joyinside_log_err("udp recv init failed\n");
        goto err;
    }

    s_prox_udp_params.det_timer = joyinside_timer_create("wake_det", 0, wakeup_det_timer_cb, NULL);
    if (!s_prox_udp_params.det_timer) {
        joyinside_log_err("Create prox wakeup det timer failed.\n");
        goto err;
    }

    s_prox_udp_params.del_timer = joyinside_timer_create("del_dev", 0, del_timer_cb, NULL);
    if (!s_prox_udp_params.del_timer) {
        joyinside_log_err("Create prox wakeup dev del timer failed.\n");
        goto err;
    }

    if (prox_wakeup_mic_init() != 0) {
        joyinside_log_err("mic data init failed.\n");
        goto err;
    }

    if (prox_wakeup_udp_dev_init() != 0) {
        joyinside_log_err("udp dev init failed.\n");
        goto err;
    }

    if (xTaskCreatePinnedToCoreWithCaps(udp_task, "udp", 16 * 1024, NULL, 1, NULL, 1, MALLOC_CAP_SPIRAM) != pdPASS) {
        joyinside_log_err("create udp task failed.\n");
        goto err;
    }

    s_prox_udp_params.wakeup_udp_inited = true;

    joyinside_log_info("prox wakeup udp init completed!\n");

    return 0;

err:
    prox_wakeup_udp_deinit();
    return -1;
}

int prox_wakeup_udp_deinit(void)
{
    if (!s_prox_udp_params.wakeup_udp_inited) {
        joyinside_log_info("prox wakeup udp already deinited\n");
        return 0;
    }

    udp_sender_deinit(s_prox_udp_params.send_fd);
    udp_receiver_deinit(s_prox_udp_params.recv_fd);
    s_prox_udp_params.send_fd = -1;
    s_prox_udp_params.recv_fd = -1;

    if (s_prox_udp_params.det_timer) {
        joyinside_timer_free(s_prox_udp_params.det_timer);
        s_prox_udp_params.det_timer = NULL;
    }

    if (s_prox_udp_params.del_timer) {
        joyinside_timer_free(s_prox_udp_params.del_timer);
        s_prox_udp_params.del_timer = NULL;
    }

    prox_wakeup_mic_deinit();

    prox_wakeup_udp_dev_deinit();

    s_prox_udp_params.wakeup_udp_inited = false;

    return 0;
}

static uint8_t get_nge_data(uint8_t *data)
{
    uint8_t *p = data;

    s_prox_udp_params.my_priority_to_compare = s_prox_udp_params.local_priority;
    s_prox_udp_params.my_rms_to_compare = (int32_t)s_prox_udp_params.local_rms;

    *p++ = s_prox_udp_params.local_priority;
    put_be32_int(s_prox_udp_params.my_rms_to_compare, p);
    p += sizeof(int32_t);

    joyinside_log_info("cache rms:%d of udp send\n", s_prox_udp_params.my_rms_to_compare);

    return (p - data);
}

#define NEG_MSG_LEN (6)
static int send_nge_msg(void)
{
    uint8_t data[NEG_MSG_LEN];
    uint8_t *p = data;

    //type of neg msg
    *p++ = NGE_MSG_ID;

    p += get_nge_data(p);

    return udp_sender_send(s_prox_udp_params.send_fd, data, (p - data));
}

extern int joyinside_random();
#define MAX_RAND_SCORE (10)
void prox_wakeup_udp_set_local_rms(int dev_type, bool net_avai, float rms)
{
    uint8_t score = 0;
    switch (dev_type)
    {
        case PROX_DEV_TYPE_S3_MODULE:
            score += DEV_TYPE_S3_SCORE;
            break;
        
        case PROX_DEV_TYPE_P2:
            score += DEV_TYPE_P2_SCORE;
            break;

        case PROX_DEV_TYPE_P5:
            score += DEV_TYPE_P5_SCORE;
            break;
        default:
            break;
    }

    score += net_avai? NET_AVAI_SCORE : 0;
    score += (esp_random() % MAX_RAND_SCORE + 1);      //1-10

    s_prox_udp_params.local_priority = score;
    s_prox_udp_params.local_rms = rms;
}

int prox_wakeup_udp_start_det_window(det_result_cb_t cb)
{
    joyinside_log_info("start det window\n");
    if (s_prox_udp_params.det_timer_started) {
        joyinside_log_err("Prox wakeup timer already started.\n");
        return -1;
    }

    uint64_t to_ms = (prox_wakeup_udp_dev_get_cnt() > 0)? (PROX_WAKEUP_DET_WINDOW_MS - DET_TIME_SUB_MS) : PROX_WAKEUP_DET_WINDOW_MS;
    joyinside_log_info("det window:%d ms\n", to_ms);

    s_prox_udp_params.cb = cb;
    int rc = joyinside_timer_start(s_prox_udp_params.det_timer, to_ms);
    if (rc == 0) {
        s_prox_udp_params.det_timer_started = true;
        joyinside_log_info("det timer started\n");
    } else {
        joyinside_log_err("Start det timer failed, rc:%d.\n", rc);
        return -1;
    }

    return send_nge_msg();
}
