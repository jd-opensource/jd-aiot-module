# Components Module Interface API Usage Guide

> English | [简体中文](../components.md)

This document collects the interface API descriptions and usage examples of **all modules** under the `components/` directory, for reference when developing the application layer (`main/`).

---

## Directory Structure

```text
components/
├── battery/                 # [Hardware peripheral] Battery voltage sampling
│   └── Single-shot ADC sampling + curve-fitting calibration, battery voltage derived from the divider resistors
├── wifi_manager/            # [Networking] WiFi connection and scan management
│   └── connect/disconnect/status query, IP/MAC retrieval, periodic cyclic scanning and AP cache
├── esp_lcd_nv3022b/         # [Hardware peripheral] NV3022B SPI LCD panel driver
│   └── panel driver built on the esp_lcd framework + bus/IO configuration macros
├── sr_ringbuf/              # [Utility library] Thread-safe ring buffer
│   └── blocking read/write, timeout, abort, dummy read, plus the lock.h mutex wrapper
├── xmodem/                  # [Communication protocol] XMODEM transfer protocol
│   └── transmitter state machine with 128B/1K blocks + CRC16 checking (callback-based)
├── xcp_client/              # [Communication protocol] XCP/XIoT property-model cloud connection client
│   └── TLS long connection, property-model message construction/parsing, provisioning flow, underlying transport
├── nimble_app/              # [Communication protocol] BLE server and provisioning
│   └── NimBLE server, GATT TLS provisioning, BLE property-model messages
├── joyinside_util/          # [Utility library] General-purpose utility library
│   └── error codes, event bus, KV storage, mutex, time utilities, timers
├── joyinside_log/           # [Utility library] Leveled logging
│   └── 5-level log macros, hex dump, custom output function
├── esp_cron/                # [System] cron expression scheduling (third-party, Apache-2.0, modified)
│   └── cron expression parsing, job create/schedule/stop (see §10)
├── cJSON/                   # [Third-party library] JSON parsing and construction (MIT)
│   └── parse/construct/print/iterate/free (v1.7.15)
└── uthash/                  # [Third-party library] Generic container macro library (BSD-1-Clause)
    └── hash table, doubly linked list, dynamic array, dynamic string, stack, ring buffer
```

Chapters and dependencies corresponding to each module:

```text
components/
├── battery/          ──▶ §1  battery
├── wifi_manager/     ──▶ §2  wifi_manager ──depends on──▶ joyinside_util(error codes)
├── esp_lcd_nv3022b/  ──▶ §3  esp_lcd_nv3022b
├── sr_ringbuf/       ──▶ §4  sr_ringbuf
├── xmodem/           ──▶ §5  xmodem
├── xcp_client/       ──▶ §6  xcp_client ────depends on──▶ cJSON
├── nimble_app/       ──▶ §7  nimble_app ────depends on──▶ joyinside_log
├── joyinside_util/   ──▶ §8  joyinside_util
├── joyinside_log/    ──▶ §9  joyinside_log
├── esp_cron/         ──▶ §10 esp_cron ────depends on──▶ esp_timer / FreeRTOS
├── cJSON/            ──▶ §11 cJSON
└── uthash/           ──▶ §12 uthash
```

> Dependency summary: `xcp_client` depends on `cJSON`; `nimble_app` depends on `joyinside_log`; `wifi_manager` depends on `joyinside_util` (error codes); `esp_cron` depends on `esp_timer` and FreeRTOS.
>
> **Third-party components and licenses**: `cJSON` (MIT), `uthash` (BSD-1-Clause), `esp_cron` (Apache-2.0, locally modified), `esp_lcd_nv3022b` (Apache-2.0), `sr_ringbuf` (Espressif MIT); the remaining ones are in-house components (GPL-2.0-only). See [third-party.md](third-party.md) for the complete list.

> **API coverage note**: This section lists the **main public interfaces** of each component. All public function signatures and per-file coverage statistics are in the
> [API Reference](api-reference.md). `battery`'s `bat_monitor_create()` /
> `bat_monitor_destroy()` / `bat_monitor_set_event_cb()` are currently inside `#if 0` and are not compiled.

---

## 1. battery —— Battery Voltage Sampling

### 1.1 Module Description

Based on `adc_oneshot` single-shot sampling + `adc_cali_curve_fitting` curve-fitting calibration, the actual battery voltage is computed through the divider resistors.

- ADC unit/channel: `ADC_UNIT_1` / `ADC_CHANNEL_5`
- Attenuation: `ADC_ATTEN_DB_12`
- Divider resistors: `R1 = 301.0f` (upper), `R2 = 100.0f` (lower)
- Conversion formula: `voltage = mv / 1000.0f * (R1 + R2) / R2`
- Internally a **global singleton** (`__global_batttery`), no handle needs to be passed

> The `#if 0` block in the header file contains the early `bat_monitor_*` design (event-callback based); it is currently **not enabled**, do not use it.

### 1.2 API List

| Function | Description | Return value |
| --- | --- | --- |
| `int battery_init()` | Initialize the ADC unit, channel and calibration handle | `0` on success, non-zero on failure |
| `float battery_calc()` | Sample and compute the battery voltage | Voltage value (in V); `0.000f` on failure |
| `void battery_finish()` | Release the ADC channel/unit/calibration resources | None |

### 1.3 Usage Example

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

### 1.4 Notes

- `battery_calc()` performs one sampling internally, so it should not be called too frequently (an interval of ≥1s is recommended).
- A return value of `0.000f` means sampling or calibration failed; this must be distinguished from a real 0V.
- Calling `battery_calc()` without calling `battery_init()` first will fail.

---

## 2. wifi_manager —— WiFi Connection and Scan Management

### 2.1 Module Description

Wraps `esp_wifi` initialization, connection, disconnection, status query and IP/MAC retrieval, and additionally provides **periodic cyclic scanning** (repeatedly scanning at `interval_ms`, accumulating AP information in a cache).

### 2.2 Data Structures

```c
#define WIFI_SSID_MAX_LEN       32
#define WIFI_PASSWORD_MAX_LEN   64

/* Scanned AP information */
typedef struct {
    char ssid[WIFI_SSID_MAX_LEN];
    int8_t rssi;
    wifi_auth_mode_t auth_mode;
    bool is_open;
} wifi_mgr_ap_info_t;

/* Periodic cyclic scan configuration */
typedef struct {
    uint32_t total_duration_ms;   /* Total scan duration (ms), 0 means unlimited */
    uint32_t interval_ms;         /* Interval between scans (ms) */
    uint32_t scan_ms;             /* Elapsed scan time (internal use) */
    uint16_t max_ap_num;          /* Maximum number of APs to keep */
} wifi_mgr_scan_config_t;
```

### 2.3 API List

