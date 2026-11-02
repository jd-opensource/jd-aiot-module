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

#define AT_UART_NUM UART_NUM_1
#define AT_UART_BAUD 115200
/* 4096B 环形缓冲：容纳 XMODEM-1K 整块 (1029B > 1024 会卡 TX), 且给 RX 留足调度余量
    (1024B 在 115200 下只够 89ms, RX 任务 20ms 轮询 + 调度抖动有溢出风险)。 */
#define AT_UART_RX_BUF_SIZE 4096
#define AT_UART_TX_BUF_SIZE 4096
#define AT_UART_TX_PIN GPIO_NUM_11
#define AT_UART_RX_PIN GPIO_NUM_12

#define AT_PACKET_BUFFER_SIZE 1024
#define AT_MIN_PACKET_SIZE 9
#define AT_HEADER_0 0x41 /* 字符 'A' */
#define AT_HEADER_1 0x54 /* 字符 'T' */
#define AT_PROTOCOL_HEADER 0x4154
#define AT_PROTOCOL_VERSION 0x0001
#define AT_TX_QUEUE_LEN 10
#define AT_USJ_RX_BUF_SIZE 2048 /* USB-JTAG 驱动接收缓冲区容量 */
#define AT_USJ_STALE_TICKS 75   /* 连续约 1.5 秒无数据时刷新残帧 */

/* 发送器由接收任务轮询推进，10 ms 兼顾 128 字节块线速和 ACK 响应。 */
#define AT_XMODEM_POLL_MS 10

/* 日志标签：标识 AT UART 驱动模块。 */
static const char *TAG = "drv_at_uart";

typedef enum
{
    AT_UART_MODE_AT = 0, /*!< 普通 AT 协议帧模式 */
    AT_UART_MODE_XMODEM, /*!< XMODEM 固件独占发送模式 */
} at_uart_mode_t;

typedef struct
{
    uint8_t buffer[AT_PACKET_BUFFER_SIZE]; /* 环形接收缓冲区 */
    uint16_t write_pos;                    /* 下一字节写入位置 */
    uint16_t read_pos;                     /* 下一字节读取位置 */
    uint16_t data_len;                     /* 当前有效数据长度 */
} packet_buffer_t;

typedef struct
{
    uint16_t action_id;                   /* 待发送命令 ID */
    uint16_t rsp_action_id;               /* 期望响应命令 ID */
    uint8_t payload[AT_UART_PAYLOAD_MAX]; /* 命令载荷 */
    uint16_t payload_len;                 /* 命令载荷长度 */
    uint32_t timeout_ms;                  /* 响应等待超时时间 */
    at_uart_pre_send_cb_t pre_send;       /* 发送前回调 */
    at_uart_rsp_cb_t rsp_cb;              /* 响应结果回调 */
    void *user_data;                      /* 回调上下文 */
} at_uart_cmd_t;

