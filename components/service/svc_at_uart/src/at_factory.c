/* ======================= AT 产测命令 框架卡 =============================
 * 职责：工厂产测命令的分派与动作映射；协议收发仍由 drv_at_uart 负责。
 *
 *   来源（入口 1）                关键链路（本模块）                        去向（出口 3）
 * ① AT 命令分发 ─► at_factory_dispatch ─► 查 s_factory_table ─► handle_* ─┬─► drv_at_uart 回包
 *                                                                       ├─► WiFi 连接/扫描
 *                                                                       └─► 音频/提示音测试
 *
 * [前置条件] 只在工厂模式下处理；动作失败也要回包
 * 时序：AT 帧 ─► dispatch ─► 查表 ─► 执行动作 ─► 回包
 * 文件职责：at_factory.c 产测命令表与动作；协议收发在 drv_at_uart
 * ====================================================================== */
#include "at_factory.h"
#include "at_cmd_ids.h"

#include <string.h>
#include <stdio.h>

#include "joyinside_log.h"
#include "version.h"

#include "app_event.h"
#include "wifi_manager.h"
#include "drv_at_uart.h"
#include "drv_us673.h"
#include "svc_audio.h"
#include "svc_audio_record.h"

/* ============================ 产测命令目录 ============================
 * 产测命令号与处理函数的对应关系；表项顺序即查表顺序。
 * =================================================================== */

/* 产测命令处理回调签名，参数依次为命令载荷和载荷长度。 */
typedef void (*at_factory_fn_t)(const uint8_t *payload, uint16_t len);

/* 产测命令编号与处理回调的映射项。 */
typedef struct
{
    uint16_t req_id;        /* 需要匹配的产测请求命令编号。 */
    at_factory_fn_t handler; /* 命令匹配后调用的处理函数。 */
} at_factory_entry_t;

/* 表中处理函数的前向声明，顺序与 s_factory_table 一致。 */
static void handle_test_start(const uint8_t *payload, uint16_t len);
static void handle_write_wifi(const uint8_t *payload, uint16_t len);
static void handle_read_version(const uint8_t *payload, uint16_t len);
static void handle_read_wifi_status(const uint8_t *payload, uint16_t len);
static void handle_rapid_test(const uint8_t *payload, uint16_t len);
static void handle_audio_test(const uint8_t *payload, uint16_t len);
static void handle_play_prompt(const uint8_t *payload, uint16_t len);
static void handle_set_dialogue_mode(const uint8_t *payload, uint16_t len);
static void handle_passthrough(const uint8_t *payload, uint16_t len);
static void handle_audio_test_server(const uint8_t *payload, uint16_t len);

static const at_factory_entry_t s_factory_table[] =
{
    { AT_CMD_FACTORY_TEST_START,        handle_test_start },
    { AT_CMD_FACTORY_WRITE_WIFI,        handle_write_wifi },
    { AT_CMD_FACTORY_READ_VERSION,      handle_read_version },
    { AT_CMD_FACTORY_READ_WIFI_STATUS,  handle_read_wifi_status },
    { AT_CMD_FACTORY_RAPID_TEST,        handle_rapid_test },
    { AT_CMD_FACTORY_AUDIO_TEST,        handle_audio_test },
    { AT_CMD_FACTORY_PLAY_PROMPT,       handle_play_prompt },
    { AT_CMD_FACTORY_SET_DIALOGUE_MODE, handle_set_dialogue_mode },
    { AT_CMD_US673_PASSTHROUGH,         handle_passthrough },
    { AT_CMD_AUDIO_TEST_SERVER_REQ,     handle_audio_test_server },
}; /* 按请求命令编号查找处理回调的静态分发表。 */

static const char *TAG = "at_factory";   /* 当前模块的日志标签。 */

#define FACTORY_STATUS_OK                0x00
#define FACTORY_STATUS_FAIL              0x01

#define FACTORY_SSID_MAX                 31
#define FACTORY_PASSWORD_MAX             63
#define AUDIO_TEST_WIFI_SSID             "test1"      /* 声学测试固定连接的热点名称。 */
#define AUDIO_TEST_WIFI_PASSWORD         "test123456" /* 声学测试固定连接的热点密码。 */

/* 0x0F04 返回值；状态直接从 wifi_manager 单一状态源映射。 */
typedef enum
{
    FACTORY_WIFI_CONNECTED = 0,          /* 已取得 IPv4，网络可用。 */
    FACTORY_WIFI_DISCONNECTED,           /* 未连接且当前没有连接动作。 */
    FACTORY_WIFI_CONNECTING,             /* 正在关联或已关联但仍等待 DHCP。 */
    FACTORY_WIFI_CONNECT_FAILED,         /* wifi_manager 已判定本轮连接失败。 */
    FACTORY_WIFI_PASSWORD_ERROR,         /* 协议保留值；当前 manager 未细分密码错误。 */
    FACTORY_WIFI_SSID_NOT_EXIST,         /* 协议保留值；当前 manager 未细分 SSID 不存在。 */
} factory_wifi_status_t;

