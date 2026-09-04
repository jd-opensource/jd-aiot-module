# xcp_client

xcp_client 是一个面向嵌入式设备（ESP32-C3 等）的 IoT 接入客户端 SDK，用于通过 **XCP 协议**（WebSocket 承载的 XIOT JSON 协议）将设备安全接入物联网云平台。SDK 自带连接管理、断线重连、心跳保活、消息收发与协议编解码，业务代码只需实现少量回调即可完成接入。

## 功能特性

- **三种安全接入模式**（编译期通过 `XCP_CONNECT_MODE` 选择）
  - `XCP_KEY_PAIR_MODE`：Curve25519 密钥交换 + Ed25519 签名认证 + ChaCha20-Poly1305 会话加密
  - `XCP_TLS_PSK_MODE`：TLS-PSK 双向认证
  - `XCP_TLS_CRT_MODE`：TLS 证书（设备证书 + CA）双向认证（**默认**）
- **连接管理**：内置独立收发线程，自动重连（10s 间隔）、20s 心跳 Ping、连续 3 次丢包自动断链重连
- **XIOT 协议编解码**：属性读写（get/set-properties）、动作调用（invoke-actions）、事件上报（event-occurred）、属性变更上报、子设备管理（children-added/removed）、设备摘要、RPC、AccessKey、时间戳同步等消息的构造与解析
- **局域网配网**：内置 UDP 配网服务（端口 22991），响应 App 的 `discoveryReq` / `deviceSetup` 请求，回调 Wi-Fi SSID/密码
- **跨平台**：支持 ESP-IDF 组件方式接入和 Linux 下的独立 CMake 编译（含 demo 可执行程序）

## 目录结构

```
xcp_client/
├── CMakeLists.txt              # 顶层构建脚本（ESP-IDF / Linux 双分支）
├── src/
│   ├── xcp_client.{c,h}        # 客户端核心：连接线程、重连、心跳、收发 API（业务主要使用这一层）
│   ├── xcp_transport.{c,h}     # 传输层：WebSocket + TLS/密钥对握手与加解密
│   ├── xcp_verify_default.{c,h}# 密钥对模式（XCP_KEY_PAIR_MODE）的认证消息构造与校验
│   ├── xcp_cert_request.{c,h}  # 证书模式（XCP_TLS_CRT_MODE）的设备证书申请（HTTP 请求 + 响应解析）
│   ├── xiot_protocol.{c,h}     # XIOT JSON 协议消息的构造与解析
│   ├── netconfig.{c,h}         # 局域网 UDP 配网服务
│   └── xcp_demo.{c,h}          # Linux 平台使用示例（含测试服务器地址、设备标识等宏定义）
└── thirdparty/
    ├── socket/                 # HAL：TCP/TLS/UDP/HTTP/WebSocket、URL 解析、日志
    ├── mbedtls/                # TLS 与密码学基础库
    ├── cJSON/                  # JSON 解析
    ├── ed25519/                # Ed25519 签名
    └── curve25519/             # Curve25519 密钥交换
```

## 接入方式

### 方式一：ESP-IDF 组件（推荐用于 ESP32）

将本目录放入工程 `components/` 下（即当前布局），工程会自动注册为 IDF 组件：

```cmake
idf_component_register( ... REQUIRES xcp_client )
```

依赖组件：`pthread`、`json`、`mbedtls`（已在组件内声明）。

### 方式二：Linux 独立编译（含 demo）

```bash
cd components/xcp_client
mkdir build && cd build
cmake .. && make        # 生成静态库 libxcp.a 和示例程序 xcp_demo
```

## 快速开始

四步接入：**创建客户端 → 配置服务器地址 → 注册回调 → 启动**。完整示例见 [src/xcp_demo.c](src/xcp_demo.c)。

