# Components 模块接口 API 使用说明


> [English](en/components.md) | 简体中文
本文档汇总 `components/` 目录下**全部模块**的接口 API 说明与使用示例，供应用层（`main/`）开发时查阅。

---

## 目录结构

```text
components/
├── battery/                 # [硬件外设] 电池电压采样
│   └── ADC 单次采样 + 曲线拟合校准，按分压电阻换算电池电压
├── wifi_manager/            # [网络] WiFi 连接与扫描管理
│   └── 连接/断开/状态查询、IP/MAC 获取、定时循环扫描与 AP 缓存
├── esp_lcd_nv3022b/         # [硬件外设] NV3022B SPI LCD 面板驱动
│   └── 基于 esp_lcd 框架的面板驱动 + 总线/IO 配置宏
├── sr_ringbuf/              # [工具库] 线程安全环形缓冲区
│   └── 阻塞读写/超时/中止/伪读，附 lock.h 互斥量封装
├── xmodem/                  # [通信协议] XMODEM 传输协议
│   └── 128B/1K 块 + CRC16 校验的发送端状态机（回调式）
├── xcp_client/              # [通信协议] XCP/XIoT 物模型云连接客户端
│   └── TLS 长连接、物模型消息构造/解析、配网流程、底层传输
├── nimble_app/              # [通信协议] BLE 服务端与配网
│   └── NimBLE 服务端、GATT TLS 配网、BLE 物模型消息
├── joyinside_util/          # [工具库] 通用工具库
│   └── 错误码、事件总线、KV 存储、互斥锁、时间工具、定时器
├── joyinside_log/           # [工具库] 分级日志
│   └── 5 级日志宏、hex dump、自定义输出函数
├── esp_cron/                # [系统] cron 表达式调度（第三方，Apache-2.0，有修改）
│   └── cron 表达式解析、任务创建/调度/停止（见 §10）
├── cJSON/                   # [第三方库] JSON 解析与构造（MIT）
│   └── 解析/构造/打印/遍历/释放（v1.7.15）
└── uthash/                  # [第三方库] 通用容器宏库（BSD-1-Clause）
    └── 哈希表、双向链表、动态数组、动态字符串、栈、环形缓冲
```

各模块对应的章节与依赖关系：

```text
components/
├── battery/          ──▶ §1  battery
├── wifi_manager/     ──▶ §2  wifi_manager ──依赖──▶ joyinside_util(错误码)
├── esp_lcd_nv3022b/  ──▶ §3  esp_lcd_nv3022b
├── sr_ringbuf/       ──▶ §4  sr_ringbuf
├── xmodem/           ──▶ §5  xmodem
├── xcp_client/       ──▶ §6  xcp_client ────依赖──▶ cJSON
├── nimble_app/       ──▶ §7  nimble_app ────依赖──▶ joyinside_log
├── joyinside_util/   ──▶ §8  joyinside_util
├── joyinside_log/    ──▶ §9  joyinside_log
├── esp_cron/         ──▶ §10 esp_cron ────依赖──▶ esp_timer / FreeRTOS
├── cJSON/            ──▶ §11 cJSON
└── uthash/           ──▶ §12 uthash
```

> 依赖关系汇总：`xcp_client` 依赖 `cJSON`；`nimble_app` 依赖 `joyinside_log`；`wifi_manager` 依赖 `joyinside_util`（错误码）；`esp_cron` 依赖 `esp_timer` 与 FreeRTOS。
>
> **第三方组件与许可证**：`cJSON`（MIT）、`uthash`（BSD-1-Clause）、`esp_cron`（Apache-2.0，本地修改）、`esp_lcd_nv3022b`（Apache-2.0）、`sr_ringbuf`（Espressif MIT）；其余为自研组件（GPL-2.0-only）。完整清单见 [third-party.md](third-party.md)。

> **API 覆盖说明**：本节按组件列出**主要对外接口**，全部公开函数签名与逐文件覆盖率统计见
> [API 参考](api-reference.md)。`battery` 的 `bat_monitor_create()` /
> `bat_monitor_destroy()` / `bat_monitor_set_event_cb()` 当前位于 `#if 0` 中，未参与编译。

---

## 1. battery —— 电池电压采样

### 1.1 模块说明

基于 `adc_oneshot` 单次采样 + `adc_cali_curve_fitting` 曲线拟合校准，通过分压电阻计算电池实际电压。

- ADC 单元/通道：`ADC_UNIT_1` / `ADC_CHANNEL_5`
- 衰减：`ADC_ATTEN_DB_12`
- 分压电阻：`R1 = 301.0f`（上）、`R2 = 100.0f`（下）
- 换算公式：`voltage = mv / 1000.0f * (R1 + R2) / R2`
- 内部为**全局单例**（`__global_batttery`），无需传句柄

> 头文件中 `#if 0` 块内为早期 `bat_monitor_*` 设计（事件回调式），当前**未启用**，请勿使用。

### 1.2 API 列表

| 函数 | 说明 | 返回值 |
| --- | --- | --- |
| `int battery_init()` | 初始化 ADC 单元、通道与校准句柄 | `0` 成功，非 0 失败 |
| `float battery_calc()` | 采样并计算电池电压 | 电压值（单位 V）；失败返回 `0.000f` |
| `void battery_finish()` | 释放 ADC 通道/单元/校准资源 | 无 |

### 1.3 使用示例

```c
#include "battery.h"

void battery_task(void *arg)
{
    if (battery_init() != 0) {
        joyinside_log_err("battery init failed");
        return;
    }

    while (1) {
        float voltage = battery_calc();
        if (voltage > 0.0f) {
            joyinside_log_info("battery voltage: %.3f V", voltage);
        } else {
            joyinside_log_warn("battery sample failed");
        }
        vTaskDelay(pdMS_TO_TICKS(5000));
    }

    battery_finish();
}
```

### 1.4 注意事项

- `battery_calc()` 内部完成一次采样，调用频率不宜过高（建议 ≥1s 间隔）。
- 返回 `0.000f` 表示采样或校准失败，需与真实 0V 区分处理。
- 未调用 `battery_init()` 直接调用 `battery_calc()` 会失败。

---

## 2. wifi_manager —— WiFi 连接与扫描管理

### 2.1 模块说明

封装 `esp_wifi` 的初始化、连接、断开、状态查询、IP/MAC 获取，并提供**定时循环扫描**能力（按 `interval_ms` 反复扫描，累计 AP 信息缓存）。

### 2.2 数据结构

```c
#define WIFI_SSID_MAX_LEN       32
#define WIFI_PASSWORD_MAX_LEN   64

/* 扫描到的 AP 信息 */
typedef struct {
    char ssid[WIFI_SSID_MAX_LEN];
    int8_t rssi;
    wifi_auth_mode_t auth_mode;
    bool is_open;
} wifi_mgr_ap_info_t;

/* 定时循环扫描配置 */
typedef struct {
    uint32_t total_duration_ms;   /* 总扫描时长(ms)，0 表示无限制 */
    uint32_t interval_ms;         /* 每次扫描间隔(ms) */
    uint32_t scan_ms;             /* 已扫描时长（内部使用） */
    uint16_t max_ap_num;          /* 最大保存 AP 数量 */
} wifi_mgr_scan_config_t;
```

### 2.3 API 列表

| 函数 | 说明 |
| --- | --- |
| `joyinside_err_t wifi_manager_init(void)` | 初始化 WiFi 管理器（netif/event/wifi init + 启动） |
| `void wifi_manager_stop(void)` | 停止 WiFi |
| `void wifi_manager_deinit(void)` | 反初始化，释放资源 |
| `joyinside_err_t wifi_manager_connect(const char *ssid, const char *password)` | 连接指定 AP |
| `joyinside_err_t wifi_manager_disconnect(void)` | 断开当前连接 |
| `int wifi_manager_is_connected(void)` | 是否已连接（1/0） |
| `int wifi_manager_is_connecting(void)` | 是否正在连接（1/0） |
| `int8_t wifi_manager_get_rssi(void)` | 获取信号强度（dBm） |
| `char *wifi_manager_get_ip(void)` | 获取 IP 字符串 |
| `char *wifi_manager_get_mask(void)` | 获取子网掩码字符串 |
| `char *wifi_manager_get_mac(void)` | 获取 MAC 字符串 |
| `char *wifi_manager_get_gw(void)` | 获取网关字符串 |
| `esp_err_t wifi_manager_start_scan(const wifi_mgr_scan_config_t *config)` | 启动定时循环扫描 |
| `esp_err_t wifi_manager_stop_scan(void)` | 停止扫描并释放缓存 |
| `esp_err_t wifi_manager_get_scan_result(const wifi_mgr_ap_info_t **ap_list, uint16_t *ap_count)` | 获取缓存的扫描结果 |
| `joyinside_err_t wifi_manager_status_get(void)` | 获取当前 WiFi 状态码 |
| `joyinside_err_t wifi_manager_fail_get(void)` | 获取最近一次失败原因 |
| `int wifi_scan_target(const char *target_ssid)` | 定向扫描指定 SSID |