/* 按序号索引产测提示音文件，供产测工具使用。 */
static const char *const PROMPT_FILES[] =
{
    "I_comeon",                          /* 0：开机提示音。 */
    "I_comeon_wakeup",                   /* 1：开机唤醒提示音。 */
    "I_here1",                           /* 2：第一条回应提示音。 */
    "I_here2",                           /* 3：第二条回应提示音。 */
    "bye",                               /* 4：告别提示音。 */
    "config_connecting",                 /* 5：配网连接中提示音。 */
    "net_connect_success",               /* 6：网络连接成功提示音。 */
    "please_config",                     /* 7：请求配网提示音。 */
    "please_connect",                    /* 8：请求连接提示音。 */
    "reset",                             /* 9：复位提示音。 */
    "s",                                 /* 10：产测短提示音。 */
    "voice_close",                       /* 11：语音关闭提示音。 */
    "voice_exit",                        /* 12：语音退出提示音。 */
    "wifi_connect_failed",               /* 13：Wi-Fi 连接失败提示音。 */
    "wifi_connecting",                   /* 14：Wi-Fi 连接中提示音。 */
};

static bool s_audio_test_wifi_requested; /* 本轮 0x0FEE 是否已经发起固定热点连接。 */

/**
 * @brief 停止 BLE 并复用 wifi_manager，且不改写其唯一事件回调。
 * @return true 表示 Wi-Fi 管理器可用，false 表示初始化失败。
 */
static bool factory_wifi_start(void)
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
    /* 变量：返回给产测工具的 Wi-Fi 初始化结果。 */
    uint8_t rsp = factory_wifi_start() ? FACTORY_STATUS_OK : FACTORY_STATUS_FAIL;
    drv_at_uart_raw_send(AT_CMD_FACTORY_TEST_START_RSP, &rsp, 1);
}

/* 解析载荷里的「长度 + 热点名称 + 长度 + 密码」，越界或超长返回 false。 */
static bool
factory_parse_wifi(const uint8_t *payload, uint16_t len, char *ssid, char *password, bool *has_password)
{
    /* 前置条件：载荷为空或放不下两个长度字段。 */
    if (!payload || len < 2)
    {
        return false;
    }
    /* 变量：载荷声明的热点名称字节数。 */
    uint8_t ssid_len = payload[0];
    /* 前置条件：SSID 为空、超过容量，或载荷放不下 SSID 与密码长度字段。 */
    if (ssid_len == 0 || ssid_len > FACTORY_SSID_MAX || len < (uint16_t)(1 + ssid_len + 1))
    {
        joyinside_log_err(TAG, "Invalid SSID length: %u", (unsigned)ssid_len);
        return false;
    }
    /* 变量：载荷声明的热点密码字节数。 */
    uint8_t password_len = payload[1 + ssid_len];
    /* 前置条件：密码超过容量，或载荷放不下完整密码。 */
    if (password_len > FACTORY_PASSWORD_MAX || len < (uint16_t)(1 + ssid_len + 1 + password_len))
    {
        joyinside_log_err(TAG, "Invalid password length: %u", (unsigned)password_len);
        return false;
    }
    memcpy(ssid, &payload[1], ssid_len);
    memcpy(password, &payload[1 + ssid_len + 1], password_len);
    *has_password = password_len > 0;
    return true;
}

/* 初始化 Wi-Fi 管理器并发起连接；连接提交失败返回 false。 */
static bool factory_wifi_connect(const char *ssid, const char *password)
{
    /* 前置条件：Wi-Fi 管理器初始化失败。 */
    if (!factory_wifi_start())
    {
        return false;
    }
    wifi_manager_disconnect();
    /* 条件：新 SSID 与密码的连接请求提交失败。 */
    if (wifi_manager_connect(ssid, password) != ESP_OK)
    {
        joyinside_log_err(TAG, "Factory Wi-Fi connect failed");
        return false;
    }
    return true;
}

/**
 * @brief 解析产测 Wi-Fi 参数并发起连接。
 * @param[in] payload 长度前缀格式的 SSID 与密码载荷。
 * @param[in] len 命令载荷长度。
 * @return 无返回值；参数和连接受理结果通过 AT 响应发送。
 */
