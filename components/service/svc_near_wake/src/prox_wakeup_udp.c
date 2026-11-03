/* ====================== 邻近唤醒 UDP 通道 框架卡 ======================
 * 职责：本机组播自己的优先级和 RMS，同时收邻近设备的组播，窗口结束时判本机是否胜出
 *
 *   来源（入口 4）                  关键链路（本模块）                    去向（出口 3）
 * ① 上层调用 ─┬─► init ─► 建收发套接字、两个定时器和接收任务
 *             ├─► deinit ─► 关套接字、释放定时器与设备表
 *             └─► start_det_window ─► send_nge_msg ─► udp_sender_send ─► UDP 组播发送
 * ② UDP 组播报文 ─► udp_task ─► udp_receiver_recv ─► udp_recv_db ─► 设备表
 * ③ 仲裁窗口超时 ─► wakeup_det_timer_cb ─[已注册结果回调]─► 裁决结果回调
 * ④ 设备清理超时 ─► del_timer_cb ─► 清空设备表 ─────────────────────────► 设备表
 *
 * [前置条件] UDP 服务已初始化；只解析消息类型 0x10、载荷 5 字节的协商报文
 * 时序：init 建套接字与定时器 → 接收任务收报文 → start_det_window 发送本机 RMS
 *       → 窗口超时算胜负（RMS 大者胜，相同时比优先级）→ 回调上层 → 清空设备表
 * 文件职责：prox_wakeup_udp.c 组播收发与仲裁 | prox_wakeup_udp_dev.c 设备表
 * ==================================================================== */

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

/* 日志模块标签。 */
static const char *TAG = "pw_udp";

#define PROX_UDP_TTL                (1)

#define DEV_TYPE_S3_SCORE           (20)
#define DEV_TYPE_P2_SCORE           (30)
#define DEV_TYPE_P5_SCORE           (40)

#define NET_AVAI_SCORE              (40)

#define MAX_RAND_SCORE              (10)

#define NGE_MSG_ID                  (0x10)

#define NEG_MSG_LEN                 (6)
#define NEG_MSG_DATA_LEN            (5)
#define PRIORITY_IDX                (0)
#define VOL_VAL_IDX                 (1)
#define TYPE_SIZE                   (1)
#define TYPE_IDX                    (0)

#define DET_TIME_SUB_MS             (0)

#define DEV_DEL_TIME_OUT_LONG_MS    (3000)
#define DEV_DEL_TIME_OUT_SHORT_MS   (2000)

#define UDP_RX_BUF_SIZE             (32)
/* UDP 接收任务的栈大小（字节）、优先级和绑定的核。 */
#define UDP_TASK_STACK_BYTES        (4 * 1024)
#define UDP_TASK_PRIO               1
#define UDP_TASK_CORE               1


/* 单行输出本窗口内所有设备：先本机，后各邻近设备，用于人工验证。 */
typedef struct
{
    char buf[256]; /* 仲裁设备信息日志缓冲区。 */
    int  len;       /* 日志缓冲区当前已用长度。 */
} prox_dump_t;

/* UDP 近场唤醒服务运行参数。 */
static struct
{
    bool wakeup_udp_inited;         /* UDP 服务是否已初始化。 */
    int send_fd;                    /* 组播发送套接字描述符。 */
    int recv_fd;                    /* 组播接收套接字描述符。 */
    bool det_timer_started;         /* 仲裁检测定时器是否已启动。 */
    uint8_t local_priority;         /* 本机当前仲裁优先级。 */
    float local_rms;                /* 本机当前声音 RMS。 */
    uint8_t my_priority_to_compare; /* 本轮参与比较的本机优先级快照。 */
    int32_t my_rms_to_compare;      /* 本轮参与比较的本机 RMS 快照。 */
    joyinside_timer_t *det_timer;   /* 仲裁检测窗口定时器。 */
    joyinside_timer_t *del_timer;   /* 邻近设备清理定时器。 */
    det_result_cb_t cb;             /* 仲裁结果回调。 */
} s_prox_udp_params;