```c
#include "xcp_client.h"

static void connect_cb(void *param, int is_connect)
{
    printf("cloud %s\n", is_connect ? "connected" : "disconnected");
}

static void msg_cb(void *ctx, xiot_cloud_msg_t *msg, void *param)
{
    switch (msg->type) {
    /* 云端下发：写属性 —— 校验后执行并必须回 result */
    case XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP: {
        xiot_query_write_prop_params_t *wp = &msg->write_prop;
        xiot_prop_result_t *result = calloc(wp->prop_cnt, sizeof(xiot_prop_result_t));
        for (int i = 0; i < wp->prop_cnt; i++) {
            /* wp->vals[i] 为云端期望写入的值，wp->info[i] 为 did.siid.piid */
            result[i].status = 0;            /* 0 成功，负数为错误码 */
            result[i].description = "OK";
        }
        cJSON *resp = xiot_property_write_result_iq_create(msg->id, wp->info, result, wp->prop_cnt);
        xcp_client_send(ctx, resp);
        cJSON_Delete(resp);
        free(result);
        break;
    }
    /* 云端下发：读属性 */
    case XIOT_MSG_TYPE_IQ_QUERY_READ_PROP: {
        xiot_query_read_prop_params_t *rp = &msg->read_prop;
        xiot_prop_result_t *result = calloc(rp->prop_cnt, sizeof(xiot_prop_result_t));
        for (int i = 0; i < rp->prop_cnt; i++) {
            result[i].status = -404;
            result[i].description = "no prop report";
        }
        cJSON *resp = xiot_property_read_result_iq_create(msg->id, rp->info, result, rp->prop_cnt);
        xcp_client_send(ctx, resp);
        cJSON_Delete(resp);
        free(result);
        break;
    }
    /* 云端下发：动作调用 */
    case XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS:
        /* 用 xiot_action_result_iq_create 构造结果并应答，参数同上 */
        break;
    default:
        break;
    }
}

int cloud_init(const char *did, const char *dev_type,
               const char *dev_cert, const char *dev_key)
{
    /* 1. 创建客户端（证书模式需传入设备证书与私钥） */
    void *client = xcp_client_new(did, dev_type, dev_cert, dev_key);
    if (!client)
        return -1;

    /* 2. 设置接入服务器地址（host:port[/did/dev_type]，可选端口参数） */
    xcp_client_set_url(client, "cert-xiot-device-accesspoint.jd.com:2000", 0);

    /* 3. 注册连接状态回调与消息回调 */
    xcp_client_register_notify(client, msg_cb, connect_cb, client);

    /* 4. 启动（内部创建线程：自动连接、心跳、断线重连） */
    return xcp_client_start(client);
}
```

主动上报属性变化：

```c
char id[XCP_PACKET_ID_LEN];
xcp_client_get_packet_id(client, id);           /* 生成消息 id，用于关联 query/result */

xiot_prop_info_t info = { .did = "00@10wBV", .siid = 2, .piid = 1 };
xiot_prop_val_t  val  = { .type = XIOT_PROPERTY_TYPE_INT32, .i = 26 };  /* 如：目标温度 */

cJSON *msg = xiot_property_change_message_create(id, &info, &val, 1);
xcp_client_send(client, msg);
cJSON_Delete(msg);
```

## 主要 API

| API | 说明 |
|---|---|
| `xcp_client_new(did, dev_type, dev_crt, dev_key)` | 创建客户端（`did` 设备唯一标识；证书模式下 `dev_crt`/`dev_key` 为 PEM 字符串，其他模式传 `NULL`） |
| `xcp_client_set_url(ctx, url, opt_port)` | 设置服务器地址，如 `"host:2000"` |
| `xcp_client_register_notify(ctx, msg_cb, connect_cb, param)` | 注册消息回调与连接状态回调 |
| `xcp_client_start(ctx)` / `xcp_client_stop(ctx)` | 启动 / 停止客户端（内部管理连接线程） |
| `xcp_client_send(ctx, cJSON*)` / `xcp_client_send_raw(ctx, buf, len)` | 发送协议消息（JSON）或原始数据 |
| `xcp_client_get_packet_id(ctx, id)` | 生成消息 id（`<时间戳>#<序号>`） |
| `xcp_client_is_connected(ctx)` | 查询连接状态 |
| `xcp_client_generate_accesskey(original, out, size)` | 由原始密钥生成 SHA-512 AccessKey |
| `xcp_client_delete(ctx)` | 销毁客户端并释放资源 |
| `xcp_mem_register(malloc_fn, free_fn)` | 注册自定义内存分配函数；库内所有内存操作改走注册的分配器，未注册时使用 libc 默认 malloc/free。须在任何客户端/消息创建之前调用 |