| Function | Description |
| --- | --- |
| `joyinside_err_t wifi_manager_init(void)` | Initialize the WiFi manager (netif/event/wifi init + start) |
| `void wifi_manager_stop(void)` | Stop WiFi |
| `void wifi_manager_deinit(void)` | Deinitialize and release resources |
| `joyinside_err_t wifi_manager_connect(const char *ssid, const char *password)` | Connect to the specified AP |
| `joyinside_err_t wifi_manager_disconnect(void)` | Disconnect the current connection |
| `int wifi_manager_is_connected(void)` | Whether connected (1/0) |
| `int wifi_manager_is_connecting(void)` | Whether a connection is in progress (1/0) |
| `int8_t wifi_manager_get_rssi(void)` | Get the signal strength (dBm) |
| `char *wifi_manager_get_ip(void)` | Get the IP string |
| `char *wifi_manager_get_mask(void)` | Get the subnet mask string |
| `char *wifi_manager_get_mac(void)` | Get the MAC string |
| `char *wifi_manager_get_gw(void)` | Get the gateway string |
| `esp_err_t wifi_manager_start_scan(const wifi_mgr_scan_config_t *config)` | Start periodic cyclic scanning |
| `esp_err_t wifi_manager_stop_scan(void)` | Stop scanning and release the cache |
| `esp_err_t wifi_manager_get_scan_result(const wifi_mgr_ap_info_t **ap_list, uint16_t *ap_count)` | Get the cached scan results |
| `joyinside_err_t wifi_manager_status_get(void)` | Get the current WiFi status code |
| `joyinside_err_t wifi_manager_fail_get(void)` | Get the most recent failure reason |
| `int wifi_scan_target(const char *target_ssid)` | Scan for the specified SSID |

### 2.4 Usage Example

```c
#include "wifi_manager.h"

/* 1) Initialize and connect */
wifi_manager_init();
if (wifi_manager_connect("my_ssid", "my_password") == JOYINSIDE_OK) {
    joyinside_log_info("ip=%s gw=%s mac=%s",
                       wifi_manager_get_ip(),
                       wifi_manager_get_gw(),
                       wifi_manager_get_mac());
}

/* 2) Periodic cyclic scanning */
wifi_mgr_scan_config_t cfg = {
    .total_duration_ms = 30000,   /* Scan for 30s */
    .interval_ms       = 3000,    /* One round every 3s */
    .max_ap_num        = 20,
};
wifi_manager_start_scan(&cfg);

/* 3) Read the scan results */
const wifi_mgr_ap_info_t *ap_list = NULL;
uint16_t ap_count = 0;
if (wifi_manager_get_scan_result(&ap_list, &ap_count) == ESP_OK) {
    for (int i = 0; i < ap_count; i++) {
        joyinside_log_info("AP: %s rssi=%d open=%d",
                           ap_list[i].ssid, ap_list[i].rssi, ap_list[i].is_open);
    }
}

/* 4) Finish scanning / disconnect */
wifi_manager_stop_scan();
wifi_manager_disconnect();
```

### 2.5 Notes

- The `ap_list` returned by `wifi_manager_get_scan_result()` is an **internal cache pointer**; the caller **must not free it**; the pointer becomes invalid after `wifi_manager_stop_scan()`.
- `ESP_ERR_INVALID_STATE` is returned when there is no scan data.
- `total_duration_ms = 0` means unlimited cyclic scanning, and `wifi_manager_stop_scan()` must be called to stop it.
- `get_ip/mask/mac/gw` return strings from static buffers; they may be empty strings when not connected.

---

## 3. esp_lcd_nv3022b —— NV3022B SPI LCD Driver

### 3.1 Module Description

An NV3022B panel driver implemented on the `esp_lcd` framework; the panel handle is created via `esp_lcd_new_panel_nv3022b()` and is used together with the SPI bus and IO configuration macros.

### 3.2 Data Structures

```c
/* Panel initialization command */
typedef struct {
    int cmd;                /* LCD command */
    const void *data;       /* Command argument buffer */
    size_t data_bytes;      /* Argument length (bytes) */
    unsigned int delay_ms;  /* Delay after the command (ms) */
} nv3022b_lcd_init_cmd_t;

/* Vendor configuration, must be assigned to esp_lcd_panel_dev_config_t.vendor_config */
typedef struct {
    const nv3022b_lcd_init_cmd_t *init_cmds;  /* NULL means use the default init sequence */
    uint16_t init_cmds_size;                  /* Number of commands */
} nv3022b_vendor_config_t;
```

### 3.3 API List

| Interface | Description |
| --- | --- |
| `esp_err_t esp_lcd_new_panel_nv3022b(io, panel_dev_config, ret_panel)` | Create an NV3022B panel |
| `NV3022B_PANEL_BUS_SPI_CONFIG(sclk, mosi, max_trans_sz)` | Generate the SPI bus configuration (miso/quad pins are automatically set to -1) |
| `NV3022B_PANEL_IO_SPI_CONFIG(cs, dc, callback, callback_ctx)` | Generate the panel IO configuration (spi_mode=0, pclk=40MHz, queue depth 10, cmd/param 8bit) |

### 3.4 Usage Example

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
    .init_cmds = NULL,       /* Use the default init sequence */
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

### 3.5 Notes