static struct
{
    bool running;                /* 收发任务运行标志 */
    packet_buffer_t rx_buffer;   /* UART 接收环形缓冲区 */
    packet_buffer_t usj_buffer;  /* USB-JTAG 接收环形缓冲区 */
    bool usj_installed;          /* USB-JTAG 驱动是否已安装 */
    QueueHandle_t tx_queue;      /* AT 命令发送队列 */
    at_uart_cmd_t current_cmd;   /* 当前等待响应的命令 */
    bool waiting_rsp;            /* 是否正在等待命令响应 */
    at_uart_async_cb_t async_cb; /* 异步消息回调 */
    void *async_ctx;             /* 异步消息回调上下文 */
    TaskHandle_t send_task;      /* AT 命令发送任务 */
    SemaphoreHandle_t rsp_lock;  /* 响应等待状态互斥锁 */
    /* 模式由发送路径无锁读取，切换和发送器句柄由 xmodem_lock 串行保护。 */
    volatile at_uart_mode_t mode;  /* 当前传输模式 */
    SemaphoreHandle_t xmodem_lock; /* XMODEM 状态互斥锁 */
    int xmodem_fd;                 /* 本地固件文件描述符 */
    size_t xmodem_size;            /* 按块对齐的发送长度 */
    xmodem_handle_t xmodem;        /* XMODEM 发送器句柄 */
    /* 设置流回调后从回调按块取数，仅在 XMODEM 运行期间有效。 */
    at_uart_xmodem_stream_cb_t xmodem_stream_cb; /* 流式固件读取回调 */
    void *xmodem_stream_ctx;                     /* 流式读取上下文 */
    at_uart_xmodem_done_cb_t xmodem_done_cb;     /* 传输完成回调 */
    void *xmodem_done_ctx;                       /* 传输完成回调上下文 */
    /* 本地刷机桥接期间，USB-JTAG 原始数据直接转发到 US673 UART。 */
    drv_at_uart_raw_active_cb_t raw_active; /* 原始透传状态回调 */
    drv_at_uart_raw_sink_cb_t raw_sink;     /* 原始透传数据接收回调 */
} s_g; /* AT UART 驱动的全局运行状态。 */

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
 * @brief 组装并发送一帧 AT 协议数据。
 * @param cmd 待发送的命令描述。
 * @return 完整写入 UART 返回 true，否则返回 false。
 */
static bool at_send_frame(const at_uart_cmd_t *cmd)
{
    /* 按协议字段组装完整 AT 帧。 */
    /* 变量：待发送的完整 AT 帧缓冲区。 */
    uint8_t frame[AT_UART_PAYLOAD_MAX + 16] =
    {
        0
    };
    /* 变量：当前 AT 帧写入位置及最终帧长度。 */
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
    /* 变量：AT 帧的八位累加校验和。 */
    uint8_t checksum = at_checksum(frame, idx);
    frame[idx++] = checksum;
    joyinside_log_info(TAG, "TX action=0x%04X len=%d frame=%d", cmd->action_id, cmd->payload_len, idx);
    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_INFO, frame, idx);
    /* 变量：UART 实际写入字节数。 */
    int wr = uart_write_bytes(AT_UART_NUM, frame, idx);
    /* 条件：UART 实际写入长度与帧长度不一致。 */
    if (wr != idx)
    {
        /* 短写表示帧未完整发出，必须如实报告失败。 */
        joyinside_log_warn(TAG, "TX short write %d/%d, frame dropped", wr, idx);
    }
    /* 条件：USB-JTAG 驱动已经安装。 */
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

/**
 * @brief 在环形接收缓冲区中查找完整 AT 帧。
 * @param buf 目标环形缓冲区。
 * @param packet_len 用于接收完整帧长度的输出指针。
 * @return 找到完整帧返回 0，否则返回 -1。
 */
