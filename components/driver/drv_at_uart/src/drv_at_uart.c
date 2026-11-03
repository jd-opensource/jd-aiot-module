#include "drv_at_uart.h"

#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/types.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"

#include "joyinside_log.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"

#include "app_mem.h"
#include "app_task.h"
#include "app_task_prio.h"

#include "xmodem.h"
#include "xmodem_transmitter.h"

/* ============================ drv_at_uart 框架卡 ============================
 * 职责：AT 帧传输层——组帧、校验、拼帧、串行发送、响应匹配；命令语义不在本模块
 *
 *   来源（入口 4）              关键链路（本模块）                           去向（出口 3）
 * ① UART1 字节 ───► at_recv_task ─► find_complete_packet ─► on_frame_received ─┬─► rsp_cb 命令响应
 *                                                                             └─► async_cb 主动上报
 * ② USB-JTAG 字节 ─► at_usj_recv_task ─┬─[原始透传]─► raw_sink ──────────────► US673 UART
 *                                      └─► 与 UART1 共用拼帧与分发路径
 * ③ 上层发送 ─────► drv_at_uart_send(_guarded) ─► tx_queue ─► at_send_task ─► at_send_frame ─► UART1
 * ④ 固件升级 ─────► xmodem_prepare(+stream) ─► xmodem_commit ─[独占 UART1]─► at_recv_task 推进发送器
 *
 * [前置条件] 发送：tx_queue 有空位且不在 XMODEM 模式；响应匹配：waiting_rsp 且 action_id == rsp_action_id
 * 时序：入队 → 写帧 → waiting_rsp=true → 收帧认领 → 通知发送任务 → rsp_cb
 *       超时：等满 timeout_ms → timeout_claim_rsp → rsp_cb(NULL, 0)
 * 文件职责：drv_at_uart.c 帧传输层；命令语义在 svc_at_uart/at_commands.c 与 at_factory.c
 * ========================================================================== */

/* ============================== 任务目录 ==============================
 * 三个后台任务的规格集中在此；创建顺序 rx → tx → usj 与 drv_at_uart_init 一致。
 * ==================================================================== */
static void at_recv_task(void *arg);             /* 收 UART1 字节、推 XMODEM 发送器 */
static void at_send_task(void *arg);             /* 串行发送命令并等响应 */
static void at_usj_recv_task(void *arg);         /* 收 USB-JTAG 字节或原始透传 */

static const app_task_spec_t k_rx_task_spec =
{
    .name = "at_rx",                             /* 任务名，用于调试器与日志 */
    .fn = at_recv_task,                          /* 接收任务入口 */
    .stack_bytes = APP_TASK_STACK_AT_RX,         /* 栈大小 */
    .priority = APP_TASK_PRIO_AT_RX,             /* 优先级 */
    .core_id = APP_TASK_CORE_ANY,                /* 不限制核心 */
    .caps = 0,                                   /* 使用默认堆 */
};

/* 发送任务只处理队列并等通知，栈可以放进 PSRAM 以节省内部内存。 */
static const app_task_spec_t k_tx_task_spec =
{
    .name = "at_tx",                             /* 任务名，用于调试器与日志 */
    .fn = at_send_task,                          /* 发送任务入口 */
    .stack_bytes = APP_TASK_STACK_AT_TX,         /* 栈大小 */
    .priority = APP_TASK_PRIO_AT_TX,             /* 优先级 */
    .core_id = APP_TASK_CORE_ANY,                /* 不限制核心 */
    .caps = MALLOC_CAP_SPIRAM,                   /* 栈放 PSRAM */
};

static const app_task_spec_t k_usj_task_spec =
{
    .name = "at_usj",                            /* 任务名，用于调试器与日志 */
    .fn = at_usj_recv_task,                      /* USB-JTAG 接收任务入口 */
    .stack_bytes = APP_TASK_STACK_AT_USJ,        /* 栈大小 */
    .priority = APP_TASK_PRIO_AT_RX,             /* 优先级与串口接收任务相同 */
    .core_id = APP_TASK_CORE_ANY,                /* 不限制核心 */
    .caps = MALLOC_CAP_SPIRAM,                   /* 栈放 PSRAM */
};

#define AT_UART_NUM                              UART_NUM_1
#define AT_UART_BAUD                             115200
/* 4096B 环形缓冲：容纳 XMODEM-1K 整块 (1029B > 1024 会卡 TX), 且给 RX 留足调度余量
    (1024B 在 115200 下只够 89ms, RX 任务 20ms 轮询 + 调度抖动有溢出风险)。 */
#define AT_UART_RX_BUF_SIZE                      4096
#define AT_UART_TX_BUF_SIZE                      4096
#define AT_UART_TX_PIN                           GPIO_NUM_11
#define AT_UART_RX_PIN                           GPIO_NUM_12

#define AT_PACKET_BUFFER_SIZE                    1024
#define AT_MIN_PACKET_SIZE                       9
#define AT_HEADER_0                              0x41 /* 字符 'A' */
#define AT_HEADER_1                              0x54 /* 字符 'T' */
#define AT_PROTOCOL_HEADER                       0x4154
#define AT_PROTOCOL_VERSION                      0x0001
#define AT_TX_QUEUE_LEN                          10
#define AT_USJ_RX_BUF_SIZE                       2048 /* USB-JTAG 驱动接收缓冲区容量 */
#define AT_USJ_STALE_TICKS                       75   /* 连续约 1.5 秒无数据时刷新残帧 */

/* 发送器由接收任务轮询推进，10 ms 兼顾 128 字节块线速和 ACK 响应。 */
#define AT_XMODEM_POLL_MS                        10

/* 接收任务读串口的轮询间隔，单位 ms。 */
#define AT_RX_POLL_MS                            20
/* 发送任务等命令入队的轮询间隔，单位 ms。 */
#define AT_SEND_WAIT_CMD_MS                      100
/* 上层命令入队等队列空位的超时，单位 ms。 */
#define AT_TX_ENQUEUE_TIMEOUT_MS                 1000
/* USB-JTAG 写原始字节的超时，单位 ms。 */
#define AT_USJ_WRITE_TIMEOUT_MS                  100

/* 日志标签：标识 AT UART 驱动模块。 */
static const char *TAG = "drv_at_uart";

typedef enum
{
    AT_UART_MODE_AT = 0,                         /*!< 普通 AT 协议帧模式 */
    AT_UART_MODE_XMODEM,                         /*!< XMODEM 固件独占发送模式 */
} at_uart_mode_t;

typedef struct
{
    uint8_t buffer[AT_PACKET_BUFFER_SIZE];       /* 环形接收缓冲区 */
    uint16_t write_pos;                          /* 下一字节写入位置 */
    uint16_t read_pos;                           /* 下一字节读取位置 */
    uint16_t data_len;                           /* 当前有效数据长度 */
} packet_buffer_t;

typedef struct
{
    uint16_t action_id;                          /* 待发送命令 ID */
    uint16_t rsp_action_id;                      /* 期望响应命令 ID */
    uint8_t payload[AT_UART_PAYLOAD_MAX];        /* 命令载荷 */
    uint16_t payload_len;                        /* 命令载荷长度 */
    uint32_t timeout_ms;                         /* 响应等待超时时间 */
    at_uart_pre_send_cb_t pre_send;              /* 发送前回调 */
    at_uart_rsp_cb_t rsp_cb;                     /* 响应结果回调 */
    void *user_data;                             /* 回调上下文 */
} at_uart_cmd_t;

/* 检查某个位置上的候选帧之后，下一步该怎么做。 */
typedef enum
{
    AT_SCAN_NEXT = 0,                            /* 这个位置不是帧头，继续往后找 */
    AT_SCAN_FOUND,                               /* 找到完整帧 */
    AT_SCAN_NEED_MORE,                           /* 数据还没收全，等后续字节 */
    AT_SCAN_RESYNC,                              /* 已丢弃无效字节，需要重新扫描 */
} at_scan_result_t;