- The `init_cmds` array must be declared as `static const` and located outside functions (its lifetime must cover the panel's usage period).
- To use the default init sequence, set `init_cmds` to `NULL` and `init_cmds_size` to `0`.
- `max_transfer_sz` is recommended to be ≥ the number of bytes in one pixel row, otherwise chunked transfers are required.

---

## 4. sr_ringbuf —— Ring Buffer and Locks

### 4.1 Module Description

Provides a thread-safe ring buffer (organized as `block_size * n_blocks`) supporting blocking read/write, wait with timeout, abort of a wait, and dummy read (`buf = NULL` only advances the pointer). The accompanying `lock.h` provides mutex/semaphore wrappers.

### 4.2 Return Codes

```c
#define RB_OK       (ESP_OK)   /* 0  success */
#define RB_FAIL     (ESP_FAIL) /* -1 failure */
#define RB_DONE     (-2)       /* write side has finished */
#define RB_ABORT    (-3)       /* aborted */
#define RB_TIMEOUT  (-4)       /* timeout */
```

### 4.3 API List

| Function | Description |
| --- | --- |
| `ringbuf_handle_t rb_create(int block_size, int n_blocks)` | Create a ring buffer, total capacity = `block_size * n_blocks` |
| `esp_err_t rb_destroy(ringbuf_handle_t rb)` | Destroy and free all memory |
| `esp_err_t rb_abort(ringbuf_handle_t rb)` | Abort a blocking read/write wait in progress |
| `esp_err_t rb_reset(ringbuf_handle_t rb)` | Reset to the initial state |
| `int rb_bytes_available(ringbuf_handle_t rb)` | Number of bytes still writable |
| `int rb_bytes_filled(ringbuf_handle_t rb)` | Number of bytes already written |
| `int rb_get_size(ringbuf_handle_t rb)` | Total capacity (bytes) |
| `int rb_read(rb, char *buf, int len, TickType_t ticks_to_wait)` | Read, returns the number of bytes actually read |
| `int rb_write(rb, char *buf, int len, TickType_t ticks_to_wait)` | Write, returns the number of bytes actually written |
| `esp_err_t rb_done_write(ringbuf_handle_t rb)` | Mark the write side as finished; the reader will receive `RB_DONE` |
| `esp_err_t rb_unblock_reader(ringbuf_handle_t rb)` | Unblock `rb_read` |

### 4.4 lock.h API

| Function | Description |
| --- | --- |
| `xSemaphoreHandle mutex_init(void)` | Create a mutex |
| `xSemaphoreHandle semaphore_init(void)` | Create a semaphore |
| `void mutex_lock(xSemaphoreHandle pxMutex)` | Lock |
| `void mutex_unlock(xSemaphoreHandle pxMutex)` | Unlock |
| `void mutex_destroy(xSemaphoreHandle pxMutex)` | Destroy |

### 4.5 Usage Example

```c
#include "ringbuf.h"

ringbuf_handle_t rb = rb_create(1024, 8);   /* 8KB */

/* Producer */
int written = rb_write(rb, data, len, pdMS_TO_TICKS(100));
rb_done_write(rb);                          /* Data transfer finished */

/* Consumer */
char buf[1024];
int n = rb_read(rb, buf, sizeof(buf), pdMS_TO_TICKS(1000));
if (n == RB_TIMEOUT)      { /* timed out */ }
else if (n == RB_DONE)    { /* write side has finished */ }
else if (n == RB_ABORT)   { /* aborted */ }
else if (n > 0)           { /* read n bytes successfully */ }

rb_destroy(rb);
```

### 4.6 Notes

- The return value of `rb_read`/`rb_write` is a **byte count or a negative error code**; the meaning of `<= 0` must be distinguished.
- Passing `NULL` as `buf` performs a dummy read that only advances the read pointer (used to discard data).
- Concurrent read/write from multiple tasks is protected by an internal lock, but before `rb_destroy()` it must be ensured that no task is blocked waiting.

---

## 5. xmodem —— XMODEM Transfer Protocol

### 5.1 Module Description

Implements the **transmitter state machine** of the XMODEM protocol (128-byte / 1K blocks, CRC16 checking). It is callback-based: the caller provides four kinds of callbacks — "write UART / read UART / buffer status / get data block" — and the module advances internally as a state machine.

### 5.2 Control Characters and Constants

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
    uint8_t id;             /* Block number */
    uint8_t id_complement;  /* One's complement of the block number */
    uint16_t crc;           /* CRC16 */
} xmodem_packet_t;
```

### 5.3 Transfer States

```c
typedef enum {
    XMODEM_TRANSMIT_INITIAL,             /* Initial */
    XMODEM_TRANSMIT_WAIT_FOR_C,          /* Waiting for 'C' from the receiver */
    XMODEM_TRANSMIT_WAIT_FOR_C_ACK,      /* Waiting for the ACK of 'C' */
    XMODEM_TRANSMIT_WRITE_BLOCK_FAILED,  /* Writing the block failed */
    XMODEM_TRANSMIT_ABOUT_TRANSFER,      /* Transfer aborted */
    XMODEM_TRANSMIT_WRITE_BLOCK,         /* Write a data block */
    XMODEM_TRANSMIT_C_ACK_RECEIVED,      /* ACK of 'C' received */
    XMODEM_TRANSMIT_COMPLETE,            /* Transfer complete */
    XMODEM_TRANSMIT_WRITE_EOT,           /* Write EOT */
    XMODEM_TRANSMIT_WAIT_FOR_EOT_ACK,    /* Waiting for the EOT ACK */
    XMODEM_TRANSMIT_TIMEOUT_EOT,         /* EOT timeout */
    XMODEM_TRANSMIT_WRITE_BLOCK_TIMEOUT, /* Block write timeout */
    XMODEM_TRANSMIT_WRITE_ETB,           /* Write ETB */
    XMODEM_TRANSMIT_WAIT_FOR_ETB_ACK,    /* Waiting for the ETB ACK */
    XMODEM_TRANSMIT_TIMEOUT_ETB,         /* ETB timeout */
    XMODEM_TRANSMIT_WAIT_WRITE_BLOCK,    /* Waiting to write the block */
    XMODEM_TRANSMIT_UNKNOWN
} xmodem_transmit_status_t;
```

### 5.4 API List

| Function | Description |
| --- | --- |
| `xmodem_handle_t xmodem_transmit_create(xmodem_type_t type, uint32_t size)` | Create a transmitter handle; `type` is `XMODEM_TYPE_128`/`XMODEM_TYPE_1K`, `size` is the total number of bytes |
| `void xmodem_transmit_destory(xmodem_handle_t handle)` | Destroy the handle |
| `int xmodem_transmit_process(xmodem_handle_t handle, uint32_t current_time)` | Advance the state machine (must be called periodically, passing the current time in ms) |
| `xmodem_transmit_status_t xmodem_transmit_state(xmodem_handle_t handle)` | Query the current state |
| `xmodem_transmitter_set_callback_write(handle, cb)` | Set the write callback (send raw bytes) |
| `xmodem_transmitter_set_callback_read(handle, cb)` | Set the read callback (receive raw bytes) |
| `xmodem_transmitter_set_callback_is_inbound_empty(handle, cb)` | Set the "is the inbound buffer empty" callback |
| `xmodem_transmitter_set_callback_is_outbound_full(handle, cb)` | Set the "is the outbound buffer full" callback |
| `xmodem_transmitter_set_callback_get_buffer(handle, cb)` | Set the get-data-block callback (fetches data by position) |

Callback prototypes:

```c
typedef int (*xmodem_transmit_write_cb_t)(const uint32_t requested_size, uint8_t *buffer, uint8_t *write_status);
typedef int (*xmodem_transmit_read_cb_t)(const uint32_t requested_size, uint8_t *buffer, uint32_t *returned_size);
typedef int (*is_inbound_empty_cb_t)(void);
typedef int (*is_outbound_full_cb_t)(void);
typedef int (*xmodem_transmit_get_block_cb_t)(const uint32_t position, uint8_t *buffer, size_t buffer_size);
```

### 5.5 Checksum Utility API

| Function | Description |
| --- | --- |
| `uint8_t xmodem_calculate_crc(const uint8_t *data, uint32_t size, uint16_t *result)` | Compute the XMODEM CRC16 |
| `uint32_t joyinside_calculate_crc32(uint32_t crc, const uint8_t *buf, uint32_t len)` | Incrementally compute CRC32 |
| `int joyinside_calculate_file_crc32(const char *file_path, uint32_t file_size, uint32_t *out_crc32)` | Compute the CRC32 of a file; non-zero means success |

### 5.6 Usage Example

```c
#include "xmodem_transmitter.h"

static xmodem_handle_t s_xm;

/* 1) Create the handle (1K blocks, 100KB file) */
s_xm = xmodem_transmit_create(XMODEM_TYPE_1K, 100 * 1024);

/* 2) Register the callbacks */
xmodem_transmitter_set_callback_write(s_xm, my_uart_write);
xmodem_transmitter_set_callback_read(s_xm, my_uart_read);
xmodem_transmitter_set_callback_is_inbound_empty(s_xm, my_rx_empty);
xmodem_transmitter_set_callback_is_outbound_full(s_xm, my_tx_full);
xmodem_transmitter_set_callback_get_buffer(s_xm, my_get_block);

/* 3) Advance the state machine periodically */
while (xmodem_transmit_state(s_xm) != XMODEM_TRANSMIT_COMPLETE) {
    xmodem_transmit_process(s_xm, joyinside_get_tick_ms());
    vTaskDelay(pdMS_TO_TICKS(10));
}

