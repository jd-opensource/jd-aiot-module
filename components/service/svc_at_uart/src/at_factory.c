#include "at_factory.h"
#include "at_cmd_ids.h"

#include <string.h>
#include <stdio.h>

#include "joyinside_log.h"
#include "version.h"

#include "app_event.h"
#include "wifi_manager.h"
#include "drv_at_uart.h"
#include "svc_audio_record.h"

static const char *TAG = "at_factory"; /* 当前模块的日志标签。 */

#define FACTORY_STATUS_OK    0x00
#define FACTORY_STATUS_FAIL  0x01

#define FACTORY_SSID_MAX         31
#define FACTORY_PASSWORD_MAX     63
#define AUDIO_TEST_WIFI_SSID     "test1"      /* 声学测试固定连接的热点名称。 */
#define AUDIO_TEST_WIFI_PASSWORD "test123456" /* 声学测试固定连接的热点密码。 */

/* 0x0F04 返回值；状态直接从 wifi_manager 单一状态源映射。 */
typedef enum
{
    FACTORY_WIFI_CONNECTED = 0,  /* 已取得 IPv4，网络可用。 */
    FACTORY_WIFI_DISCONNECTED,   /* 未连接且当前没有连接动作。 */
    FACTORY_WIFI_CONNECTING,     /* 正在关联或已关联但仍等待 DHCP。 */
    FACTORY_WIFI_CONNECT_FAILED, /* wifi_manager 已判定本轮连接失败。 */
    FACTORY_WIFI_PASSWORD_ERROR, /* 协议保留值；当前 manager 未细分密码错误。 */
    FACTORY_WIFI_SSID_NOT_EXIST, /* 协议保留值；当前 manager 未细分 SSID 不存在。 */
} factory_wifi_status_t;

/* 按序号索引产测提示音文件，供产测工具使用。 */
static const char *const PROMPT_FILES[] =
{
    "I_comeon",            /* 0：开机提示音。 */
    "I_comeon_wakeup",     /* 1：开机唤醒提示音。 */
    "I_here1",             /* 2：第一条回应提示音。 */
    "I_here2",             /* 3：第二条回应提示音。 */
    "bye",                 /* 4：告别提示音。 */
    "config_connecting",   /* 5：配网连接中提示音。 */
    "net_connect_success", /* 6：网络连接成功提示音。 */
    "please_config",       /* 7：请求配网提示音。 */
    "please_connect",      /* 8：请求连接提示音。 */
    "reset",               /* 9：复位提示音。 */
    "s",                   /* 10：产测短提示音。 */
    "voice_close",         /* 11：语音关闭提示音。 */
    "voice_exit",          /* 12：语音退出提示音。 */
    "wifi_connect_failed", /* 13：Wi-Fi 连接失败提示音。 */
    "wifi_connecting",     /* 14：Wi-Fi 连接中提示音。 */
};

static svc_at_uart_factory_ops_t s_ops;        /* 上层注册的产测操作回调集合。 */
static void *s_ops_ctx;                        /* 调用产测操作回调时传入的上下文。 */
static bool s_audio_test_wifi_requested;       /* 本轮 0x0FEE 是否已经发起固定热点连接。 */

/**
 * @brief 保存或清空产测操作回调。
 * @param[in] ops 产测操作回调集合；为空时清空现有回调。
 * @param[in] ctx 调用产测操作回调时传入的上下文。
 * @return 无返回值。
 */
void at_factory_set_ops(const svc_at_uart_factory_ops_t *ops, void *ctx)
{
    /* 提供回调集合时保存全部产测操作回调。 */
    if (ops)
    {
        s_ops = *ops;
    }
    /* 未提供回调集合时清空全部产测操作回调。 */
    else
    {
        memset(&s_ops, 0, sizeof(s_ops));
    }
    s_ops_ctx = ctx;
}

/**
 * @brief 停止 BLE 并复用 wifi_manager，且不改写其唯一事件回调。
 * @return true 表示 Wi-Fi 管理器可用，false 表示初始化失败。
 */
