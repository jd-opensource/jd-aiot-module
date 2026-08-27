/*
 * prox_wakeup_udp.c �?ported from v1.6.0 main/prox_wakeup/udp (colleague's
 * nearest-wake arbitration). Wire format is the compatibility contract with
 * the existing fleet: multicast 239.0.0.100:10086, payload {priority:1B,
 * rms:int32 BE}, 300 ms detect window, highest rms wins, tie-break priority.
 * The RMS value is supplied externally (svc_near_wake) instead of the old
 * local AFE mic module.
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

static const char *TAG = "pw_udp";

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

/* Big-endian helpers (wire format). */
static void put_be32_int(int32_t value, uint8_t buf[4])
{
    /* 将有符号整数编码为大端字节序。 */
    uint32_t uvalue = (uint32_t)value;

    buf[0] = (uvalue >> 24) & 0xFF;
    buf[1] = (uvalue >> 16) & 0xFF;
    buf[2] = (uvalue >> 8) & 0xFF;
    buf[3] = uvalue & 0xFF;
}

static int32_t get_be32_int(const uint8_t buf[4])
{
    /* 将大端字节序解码为有符号整数。 */
    uint32_t uvalue = ((uint32_t)buf[0] << 24) |
                      ((uint32_t)buf[1] << 16) |
                      ((uint32_t)buf[2] << 8)  |
                      ((uint32_t)buf[3]);
    return (int32_t)uvalue;
}

static int udp_sender_init(void)
{
    /* 创建组播发送套接字。 */
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        joyinside_log_err(TAG, "socket create failed\n");
        return -1;
    }

    unsigned char ttl = PROX_UDP_TTL;
    if (setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl)) < 0) {
        joyinside_log_err(TAG, "setsockopt IP_MULTICAST_TTL failed\n");
        close(fd);
        return -1;
    }

    struct in_addr local_iface;
    local_iface.s_addr = htonl(INADDR_ANY);
    if (setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &local_iface, sizeof(local_iface)) < 0) {
        joyinside_log_err(TAG, "setsockopt IP_MULTICAST_IF failed\n");
        close(fd);
        return -1;
    }

    joyinside_log_info(TAG, "UDP multicast sender initialized, target: %s:%d\n", MULTICAST_GROUP_IP, MULTICAST_PORT);
    return fd;
}

static int udp_sender_send(int fd, const uint8_t *data, size_t len)
{
    /* 校验参数并发送 UDP 组播数据。 */
    if (fd < 0 || data == NULL || len == 0) {
        joyinside_log_err(TAG, "invalid send params, fd:%d, data:%p, len:%d\n", fd, data, len);
        return -1;
    }

    struct sockaddr_in dst_addr;
    memset(&dst_addr, 0, sizeof(dst_addr));
    dst_addr.sin_family = AF_INET;
    dst_addr.sin_port = htons(MULTICAST_PORT);
    dst_addr.sin_addr.s_addr = inet_addr(MULTICAST_GROUP_IP);

    ssize_t sent = sendto(fd, data, len, 0, (struct sockaddr *)&dst_addr, sizeof(dst_addr));
    if (sent < 0) {
        joyinside_log_err(TAG, "sendto failed\n");
        return -1;
    }

    return (int)sent;
}

static void udp_sender_deinit(int fd)
{
    /* 关闭 UDP 组播发送套接字。 */
    if (fd >= 0) {
        close(fd);
        joyinside_log_info(TAG, "UDP multicast sender deinitialized\n");
    }
}

static int udp_receiver_init(void)
{
    /* 创建、绑定并加入 UDP 组播接收端。 */
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        joyinside_log_err(TAG, "socket create failed\n");
        return -1;
    }

    struct sockaddr_in local_addr;
    memset(&local_addr, 0, sizeof(local_addr));
    local_addr.sin_family = AF_INET;
    local_addr.sin_port = htons(MULTICAST_PORT);
    local_addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(fd, (struct sockaddr *)&local_addr, sizeof(local_addr)) < 0) {
        joyinside_log_err(TAG, "bind failed\n");
        close(fd);
        return -1;
    }

    struct ip_mreq mreq;
    mreq.imr_multiaddr.s_addr = inet_addr(MULTICAST_GROUP_IP);
    mreq.imr_interface.s_addr = htonl(INADDR_ANY);
    if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0) {
        joyinside_log_err(TAG, "setsockopt IP_ADD_MEMBERSHIP failed\n");
        close(fd);
        return -1;
    }

    joyinside_log_info(TAG, "UDP multicast receiver initialized, joined group: %s:%d\n", MULTICAST_GROUP_IP, MULTICAST_PORT);
    return fd;
}

