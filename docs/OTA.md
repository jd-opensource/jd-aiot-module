# 模组 OTA（main/ota）实现与使用说明

> [English](en/OTA.md) | 简体中文

本文描述模组（ESP32-S3）**自身固件**的 OTA 升级实现，内容以 [`main/ota/ota.h`](../main/ota/ota.h)、[`main/ota/ota.c`](../main/ota/ota.c) 为准，并涉及 [`main/xiot_cloud/ota_message.c`](../main/xiot_cloud/ota_message.c)（XIoT 事件上报）与 [`main/uart_protocol/xmodem_ota.c`](../main/uart_protocol/xmodem_ota.c)（MCU 透传升级）。

> **历史说明**：v1.7.19 中 `components/joyinside_ota/` 已被删除，OTA 逻辑全部位于 `main/ota/`。若在其他文档或旧版本中看到 `joyinside_ota`，以本文为准。

---

## 1. 模块概览

### 1.1 文件构成

| 文件 | 作用 |
|------|------|
| `main/ota/ota.h` | 状态枚举、结果码、升级类型枚举、回调签名与公开 API 声明 |
| `main/ota/ota.c` | OTA 任务实现：HTTP 下载、`esp_ota_*` 写分区、MD5 校验、进度回调、重启 |
| `main/xiot_cloud/ota_message.c` | 把 OTA 状态转换成 XIoT 事件上报云端（`cloud_ota_state_report()`） |
| `main/xiot_cloud/cloud.c` | 云端 OTA action 入口 `_action_out()`：校验参数、判重、分发到模组 OTA 或 MCU OTA |
| `main/uart_protocol/xmodem_ota.c` | MCU 透传升级（与本文共用 `cloud_ota_state_report()` 与 `ota_active_type_t` 互斥标记） |

`main/CMakeLists.txt` 以 `"ota/ota.c"` 编译该模块，并把 `./ota/` 加入头文件搜索路径；HTTP 下载依赖 `components/xcp_client` 提供的 `hal_http_download()`。

### 1.2 能力清单

- 按 URL 下载整包固件，边下边 `esp_ota_write()` 写入升级分区。
- 首片数据到手后以 HTTP `Content-Length` 作为固件总长，计算百分比进度。
- 下载中断按已写偏移断点续传（`Range`/`Content-Range`），最多重试 3 次、间隔 4 秒。
- 可选 MD5 校验（传入 32 位十六进制串时启用），下载过程中增量计算。
- 成功后 `esp_ota_set_boot_partition()` 切换启动分区并重启；失败则放弃写入并重启回旧固件。
- 通过回调把进度/结果交给上层，由 `ota_message.c` 转成 XIoT 事件。

---

## 2. 枚举定义

### 2.1 OTA 状态（`ota_state`）

```c
enum {
    OTA_STATE_INIT = 0,
    OTA_STATE_IN_PROGRESS,
    OTA_STATE_SUCCESS,
    OTA_STATE_FAIL,
};
```

| 状态 | 值 | 是否由 `ota.c` 回调 | 说明 |
|------|-----|--------------------|------|
| `OTA_STATE_INIT` | 0 | 否 | 定义保留，当前实现不回调该状态 |
| `OTA_STATE_IN_PROGRESS` | 1 | 是 | 下载中，`percent` 为 0~99 |
| `OTA_STATE_SUCCESS` | 2 | 是 | 校验通过且已切换启动分区，`percent` 固定 100 |
| `OTA_STATE_FAIL` | 3 | 是 | 失败，`result` 给出原因码，`percent` 为最后一次上报值 |

### 2.2 结果码（`result`，仅 `OTA_STATE_FAIL` 时有效）