/**
 * @brief 将有符号整数编码为大端字节序。
 * @param value 待编码的有符号整数。
 * @param buf 接收编码结果的四字节缓冲区。
 */
static void put_be32_int(int32_t value, uint8_t buf[4])
{
    /* 按无符号位模式拆分的整数值。 */
    uint32_t uvalue = (uint32_t)value;

    buf[0] = (uvalue >> 24) & 0xFF;
    buf[1] = (uvalue >> 16) & 0xFF;
    buf[2] = (uvalue >> 8) & 0xFF;
    buf[3] = uvalue & 0xFF;
}

/**
 * @brief 将大端字节序解码为有符号整数。
 * @param buf 待解码的四字节缓冲区。
 * @return 解码后的有符号整数。
 */
static int32_t get_be32_int(const uint8_t buf[4])
{
    /* 按大端顺序合并的无符号位模式。 */
    uint32_t uvalue = ((uint32_t)buf[0] << 24) |
                      ((uint32_t)buf[1] << 16) |
                      ((uint32_t)buf[2] << 8)  |
                      ((uint32_t)buf[3]);
    return (int32_t)uvalue;
}

/**
 * @brief 创建并配置组播发送套接字。
 * @return 成功时返回套接字描述符，失败时返回 -1。
 */
static int udp_sender_init(void)
{
    /* 新建的 UDP 套接字描述符。 */
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    /* 套接字创建或输入描述符无效时返回失败。 */
    if (fd < 0)
    {
        joyinside_log_err(TAG, "socket create failed\n");
        return -1;
    }

    /* 组播报文允许经过的最大路由跳数。 */
    unsigned char ttl = PROX_UDP_TTL;
    /* 组播 TTL 配置失败时关闭套接字并返回。 */
    if (setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl)) < 0)
    {
        joyinside_log_err(TAG, "setsockopt IP_MULTICAST_TTL failed\n");
        close(fd);
        return -1;
    }

    /* 组播发送使用的本地网络接口。 */
    struct in_addr local_iface;
    local_iface.s_addr = htonl(INADDR_ANY);
    /* 组播发送接口配置失败时关闭套接字并返回。 */
    if (setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &local_iface, sizeof(local_iface)) < 0)
    {
        joyinside_log_err(TAG, "setsockopt IP_MULTICAST_IF failed\n");
        close(fd);
        return -1;
    }

    joyinside_log_info(TAG, "UDP multicast sender initialized, target: %s:%d\n",
                       MULTICAST_GROUP_IP, MULTICAST_PORT);
    return fd;
}

/**
 * @brief 校验参数并发送 UDP 组播数据。
 * @param fd 组播发送套接字描述符。
 * @param data 待发送数据。
 * @param len 待发送字节数。
 * @return 成功时返回发送字节数，失败时返回 -1。
 */
static int udp_sender_send(int fd, const uint8_t *data, size_t len)
{
    /* 描述符无效、数据为空或长度为零时拒绝发送。 */
    if (fd < 0 || data == NULL || len == 0)
    {
        joyinside_log_err(TAG, "invalid send params, fd:%d, data:%p, len:%d\n", fd, data, len);
        return -1;
    }

    /* 组播发送目标地址。 */
    struct sockaddr_in dst_addr;
    memset(&dst_addr, 0, sizeof(dst_addr));
    dst_addr.sin_family = AF_INET;
    dst_addr.sin_port = htons(MULTICAST_PORT);
    dst_addr.sin_addr.s_addr = inet_addr(MULTICAST_GROUP_IP);

    /* 实际发送的字节数。 */
    ssize_t sent = sendto(fd, data, len, 0, (struct sockaddr *)&dst_addr, sizeof(dst_addr));
    /* 系统发送接口失败时返回错误。 */
    if (sent < 0)
    {
        joyinside_log_err(TAG, "sendto failed\n");
        return -1;
    }

    return (int)sent;
}

/**
 * @brief 关闭 UDP 组播发送套接字。
 * @param fd 待关闭的套接字描述符。
 */