证书申请（证书模式）：`xcp_cert_request_dev_cert(cert_token, url, info)` 通过 HTTP 申请设备证书，`xcp_cert_request_info_dump(info)` 打印证书信息（debug 级别日志），详见下节。

## 设备证书申请（xcp_cert_request）

`xcp_cert_request.c` 为 **证书模式（`XCP_TLS_CRT_MODE`）** 提供设备证书的申请能力：在建立 XCP 连接之前，通过 HTTPS 向证书服务发起 POST 请求，用产测/配网流程下发的 `certToken` 换取设备证书（did、设备证书、设备私钥），随后即可用这些凭证调用 `xcp_client_new()` 建立双向 TLS 连接。

### API

| API | 说明 |
|---|---|
| `xcp_cert_request_dev_cert(cert_token, url, info)` | 用 certToken 向 `url`（https 完整地址）申请设备证书，结果写入 `info`；返回 `XCP_CERT_OK(0)` / `XCP_CERT_ERR(-1)` |
| `xcp_cert_request_info_dump(info)` | 以 `hal_log_debug` 打印证书信息（did、证书、私钥） |

证书信息结构体 `xcp_cert_info_t`（见 `src/xcp_cert_request.h`）：

```c
typedef struct {
    char did[XCP_CERT_DID_MAX_LEN];           /* 设备标识 */
    char cert[XCP_CERT_PEM_MAX_LEN];          /* 设备证书（PEM） */
    char private_key[XCP_CERT_PEM_MAX_LEN];   /* 设备私钥（PEM） */
} xcp_cert_info_t;
```

### 请求与响应格式

请求为 JSON POST（`Content-Type: application/json`）：

```json
{"certToken": "<产测/配网流程下发的 token>"}
```

响应为 JSON，模块会校验 `code` 字段为 `"SUCCESS"` 后提取 `data` 中的三个字段：

```json
{
    "code": "SUCCESS",
    "data": {
        "did": "...",
        "deviceCertificate": "-----BEGIN CERTIFICATE-----...",
        "privateKey": "-----BEGIN PRIVATE KEY-----..."
    }
}
```

### 实现要点

- 内部通过 `hal_http_post()` 发送请求，`_cert_response_process()` 作为接收回调解析响应，`_parse_response_head()` 负责 JSON 解析、`code == SUCCESS` 校验并把 `data` 从 root 中脱离（`cJSON_DetachItemViaPointer`）以转移所有权，避免悬空指针
- 所有字段写入 `info` 前均做长度校验，防止缓冲区溢出；任一字段缺失或为空均返回 `XCP_CERT_ERR`
- 调用成功后可将 `info->cert` / `info->private_key` 直接传给 `xcp_client_new()`，`info->did` 用于拼接接入点 URL

### 使用示例

```c
xcp_cert_info_t cert;

/* 1. 申请设备证书（url 例：https://api.m.jd.com/api?functionId=V1_xiot_getCert&appid=...） */
if (xcp_cert_request_dev_cert(DEV_CERT_TOKEN, TEST_CERT_REQUEST_URL, &cert) != XCP_CERT_OK) {
    return -1;
}
xcp_cert_request_info_dump(&cert);   /* debug 日志打印证书信息 */

/* 2. 用证书建立 XCP 连接（接入点 url 需带上 did） */
char url[128];
snprintf(url, sizeof(url), "cert-xiot-device-accesspoint.jd.com:2000/%s/%d/%d",
         cert.did, DEV_PRODUCT_ID, DEV_FEATURE_VERSION);

void *client = xcp_client_new(cert.did, DEV_TYPE, cert.cert, cert.private_key);
xcp_client_set_url(client, url, 0);
```