static bool factory_wifi_takeover(void)
{
    app_event_post(APP_EVT_BLE_STOP);
    /* Wi-Fi 管理器初始化失败时，不能继续执行产测联网。 */
    if (wifi_manager_init() != ESP_OK)
    {
        joyinside_log_err(TAG, "Factory Wi-Fi init failed");
        return false;
    }
    return true;
}

/**
 * @brief 启动产测网络环境并返回结果。
 * @param[in] payload 未使用的命令载荷。
 * @param[in] len 未使用的命令载荷长度。
 * @return 无返回值；启动结果通过 AT 响应发送。
 */
static void handle_test_start(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    uint8_t rsp = factory_wifi_takeover() ? FACTORY_STATUS_OK : FACTORY_STATUS_FAIL; /* 返回给产测工具的网络接管结果。 */
    drv_at_uart_raw_send(AT_CMD_FACTORY_TEST_START_RSP, &rsp, 1);
}

/**
 * @brief 解析产测 Wi-Fi 参数并发起连接。
 * @param[in] payload 长度前缀格式的 SSID 与密码载荷。
 * @param[in] len 命令载荷长度。
 * @return 无返回值；参数和连接受理结果通过 AT 响应发送。
 */
static void handle_write_wifi(const uint8_t *payload, uint16_t len)
{
    uint8_t rsp = FACTORY_STATUS_OK; /* 返回给产测工具的处理状态。 */
    char ssid[FACTORY_SSID_MAX + 1] =
    {
        0
    }; /* 保存从载荷提取并补零的热点名称。 */
    char password[FACTORY_PASSWORD_MAX + 1] =
    {
        0
    }; /* 保存从载荷提取并补零的热点密码。 */

    /* 载荷为空或不足以容纳两个长度字段时拒绝解析。 */
    if (!payload || len < 2)
    {
        rsp = FACTORY_STATUS_FAIL;
        goto out;
    }
    uint8_t ssid_len = payload[0]; /* 载荷声明的热点名称字节数。 */
    /* SSID 为空、超过容量或载荷不足以容纳 SSID 和密码长度字段时拒绝请求。 */
    if (ssid_len == 0 || ssid_len > FACTORY_SSID_MAX || len < (uint16_t)(1 + ssid_len + 1))
    {
        joyinside_log_err(TAG, "Invalid SSID length: %u", (unsigned)ssid_len);
        rsp = FACTORY_STATUS_FAIL;
        goto out;
    }
    uint8_t password_len = payload[1 + ssid_len]; /* 载荷声明的热点密码字节数。 */
    /* 密码超过容量或载荷不足以容纳完整密码时拒绝请求。 */
    if (password_len > FACTORY_PASSWORD_MAX || len < (uint16_t)(1 + ssid_len + 1 + password_len))
    {
        joyinside_log_err(TAG, "Invalid password length: %u", (unsigned)password_len);
        rsp = FACTORY_STATUS_FAIL;
        goto out;
    }
    memcpy(ssid, &payload[1], ssid_len);
    memcpy(password, &payload[1 + ssid_len + 1], password_len);

    /* Wi-Fi 管理器无法接管时停止连接流程。 */
    if (!factory_wifi_takeover())
    {
        rsp = FACTORY_STATUS_FAIL;
        goto out;
    }
    wifi_manager_disconnect();
    /* 使用新 SSID 和可选密码提交连接失败时报告失败。 */
    if (wifi_manager_connect(ssid, password_len ? password : NULL) != ESP_OK)
    {
        joyinside_log_err(TAG, "Factory Wi-Fi connect failed");
        rsp = FACTORY_STATUS_FAIL;
    }

out:
    drv_at_uart_raw_send(AT_CMD_FACTORY_WRITE_WIFI_RSP, &rsp, 1);
}

/**
 * @brief 返回产测固件版本。
 * @param[in] payload 未使用的命令载荷。
 * @param[in] len 未使用的命令载荷长度。
 * @return 无返回值；固件版本通过 AT 响应发送。
 */