xmodem_transmit_destory(s_xm);
```

### 5.7 Notes

- Internal timeouts: 6000ms waiting for ACK, 10000ms for EOT, 10000ms for ETB, 60000ms for a block write; at most 5 retries.
- `xmodem_transmit_process()` **must be called periodically**; the state machine does not block and wait by itself.
- `write_status`/`returned_size` in the callbacks must be filled in by the caller; a non-zero return means the callback failed.
- Reference implementation: `components/xmodem/xmodem_demo.c` (UART1, TX=GPIO17, RX=GPIO18, 115200).

---

## 6. xcp_client —— XCP/XIoT Cloud Connection Client

### 6.1 Module Description

The device-side client of the JD XIoT property-model protocol. It establishes a long TLS connection to the cloud and is responsible for constructing, sending and parsing property-model messages (property read/write, action invocation, event reporting, sub-device management, etc.).

### 6.2 Connection Modes

```c
#define XCP_KEY_PAIR_MODE   (0)   /* Key pair mode */
#define XCP_TLS_PSK_MODE    (1)   /* TLS-PSK mode */
#define XCP_TLS_CRT_MODE    (2)   /* Certificate mode (default) */
#define XCP_CONNECT_MODE    XCP_TLS_CRT_MODE
```

In certificate mode, the built-in CA certificate macro `XCP_CA_CRT_PEM` is used.

### 6.3 xcp_client API

| Function | Description |
| --- | --- |
| `void *xcp_client_new(const char *did, const char *dev_type, const char *dev_crt, const char *dev_key)` | Create a client instance (certificate mode requires `dev_crt`/`dev_key`) |
| `void xcp_client_delete(void *ctx)` | Destroy the instance |
| `void xcp_client_set_url(void *ctx, const char *url, int opt_port)` | Set the server address (`opt_port=0` means use the port in the URL) |
| `int xcp_client_start(void *ctx)` | Start the connection (creates the TX/RX tasks internally) |
| `void xcp_client_stop(void *ctx)` | Stop the connection |
| `int xcp_client_send(void *ctx, cJSON *data)` | Send one property-model message (a `cJSON` object) |
| `int xcp_client_send_raw(void *ctx, const unsigned char *data, int len)` | Send raw bytes |
| `int xcp_client_get_packet_id(void *ctx, char id[21])` | Get the next message ID (21 bytes) |
| `void xcp_client_register_notify(void *ctx, xcp_msg_cb_t msg_cb, xcp_connect_evt_cb_t connect_cb, void *param)` | Register the message and connection-state callbacks |
| `int xcp_client_is_connected(void *ctx)` | Whether connected |
| `void xcp_client_generate_accesskey(char *original, char *accesskey)` | Derive the accesskey from the original key |

Callback prototypes:

```c
typedef void (*xcp_msg_cb_t)(void *ctx, xiot_cloud_msg_t *msg, void *param);
typedef void (*xcp_connect_evt_cb_t)(void *param, int is_connect);
```

### 6.4 Property-Model Message Types (partial)

| Type | Description |
| --- | --- |
| `XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP` | Property write issued by the cloud |
| `XIOT_MSG_TYPE_IQ_QUERY_READ_PROP` | Property read issued by the cloud |
| `XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS` | Action invocation issued by the cloud |
| `XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS` | Sub-device query from the cloud |
| `XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY` | Result of getting the accesskey |
| `XIOT_MSG_TYPE_MESSAGE_DEV_BIND` / `_UNBIND` | Device bind/unbind |

### 6.5 Message Construction API (xiot_protocol.h)

**Proactive reporting**

| Function | Description |
| --- | --- |
| `xiot_summary_change_message_create(id, dev_summary)` | Device summary change |
| `xiot_child_add_message_create(id, parent_did, dev_summary[], cnt)` | Sub-device added |
| `xiot_child_remove_message_create(id, parent_did, dev_did[], cnt)` | Sub-device removed |
| `xiot_event_occurred_message_create(id, did, siid, eiid, args[], cnt)` | Event reporting |
| `xiot_property_change_message_create(id, info[], vals[], cnt)` | Property change reporting |
| `xiot_property_notify_message_create(id, infos[], vals[], cnt)` | Property notification |

**IQ responses**

| Function | Description |
| --- | --- |
| `xiot_action_result_iq_create(id, result[], cnt)` | Action invocation result |
| `xiot_property_write_result_iq_create(id, info[], result[], cnt)` | Property write result |
| `xiot_property_read_result_iq_create(id, info[], result[], cnt)` | Property read result |
| `xiot_get_children_result_iq_create(id, dev_summary[], cnt)` | Sub-device query result |
| `xiot_rpc_result_iq_create(id, cJSON *data)` | RPC result |

**Queries**

| Function | Description |
| --- | --- |
| `xiot_get_access_key_query_iq_create(id)` | Query the accesskey |
| `xiot_set_access_key_query_iq_create(id, key)` | Set the accesskey |
| `xiot_get_timestamp_query_iq_create(id, timestamp)` | Query the timestamp |
| `xiot_ping_iq_create(id, query)` | Heartbeat |
| `xiot_byebye_iq_create(id, query)` | Go offline |

**Parsing**

| Function | Description |
| --- | --- |
| `xiot_cloud_msg_t *xiot_cloud_msg_parse(const char *msg, int len)` | Parse a cloud message |
| `void xiot_cloud_msg_free(xiot_cloud_msg_t *msg)` | Free the parse result |
| `void xiot_action_result_release(xiot_action_result_t *result)` | Free the action result |

### 6.6 Usage Example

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
        /* Handle the property write, reply with xiot_property_write_result_iq_create(...) */
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_READ_PROP:
        /* Handle the property read, reply with xiot_property_read_result_iq_create(...) */
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS:
        /* Handle the action invocation, reply with xiot_action_result_iq_create(...) */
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

    /* Report a property change */
    xiot_prop_info_t info = { .did = DEV_DID, .siid = 2, .piid = 1 };
    xiot_prop_val_t  val  = { .type = XIOT_PROPERTY_TYPE_BOOL, .u = 1 };
    char id[21];
    xcp_client_get_packet_id(ctx, id);
    cJSON *msg = xiot_property_change_message_create(id, &info, &val, 1);
    xcp_client_send(ctx, msg);
    cJSON_Delete(msg);
}
```

### 6.7 Auxiliary Modules

**netconfig.h** —— network configuration (provisioning) flow

```c
typedef void (*netconfig_cb_t)(void *user_data, const char *url,
                               const char *ssid, const char *psk, cJSON *raw_msg);
void *net_config_start(const char *did, int productId, netconfig_cb_t cb, void *user_data);
void *net_config_stop(void *ctx);
```

**xcp_transport.h** —— underlying TLS transport (normally no need to call directly)