static struct
{
    bool running;                                /* 收发任务运行标志 */
    packet_buffer_t rx_buffer;                   /* UART 接收环形缓冲区 */
    packet_buffer_t usj_buffer;                  /* USB-JTAG 接收环形缓冲区 */
    bool usj_installed;                          /* USB-JTAG 驱动是否已安装 */
    QueueHandle_t tx_queue;                      /* AT 命令发送队列 */
    at_uart_cmd_t current_cmd;                   /* 当前等待响应的命令 */
    bool waiting_rsp;                            /* 是否正在等待命令响应 */
    at_uart_async_cb_t async_cb;                 /* 异步消息回调 */
    void *async_ctx;                             /* 异步消息回调上下文 */
    TaskHandle_t send_task;                      /* AT 命令发送任务 */
    SemaphoreHandle_t rsp_lock;                  /* 响应等待状态互斥锁 */
    /* 模式由发送路径无锁读取，切换和发送器句柄由 xmodem_lock 串行保护。 */
    volatile at_uart_mode_t mode;                /* 当前传输模式 */
    SemaphoreHandle_t xmodem_lock;               /* XMODEM 状态互斥锁 */
    int xmodem_fd;                               /* 本地固件文件描述符 */
    size_t xmodem_size;                          /* 按块对齐的发送长度 */
    xmodem_handle_t xmodem;                      /* XMODEM 发送器句柄 */
    /* 设置流回调后从回调按块取数，仅在 XMODEM 运行期间有效。 */
    at_uart_xmodem_stream_cb_t xmodem_stream_cb; /* 流式固件读取回调 */
    void *xmodem_stream_ctx;                     /* 流式读取上下文 */
    at_uart_xmodem_done_cb_t xmodem_done_cb;     /* 传输完成回调 */
    void *xmodem_done_ctx;                       /* 传输完成回调上下文 */
    /* 本地刷机桥接期间，USB-JTAG 原始数据直接转发到 US673 UART。 */
    drv_at_uart_raw_active_cb_t raw_active;      /* 原始透传状态回调 */
    drv_at_uart_raw_sink_cb_t raw_sink;          /* 原始透传数据接收回调 */
} s_g;                                           /* AT UART 驱动的全局运行状态。 */

/**
 * @brief 计算指定数据的八位累加校验和。
 * @param data 数据缓冲区。
 * @param length 数据长度。
 * @return 数据的八位累加校验和。
 */
static uint8_t at_checksum(const uint8_t *data, uint16_t length)
{
    /* 累加数据字节并截取低八位。 */
    /* 变量：累加校验值。 */
    uint8_t sum = 0;
    /* 循环变量 i：记录当前处理的数据索引。 */
    for (int i = 0; i < length; i++)
    {
        sum += data[i];
    }
    return sum & 0xFF;
}

/* ── 请求/响应状态（rsp_lock 保护 waiting_rsp 和 current_cmd）─────────────── */

/**
 * @brief 认领与命令标识匹配的待处理响应。
 * @param action_id 收到或发送的命令标识。
 * @param cmd_out 用于接收被认领命令的输出指针，可为空。
 * @return 匹配并认领成功返回 true，否则返回 false。
 */
static bool claim_pending_rsp(uint16_t action_id, at_uart_cmd_t *cmd_out)
{
    /* 在锁内认领匹配响应并清除等待状态。 */
    /* 变量：是否成功认领待处理响应。 */
    bool claimed = false;
    xSemaphoreTake(s_g.rsp_lock, portMAX_DELAY);
    /* 条件：正在等待响应，且收到的命令标识与期望响应标识一致。 */
    if (s_g.waiting_rsp && action_id == s_g.current_cmd.rsp_action_id)
    {
        /* 条件：调用方提供了命令输出指针。 */
        if (cmd_out)
        {
            *cmd_out = s_g.current_cmd;
        }
        s_g.waiting_rsp = false;
        s_g.current_cmd.rsp_cb = NULL;
        s_g.current_cmd.user_data = NULL;
        claimed = true;
    }
    xSemaphoreGive(s_g.rsp_lock);
    return claimed;
}

/**
 * @brief 认领当前超时的待处理响应。
 * @param cmd_out 用于接收被认领命令的输出指针，可为空。
 * @return 认领成功返回 true，否则返回 false。
 */
static bool timeout_claim_rsp(at_uart_cmd_t *cmd_out)
{
    /* 在锁内认领超时请求并清除等待状态。 */
    /* 变量：是否成功认领待处理响应。 */
    bool claimed = false;
    xSemaphoreTake(s_g.rsp_lock, portMAX_DELAY);
    /* 条件：当前存在等待中的响应。 */
    if (s_g.waiting_rsp)
    {
        /* 条件：调用方提供了命令输出指针。 */
        if (cmd_out)
        {
            *cmd_out = s_g.current_cmd;
        }
        s_g.waiting_rsp = false;
        s_g.current_cmd.rsp_cb = NULL;
        s_g.current_cmd.user_data = NULL;
        claimed = true;
    }
    xSemaphoreGive(s_g.rsp_lock);
    return claimed;
}

/**
 * @brief 把协议头、版本、命令标识、载荷长度和载荷写进帧缓冲区。
 * @param frame 待填充的帧缓冲区。
 * @param cmd 待发送的命令描述。
 * @return 写入的字节数，即载荷之后的位置。
 */
static int at_frame_write_body(uint8_t *frame, const at_uart_cmd_t *cmd)
{
    /* 变量：当前 AT 帧写入位置。 */
    int idx = 0;
    frame[idx++] = AT_HEADER_0;
    frame[idx++] = AT_HEADER_1;
    frame[idx++] = AT_PROTOCOL_VERSION >> 8;
    frame[idx++] = AT_PROTOCOL_VERSION & 0xFF;
    frame[idx++] = cmd->action_id >> 8;
    frame[idx++] = cmd->action_id & 0xFF;
    frame[idx++] = cmd->payload_len >> 8;
    frame[idx++] = cmd->payload_len & 0xFF;
    /* 条件：命令载荷长度不为零。 */
    if (cmd->payload_len != 0)
    {
        memcpy(&frame[idx], cmd->payload, cmd->payload_len);
        idx += cmd->payload_len;
    }
    return idx;
}

/**
 * @brief 组装并发送一帧 AT 协议数据。
 * @param cmd 待发送的命令描述。
 * @return 完整写入 UART 返回 true，否则返回 false。
 */
static bool at_send_frame(const at_uart_cmd_t *cmd)
{
    /* 变量：待发送的完整 AT 帧缓冲区。 */
    uint8_t frame[AT_UART_PAYLOAD_MAX + 16] =
    {
        0
    };

    /* 第 1 步：按协议字段组装帧体，再补上整帧校验和。 */
    int idx = at_frame_write_body(frame, cmd);
    uint8_t checksum = at_checksum(frame, idx);
    frame[idx++] = checksum;
    joyinside_log_info(TAG, "TX action=0x%04X len=%d frame=%d", cmd->action_id, cmd->payload_len, idx);
    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_INFO, frame, idx);

    /* 第 2 步：写 UART1；短写表示帧没发全，必须如实报告失败。 */
    int wr = uart_write_bytes(AT_UART_NUM, frame, idx);
    if (wr != idx)
    {
        joyinside_log_warn(TAG, "TX short write %d/%d, frame dropped", wr, idx);
    }

    /* 第 3 步：USB-JTAG 镜像已安装时同步发一份给 PC 工具。 */
    if (s_g.usj_installed)
    {
        usb_serial_jtag_write_bytes(frame, idx, 0);
    }
    return wr == idx;
}

/* ── 接收环形缓冲区 ─────────────────────────────────────────────────────── */

/**
 * @brief 清空环形接收缓冲区。
 * @param buf 目标环形缓冲区。
 * @return 无返回值。
 */
static void buffer_init(packet_buffer_t *buf)
{
    /* 清空环形缓冲区状态。 */
    memset(buf, 0, sizeof(packet_buffer_t));
}

/**
 * @brief 获取环形接收缓冲区的剩余容量。
 * @param buf 目标环形缓冲区。
 * @return 缓冲区剩余字节数。
 */
static uint16_t buffer_available_space(packet_buffer_t *buf)
{
    /* 返回环形缓冲区剩余容量。 */
    return AT_PACKET_BUFFER_SIZE - buf->data_len;
}

/**
 * @brief 将数据追加到环形接收缓冲区。
 * @param buf 目标环形缓冲区。
 * @param data 数据缓冲区。
 * @param len 待处理的数据长度。
 * @return 无返回值。
 */