### 2.4 使用示例

```c
#include "wifi_manager.h"

/* 1) 初始化并连接 */
wifi_manager_init();
if (wifi_manager_connect("my_ssid", "my_password") == JOYINSIDE_OK) {
    joyinside_log_info("ip=%s gw=%s mac=%s",
                       wifi_manager_get_ip(),
                       wifi_manager_get_gw(),
                       wifi_manager_get_mac());
}

/* 2) 定时循环扫描 */
wifi_mgr_scan_config_t cfg = {
    .total_duration_ms = 30000,   /* 扫描 30s */
    .interval_ms       = 3000,    /* 每 3s 一轮 */
    .max_ap_num        = 20,
};
wifi_manager_start_scan(&cfg);

/* 3) 读取扫描结果 */
const wifi_mgr_ap_info_t *ap_list = NULL;
uint16_t ap_count = 0;
if (wifi_manager_get_scan_result(&ap_list, &ap_count) == ESP_OK) {
    for (int i = 0; i < ap_count; i++) {
        joyinside_log_info("AP: %s rssi=%d open=%d",
                           ap_list[i].ssid, ap_list[i].rssi, ap_list[i].is_open);
    }
}

/* 4) 结束扫描 / 断开 */
wifi_manager_stop_scan();
wifi_manager_disconnect();
```

### 2.5 注意事项

- `wifi_manager_get_scan_result()` 返回的 `ap_list` 为**内部缓存指针**，调用者**不可释放**；`wifi_manager_stop_scan()` 后指针失效。
- 无扫描数据时返回 `ESP_ERR_INVALID_STATE`。
- `total_duration_ms = 0` 表示无限循环扫描，需自行调用 `wifi_manager_stop_scan()` 停止。
- `get_ip/mask/mac/gw` 返回静态缓冲区字符串，未连接时可能为空串。

---

## 3. esp_lcd_nv3022b —— NV3022B SPI LCD 驱动

### 3.1 模块说明

基于 `esp_lcd` 框架实现的 NV3022B 面板驱动，通过 `esp_lcd_new_panel_nv3022b()` 创建面板句柄，配合 SPI 总线与 IO 配置宏使用。

### 3.2 数据结构

```c
/* 面板初始化命令 */
typedef struct {
    int cmd;                /* LCD 命令 */
    const void *data;       /* 命令参数缓冲 */
    size_t data_bytes;      /* 参数长度(字节) */
    unsigned int delay_ms;  /* 命令后延时(ms) */
} nv3022b_lcd_init_cmd_t;

/* 厂商配置，需赋给 esp_lcd_panel_dev_config_t.vendor_config */
typedef struct {
    const nv3022b_lcd_init_cmd_t *init_cmds;  /* NULL 表示使用默认初始化序列 */
    uint16_t init_cmds_size;                  /* 命令条数 */
} nv3022b_vendor_config_t;
```

### 3.3 API 列表

| 接口 | 说明 |
| --- | --- |
| `esp_err_t esp_lcd_new_panel_nv3022b(io, panel_dev_config, ret_panel)` | 创建 NV3022B 面板 |
| `NV3022B_PANEL_BUS_SPI_CONFIG(sclk, mosi, max_trans_sz)` | 生成 SPI 总线配置（miso/quad 引脚自动置 -1） |
| `NV3022B_PANEL_IO_SPI_CONFIG(cs, dc, callback, callback_ctx)` | 生成面板 IO 配置（spi_mode=0，pclk=40MHz，队列深度 10，cmd/param 8bit） |

### 3.4 使用示例

```c
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_nv3022b.h"

spi_bus_config_t bus_cfg = NV3022B_PANEL_BUS_SPI_CONFIG(SCLK_GPIO, MOSI_GPIO, 240 * 320 * 2);
spi_bus_initialize(SPI2_HOST, &bus_cfg, SPI_DMA_CH_AUTO);

esp_lcd_panel_io_handle_t io = NULL;
esp_lcd_panel_io_spi_config_t io_cfg = NV3022B_PANEL_IO_SPI_CONFIG(CS_GPIO, DC_GPIO, NULL, NULL);
esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_cfg, &io);

nv3022b_vendor_config_t vendor_cfg = {
    .init_cmds = NULL,       /* 使用默认初始化序列 */
    .init_cmds_size = 0,
};
esp_lcd_panel_dev_config_t panel_cfg = {
    .reset_gpio_num = RST_GPIO,
    .rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_RGB,
    .bits_per_pixel = 16,
    .vendor_config  = &vendor_cfg,
};

esp_lcd_panel_handle_t panel = NULL;
esp_lcd_new_panel_nv3022b(io, &panel_cfg, &panel);
esp_lcd_panel_reset(panel);
esp_lcd_panel_init(panel);
esp_lcd_panel_disp_on_off(panel, true);
```

### 3.5 注意事项

- `init_cmds` 数组必须声明为 `static const` 且位于函数外（生命周期需覆盖面板使用期）。
- 若使用默认初始化序列，`init_cmds` 置 `NULL`、`init_cmds_size` 置 `0`。
- `max_transfer_sz` 建议 ≥ 一行像素字节数，否则需分块传输。

---

## 4. sr_ringbuf —— 环形缓冲区与锁

### 4.1 模块说明

提供线程安全的环形缓冲区（按 `block_size * n_blocks` 组织），支持阻塞读写、超时等待、中止等待、伪读（`buf = NULL` 仅推进指针）。配套 `lock.h` 提供互斥量/信号量封装。

### 4.2 返回码

```c
#define RB_OK       (ESP_OK)   /* 0  成功 */
#define RB_FAIL     (ESP_FAIL) /* -1 失败 */
#define RB_DONE     (-2)       /* 写端已完成 */
#define RB_ABORT    (-3)       /* 被中止 */
#define RB_TIMEOUT  (-4)       /* 超时 */
```

### 4.3 API 列表

| 函数 | 说明 |
| --- | --- |
| `ringbuf_handle_t rb_create(int block_size, int n_blocks)` | 创建环形缓冲区，总容量 = `block_size * n_blocks` |
| `esp_err_t rb_destroy(ringbuf_handle_t rb)` | 销毁并释放全部内存 |
| `esp_err_t rb_abort(ringbuf_handle_t rb)` | 中止正在阻塞的读/写等待 |
| `esp_err_t rb_reset(ringbuf_handle_t rb)` | 复位到初始状态 |
| `int rb_bytes_available(ringbuf_handle_t rb)` | 剩余可写字节数 |
| `int rb_bytes_filled(ringbuf_handle_t rb)` | 已写入字节数 |
| `int rb_get_size(ringbuf_handle_t rb)` | 总容量（字节） |
| `int rb_read(rb, char *buf, int len, TickType_t ticks_to_wait)` | 读取，返回实际读取字节数 |
| `int rb_write(rb, char *buf, int len, TickType_t ticks_to_wait)` | 写入，返回实际写入字节数 |
| `esp_err_t rb_done_write(ringbuf_handle_t rb)` | 标记写端结束，读端将收到 `RB_DONE` |
| `esp_err_t rb_unblock_reader(ringbuf_handle_t rb)` | 解除 `rb_read` 阻塞 |

### 4.4 lock.h API