static void handle_read_version(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    const char *ver = FIRM_VERSION; /* 当前固件版本字符串。 */
    drv_at_uart_raw_send(AT_CMD_FACTORY_READ_VERSION_RSP, (const uint8_t *)ver, (uint16_t)strlen(ver));
}

/**
 * @brief 读取 wifi_manager 单一状态源并返回 0x0F04 状态字。
 * @param[in] payload 未使用的命令载荷。
 * @param[in] len 未使用的命令载荷长度。
 * @return 无返回值；状态通过 AT 响应发送。
 */
static void handle_read_wifi_status(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    uint8_t st = FACTORY_WIFI_DISCONNECTED; /* 返回给产测工具的 Wi-Fi 状态字。 */
    /* 已取得 IPv4 时报告网络已连接。 */
    if (wifi_manager_is_connected())
    {
        st = FACTORY_WIFI_CONNECTED;
    }
    /* 尚未取得 IPv4，但正在关联或等待 DHCP 时报告连接中。 */
    else if (wifi_manager_is_connecting())
    {
        st = FACTORY_WIFI_CONNECTING;
    }
    /* 当前连接流程已经失败时报告连接失败。 */
    else if (wifi_manager_is_failed())
    {
        st = FACTORY_WIFI_CONNECT_FAILED;
    }
    drv_at_uart_raw_send(AT_CMD_FACTORY_READ_WIFI_STATUS_RSP, &st, 1);
}

/**
 * @brief 扫描目标热点并返回信号强度。
 * @param[in] payload 目标热点名称载荷。
 * @param[in] len 目标热点名称载荷长度。
 * @return 无返回值；扫描所得信号强度通过 AT 响应发送。
 */
static void handle_rapid_test(const uint8_t *payload, uint16_t len)
{
    int8_t rssi = 0; /* 目标热点的信号强度，未取得有效结果时为零。 */
    /* 载荷存在且包含热点名称时执行扫描。 */
    if (payload && len > 0)
    {
        char ssid[FACTORY_SSID_MAX + 2] =
        {
            0
        }; /* 保存截断并补零后的目标热点名称。 */
        uint16_t n = len < FACTORY_SSID_MAX + 1 ? len : FACTORY_SSID_MAX + 1; /* 实际复制的热点名称字节数。 */
        memcpy(ssid, payload, n);
        /* Wi-Fi 管理器接管成功时扫描目标热点。 */
        if (factory_wifi_takeover())
        {
            int r = wifi_scan_target(ssid); /* 扫描接口返回的目标热点信号强度。 */
            /* 扫描结果表示未找到目标热点时映射为协议约定的零值。 */
            if (r == -127)
            {
                r = 0;
            }
            rssi = (int8_t)r;
        }
    }
    uint8_t out = (uint8_t)rssi; /* 按协议字节形式发送的信号强度。 */
    drv_at_uart_raw_send(AT_CMD_FACTORY_RAPID_TEST_RSP, &out, 1);
}

/**
 * @brief 校验并执行产测音频模式。
 * @param[in] payload 音频模式载荷，首字节取值为 0～3。
 * @param[in] len 音频模式载荷长度。
 * @return 无返回值；受理结果通过 AT 响应发送。
 */