static void buffer_append(packet_buffer_t *buf, const uint8_t *data, uint16_t len)
{
    /* 按剩余容量裁剪后写入环形缓冲区。 */
    /* 条件：待追加的数据长度为零。 */
    if (len == 0)
    {
        return;
    }
    /* 变量：环形缓冲区剩余容量。 */
    uint16_t available = buffer_available_space(buf);
    /* 条件：待追加长度超过缓冲区剩余容量。 */
    if (len > available)
    {
        joyinside_log_warn(TAG, "RX buffer overflow, dropping %d bytes", len - available);
        len = available;
    }
    /* 循环变量 i：记录当前处理的数据索引。 */
    for (uint16_t i = 0; i < len; i++)
    {
        buf->buffer[buf->write_pos] = data[i];
        buf->write_pos = (buf->write_pos + 1) % AT_PACKET_BUFFER_SIZE;
        buf->data_len++;
    }
}

/**
 * @brief 查看环形接收缓冲区数据但不消费。
 * @param buf 目标环形缓冲区。
 * @param data 数据缓冲区。
 * @param max_len 允许查看的最大数据长度。
 * @return 实际复制的字节数。
 */
static uint16_t buffer_peek(packet_buffer_t *buf, uint8_t *data, uint16_t max_len)
{
    /* 从读指针复制数据但不消费。 */
    /* 变量：本次允许查看的实际字节数。 */
    uint16_t to_read = (max_len < buf->data_len) ? max_len : buf->data_len;
    /* 变量：查看数据时使用的临时读位置。 */
    uint16_t pos = buf->read_pos;
    /* 循环变量 i：记录当前处理的数据索引。 */
    for (uint16_t i = 0; i < to_read; i++)
    {
        data[i] = buf->buffer[pos];
        pos = (pos + 1) % AT_PACKET_BUFFER_SIZE;
    }
    return to_read;
}

/**
 * @brief 从环形接收缓冲区消费指定长度的数据。
 * @param buf 目标环形缓冲区。
 * @param len 待处理的数据长度。
 * @return 无返回值。
 */
static void buffer_consume(packet_buffer_t *buf, uint16_t len)
{
    /* 推进读指针并扣减有效数据长度。 */
    /* 条件：待消费长度超过缓冲区有效数据长度。 */
    if (len > buf->data_len)
    {
        len = buf->data_len;
    }
    buf->read_pos = (buf->read_pos + len) % AT_PACKET_BUFFER_SIZE;
    buf->data_len -= len;
}

/* 读取环形缓冲区里 pos 位置的两字节大端整数。 */
static uint16_t buffer_u16_at(const packet_buffer_t *buf, uint16_t pos)
{
    return (uint16_t)((buf->buffer[pos] << 8) | buf->buffer[(pos + 1) % AT_PACKET_BUFFER_SIZE]);
}

/* 判断 pos 处的两个字节是不是帧头 'A' 'T'。 */
static bool is_packet_header(const packet_buffer_t *buf, uint16_t pos)
{
    /* 变量：第一个字节是否为 'A'。 */
    bool first_match = buf->buffer[pos] == AT_HEADER_0;
    /* 变量：第二个字节是否为 'T'。 */
    bool second_match = buf->buffer[(pos + 1) % AT_PACKET_BUFFER_SIZE] == AT_HEADER_1;
    return first_match && second_match;
}

/* 无帧头时只保留末尾可能构成半帧头的那几个字节。 */
static void buffer_keep_partial_header(packet_buffer_t *buf, uint16_t available)
{
    /* 条件：剩余数据多于可能构成半帧的保留长度。 */
    if (available > AT_MIN_PACKET_SIZE - 1)
    {
        buffer_consume(buf, available - (AT_MIN_PACKET_SIZE - 1));
    }
}

/* 版本不对时越过帧头重新扫描；返回 true 表示已经重新同步。 */
static bool scan_drop_bad_version(packet_buffer_t *buf, uint16_t offset, uint16_t head)
{
    /* 前置条件：协议版本与本机一致。 */
    if (buffer_u16_at(buf, (head + 2) % AT_PACKET_BUFFER_SIZE) == AT_PROTOCOL_VERSION)
    {
        return false;
    }
    buffer_consume(buf, offset + 2);
    joyinside_log_warn(TAG, "Discarded %d bytes: bad version", offset + 2);
    return true;
}

/* 声明的帧长超过缓冲区容量时丢掉伪帧头；返回 true 表示已经重新同步。 */
static bool scan_drop_oversize(packet_buffer_t *buf, uint16_t total)
{
    /* 前置条件：声明的帧长没有超过缓冲区容量。 */
    if (total <= AT_PACKET_BUFFER_SIZE)
    {
        return false;
    }
    buffer_consume(buf, AT_MIN_PACKET_SIZE);
    joyinside_log_warn(TAG, "Discarded oversize packet claim (len=%d)", total - AT_MIN_PACKET_SIZE);
    return true;
}

/**
 * @brief 检查 offset 处这一帧，说明下一步是继续找、等数据还是重新扫描。
 * @param buf 目标环形缓冲区。
 * @param offset 候选帧头相对读指针的偏移。
 * @param packet_len 找到完整帧时写入帧长度。
 * @return 扫描结果，见 at_scan_result_t。
 */
static at_scan_result_t scan_frame_at(packet_buffer_t *buf, uint16_t offset, uint16_t *packet_len)
{
    /* 变量：有效数据长度，和候选帧头在环形缓冲区中的位置。 */
    uint16_t available = buf->data_len;
    uint16_t head = (buf->read_pos + offset) % AT_PACKET_BUFFER_SIZE;

    /* 前置条件：帧头不匹配、或帧头之后还不足长度字段。 */
    if (!is_packet_header(buf, head))
    {
        return AT_SCAN_NEXT;
    }
    if (available - offset < AT_MIN_PACKET_SIZE - 1)
    {
        return AT_SCAN_NEED_MORE;
    }
    /* 前置条件：版本不对或声明的帧长超容量，都已丢弃字节重新扫描。 */
    if (scan_drop_bad_version(buf, offset, head))
    {
        return AT_SCAN_RESYNC;
    }
    /* 变量：候选帧声明的完整帧长度。 */
    uint16_t total = AT_MIN_PACKET_SIZE + buffer_u16_at(buf, (head + 6) % AT_PACKET_BUFFER_SIZE);
    if (scan_drop_oversize(buf, total))
    {
        return AT_SCAN_RESYNC;
    }
    /* 前置条件：这一帧还没收全，等后续字节。 */
    if (available - offset < total)
    {
        return AT_SCAN_NEED_MORE;
    }

    /* 收尾：丢掉帧头前的无效字节，报告这一帧的长度。 */
    if (offset > 0)
    {
        buffer_consume(buf, offset);
    }
    *packet_len = total;
    return AT_SCAN_FOUND;
}

/* 从偏移 0 起逐位置找帧头；返回第一个不再要求“继续往后找”的结果。 */
static at_scan_result_t scan_frame_offsets(packet_buffer_t *buf, uint16_t available, uint16_t *packet_len)
{
    at_scan_result_t result = AT_SCAN_NEXT; /* 当前偏移的扫描结果。 */

    for (uint16_t offset = 0; offset <= available - AT_MIN_PACKET_SIZE; offset++)
    {
        result = scan_frame_at(buf, offset, packet_len);
        /* 结果不再要求往后找时停止扫描。 */
        if (result != AT_SCAN_NEXT)
        {
            break;
        }
    }
    return result;
}

/**
 * @brief 在环形接收缓冲区中查找完整 AT 帧。
 * @param buf 目标环形缓冲区。
 * @param packet_len 用于接收完整帧长度的输出指针。
 * @return 找到完整帧返回 0，否则返回 -1。
 */
static int find_complete_packet(packet_buffer_t *buf, uint16_t *packet_len)
{
    /* 循环扫描帧头：丢弃无效字节后按新的读位置重新扫描。 */
    for (;;)
    {
        /* 变量：当前环形缓冲区的有效数据长度。 */
        uint16_t available = buf->data_len;
        /* 前置条件：有效数据不足一帧的最小长度。 */
        if (available < AT_MIN_PACKET_SIZE)
        {
            return -1;
        }
        at_scan_result_t result = scan_frame_offsets(buf, available, packet_len); /* 本轮扫描结果。 */
        /* 条件：找到完整帧返回 0；这一帧还没收全时等后续数据。 */
        if (result == AT_SCAN_FOUND)
        {
            return 0;
        }
        if (result == AT_SCAN_NEED_MORE)
        {
            return -1;
        }
        /* 条件：整段都没有帧头，只留半帧头的末尾字节。 */
        if (result == AT_SCAN_NEXT)
        {
            buffer_keep_partial_header(buf, available);
            return -1;
        }
    }
}