| 函数 | 说明 |
| --- | --- |
| `xSemaphoreHandle mutex_init(void)` | 创建互斥量 |
| `xSemaphoreHandle semaphore_init(void)` | 创建信号量 |
| `void mutex_lock(xSemaphoreHandle pxMutex)` | 加锁 |
| `void mutex_unlock(xSemaphoreHandle pxMutex)` | 解锁 |
| `void mutex_destroy(xSemaphoreHandle pxMutex)` | 销毁 |

### 4.5 使用示例

```c
#include "ringbuf.h"

ringbuf_handle_t rb = rb_create(1024, 8);   /* 8KB */

/* 生产者 */
int written = rb_write(rb, data, len, pdMS_TO_TICKS(100));
rb_done_write(rb);                          /* 数据发送完毕 */

/* 消费者 */
char buf[1024];
int n = rb_read(rb, buf, sizeof(buf), pdMS_TO_TICKS(1000));
if (n == RB_TIMEOUT)      { /* 超时 */ }
else if (n == RB_DONE)    { /* 写端已结束 */ }
else if (n == RB_ABORT)   { /* 被中止 */ }
else if (n > 0)           { /* 成功读取 n 字节 */ }

rb_destroy(rb);
```

### 4.6 注意事项

- `rb_read`/`rb_write` 返回值为**字节数或负的错误码**，必须区分 `<= 0` 的语义。
- `buf` 传 `NULL` 时执行伪读，仅推进读指针（用于丢弃数据）。
- 多任务并发读写由内部锁保护，但 `rb_destroy()` 前需确保无任务在阻塞等待。

---

## 5. xmodem —— XMODEM 传输协议

### 5.1 模块说明

实现 XMODEM 协议（128 字节 / 1K 块，CRC16 校验）的**发送端状态机**。采用回调式设计，由调用者提供"写串口 / 读串口 / 缓冲区状态 / 取数据块"四类回调，模块内部按状态机推进。

### 5.2 控制字符与常量

```c
typedef enum {
    SOH = 0x01, STX = 0x02, EOT = 0x04, ACK = 0x06,
    NACK = 0x15, ETB = 0x17, CAN = 0x18, CTRL_Z = 0x1A, CRC16 = 0x43
} xmodem_control_characters_t;

#define XMODEM_BLOCK_SIZE       1024
#define XMODEM_128_BLOCK_SIZE   128
#define XMODEM_1K_BLOCK_SIZE    1024

typedef struct {
    uint8_t preamble;       /* SOH / STX */
    uint8_t id;             /* 块序号 */
    uint8_t id_complement;  /* 序号反码 */
    uint16_t crc;           /* CRC16 */
} xmodem_packet_t;
```

### 5.3 传输状态

```c
typedef enum {
    XMODEM_TRANSMIT_INITIAL,             /* 初始 */
    XMODEM_TRANSMIT_WAIT_FOR_C,          /* 等待接收端发 'C' */
    XMODEM_TRANSMIT_WAIT_FOR_C_ACK,      /* 等待 'C' 的 ACK */
    XMODEM_TRANSMIT_WRITE_BLOCK_FAILED,  /* 写块失败 */
    XMODEM_TRANSMIT_ABOUT_TRANSFER,      /* 传输中止 */
    XMODEM_TRANSMIT_WRITE_BLOCK,         /* 写数据块 */
    XMODEM_TRANSMIT_C_ACK_RECEIVED,      /* 收到 'C' 的 ACK */
    XMODEM_TRANSMIT_COMPLETE,            /* 传输完成 */
    XMODEM_TRANSMIT_WRITE_EOT,           /* 写 EOT */
    XMODEM_TRANSMIT_WAIT_FOR_EOT_ACK,    /* 等待 EOT 的 ACK */
    XMODEM_TRANSMIT_TIMEOUT_EOT,         /* EOT 超时 */
    XMODEM_TRANSMIT_WRITE_BLOCK_TIMEOUT, /* 写块超时 */
    XMODEM_TRANSMIT_WRITE_ETB,           /* 写 ETB */
    XMODEM_TRANSMIT_WAIT_FOR_ETB_ACK,    /* 等待 ETB 的 ACK */
    XMODEM_TRANSMIT_TIMEOUT_ETB,         /* ETB 超时 */
    XMODEM_TRANSMIT_WAIT_WRITE_BLOCK,    /* 等待写块 */
    XMODEM_TRANSMIT_UNKNOWN
} xmodem_transmit_status_t;
```

### 5.4 API 列表

| 函数 | 说明 |
| --- | --- |
| `xmodem_handle_t xmodem_transmit_create(xmodem_type_t type, uint32_t size)` | 创建发送句柄，`type` 为 `XMODEM_TYPE_128`/`XMODEM_TYPE_1K`，`size` 为总字节数 |
| `void xmodem_transmit_destory(xmodem_handle_t handle)` | 销毁句柄 |
| `int xmodem_transmit_process(xmodem_handle_t handle, uint32_t current_time)` | 状态机推进（需周期性调用，传入当前时间 ms） |
| `xmodem_transmit_status_t xmodem_transmit_state(xmodem_handle_t handle)` | 查询当前状态 |
| `xmodem_transmitter_set_callback_write(handle, cb)` | 设置写回调（发送原始字节） |
| `xmodem_transmitter_set_callback_read(handle, cb)` | 设置读回调（接收原始字节） |
| `xmodem_transmitter_set_callback_is_inbound_empty(handle, cb)` | 设置"入向缓冲是否为空"回调 |
| `xmodem_transmitter_set_callback_is_outbound_full(handle, cb)` | 设置"出向缓冲是否已满"回调 |
| `xmodem_transmitter_set_callback_get_buffer(handle, cb)` | 设置取数据块回调（按 position 取数据） |

回调原型：

```c
typedef int (*xmodem_transmit_write_cb_t)(const uint32_t requested_size, uint8_t *buffer, uint8_t *write_status);
typedef int (*xmodem_transmit_read_cb_t)(const uint32_t requested_size, uint8_t *buffer, uint32_t *returned_size);
typedef int (*is_inbound_empty_cb_t)(void);
typedef int (*is_outbound_full_cb_t)(void);
typedef int (*xmodem_transmit_get_block_cb_t)(const uint32_t position, uint8_t *buffer, size_t buffer_size);
```

### 5.5 校验工具 API

| 函数 | 说明 |
| --- | --- |
| `uint8_t xmodem_calculate_crc(const uint8_t *data, uint32_t size, uint16_t *result)` | 计算 XMODEM CRC16 |
| `uint32_t joyinside_calculate_crc32(uint32_t crc, const uint8_t *buf, uint32_t len)` | 增量计算 CRC32 |
| `int joyinside_calculate_file_crc32(const char *file_path, uint32_t file_size, uint32_t *out_crc32)` | 计算文件 CRC32，非 0 表示成功 |

### 5.6 使用示例

```c
#include "xmodem_transmitter.h"

static xmodem_handle_t s_xm;

/* 1) 创建句柄（1K 块，文件 100KB） */
s_xm = xmodem_transmit_create(XMODEM_TYPE_1K, 100 * 1024);

/* 2) 注册回调 */
xmodem_transmitter_set_callback_write(s_xm, my_uart_write);
xmodem_transmitter_set_callback_read(s_xm, my_uart_read);
xmodem_transmitter_set_callback_is_inbound_empty(s_xm, my_rx_empty);
xmodem_transmitter_set_callback_is_outbound_full(s_xm, my_tx_full);
xmodem_transmitter_set_callback_get_buffer(s_xm, my_get_block);

/* 3) 周期推进状态机 */
while (xmodem_transmit_state(s_xm) != XMODEM_TRANSMIT_COMPLETE) {
    xmodem_transmit_process(s_xm, joyinside_get_tick_ms());
    vTaskDelay(pdMS_TO_TICKS(10));
}

xmodem_transmit_destory(s_xm);
```

### 5.7 注意事项

- 内部超时：ACK 等待 6000ms、EOT 10000ms、ETB 10000ms、写块 60000ms，最大重试 5 次。
- `xmodem_transmit_process()` 必须**周期性调用**，状态机不会自行阻塞等待。
- 回调中的 `write_status`/`returned_size` 需由调用者填充，返回非 0 表示回调失败。
- 参考实现：`components/xmodem/xmodem_demo.c`（UART1，TX=GPIO17、RX=GPIO18、115200）。