static void handle_audio_test(const uint8_t *payload, uint16_t len)
{
    uint8_t mode = (payload && len >= 1) ? payload[0] : 0; /* 请求执行的工厂音频模式。 */
    bool audio_busy = audio_record_mode_active(); /* 声学测试是否正在独占 CIAS 链路。 */
    /* 模式超出 0～3、工厂音频回调缺失或声学测试占用链路时拒绝请求。 */
    if (mode > 3 || !s_ops.factory_audio || audio_busy)
    {
        uint8_t rsp = FACTORY_STATUS_FAIL; /* 返回给产测工具的失败状态。 */
        /* 声学测试占用链路时记录资源冲突原因。 */
        if (audio_busy)
        {
            joyinside_log_warn(TAG, "Factory audio rejected during acoustic test");
        }
        /* 非资源冲突时记录模式非法或回调缺失。 */
        else
        {
            joyinside_log_err(TAG, "Invalid/unhandled factory audio mode: %u", (unsigned)mode);
        }
        drv_at_uart_raw_send(AT_CMD_FACTORY_AUDIO_TEST_RSP, &rsp, 1);
        return;
    }
    /* 模式 0 会阻塞约 1 秒重启 US673，因此先返回成功。 */
    uint8_t rsp = FACTORY_STATUS_OK; /* 返回给产测工具的受理成功状态。 */
    drv_at_uart_raw_send(AT_CMD_FACTORY_AUDIO_TEST_RSP, &rsp, 1);
    s_ops.factory_audio((int)mode, s_ops_ctx);
}

/**
 * @brief 校验提示音序号并播放对应产测资源。
 * @param[in] payload 两字节大端提示音序号载荷。
 * @param[in] len 提示音序号载荷长度。
 * @return 无返回值；播放受理结果通过 AT 响应发送。
 */
static void handle_play_prompt(const uint8_t *payload, uint16_t len)
{
    const int prompt_num = sizeof(PROMPT_FILES) / sizeof(PROMPT_FILES[0]); /* 可用产测提示音数量。 */
    int idx = (payload && len == 2) ? ((int)payload[0] << 8 | payload[1]) : -1; /* 大端提示音序号，无效载荷映射为 -1。 */
    uint8_t rsp = FACTORY_STATUS_OK; /* 返回给产测工具的播放受理状态。 */
    bool audio_busy = audio_record_mode_active(); /* 声学测试是否正在占用播放器。 */
    /* 序号为负、序号越界、播放回调缺失或声学测试占用播放器时拒绝请求。 */
    if (idx < 0 || idx >= prompt_num || !s_ops.play_prompt || audio_busy)
    {
        /* 声学测试占用播放器时记录资源冲突原因。 */
        if (audio_busy)
        {
            joyinside_log_warn(TAG, "Factory prompt rejected during acoustic test");
        }
        /* 非资源冲突时记录序号非法或回调缺失。 */
        else
        {
            joyinside_log_err(TAG, "Invalid prompt idx: %d (valid 0~%d)", idx, prompt_num - 1);
        }
        rsp = FACTORY_STATUS_FAIL;
    }
    /* 参数、回调和资源状态均有效时尝试播放提示音。 */
    else
    {
        char uri[64]; /* 拼接后的提示音资源文件名。 */
        snprintf(uri, sizeof(uri), "%s.mp3", PROMPT_FILES[idx]);
        /* 上层播放回调执行失败时向产测工具报告失败。 */
        if (s_ops.play_prompt(uri, s_ops_ctx) != 0)
        {
            joyinside_log_err(TAG, "Factory play prompt failed: %s", uri);
            rsp = FACTORY_STATUS_FAIL;
        }
    }
    drv_at_uart_raw_send(AT_CMD_FACTORY_PLAY_PROMPT_RSP, &rsp, 1);
}

/**
 * @brief 在资源空闲时将后续串口数据切换为 US673 透传。
 * @param[in] payload 未使用的命令载荷。
 * @param[in] len 未使用的命令载荷长度。
 * @return 无返回值；透传命令不发送 AT 响应。
 */
static void handle_passthrough(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    /* 录音模式独占 CIAS 链路时直接拒绝透传请求。 */
    if (audio_record_mode_active())
    {
        joyinside_log_warn(TAG, "US673 passthrough ignored during audio test");
        return;
    }
    /* 上层已经注册透传切换回调时执行切换。 */
    if (s_ops.us673_passthrough)
    {
        s_ops.us673_passthrough(s_ops_ctx);
    }
}

