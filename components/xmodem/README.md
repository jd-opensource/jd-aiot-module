# xmodem

XMODEM 协议**发送端**（sender）实现。以非阻塞状态机 + 回调的方式工作，物理 I/O 全部由外部注入，组件本身无硬件依赖；本工程中用于 MCU OTA——将缓存在 littlefs 的 MCU 固件经 UART 分发给主控 MCU。

## 文件结构

| 文件 | 说明 |
| --- | --- |
| [xmodem.h](xmodem.h) / [xmodem.c](xmodem.c) | 控制字符定义、XMODEM CRC-16 计算、文件 CRC32 校验工具 |
| [xmodem_transmitter.h](xmodem_transmitter.h) / [xmodem_transmitter.c](xmodem_transmitter.c) | 发送端状态机（组件核心） |
| [xmodem_demo.c](xmodem_demo.c) | 参考示例（未参与编译，基于早期 API，实际用法见下文示例） |
| [CMakeLists.txt](CMakeLists.txt) | 组件注册，仅编译 xmodem.c / xmodem_transmitter.c |

## 特性

- 仅实现发送端；接收端（本工程中为 MCU）不依赖本组件
- 支持两种块型：XMODEM-128（SOH，128 字节/块）与 XMODEM-1K（STX，1024 字节/块）
- 仅支持 CRC-16 模式（CCITT，多项式 0x1021），不支持累加和校验模式
- 非阻塞：由应用周期调用 `xmodem_transmit_process()` 推进，适合放在 FreeRTOS 任务中
- NACK / 超时自动重传（最多 5 次），重试耗尽后发送 CAN 终止
- 状态机上下文全部在句柄内，无全局状态，可多实例（句柄内含 1KB 块缓冲）

## 协议格式

数据包在线路上的格式（CRC16 大端）：

```
| SOH/STX (1B) | 块序号 (1B) | ~块序号 (1B) | 数据 (128/1024B) | CRC16 (2B) |
```

控制字符（[xmodem.h](xmodem.h)）：

| 字符 | 值 | 含义 |
| --- | --- | --- |
| SOH | 0x01 | 128 字节数据块起始 |
| STX | 0x02 | 1024 字节数据块起始 |
| EOT | 0x04 | 传输结束 |
| ACK | 0x06 | 确认 |
| NACK | 0x15 | 请求重传 |
| ETB | 0x17 | 批传输结束（状态机预留，未启用） |
| CAN | 0x18 | 取消传输 |
| CRC16 | 0x43 `'C'` | 接收端要求 CRC 模式（握手字符） |

## 状态机

每次调用 `xmodem_transmit_process()` 根据当前状态执行一步：

```mermaid
stateDiagram-v2
    [*] --> WAIT_FOR_C: create 后首次 process
    WAIT_FOR_C --> WRITE_BLOCK: 收到 'C'(0x43)
    WAIT_FOR_C --> WRITE_BLOCK_FAILED: 60s 未收到 'C'
    WRITE_BLOCK --> WAIT_FOR_C_ACK: 整包写出成功
    WRITE_BLOCK --> WRITE_BLOCK_FAILED: 写出持续失败
    WAIT_FOR_C_ACK --> WRITE_BLOCK: ACK · 还有数据
    WAIT_FOR_C_ACK --> WRITE_EOT: ACK · 数据发完
    WAIT_FOR_C_ACK --> WRITE_BLOCK_FAILED: NACK / 6s 超时
    WRITE_BLOCK_FAILED --> WRITE_BLOCK: 重传（≤5 次）
    WRITE_BLOCK_FAILED --> ABOUT_TRANSFER: 重试耗尽
    WRITE_EOT --> WAIT_FOR_EOT_ACK: EOT 已发出
    WAIT_FOR_EOT_ACK --> COMPLETE: 收到 ACK
    WAIT_FOR_EOT_ACK --> ABOUT_TRANSFER: 10s 超时
    ABOUT_TRANSFER --> [*]: 持续发送 CAN
    COMPLETE --> [*]
```