```c
enum {
    OTA_STATE_RESULT_SUCCESS = 0,
    OTA_STATE_RESULT_DOWNLOAD_FAILED,
    OTA_STATE_RESULT_VERFICATION_FAILED,
    OTA_STATE_RESULT_UPDATE_FAILED,
    OTA_STATE_RESULT_WRONG_DID,
    OTA_STATE_RESULT_WRITE_FLASH_FAILED,
    OTA_STATE_RESULT_VERSOIN_VERFICATION_FAILED,
    OTA_STATE_RESULT_DUPLICATE_KEY = 16,
    OTA_STATE_RESULT_RECORD_TIMEOUT,
    OTA_STATE_RESULT_INVAILD_PARAMS = 241,
};
```

| 结果码 | 值 | `ota.c` 是否产生 | 触发条件 |
|--------|-----|-----------------|----------|
| `OTA_STATE_RESULT_SUCCESS` | 0 | 否 | 成功时 `result` 固定传 0 |
| `OTA_STATE_RESULT_DOWNLOAD_FAILED` | 1 | 是 | `hal_http_download()` 重试后仍失败，或 `esp_ota_write()` 失败（`_err` 置 1） |
| `OTA_STATE_RESULT_VERFICATION_FAILED` | 2 | 是 | MD5 与云端下发值不一致 |
| `OTA_STATE_RESULT_UPDATE_FAILED` | 3 | 否 | 定义保留 |
| `OTA_STATE_RESULT_WRONG_DID` | 4 | 否 | 定义保留（did 校验在 `cloud.c` 完成） |
| `OTA_STATE_RESULT_WRITE_FLASH_FAILED` | 5 | 是 | `esp_ota_end()` 或 `esp_ota_set_boot_partition()` 返回错误 |
| `OTA_STATE_RESULT_VERSOIN_VERFICATION_FAILED` | 6 | 是 | `ota_start()` 收到的 URL 为 `NULL` |
| `OTA_STATE_RESULT_DUPLICATE_KEY` | 16 | 否 | 定义保留 |
| `OTA_STATE_RESULT_RECORD_TIMEOUT` | 17 | 否 | 定义保留 |
| `OTA_STATE_RESULT_INVAILD_PARAMS` | 241 | 否 | 定义保留 |

> 枚举名中的 `VERFICATION`、`VERSOIN`、`INVAILD` 拼写与头文件一致，引用时不要自行修正。

### 2.3 升级类型（`ota_type_t`）

```c
typedef enum {
    OTA_TYPE_NONE = 0,
    OTA_TYPE_MODULE,
    OTA_TYPE_MCU,
} ota_type_t;
```

该枚举只表示"当前正在升级谁"，由 `ota_active_type_set()` 维护，作为模组升级与 MCU 升级之间的互斥标记，不影响 `ota.c` 的下载行为。

---

## 3. 公开 API

以下签名与 `main/ota/ota.h` 逐字一致：

```c
typedef void (*ota_cb_t)(void *usr_data, int ota_state, int result, int percent);

void ota_start(const char *url, ota_cb_t cb, char *md5, void *usr_data);

ota_type_t ota_active_type_get(void);
void ota_active_type_set(ota_type_t type);

void *ota_thread_handle_get(void);
```

### 3.1 `ota_start()`

| 项目 | 说明 |
|------|------|
| 作用 | 启动一次模组 OTA，创建独立任务执行下载与写分区 |
| 参数 `url` | 固件下载地址，内部 `strdup` 保存；传 `NULL` 会直接进入失败分支（结果码 6） |
| 参数 `cb` | 状态回调，见 3.4；若传 `NULL` 而任务内触发回调会空指针崩溃，务必传入 |
| 参数 `md5` | 32 位十六进制 MD5 字符串；`NULL` 或长度不等于 32 时跳过校验并打印 `Invalid MD5 format, skipping verification` |
| 参数 `usr_data` | 原样透传给回调 |
| 返回 | 无返回值（`void`） |
| 单实例约束 | `_ota_thread` 非空时再次调用会**直接返回**，不会报错 |

任务创建参数（`ota.c`）：任务名 `"ota"`、栈 4 KB、优先级 **14**、`tskNO_AFFINITY`、栈内存 `MALLOC_CAP_INTERNAL`。