static void udp_sender_deinit(int fd)
{
    /* 套接字有效时才执行退出或关闭操作。 */
    if (fd >= 0)
    {
        close(fd);
        joyinside_log_info(TAG, "UDP multicast sender deinitialized\n");
    }
}

/* 建 UDP 接收套接字并绑到组播端口；失败返回 -1。 */
static int udp_receiver_bind(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0); /* 新建的 UDP 套接字描述符 */

    /* 前置条件：套接字建不出来时，返回失败。 */
    if (fd < 0)
    {
        joyinside_log_err(TAG, "socket create failed\n");
        return -1;
    }

    struct sockaddr_in local_addr; /* 接收套接字绑定的本地地址 */

    memset(&local_addr, 0, sizeof(local_addr));
    local_addr.sin_family = AF_INET;
    local_addr.sin_port = htons(MULTICAST_PORT);
    local_addr.sin_addr.s_addr = htonl(INADDR_ANY);

    /* 前置条件：绑定失败时关掉套接字。 */
    if (bind(fd, (struct sockaddr *)&local_addr, sizeof(local_addr)) < 0)
    {
        joyinside_log_err(TAG, "bind failed\n");
        close(fd);
        return -1;
    }
    return fd;
}

/**
 * @brief 创建、绑定并加入 UDP 组播接收端。
 * @return 成功时返回套接字描述符，失败时返回 -1。
 */
static int udp_receiver_init(void)
{
    int fd = udp_receiver_bind(); /* 已经绑定好的接收套接字 */

    /* 前置条件：套接字没建起来时，返回失败。 */
    if (fd < 0)
    {
        return -1;
    }

    struct ip_mreq mreq; /* 组播成员关系配置 */

    mreq.imr_multiaddr.s_addr = inet_addr(MULTICAST_GROUP_IP);
    mreq.imr_interface.s_addr = htonl(INADDR_ANY);
    /* 前置条件：加不进组播组时关掉套接字。 */
    if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0)
    {
        joyinside_log_err(TAG, "setsockopt IP_ADD_MEMBERSHIP failed\n");
        close(fd);
        return -1;
    }

    joyinside_log_info(TAG, "UDP multicast receiver initialized, joined group: %s:%d\n",
                       MULTICAST_GROUP_IP, MULTICAST_PORT);
    return fd;
}

/**
 * @brief 重置邻近设备清理定时器。
 * @param to_ms 定时器超时时间，单位为毫秒。
 * @return 定时器重置接口的执行结果。
 */
static int start_dev_del_timer(uint64_t to_ms)
{
    /* 定时器重置结果。 */
    int rc = joyinside_timer_reset(s_prox_udp_params.del_timer, to_ms);
    /* 定时器重置失败时记录错误。 */
    if (rc != 0)
    {
        joyinside_log_err(TAG, "Start dev del timer failed, rc:%d.\n", rc);
    }

    return rc;
}

/**
 * @brief 解析协商数据并刷新邻近设备信息。
 * @param ip_addr 报文来源 IP 地址。
 * @param data 协商数据载荷。
 * @param len 协商数据长度。
 */
static void parse_nge_msg(const char *ip_addr, const uint8_t *data, uint8_t len)
{
    joyinside_log_debug(TAG, "recv nge data\n");

    /* 载荷长度符合协商协议时才解析设备数据。 */
    if (len == NEG_MSG_DATA_LEN)
    {
        /* 报文携带的邻近设备 RMS。 */
        int32_t rms = get_be32_int(data + VOL_VAL_IDX);
        joyinside_log_debug(TAG, "get rms:%d\n", rms);

        /* 新增或刷新的邻近设备记录。 */
        prox_wakeup_udp_dev_t *dev = prox_wakeup_udp_dev_add(ip_addr, data[PRIORITY_IDX], rms);
        /* 邻近设备记录添加失败时终止本次解析。 */
        if (!dev)
        {
            joyinside_log_err(TAG, "add prox dev failed\n");
            return;
        }

        start_dev_del_timer(DEV_DEL_TIME_OUT_LONG_MS);
    }
}