> 图中未画出的 `WRITE_BLOCK_TIMEOUT`、`C_ACK_RECEIVED` 为瞬态过渡态；ETB 相关状态当前未启用。

## API

### 生命周期

```c
xmodem_handle_t xmodem_transmit_create(xmodem_type_t type, uint32_t size);
void            xmodem_transmit_destory(xmodem_handle_t handle);  /* 传输结束/中止后调用 */
```

- `type`：`XMODEM_TYPE_128` 或 `XMODEM_TYPE_1K`
- `size`：实际数据总字节数，**无需按块对齐**——块数自动向上取整，末块不足部分由 get_block 回调补齐

### 驱动与查询

```c
int xmodem_transmit_process(xmodem_handle_t handle, uint32_t current_time);
xmodem_transmit_status_t xmodem_transmit_state(xmodem_handle_t handle);
```

- `process` 需周期调用（本工程为 10ms 一次），`current_time` 为毫级时间戳，如 `xTaskGetTickCount() * portTICK_PERIOD_MS`
- `state` 返回当前状态；应用应关注两个终态：`XMODEM_TRANSMIT_COMPLETE`（成功）与 `XMODEM_TRANSMIT_ABOUT_TRANSFER`（失败，需停止驱动）

### 回调

| 回调 | 注册接口 | 说明 |
| --- | --- | --- |
| `write` | `xmodem_transmitter_set_callback_write` | 向物理通道写出字节。一个包会拆成多次调用（SOH/STX、序号、取反、整块数据、CRC 高/低字节），`*write_status` 置 1 表示成功 |
| `read` | `xmodem_transmitter_set_callback_read` | 从物理通道读最多 `requested_size` 字节，实际读到的写入 `*returned_size`（仅当缓冲非空时被调用） |
| `get_block` | `xmodem_transmitter_set_callback_get_buffer` | 从数据源 `position` 偏移处取一块数据填入 `buffer`；返回负值视为失败（按重传处理） |
| `is_inbound_empty` | `xmodem_transmitter_set_callback_is_inbound_empty` | 查询接收缓冲是否为空，避免 read 阻塞等待 |
| `is_outbound_full` | `xmodem_transmitter_set_callback_is_outbound_full` | 预留接口，当前状态机未调用 |

### CRC 工具（[xmodem.h](xmodem.h)）

```c
/* XMODEM CRC-16（多项式 0x1021），供协议实现使用 */
uint8_t xmodem_calculate_crc(const uint8_t *data, uint32_t size, uint16_t *result);

/* CRC32 逐段累积；初始值 0xFFFFFFFF 与最终异或由调用方处理 */
uint32_t joyinside_calculate_crc32(uint32_t crc, const uint8_t *buf, uint32_t len);

/* 整文件 CRC32（读 file_size 字节校验），用于 MCU OTA 固件完整性校验，0 成功 / -1 失败 */
int joyinside_calculate_file_crc32(const char *file_path, uint32_t file_size, uint32_t *out_crc32);
```

## 使用示例