### 3.2 `ota_active_type_get()` / `ota_active_type_set()`

读写全局变量 `_g_ota_action_type`（初值 `OTA_TYPE_NONE`），无锁、无任务保护。`cloud.c` 用它做并发互斥判断，`ota_message.c` 在成功/失败上报时复位为 `OTA_TYPE_NONE`，`protocol.c` 在 MCU 升级协商时置为 `OTA_TYPE_MCU`。

### 3.3 `ota_thread_handle_get()`

返回 OTA 任务的 `TaskHandle_t`（`void *`）。当前代码树内没有调用点，仅供外部调试/监控使用。

### 3.4 回调约定

```c
typedef void (*ota_cb_t)(void *usr_data, int ota_state, int result, int percent);
```

| 参数 | 含义 |
|------|------|
| `usr_data` | `ota_start()` 传入的指针 |
| `ota_state` | `OTA_STATE_IN_PROGRESS` / `OTA_STATE_SUCCESS` / `OTA_STATE_FAIL` |
| `result` | 失败原因码；`IN_PROGRESS` 与 `SUCCESS` 时恒为 0 |
| `percent` | `IN_PROGRESS`：0~99；`SUCCESS`：100；`FAIL`：最后一次进度值 |

进度回调规则：`_download_size * 100 / _img_size` 的整数结果与上次上报值相差 **≥ 5** 才回调一次；计算值达到 100 时按 **99** 上报，100 只出现在 `OTA_STATE_SUCCESS`。

---

## 4. HTTP 下载流程

### 4.1 执行顺序

```text
ota_start(url, cb, md5, usr_data)
    ├── _ota_thread 非空 → 直接返回
    ├── strdup(url)、strdup(md5)（仅 32 位）、重置 _err/_img_size/_download_size/_percent
    └── 创建 "ota" 任务（4KB / 优先级 14 / 内部 RAM）
            └── ota_thread()
                ├── part = esp_ota_get_next_update_partition(NULL)   // assert 非 NULL
                ├── esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &handle)  // assert 成功
                ├── hal_http_download(url, 0, -1, -1, ota_recv_cb, handle)
                │     └── ota_recv_cb()：首片取 content_length → esp_ota_write → md5_update → 进度
                ├── 下载失败：最多 3 次重试（间隔 4000 ms，
                │     hal_http_download(url, 0, _download_size, _img_size, ...)）
                ├── 失败/写 flash 出错 → esp_ota_abort(handle) → result=1
                ├── 成功 → verify_md5_checksum()
                │     ├── 不一致 → esp_ota_abort(handle) → result=2
                │     └── 一致/跳过 → esp_ota_end(handle) → esp_ota_set_boot_partition(part)
                └── ret==0 → cb(SUCCESS, 0, 100) / 否则 cb(FAIL, result, _percent)
                      → vTaskDelay(3000) → board_enable(false) → esp_restart()
```

### 4.2 接收回调 `ota_recv_cb()`

- 首个回调（`_img_size == 0`）时把 `content_length` 记为整包大小，并清零 `_download_size`、`_percent`；若 `_expected_md5` 已就绪，此时 `mbedtls_md5_init()` + `mbedtls_md5_starts()`。
- 每片数据调用 `esp_ota_write(handle, buf, len)`，失败打印 `esp_ota_write offset(%d) len(%d) fail`、置 `_err = 1` 并返回 `-1` 终止下载（后续重试条件 `!_err` 不再满足）。
- 启用 MD5 时同步 `mbedtls_md5_update()`；`_download_size` 累加后按 5% 粒度回调进度。

### 4.3 重试与断点续传

```c
int retry_cnt = 0;
while (!_err && (ret != 0) && (_img_size > 0) && (_download_size < _img_size)) {
    ++ retry_cnt;
    if (retry_cnt >= 4) break;
    vTaskDelay(pdMS_TO_TICKS(4000));
    ret = hal_http_download(_url, 0, _download_size, _img_size, ota_recv_cb, (void *)handle);
}
```