---

## 6. xcp_client —— XCP/XIoT 云连接客户端

### 6.1 模块说明

京东 XIoT 物模型协议的设备端客户端，基于 TLS 与云端建立长连接，负责物模型消息（属性读写、动作调用、事件上报、子设备管理等）的构造、发送与解析。

### 6.2 连接模式

```c
#define XCP_KEY_PAIR_MODE   (0)   /* 密钥对模式 */
#define XCP_TLS_PSK_MODE    (1)   /* TLS-PSK 模式 */
#define XCP_TLS_CRT_MODE    (2)   /* 证书模式（默认） */
#define XCP_CONNECT_MODE    XCP_TLS_CRT_MODE
```

证书模式下内置 CA 证书宏 `XCP_CA_CRT_PEM`。

### 6.3 xcp_client API

| 函数 | 说明 |
| --- | --- |
| `void *xcp_client_new(const char *did, const char *dev_type, const char *dev_crt, const char *dev_key)` | 创建客户端实例（证书模式需传 `dev_crt`/`dev_key`） |
| `void xcp_client_delete(void *ctx)` | 销毁实例 |
| `void xcp_client_set_url(void *ctx, const char *url, int opt_port)` | 设置服务器地址（`opt_port=0` 表示使用 URL 内端口） |
| `int xcp_client_start(void *ctx)` | 启动连接（内部创建收发任务） |
| `void xcp_client_stop(void *ctx)` | 停止连接 |
| `int xcp_client_send(void *ctx, cJSON *data)` | 发送一条物模型消息（`cJSON` 对象） |
| `int xcp_client_send_raw(void *ctx, const unsigned char *data, int len)` | 发送原始字节 |
| `int xcp_client_get_packet_id(void *ctx, char id[21])` | 获取下一个消息 ID（21 字节） |
| `void xcp_client_register_notify(void *ctx, xcp_msg_cb_t msg_cb, xcp_connect_evt_cb_t connect_cb, void *param)` | 注册消息与连接状态回调 |
| `int xcp_client_is_connected(void *ctx)` | 是否已连接 |
| `void xcp_client_generate_accesskey(char *original, char *accesskey)` | 由原始密钥派生 accesskey |

回调原型：

```c
typedef void (*xcp_msg_cb_t)(void *ctx, xiot_cloud_msg_t *msg, void *param);
typedef void (*xcp_connect_evt_cb_t)(void *param, int is_connect);
```

### 6.4 物模型消息类型（部分）

| 类型 | 说明 |
| --- | --- |
| `XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP` | 云端下发属性写 |
| `XIOT_MSG_TYPE_IQ_QUERY_READ_PROP` | 云端下发属性读 |
| `XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS` | 云端下发动作调用 |
| `XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS` | 云端查询子设备 |
| `XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY` | 获取 accesskey 结果 |
| `XIOT_MSG_TYPE_MESSAGE_DEV_BIND` / `_UNBIND` | 设备绑定/解绑 |

### 6.5 消息构造 API（xiot_protocol.h）

**主动上报类**

| 函数 | 说明 |
| --- | --- |
| `xiot_summary_change_message_create(id, dev_summary)` | 设备摘要变更 |
| `xiot_child_add_message_create(id, parent_did, dev_summary[], cnt)` | 子设备新增 |
| `xiot_child_remove_message_create(id, parent_did, dev_did[], cnt)` | 子设备移除 |
| `xiot_event_occurred_message_create(id, did, siid, eiid, args[], cnt)` | 事件上报 |
| `xiot_property_change_message_create(id, info[], vals[], cnt)` | 属性变更上报 |
| `xiot_property_notify_message_create(id, infos[], vals[], cnt)` | 属性通知 |

**IQ 应答类**

| 函数 | 说明 |
| --- | --- |
| `xiot_action_result_iq_create(id, result[], cnt)` | 动作调用结果 |
| `xiot_property_write_result_iq_create(id, info[], result[], cnt)` | 属性写结果 |
| `xiot_property_read_result_iq_create(id, info[], result[], cnt)` | 属性读结果 |
| `xiot_get_children_result_iq_create(id, dev_summary[], cnt)` | 子设备查询结果 |
| `xiot_rpc_result_iq_create(id, cJSON *data)` | RPC 结果 |

**查询类**

| 函数 | 说明 |
| --- | --- |
| `xiot_get_access_key_query_iq_create(id)` | 查询 accesskey |
| `xiot_set_access_key_query_iq_create(id, key)` | 设置 accesskey |
| `xiot_get_timestamp_query_iq_create(id, timestamp)` | 查询时间戳 |
| `xiot_ping_iq_create(id, query)` | 心跳 |
| `xiot_byebye_iq_create(id, query)` | 下线 |

**解析类**

| 函数 | 说明 |
| --- | --- |
| `xiot_cloud_msg_t *xiot_cloud_msg_parse(const char *msg, int len)` | 解析云端消息 |
| `void xiot_cloud_msg_free(xiot_cloud_msg_t *msg)` | 释放解析结果 |
| `void xiot_action_result_release(xiot_action_result_t *result)` | 释放动作结果 |

### 6.6 使用示例

```c
#include "xcp_client.h"

static void xcp_connect_cb(void *param, int is_connect)
{
    joyinside_log_info("xcp connect: %d", is_connect);
}

static void xcp_msg(void *param, xiot_cloud_msg_t *msg)
{
    switch (msg->type) {
    case XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP:
        /* 处理属性写，回复 xiot_property_write_result_iq_create(...) */
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_READ_PROP:
        /* 处理属性读，回复 xiot_property_read_result_iq_create(...) */
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS:
        /* 处理动作调用，回复 xiot_action_result_iq_create(...) */
        break;
    default:
        break;
    }
}

void xcp_app_start(void)
{
    void *ctx = xcp_client_new(DEV_DID, DEV_TYPE, NULL, NULL);
    xcp_client_set_url(ctx, TEST_SERVER_URL, 0);
    xcp_client_register_notify(ctx, xcp_msg, xcp_connect_cb, ctx);
    xcp_client_start(ctx);

    /* 上报属性变更 */
    xiot_prop_info_t info = { .did = DEV_DID, .siid = 2, .piid = 1 };
    xiot_prop_val_t  val  = { .type = XIOT_PROPERTY_TYPE_BOOL, .u = 1 };
    char id[21];
    xcp_client_get_packet_id(ctx, id);
    cJSON *msg = xiot_property_change_message_create(id, &info, &val, 1);
    xcp_client_send(ctx, msg);
    cJSON_Delete(msg);
}
```

### 6.7 辅助模块

**netconfig.h** —— 网络配置（配网）流程

```c
typedef void (*netconfig_cb_t)(void *user_data, const char *url,
                               const char *ssid, const char *psk, cJSON *raw_msg);
void *net_config_start(const char *did, int productId, netconfig_cb_t cb, void *user_data);
void *net_config_stop(void *ctx);
```

**xcp_transport.h** —— 底层 TLS 传输（一般无需直接调用）

```c
typedef struct {
    const char *ServerLTPK;    /* 服务端公钥 */
    const char *DeviceLTPK;    /* 设备公钥 */
    const char *DeviceLTSK;    /* 设备私钥 */
    const char *did;
    const char *dev_type;
    const char *dev_cert;
    const char *dev_prvi_key;
} dev_info_t;

void *xcp_new(const dev_info_t *dev_info);
void  xcp_free(void *ctx);
int   xcp_connect(void *ctx, const char *url, int opt_port, uint32_t timeout_ms);
void  xcp_disconnect(void *ctx);
int   xcp_write(void *ctx, const unsigned char *buf, int len, uint32_t timeout_ms);
int   xcp_read(void *ctx, unsigned char *buf, int len, uint32_t timeout_ms);
```

### 6.8 注意事项

- 所有 `xiot_*_create()` 返回的 `cJSON *` 在 `xcp_client_send()` 之后需调用 `cJSON_Delete()` 释放。
- `xiot_cloud_msg_parse()` 返回的对象必须用 `xiot_cloud_msg_free()` 释放。
- 参考实现：`components/xcp_client/src/xcp_demo.c`、`xcp_demo.h`（含 `DEV_PRODUCT_ID`、`DEV_TYPE`、测试/正式服务器 URL）。