/**
 * @brief 按消息类型分派 UDP 载荷。
 * @param ip_addr 报文来源 IP 地址。
 * @param type 消息类型。
 * @param data 消息载荷。
 * @param len 消息载荷长度。
 */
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

/**
 * @brief 提取消息类型并解析接收数据。
 * @param data 接收到的完整报文。
 * @param len 完整报文长度。
 * @param src_ip 报文来源 IP 地址。
 * @param src_port 报文来源端口。
 */
static void udp_recv_db(const uint8_t *data, size_t len, const char *src_ip, uint16_t src_port)
{
    /* 报文首字节携带的消息类型。 */
    uint8_t type = data[TYPE_IDX];
    parse_msg(src_ip, type, (data + TYPE_SIZE), (len - TYPE_SIZE));
}

/**
 * @brief 接收 UDP 数据并分派有效报文。
 * @param fd 组播接收套接字描述符。
 * @param buf 接收数据缓冲区。
 * @param len 接收缓冲区长度。
 * @return 成功时返回接收字节数，失败时返回 -1。
 */
static int udp_receiver_recv(int fd, uint8_t *buf, uint16_t len)
{
    /* 套接字创建或输入描述符无效时返回失败。 */
    if (fd < 0)
    {
        joyinside_log_err(TAG, "invalid recv fd:%d\n", fd);
        return -1;
    }

    /* 接收报文的来源地址。 */
    struct sockaddr_in src_addr;
    /* 来源地址结构的可写长度。 */
    socklen_t src_addr_len = sizeof(src_addr);

    /* 实际接收的报文字节数。 */
    ssize_t recv_len = recvfrom(fd, buf, len, 0, (struct sockaddr *)&src_addr, &src_addr_len);
    /* 系统接收接口失败时返回错误。 */
    if (recv_len < 0)
    {
        joyinside_log_err(TAG, "recvfrom failed\n");
        return -1;
    }

    /* 收到非空报文时才提取来源并分派数据。 */
    if (recv_len > 0)
    {
        /* 来源 IPv4 地址字符串。 */
        char src_ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &src_addr.sin_addr, src_ip, sizeof(src_ip));
        /* 转为主机字节序的来源端口。 */
        uint16_t src_port = ntohs(src_addr.sin_port);
        joyinside_log_debug(TAG, "UDP recv data from %s:%d\n", src_ip, src_port);
        udp_recv_db(buf, (size_t)recv_len, src_ip, src_port);
    }

    return (int)recv_len;
}

/**
 * @brief 退出组播并关闭接收套接字。
 * @param fd 待关闭的接收套接字描述符。
 */
static void udp_receiver_deinit(int fd)
{
    /* 套接字有效时才执行退出或关闭操作。 */
    if (fd >= 0)
    {
        /* 组播成员关系配置。 */
        struct ip_mreq mreq;
        mreq.imr_multiaddr.s_addr = inet_addr(MULTICAST_GROUP_IP);
        mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        setsockopt(fd, IPPROTO_IP, IP_DROP_MEMBERSHIP, &mreq, sizeof(mreq));

        close(fd);
        joyinside_log_info(TAG, "UDP multicast receiver deinitialized\n");
    }
}

/**
 * @brief 在清理定时器到期时清空邻近设备。
 * @param 未命名定时器 触发回调的定时器。
 * @param 未命名参数 回调保留参数，本函数不使用。
 */
static void del_timer_cb(joyinside_timer_t *, void *)
{
    prox_wakeup_udp_dev_del_all();
}

/**
 * @brief 比较本机与单个邻近设备的 RMS 和优先级。
 * @param dev 待比较的邻近设备。
 * @param arg 记录胜过本机设备数量的计数器。
 */