- 首次请求不带偏移（`offset = -1`），重试时以 `_download_size` 作为起始偏移、`_img_size` 作为期望总长。
- `hal_http_download()` 在 `offset >= 0` 时要求响应头含 `Content-Range` 且起始值等于请求偏移，并要求 `Content-Length + offset == size`，否则直接返回失败。
- `retry_cnt` 达到 4 时退出循环，即**最多 3 次重试**（共 4 次下载尝试）。
- 整包已下满（`_download_size >= _img_size`）时不再重试。
- 若首次请求就失败（尚未收到任何数据、`_img_size` 仍为 0），重试条件不成立，**不会重试**，直接按下载失败处理。

### 4.4 MD5 校验

- 在 `ota_start()` 中判断：`md5` 非空且 `strlen(md5) == 32` 才 `strdup` 为 `_expected_md5`，否则打印 `Invalid MD5 format, skipping verification` 并跳过。
- 校验函数 `verify_md5_checksum()`：未初始化或没有期望值时打印 `MD5 verification skipped (no expected MD5)` 并返回 0（视为通过）；否则 `mbedtls_md5_finish()` 后转小写十六进制串，与期望值做 `strcasecmp()`（大小写不敏感）。
- 日志会同时打印 `Expected MD5` 与 `Calculated MD5`；不一致时 `MD5 verification failed` 并返回 -1，流程走 `esp_ota_abort()` + 结果码 2。

---

## 5. A/B 分区与切换

### 5.1 分区表

`partitions.csv`（`CONFIG_PARTITION_TABLE_CUSTOM=y`，`CONFIG_PARTITION_TABLE_FILENAME="partitions.csv"`，表偏移 `0x8000`）：

| 名称 | 类型 / 子类型 | 偏移 | 大小 |
|------|--------------|------|------|
| `nvs` | data / nvs | `0x9000` | 80 KB |
| `otadata` | data / ota | `0x1d000` | 8 KB |
| `phy_init` | data / phy | `0x1f000` | 4 KB |
| `ota_0` | app / ota_0 | `0x20000` | 4 MB |
| `ota_1` | app / ota_1 | `0x420000` | 4 MB |
| `voice` | data / spiffs | 自动 | 3 MB |
| `model` | data / spiffs | 自动 | 3 MB |
| `mcu` | data / spiffs | 自动 | 1 MB |

16 MB Flash 上 `ota_0`/`ota_1` 各 4 MB，互为 A/B 槽；`otadata` 记录当前启动槽与 OTA 序号。

### 5.2 使用到的 `esp_ota_*` 接口

| 接口 | 调用位置 | 作用 |
|------|----------|------|
| `esp_ota_get_next_update_partition(NULL)` | `ota_thread()` 入口 | 取"下一个可写"分区（当前启动槽的另一半），返回 `NULL` 时 `assert` 触发 |
| `esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &handle)` | `ota_thread()` | 初始化目标分区并建立写句柄；`OTA_WITH_SEQUENTIAL_WRITES` 表示边写边按扇区顺序擦除（不预先擦整片），返回错误时 `assert` 触发 |
| `esp_ota_write(handle, buf, len)` | `ota_recv_cb()` | 每片数据写入 flash；失败置 `_err` 并中断下载，最终结果码 1 |
| `esp_ota_end(handle)` | 校验通过后 | 结束写入并校验镜像；失败 → 结果码 5 |
| `esp_ota_set_boot_partition(part)` | `esp_ota_end()` 成功之后 | 更新 `otadata`，下次启动进入新分区；失败 → 结果码 5 |
| `esp_ota_abort(handle)` | 下载失败 / MD5 失败 | 中止本次写入，目标分区内容作废，`otadata` 不变 |

要点：