---

## 7. nimble_app —— BLE 服务端与配网

### 7.1 模块说明

基于 NimBLE 协议栈的 BLE 服务端，提供 GATT TLS 加密配网通道：手机 App 通过 BLE 下发 WiFi SSID/PSK、服务器地址、token 等，设备端回调给应用层。

### 7.2 nimble_app API

| 函数 | 说明 |
| --- | --- |
| `void nimble_app_set_cb(nimble_app_cb_t cb, void *usr_data, int always_run)` | 注册配网数据回调，`always_run` 控制是否允许重复触发 |
| `void nimble_app_start(const char *name, const char *did, const uint8_t *mac, uint32_t pid, uint16_t model_id)` | 启动 BLE 服务端与广播 |
| `void nimble_app_stop(void)` | 停止 BLE（释放 NimBLE 端口资源） |
| `void nimble_adv_start(void)` | 重新开始广播 |
| `void nimble_adv_stop(void)` | 停止广播 |
| `const uint8_t *nimble_app_get_mac_address(void)` | 获取设备 MAC（6 字节） |

回调原型：

```c
typedef void (*nimble_app_cb_t)(void *usr_data, const char *server_url, const char *token,
                                const char *ssid, const char *psk, const char *timestamp,
                                void *raw_param);
```

### 7.3 ble_gatt_tls API

| 接口 | 说明 |
| --- | --- |
| `int gatt_tls_srv_init(void)` | 初始化 GATT TLS 服务（返回 0 成功） |
| `void ble_gatt_tls_reset_connection(void)` | 断开时重置内部连接状态 |
| `void start_advertise(void)` | 开始广播（内部使用） |
| `int nimble_server_gap_event(struct ble_gap_event *event, void *arg)` | GAP 事件回调 |
| `void ble_server_disconnect_safe(void)` | 安全断开连接 |

配网状态码（`wifi_status_t`，用于 0x26 应答）：

| 值 | 含义 |
| --- | --- |
| `0x0000` | 配网成功 |
| `0x0001` | 正在连接 WiFi |
| `0x8001` | 连接 WiFi 失败 |
| `0x0002` | 正在获取证书 |
| `0x8002` | 获取证书失败 |
| `0x0003` | 正在连接服务器 |
| `0x8003` | 服务器连接失败 |
| `0xFFFE` | 未知错误 |
| `0xFFFF` | 未收到配置消息 |

### 7.4 ble_message API（物模型消息）

```c
struct property { uint8_t piid; uint8_t len; void *value; };
struct service  { uint8_t siid; uint8_t piid_count; struct property *properties; };
```

| 函数 | 说明 |
| --- | --- |
| `int ble_message_register_model_callback(write_cb, read_cb, action_in_cb)` | 注册属性写/读、动作调用回调 |
| `int ble_register_config_callback(reset_cb, wifi_config_cb)` | 注册复位、WiFi 配置回调 |
| `int property_notify(struct service *service)` | 属性主动通知 |
| `int property_change(struct service *service)` | 属性变更上报 |
| `int property_read_reponse(uint8_t msgid, uint8_t siid_count, struct service *services)` | 属性读应答 |
| `int ble_model_event(uint8_t eiid, struct service *s)` | 事件上报 |
| `int action_out(uint8_t msgid, uint8_t aid, uint32_t runid, int8_t status, struct service *services)` | 动作应答（`status`：0 成功 / -1 失败 / 1 处理中） |
| `int ble_message_reset(int conn_id)` | 重置消息状态 |
| `int ble_message_send_ack(uint8_t msgid, uint8_t errcode)` | 发送 ACK |

回调原型：

```c
typedef void (*property_write_request_cb)(void *usr_ptr, uint8_t msgid, uint8_t siid_count, struct service *services);
typedef void (*property_read_request_cb)(void *usr_ptr, uint8_t msgid, uint8_t siid_count, struct service *services);
typedef void (*action_in_cb)(uint8_t msgid, uint8_t aid, uint32_t runid, struct service *services);
typedef void (*reset_cb)(uint8_t msgid, uint8_t reset_flag);
typedef void (*wifi_config_cb)(uint8_t ssid_len, uint8_t *siid,
                               uint8_t psk_len, uint8_t *psk,
                               uint8_t server_len, uint8_t *server,
                               uint8_t timestamp_len, uint8_t *timestamp);
```

### 7.5 使用示例

```c
#include "nimble_app.h"
#include "ble_message.h"

static void on_wifi_config(void *usr_data, const char *server_url, const char *token,
                           const char *ssid, const char *psk, const char *timestamp, void *raw)
{
    joyinside_log_info("ble cfg: ssid=%s url=%s", ssid, server_url);
    wifi_manager_connect(ssid, psk);
}

void ble_app_start(void)
{
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_BT);

    nimble_app_set_cb(on_wifi_config, NULL, 0);
    nimble_app_start("JoyInside-Device", "00@10wBV", mac, 4895308, 1);
}
```

### 7.6 注意事项

- `nimble_app_start()` 内部有 `_b_running` 保护，重复调用会直接返回。
- `nimble_app_stop()` 会打印停止前后堆内存差值，便于排查泄漏。
- `action_out()` 的 `runid` 必须与 `action-in` 一致，否则云端无法关联。
- 长耗时动作可先回 `status=1`，完成后再回 `status=0`。

---

## 8. joyinside_util —— 通用工具库

### 8.1 模块说明

提供项目通用基础能力：统一错误码、事件总线、KV 存储、互斥锁、时间工具、定时器。

### 8.2 错误码（joyinside_err.h）

```c
typedef enum {
    JOYINSIDE_ERR_FAIL = -1,          /* 通用失败 */
    JOYINSIDE_OK = 0,                 /* 成功 */
    JOYINSIDE_ERR_OK = JOYINSIDE_OK,

    JOYINSIDE_ERR_NO_MEM = 0x101,     /* 内存不足 */
    JOYINSIDE_ERR_INVALID_ARG = 0x102,
    JOYINSIDE_ERR_INVALID_STATE = 0x103,
    JOYINSIDE_ERR_INVALID_SIZE = 0x104,
    JOYINSIDE_ERR_NOT_FOUND = 0x105,
    JOYINSIDE_ERR_NOT_SUPPORTED = 0x106,
    JOYINSIDE_ERR_TIMEOUT = 0x107,
    JOYINSIDE_ERR_INVALID_RESPONSE = 0x108,
    JOYINSIDE_ERR_INVALID_CRC = 0x109,
    JOYINSIDE_ERR_INVALID_VERSION = 0x10A,
    JOYINSIDE_ERR_INVALID_MAC = 0x10B,
    JOYINSIDE_ERR_NOT_FINISHED = 0x10C,
    JOYINSIDE_ERR_NOT_ALLOWED = 0x10D,
    JOYINSIDE_ERR_BUSY = 0x10E,
    JOYINSIDE_ERR_NOT_INIT = 0x10F,
    JOYINSIDE_ERR_BUFFER_TOO_SMALL = 0x110,
    JOYINSIDE_ERR_STORAGE = 0x111,

    JOYINSIDE_ERR_WIFI_BASE = 0x3000,      /* WiFi 错误码基址 */
    JOYINSIDE_ERR_MESH_BASE = 0x4000,
    JOYINSIDE_ERR_FLASH_BASE = 0x6000,
    JOYINSIDE_ERR_HW_CRYPTO_BASE = 0xc000,
    JOYINSIDE_ERR_MEMPROT_BASE = 0xd000,
} joyinside_err_t;
```

### 8.3 事件总线（joyinside_event.h）

| 函数 | 说明 |
| --- | --- |
| `joyinside_err_t joyinside_event_init(int new_task)` | 初始化事件模块；`new_task=1` 时创建独立事件处理任务 |
| `joyinside_err_t joyinside_event_register(int eventid, cb, void *data)` | 注册事件回调（同一事件可注册多个） |
| `joyinside_err_t joyinside_set_event(int eventid)` | 投递事件（异步入队） |
| `void joyinside_event_run(void)` | 在已有任务中运行事件循环（`new_task=0` 时使用） |
| `void joyinside_event_finish(void)` | 结束事件循环并释放资源 |