/**
 * @brief 校验并设置产测对话模式。
 * @param[in] payload 对话模式载荷，首字节取值为 0 或 1。
 * @param[in] len 对话模式载荷长度。
 * @return 无返回值；设置结果通过 AT 响应发送。
 */
static void handle_set_dialogue_mode(const uint8_t *payload, uint16_t len)
{
    uint8_t rsp = FACTORY_STATUS_OK; /* 返回给产测工具的模式设置状态。 */
    uint8_t mode = (payload && len >= 1) ? payload[0] : 0xFF; /* 请求的对话模式，无效载荷映射为非法值。 */
    /* 模式超出 0～1 或上层未注册设置回调时拒绝请求。 */
    if (mode > 1 || !s_ops.set_dialogue_mode)
    {
        joyinside_log_err(TAG, "Invalid/unhandled dialogue mode: %u (expect 0=single/1=multi)",
                          (unsigned)mode);
        rsp = FACTORY_STATUS_FAIL;
    }
    /* 模式合法且设置回调可用时执行模式切换。 */
    else
    {
        s_ops.set_dialogue_mode((int)mode, s_ops_ctx);
    }
    drv_at_uart_raw_send(AT_CMD_FACTORY_SET_DIALOGUE_MODE_RSP, &rsp, 1);
}

/**
 * @brief 把声学测试服务状态编码为 0x8FEE 固定八字节响应。
 * @param[in] status 声学测试服务结果、启用状态、IPv4 和端口。
 * @param[in] ctx 未使用的异步回调上下文。
 * @return 无返回值；编码结果通过 AT 响应发送。
 */
static void audio_test_server_reply(const audio_test_server_status_t *status, void *ctx)
{
    (void)ctx;
    uint8_t rsp[8] =
    {
        0
    }; /* 固定八字节的 0x8FEE 响应载荷。 */
    rsp[0] = (uint8_t)status->result;
    rsp[1] = status->enabled ? 1 : 0;
    memcpy(rsp + 2, &status->ipv4, 4);
    rsp[6] = (uint8_t)(status->port >> 8);
    rsp[7] = (uint8_t)status->port;
    drv_at_uart_raw_send(AT_CMD_AUDIO_TEST_SERVER_RSP, rsp, sizeof(rsp));
}

/**
 * @brief 处理 0x0FEE 声学测试服务启停命令：开启时连接固定测试热点，关闭时应答后重启设备。
 * @param[in] payload 单字节服务开关，0 表示关闭，1 表示开启。
 * @param[in] len 命令载荷长度，必须为 1。
 * @return 无返回值；处理结果通过同步或异步 AT 响应发送，关闭路径在应答发完后重启。
 */