1. **只有"下载完成 + MD5 通过 + `esp_ota_end()` 成功 + `esp_ota_set_boot_partition()` 成功"四条同时满足才算成功**，此时回调 100% 并重启进新固件。
2. `esp_ota_begin()` 之前没有任何空间/版本预检，镜像是否适配分区只由 `esp_ota_end()` 判断。
3. 写入采用顺序写（`OTA_WITH_SEQUENTIAL_WRITES`），不支持回退到已写偏移重新覆盖。
4. `ota_0`/`ota_1` 均为 4 MB。代码不做写入前尺寸预检：固件超过分区容量时，通常在 `esp_ota_write()` 阶段报错（结果码 1），也可能在 `esp_ota_end()` 被拒（结果码 5），两者都会放弃本次升级并重启回旧固件。

---

## 6. 进度与事件上报（XIoT 对接）

### 6.1 上报入口

`main/xiot_cloud/ota_message.c` 的 `cloud_ota_state_report()` 就是 `ota_start()` 的回调实现：

```c
void cloud_ota_state_report(void *usr_dat, int ota_state, int result, int percent);
```

- 固定构造两个参数：`args[0]` 为 `SRV_OTA_PROP_DID_ID`（字符串，`did_get()`，为空时用占位串 `"@@@@@@@@"`），`args[1]` 为随状态变化的结果字段。
- 事件消息由 `xiot_event_occurred_message_create(id, did_get(), SRV_OTA_ID, eiid, args, 2)` 生成，`xcp_client_send()` 发出，随后 `cJSON_Delete()`。
- `usr_dat` 当前未使用，调用方均传 `NULL`。

### 6.2 状态到事件的映射

| `ota_state` | `eiid` | 携带属性 | 值来源 |
|-------------|--------|----------|--------|
| `OTA_STATE_IN_PROGRESS (1)` | `SRV_OTA_EVT_UPDATE_PROGRESS_ID (3)` | `SRV_OTA_PROP_PROGRESS_ID (2)`，u8 | `percent` |
| `OTA_STATE_SUCCESS (2)` | `SRV_OTA_EVT_UPDATE_SUCCESS_ID (1)` | `SRV_OTA_PROP_FIRE_VERSION_ID (5)`，string | `g_ota_firm_ver`（由 `ac_check_ota()` 保存的目标版本；当前流程无调用点，实际可能为 `NULL`，见 8.1） |
| `OTA_STATE_FAIL (3)` | `SRV_OTA_EVT_UPDATE_FIALED_ID (2)` | `SRV_OTA_PROP_CODE_ID (8)`，u8 | `result` |
| 其它 | 不上报 | — | `default: return` |

`OTA_STATE_FAIL` 与 `OTA_STATE_SUCCESS` 上报前会执行 `ota_active_type_set(OTA_TYPE_NONE)`，释放互斥标记。

### 6.3 物模型 ID（`main/xiot_cloud/object_model.h`）

| 名称 | 值 | 说明 |
|------|-----|------|
| `SRV_OTA_ID` | 5 | OTA 服务 siid |
| `SRV_OTA_ACT_UPDATE_FIRE_ID` | 1 | 升级动作 aiid（唯一动作） |
| `SRV_OTA_EVT_UPDATE_SUCCESS_ID` | 1 | 升级成功事件 |
| `SRV_OTA_EVT_UPDATE_FIALED_ID` | 2 | 升级失败事件（宏名原样拼写） |
| `SRV_OTA_EVT_UPDATE_PROGRESS_ID` | 3 | 升级进度事件 |
| `SRV_OTA_PROP_PROGRESS_ID` | 2 | 进度百分比 |
| `SRV_OTA_PROP_MD5_ID` | 3 | 固件 MD5 |
| `SRV_OTA_PROP_SHA256_ID` | 4 | 固件 SHA256 |
| `SRV_OTA_PROP_FIRE_VERSION_ID` | 5 | 目标固件版本 |
| `SRV_OTA_PROP_FIRE_URL_ID` | 6 | 固件下载地址 |
| `SRV_OTA_PROP_FIRE_INFO_ID` | 7 | 固件信息组合属性 |
| `SRV_OTA_PROP_CODE_ID` | 8 | 失败错误码 |
| `SRV_OTA_PROP_FIRE_TYPE_ID` | 9 | 固件类型字符串 |
| `SRV_OTA_PROP_FILE_SIZE_ID` | 10 | 固件字节数（int32） |
| `SRV_OTA_PROP_DID_ID` | 11 | 目标设备 did |