static int find_complete_packet(packet_buffer_t *buf, uint16_t *packet_len)
{
    /* 循环扫描帧头，遇到无效声明时消费数据后重新同步。 */
    for (;;)
    {
        /* 变量：当前环形缓冲区的有效数据长度。 */
        uint16_t available = buf->data_len;
        /* 条件：有效数据不足一帧的最小长度。 */
        if (available < AT_MIN_PACKET_SIZE)
        {
            return -1;
        }
        /* 变量：扫描缓冲区时使用的字节偏移。 */
        uint16_t i = 0;
        /* 内层分支消费数据后，外层按新读指针重新扫描。 */
        for (; i <= available - AT_MIN_PACKET_SIZE; i++)
        {
            /* 变量：候选帧头在环形缓冲区中的位置。 */
            uint16_t peek_pos = (buf->read_pos + i) % AT_PACKET_BUFFER_SIZE;
            /* 变量：候选帧头的第一个字节。 */
            uint8_t h0 = buf->buffer[peek_pos];
            /* 变量：候选帧头的第二个字节。 */
            uint8_t h1 = buf->buffer[(peek_pos + 1) % AT_PACKET_BUFFER_SIZE];
            /* 条件：第一个帧头字节不匹配，或第二个帧头字节不匹配。 */
            if (h0 != AT_HEADER_0 || h1 != AT_HEADER_1)
            {
                continue;
            }
            /* 帧头至长度字段末尾比最小帧少一个校验字节。 */
            /* 条件：候选帧头后的数据不足以覆盖长度字段。 */
            if (available - i < AT_MIN_PACKET_SIZE - 1)
            {
                return -1;
            }
            /* 变量：协议版本的高字节。 */
            uint8_t v0 = buf->buffer[(peek_pos + 2) % AT_PACKET_BUFFER_SIZE];
            /* 变量：协议版本的低字节。 */
            uint8_t v1 = buf->buffer[(peek_pos + 3) % AT_PACKET_BUFFER_SIZE];
            /* 条件：协议版本高字节不为零，或低字节不为一。 */
            if (v0 != 0x00 || v1 != 0x01)
            {
                buffer_consume(buf, i + 2); /* 版本错误：越过帧头后重扫 */
                joyinside_log_warn(TAG, "Discarded %d bytes: bad version", i + 2);
                break;
            }
            /* 变量：载荷长度字段在环形缓冲区中的位置。 */
            uint16_t len_pos = (peek_pos + 6) % AT_PACKET_BUFFER_SIZE;
            /* 变量：候选帧声明的载荷长度。 */
            uint16_t payload_len = (buf->buffer[len_pos] << 8) |
                                   buf->buffer[(len_pos + 1) % AT_PACKET_BUFFER_SIZE];
            /* 变量：候选帧的完整长度。 */
            uint16_t total = AT_MIN_PACKET_SIZE + payload_len;
            /* 条件：声明的完整帧长度超过接收缓冲区容量。 */
            if (total > AT_PACKET_BUFFER_SIZE)
            {
                buffer_consume(buf, AT_MIN_PACKET_SIZE); /* 长度非法：丢弃伪帧头后重扫 */
                joyinside_log_warn(TAG, "Discarded oversize packet claim (len=%d)", payload_len);
                break;
            }
            /* 条件：候选帧头后的有效数据已达到完整帧长度。 */
            if (available - i >= total)
            {
                /* 条件：帧头前存在需要丢弃的无效数据。 */
                if (i > 0)
                {
                    buffer_consume(buf, i);
                }
                *packet_len = total;
                return 0;
            }
            return -1; /* 帧未收全，等待后续数据 */
        }
        /* 条件：扫描范围内未找到有效帧头。 */
        if (i > available - AT_MIN_PACKET_SIZE)
        {
            /* 无帧头时仅保留可能构成半帧头的末尾字节。 */
            /* 条件：剩余数据多于可能构成半帧的保留长度。 */
            if (available > AT_MIN_PACKET_SIZE - 1)
            {
                buffer_consume(buf, available - (AT_MIN_PACKET_SIZE - 1));
            }
            return -1;
        }
        /* 已消费无效数据，回到顶部重新扫描。 */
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
    /* 校验帧头、版本、长度和校验和，再分发响应。 */
    /* 条件：帧数据指针为空，或帧长度小于协议最小长度。 */
    if (data == NULL || length < 9)
    {
        joyinside_log_err(TAG, "RX drop: frame too short (%d)", length);
        return;
    }
    /* 变量：收到帧的协议头。 */
    uint16_t header = (data[0] << 8) | data[1];
    /* 条件：帧头与 AT 协议标识不一致。 */
    if (header != AT_PROTOCOL_HEADER)
    {
        joyinside_log_err(TAG, "RX drop: bad header 0x%04X", header);
        return;
    }
    /* 变量：收到帧的协议版本。 */
    uint16_t version = (data[2] << 8) | data[3];
    /* 条件：帧版本与支持的协议版本不一致。 */
    if (version != AT_PROTOCOL_VERSION)
    {
        joyinside_log_err(TAG, "RX drop: unsupported version 0x%04X", version);
        return;
    }
    /* 变量：收到帧的命令标识。 */
    uint16_t action_id = (data[4] << 8) | data[5];
    /* 变量：收到帧声明的载荷长度。 */
    uint16_t payload_len = (data[6] << 8) | data[7];
    /* 条件：载荷长度超过上限，或实际帧长度与声明长度不一致。 */
    if (payload_len > AT_UART_PAYLOAD_MAX || length != 9 + payload_len)
    {
        joyinside_log_err(TAG, "RX drop: length mismatch (payload=%d, frame=%d)", payload_len, length);
        return;
    }
    /* 变量：根据收到帧计算的校验和。 */
    uint8_t got = at_checksum(data, length - 1);
    /* 条件：计算所得校验和与帧内校验字节不一致。 */
    if (got != data[8 + payload_len])
    {
        joyinside_log_err(TAG, "RX drop: checksum expect 0x%02X got 0x%02X", data[8 + payload_len], got);
        return;
    }

    joyinside_log_info(TAG, "RX action=0x%04X len=%d frame=%d", action_id, payload_len, length);
    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_INFO, data, length);

    /* 匹配待响应命令；未匹配时按异步事件分发。 */
    /* 变量：收到帧的载荷起始地址。 */
    const uint8_t *payload = (payload_len > 0) ? &data[8] : NULL;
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
        }
        /* 条件：异步消息回调已经设置。 */
        else if (s_g.async_cb)
        {
            s_g.async_cb(action_id, payload, payload_len, s_g.async_ctx);
        }
    }
    /* 条件：异步消息回调已经设置。 */
    else if (s_g.async_cb)
    {
        s_g.async_cb(action_id, payload, payload_len, s_g.async_ctx);
    }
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

