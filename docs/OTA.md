# JoyInside OTA 模块使用指南

> 本文档基于 `components/joyinside_ota/` 目录下的源码编写，介绍 OTA（固件升级）模块的接口含义及使用方法。

---

## 一、模块总览

`components/joyinside_ota/` 是 JoyInside 项目的固件 OTA 升级模块，基于 HTTP 下载 + `esp_ota` 双分区写入实现，支持：

- 通过 URL 下载固件并写入 OTA 分区
- 下载断点续传（最多重试 3 次，间隔 4 秒）
- MD5 校验（可选，传入 32 位十六进制 MD5 时启用）
- 升级进度回调（每 5% 上报一次）
- 升级成功 / 失败后自动重启
- 模组 OTA 与 MCU OTA 类型标记（供业务层区分升级对象）

目录下共有 3 个文件：

| 文件 | 作用 |
|------|------|
| `ota.h` | 接口声明（状态枚举、结果码、类型枚举、回调签名） |
| `ota.c` | OTA 实现（下载任务、flash 写入、MD5 校验、进度回调） |
| `CMakeLists.txt` | 组件构建配置 |

---

## 二、状态与结果码

### 2.1 OTA 状态（`ota_state`）

```c
enum {
    OTA_STATE_INIT = 0,       // 初始化
    OTA_STATE_IN_PROGRESS,     // 升级中
    OTA_STATE_SUCCESS,         // 升级成功
    OTA_STATE_FAIL,           // 升级失败
};
```

### 2.2 OTA 结果码（`result`，仅失败时有效）

```c
enum {
    OTA_STATE_RESULT_SUCCESS = 0,                    // 成功
    OTA_STATE_RESULT_DOWNLOAD_FAILED,               // 下载失败
    OTA_STATE_RESULT_VERFICATION_FAILED,            // MD5 校验失败
    OTA_STATE_RESULT_UPDATE_FAILED,                  // 升级失败
    OTA_STATE_RESULT_WRONG_DID,                     // 设备 ID 错误
    OTA_STATE_RESULT_WRITE_FLASH_FAILED,            // 写 flash 失败
    OTA_STATE_RESULT_VERSOIN_VERFICATION_FAILED,    // 版本校验失败（URL 为空）
    OTA_STATE_RESULT_DUPLICATE_KEY = 16,            // 重复升级请求
    OTA_STATE_RESULT_RECORD_TIMEOUT,                // 记录超时
    OTA_STATE_RESULT_INVAILD_PARAMS = 241,          // 参数无效
};
```

### 2.3 OTA 类型

```c
typedef enum {
    OTA_TYPE_NONE = 0,    // 无升级任务
    OTA_TYPE_MODULE,      // 模组（ESP32-S3）OTA
    OTA_TYPE_MCU,        // MCU OTA
} ota_type_t;
```

---

## 三、对外 API

### 3.1 接口列表

| 函数 | 说明 |
|------|------|
| `ota_start(url, cb, md5, usr_data)` | 启动 OTA 升级（创建独立任务执行） |
| `ota_active_type_get()` | 获取当前升级类型 |
| `ota_active_type_set(type)` | 设置当前升级类型 |

### 3.2 升级回调签名

```c
typedef void (*ota_cb_t)(void *usr_data, int ota_state, int result, int percent);
```

| 参数 | 说明 |
|------|------|
| `usr_data` | `ota_start()` 传入的用户数据指针 |
| `ota_state` | 当前状态（`OTA_STATE_IN_PROGRESS` / `OTA_STATE_SUCCESS` / `OTA_STATE_FAIL`） |
| `result` | 失败原因码（仅 `OTA_STATE_FAIL` 时有效，其余为 0） |
| `percent` | 下载进度（0~99，成功回调时为 100） |

> 进度上报规则：每完成 5% 上报一次 `OTA_STATE_IN_PROGRESS`，最大上报 99%；下载全部完成后回调 `OTA_STATE_SUCCESS`（percent=100）。

---

## 四、使用方法

### 4.1 基本用法

```c
// 1. 实现升级回调
static void my_ota_cb(void *usr_data, int ota_state, int result, int percent)
{
    switch (ota_state) {
    case OTA_STATE_IN_PROGRESS:
        printf("OTA 下载中: %d%%\n", percent);
        break;
    case OTA_STATE_SUCCESS:
        printf("OTA 成功，设备即将重启\n");
        break;
    case OTA_STATE_FAIL:
        printf("OTA 失败，result = %d\n", result);
        break;
    }
}

// 2. 启动 OTA（带 MD5 校验）
ota_start("https://ota.example.com/firmware_v1.2.0.bin",
          my_ota_cb,
          "d41d8cd98f00b204e9800998ecf8427e",   // 32 位 MD5，传 NULL 跳过校验
          NULL);
```