固件类型取值（`strcasecmp`，大小写不敏感）：`"Firmware"`（`SRV_OTA_POPR_FIRMWARE_TYPE_MODEL_STRING`）为模组固件，`"MCU-Firmware"`（`SRV_OTA_POPR_FIRMWARE_TYPE_MCU_STRING`）及其它取值为 MCU 固件。

---

## 7. 失败处理与回滚语义

### 7.1 处理路径

| 失败点 | 已写入数据 | `result` | 后续动作 |
|--------|-----------|----------|----------|
| URL 为空 | 已 `esp_ota_begin()` 但未写数据 | 6 | 未调用 `esp_ota_abort()`，直接 3 秒后重启 |
| 下载重试耗尽 / `esp_ota_write()` 失败 | 部分写入 | 1 | `esp_ota_abort()` → 3 秒后重启 |
| MD5 不一致 | 全量写入 | 2 | `esp_ota_abort()` → 3 秒后重启 |
| `esp_ota_end()` 失败 | 全量写入 | 5 | 不 `abort`，3 秒后重启 |
| `esp_ota_set_boot_partition()` 失败 | 全量写入且镜像有效 | 5 | 3 秒后重启 |

无论成功还是失败，都会执行 `vTaskDelay(pdMS_TO_TICKS(3000))` → `board_enable(false)` → `esp_restart()`。成功时重启进入新分区，失败时 `otadata` 未变更，仍从原分区启动旧固件。

### 7.2 没有 bootloader 级回滚

- `sdkconfig.defaults` 中 `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` 与 `CONFIG_APP_ROLLBACK_ENABLE` 均**未开启**，代码也未调用 `esp_ota_mark_app_valid_cancel_rollback()` / `esp_ota_mark_app_invalid_rollback_and_reboot()`。
- 因此新固件一旦被 `esp_ota_set_boot_partition()` 选中，若启动后崩溃或功能异常，**不会自动回滚**到旧分区：只能靠云端再次下发旧版本、或通过串口烧录恢复。
- 失败场景的"回滚"实际含义是：数据未提交（`otadata` 不变）→ 继续运行旧固件。

### 7.3 资源收尾

任务在成功/失败分支里直接 `esp_restart()`，因此 `ota.c` 末尾的 `free(_expected_md5)`、`mbedtls_md5_free()`、`free(_url)`、`_ota_thread = NULL`、`vTaskDeleteWithCaps(NULL)` 实际**执行不到**；设备靠重启回收这些资源。若后续改为不重启，需要自行补齐释放逻辑。

---

## 8. 实际调用点

`grep -rn "ota_" main/` 命中的业务调用点如下（`main/` 内除定义外的全部引用点）：