/**
 * @brief 持续接收并处理 UART 数据。
 * @param arg FreeRTOS 任务参数，本实现未使用。
 * @return 无返回值。
 */
static void at_recv_task(void *arg)
{
    /* 分配接收缓冲区并持续处理 UART 数据。 */
    (void)arg;
    /* 变量：任务使用的临时接收缓冲区。 */
    uint8_t *temp = app_mem_alloc_psram(AT_UART_RX_BUF_SIZE);
    /* 变量：任务使用的完整帧缓冲区。 */
    uint8_t *pkt = app_mem_alloc_psram(AT_PACKET_BUFFER_SIZE);
    /* 条件：临时接收缓冲区分配失败，或帧缓冲区分配失败。 */
    if (!temp || !pkt)
    {
        joyinside_log_err(TAG, "RX task: OOM");
        app_mem_free(temp);
        app_mem_free(pkt);
        vTaskDelete(NULL);
        return;
    }
    buffer_init(&s_g.rx_buffer);
    joyinside_log_info(TAG, "RX task started");
    while (s_g.running)
    {
        /* 条件：当前处于 XMODEM 独占传输模式。 */
        if (s_g.mode == AT_UART_MODE_XMODEM)
        {
            /* 独占推进 XMODEM 状态机，结束后退出该模式并通知上层。 */
            xmodem_transmit_process(s_g.xmodem, xTaskGetTickCount() * portTICK_PERIOD_MS);
            /* 变量：XMODEM 发送器的当前状态。 */
            xmodem_transmit_status_t st = xmodem_transmit_state(s_g.xmodem);
            /* 条件：XMODEM 传输已完成，或传输已中止。 */
            if (st == XMODEM_TRANSMIT_COMPLETE || st == XMODEM_TRANSMIT_ABOUT_TRANSFER)
            {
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
            vTaskDelay(pdMS_TO_TICKS(AT_XMODEM_POLL_MS));
            continue;
        }
        /* 累积普通 UART 数据并逐帧解析。 */
        /* 变量：本轮从 UART 读取的字节数。 */
        int len = uart_read_bytes(AT_UART_NUM, temp, AT_UART_RX_BUF_SIZE, pdMS_TO_TICKS(20));
        /* 条件：本轮未读取到有效数据。 */
        if (len <= 0)
        {
            continue;
        }
        buffer_append(&s_g.rx_buffer, temp, len);
        /* 变量：解析得到的完整帧长度。 */
        uint16_t packet_len = 0;
        while (find_complete_packet(&s_g.rx_buffer, &packet_len) == 0)
        {
            /* 条件：从 UART 缓冲区取出的数据达到完整帧长度。 */
            if (buffer_peek(&s_g.rx_buffer, pkt, packet_len) == packet_len)
            {
                on_frame_received(pkt, packet_len);
                buffer_consume(&s_g.rx_buffer, packet_len);
            }
            /* 条件：上述条件均不满足。 */
            else
            {
                break;
            }
        }
        /* 条件：UART 接收缓冲区已经占满。 */
        if (s_g.rx_buffer.data_len == AT_PACKET_BUFFER_SIZE)
        {
            joyinside_log_warn(TAG, "RX buffer full, reset");
            buffer_init(&s_g.rx_buffer);
        }
    }
    app_mem_free(temp);
    app_mem_free(pkt);
    vTaskDelete(NULL);
}

/**
 * @brief 持续接收并处理 USB-JTAG 数据。
 * @param arg FreeRTOS 任务参数，本实现未使用。
 * @return 无返回值。
 */
static void at_usj_recv_task(void *arg)
{
    /* 接收 USB-JTAG 数据并按透传或 AT 帧路径处理。 */
    (void)arg;
    /* 变量：任务使用的临时接收缓冲区。 */
    uint8_t *temp = app_mem_alloc_psram(AT_UART_RX_BUF_SIZE);
    /* 变量：任务使用的完整帧缓冲区。 */
    uint8_t *pkt = app_mem_alloc_psram(AT_PACKET_BUFFER_SIZE);
    /* 条件：临时接收缓冲区分配失败，或帧缓冲区分配失败。 */
    if (!temp || !pkt)
    {
        joyinside_log_err(TAG, "USB-JTAG RX task: OOM");
        app_mem_free(temp);
        app_mem_free(pkt);
        vTaskDelete(NULL);
        return;
    }
    buffer_init(&s_g.usj_buffer);
    joyinside_log_info(TAG, "USB-JTAG command receiver started");
    /* 变量：USB-JTAG 残帧连续无数据的轮询次数。 */
    uint32_t stale_ticks = 0;
    while (s_g.running)
    {
        /* 变量：本轮从 USB-JTAG 读取的字节数。 */
        int len = usb_serial_jtag_read_bytes(temp, AT_UART_RX_BUF_SIZE, pdMS_TO_TICKS(20));
        /* LOTA 透传时将 PC 原始数据转发至 US673，不进行 AT 组帧。 */
        /* 条件：已设置透传状态回调，且当前处于原始透传状态。 */
        if (s_g.raw_active && s_g.raw_active())
        {
            /* 条件：本轮读到有效数据，且已设置原始数据接收回调。 */
            if (len > 0 && s_g.raw_sink)
            {
                s_g.raw_sink(temp, len);
            }
            continue;
        }
        /* 条件：本轮未读取到有效数据。 */
        if (len <= 0)
        {
            /* 半帧约 1.5 秒无新数据则视为中止并清空，避免解析停滞。 */
            /* 条件：USB-JTAG 缓冲区存在残帧，且连续无数据时长已达到刷新阈值。 */
            if (s_g.usj_buffer.data_len > 0 && ++stale_ticks >= AT_USJ_STALE_TICKS)
            {
                joyinside_log_warn(TAG, "USB-JTAG stale partial frame, flush");
                buffer_init(&s_g.usj_buffer);
                stale_ticks = 0;
            }
            continue;
        }
        stale_ticks = 0;
        buffer_append(&s_g.usj_buffer, temp, len);
        /* 变量：解析得到的完整帧长度。 */
        uint16_t packet_len = 0;
        while (find_complete_packet(&s_g.usj_buffer, &packet_len) == 0)
        {
            /* 条件：从 USB-JTAG 缓冲区取出的数据达到完整帧长度。 */
            if (buffer_peek(&s_g.usj_buffer, pkt, packet_len) == packet_len)
            {
                on_frame_received(pkt, packet_len);
                buffer_consume(&s_g.usj_buffer, packet_len);
            }
            /* 条件：上述条件均不满足。 */
            else
            {
                break;
            }
        }
        /* 条件：USB-JTAG 接收缓冲区已经占满。 */
        if (s_g.usj_buffer.data_len == AT_PACKET_BUFFER_SIZE)
        {
            joyinside_log_warn(TAG, "USB-JTAG buffer full, reset");
            buffer_init(&s_g.usj_buffer);
        }
    }
    app_mem_free(temp);
    app_mem_free(pkt);
    vTaskDelete(NULL);
}

/**
 * @brief 串行发送 AT 命令并处理响应超时。
 * @param arg FreeRTOS 任务参数，本实现未使用。
 * @return 无返回值。
 */
static void at_send_task(void *arg)
{
    /* 串行取出待发命令并管理响应等待与超时。 */
    (void)arg;
    while (s_g.running)
    {
        /* 条件：在等待周期内未从发送队列取得命令。 */
        if (xQueueReceive(s_g.tx_queue, &s_g.current_cmd, pdMS_TO_TICKS(100)) != pdTRUE)
        {
            continue;
        }
        /* XMODEM 独占 UART1，丢弃漏过入队检查的命令以免破坏传输。 */
        /* 条件：当前处于 XMODEM 独占传输模式。 */
        if (s_g.mode == AT_UART_MODE_XMODEM)
        {
            /* 条件：当前命令设置了响应回调。 */
            if (s_g.current_cmd.rsp_cb)
            {
                s_g.current_cmd.rsp_cb(NULL, 0, s_g.current_cmd.user_data);
            }
            continue;
        }
        /* 条件：当前命令设置了发送前回调，且回调判定不允许发送。 */
        if (s_g.current_cmd.pre_send && !s_g.current_cmd.pre_send(s_g.current_cmd.user_data))
        {
            /* 条件：当前命令设置了响应回调。 */
            if (s_g.current_cmd.rsp_cb)
            {
                s_g.current_cmd.rsp_cb(NULL, 0, s_g.current_cmd.user_data);
            }
            continue;
        }
        (void)ulTaskNotifyTake(pdTRUE, 0);

        xSemaphoreTake(s_g.rsp_lock, portMAX_DELAY);
        s_g.waiting_rsp = true;
        xSemaphoreGive(s_g.rsp_lock);

        at_send_frame(&s_g.current_cmd);

        /* 条件：当前命令需要响应回调，且等待期间未收到响应通知。 */
        if (s_g.current_cmd.rsp_cb &&
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(s_g.current_cmd.timeout_ms)) == 0)
        {
            /* 变量：用于保存被认领的超时命令。 */
            at_uart_cmd_t timeout_cmd =
            {
                0
            };
            /* 条件：成功认领了超时的待处理响应。 */
            if (timeout_claim_rsp(&timeout_cmd))
            {
                joyinside_log_warn(TAG, "Action 0x%04X: response timeout", timeout_cmd.action_id);
                /* 条件：超时命令设置了响应回调。 */
                if (timeout_cmd.rsp_cb)
                {
                    /* 以空载荷回调一次释放挂起请求，锁保证超时与响应仅一方触发。 */
                    timeout_cmd.rsp_cb(NULL, 0, timeout_cmd.user_data);
                }
            }
        }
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
    return xQueueSend(s_g.tx_queue, cmd, pdMS_TO_TICKS(1000)) == pdTRUE;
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
    /* 已提交时由接收任务负责收尾。 */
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
        usb_serial_jtag_write_bytes(data, len, pdMS_TO_TICKS(100));
    }
}