static int start_dev_del_timer(uint64_t to_ms)
{
    /* 重置设备清理定时器并返回执行结果。 */
    int rc = joyinside_timer_reset(s_prox_udp_params.del_timer, to_ms);
    if (rc != 0) {
        joyinside_log_err(TAG, "Start dev del timer failed, rc:%d.\n", rc);
    }

    return rc;
}

#define NEG_MSG_DATA_LEN (5)
#define PRIORITY_IDX (0)
#define VOL_VAL_IDX (1)
static void parse_nge_msg(const char *ip_addr, const uint8_t *data, uint8_t len)
{
    /* 解析协商数据并刷新邻近设备。 */
    joyinside_log_debug(TAG, "recv nge data\n");

    if (len == NEG_MSG_DATA_LEN) {
        int32_t rms = get_be32_int(data + VOL_VAL_IDX);
        joyinside_log_debug(TAG, "get rms:%d\n", rms);

        prox_wakeup_udp_dev_t *dev = prox_wakeup_udp_dev_add(ip_addr, data[PRIORITY_IDX], rms);
        if (!dev) {
            joyinside_log_err(TAG, "add prox dev failed\n");
            return;
        }

        start_dev_del_timer(DEV_DEL_TIME_OUT_LONG_MS);
    }
}

static void parse_msg(const char *ip_addr, uint8_t type, const uint8_t *data, uint8_t len)
{
    /* 按消息类型分派 UDP 载荷。 */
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
    /* 提取消息类型并解析接收数据。 */
    uint8_t type = data[TYPE_IDX];
    parse_msg(src_ip, type, (data + TYPE_SIZE), (len - TYPE_SIZE));
}

static int udp_receiver_recv(int fd, uint8_t *buf, uint16_t len)
{
    /* 接收 UDP 数据并分派有效报文。 */
    if (fd < 0) {
        joyinside_log_err(TAG, "invalid recv fd:%d\n", fd);
        return -1;
    }

    struct sockaddr_in src_addr;
    socklen_t src_addr_len = sizeof(src_addr);

    ssize_t recv_len = recvfrom(fd, buf, len, 0, (struct sockaddr *)&src_addr, &src_addr_len);
    if (recv_len < 0) {
        joyinside_log_err(TAG, "recvfrom failed\n");
        return -1;
    }

    if (recv_len > 0) {
        char src_ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &src_addr.sin_addr, src_ip, sizeof(src_ip));
        uint16_t src_port = ntohs(src_addr.sin_port);
        joyinside_log_debug(TAG, "UDP recv data from %s:%d\n", src_ip, src_port);
        udp_recv_db(buf, (size_t)recv_len, src_ip, src_port);
    }

    return (int)recv_len;
}

static void udp_receiver_deinit(int fd)
{
    /* 退出组播并关闭接收套接字。 */
    if (fd >= 0) {
        struct ip_mreq mreq;
        mreq.imr_multiaddr.s_addr = inet_addr(MULTICAST_GROUP_IP);
        mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        setsockopt(fd, IPPROTO_IP, IP_DROP_MEMBERSHIP, &mreq, sizeof(mreq));

        close(fd);
        joyinside_log_info(TAG, "UDP multicast receiver deinitialized\n");
    }
}

static void del_timer_cb(joyinside_timer_t *, void *)
{
    /* 清空过期的 UDP 邻近设备。 */
    prox_wakeup_udp_dev_del_all();
}