| 文件 | 函数 | 调用 |
|------|------|------|
| `main/xiot_cloud/cloud.c` | `_action_out()` | `ota_active_type_get()` 判重并生成拒绝描述；`ota_active_type_set(OTA_TYPE_MODULE)`；`ota_start(ota_param.url, cloud_ota_state_report, ota_param.md5, NULL)` |
| `main/xiot_cloud/ota_message.c` | `cloud_ota_state_report()` | 成功/失败时 `ota_active_type_set(OTA_TYPE_NONE)` |
| `main/xiot_cloud/ota_message.c` | `ac_check_ota()` | 解析版本/MD5/URL 的旧接口，**当前代码树内无调用点** |
| `main/uart_protocol/protocol.c` | `protocol_read_ota_start()` | `ota_active_type_set(OTA_TYPE_MCU)` |
| `main/uart_protocol/xmodem_ota.c` | `protocol_write_ota_start_rsp()` | 收到 `0x8801` 后仅记录日志并 `heap_caps_free(user_data)` |
| `main/uart_protocol/xmodem_ota.c` | `xmodem_file_transmit_thread()` | 进度 `IN_PROGRESS`、成功 `SUCCESS`、中止 `FAIL` + `WRITE_FLASH_FAILED` |
| `main/uart_protocol/xmodem_ota.c` | `xmodem_serial_net_xmodem_thread()` | 中止 `FAIL` + `WRITE_FLASH_FAILED`、进度、成功、失败（结束处重复上报） |
| `main/uart_protocol/xmodem_ota.c` | `xmodem_fireware_download_cb()` | 下载失败 `DOWNLOAD_FAILED` + 复位类型；CRC32 失败 `VERFICATION_FAILED` + 复位类型；成功后 `xmodem_ota_start_at_protocol(param)` |
| `main/ota/ota.c` | `ota_start()` / `ota_thread()` | 定义与实现；`ota_thread_handle_get()` 无调用点 |

### 8.1 云端触发链路（模组固件）

1. `_action_out()` 校验 `siid == SRV_OTA_ID`，取出 `SRV_OTA_PROP_FIRE_INFO_ID`（组合）与 `SRV_OTA_PROP_DID_ID`（字符串），任一缺失 `status = -1`。
2. `strcmp(v_did->s, did_get())` 不一致时返回描述 `"did not match"`。
3. `xiot_check_ota_message()` 解析组合属性到 `xiot_ota_param_t`，失败返回描述 `"check ota message error"`。
4. `strcasecmp(ota_param.type, "Firmware") == 0` 判定为模组固件；否则按 MCU 固件分支处理。
5. 互斥检查 `ota_active_type_get() != OTA_TYPE_NONE` 时拒绝，描述分别为 `"模组OTA中，请稍后..."` / `"MCU OTA中，请稍后..."`。
6. 置 `ota_active_type_set(OTA_TYPE_MODULE)` 后调用 `ota_start(ota_param.url, cloud_ota_state_report, ota_param.md5, NULL)`。

`cloud_ota_state_report` 的成功事件使用文件内静态变量 `g_ota_firm_ver` 作为版本号，该变量只在 `ac_check_ota()` 中 `strdup` 写入；而当前 action 流程改用 `xiot_check_ota_message()` 解析参数，`ac_check_ota()` 在代码树内**没有任何调用点**，因此成功事件里的版本号字段实际为 `NULL`（该缺陷只影响上报内容，不影响升级本身）。

---

## 9. 配置项

### 9.1 Kconfig

当前树中**没有针对模组 OTA 的专用 Kconfig 选项**。与升级相关的编译期配置仅有：

| 配置 | 位置 | 与 OTA 的关系 |
|------|------|--------------|
| `CONFIG_PARTITION_TABLE_CUSTOM` / `CONFIG_PARTITION_TABLE_FILENAME` / `CONFIG_PARTITION_TABLE_OFFSET` | `sdkconfig.defaults` | 决定是否使用自定义 A/B 分区表（`partitions.csv`、偏移 `0x8000`） |
| `CONFIG_PARTITION_TABLE_MD5` | `sdkconfig.defaults` | 分区表带 MD5 校验 |
| `CONFIG_JOYINSIDE_UART_BAUDRATE` | `main/Kconfig.projbuild` | 只影响 MCU 透传升级的串口速率（默认 `"115200"`），与模组自身 OTA 无关 |
| `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` / `CONFIG_APP_ROLLBACK_ENABLE` | `sdkconfig.defaults`（均未开启） | 关闭即无启动回滚，见 7.2 |

`CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP` 等 `esp_https_ota` 相关选项不参与本模块——`ota.c` 走的是 `hal_http_download()`（`components/xcp_client/thirdparty/socket/hal_http.c`），不是 `esp_https_ota`。

### 9.2 分区与 Flash 前提