```c
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "xmodem.h"
#include "xmodem_transmitter.h"

/* ---- 1. 实现五个回调（以 UART 为例） ---- */

/* 写出：组件把一个包拆成多次 write（起始符/序号/取反/数据/CRC） */
static int cb_write(const uint32_t requested_size, uint8_t *buffer, uint8_t *write_status)
{
    int ret = uart_write_bytes(UART_NUM_1, buffer, requested_size);
    *write_status = (ret == (int)requested_size);
    return ret;
}

/* 读入：仅当缓冲非空时被调用 */
static int cb_read(const uint32_t requested_size, uint8_t *buffer, uint32_t *returned_size)
{
    int ret = uart_read_bytes(UART_NUM_1, buffer, requested_size, 0);
    *returned_size = (ret > 0) ? ret : 0;
    return (ret > 0);
}

/* 取数据块：position 为数据源内偏移，末块不足时须自行补齐（本工程补 0xFF） */
static int cb_get_block(const uint32_t position, uint8_t *buffer, size_t buffer_size)
{
    size_t remain = image_size - position;
    size_t copy = (remain < buffer_size) ? remain : buffer_size;
    memcpy(buffer, &image[position], copy);
    if (copy < buffer_size) {
        memset(buffer + copy, 0xFF, buffer_size - copy);
    }
    return buffer_size;    /* 返回负值表示取数失败 */
}

static int cb_inbound_empty(void)
{
    size_t len = 0;
    uart_get_buffered_data_len(UART_NUM_1, &len);
    return len == 0;
}

static int cb_outbound_full(void)   /* 预留，当前未调用 */
{
    return 0;
}

/* ---- 2. 创建发送端并注册回调 ---- */
xmodem_handle_t xm = xmodem_transmit_create(XMODEM_TYPE_128, image_size);
xmodem_transmitter_set_callback_write(xm, cb_write);
xmodem_transmitter_set_callback_read(xm, cb_read);
xmodem_transmitter_set_callback_get_buffer(xm, cb_get_block);
xmodem_transmitter_set_callback_is_inbound_empty(xm, cb_inbound_empty);
xmodem_transmitter_set_callback_is_outbound_full(xm, cb_outbound_full);

/* ---- 3. 周期驱动直到终态 ---- */
while (1) {
    xmodem_transmit_process(xm, xTaskGetTickCount() * portTICK_PERIOD_MS);

    xmodem_transmit_status_t st = xmodem_transmit_state(xm);
    if (st == XMODEM_TRANSMIT_COMPLETE)       break;  /* 成功 */
    if (st == XMODEM_TRANSMIT_ABOUT_TRANSFER) break;  /* 失败，已发 CAN，须停止驱动 */

    vTaskDelay(pdMS_TO_TICKS(10));
}

/* ---- 4. 销毁 ---- */
xmodem_transmit_destory(xm);
```

## 超时与重试参数

定义于 [xmodem_transmitter.c](xmodem_transmitter.c)：

| 宏 | 值 | 说明 |
| --- | --- | --- |
| `TRANSFER_ACK_TIMEOUT` | 6000 ms | 数据包发出后等待 ACK/NACK |
| `TRANSFER_EOT_TIMEOUT` | 10000 ms | EOT 发出后等待 ACK |
| `WRITE_BLOCK_TIMEOUT` | 60000 ms | 等待握手字符 'C' / 单包持续写出失败的时限 |
| `WRITE_BLOCK_MAX_RETRIES` | 5 | 同一块最大重传次数（NACK、ACK 超时、取数失败共用计数） |

重试耗尽或 EOT 超时后进入 `ABOUT_TRANSFER`，此后**每次调用 process 都会发送 CAN**——应用检测到该状态后应停止驱动并销毁句柄。

## 在本工程中的应用（MCU OTA）

```mermaid
graph LR
    CLOUD[XIOT 云端] -->|HTTP 下载| FS[littlefs 缓存固件]
    FS -->|CRC32 校验| MOD[模组 xmodem 发送端]
    MOD -->|"UART1 · XMODEM-128（ACK/NACK 逐块确认）"| MCU[主控 MCU]
    MOD -->|进度 / 结果上报| CLOUD
```

完整链路：云端下发 MCU 固件 → [resource_download](../../main/xiot_cloud/resource_download.c) 下载到 littlefs → `joyinside_calculate_file_crc32` 校验 → UART 私有协议通知 MCU 开始升级（大小/版本/CRC32/MD5）→ `uart_enter_xmodem_mode()` 切换串口模式并调用 `xmodem_start()` 创建发送端任务 → 传输完成后经 `cloud_ota_state_report()` 上报云端并复位。

集成实现见 [main/uart_protocol/xmodem_ota.c](../../main/uart_protocol/xmodem_ota.c)（含进度上报与资源清理）。

## 注意事项

- 组件只支持 CRC 模式：接收端必须以 `'C'`（0x43）启动握手，不支持校验和模式
- 状态机恒按整块发送，**末块补齐（0xFF）由 get_block 回调负责**，组件不做截断
- 块序号从 1 开始，到 0xFF 后回绕到 1（按协议跳过 0）
- `xmodem_demo.c` 基于早期无句柄 API，未参与编译，请勿直接照抄