/* 校验帧头、版本、长度和校验和，取出命令标识与载荷长度。 */
static bool decode_frame(const uint8_t *data, uint16_t length, uint16_t *action_id, uint16_t *payload_len)
{
    /* 前置条件：帧指针为空，或帧长度小于协议最小长度。 */
    if (data == NULL || length < AT_MIN_PACKET_SIZE)
    {
        joyinside_log_err(TAG, "RX drop: frame too short (%d)", length);
        return false;
    }
    /* 前置条件：帧头与 AT 协议标识不一致。 */
    uint16_t header = (data[0] << 8) | data[1];
    if (header != AT_PROTOCOL_HEADER)
    {
        joyinside_log_err(TAG, "RX drop: bad header 0x%04X", header);
        return false;
    }
    /* 前置条件：帧版本与支持的协议版本不一致。 */
    uint16_t version = (data[2] << 8) | data[3];
    if (version != AT_PROTOCOL_VERSION)
    {
        joyinside_log_err(TAG, "RX drop: unsupported version 0x%04X", version);
        return false;
    }
    /* 前置条件：载荷长度超过上限，或实际帧长度与声明长度不一致。 */
    *action_id = (data[4] << 8) | data[5];
    *payload_len = (data[6] << 8) | data[7];
    if (*payload_len > AT_UART_PAYLOAD_MAX || length != AT_MIN_PACKET_SIZE + *payload_len)
    {
        joyinside_log_err(TAG, "RX drop: length mismatch (payload=%d, frame=%d)", *payload_len, length);
        return false;
    }
    /* 前置条件：帧内校验字节与本机算出的校验和不一致。 */
    uint8_t framed_sum = data[AT_MIN_PACKET_SIZE - 1 + *payload_len];
    uint8_t computed_sum = at_checksum(data, length - 1);
    if (computed_sum != framed_sum)
    {
        joyinside_log_err(TAG, "RX drop: checksum expect 0x%02X got 0x%02X", framed_sum, computed_sum);
        return false;
    }
    return true;
}

/* 把认领到的响应交给发送任务，没有匹配命令时按主动上报分发。 */
static void dispatch_frame(uint16_t action_id, const uint8_t *payload, uint16_t payload_len)
{
    /* 变量：用于保存被认领响应对应的命令。 */
    at_uart_cmd_t rsp_cmd =
    {
        0
    };
    /* 条件：收到的帧成功匹配并认领了待处理响应。 */
    if (claim_pending_rsp(action_id, &rsp_cmd))
    {
        /* 条件：发送任务句柄有效。 */
        if (s_g.send_task)
        {
            xTaskNotifyGive(s_g.send_task);
        }
        /* 条件：被认领命令设置了响应回调。 */
        if (rsp_cmd.rsp_cb)
        {
            rsp_cmd.rsp_cb(payload, payload_len, rsp_cmd.user_data);
            return;
        }
    }
    /* 未匹配命令，或命令没有响应回调时按主动上报分发。 */
    if (s_g.async_cb)
    {
        s_g.async_cb(action_id, payload, payload_len, s_g.async_ctx);
    }
}

/**
 * @brief 校验并分发收到的 AT 协议帧。
 * @param data 数据缓冲区。
 * @param length 数据长度。
 * @return 无返回值。
 */
static void on_frame_received(const uint8_t *data, uint16_t length)
{
    /* 变量：收到帧的命令标识。 */
    uint16_t action_id = 0;
    /* 变量：收到帧声明的载荷长度。 */
    uint16_t payload_len = 0;

    /* 前置条件：帧格式不合法，直接丢弃。 */
    if (!decode_frame(data, length, &action_id, &payload_len))
    {
        return;
    }

    joyinside_log_info(TAG, "RX action=0x%04X len=%d frame=%d", action_id, payload_len, length);
    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_INFO, data, length);

    /* 匹配待响应命令；未匹配时按异步事件分发。 */
    const uint8_t *payload = (payload_len > 0) ? &data[AT_MIN_PACKET_SIZE - 1] : NULL;
    dispatch_frame(action_id, payload, payload_len);
}

/* ── XMODEM 发送模式 ────────────────────────────────────────────────────── */

/* 发送器回调直接操作 UART1 和已打开的固件文件，接收任务通过
    xmodem_transmit_process() 轮询驱动。 */

/**
 * @brief 向 UART 写入 XMODEM 数据。
 * @param len 待处理的数据长度。
 * @param data 数据缓冲区。
 * @param write_status 用于接收完整写入状态的输出指针。
 * @return UART 实际写入字节数。
 */
static int xmodem_uart_write(const uint32_t len, uint8_t *data, uint8_t *write_status)
{
    /* 向 UART 写入 XMODEM 数据并返回完整写入状态。 */
    /* 变量：XMODEM 数据的 UART 实际写入长度。 */
    int ret = uart_write_bytes(AT_UART_NUM, (const char *)data, len);
    *write_status = (ret == (int)len);
    return ret;
}

/**
 * @brief 从 UART 读取 XMODEM 应答数据。
 * @param len 待处理的数据长度。
 * @param data 数据缓冲区。
 * @param read_size 用于接收实际读取长度的输出指针。
 * @return 读到数据返回 true，否则返回 false。
 */
static int xmodem_uart_read(const uint32_t len, uint8_t *data, uint32_t *read_size)
{
    /* 按轮询周期读取 XMODEM 应答数据。 */
    /* 变量：XMODEM 应答的 UART 实际读取长度。 */
    int ret = uart_read_bytes(AT_UART_NUM, data, len, pdMS_TO_TICKS(AT_XMODEM_POLL_MS));
    /* 条件：UART 本轮读取到了数据。 */
    if (ret > 0)
    {
        *read_size = ret;
        return true;
    }
    *read_size = 0;
    return false;
}

/**
 * @brief 获取指定偏移处的 XMODEM 固件数据。
 * @param offset 固件数据起始偏移。
 * @param buffer 固件数据输出缓冲区。
 * @param buffer_size 固件数据块大小。
 * @return 获取成功返回 0，失败返回 -1。
 */
static int xmodem_get_fireware_data(const uint32_t offset, uint8_t *buffer, size_t buffer_size)
{
    /* 优先从流回调按需取块，否则读取固件文件并补齐末块。 */
    /* 条件：已设置流式固件读取回调。 */
    if (s_g.xmodem_stream_cb)
    {
        return s_g.xmodem_stream_cb(offset, buffer, buffer_size, s_g.xmodem_stream_ctx);
    }
    /* 条件：固件文件描述符无效。 */
    if (s_g.xmodem_fd < 0)
    {
        return -1;
    }
    /* 条件：固件文件定位到指定偏移失败。 */
    if (lseek(s_g.xmodem_fd, (off_t)offset, SEEK_SET) < 0)
    {
        joyinside_log_err(TAG, "XMODEM lseek failed, errno=%d", errno);
        return -1;
    }
    /* 变量：固件文件的实际读取长度。 */
    ssize_t ret = read(s_g.xmodem_fd, buffer, buffer_size);
    /* 条件：固件文件读取失败。 */
    if (ret < 0)
    {
        joyinside_log_err(TAG, "XMODEM read failed, errno=%d", errno);
        return -1;
    }
    /* 按 XMODEM 要求用 CTRL-Z 补齐最后一个短块。 */
    /* 条件：实际读取长度小于数据块大小。 */
    if ((size_t)ret < buffer_size)
    {
        memset(buffer + ret, CTRL_Z, buffer_size - ret);
    }
    return 0;
}

/**
 * @brief 检查 XMODEM 输入通道是否为空。
 * @return 输入通道为空返回 1，否则返回 0。
 */
static int xmodem_is_inbound_empty(void)
{
    /* 检查 UART 接收缓冲区是否为空。 */
    /* 变量：UART 接收缓冲区内的待读字节数。 */
    size_t size = 0;
    uart_get_buffered_data_len(AT_UART_NUM, &size);
    return size == 0;
}

/**
 * @brief 检查 XMODEM 输出通道是否已满。
 * @return 固定返回 false，表示输出通道可写。
 */
static int xmodem_is_outbound_full(void)
{
    /* 告知发送器当前输出通道可写。 */
    return false;
}

/**
 * @brief 从固件文件创建并配置 XMODEM 发送器。
 * @param fireware_path 固件文件路径。
 * @param fireware_size 固件数据总长度。
 * @param block_size XMODEM 数据块大小。
 * @return 成功返回 ESP_OK，失败返回对应错误码。
 */