```c
typedef void (*joyinside_event_cb_t)(int eventid, void *data);
```

内部实现要点：事件队列长度 5，处理任务栈 8192 字节，内存优先从 PSRAM 分配。

```c
#define EVT_WIFI_CONNECTED  1

static void on_wifi_connected(int eventid, void *data)
{
    joyinside_log_info("event %d fired", eventid);
}

void event_demo(void)
{
    joyinside_event_init(1);                       /* 独立任务 */
    joyinside_event_register(EVT_WIFI_CONNECTED, on_wifi_connected, NULL);
    joyinside_set_event(EVT_WIFI_CONNECTED);       /* 异步触发 */
}
```

### 8.4 KV 存储（joyinside_kv.h）

基于 NVS 实现，默认命名空间为 `"storage"`。

| 函数 | 说明 |
| --- | --- |
| `void joyinside_kv_init(void)` | 初始化 KV 模块 |
| `int joyinside_kv_set(const char *key, const void *val, int len)` | 写入（默认命名空间） |
| `int joyinside_kv_get(const char *key, void *buf, int *len)` | 读取，`*len` 入参为缓冲大小、出参为实际长度 |
| `int joyinside_kv_del(const char *key)` | 删除 |
| `int joyinside_kv_custom_set(const char *ns, const char *key, const void *val, int len)` | 指定命名空间写入 |
| `int joyinside_kv_custom_get(const char *ns, const char *key, void *buf, int *len)` | 指定命名空间读取 |
| `int joyinside_kv_custom_del(const char *ns, const char *key)` | 指定命名空间删除 |
| `int joyinside_kv_erase(void)` | 清空默认命名空间 |

```c
joyinside_kv_init();

/* 写入 */
const char *token = "abc123";
joyinside_kv_set("token", token, strlen(token) + 1);

/* 读取 */
char buf[64] = {0};
int len = sizeof(buf);
if (joyinside_kv_get("token", buf, &len) == 0) {
    joyinside_log_info("token=%s len=%d", buf, len);
}
```

### 8.5 互斥锁（joyinside_mutex.h）

| 函数 | 说明 |
| --- | --- |
| `joyinside_mutex_t *joyinside_mutex_create(void)` | 创建互斥锁 |
| `void joyinside_mutex_destory(joyinside_mutex_t *mutex)` | 销毁 |
| `int joyinside_mutex_lock(joyinside_mutex_t *mutex)` | 阻塞加锁 |
| `int joyinside_mutex_unlock(joyinside_mutex_t *mutex)` | 解锁 |
| `int joyinside_mutex_trylock(joyinside_mutex_t *mutex)` | 非阻塞尝试加锁 |

### 8.6 时间工具（joyinside_time.h）

| 函数 | 说明 |
| --- | --- |
| `uint64_t joyinside_get_tick_ms(void)` | 系统启动以来的 tick（ms） |
| `uint64_t joyinside_get_timestamp_ms(void)` | 当前时间戳（ms） |
| `uint64_t joyinside_get_timestamp_sec(void)` | 当前时间戳（s） |
| `void joyinside_timestamp_ms_str(char buf[32])` | 时间戳字符串（ms） |
| `void joyinside_timestamp_sec_str(char buf[32])` | 时间戳字符串（s） |
| `uint64_t system_time_get(void)` | 获取系统时间（毫秒时间戳，失败返回 0） |
| `void joyinside_date_ms_str(char buf[32])` | 日期字符串（ms） |
| `void joyinside_date_sec_str(char buf[32])` | 日期字符串（s） |
| `int joyinside_random_string(char *str, int length)` | 生成随机字符串 |
| `int uuid_generate(char uuid[UUID_STRING_LEN + 1])` | 生成 UUID（`UUID_STRING_LEN = 36`） |

> 时间戳类接口依赖系统时间同步（NTP），未同步时结果不可信。

### 8.7 定时器（joyinside_timer.h）

基于 `esp_timer` 封装。

| 函数 | 说明 |
| --- | --- |
| `int joyinside_timer_init(void)` | 初始化定时器模块 |
| `void joyinside_timer_deinit(void)` | 反初始化 |
| `joyinside_timer_t *joyinside_timer_create(char *name, uint64_t delay_ms, fn, void *params)` | 创建并启动一次性定时器 |
| `int joyinside_timer_start(joyinside_timer_t *timer, uint64_t delay_ms)` | 启动 |
| `int joyinside_timer_stop(joyinside_timer_t *timer)` | 停止 |
| `int joyinside_timer_reset(joyinside_timer_t *timer, uint64_t delay_ms)` | 重置延时 |
| `void joyinside_timer_free(joyinside_timer_t *timer)` | 释放 |
| `void joyinside_timer_debug_check(void)` | 调试：检查定时器链表状态 |

```c
typedef void (*joyinside_timer_timeout_fn)(joyinside_timer_t *timer, void *params);

static void on_timeout(joyinside_timer_t *t, void *params)
{
    joyinside_log_info("timeout");
}

joyinside_timer_init();
joyinside_timer_t *t = joyinside_timer_create("demo", 1000, on_timeout, NULL);
/* ... */
joyinside_timer_free(t);
```

---

## 9. joyinside_log —— 分级日志

### 9.1 模块说明

提供 5 级日志（VERBOSE/DEBUG/INFO/WARNING/ERROR）、hex dump，并支持自定义输出函数（可重定向到串口、文件或网络）。

### 9.2 API 列表

| 接口 | 说明 |
| --- | --- |
| `joyinside_log_verbose(fmt, ...)` | VERBOSE 级日志宏 |
| `joyinside_log_debug(fmt, ...)` | DEBUG 级日志宏 |
| `joyinside_log_info(fmt, ...)` | INFO 级日志宏 |
| `joyinside_log_warn(fmt, ...)` | WARNING 级日志宏 |
| `joyinside_log_err(fmt, ...)` | ERROR 级日志宏 |
| `int joyinside_log_get_level(void)` | 获取当前日志级别 |
| `void joyinside_log_set_level(int level)` | 设置日志级别 |
| `void joyinside_log_set_func(joyinside_log_func_t func)` | 设置自定义输出函数 |
| `void joyinside_log_printf(int level, const char *fmt, ...)` | 按级别格式化输出 |
| `void joyinside_log_printf_hex(int level, const void *buf, int len)` | 按级别输出 hex |

```c
typedef int (*joyinside_log_func_t)(const char *fmt, ...);
```

### 9.3 使用示例

```c
#include "joyinside_log.h"

joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_DEBUG);

joyinside_log_info("system boot, version=%s", "1.7.9");
joyinside_log_warn("wifi rssi low: %d", -85);
joyinside_log_err("connect failed: %d", ret);

uint8_t data[16] = {0};
joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, data, sizeof(data));
```

### 9.4 注意事项

- 日志宏可被外部同名宏覆盖（头文件使用 `#ifndef` 保护），便于接入其他日志系统。
- 级别低于当前设置的日志不会输出。
- 详细说明参见 `docs/log.md`。

---

## 10. esp_cron —— cron 表达式调度

> 第三方组件（Apache-2.0），随仓库分发并**有本地修改**。上游：
> <https://github.com/bubao/esp_cron>（v0.0.7），其表达式解析来自
> <https://github.com/staticlibs/ccronexpr>。修改说明见
> [`components/esp_cron/MODIFICATIONS.md`](../components/esp_cron/MODIFICATIONS.md)。

### 10.1 模块说明

`esp_cron` 提供基于 cron 表达式的定时任务调度：按表达式计算下一次执行时间，
到点后调用注册的回调。它被 [`main/cron_alarm.c`](../main/cron_alarm.c) 用来实现
云端下发的定时闹钟（见 [定时闹钟](cron-alarm.md)）。

与上游的差异（摘要）：

1. 组件被移入 `components/esp_cron/`，由 Component Manager 依赖改为本地组件；
2. 表达式解析扩展为 **7 字段**格式，支持年份字段，供闹钟功能使用；
3. 构建适配 ESP-IDF（`CRON_USE_LOCAL_TIME`、`esp_timer` 依赖）；
4. 修复表达式无未来触发点（如 7 字段固定年份已过）时以 1 ms 周期反复触发回调的问题。