### 4.2 无 MD5 校验

```c
// md5 传 NULL 或非 32 位字符串时跳过校验
ota_start("https://ota.example.com/firmware.bin", my_ota_cb, NULL, NULL);
```

### 4.3 升级类型标记

```c
// 模组 OTA 前设置类型，供其他业务（如云端查询）区分
ota_active_type_set(OTA_TYPE_MODULE);
ota_start(url, cb, md5, NULL);

// 升级结束后复位
ota_active_type_set(OTA_TYPE_NONE);

// 查询当前升级类型
ota_type_t type = ota_active_type_get();
if (type != OTA_TYPE_NONE) {
    // 升级进行中，拒绝新的升级请求
}
```

---

## 五、内部执行流程

`ota_start()` 调用后，模块创建独立的 `ota` 任务（4KB 栈，内部 RAM，优先级 4）执行升级：

```
ota_start(url, cb, md5, usr_data)
    ├── 复制 url / md5（strdup）
    └── 创建 ota 任务
            └── ota_thread:
                ├── 获取下一个 OTA 分区（esp_ota_get_next_update_partition）
                ├── esp_ota_begin（OTA_WITH_SEQUENTIAL_WRITES 顺序写模式）
                ├── hal_http_download 下载固件
                │     └── ota_recv_cb（每片数据）:
                │           ├── esp_ota_write 写入 flash
                │           ├── mbedtls_md5_update 更新校验值
                │           └── 每 5% 回调 OTA_STATE_IN_PROGRESS
                ├── 下载失败 → 断点续传重试（最多 3 次，间隔 4 秒）
                ├── 下载完成 → verify_md5_checksum 校验 MD5
                ├── 校验通过 → esp_ota_end + esp_ota_set_boot_partition 切换分区
                └── 回调 SUCCESS / FAIL → 延时 3 秒 → esp_restart 重启
```

**关键点**：

1. **分区切换**：升级成功后调用 `esp_ota_set_boot_partition()` 将启动分区指向新固件，重启后运行新版本。
2. **断点续传**：下载中断时从 `_download_size` 偏移继续下载（HTTP Range 请求），最多重试 3 次。
3. **失败也重启**：无论成功或失败，回调后延时 3 秒都会 `esp_restart()` 重启设备（失败时仍运行旧分区固件）。
4. **MD5 增量计算**：下载过程中边写 flash 边计算 MD5，下载完成后一次性比对，不占用额外内存缓存固件。

---

## 六、项目中的实际调用

### 6.1 模组 OTA（云端触发）

`main/xiot_cloud/cloud.c` 中，收到云端 OTA 命令后启动模组升级：

```c
if (ota_active_type_get() != OTA_TYPE_NONE) {
    result[i].description = (ota_active_type_get() == OTA_TYPE_MODULE)
        ? "模组OTA中，请稍后..." : "MCU OTA中，请稍后...";
} else {
    ota_active_type_set(OTA_TYPE_MODULE);
    ota_start(ota_param.url, cloud_ota_state_report, ota_param.md5, NULL);
}
```

### 6.2 MCU OTA（UART 触发）

`main/uart_protocol/protocol.c` 中，收到 MCU 的 OTA 启动命令后设置类型标记：

```c
ota_active_type_set(OTA_TYPE_MCU);
// 通过 xmodem 协议将固件转发给 MCU
xmodem_ota_start_at_protocol(param);
```

---

## 七、注意事项

1. **单实例限制**：同一时间只允许一个 OTA 任务（`_ota_thread` 非空时再次调用 `ota_start()` 会被忽略），启动前可通过 `ota_active_type_get() != OTA_TYPE_NONE` 判断。
2. **成功即重启**：`OTA_STATE_SUCCESS` 回调后 3 秒设备自动重启，回调中不要执行耗时操作或释放资源。
3. **失败也会重启**：`OTA_STATE_FAIL` 回调后同样 3 秒重启（运行旧固件），业务层若需重试需在重启后的初始化流程中处理。
4. **MD5 格式**：仅接受 32 位十六进制 MD5 字符串，其他格式会跳过校验并打印警告。
5. **进度精度**：进度按已下载字节数计算，每 5% 回调一次，最大 99%；`OTA_STATE_SUCCESS` 回调时 percent 固定为 100。
6. **栈内存**：OTA 任务使用内部 RAM（`MALLOC_CAP_INTERNAL`）分配 4KB 栈，确保升级期间内存充足。
7. **分区依赖**：依赖 `esp_ota_get_next_update_partition()` 返回的有效 OTA 分区，分区表需正确配置 ota_0 / ota_1 双分区。