static esp_err_t xmodem_transmitter_open(const char *fireware_path, size_t fireware_size, size_t block_size)
{
    /* 打开固件文件并创建、配置 XMODEM 发送器。 */
    s_g.xmodem_fd = open(fireware_path, O_RDONLY);
    /* 条件：固件文件描述符无效。 */
    if (s_g.xmodem_fd < 0)
    {
        joyinside_log_err(TAG, "XMODEM: open %s failed", fireware_path);
        return ESP_FAIL;
    }
    /* 将发送长度向上对齐到整块，避免整除时额外发送全 CTRL-Z 块。 */
    s_g.xmodem_size = ((fireware_size + block_size - 1) / block_size) * block_size;

    s_g.xmodem = xmodem_transmit_create(s_g.xmodem_size, block_size);
    /* 条件：XMODEM 发送器创建失败或尚未准备。 */
    if (!s_g.xmodem)
    {
        joyinside_log_err(TAG, "XMODEM: create transmitter failed");
        close(s_g.xmodem_fd);
        s_g.xmodem_fd = -1;
        return ESP_FAIL;
    }
    xmodem_transmitter_set_callback_write(s_g.xmodem, xmodem_uart_write);
    xmodem_transmitter_set_callback_read(s_g.xmodem, xmodem_uart_read);
    xmodem_transmitter_set_callback_get_buffer(s_g.xmodem, xmodem_get_fireware_data);
    xmodem_transmitter_set_callback_is_inbound_empty(s_g.xmodem, xmodem_is_inbound_empty);
    xmodem_transmitter_set_callback_is_outbound_full(s_g.xmodem, xmodem_is_outbound_full);
    return ESP_OK;
}

/* 流式模式不打开文件，每个数据块由调用方回调提供。 */
/**
 * @brief 从流式数据源创建并配置 XMODEM 发送器。
 * @param fireware_size 固件数据总长度。
 * @param block_size XMODEM 数据块大小。
 * @param cb 流式读取回调或完成回调。
 * @param ctx 回调上下文。
 * @return 成功返回 ESP_OK，失败返回对应错误码。
 */
static esp_err_t
xmodem_transmitter_open_stream(size_t fireware_size,
                               size_t block_size,
                               at_uart_xmodem_stream_cb_t cb,
                               void *ctx)
{
    /* 绑定流式数据源并创建、配置 XMODEM 发送器。 */
    /* 条件：流式固件读取回调为空。 */
    if (!cb)
    {
        joyinside_log_err(TAG, "XMODEM: prepare_stream with NULL cb");
        return ESP_FAIL;
    }
    s_g.xmodem_fd = -1;
    /* 将发送长度向上对齐到整块，避免整除时额外发送全 CTRL-Z 块。 */
    s_g.xmodem_size = ((fireware_size + block_size - 1) / block_size) * block_size;

    s_g.xmodem = xmodem_transmit_create(s_g.xmodem_size, block_size);
    /* 条件：XMODEM 发送器创建失败或尚未准备。 */
    if (!s_g.xmodem)
    {
        joyinside_log_err(TAG, "XMODEM: create transmitter failed");
        return ESP_FAIL;
    }
    s_g.xmodem_stream_cb = cb;
    s_g.xmodem_stream_ctx = ctx;
    xmodem_transmitter_set_callback_write(s_g.xmodem, xmodem_uart_write);
    xmodem_transmitter_set_callback_read(s_g.xmodem, xmodem_uart_read);
    xmodem_transmitter_set_callback_get_buffer(s_g.xmodem, xmodem_get_fireware_data);
    xmodem_transmitter_set_callback_is_inbound_empty(s_g.xmodem, xmodem_is_inbound_empty);
    xmodem_transmitter_set_callback_is_outbound_full(s_g.xmodem, xmodem_is_outbound_full);
    return ESP_OK;
}

/**
 * @brief 销毁 XMODEM 发送器并释放数据源。
 * @return 无返回值。
 */
static void xmodem_transmitter_close(void)
{
    /* 销毁发送器并释放文件及流式来源。 */
    /* 条件：XMODEM 发送器句柄有效。 */
    if (s_g.xmodem)
    {
        xmodem_transmit_destroy(s_g.xmodem);
        s_g.xmodem = NULL;
    }
    /* 条件：固件文件描述符有效。 */
    if (s_g.xmodem_fd >= 0)
    {
        close(s_g.xmodem_fd);
        s_g.xmodem_fd = -1;
    }
    s_g.xmodem_stream_cb = NULL;
    s_g.xmodem_stream_ctx = NULL;
}

/* 退出 XMODEM 并恢复 AT 分帧，由接收任务执行。 */
/**
 * @brief 退出 XMODEM 模式并恢复 AT 模式。
 * @return 无返回值。
 */
static void xmodem_exit_mode(void)
{
    /* 清空串口输入并在锁内恢复 AT 模式。 */
    joyinside_log_info(TAG, "exit XMODEM mode");
    uart_flush_input(AT_UART_NUM);
    xSemaphoreTake(s_g.xmodem_lock, portMAX_DELAY);
    s_g.mode = AT_UART_MODE_AT;
    xmodem_transmitter_close();
    xSemaphoreGive(s_g.xmodem_lock);
}

/* ── 后台任务 ───────────────────────────────────────────────────────────── */

/* 把环形缓冲区里已经收全的帧全部取出来分发。 */
static void drain_frames(packet_buffer_t *buf, uint8_t *pkt)
{
    /* 变量：解析得到的完整帧长度。 */
    uint16_t packet_len = 0;
    while (find_complete_packet(buf, &packet_len) == 0)
    {
        /* 条件：取出的字节数不足一帧，等后续数据。 */
        if (buffer_peek(buf, pkt, packet_len) != packet_len)
        {
            break;
        }
        on_frame_received(pkt, packet_len);
        buffer_consume(buf, packet_len);
    }
}

/* 缓冲区被写满说明里面已经没有可用帧头，清空重来。 */
static void buffer_drop_if_full(packet_buffer_t *buf, const char *source)
{
    /* 前置条件：缓冲区还没占满。 */
    if (buf->data_len != AT_PACKET_BUFFER_SIZE)
    {
        return;
    }
    joyinside_log_warn(TAG, "%s buffer full, reset", source);
    buffer_init(buf);
}

/* 推进一次 XMODEM 发送器；传输结束时退出该模式并回调结果。 */
static void xmodem_poll_once(void)
{
    xmodem_transmit_process(s_g.xmodem, xTaskGetTickCount() * portTICK_PERIOD_MS);
    /* 变量：XMODEM 发送器的当前状态。 */
    xmodem_transmit_status_t st = xmodem_transmit_state(s_g.xmodem);
    /* 前置条件：传输还没结束。 */
    if (st != XMODEM_TRANSMIT_COMPLETE && st != XMODEM_TRANSMIT_ABOUT_TRANSFER)
    {
        return;
    }

    /* 变量：XMODEM 传输是否正常完成。 */
    bool ok = (st == XMODEM_TRANSMIT_COMPLETE);
    joyinside_log_info(TAG, "XMODEM transmit %s", ok ? "complete" : "failed");
    xmodem_exit_mode();
    /* 条件：已设置 XMODEM 传输完成回调。 */
    if (s_g.xmodem_done_cb)
    {
        s_g.xmodem_done_cb(ok, s_g.xmodem_done_ctx);
    }
}

/* 半帧约 1.5 秒没有新数据就当作中止，清空避免解析一直卡住。 */
static void usj_drop_stale_frame(uint32_t *idle_polls)
{
    /* 前置条件：缓冲区里没有残帧，或还没到刷新阈值。 */
    if (s_g.usj_buffer.data_len == 0 || ++(*idle_polls) < AT_USJ_STALE_TICKS)
    {
        return;
    }
    joyinside_log_warn(TAG, "USB-JTAG stale partial frame, flush");
    buffer_init(&s_g.usj_buffer);
    *idle_polls = 0;
}

/* 为接收任务申请临时收包缓冲和整帧缓冲；任一失败时打印日志并释放。 */
static bool rx_buffers_alloc(uint8_t **temp, uint8_t **pkt, const char *task_name)
{
    *temp = app_mem_alloc_psram(AT_UART_RX_BUF_SIZE);
    *pkt = app_mem_alloc_psram(AT_PACKET_BUFFER_SIZE);
    /* 前置条件：两个缓冲区都申请成功。 */
    if (*temp && *pkt)
    {
        return true;
    }
    joyinside_log_err(TAG, "%s: OOM", task_name);
    app_mem_free(*temp);
    app_mem_free(*pkt);
    return false;
}