static void get_wakeup_dev(prox_wakeup_udp_dev_t *dev, void *arg)
{
    /* 胜过本机的邻近设备数量。 */
    uint32_t *count = (uint32_t *)arg;
    joyinside_log_debug(TAG, "dev rms:%d, priority:%d", dev->rms, dev->priority);

    /* 先比较 RMS，再比较优先级。 */
    /* 本机 RMS 更大时，本机继续保持胜出。 */
    if (s_prox_udp_params.my_rms_to_compare > dev->rms)
    {
        return;
    }
    /* 邻近设备 RMS 更大时，记录一个胜过本机的设备。 */
    else if (s_prox_udp_params.my_rms_to_compare < dev->rms)
    {
        *count += 1;
        return;
    }

    /* RMS 相同时，本机优先级更高则继续保持胜出。 */
    if (s_prox_udp_params.my_priority_to_compare > dev->priority)
    {
        return;
    }
    /* RMS 相同时，邻近设备优先级更高则记录其胜出。 */
    else if (s_prox_udp_params.my_priority_to_compare < dev->priority)
    {
        *count += 1;
        return;
    }

    /* RMS 和优先级均相同时由本机稳定胜出。 */
}

/**
 * @brief 遍历邻近设备并判断本机是否胜出。
 * @return 本机胜出时返回 true，否则返回 false。
 */
static bool need_local_need_wakeup(void)
{
    /* 胜过本机的邻近设备数量。 */
    uint32_t count = 0;
    prox_wakeup_udp_dev_foreach(get_wakeup_dev, &count);
    return (count == 0);
}

/**
 * @brief 将设备仲裁信息追加到日志缓冲区。
 * @param dev 待输出的邻近设备。
 * @param arg 日志汇总缓冲区。
 */
static void dump_wakeup_dev(prox_wakeup_udp_dev_t *dev, void *arg)
{
    /* 调用方提供的日志汇总缓冲区。 */
    prox_dump_t *d = (prox_dump_t *)arg;
    /* 本次格式化得到的字符数量。 */
    int n = snprintf(d->buf + d->len, sizeof(d->buf) - (size_t)d->len,
                     " [%s rms=%d pri=%d]", dev->ip_addr, (int)dev->rms, (int)dev->priority);
    /* 格式化成功且产生内容时累计日志长度。 */
    if (n > 0)
    {
        d->len += n;
    }
}

/**
 * @brief 在检测定时器到期时汇总、回调并清理仲裁结果。
 * @param 未命名定时器 触发回调的定时器。
 * @param 未命名参数 回调保留参数，本函数不使用。
 */
static void wakeup_det_timer_cb(joyinside_timer_t *, void *)
{
    joyinside_log_debug(TAG, "det timer timeout, my rms:%d, priority:%d\n",
                       s_prox_udp_params.my_rms_to_compare, s_prox_udp_params.my_priority_to_compare);

    /* 输出本机及本轮参与仲裁的全部邻近设备。 */
    /* 本轮仲裁设备信息的日志汇总缓冲区。 */
    prox_dump_t dump =
    {
        0
    };
    prox_wakeup_udp_dev_foreach(dump_wakeup_dev, &dump);
    joyinside_log_info(TAG, "arbitration: local rms=%d pri=%d | peers:%s",
                       s_prox_udp_params.my_rms_to_compare,
                       s_prox_udp_params.my_priority_to_compare,
                       dump.len ? dump.buf : " (none)");

    s_prox_udp_params.det_timer_started = false;
    /* 已注册结果回调时通知本轮仲裁结果。 */
    if (s_prox_udp_params.cb)
    {
        s_prox_udp_params.cb(need_local_need_wakeup());
    }

    prox_wakeup_udp_dev_del_all();

    start_dev_del_timer(DEV_DEL_TIME_OUT_SHORT_MS);
}

/**
 * @brief 持续接收组播数据直至服务退出。
 * @param arg 任务保留参数，本函数不使用。
 */
static void udp_task(void *arg)
{
    /* 单次 UDP 报文接收缓冲区。 */
    uint8_t rx_buf[UDP_RX_BUF_SIZE];
    /* 服务保持初始化期间持续接收报文。 */
    while (s_prox_udp_params.wakeup_udp_inited)
    {
        udp_receiver_recv(s_prox_udp_params.recv_fd, rx_buf, sizeof(rx_buf));
    }

    vTaskDelete(NULL);
}