static void handle_audio_test_server(const uint8_t *payload, uint16_t len)
{
    uint8_t mode = (payload && len == 1) ? payload[0] : 0xFF; /* 请求的服务开关值，无效载荷映射为非法值。 */
    /* 请求关闭服务时先回应答再重启设备。 */
    if (mode == 0)
    {
        audio_test_server_status_t status =
        {
            .result = AUDIO_TEST_RESULT_OK,
        }; /* 关闭请求的应答状态，其余字段保持零值表示服务已停用且无端点。 */
        audio_test_server_reply(&status, NULL);
        drv_at_uart_flush_tx();         /* 阻塞等待应答真正发完，避免重启截断响应。 */
        app_event_post(APP_EVT_REBOOT); /* 交由事件任务异步重启，避免在 AT 分发上下文直接复位。 */
        return;
    }
    /* 开关不是合法的开启值时交由录音服务返回参数错误。 */
    if (mode != 1)
    {
        (void)audio_record_set_enabled_async(mode, audio_test_server_reply, NULL);
        return;
    }
    /* 本轮尚未连接固定热点或上次连接失败时，重新发起固定热点连接。 */
    if (!s_audio_test_wifi_requested || wifi_manager_is_failed())
    {
        audio_test_result_t result = AUDIO_TEST_RESULT_NO_NETWORK; /* 固定热点连接受理后的初始结果。 */
        /* Wi-Fi 管理器无法复用时报告服务启动失败。 */
        if (!factory_wifi_takeover())
        {
            result = AUDIO_TEST_RESULT_START_FAIL;
        }
        /* Wi-Fi 管理器可复用时断开旧连接并连接固定热点。 */
        else
        {
            (void)wifi_manager_disconnect();
            /* 固定热点连接请求提交失败时报告服务启动失败。 */
            if (wifi_manager_connect(AUDIO_TEST_WIFI_SSID,
                                     AUDIO_TEST_WIFI_PASSWORD) != ESP_OK)
            {
                result = AUDIO_TEST_RESULT_START_FAIL;
            }
            /* 固定热点连接请求提交成功时标记本轮已发起连接。 */
            else
            {
                s_audio_test_wifi_requested = true;
            }
        }
        audio_test_server_status_t status =
        {
            .result = result,
        }; /* 返回给工具的固定热点连接受理状态。 */
        audio_test_server_reply(&status, NULL);
        return;
    }
    /* 固定热点尚未取得 IPv4 时通知工具继续轮询。 */
    if (!wifi_manager_is_connected())
    {
        audio_test_server_status_t status =
        {
            .result = AUDIO_TEST_RESULT_NO_NETWORK,
        }; /* 返回给工具的等待联网状态。 */
        audio_test_server_reply(&status, NULL);
        return;
    }
    (void)audio_record_set_enabled_async(mode, audio_test_server_reply, NULL);
}

/* 产测命令处理回调签名，参数依次为命令载荷和载荷长度。 */
typedef void (*at_factory_fn_t)(const uint8_t *payload, uint16_t len);

/* 产测命令编号与处理回调的映射项。 */
typedef struct
{
    uint16_t req_id;        /* 需要匹配的产测请求命令编号。 */
    at_factory_fn_t handler; /* 命令匹配后调用的处理函数。 */
} at_factory_entry_t;

static const at_factory_entry_t s_factory_table[] =
{
    {
        AT_CMD_FACTORY_TEST_START,
        handle_test_start
    },
    {
        AT_CMD_FACTORY_WRITE_WIFI,
        handle_write_wifi
    },
    {
        AT_CMD_FACTORY_READ_VERSION,
        handle_read_version
    },
    {
        AT_CMD_FACTORY_READ_WIFI_STATUS,
        handle_read_wifi_status
    },
    {
        AT_CMD_FACTORY_RAPID_TEST,
        handle_rapid_test
    },
    {
        AT_CMD_FACTORY_AUDIO_TEST,
        handle_audio_test
    },
    {
        AT_CMD_FACTORY_PLAY_PROMPT,
        handle_play_prompt
    },
    {
        AT_CMD_FACTORY_SET_DIALOGUE_MODE,
        handle_set_dialogue_mode
    },
    {
        AT_CMD_US673_PASSTHROUGH,
        handle_passthrough
    },
    {
        AT_CMD_AUDIO_TEST_SERVER_REQ,
        handle_audio_test_server
    },
}; /* 按请求命令编号查找处理回调的静态分发表。 */

/**
 * @brief 查表分发产测 AT 命令。
 * @param[in] action_id 待分发的产测请求命令编号。
 * @param[in] payload 命令载荷。
 * @param[in] len 命令载荷长度。
 * @return 无返回值。
 */
void at_factory_dispatch(uint16_t action_id, const uint8_t *payload, uint16_t len)
{
    /* i 表示当前检查的产测命令映射项索引。 */
    for (size_t i = 0; i < sizeof(s_factory_table) / sizeof(s_factory_table[0]); i++)
    {
        /* 当前映射项的请求编号与命令编号一致时调用对应处理函数。 */
        if (s_factory_table[i].req_id == action_id)
        {
            s_factory_table[i].handler(payload, len);
            return;
        }
    }
    joyinside_log_warn(TAG, "Unhandled factory cmd 0x%04X (len=%u)", action_id, (unsigned)len);
}