### 10.2 文件构成

| 文件 | 说明 |
|------|------|
| `include/esp_cron.h` | 对外总入口，仅包含 `cron.h` |
| `include/cron.h` | 数据结构与公开 API |
| `esp_cron.c` | 调度器实现、任务循环 |
| `library/ccronexpr/` | cron 表达式解析（`ccronexpr.c/.h`） |
| `library/jobs/` | 任务链表管理 |
| `examples/`、`test/` | 上游示例与测试，不参与固件编译 |

### 10.3 数据结构

```c
typedef void (*cron_job_callback)(cron_job *);

struct cron_job_struct {
    void (* callback)(cron_job *);   /* 到点回调 */
    cron_expr expression;            /* 已解析的表达式 */
    void * data;                     /* 回调私有数据 */
    int id;                          /* 任务标识，用于按 id 取消 */
    void * load;                     /* 内部状态 */
    time_t next_execution;           /* 下次执行时间戳 */
    time_t last_triggered_sec;       /* 上次触发秒，用于防抖 */
};
```

### 10.4 公开 API

| 函数 | 说明 |
|------|------|
| `cron_job *cron_job_create(const char *schedule, cron_job_callback callback, void *data)` | 按表达式与回调创建任务（堆分配）；表达式无未来触发点时仍返回任务对象但不会加入调度（`next_execution == (time_t)-1`），仍需 `cron_job_destroy()` 释放 |
| `int cron_job_destroy(cron_job *job)` | 销毁任务并从调度中移除 |
| `int cron_job_clear_all(void)` | 清空全部任务（不释放任务内存） |
| `int cron_start(void)` | 启动调度任务（创建 FreeRTOS 任务） |
| `int cron_stop(void)` | 停止调度任务 |
| `int cron_job_schedule(cron_job *job)` | 将任务加入调度；0 成功，-1 参数/未加载，-2 表达式无未来触发点（不加入调度） |
| `int cron_job_unschedule(cron_job *job)` | 按 id 从调度中移除；`job` 为 NULL 返回 -1，未加载返回 -2 |
| `int cron_job_load_expression(cron_job *job, const char *schedule)` | 解析表达式并写入任务 |
| `int cron_job_has_loaded(cron_job *job)` | 表达式是否已成功加载（1/0） |
| `time_t cron_job_seconds_until_next_execution(void)` | 距下一次执行的秒数 |

### 10.5 cron 表达式

字段顺序（7 字段版本）：

```text
秒 分 时 日 月 星期 [年]
*  *  *  *  *  *     *
```

- 秒 `0-59`；分 `0-59`；时 `0-23`；日 `1-31`；月 `1-12`；星期 `0-6`（0/7 为周日）；
  年可选，范围 `1970-2200`；
- 支持 `*`、`a-b`、`a,b,c`、`*/n`、`a-b/n`；
- 年份写成具体值（如 `2026`）时等价于一次性任务：命中后 `cron_next()` 返回
  `CRON_INVALID_INSTANT`，任务会被移出调度而不会重复触发；如需每年重复，年份用 `*`
  或省略年份字段；
- 调度基于系统时间（`time()`），使用前必须完成 NTP 或云时间同步，见
  [定时器与调度](scheduler.md)。

### 10.6 典型用法

```c
#include "esp_cron.h"

static void on_alarm(cron_job *job)
{
    /* job->data 指向闹钟上下文 */
}

void alarm_demo(void)
{
    cron_job *job = cron_job_create("0 30 8 * * * 2026", on_alarm, NULL);
    if (!job) {
        return;
    }
    cron_job_schedule(job);
    cron_start();
}
```

### 10.7 注意事项

- `cron_job_clear_all()` 只清空调度链表，不释放任务内存，需调用方自行
  `cron_job_destroy()`；
- `cron_job_destroy()` 之后请把指针置 NULL，避免重复销毁；
- 未完成时间同步时，表达式不会按预期触发；
- 精确到秒的调度精度受任务轮询间隔与系统负载影响，闹钟场景建议预留数秒余量；
- 修改该组件时请同步更新 `MODIFICATIONS.md` 与被修改文件的"Modified by"声明。

---

## 11. cJSON —— JSON 解析与构造

### 11.1 模块说明

标准 cJSON 库（v1.7.15），提供 JSON 的解析、构造、打印、遍历与释放。`xcp_client` 的物模型消息全部基于 `cJSON` 对象。

### 11.2 类型与核心结构

```c
#define cJSON_Invalid (0)
#define cJSON_False  (1 << 0)
#define cJSON_True   (1 << 1)
#define cJSON_NULL   (1 << 2)
#define cJSON_Number (1 << 3)
#define cJSON_String (1 << 4)
#define cJSON_Array  (1 << 5)
#define cJSON_Object (1 << 6)
#define cJSON_Raw    (1 << 7)

typedef struct cJSON {
    struct cJSON *next, *prev;   /* 数组/对象链遍历 */
    struct cJSON *child;         /* 子节点链 */
    int type;                    /* 类型 */
    char *valuestring;           /* 字符串值 */
    int valueint;                /* 整数值（已废弃，建议用 cJSON_SetNumberValue） */
    double valuedouble;          /* 数值 */
    char *string;                /* 键名 */
} cJSON;
```

### 11.3 解析与打印

| 函数 | 说明 |
| --- | --- |
| `cJSON *cJSON_Parse(const char *value)` | 解析 JSON 字符串 |
| `cJSON *cJSON_ParseWithLength(const char *value, size_t len)` | 按长度解析 |
| `cJSON *cJSON_ParseWithOpts(value, &end, require_null_terminated)` | 带选项解析 |
| `char *cJSON_Print(const cJSON *item)` | 格式化输出（需 `cJSON_free` 释放） |
| `char *cJSON_PrintUnformatted(const cJSON *item)` | 紧凑输出 |
| `cJSON_bool cJSON_PrintPreallocated(item, char *buf, int len, cJSON_bool fmt)` | 输出到预分配缓冲 |
| `void cJSON_Delete(cJSON *item)` | 释放整棵树 |
| `const char *cJSON_GetErrorPtr(void)` | 获取解析错误位置 |

### 11.4 访问与判断

| 函数 | 说明 |
| --- | --- |
| `int cJSON_GetArraySize(const cJSON *array)` | 数组/对象元素个数 |
| `cJSON *cJSON_GetArrayItem(const cJSON *array, int index)` | 按索引取元素 |
| `cJSON *cJSON_GetObjectItem(const cJSON *object, const char *string)` | 按键取值（大小写不敏感） |
| `cJSON *cJSON_GetObjectItemCaseSensitive(object, string)` | 按键取值（大小写敏感） |
| `cJSON_bool cJSON_HasObjectItem(const cJSON *object, const char *string)` | 是否含某键 |
| `char *cJSON_GetStringValue(const cJSON *item)` | 取字符串值 |
| `double cJSON_GetNumberValue(const cJSON *item)` | 取数值 |
| `cJSON_IsInvalid/IsFalse/IsTrue/IsBool/IsNull/IsNumber/IsString/IsArray/IsObject/IsRaw(item)` | 类型判断 |

### 11.5 构造与增删改

| 函数 | 说明 |
| --- | --- |
| `cJSON_CreateNull/True/False/Bool/Number/String/Raw/Array/Object()` | 创建基础节点 |
| `cJSON_CreateIntArray/FloatArray/DoubleArray/StringArray(...)` | 创建数组节点 |
| `cJSON_AddItemToArray(array, item)` | 追加到数组 |
| `cJSON_AddItemToObject(object, string, item)` | 添加到对象 |
| `cJSON_AddNullToObject/AddTrueToObject/AddFalseToObject/AddBoolToObject/AddNumberToObject/AddStringToObject/AddRawToObject/AddObjectToObject/AddArrayToObject(...)` | 便捷添加键值 |
| `cJSON_DetachItemFromArray/DetachItemFromObject(...)` | 摘除节点（不释放） |
| `cJSON_DeleteItemFromArray/DeleteItemFromObject(...)` | 删除节点（释放） |
| `cJSON_InsertItemInArray(array, which, newitem)` | 插入 |
| `cJSON_ReplaceItemInArray/ReplaceItemInObject(...)` | 替换 |
| `cJSON_Duplicate(const cJSON *item, cJSON_bool recurse)` | 深/浅拷贝 |
| `cJSON_bool cJSON_Compare(a, b, case_sensitive)` | 比较 |
| `void cJSON_Minify(char *json)` | 压缩 JSON 字符串（原地） |
| `double cJSON_SetNumberHelper(cJSON *object, double number)` | 设置数值 |
| `char *cJSON_SetValuestring(cJSON *object, const char *valuestring)` | 设置字符串值 |