/* 建发送/接收套接字和两个定时器；任一步失败返回 -1。 */
static int udp_create_resources(void)
{
    s_prox_udp_params.send_fd = udp_sender_init();
    /* 前置条件：发送套接字建不出来时，其余资源不用建了。 */
    if (s_prox_udp_params.send_fd < 0)
    {
        joyinside_log_err(TAG, "udp send init failed\n");
        return -1;
    }

    s_prox_udp_params.recv_fd = udp_receiver_init();
    /* 前置条件：接收套接字建不出来时，其余资源不用建了。 */
    if (s_prox_udp_params.recv_fd < 0)
    {
        joyinside_log_err(TAG, "udp recv init failed\n");
        return -1;
    }

    s_prox_udp_params.det_timer = joyinside_timer_create("wake_det", 0, wakeup_det_timer_cb, NULL);
    /* 前置条件：检测定时器建不出来时，其余资源不用建了。 */
    if (!s_prox_udp_params.det_timer)
    {
        joyinside_log_err(TAG, "Create prox wakeup det timer failed.\n");
        return -1;
    }

    s_prox_udp_params.del_timer = joyinside_timer_create("del_dev", 0, del_timer_cb, NULL);
    /* 前置条件：清理定时器建不出来时，其余资源不用建了。 */
    if (!s_prox_udp_params.del_timer)
    {
        joyinside_log_err(TAG, "Create prox wakeup dev del timer failed.\n");
        return -1;
    }
    return 0;
}

/* 建设备表和 UDP 接收任务；任一步失败返回 -1。 */
static int udp_start_receiver(void)
{
    /* 前置条件：设备表初始化失败时，不建接收任务。 */
    if (prox_wakeup_udp_dev_init() != 0)
    {
        joyinside_log_err(TAG, "udp dev init failed.\n");
        return -1;
    }

    /* 前置条件：接收任务建不出来时，报失败交给调用方清理。 */
    if (xTaskCreatePinnedToCoreWithCaps(udp_task, "udp", UDP_TASK_STACK_BYTES, NULL, UDP_TASK_PRIO,
                                        NULL, UDP_TASK_CORE, MALLOC_CAP_SPIRAM) != pdPASS)
    {
        joyinside_log_err(TAG, "create udp task failed.\n");
        return -1;
    }
    return 0;
}

/**
 * @brief 初始化 UDP 通道、定时器、设备表和接收任务。
 * @return 成功时返回 0，失败时返回 -1。
 */
int prox_wakeup_udp_init(void)
{
    /* 前置条件：已经初始化过时，重复调用直接成功。 */
    if (s_prox_udp_params.wakeup_udp_inited)
    {
        joyinside_log_info(TAG, "prox wakeup udp already inited\n");
        return 0;
    }

    joyinside_log_info(TAG, "prox wakeup udp init start!\n");

    s_prox_udp_params.send_fd = -1;
    s_prox_udp_params.recv_fd = -1;

    /* 第 1 步：建套接字和两个定时器。 */
    if (udp_create_resources() != 0)
    {
        prox_wakeup_udp_deinit();
        return -1;
    }

    /* 第 2 步：建设备表和接收任务。 */
    if (udp_start_receiver() != 0)
    {
        prox_wakeup_udp_deinit();
        return -1;
    }

    s_prox_udp_params.wakeup_udp_inited = true;
    joyinside_log_info(TAG, "prox wakeup udp init completed!\n");
    return 0;
}

/**
 * @brief 释放 UDP 通道、定时器和设备表。
 * @return 释放完成或无需释放时返回 0。
 */
int prox_wakeup_udp_deinit(void)
{
    /* 服务未初始化时无需释放资源。 */
    if (!s_prox_udp_params.wakeup_udp_inited)
    {
        joyinside_log_info(TAG, "prox wakeup udp already deinited\n");
        return 0;
    }

    udp_sender_deinit(s_prox_udp_params.send_fd);
    udp_receiver_deinit(s_prox_udp_params.recv_fd);
    s_prox_udp_params.send_fd = -1;
    s_prox_udp_params.recv_fd = -1;

    /* 检测定时器存在时释放并清空句柄。 */
    if (s_prox_udp_params.det_timer)
    {
        joyinside_timer_free(s_prox_udp_params.det_timer);
        s_prox_udp_params.det_timer = NULL;
    }

    /* 清理定时器存在时释放并清空句柄。 */
    if (s_prox_udp_params.del_timer)
    {
        joyinside_timer_free(s_prox_udp_params.del_timer);
        s_prox_udp_params.del_timer = NULL;
    }

    prox_wakeup_udp_dev_deinit();

    s_prox_udp_params.wakeup_udp_inited = false;

    return 0;
}