配网（可选）：`net_config_start(did, productId, cb, user_data)` 启动 UDP 配网服务，App 下发配网信息后回调 `(url, ssid, psk, raw_msg)`，业务侧拿到 SSID/密码后连接 Wi-Fi，再启动云连接。

## 连接模式配置

在 `src/xcp_client.h` 中修改宏后重新编译：

```c
#define XCP_CONNECT_MODE   XCP_TLS_CRT_MODE   /* 可选 XCP_KEY_PAIR_MODE / XCP_TLS_PSK_MODE / XCP_TLS_CRT_MODE */
```

| 模式 | 认证方式 | 需要的凭证 | 说明 |
|---|---|---|---|
| `XCP_TLS_CRT_MODE`（默认） | TLS 双向证书 | 设备证书 + 设备私钥（`xcp_client_new` 传入），CA 证书内置（`XCP_CA_CRT_PEM`） | 生产推荐；设备证书可通过 [设备证书申请](#设备证书申请xcp_cert_request) 模块获取 |
| `XCP_TLS_PSK_MODE` | TLS-PSK | 设备侧通过 `dev_did_info_get()` 获取 did/key |  |
| `XCP_KEY_PAIR_MODE` | 应用层 Curve25519+Ed25519 握手 | 设备公私钥对 `DEVICELTPK`/`DEVICELTSK` + 服务端公钥 `SERVERLTPK`（见 `xcp_demo.h`），握手后 ChaCha20-Poly1305 加密通道 |  |

## XIOT 协议消息一览

消息为 JSON，分为 IQ（请求/应答，`iq` 字段）与 Message（通知，`message` 字段）两类。设备→云端常用消息构造函数：

| 函数 | 消息 |
|---|---|
| `xiot_property_change_message_create` | 属性变化上报 `properties-changed` |
| `xiot_property_notify_message_create` | 属性通知 `properties-notify` |
| `xiot_event_occurred_message_create` | 事件上报 `event-occurred` |
| `xiot_summary_change_message_create` | 设备摘要上报 `summary-changed` |
| `xiot_child_add_message_create` / `xiot_child_remove_message_create` | 子设备上线 / 下线 |
| `xiot_property_read/write_result_iq_create` | 属性读 / 写结果应答 |
| `xiot_action_result_iq_create` | 动作执行结果应答 |
| `xiot_get_children_result_iq_create` | 子设备列表应答 |
| `xiot_ping_iq_create` / `xiot_byebye_iq_create` | 心跳 / 主动下线 |
| `xiot_rpc_result_iq_create` | 自定义 RPC 应答 |

云端→设备消息在 `msg_cb` 中通过 `msg->type` 分发（枚举定义见 `src/xiot_protocol.h`）：属性读写、动作调用、查询子设备、RPC、绑定/解绑通知等。`ping`/`byebye` 等协议层消息已由 SDK 内部处理，不会透传给回调。

属性值类型支持 `XIOT_PROPERTY_TYPE_BOOL/UINT8/.../INT32/INT64/FLOAT/STRING/COMBINATION`，通过 `xiot_prop_val_t` 的 `type + 联合体` 字段表达；属性寻址统一使用 `did + siid(服务) + piid(属性)` 三元组。

## 日志

日志通过 `thirdparty/socket/hal_log.h` 输出（`hal_log_verbose/debug/info/warn/err`），可按平台裁剪。

## 第三方库及许可

| 库 | 用途 | 许可证 |
|---|---|---|
| mbedtls | TLS / 密码学 | Apache-2.0 |
| cJSON | JSON 解析 | MIT |
| ed25519 | Ed25519 签名（来自 orlp/ed25519） | 公共域 / ZLIB 混合，见目录内说明 |
| curve25519 | Curve25519 密钥交换 | 公共域 / ZLIB 混合，见目录内说明 |