```c
typedef struct {
    const char *ServerLTPK;    /* Server public key */
    const char *DeviceLTPK;    /* Device public key */
    const char *DeviceLTSK;    /* Device private key */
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

### 6.8 Notes

- Every `cJSON *` returned by the `xiot_*_create()` functions must be released with `cJSON_Delete()` after `xcp_client_send()`.
- Objects returned by `xiot_cloud_msg_parse()` must be released with `xiot_cloud_msg_free()`.
- Reference implementation: `components/xcp_client/src/xcp_demo.c`, `xcp_demo.h` (includes `DEV_PRODUCT_ID`, `DEV_TYPE`, and the test/production server URLs).

---

## 7. nimble_app —— BLE Server and Provisioning

### 7.1 Module Description

A BLE server based on the NimBLE stack, providing a GATT TLS encrypted provisioning channel: the mobile app sends the WiFi SSID/PSK, server address, token, etc. over BLE, and the device side passes them back to the application layer through a callback.

### 7.2 nimble_app API

| Function | Description |
| --- | --- |
| `void nimble_app_set_cb(nimble_app_cb_t cb, void *usr_data, int always_run)` | Register the provisioning data callback; `always_run` controls whether repeated triggering is allowed |
| `void nimble_app_start(const char *name, const char *did, const uint8_t *mac, uint32_t pid, uint16_t model_id)` | Start the BLE server and advertising |
| `void nimble_app_stop(void)` | Stop BLE (releases the NimBLE port resources) |
| `void nimble_adv_start(void)` | Restart advertising |
| `void nimble_adv_stop(void)` | Stop advertising |
| `const uint8_t *nimble_app_get_mac_address(void)` | Get the device MAC (6 bytes) |

Callback prototype:

```c
typedef void (*nimble_app_cb_t)(void *usr_data, const char *server_url, const char *token,
                                const char *ssid, const char *psk, const char *timestamp,
                                void *raw_param);
```

### 7.3 ble_gatt_tls API

| Interface | Description |
| --- | --- |
| `int gatt_tls_srv_init(void)` | Initialize the GATT TLS service (returns 0 on success) |
| `void ble_gatt_tls_reset_connection(void)` | Reset the internal connection state on disconnect |
| `void start_advertise(void)` | Start advertising (internal use) |
| `int nimble_server_gap_event(struct ble_gap_event *event, void *arg)` | GAP event callback |
| `void ble_server_disconnect_safe(void)` | Disconnect safely |

Provisioning status codes (`wifi_status_t`, used in the 0x26 response):

| Value | Meaning |
| --- | --- |
| `0x0000` | Provisioning succeeded |
| `0x0001` | Connecting to WiFi |
| `0x8001` | Connecting to WiFi failed |
| `0x0002` | Fetching the certificate |
| `0x8002` | Fetching the certificate failed |
| `0x0003` | Connecting to the server |
| `0x8003` | Server connection failed |
| `0xFFFE` | Unknown error |
| `0xFFFF` | No configuration message received |

### 7.4 ble_message API (property-model messages)

```c
struct property { uint8_t piid; uint8_t len; void *value; };
struct service  { uint8_t siid; uint8_t piid_count; struct property *properties; };
```

| Function | Description |
| --- | --- |
| `int ble_message_register_model_callback(write_cb, read_cb, action_in_cb)` | Register the property write/read and action invocation callbacks |
| `int ble_register_config_callback(reset_cb, wifi_config_cb)` | Register the reset and WiFi configuration callbacks |
| `int property_notify(struct service *service)` | Proactive property notification |
| `int property_change(struct service *service)` | Property change reporting |
| `int property_read_reponse(uint8_t msgid, uint8_t siid_count, struct service *services)` | Property read response |
| `int ble_model_event(uint8_t eiid, struct service *s)` | Event reporting |
| `int action_out(uint8_t msgid, uint8_t aid, uint32_t runid, int8_t status, struct service *services)` | Action response (`status`: 0 success / -1 failure / 1 in progress) |
| `int ble_message_reset(int conn_id)` | Reset the message state |
| `int ble_message_send_ack(uint8_t msgid, uint8_t errcode)` | Send an ACK |

Callback prototypes:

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

### 7.5 Usage Example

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

### 7.6 Notes

- `nimble_app_start()` is guarded by `_b_running` internally; repeated calls return immediately.
- `nimble_app_stop()` prints the heap memory difference before and after stopping, to help diagnose leaks.
- The `runid` of `action_out()` must match the one from `action-in`, otherwise the cloud cannot correlate them.
- For long-running actions, `status=1` can be returned first, then `status=0` when the action completes.

---

## 8. joyinside_util —— General-Purpose Utility Library

### 8.1 Module Description

Provides the project's common basic capabilities: unified error codes, event bus, KV storage, mutex, time utilities, and timers.

### 8.2 Error Codes (joyinside_err.h)

```c
typedef enum {
    JOYINSIDE_ERR_FAIL = -1,          /* Generic failure */
    JOYINSIDE_OK = 0,                 /* Success */
    JOYINSIDE_ERR_OK = JOYINSIDE_OK,

    JOYINSIDE_ERR_NO_MEM = 0x101,     /* Out of memory */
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

    JOYINSIDE_ERR_WIFI_BASE = 0x3000,      /* WiFi error code base */
    JOYINSIDE_ERR_MESH_BASE = 0x4000,
    JOYINSIDE_ERR_FLASH_BASE = 0x6000,
    JOYINSIDE_ERR_HW_CRYPTO_BASE = 0xc000,
    JOYINSIDE_ERR_MEMPROT_BASE = 0xd000,
} joyinside_err_t;
```

### 8.3 Event Bus (joyinside_event.h)

| Function | Description |
| --- | --- |
| `joyinside_err_t joyinside_event_init(int new_task)` | Initialize the event module; when `new_task=1` a dedicated event handling task is created |
| `joyinside_err_t joyinside_event_register(int eventid, cb, void *data)` | Register an event callback (multiple callbacks may be registered for the same event) |
| `joyinside_err_t joyinside_set_event(int eventid)` | Post an event (enqueued asynchronously) |
| `void joyinside_event_run(void)` | Run the event loop in an existing task (used when `new_task=0`) |
| `void joyinside_event_finish(void)` | End the event loop and release resources |

```c
typedef void (*joyinside_event_cb_t)(int eventid, void *data);
```

Internal implementation highlights: the event queue length is 5, the handling task stack is 8192 bytes, and memory is preferentially allocated from PSRAM.

```c
#define EVT_WIFI_CONNECTED  1

static void on_wifi_connected(int eventid, void *data)
{
    joyinside_log_info("event %d fired", eventid);
}

void event_demo(void)
{
    joyinside_event_init(1);                       /* Dedicated task */
    joyinside_event_register(EVT_WIFI_CONNECTED, on_wifi_connected, NULL);
    joyinside_set_event(EVT_WIFI_CONNECTED);       /* Asynchronous trigger */
}
```

### 8.4 KV Storage (joyinside_kv.h)

Implemented on top of NVS; the default namespace is `"storage"`.

| Function | Description |
| --- | --- |
| `void joyinside_kv_init(void)` | Initialize the KV module |
| `int joyinside_kv_set(const char *key, const void *val, int len)` | Write (default namespace) |
| `int joyinside_kv_get(const char *key, void *buf, int *len)` | Read; `*len` is the buffer size on input and the actual length on output |
| `int joyinside_kv_del(const char *key)` | Delete |
| `int joyinside_kv_custom_set(const char *ns, const char *key, const void *val, int len)` | Write to the specified namespace |
| `int joyinside_kv_custom_get(const char *ns, const char *key, void *buf, int *len)` | Read from the specified namespace |
| `int joyinside_kv_custom_del(const char *ns, const char *key)` | Delete from the specified namespace |
| `int joyinside_kv_erase(void)` | Erase the default namespace |

```c
joyinside_kv_init();