/**
 * @brief 编码本机优先级与 RMS 协商数据。
 * @param data 接收编码结果的缓冲区。
 * @return 编码后的数据长度。
 */
static uint8_t get_nge_data(uint8_t *data)
{
    /* 当前协商数据写入位置。 */
    uint8_t *p = data;

    s_prox_udp_params.my_priority_to_compare = s_prox_udp_params.local_priority;
    s_prox_udp_params.my_rms_to_compare = (int32_t)s_prox_udp_params.local_rms;

    *p++ = s_prox_udp_params.local_priority;
    put_be32_int(s_prox_udp_params.my_rms_to_compare, p);
    p += sizeof(int32_t);

    joyinside_log_info(TAG, "send rms:%d\n", s_prox_udp_params.my_rms_to_compare);

    return (p - data);
}

/**
 * @brief 组装并发送 UDP 协商消息。
 * @return 成功时返回发送字节数，失败时返回 -1。
 */
static int send_nge_msg(void)
{
    /* 待发送的完整协商报文。 */
    uint8_t data[NEG_MSG_LEN];
    /* 当前协商数据写入位置。 */
    uint8_t *p = data;

    /* 协商消息类型。 */
    *p++ = NGE_MSG_ID;

    p += get_nge_data(p);

    return udp_sender_send(s_prox_udp_params.send_fd, data, (p - data));
}

/**
 * @brief 计算本机优先级并保存 RMS。
 * @param dev_type 本机设备类型。
 * @param net_avai 本机网络是否可用。
 * @param rms 本机当前声音 RMS。
 */
void prox_wakeup_udp_set_local_rms(int dev_type, bool net_avai, float rms)
{
    /* 按设备、网络和随机因子累计的优先级。 */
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

/**
 * @brief 启动仲裁窗口并广播本机数据。
 * @param cb 仲裁结束后的结果回调。
 * @return 成功时返回 0，失败时返回 -1。
 */
int prox_wakeup_udp_start_det_window(det_result_cb_t cb)
{
    joyinside_log_debug(TAG, "start det window\n");
    /* 检测定时器已运行时拒绝重复启动窗口。 */
    if (s_prox_udp_params.det_timer_started)
    {
        joyinside_log_err(TAG, "Prox wakeup timer already started.\n");
        return -1;
    }

    /* 根据是否已有邻近设备确定本轮检测窗口时长。 */
    /* 已有邻近设备时窗口要短一点，避免重复参与仲裁。 */
    uint64_t to_ms = PROX_WAKEUP_DET_WINDOW_MS; /* 本轮检测窗口，单位毫秒 */
    if (prox_wakeup_udp_dev_get_cnt() > 0)
    {
        to_ms = PROX_WAKEUP_DET_WINDOW_MS - DET_TIME_SUB_MS;
    }
    joyinside_log_debug(TAG, "det window:%u ms\n", (unsigned)to_ms);

    s_prox_udp_params.cb = cb;
    /* 检测定时器启动结果。 */
    int rc = joyinside_timer_start(s_prox_udp_params.det_timer, to_ms);
    /* 定时器启动成功时记录运行状态。 */
    if (rc == 0)
    {
        s_prox_udp_params.det_timer_started = true;
    }
    /* 定时器启动失败时记录错误并返回。 */
    else
    {
        joyinside_log_err(TAG, "Start det timer failed, rc:%d.\n", rc);
        return -1;
    }

    /* send_nge_msg 成功时返回发送字节数，此处统一转换为 0/-1。 */
    return (send_nge_msg() < 0) ? -1 : 0;
}