/**
 * @brief 持续接收并处理 UART 数据。
 * @param arg FreeRTOS 任务参数，本实现未使用。
 * @return 无返回值。
 */
static void at_recv_task(void *arg)
{
    (void)arg;
    /* 变量：任务使用的临时接收缓冲区。 */
    uint8_t *temp = NULL;
    /* 变量：任务使用的完整帧缓冲区。 */
    uint8_t *pkt = NULL;
    /* 前置条件：缓冲区申请失败，任务直接退出。 */
    if (!rx_buffers_alloc(&temp, &pkt, "RX task"))
    {
        vTaskDelete(NULL);
        return;
    }
    buffer_init(&s_g.rx_buffer);
    joyinside_log_info(TAG, "RX task started");

    while (s_g.running)
    {
        /* XMODEM 独占期间由本任务推进发送器，不解析 AT 帧。 */
        if (s_g.mode == AT_UART_MODE_XMODEM)
        {
            xmodem_poll_once();
            vTaskDelay(pdMS_TO_TICKS(AT_XMODEM_POLL_MS));
            continue;
        }
        /* 读一次 UART1，把收全的帧分发出去。 */
        int len = uart_read_bytes(AT_UART_NUM, temp, AT_UART_RX_BUF_SIZE, pdMS_TO_TICKS(AT_RX_POLL_MS));
        /* 条件：本轮没有读到数据。 */
        if (len > 0)
        {
            buffer_append(&s_g.rx_buffer, temp, len);
            drain_frames(&s_g.rx_buffer, pkt);
            buffer_drop_if_full(&s_g.rx_buffer, "RX");
        }
    }

    app_mem_free(temp);
    app_mem_free(pkt);
    vTaskDelete(NULL);
}

/* 原始透传期间把 PC 字节直接转给 US673；返回 true 表示本轮已处理完。 */
static bool usj_forward_raw(const uint8_t *data, int len)
{
    /* 前置条件：没有设置透传状态回调，或当前不在原始透传。 */
    if (!s_g.raw_active || !s_g.raw_active())
    {
        return false;
    }
    /* 条件：本轮读到数据，且已设置原始数据接收回调。 */
    if (len > 0 && s_g.raw_sink)
    {
        s_g.raw_sink(data, len);
    }
    return true;
}

/* 读一次 USB-JTAG：透传转发、残帧清理、AT 拼帧分发。 */
static void usj_poll_once(uint8_t *temp, uint8_t *pkt, uint32_t *idle_polls)
{
    /* 变量：本轮从 USB-JTAG 读取的字节数。 */
    int len = usb_serial_jtag_read_bytes(temp, AT_UART_RX_BUF_SIZE, pdMS_TO_TICKS(AT_RX_POLL_MS));

    /* LOTA 透传时 PC 原始数据直接转给 US673，不做 AT 组帧。 */
    if (usj_forward_raw(temp, len))
    {
        return;
    }
    /* 条件：本轮没有读到数据，按残帧超时处理。 */
    if (len <= 0)
    {
        usj_drop_stale_frame(idle_polls);
        return;
    }

    /* 把字节收进环形缓冲区，逐帧分发出去。 */
    *idle_polls = 0;
    buffer_append(&s_g.usj_buffer, temp, len);
    drain_frames(&s_g.usj_buffer, pkt);
    buffer_drop_if_full(&s_g.usj_buffer, "USB-JTAG");
}

/**
 * @brief 持续接收并处理 USB-JTAG 数据。
 * @param arg FreeRTOS 任务参数，本实现未使用。
 * @return 无返回值。
 */
static void at_usj_recv_task(void *arg)
{
    (void)arg;
    /* 变量：任务使用的临时接收缓冲区。 */
    uint8_t *temp = NULL;
    /* 变量：任务使用的完整帧缓冲区。 */
    uint8_t *pkt = NULL;
    /* 前置条件：缓冲区申请失败，任务直接退出。 */
    if (!rx_buffers_alloc(&temp, &pkt, "USB-JTAG RX task"))
    {
        vTaskDelete(NULL);
        return;
    }
    buffer_init(&s_g.usj_buffer);
    joyinside_log_info(TAG, "USB-JTAG command receiver started");
    /* 变量：USB-JTAG 残帧连续无数据的轮询次数。 */
    uint32_t idle_polls = 0;

    while (s_g.running)
    {
        usj_poll_once(temp, pkt, &idle_polls);
    }

    app_mem_free(temp);
    app_mem_free(pkt);
    vTaskDelete(NULL);
}

/* 命令被取消时用空载荷回调一次，告诉调用方这次没有响应。 */
static void reply_cmd_cancelled(void)
{
    /* 前置条件：当前命令没有设置响应回调。 */
    if (!s_g.current_cmd.rsp_cb)
    {
        return;
    }
    s_g.current_cmd.rsp_cb(NULL, 0, s_g.current_cmd.user_data);
}

/* 写帧并等匹配响应；等满 timeout_ms 仍没有响应时按超时回调一次。 */
static void send_and_wait_response(void)
{
    /* 清掉上一轮遗留的通知，免得把旧响应当成本次结果。 */
    (void)ulTaskNotifyTake(pdTRUE, 0);

    xSemaphoreTake(s_g.rsp_lock, portMAX_DELAY);
    s_g.waiting_rsp = true;
    xSemaphoreGive(s_g.rsp_lock);

    at_send_frame(&s_g.current_cmd);

    /* 前置条件：命令没有响应回调，或已经收到响应通知。 */
    if (!s_g.current_cmd.rsp_cb ||
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(s_g.current_cmd.timeout_ms)) != 0)
    {
        return;
    }

    /* 变量：用于保存被认领的超时命令。 */
    at_uart_cmd_t timeout_cmd =
    {
        0
    };
    /* 条件：超时那一刻仍没有人认领这条命令。 */
    if (!timeout_claim_rsp(&timeout_cmd))
    {
        return;
    }
    joyinside_log_warn(TAG, "Action 0x%04X: response timeout", timeout_cmd.action_id);
    /* 条件：超时命令设置了响应回调；锁保证超时与响应只有一方触发。 */
    if (timeout_cmd.rsp_cb)
    {
        timeout_cmd.rsp_cb(NULL, 0, timeout_cmd.user_data);
    }
}

/**
 * @brief 串行发送 AT 命令并处理响应超时。
 * @param arg FreeRTOS 任务参数，本实现未使用。
 * @return 无返回值。
 */
static void at_send_task(void *arg)
{
    (void)arg;

    while (s_g.running)
    {
        /* 前置条件：这一轮没有等到命令。 */
        if (xQueueReceive(s_g.tx_queue, &s_g.current_cmd, pdMS_TO_TICKS(AT_SEND_WAIT_CMD_MS)) != pdTRUE)
        {
            continue;
        }
        /* XMODEM 独占 UART1 时丢弃漏过入队检查的命令，免得破坏传输。 */
        if (s_g.mode == AT_UART_MODE_XMODEM)
        {
            reply_cmd_cancelled();
            continue;
        }
        /* 条件：命令的发送前检查判定不允许发送。 */
        if (s_g.current_cmd.pre_send && !s_g.current_cmd.pre_send(s_g.current_cmd.user_data))
        {
            reply_cmd_cancelled();
            continue;
        }

        send_and_wait_response();
    }

    /* 任务栈位于 PSRAM，须用 WithCaps 接口自删以释放外部栈。 */
    vTaskDeleteWithCaps(NULL);
}

/**
 * @brief 将 AT 命令提交到发送队列。
 * @param cmd 待发送的命令描述。
 * @return 成功入队返回 true，否则返回 false。
 */
static bool transceiver_send(const at_uart_cmd_t *cmd)
{
    /* 检查队列及模式后提交发送命令。 */
    /* 条件：发送队列尚未创建，或发送队列已无空位。 */
    if (!s_g.tx_queue || uxQueueSpacesAvailable(s_g.tx_queue) == 0)
    {
        return false;
    }
    /* 条件：当前处于 XMODEM 独占传输模式。 */
    if (s_g.mode == AT_UART_MODE_XMODEM)
    {
        return false;
    }
    return xQueueSend(s_g.tx_queue, cmd, pdMS_TO_TICKS(AT_TX_ENQUEUE_TIMEOUT_MS)) == pdTRUE;
}