static void get_wakeup_dev(prox_wakeup_udp_dev_t *dev, void *arg)
{
    /* 比较本机与邻近设备的 RMS 和优先级。 */
    uint32_t *count = (uint32_t *)arg;
    joyinside_log_debug(TAG, "dev rms:%d, priority:%d", dev->rms, dev->priority);

    /* 先比较 RMS，再比较优先级。 */
    if (s_prox_udp_params.my_rms_to_compare > dev->rms) {
        return;
    } else if (s_prox_udp_params.my_rms_to_compare < dev->rms) {
        *count += 1;
        return;
    }

    if (s_prox_udp_params.my_priority_to_compare > dev->priority) {
        return;
    } else if (s_prox_udp_params.my_priority_to_compare < dev->priority) {
        *count += 1;
        return;
    }

    /* RMS 和优先级均相同时由本机稳定胜出。 */
}

static bool need_local_need_wakeup(void)
{
    /* 遍历邻近设备并判断本机是否胜出。 */
    uint32_t count = 0;
    prox_wakeup_udp_dev_foreach(get_wakeup_dev, &count);
    return (count == 0);
}

/* One-line dump of every device that announced in this window (manual
   verification aid): local value first, then each peer. */
typedef struct {
    char buf[256];
    int  len;
} prox_dump_t;

static void dump_wakeup_dev(prox_wakeup_udp_dev_t *dev, void *arg)
{
    /* 将设备仲裁信息追加到日志缓冲区。 */
    prox_dump_t *d = (prox_dump_t *)arg;
    int n = snprintf(d->buf + d->len, sizeof(d->buf) - (size_t)d->len,
                     " [%s rms=%d pri=%d]", dev->ip_addr, (int)dev->rms, (int)dev->priority);
    if (n > 0) {
        d->len += n;
    }
}

static void wakeup_det_timer_cb(joyinside_timer_t *, void *)
{
    /* 汇总仲裁结果、回调并清理本轮设备。 */
    joyinside_log_debug(TAG, "det timer timeout, my rms:%d, priority:%d\n",
                       s_prox_udp_params.my_rms_to_compare, s_prox_udp_params.my_priority_to_compare);

    /* 输出本机及本轮参与仲裁的全部邻近设备。 */
    prox_dump_t dump = {0};
    prox_wakeup_udp_dev_foreach(dump_wakeup_dev, &dump);
    joyinside_log_info(TAG, "arbitration: local rms=%d pri=%d | peers:%s",
                       s_prox_udp_params.my_rms_to_compare,
                       s_prox_udp_params.my_priority_to_compare,
                       dump.len ? dump.buf : " (none)");

    s_prox_udp_params.det_timer_started = false;
    if (s_prox_udp_params.cb) {
        s_prox_udp_params.cb(need_local_need_wakeup());
    }

    prox_wakeup_udp_dev_del_all();

    start_dev_del_timer(DEV_DEL_TIME_OUT_SHORT_MS);
}

static void udp_task(void *arg)
{
    /* 持续接收组播数据直至服务退出。 */
    uint8_t rx_buf[UDP_RX_BUF_SIZE];
    while (s_prox_udp_params.wakeup_udp_inited) {
        udp_receiver_recv(s_prox_udp_params.recv_fd, rx_buf, sizeof(rx_buf));
    }

    vTaskDelete(NULL);
}

int prox_wakeup_udp_init(void)
{
    /* 初始化 UDP 通道、定时器、设备表和接收任务。 */
    if (s_prox_udp_params.wakeup_udp_inited) {
        joyinside_log_info(TAG, "prox wakeup udp already inited\n");
        return 0;
    }

    joyinside_log_info(TAG, "prox wakeup udp init start!\n");

    s_prox_udp_params.send_fd = -1;
    s_prox_udp_params.recv_fd = -1;

    s_prox_udp_params.send_fd = udp_sender_init();
    if (s_prox_udp_params.send_fd < 0) {
        joyinside_log_err(TAG, "udp send init failed\n");
        goto err;
    }

    s_prox_udp_params.recv_fd = udp_receiver_init();
    if (s_prox_udp_params.recv_fd < 0) {
        joyinside_log_err(TAG, "udp recv init failed\n");
        goto err;
    }

    s_prox_udp_params.det_timer = joyinside_timer_create("wake_det", 0, wakeup_det_timer_cb, NULL);
    if (!s_prox_udp_params.det_timer) {
        joyinside_log_err(TAG, "Create prox wakeup det timer failed.\n");
        goto err;
    }

    s_prox_udp_params.del_timer = joyinside_timer_create("del_dev", 0, del_timer_cb, NULL);
    if (!s_prox_udp_params.del_timer) {
        joyinside_log_err(TAG, "Create prox wakeup dev del timer failed.\n");
        goto err;
    }

    if (prox_wakeup_udp_dev_init() != 0) {
        joyinside_log_err(TAG, "udp dev init failed.\n");
        goto err;
    }

    if (xTaskCreatePinnedToCoreWithCaps(udp_task, "udp", 4 * 1024, NULL, 1, NULL, 1, MALLOC_CAP_SPIRAM) != pdPASS) {
        joyinside_log_err(TAG, "create udp task failed.\n");
        goto err;
    }

    s_prox_udp_params.wakeup_udp_inited = true;

    joyinside_log_info(TAG, "prox wakeup udp init completed!\n");

    return 0;

err:
    prox_wakeup_udp_deinit();
    return -1;
}