static void handle_write_wifi(const uint8_t *payload, uint16_t len)
{
    /* 变量：返回给产测工具的处理状态。 */
    uint8_t rsp = FACTORY_STATUS_OK;
    /* 变量：从载荷提取并补零的热点名称。 */
    char ssid[FACTORY_SSID_MAX + 1] =
    {
        0
    };
    /* 变量：从载荷提取并补零的热点密码。 */
    char password[FACTORY_PASSWORD_MAX + 1] =
    {
        0
    };
    /* 变量：请求是否带了密码，用于区分开放热点。 */
    bool has_password = false;

    /* 第 1 步：解析热点名称和密码。 */
    if (!factory_parse_wifi(payload, len, ssid, password, &has_password))
    {
        rsp = FACTORY_STATUS_FAIL;
    }
    /* 第 2 步：用解析出的参数发起连接；没带密码时按开放热点处理。 */
    else if (!factory_wifi_connect(ssid, has_password ? password : NULL))
    {
        rsp = FACTORY_STATUS_FAIL;
    }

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

/* 扫描目标热点并返回信号强度；Wi-Fi 管理器起不来或没扫到时返回 0。 */
static int8_t rapid_test_scan_rssi(const char *ssid)
{
    /* 前置条件：Wi-Fi 管理器初始化失败时无法扫描。 */
    if (!factory_wifi_start())
    {
        return 0;
    }
    int r = wifi_scan_target(ssid); /* 扫描接口返回的目标热点信号强度。 */
    /* 扫描结果表示未找到目标热点时映射为协议约定的零值。 */
    if (r == -127)
    {
        r = 0;
    }
    return (int8_t)r;
}

/**
 * @brief 扫描目标热点并返回信号强度。
 * @param[in] payload 目标热点名称载荷。
 * @param[in] len 目标热点名称载荷长度。
 * @return 无返回值；扫描所得信号强度通过 AT 响应发送。
 */
static void handle_rapid_test(const uint8_t *payload, uint16_t len)
{
    /* 变量：目标热点的信号强度，未取得有效结果时为零。 */
    int8_t rssi = 0;

    /* 载荷存在且包含热点名称时扫描目标热点。 */
    if (payload && len > 0)
    {
        char ssid[FACTORY_SSID_MAX + 2] =
        {
            0
        }; /* 保存截断并补零后的目标热点名称。 */
        uint16_t n = len < FACTORY_SSID_MAX + 1 ? len : FACTORY_SSID_MAX + 1; /* 实际复制的热点名称字节数。 */
        memcpy(ssid, payload, n);
        rssi = rapid_test_scan_rssi(ssid);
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
    /* 模式超出 0～3 或声学测试占用链路时拒绝请求。 */
    if (mode > 3 || audio_busy)
    {
        uint8_t rsp = FACTORY_STATUS_FAIL; /* 返回给产测工具的失败状态。 */
        /* 声学测试占用链路时记录资源冲突原因。 */
        if (audio_busy)
        {
            joyinside_log_warn(TAG, "Factory audio rejected during acoustic test");
        }
        /* 非资源冲突时记录非法模式。 */
        else
        {
            joyinside_log_err(TAG, "Invalid factory audio mode: %u", (unsigned)mode);
        }
        drv_at_uart_raw_send(AT_CMD_FACTORY_AUDIO_TEST_RSP, &rsp, 1);
        return;
    }
    /* 模式 0 会阻塞约 1 秒重启 US673，因此先返回成功。 */
    uint8_t rsp = FACTORY_STATUS_OK; /* 返回给产测工具的受理成功状态。 */
    drv_at_uart_raw_send(AT_CMD_FACTORY_AUDIO_TEST_RSP, &rsp, 1);
    drv_us673_factory_audio((int)mode);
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
    /* 大端提示音序号，无效载荷映射为 -1。 */
    int idx = (payload && len == 2) ? ((int)payload[0] << 8 | payload[1]) : -1;
    uint8_t rsp = FACTORY_STATUS_OK; /* 返回给产测工具的播放受理状态。 */
    bool audio_busy = audio_record_mode_active(); /* 声学测试是否正在占用播放器。 */
    /* 序号为负、序号越界或声学测试占用播放器时拒绝请求。 */
    if (idx < 0 || idx >= prompt_num || audio_busy)
    {
        /* 声学测试占用播放器时记录资源冲突原因。 */
        if (audio_busy)
        {
            joyinside_log_warn(TAG, "Factory prompt rejected during acoustic test");
        }
        /* 非资源冲突时记录非法序号。 */
        else
        {
            joyinside_log_err(TAG, "Invalid prompt idx: %d (valid 0~%d)", idx, prompt_num - 1);
        }
        rsp = FACTORY_STATUS_FAIL;
    }
    /* 参数与资源状态均有效时尝试播放提示音。 */
    else
    {
        char uri[64]; /* 拼接后的提示音资源文件名。 */
        snprintf(uri, sizeof(uri), "%s.mp3", PROMPT_FILES[idx]);
        /* US673 拒绝播放请求时向产测工具报告失败。 */
        if (!drv_us673_play_prompt(uri))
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
    drv_us673_bridge_enter();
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
    /* 模式超出 0～1 时拒绝请求。 */
    if (mode > 1)
    {
        joyinside_log_err(TAG, "Invalid dialogue mode: %u (expect 0=single/1=multi)",
                          (unsigned)mode);
        rsp = FACTORY_STATUS_FAIL;
    }
    /* 模式合法时通过音频状态所有者执行切换并写入 Flash。 */
    else
    {
        esp_err_t err = svc_audio_set_full_duplex(mode != 0); /* 对话模式切换结果。 */
        /* 写入 Flash 或驱动应用失败时向产测工具返回失败。 */
        if (err != ESP_OK)
        {
            joyinside_log_err(TAG, "Set dialogue mode failed: %s", esp_err_to_name(err));
            rsp = FACTORY_STATUS_FAIL;
        }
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

/* 关闭声学测试服务：先应答，等应答真正发完再重启设备。 */
static void audio_test_server_stop(void)
{
    /* 关闭请求的应答状态，其余字段保持零值表示服务已停用且无端点。 */
    audio_test_server_status_t status =
    {
        .result = AUDIO_TEST_RESULT_OK,
    };
    audio_test_server_reply(&status, NULL);
    /* 阻塞等待应答发完，避免重启截断响应。 */
    drv_at_uart_flush_tx();
    /* 交由事件任务异步重启，避免在 AT 分发上下文直接复位。 */
    app_event_post(APP_EVT_REBOOT);
}

/* 初始化 Wi-Fi 管理器并提交固定测试热点连接；提交不了返回 false。 */
static bool audio_test_wifi_connect(void)
{
    /* 前置条件：Wi-Fi 管理器初始化失败。 */
    if (!factory_wifi_start())
    {
        return false;
    }
    (void)wifi_manager_disconnect();
    /* 条件：固定热点连接请求提交失败。 */
    if (wifi_manager_connect(AUDIO_TEST_WIFI_SSID, AUDIO_TEST_WIFI_PASSWORD) != ESP_OK)
    {
        return false;
    }
    s_audio_test_wifi_requested = true;
    return true;
}

/* 确认固定测试热点连接已经发起；提交不了时直接回最终失败响应并返回 false。 */
static bool audio_test_wifi_ready(void)
{
    /* 前置条件：本轮已经发起过固定热点连接，且没有失败。 */
    if (s_audio_test_wifi_requested && !wifi_manager_is_failed())
    {
        return true;
    }
    /* 前置条件：固定热点连接提交失败，这里回最终失败响应。 */
    if (!audio_test_wifi_connect())
    {
        /* 固定热点连不上时的最终服务状态。 */
        audio_test_server_status_t status =
        {
            .result = AUDIO_TEST_RESULT_START_FAIL,
        };
        audio_test_server_reply(&status, NULL);
        return false;
    }
    return true;
}

/**
 * @brief 处理 0x0FEE 声学测试服务启停命令：开启时连接固定测试热点，关闭时应答后重启设备。
 * @param[in] payload 单字节服务开关，0 表示关闭，1 表示开启。
 * @param[in] len 命令载荷长度，必须为 1。
 * @return 无返回值；处理结果通过同步或异步 AT 响应发送，关闭路径在应答发完后重启。
 */
static void handle_audio_test_server(const uint8_t *payload, uint16_t len)
{
    /* 变量：请求的服务开关值，无效载荷映射为非法值。 */
    uint8_t mode = (payload && len == 1) ? payload[0] : 0xFF;

    /* 请求关闭服务时先应答再重启设备。 */
    if (mode == 0)
    {
        audio_test_server_stop();
        return;
    }
    /* 开关不是合法的开启值时直接回参数错误。 */
    if (mode != 1)
    {
        /* 非法开关值的固定八字节应答：结果码为参数错误，其余字段保持零值。 */
        audio_test_server_status_t status =
        {
            .result = AUDIO_TEST_RESULT_BAD_ARG,
        };
        audio_test_server_reply(&status, NULL);
        return;
    }
    /* 前置条件：固定测试热点连不上。 */
    if (!audio_test_wifi_ready())
    {
        return;
    }

    /* 开始声学测试并等网络就绪；0x8FEE 只由这条异步流程返回一次。 */
    (void)audio_record_enable_after_network_async(audio_test_server_reply, NULL);
}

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