- 16 MB Flash，`ota_0` / `ota_1` 各 4 MB，`otadata` 8 KB；缺少 `otadata` 或任一 app 槽时 `esp_ota_get_next_update_partition()` 返回 `NULL`，`assert` 直接触发。
- `mcu`（1 MB SPIFFS）仅供 MCU 透传升级缓存固件，模组 OTA 不使用。

---

## 10. 与 `MCU_OTA.md` 的分工

| 维度 | 模组 OTA（本文） | MCU 透传升级（[MCU_OTA.md](MCU_OTA.md)） |
|------|------------------|------------------------------------------|
| 升级对象 | ESP32-S3 自身固件 | 外接 MCU 固件 |
| 云端触发 | OTA action，`type == "Firmware"` | OTA action，`type != "Firmware"` |
| 数据通路 | HTTP → `esp_ota_write()` → flash 分区 | HTTP → UART（XModem）→ MCU flash |
| 核心实现 | `main/ota/ota.c` | `main/uart_protocol/xmodem_ota.c` + `components/xmodem/*` |
| 开始标志 | `ota_start()` | 模组发 `0x0801`，MCU 回 `0x8801`，MCU 主动发 `0x0802` |
| 校验 | MD5（`mbedtls`），失败即中止 | 小包 CRC32 + 大包边下边算 MD5；大包 MD5 不匹配不改变成功判定 |
| 结束动作 | `esp_ota_set_boot_partition()` + 重启 | 恢复 AT 模式，10 秒后触发属性全量上报，不重启模组 |
| 结果上报 | 同一个 `cloud_ota_state_report()` | 同一个 `cloud_ota_state_report()` |
| 互斥标记 | `OTA_TYPE_MODULE` | `OTA_TYPE_MCU`（在 `protocol_read_ota_start()` 收到 `0x0802` 时才置位） |

注意：MCU 升级路径**不经过** `ota.c`，两者只是共用 `ota.h` 里的类型枚举、结果码与上报函数。由于 MCU 侧的 `OTA_TYPE_MCU` 要等到 `0x0802` 才置位，在"云端已下发 → 模组下载 → MCU 发 `0x0802`"这段窗口内，`ota_active_type_get()` 仍返回 `OTA_TYPE_NONE`，理论上可被第二个 OTA action 插入。该行为在 `cloud.c` / `protocol.c` 中以现状为准，如需强互斥需另行加锁。

---

## 11. 注意事项

1. **单实例**：`_ota_thread` 非空时 `ota_start()` 静默返回；调用方应先判 `ota_active_type_get()`。
2. **必须传回调**：`ota_start()` 不校验 `cb`，任务内直接调用 `_ota_cb(...)`。
3. **进度上限**：下载进度只报到 99%，100% 仅出现在成功回调。
4. **MD5 可选**：不传或长度不是 32 时静默跳过校验，量产环境建议强制下发。
5. **重启是唯一收尾**：成功/失败都 3 秒后重启，回调里不要做耗时操作或依赖后续清理代码。
6. **assert 风险**：无可用 OTA 分区（`esp_ota_get_next_update_partition()` 返回 `NULL`）或 `esp_ota_begin()` 返回错误（如分区擦除失败、分区表异常）时，`assert(part != NULL)` / `assert(err == ESP_OK)` 会直接触发，release 构建同样生效。
7. **URL 为空的分支**：`ota_begin()` 已执行却未 `abort`，仅靠重启恢复。
8. **无回滚**：见 7.2，务必在灰度/试点设备上验证新固件。

---

## 相关文档

- [MCU 固件升级说明](MCU_OTA.md) — UART + XModem 透传升级
- [UART 协议规范](uart-protocol.md) — AT 帧格式与命令字
- [Main 应用层 API](main.md) — `ota` / `xiot_cloud` / `uart_protocol` 模块接口
- [快速开始](quick-start.md) — 构建、烧录与串口
- [构建与发布](build-and-release.md) — 分区表与固件产物

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