/* Write */
const char *token = "abc123";
joyinside_kv_set("token", token, strlen(token) + 1);

/* Read */
char buf[64] = {0};
int len = sizeof(buf);
if (joyinside_kv_get("token", buf, &len) == 0) {
    joyinside_log_info("token=%s len=%d", buf, len);
}
```

### 8.5 Mutex (joyinside_mutex.h)

| Function | Description |
| --- | --- |
| `joyinside_mutex_t *joyinside_mutex_create(void)` | Create a mutex |
| `void joyinside_mutex_destory(joyinside_mutex_t *mutex)` | Destroy |
| `int joyinside_mutex_lock(joyinside_mutex_t *mutex)` | Lock (blocking) |
| `int joyinside_mutex_unlock(joyinside_mutex_t *mutex)` | Unlock |
| `int joyinside_mutex_trylock(joyinside_mutex_t *mutex)` | Try to lock (non-blocking) |

### 8.6 Time Utilities (joyinside_time.h)

| Function | Description |
| --- | --- |
| `uint64_t joyinside_get_tick_ms(void)` | Ticks since system boot (ms) |
| `uint64_t joyinside_get_timestamp_ms(void)` | Current timestamp (ms) |
| `uint64_t joyinside_get_timestamp_sec(void)` | Current timestamp (s) |
| `void joyinside_timestamp_ms_str(char buf[32])` | Timestamp string (ms) |
| `void joyinside_timestamp_sec_str(char buf[32])` | Timestamp string (s) |
| `uint64_t system_time_get(void)` | Get the system time (millisecond timestamp, returns 0 on failure) |
| `void joyinside_date_ms_str(char buf[32])` | Date string (ms) |
| `void joyinside_date_sec_str(char buf[32])` | Date string (s) |
| `int joyinside_random_string(char *str, int length)` | Generate a random string |
| `int uuid_generate(char uuid[UUID_STRING_LEN + 1])` | Generate a UUID (`UUID_STRING_LEN = 36`) |

> The timestamp interfaces depend on system time synchronization (NTP); results are not trustworthy before synchronization.

### 8.7 Timers (joyinside_timer.h)

Wrappers around `esp_timer`.

| Function | Description |
| --- | --- |
| `int joyinside_timer_init(void)` | Initialize the timer module |
| `void joyinside_timer_deinit(void)` | Deinitialize |
| `joyinside_timer_t *joyinside_timer_create(char *name, uint64_t delay_ms, fn, void *params)` | Create and start a one-shot timer |
| `int joyinside_timer_start(joyinside_timer_t *timer, uint64_t delay_ms)` | Start |
| `int joyinside_timer_stop(joyinside_timer_t *timer)` | Stop |
| `int joyinside_timer_reset(joyinside_timer_t *timer, uint64_t delay_ms)` | Reset the delay |
| `void joyinside_timer_free(joyinside_timer_t *timer)` | Free |
| `void joyinside_timer_debug_check(void)` | Debug: check the state of the timer list |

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

## 9. joyinside_log —— Leveled Logging

### 9.1 Module Description

Provides 5 log levels (VERBOSE/DEBUG/INFO/WARNING/ERROR) and hex dump, and supports a custom output function (which can be redirected to UART, a file, or the network).

### 9.2 API List

| Interface | Description |
| --- | --- |
| `joyinside_log_verbose(fmt, ...)` | VERBOSE-level log macro |
| `joyinside_log_debug(fmt, ...)` | DEBUG-level log macro |
| `joyinside_log_info(fmt, ...)` | INFO-level log macro |
| `joyinside_log_warn(fmt, ...)` | WARNING-level log macro |
| `joyinside_log_err(fmt, ...)` | ERROR-level log macro |
| `int joyinside_log_get_level(void)` | Get the current log level |
| `void joyinside_log_set_level(int level)` | Set the log level |
| `void joyinside_log_set_func(joyinside_log_func_t func)` | Set the custom output function |
| `void joyinside_log_printf(int level, const char *fmt, ...)` | Formatted output at the given level |
| `void joyinside_log_printf_hex(int level, const void *buf, int len)` | Hex output at the given level |

```c
typedef int (*joyinside_log_func_t)(const char *fmt, ...);
```

### 9.3 Usage Example

```c
#include "joyinside_log.h"

joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_DEBUG);

joyinside_log_info("system boot, version=%s", "1.7.9");
joyinside_log_warn("wifi rssi low: %d", -85);
joyinside_log_err("connect failed: %d", ret);

uint8_t data[16] = {0};
joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, data, sizeof(data));
```

### 9.4 Notes

- The log macros can be overridden by externally defined macros of the same name (the header uses `#ifndef` guards), which makes it easy to integrate another logging system.
- Logs below the currently configured level are not output.
- See `docs/log.md` for details.

---

## 10. esp_cron —— cron Expression Scheduling

> Third-party component (Apache-2.0), distributed with the repository and **locally modified**. Upstream:
> <https://github.com/bubao/esp_cron> (v0.0.7); its expression parser comes from
> <https://github.com/staticlibs/ccronexpr>. See
> [`components/esp_cron/MODIFICATIONS.md`](../../components/esp_cron/MODIFICATIONS.md) for the modification notes.

### 10.1 Module Description

`esp_cron` provides scheduling of timed jobs based on cron expressions: it computes the next execution time from the expression and invokes the registered callback when that time is reached. It is used by [`main/cron_alarm.c`](../../main/cron_alarm.c) to implement the timed alarms delivered from the cloud (see [Cron Alarms](cron-alarm.md)).

Differences from upstream (summary):

1. The component was moved into `components/esp_cron/` and changed from a Component Manager dependency to a local component;
2. Expression parsing was extended to the **7-field** format to support a year field, as required by the alarm feature;
3. The build was adapted to ESP-IDF (`CRON_USE_LOCAL_TIME`, `esp_timer` dependency);
4. Fixed the loop where a callback was retriggered every 1 ms when the expression had no future occurrence (e.g. a 7-field expression whose fixed year had passed).

### 10.2 File Layout

| File | Description |
|------|------|
| `include/esp_cron.h` | Public umbrella header, includes only `cron.h` |
| `include/cron.h` | Data structures and public API |
| `esp_cron.c` | Scheduler implementation and the job loop |
| `library/ccronexpr/` | cron expression parsing (`ccronexpr.c/.h`) |
| `library/jobs/` | Job list management |
| `examples/`, `test/` | Upstream examples and tests, not built into the firmware |

### 10.3 Data Structures

```c
typedef void (*cron_job_callback)(cron_job *);

struct cron_job_struct {
    void (* callback)(cron_job *);   /* Callback fired when due */
    cron_expr expression;            /* Parsed expression */
    void * data;                     /* Callback private data */
    int id;                          /* Job identifier, used to cancel by id */
    void * load;                     /* Internal state */
    time_t next_execution;           /* Timestamp of the next execution */
    time_t last_triggered_sec;       /* Second of the last trigger, used for debouncing */
};
```