/**
 * @brief 初始化 AT UART 驱动及后台任务。
 * @param config 驱动配置，可为空。
 * @return 成功返回 ESP_OK，失败返回对应错误码。
 */
esp_err_t drv_at_uart_init(const drv_at_uart_config_t *config)
{
    /* 初始化全局状态、通信资源和收发任务。 */
    /* 条件：驱动已经处于运行状态。 */
    if (s_g.running)
    {
        joyinside_log_err(TAG, "Init failed: already initialised");
        return ESP_ERR_INVALID_STATE;
    }
    memset(&s_g, 0, sizeof(s_g));
    s_g.xmodem_fd = -1;
    /* 条件：调用方提供了驱动配置。 */
    if (config)
    {
        s_g.async_cb = config->async_cb;
        s_g.async_ctx = config->ctx;
    }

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

    s_g.running = true;

    /* 变量：UART 接收任务配置。 */
    app_task_spec_t rx_spec =
    {
        .name = "at_rx",
        .fn = at_recv_task,
        .stack_bytes = APP_TASK_STACK_AT_RX,
        .priority = APP_TASK_PRIO_AT_RX,
        .core_id = APP_TASK_CORE_ANY,
        .caps = 0,
    };
    /* 发送任务仅处理队列并等待通知，栈可安全放入 PSRAM 以节省内部内存。 */
    /* 变量：AT 命令发送任务配置。 */
    app_task_spec_t tx_spec =
    {
        .name = "at_tx",
        .fn = at_send_task,
        .stack_bytes = APP_TASK_STACK_AT_TX,
        .priority = APP_TASK_PRIO_AT_TX,
        .core_id = APP_TASK_CORE_ANY,
        .caps = MALLOC_CAP_SPIRAM,
    };
    /* 条件：接收任务创建失败，或发送任务创建失败。 */
    if (app_task_create(&rx_spec, NULL, NULL) != ESP_OK ||
        app_task_create(&tx_spec, NULL, &s_g.send_task) != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: could not create AT tasks");
        s_g.running = false;
        return ESP_ERR_NO_MEM;
    }

    /* 尝试启用 USB-JTAG AT 镜像；驱动被占用时仅禁用镜像，不影响 UART1。 */
    /* 变量：USB-JTAG 驱动配置。 */
    usb_serial_jtag_driver_config_t usj_cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    usj_cfg.rx_buffer_size = AT_USJ_RX_BUF_SIZE;
    /* 条件：USB-JTAG 驱动安装成功。 */
    if (usb_serial_jtag_driver_install(&usj_cfg) == ESP_OK)
    {
        usb_serial_jtag_vfs_use_driver();
        /* 变量：USB-JTAG 接收任务配置。 */
        app_task_spec_t usj_spec =
        {
            .name = "at_usj",
            .fn = at_usj_recv_task,
            .stack_bytes = APP_TASK_STACK_AT_USJ,
            .priority = APP_TASK_PRIO_AT_RX,
            .core_id = APP_TASK_CORE_ANY,
            .caps = MALLOC_CAP_SPIRAM, /* PSRAM 栈 */
        };
        /* 条件：USB-JTAG 接收任务创建成功。 */
        if (app_task_create(&usj_spec, NULL, NULL) == ESP_OK)
        {
            s_g.usj_installed = true;
            joyinside_log_info(TAG, "USB-JTAG command mirror up");
        }
        /* 条件：上述条件均不满足。 */
        else
        {
            joyinside_log_warn(TAG, "USB-JTAG command mirror: task create failed, disabled");
        }
    }
    /* 条件：上述条件均不满足。 */
    else
    {
        joyinside_log_warn(TAG, "USB-JTAG driver install failed (console may own it); mirror disabled");
    }

    joyinside_log_info(TAG, "Init 'drv_at_uart': UART1 %d up", AT_UART_BAUD);
    return ESP_OK;
}