/* ── 公共接口 ───────────────────────────────────────────────────────────── */

/**
 * @brief 提交带发送前置检查的 AT 命令。
 * @param action_id 收到或发送的命令标识。
 * @param rsp_action_id 期望响应的命令标识。
 * @param payload 命令载荷，可为空。
 * @param len 待处理的数据长度。
 * @param timeout_ms 响应等待超时时间，单位毫秒。
 * @param pre_send 发送前置检查回调，可为空。
 * @param rsp_cb 响应结果回调，可为空。
 * @param user_data 传递给回调的用户上下文。
 * @return 成功入队返回 true，否则返回 false。
 */
bool drv_at_uart_send_guarded(uint16_t action_id,
                              uint16_t rsp_action_id,
                              const uint8_t *payload,
                              uint16_t len,
                              uint32_t timeout_ms,
                              at_uart_pre_send_cb_t pre_send,
                              at_uart_rsp_cb_t rsp_cb,
                              void *user_data)
{
    /* 校验并封装带发送前置检查的异步命令。 */
    /* 条件：载荷长度超过协议允许的最大值。 */
    if (len > AT_UART_PAYLOAD_MAX)
    {
        joyinside_log_err(TAG, "Send failed: payload %d exceeds max %d", len, AT_UART_PAYLOAD_MAX);
        return false;
    }
    /* 变量：待提交或直接发送的 AT 命令。 */
    at_uart_cmd_t cmd =
    {
        0
    };
    cmd.action_id = action_id;
    cmd.rsp_action_id = rsp_action_id;
    cmd.payload_len = len;
    cmd.timeout_ms = timeout_ms;
    cmd.pre_send = pre_send;
    cmd.rsp_cb = rsp_cb;
    cmd.user_data = user_data;
    /* 条件：载荷长度大于零，且载荷指针有效。 */
    if (len > 0 && payload)
    {
        memcpy(cmd.payload, payload, len);
    }
    return transceiver_send(&cmd);
}

/**
 * @brief 提交普通 AT 命令。
 * @param action_id 收到或发送的命令标识。
 * @param rsp_action_id 期望响应的命令标识。
 * @param payload 命令载荷，可为空。
 * @param len 待处理的数据长度。
 * @param timeout_ms 响应等待超时时间，单位毫秒。
 * @param rsp_cb 响应结果回调，可为空。
 * @param user_data 传递给回调的用户上下文。
 * @return 成功入队返回 true，否则返回 false。
 */
bool drv_at_uart_send(uint16_t action_id,
                                            uint16_t rsp_action_id,
                                            const uint8_t *payload,
                                            uint16_t len,
                                            uint32_t timeout_ms,
                                            at_uart_rsp_cb_t rsp_cb,
                                            void *user_data)
{
    /* 复用受保护发送接口提交普通命令。 */
    return drv_at_uart_send_guarded(action_id,
                                    rsp_action_id,
                                    payload,
                                    len,
                                    timeout_ms,
                                    NULL,
                                    rsp_cb,
                                    user_data);
}

/**
 * @brief 直接发送无需响应的 AT 命令。
 * @param action_id 收到或发送的命令标识。
 * @param payload 命令载荷，可为空。
 * @param len 待处理的数据长度。
 * @return 完整发送返回 true，否则返回 false。
 */
bool drv_at_uart_raw_send(uint16_t action_id, const uint8_t *payload, uint16_t len)
{
    /* 校验并直接组帧发送无响应命令。 */
    /* 条件：载荷长度超过协议允许的最大值。 */
    if (len > AT_UART_PAYLOAD_MAX)
    {
        joyinside_log_err(TAG, "Raw send failed: payload %d exceeds max %d", len, AT_UART_PAYLOAD_MAX);
        return false;
    }
    /* 条件：当前处于 XMODEM 独占传输模式。 */
    if (s_g.mode == AT_UART_MODE_XMODEM)
    {
        return false;
    }
    /* 变量：待提交或直接发送的 AT 命令。 */
    at_uart_cmd_t cmd =
    {
        0
    };
    cmd.action_id = action_id;
    cmd.payload_len = len;
    /* 条件：载荷长度大于零，且载荷指针有效。 */
    if (len > 0 && payload)
    {
        memcpy(cmd.payload, payload, len);
    }
    return at_send_frame(&cmd);
}

/**
 * @brief 等待 UART 发送缓冲区清空。
 * @return 无返回值。
 */
void drv_at_uart_flush_tx(void)
{
    /* 阻塞等待 UART 发送完成。 */
    uart_wait_tx_done(AT_UART_NUM, portMAX_DELAY);
}

/**
 * @brief 设置 XMODEM 传输完成回调。
 * @param cb 流式读取回调或完成回调。
 * @param ctx 回调上下文。
 * @return 无返回值。
 */
void drv_at_uart_set_xmodem_done_cb(at_uart_xmodem_done_cb_t cb, void *ctx)
{
    /* 保存 XMODEM 完成回调及上下文。 */
    s_g.xmodem_done_cb = cb;
    s_g.xmodem_done_ctx = ctx;
}

/**
 * @brief 从固件文件准备 XMODEM 传输。
 * @param fireware_path 固件文件路径。
 * @param fireware_size 固件数据总长度。
 * @param block_size XMODEM 数据块大小。
 * @return 成功返回 ESP_OK，失败返回对应错误码。
 */
esp_err_t drv_at_uart_xmodem_prepare(const char *fireware_path, size_t fireware_size, size_t block_size)
{
    /* 在锁内从固件文件准备 XMODEM 发送器。 */
    /* 条件：驱动当前未处于运行状态。 */
    if (!s_g.running)
    {
        return ESP_ERR_INVALID_STATE;
    }
    joyinside_log_info(TAG,
                       "XMODEM prepare: %s (%u bytes, %uB blocks)",
                       fireware_path,
                       (unsigned)fireware_size,
                       (unsigned)block_size);
    /* 串行化检查与打开，避免两路同时启动导致重复发送器和文件泄漏。 */
    xSemaphoreTake(s_g.xmodem_lock, portMAX_DELAY);
    /* 变量：XMODEM 发送器准备结果。 */
    esp_err_t err;
    /* 条件：当前已进入 XMODEM 模式，或已经存在已准备的发送器。 */
    if (s_g.mode == AT_UART_MODE_XMODEM || s_g.xmodem)
    {
        joyinside_log_warn(TAG, "XMODEM already active");
        err = ESP_ERR_INVALID_STATE;
    }
    /* 条件：上述条件均不满足。 */
    else
    {
        err = xmodem_transmitter_open(fireware_path, fireware_size, block_size);
    }
    xSemaphoreGive(s_g.xmodem_lock);
    return err;
}

/**
 * @brief 从流式数据源准备 XMODEM 传输。
 * @param fireware_size 固件数据总长度。
 * @param block_size XMODEM 数据块大小。
 * @param cb 流式读取回调或完成回调。
 * @param ctx 回调上下文。
 * @return 成功返回 ESP_OK，失败返回对应错误码。
 */
esp_err_t
drv_at_uart_xmodem_prepare_stream(size_t fireware_size,
                                  size_t block_size,
                                  at_uart_xmodem_stream_cb_t cb,
                                  void *ctx)
{
    /* 在锁内从流式来源准备 XMODEM 发送器。 */
    /* 条件：驱动当前未处于运行状态。 */
    if (!s_g.running)
    {
        return ESP_ERR_INVALID_STATE;
    }
    joyinside_log_info(TAG,
                       "XMODEM prepare_stream: %u bytes, %uB blocks",
                       (unsigned)fireware_size,
                       (unsigned)block_size);
    /* 与文件准备路径一致，串行化两路入口。 */
    xSemaphoreTake(s_g.xmodem_lock, portMAX_DELAY);
    /* 变量：XMODEM 发送器准备结果。 */
    esp_err_t err;
    /* 条件：当前已进入 XMODEM 模式，或已经存在已准备的发送器。 */
    if (s_g.mode == AT_UART_MODE_XMODEM || s_g.xmodem)
    {
        joyinside_log_warn(TAG, "XMODEM already active");
        err = ESP_ERR_INVALID_STATE;
    }
    /* 条件：上述条件均不满足。 */
    else
    {
        err = xmodem_transmitter_open_stream(fireware_size, block_size, cb, ctx);
    }
    xSemaphoreGive(s_g.xmodem_lock);
    return err;
}

/**
 * @brief 提交已准备的 XMODEM 传输。
 * @return 无返回值。
 */