### 10.4 Public API

| Function | Description |
|------|------|
| `cron_job *cron_job_create(const char *schedule, cron_job_callback callback, void *data)` | Create a job from an expression and a callback (heap-allocated); if the expression has no future occurrence the job is still returned but not scheduled (`next_execution == (time_t)-1`) and must still be released with `cron_job_destroy()` |
| `int cron_job_destroy(cron_job *job)` | Destroy the job and remove it from scheduling |
| `int cron_job_clear_all(void)` | Clear all jobs (job memory is not freed) |
| `int cron_start(void)` | Start the scheduling task (creates a FreeRTOS task) |
| `int cron_stop(void)` | Stop the scheduling task |
| `int cron_job_schedule(cron_job *job)` | Add the job to the schedule; 0 on success, -1 invalid/not loaded, -2 the expression has no future occurrence (job not scheduled) |
| `int cron_job_unschedule(cron_job *job)` | Remove from the schedule by id; returns -1 if `job` is NULL and -2 if it was not loaded |
| `int cron_job_load_expression(cron_job *job, const char *schedule)` | Parse the expression and store it in the job |
| `int cron_job_has_loaded(cron_job *job)` | Whether the expression has been loaded successfully (1/0) |
| `time_t cron_job_seconds_until_next_execution(void)` | Seconds until the next execution |

### 10.5 cron Expressions

Field order (7-field version):

```text
sec min hour day month weekday [year]
*   *   *    *   *     *       *
```

- Second `0-59`; minute `0-59`; hour `0-23`; day `1-31`; month `1-12`; weekday `0-6` (0/7 means Sunday);
  year is optional, range `1970-2200`;
- Supports `*`, `a-b`, `a,b,c`, `*/n`, `a-b/n`;
- A concrete year (e.g. `2026`) makes the expression a one-shot: after it fires
  `cron_next()` returns `CRON_INVALID_INSTANT` and the job is detached instead of
  retriggering; use year `*` or omit the year field for an annual repeat;
- Scheduling is based on system time (`time()`), so NTP or cloud time synchronization must be completed before use; see
  [Timers and Scheduling](scheduler.md).

### 10.6 Typical Usage

```c
#include "esp_cron.h"

static void on_alarm(cron_job *job)
{
    /* job->data points to the alarm context */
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

### 10.7 Notes

- `cron_job_clear_all()` only clears the scheduling list; it does not free the job memory, so the caller must call
  `cron_job_destroy()` itself;
- After `cron_job_destroy()`, set the pointer to NULL to avoid double destruction;
- Expressions will not fire as expected before time synchronization is complete;
- Second-level scheduling accuracy is affected by the task polling interval and system load; for alarm scenarios it is
  recommended to leave a margin of several seconds;
- When modifying this component, update `MODIFICATIONS.md` and the "Modified by" statements in the modified files accordingly.

---

## 11. cJSON —— JSON Parsing and Construction

### 11.1 Module Description

The standard cJSON library (v1.7.15), providing JSON parsing, construction, printing, iteration and freeing. All property-model messages of `xcp_client` are based on `cJSON` objects.

### 11.2 Types and Core Structure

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
    struct cJSON *next, *prev;   /* Array/object chain traversal */
    struct cJSON *child;         /* Child node chain */
    int type;                    /* Type */
    char *valuestring;           /* String value */
    int valueint;                /* Integer value (deprecated, prefer cJSON_SetNumberValue) */
    double valuedouble;          /* Numeric value */
    char *string;                /* Key name */
} cJSON;
```

### 11.3 Parsing and Printing

| Function | Description |
| --- | --- |
| `cJSON *cJSON_Parse(const char *value)` | Parse a JSON string |
| `cJSON *cJSON_ParseWithLength(const char *value, size_t len)` | Parse by length |
| `cJSON *cJSON_ParseWithOpts(value, &end, require_null_terminated)` | Parse with options |
| `char *cJSON_Print(const cJSON *item)` | Formatted output (must be freed with `cJSON_free`) |
| `char *cJSON_PrintUnformatted(const cJSON *item)` | Compact output |
| `cJSON_bool cJSON_PrintPreallocated(item, char *buf, int len, cJSON_bool fmt)` | Output into a preallocated buffer |
| `void cJSON_Delete(cJSON *item)` | Free the whole tree |
| `const char *cJSON_GetErrorPtr(void)` | Get the parse error position |

### 11.4 Access and Tests

| Function | Description |
| --- | --- |
| `int cJSON_GetArraySize(const cJSON *array)` | Number of array/object elements |
| `cJSON *cJSON_GetArrayItem(const cJSON *array, int index)` | Get an element by index |
| `cJSON *cJSON_GetObjectItem(const cJSON *object, const char *string)` | Get a value by key (case-insensitive) |
| `cJSON *cJSON_GetObjectItemCaseSensitive(object, string)` | Get a value by key (case-sensitive) |
| `cJSON_bool cJSON_HasObjectItem(const cJSON *object, const char *string)` | Whether a key exists |
| `char *cJSON_GetStringValue(const cJSON *item)` | Get the string value |
| `double cJSON_GetNumberValue(const cJSON *item)` | Get the numeric value |
| `cJSON_IsInvalid/IsFalse/IsTrue/IsBool/IsNull/IsNumber/IsString/IsArray/IsObject/IsRaw(item)` | Type tests |

### 11.5 Construction, Addition, Deletion and Modification

| Function | Description |
| --- | --- |
| `cJSON_CreateNull/True/False/Bool/Number/String/Raw/Array/Object()` | Create a basic node |
| `cJSON_CreateIntArray/FloatArray/DoubleArray/StringArray(...)` | Create an array node |
| `cJSON_AddItemToArray(array, item)` | Append to an array |
| `cJSON_AddItemToObject(object, string, item)` | Add to an object |
| `cJSON_AddNullToObject/AddTrueToObject/AddFalseToObject/AddBoolToObject/AddNumberToObject/AddStringToObject/AddRawToObject/AddObjectToObject/AddArrayToObject(...)` | Convenient key-value addition |
| `cJSON_DetachItemFromArray/DetachItemFromObject(...)` | Detach a node (without freeing) |
| `cJSON_DeleteItemFromArray/DeleteItemFromObject(...)` | Delete a node (and free it) |
| `cJSON_InsertItemInArray(array, which, newitem)` | Insert |
| `cJSON_ReplaceItemInArray/ReplaceItemInObject(...)` | Replace |
| `cJSON_Duplicate(const cJSON *item, cJSON_bool recurse)` | Deep/shallow copy |
| `cJSON_bool cJSON_Compare(a, b, case_sensitive)` | Compare |
| `void cJSON_Minify(char *json)` | Minify a JSON string (in place) |
| `double cJSON_SetNumberHelper(cJSON *object, double number)` | Set the numeric value |
| `char *cJSON_SetValuestring(cJSON *object, const char *valuestring)` | Set the string value |

### 11.6 Usage Example