### 11.6 使用示例

```c
#include "cJSON.h"

/* 构造 */
cJSON *root = cJSON_CreateObject();
cJSON_AddStringToObject(root, "did", "00@10wBV");
cJSON_AddNumberToObject(root, "siid", 2);
cJSON *arr = cJSON_AddArrayToObject(root, "vals");
cJSON_AddItemToArray(arr, cJSON_CreateNumber(1));

char *out = cJSON_PrintUnformatted(root);
joyinside_log_info("json: %s", out);
cJSON_free(out);
cJSON_Delete(root);

/* 解析 */
cJSON *in = cJSON_Parse("{\"did\":\"00@10wBV\",\"online\":1}");
if (in) {
    cJSON *did = cJSON_GetObjectItem(in, "did");
    if (cJSON_IsString(did)) {
        joyinside_log_info("did=%s", did->valuestring);
    }
    cJSON_Delete(in);
}
```

### 11.7 注意事项

- `cJSON_Print*()` 返回的字符串由 `cJSON_free()` 释放；`cJSON_Delete()` 只释放树。
- 节点一旦 `AddItemTo*` 到父节点，其生命周期由父节点管理，**不可重复释放**。
- `cJSON_Parse()` 失败返回 `NULL`，需判空后再访问。

---

## 12. uthash —— 通用容器宏库

### 12.1 模块说明

纯头文件宏实现的容器库，包含哈希表（`uthash.h`）、双向链表（`utlist.h`）、动态数组（`utarray.h`）、动态字符串（`utstring.h`）、栈（`utstack.h`）、环形缓冲（`utringbuffer.h`）。

### 12.2 哈希表核心宏（uthash.h）

| 宏 | 说明 |
| --- | --- |
| `HASH_ADD(hh, head, fieldname, keylen, add)` | 按结构体字段添加 |
| `HASH_ADD_INT(head, intfield, add)` | 以 int 字段为键添加 |
| `HASH_ADD_STR(head, strfield, add)` | 以字符串字段为键添加 |
| `HASH_ADD_PTR(head, ptrfield, add)` | 以指针字段为键添加 |
| `HASH_FIND(hh, head, keyptr, keylen, out)` | 通用查找 |
| `HASH_FIND_INT(head, findint, out)` | 按 int 查找 |
| `HASH_FIND_STR(head, findstr, out)` | 按字符串查找 |
| `HASH_FIND_PTR(head, findptr, out)` | 按指针查找 |
| `HASH_REPLACE(hh, head, fieldname, keylen, add, replaced)` | 替换 |
| `HASH_DEL(head, delptr)` | 删除 |
| `HASH_ITER(hh, head, el, tmp)` | 安全遍历（可边遍历边删） |
| `HASH_COUNT(head)` | 元素个数 |
| `HASH_SORT(head, cmpfcn)` | 排序 |
| `HASH_CLEAR(hh, head)` | 清空（不释放元素内存） |
| `HASH_SELECT(hh_dst, dst, hh_src, src, cond)` | 条件筛选到另一张表 |
| `HASH_OVERHEAD(hh, head)` | 内存开销（字节） |

### 12.3 其他容器头文件

| 头文件 | 提供能力 | 典型宏/函数 |
| --- | --- | --- |
| `utlist.h` | 单/双向链表、循环链表 | `LL_APPEND`、`LL_PREPEND`、`LL_DELETE`、`LL_SEARCH`、`DL_APPEND`、`DL_DELETE`、`DL_FOREACH` |
| `utarray.h` | 动态数组 | `utarray_new`、`utarray_free`、`utarray_push_back`、`utarray_pop_back`、`utarray_len`、`utarray_eltptr`、`utarray_sort` |
| `utstring.h` | 动态字符串 | `utstring_new`、`utstring_free`、`utstring_printf`、`utstring_body`、`utstring_len`、`utstring_concat` |
| `utstack.h` | 栈 | `STACK_PUSH`、`STACK_POP`、`STACK_TOP`、`STACK_EMPTY`、`STACK_COUNT` |
| `utringbuffer.h` | 环形缓冲 | `utringbuffer_new`、`utringbuffer_push_back`、`utringbuffer_front`、`utringbuffer_len` |

### 12.4 使用示例

```c
#include "uthash.h"

typedef struct {
    int id;                 /* 键 */
    char name[32];
    UT_hash_handle hh;      /* 必须字段，名称固定为 hh */
} user_t;

user_t *users = NULL;       /* 哈希表头，初始为 NULL */

/* 添加 */
user_t *u = calloc(1, sizeof(user_t));
u->id = 1;
strcpy(u->name, "alice");
HASH_ADD_INT(users, id, u);

/* 查找 */
user_t *found = NULL;
int key = 1;
HASH_FIND_INT(users, &key, found);
if (found) {
    joyinside_log_info("found: %s", found->name);
}

/* 遍历并删除 */
user_t *el, *tmp;
HASH_ITER(hh, users, el, tmp) {
    HASH_DEL(users, el);
    free(el);
}
```

### 12.5 注意事项

- 结构体中必须包含 `UT_hash_handle hh;` 字段（名称可自定义，但需与宏参数一致）。
- 哈希表头指针初始必须为 `NULL`，否则行为未定义。
- `HASH_CLEAR` 只清空表结构，**不会释放元素内存**，需自行 `free`。
- `HASH_ITER` 的第二个变量 `tmp` 由宏内部使用，遍历中删除当前元素是安全的。

---

## 附录 A：模块依赖与初始化顺序建议

典型启动顺序（供参考）：

```text
1. joyinside_log_set_level()        /* 日志最先，便于排查 */
2. joyinside_kv_init()              /* KV 存储 */
3. joyinside_timer_init()           /* 定时器 */
4. joyinside_event_init(1)          /* 事件总线 */
5. wifi_manager_init()              /* 网络 */
6. battery_init()                   /* 电池采样 */
7. nimble_app_start(...)            /* BLE 配网 */
8. xcp_client_new()/start()         /* 云连接 */
9. ota_start()                      /* 按需触发升级 */
```

## 附录 B：常用错误码速查

| 错误码 | 值 | 含义 |
| --- | --- | --- |
| `JOYINSIDE_OK` | 0 | 成功 |
| `JOYINSIDE_ERR_FAIL` | -1 | 通用失败 |
| `JOYINSIDE_ERR_NO_MEM` | 0x101 | 内存不足 |
| `JOYINSIDE_ERR_INVALID_ARG` | 0x102 | 参数非法 |
| `JOYINSIDE_ERR_INVALID_STATE` | 0x103 | 状态非法 |
| `JOYINSIDE_ERR_TIMEOUT` | 0x107 | 超时 |
| `JOYINSIDE_ERR_BUSY` | 0x10E | 忙 |
| `JOYINSIDE_ERR_NOT_INIT` | 0x10F | 未初始化 |
| `JOYINSIDE_ERR_BUFFER_TOO_SMALL` | 0x110 | 缓冲区过小 |
| `JOYINSIDE_ERR_STORAGE` | 0x111 | 存储错误 |

## 附录 C：相关文档

| 文档 | 内容 |
| --- | --- |
| `docs/Joyinside.md` | `main/joyinside/` 云连接模块详解 |
| `docs/util.md` | `joyinside_util` 工具库详解 |
| `docs/log.md` | `joyinside_log` 日志模块详解 |
| `docs/OTA.md` | 模组 OTA（`main/ota/`）升级模块详解 |
| `docs/cron-alarm.md` | 定时闹钟（基于 `esp_cron`） |
| `docs/api-reference.md` | 全项目 API 参考 |
| `docs/third-party.md` | 第三方组件清单与许可证 |

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