int prox_wakeup_udp_deinit(void)
{
    /* 释放 UDP 通道、定时器和设备表。 */
    if (!s_prox_udp_params.wakeup_udp_inited) {
        joyinside_log_info(TAG, "prox wakeup udp already deinited\n");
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

    prox_wakeup_udp_dev_deinit();

    s_prox_udp_params.wakeup_udp_inited = false;

    return 0;
}

static uint8_t get_nge_data(uint8_t *data)
{
    /* 编码本机优先级与 RMS 协商数据。 */
    uint8_t *p = data;

    s_prox_udp_params.my_priority_to_compare = s_prox_udp_params.local_priority;
    s_prox_udp_params.my_rms_to_compare = (int32_t)s_prox_udp_params.local_rms;

    *p++ = s_prox_udp_params.local_priority;
    put_be32_int(s_prox_udp_params.my_rms_to_compare, p);
    p += sizeof(int32_t);

    joyinside_log_info(TAG, "send rms:%d\n", s_prox_udp_params.my_rms_to_compare);

    return (p - data);
}

#define NEG_MSG_LEN (6)
static int send_nge_msg(void)
{
    /* 组装并发送 UDP 协商消息。 */
    uint8_t data[NEG_MSG_LEN];
    uint8_t *p = data;

    /* 协商消息类型。 */
    *p++ = NGE_MSG_ID;

    p += get_nge_data(p);

    return udp_sender_send(s_prox_udp_params.send_fd, data, (p - data));
}

#define MAX_RAND_SCORE (10)
void prox_wakeup_udp_set_local_rms(int dev_type, bool net_avai, float rms)
{
    /* 计算本机优先级并保存 RMS。 */
    uint8_t score = 0;
    switch (dev_type)
    {
        case PROX_DEV_TYPE_S3_MODULE:
        case PROX_DEV_TYPE_S3_2:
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

    score += net_avai ? NET_AVAI_SCORE : 0;
    score += (esp_random() % MAX_RAND_SCORE + 1);      /* 1-10 */

    s_prox_udp_params.local_priority = score;
    s_prox_udp_params.local_rms = rms;
}

int prox_wakeup_udp_start_det_window(det_result_cb_t cb)
{
    /* 启动仲裁窗口并广播本机数据。 */
    joyinside_log_debug(TAG, "start det window\n");
    if (s_prox_udp_params.det_timer_started) {
        joyinside_log_err(TAG, "Prox wakeup timer already started.\n");
        return -1;
    }

    uint64_t to_ms = (prox_wakeup_udp_dev_get_cnt() > 0) ? (PROX_WAKEUP_DET_WINDOW_MS - DET_TIME_SUB_MS) : PROX_WAKEUP_DET_WINDOW_MS;
    joyinside_log_debug(TAG, "det window:%u ms\n", (unsigned)to_ms);

    s_prox_udp_params.cb = cb;
    int rc = joyinside_timer_start(s_prox_udp_params.det_timer, to_ms);
    if (rc == 0) {
        s_prox_udp_params.det_timer_started = true;
    } else {
        joyinside_log_err(TAG, "Start det timer failed, rc:%d.\n", rc);
        return -1;
    }

    /* send_nge_msg 成功时返回发送字节数，此处统一转换为 0/-1。 */
    return (send_nge_msg() < 0) ? -1 : 0;
}