void drv_at_uart_xmodem_commit(void)
{
    /* 确认发送器已准备后切换至 XMODEM 模式。 */
    xSemaphoreTake(s_g.xmodem_lock, portMAX_DELAY);
    /* 条件：XMODEM 发送器创建失败或尚未准备。 */
    if (!s_g.xmodem)
    {
        xSemaphoreGive(s_g.xmodem_lock);
        joyinside_log_err(TAG, "XMODEM commit with nothing prepared");
        return;
    }
    joyinside_log_info(TAG, "enter XMODEM mode");
    /* 等启动响应完整发出后清空接收区，确保从干净链路开始传输。 */
    uart_wait_tx_done(AT_UART_NUM, portMAX_DELAY);
    uart_flush_input(AT_UART_NUM);
    s_g.mode = AT_UART_MODE_XMODEM;
    xSemaphoreGive(s_g.xmodem_lock);
}

/**
 * @brief 撤销尚未提交的 XMODEM 传输。
 * @return 无返回值。
 */
void drv_at_uart_xmodem_abort(void)
{
    /* 撤销尚未提交的 XMODEM 发送器。 */
    xSemaphoreTake(s_g.xmodem_lock, portMAX_DELAY);
    /* 条件：当前尚未提交进入 XMODEM 模式。 */
    if (s_g.mode != AT_UART_MODE_XMODEM)
    {
        xmodem_transmitter_close(); /* 撤销已准备但未提交的发送器 */
    }
    /* 已提交时由接收任务负责结束发送事务。 */
    xSemaphoreGive(s_g.xmodem_lock);
}

/* ── US673 本地刷机桥接（原始透传）──────────────────────────────────────── */

/**
 * @brief 设置 USB-JTAG 原始透传回调。
 * @param active 原始透传状态查询回调。
 * @param sink 原始透传数据接收回调。
 * @return 无返回值。
 */
void drv_at_uart_set_raw_passthrough(drv_at_uart_raw_active_cb_t active, drv_at_uart_raw_sink_cb_t sink)
{
    /* 设置原始透传状态及数据接收回调。 */
    s_g.raw_active = active;
    s_g.raw_sink = sink;
}

/**
 * @brief 通过 USB-JTAG 发送原始数据。
 * @param data 数据缓冲区。
 * @param len 待处理的数据长度。
 * @return 无返回值。
 */
void drv_at_uart_usj_write_raw(const uint8_t *data, int len)
{
    /* 通过已安装的 USB-JTAG 驱动发送原始数据。 */
    /* 条件：USB-JTAG 驱动已安装、数据指针有效，且数据长度大于零。 */
    if (s_g.usj_installed && data && len > 0)
    {
        usb_serial_jtag_write_bytes(data, len, pdMS_TO_TICKS(AT_USJ_WRITE_TIMEOUT_MS));
    }
}

/* 记住调用方的异步上报回调；调用方不传配置时保持空回调。 */
static void config_apply(const drv_at_uart_config_t *config)
{
    /* 前置条件：调用方没有传驱动配置。 */
    if (!config)
    {
        return;
    }
    s_g.async_cb = config->async_cb;
    s_g.async_ctx = config->ctx;
}

/* 按 AT 协议参数安装 UART1 驱动和引脚。 */
static esp_err_t uart_install(void)
{
    /* 变量：UART 通信参数配置。 */
    uart_config_t cfg =
    {
        .baud_rate = AT_UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    /* 条件：UART 参数配置失败、引脚配置失败，或驱动安装失败。 */
    if (uart_param_config(AT_UART_NUM, &cfg) != ESP_OK ||
        uart_set_pin(AT_UART_NUM,
                     AT_UART_TX_PIN,
                     AT_UART_RX_PIN,
                     UART_PIN_NO_CHANGE,
                     UART_PIN_NO_CHANGE) != ESP_OK ||
        uart_driver_install(AT_UART_NUM, AT_UART_RX_BUF_SIZE, AT_UART_TX_BUF_SIZE, 0, NULL, 0) != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: UART1 driver install/config error");
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* 创建响应锁、XMODEM 锁和发送队列；任意一个失败就回滚已建好的。 */
static esp_err_t sync_resources_create(void)
{
    s_g.rsp_lock = xSemaphoreCreateMutex();
    s_g.xmodem_lock = xSemaphoreCreateMutex();
    s_g.tx_queue = xQueueCreateWithCaps(AT_TX_QUEUE_LEN, sizeof(at_uart_cmd_t), MALLOC_CAP_SPIRAM);
    /* 条件：响应锁创建失败、XMODEM 锁创建失败，或发送队列创建失败。 */
    if (!s_g.rsp_lock || !s_g.xmodem_lock || !s_g.tx_queue)
    {
        joyinside_log_err(TAG, "Init failed: OOM for lock/queue");
        /* 条件：响应状态互斥锁已成功创建。 */
        if (s_g.rsp_lock)
        {
            vSemaphoreDelete(s_g.rsp_lock);
            s_g.rsp_lock = NULL;
        }
        /* 条件：XMODEM 状态互斥锁已成功创建。 */
        if (s_g.xmodem_lock)
        {
            vSemaphoreDelete(s_g.xmodem_lock);
            s_g.xmodem_lock = NULL;
        }
        /* 条件：AT 命令发送队列已成功创建。 */
        if (s_g.tx_queue)
        {
            vQueueDeleteWithCaps(s_g.tx_queue);
            s_g.tx_queue = NULL;
        }
        uart_driver_delete(AT_UART_NUM);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/* 启动 UART1 接收任务和命令发送任务。 */
static esp_err_t at_tasks_start(void)
{
    /* 条件：接收任务创建失败，或发送任务创建失败。 */
    if (app_task_create(&k_rx_task_spec, NULL, NULL) != ESP_OK ||
        app_task_create(&k_tx_task_spec, NULL, &s_g.send_task) != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: could not create AT tasks");
        s_g.running = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/* 尝试启用 USB-JTAG AT 镜像；驱动被控制台占用时只关掉镜像，不影响 UART1。 */
static void usj_mirror_start(void)
{
    /* 变量：USB-JTAG 驱动配置。 */
    usb_serial_jtag_driver_config_t usj_cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    usj_cfg.rx_buffer_size = AT_USJ_RX_BUF_SIZE;
    /* 前置条件：USB-JTAG 驱动装不上（通常被控制台占着）。 */
    if (usb_serial_jtag_driver_install(&usj_cfg) != ESP_OK)
    {
        joyinside_log_warn(TAG, "USB-JTAG driver install failed (console may own it); mirror disabled");
        return;
    }
    usb_serial_jtag_vfs_use_driver();
    /* 前置条件：USB-JTAG 接收任务创建失败。 */
    if (app_task_create(&k_usj_task_spec, NULL, NULL) != ESP_OK)
    {
        joyinside_log_warn(TAG, "USB-JTAG command mirror: task create failed, disabled");
        return;
    }
    s_g.usj_installed = true;
    joyinside_log_info(TAG, "USB-JTAG command mirror up");
}

/**
 * @brief 初始化 AT UART 驱动及后台任务。
 * @param config 驱动配置，可为空。
 * @return 成功返回 ESP_OK，失败返回对应错误码。
 */
esp_err_t drv_at_uart_init(const drv_at_uart_config_t *config)
{
    /* 前置条件：驱动已经在运行，重复初始化直接返回。 */
    if (s_g.running)
    {
        joyinside_log_err(TAG, "Init failed: already initialised");
        return ESP_ERR_INVALID_STATE;
    }

    /* 第 1 步：清空运行状态，记住调用方的异步回调。 */
    memset(&s_g, 0, sizeof(s_g));
    s_g.xmodem_fd = -1;
    config_apply(config);

    /* 第 2 步：装 UART1 驱动，再建锁和发送队列。 */
    esp_err_t err = uart_install();
    if (err != ESP_OK)
    {
        return err;
    }
    err = sync_resources_create();
    if (err != ESP_OK)
    {
        return err;
    }

    /* 第 3 步：拉起收发任务；任务里会读 running，所以先置位。 */
    s_g.running = true;
    err = at_tasks_start();
    if (err != ESP_OK)
    {
        return err;
    }

    /* 第 4 步：尽力启动 USB-JTAG 镜像，失败只降级。 */
    usj_mirror_start();

    joyinside_log_info(TAG, "Init 'drv_at_uart': UART1 %d up", AT_UART_BAUD);
    return ESP_OK;
}