```c
#include "cJSON.h"

/* Construction */
cJSON *root = cJSON_CreateObject();
cJSON_AddStringToObject(root, "did", "00@10wBV");
cJSON_AddNumberToObject(root, "siid", 2);
cJSON *arr = cJSON_AddArrayToObject(root, "vals");
cJSON_AddItemToArray(arr, cJSON_CreateNumber(1));

char *out = cJSON_PrintUnformatted(root);
joyinside_log_info("json: %s", out);
cJSON_free(out);
cJSON_Delete(root);

/* Parsing */
cJSON *in = cJSON_Parse("{\"did\":\"00@10wBV\",\"online\":1}");
if (in) {
    cJSON *did = cJSON_GetObjectItem(in, "did");
    if (cJSON_IsString(did)) {
        joyinside_log_info("did=%s", did->valuestring);
    }
    cJSON_Delete(in);
}
```

### 11.7 Notes

- Strings returned by `cJSON_Print*()` are freed with `cJSON_free()`; `cJSON_Delete()` only frees the tree.
- Once a node is added to a parent with `AddItemTo*`, its lifetime is managed by the parent and it **must not be freed again**.
- `cJSON_Parse()` returns `NULL` on failure; check for NULL before accessing.

---

## 12. uthash —— Generic Container Macro Library

### 12.1 Module Description

A container library implemented purely as header-file macros, including a hash table (`uthash.h`), doubly linked list (`utlist.h`), dynamic array (`utarray.h`), dynamic string (`utstring.h`), stack (`utstack.h`), and ring buffer (`utringbuffer.h`).

### 12.2 Core Hash Table Macros (uthash.h)

| Macro | Description |
| --- | --- |
| `HASH_ADD(hh, head, fieldname, keylen, add)` | Add keyed by a struct field |
| `HASH_ADD_INT(head, intfield, add)` | Add with an int field as the key |
| `HASH_ADD_STR(head, strfield, add)` | Add with a string field as the key |
| `HASH_ADD_PTR(head, ptrfield, add)` | Add with a pointer field as the key |
| `HASH_FIND(hh, head, keyptr, keylen, out)` | Generic lookup |
| `HASH_FIND_INT(head, findint, out)` | Look up by int |
| `HASH_FIND_STR(head, findstr, out)` | Look up by string |
| `HASH_FIND_PTR(head, findptr, out)` | Look up by pointer |
| `HASH_REPLACE(hh, head, fieldname, keylen, add, replaced)` | Replace |
| `HASH_DEL(head, delptr)` | Delete |
| `HASH_ITER(hh, head, el, tmp)` | Safe iteration (may delete while iterating) |
| `HASH_COUNT(head)` | Number of elements |
| `HASH_SORT(head, cmpfcn)` | Sort |
| `HASH_CLEAR(hh, head)` | Clear (element memory is not freed) |
| `HASH_SELECT(hh_dst, dst, hh_src, src, cond)` | Select into another table by condition |
| `HASH_OVERHEAD(hh, head)` | Memory overhead (bytes) |

### 12.3 Other Container Headers

| Header | Capability | Typical macros/functions |
| --- | --- | --- |
| `utlist.h` | Singly/doubly linked list, circular list | `LL_APPEND`, `LL_PREPEND`, `LL_DELETE`, `LL_SEARCH`, `DL_APPEND`, `DL_DELETE`, `DL_FOREACH` |
| `utarray.h` | Dynamic array | `utarray_new`, `utarray_free`, `utarray_push_back`, `utarray_pop_back`, `utarray_len`, `utarray_eltptr`, `utarray_sort` |
| `utstring.h` | Dynamic string | `utstring_new`, `utstring_free`, `utstring_printf`, `utstring_body`, `utstring_len`, `utstring_concat` |
| `utstack.h` | Stack | `STACK_PUSH`, `STACK_POP`, `STACK_TOP`, `STACK_EMPTY`, `STACK_COUNT` |
| `utringbuffer.h` | Ring buffer | `utringbuffer_new`, `utringbuffer_push_back`, `utringbuffer_front`, `utringbuffer_len` |

### 12.4 Usage Example

```c
#include "uthash.h"

typedef struct {
    int id;                 /* Key */
    char name[32];
    UT_hash_handle hh;      /* Required field, always named hh */
} user_t;

user_t *users = NULL;       /* Hash table head, initially NULL */

/* Add */
user_t *u = calloc(1, sizeof(user_t));
u->id = 1;
strcpy(u->name, "alice");
HASH_ADD_INT(users, id, u);

/* Look up */
user_t *found = NULL;
int key = 1;
HASH_FIND_INT(users, &key, found);
if (found) {
    joyinside_log_info("found: %s", found->name);
}

/* Iterate and delete */
user_t *el, *tmp;
HASH_ITER(hh, users, el, tmp) {
    HASH_DEL(users, el);
    free(el);
}
```

### 12.5 Notes

- The struct must contain a `UT_hash_handle hh;` field (the name can be customized, but must match the macro arguments).
- The hash table head pointer must initially be `NULL`, otherwise the behavior is undefined.
- `HASH_CLEAR` only clears the table structure and **does not free the element memory**; `free` must be called explicitly.
- The second variable `tmp` of `HASH_ITER` is used internally by the macro; deleting the current element during iteration is safe.

---

## Appendix A: Module Dependencies and Suggested Initialization Order

Typical startup order (for reference):

```text
1. joyinside_log_set_level()        /* Logging first, to aid troubleshooting */
2. joyinside_kv_init()              /* KV storage */
3. joyinside_timer_init()           /* Timers */
4. joyinside_event_init(1)          /* Event bus */
5. wifi_manager_init()              /* Networking */
6. battery_init()                   /* Battery sampling */
7. nimble_app_start(...)            /* BLE provisioning */
8. xcp_client_new()/start()         /* Cloud connection */
9. ota_start()                      /* Trigger an upgrade on demand */
```

## Appendix B: Common Error Code Quick Reference

| Error code | Value | Meaning |
| --- | --- | --- |
| `JOYINSIDE_OK` | 0 | Success |
| `JOYINSIDE_ERR_FAIL` | -1 | Generic failure |
| `JOYINSIDE_ERR_NO_MEM` | 0x101 | Out of memory |
| `JOYINSIDE_ERR_INVALID_ARG` | 0x102 | Invalid argument |
| `JOYINSIDE_ERR_INVALID_STATE` | 0x103 | Invalid state |
| `JOYINSIDE_ERR_TIMEOUT` | 0x107 | Timeout |
| `JOYINSIDE_ERR_BUSY` | 0x10E | Busy |
| `JOYINSIDE_ERR_NOT_INIT` | 0x10F | Not initialized |
| `JOYINSIDE_ERR_BUFFER_TOO_SMALL` | 0x110 | Buffer too small |
| `JOYINSIDE_ERR_STORAGE` | 0x111 | Storage error |

## Appendix C: Related documents

| Document | Content |
| --- | --- |
| `docs/Joyinside.md` | Detailed description of the `main/joyinside/` cloud connection module |
| `docs/util.md` | Detailed description of the `joyinside_util` utility library |
| `docs/log.md` | Detailed description of the `joyinside_log` logging module |
| `docs/OTA.md` | Detailed description of the module OTA (`main/ota/`) upgrade module |
| `docs/cron-alarm.md` | Cron alarms (based on `esp_cron`) |
| `docs/api-reference.md` | Project-wide API reference |
| `docs/third-party.md` | Third-party component list and licenses |

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
