# xcp_client

xcp_client 是一个面向嵌入式设备（ESP32-C3 等）的 IoT 接入客户端 SDK，用于通过 **XCP 协议**（WebSocket 承载的 XIOT JSON 协议）将设备安全接入物联网云平台。SDK 自带连接管理、断线重连、心跳保活、消息收发与协议编解码，业务代码只需实现少量回调即可完成接入。

## 功能特性

- **三种安全接入模式**（编译期通过 `XCP_CONNECT_MODE` 选择）
  - `XCP_KEY_PAIR_MODE`：Curve25519 密钥交换 + Ed25519 签名认证 + ChaCha20-Poly1305 会话加密
  - `XCP_TLS_PSK_MODE`：TLS-PSK 双向认证
  - `XCP_TLS_CRT_MODE`：TLS 证书（设备证书 + CA）双向认证（**默认**）
- **连接管理**：内置独立收发线程，自动重连（10s 间隔）、20s 心跳 Ping、连续 3 次丢包自动断链重连
- **XIOT 协议编解码**：属性读写（get/set-properties）、动作调用（invoke-actions）、事件上报（event-occurred）、属性变更上报、子设备管理（children-added/removed）、设备摘要、RPC、AccessKey、时间戳同步、连接状态通知（status-changed）等消息的构造与解析；解析按 topic（transmission / ownership / connection / device）路由
- **平台适配层**：WebSocket 连接（`xcp_ws`）与 HTTP POST（`xcp_http`）支持注册平台 hooks，替换为系统网络栈（如 ESP-IDF 的 `esp_websocket_client` / `esp_http_client`）；内存分配可通过 `xcp_mem` 注册自定义分配器
- **局域网配网**：内置 UDP 配网服务（端口 22991），响应 App 的 `discoveryReq` / `deviceSetup` 请求，回调 Wi-Fi SSID/密码
- **跨平台**：支持 ESP-IDF 组件方式接入和 Linux 下的独立 CMake 编译（含 demo 可执行程序）

## 目录结构

```
xcp_client/
├── CMakeLists.txt              # 顶层构建脚本（ESP-IDF / Linux 双分支）
├── src/
│   ├── xcp_client.{c,h}        # 客户端核心：连接线程、重连、心跳、收发 API（业务主要使用这一层）
│   ├── xcp_transport.{c,h}     # 传输层：WebSocket + TLS/密钥对握手与加解密
│   ├── xcp_ws.{c,h}            # WebSocket 抽象层：可注册平台 hooks 替换内置实现
│   ├── xcp_http.{c,h}          # HTTP POST 抽象层：可注册平台 hooks 替换内置实现
│   ├── xcp_mem.{c,h}           # 内存分配抽象层：可注册自定义 malloc/free
│   ├── xcp_verify_default.{c,h}# 密钥对模式（XCP_KEY_PAIR_MODE）的认证消息构造与校验
│   ├── xcp_cert_request.{c,h}  # 证书模式（XCP_TLS_CRT_MODE）的设备证书申请（HTTP 请求 + 响应解析）
│   ├── xiot_protocol.{c,h}     # XIOT JSON 协议消息的构造与解析
│   ├── netconfig.{c,h}         # 局域网 UDP 配网服务
│   └── xcp_demo.{c,h}          # Linux 平台使用示例（含测试服务器地址、设备标识等宏定义，以及 ESP-IDF hooks 适配参考）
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

#### 本机编译

```bash
cd xcp_client
mkdir build && cd build
cmake .. && make        # 生成静态库 src/libxcp.a 和示例程序 src/xcp_demo
```

cJSON 默认编译为动态库，`xcp_demo` 运行时依赖 `libcjson.so`；若希望产物完全静态、拷走即可运行，配置时追加 `-DBUILD_SHARED_LIBS=OFF`。

#### 运行 xcp_demo

`xcp_demo` 无命令行参数，直接按 `src/xcp_demo.h` 中的宏配置连接测试环境：

```bash
cd build
./src/xcp_demo          # Ctrl+C 退出
```

- 默认 `XCP_TLS_CRT_MODE` + `XCP_DEMO_USE_FIXED_CERT=1`：使用 `xcp_demo.h` 内置的测试设备证书（did `00@115mu`）直接连接正式接入点 `cert-xiot-device-accesspoint.jd.com:2000`，无需任何前置配置
- 运行前提：机器可解析域名并访问外网。连接成功后日志打印心跳、时间戳同步、accessKey（及其 MD5 device token）等；云端下发的属性读写 / 动作调用由 demo 自动构造应答
- 改连测试环境、换用 certToken 在线申请证书或切换连接模式（仅公司内网可连）：修改 `xcp_demo.h` / `xcp_client.h` 中的宏（`XCP_DEMO_USE_FIXED_CERT` 置 0 后走测试证书服务、`XCP_CONNECT_MODE` 等）后重新编译
- 在线申请模式（`XCP_DEMO_USE_FIXED_CERT=0`）下证书只申请一次：demo 用本地文件存储（`xcp_demo_cert.pem` 0644 + `xcp_demo_key.pem` 0600，did 以 `# did:` 注释附在证书文件末尾），加载时经 `mbedtls_pk_check_pair()` 校验证书/私钥配对，已有有效证书则直接复用。删除这两个文件（真机对应整片擦除）即可重新申请

#### 交叉编译（以 arm-linux-gnueabihf 为例）

Ubuntu/Debian 安装工具链：`sudo apt install gcc-arm-linux-gnueabihf`（其他发行版包名类似；其他平台替换 `arm-linux-gnueabihf` 前缀即可，如 64 位 ARM 用 `aarch64-linux-gnu`）。

在 `components/xcp_client/` 下创建工具链文件 `arm-linux-toolchain.cmake`：

```cmake
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR arm)

# 工具链需已安装并在 PATH 中，否则写绝对路径
set(CMAKE_C_COMPILER arm-linux-gnueabihf-gcc)

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
```

配置并编译：

```bash
cd components/xcp_client
mkdir build-arm && cd build-arm
cmake -DCMAKE_TOOLCHAIN_FILE=$PWD/../arm-linux-toolchain.cmake \
      -DCMAKE_BUILD_TYPE=Release -DRELEASE=1 \
      -DGEN_FILES=OFF \
      -DENABLE_PROGRAMS=OFF -DENABLE_TESTING=OFF -DMBEDTLS_FATAL_WARNINGS=OFF \
      -DBUILD_SHARED_LIBS=OFF -DENABLE_CJSON_TEST=OFF -DENABLE_CUSTOM_COMPILER_FLAGS=OFF \
      ..
make -j
```

产物为 `build-arm/src/libxcp.a`（供业务集成）与 `build-arm/src/xcp_demo`，拷贝到目标机即可运行（运行方式同上）：

```bash
file src/xcp_demo                   # 确认为 ARM 架构
scp src/xcp_demo user@<目标机>:~/
ssh user@<目标机> '~/xcp_demo'
```

交叉编译相对本机编译额外用到的选项：

| 选项 | 说明 |
|---|---|
| `CMAKE_TOOLCHAIN_FILE` | 指定交叉工具链文件，CMake 据此切换编译器与 sysroot 搜索路径 |
| `GEN_FILES=OFF` | mbedtls 使用仓库内已预生成的 `error.c` 等源文件，构建不再依赖主机的 Perl / Python3 |
| `ENABLE_PROGRAMS=OFF`、`ENABLE_TESTING=OFF` | 跳过 mbedtls 自带的命令行程序与测试套件（交叉产物无法在主机运行） |
| `MBEDTLS_FATAL_WARNINGS=OFF` | 关闭 mbedtls 的 `-Werror`，避免交叉编译器版本差异产生的告警导致编译失败 |
| `BUILD_SHARED_LIBS=OFF` | cJSON 编译为静态库，demo 运行不依赖目标机上的 `libcjson.so` |
| `ENABLE_CJSON_TEST=OFF` | 跳过 cJSON 的测试程序 |
| `ENABLE_CUSTOM_COMPILER_FLAGS=OFF` | 关闭 cJSON 的 `-std=c89 -Werror` 等严格编译选项，降低对交叉编译器的要求 |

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
| `xcp_client_new(did, dev_type, dev_crt, dev_key)` | 创建客户端（`did` 设备唯一标识；`dev_crt`/`dev_key` 为 PEM 字符串，四个参数均不可为 `NULL`，返回 `NULL` 表示失败） |
| `xcp_client_set_url(ctx, url, opt_port)` | 设置服务器地址，如 `"host:2000"` |
| `xcp_client_register_notify(ctx, msg_cb, connect_cb, param)` | 注册消息回调与连接状态回调 |
| `xcp_client_start(ctx)` / `xcp_client_stop(ctx)` | 启动 / 停止客户端（`stop` 阻塞等待线程退出并 join；在客户端线程自身回调内调用时只置停止请求，需稍后由其他线程再调用一次 `stop`/`delete` 完成 join 后方可重启） |
| `xcp_client_send(ctx, cJSON*)` / `xcp_client_send_raw(ctx, buf, len)` | 发送协议消息（JSON）或原始数据 |
| `xcp_client_get_packet_id(ctx, id)` | 生成消息 id（`<时间戳>#<序号>`） |
| `xcp_client_is_connected(ctx)` | 查询连接状态 |
| `xcp_client_generate_accesskey(original, out, size)` | 由原始密钥生成 SHA-512 AccessKey |
| `xcp_client_delete(ctx)` | 销毁客户端并释放资源 |
| `xcp_mem_register(malloc_fn, free_fn)` | 注册自定义内存分配函数；库内所有内存操作改走注册的分配器，未注册时使用 libc 默认 malloc/free。须在任何客户端/消息创建之前调用 |

证书申请（证书模式）：`xcp_cert_request_dev_cert(cert_token, url, save_fn, info)` 通过 HTTP 申请设备证书，`xcp_cert_request_info_dump(info)` 打印证书信息（debug 级别日志），详见下节。

## 设备证书申请（xcp_cert_request）

`xcp_cert_request.c` 为 **证书模式（`XCP_TLS_CRT_MODE`）** 提供设备证书的申请能力：在建立 XCP 连接之前，通过 HTTPS 向证书服务发起 POST 请求，用产测/配网流程下发的 `certToken` 换取设备证书（did、设备证书、设备私钥），随后即可用这些凭证调用 `xcp_client_new()` 建立双向 TLS 连接。设备证书只申请一次：申请时通过 `save_fn` 入参落盘新证书，重启后经注册的 `load_fn` 读取已存储的证书、跳过申请流程。

### API

| API | 说明 |
|---|---|
| `xcp_cert_request_dev_cert(cert_token, url, save_fn, info)` | 用 certToken 向 `url`（https 完整地址）申请设备证书，结果写入 `info`；`save_fn` 非 NULL 时申请成功会先经它持久化（尽力而为：持久化失败仅告警不影响返回值，`info` 中已有完整证书，调用方可自行存储），传 NULL 则只申请不落盘；返回 `XCP_CERT_OK(0)` / `XCP_CERT_ERR(-1)` |
| `xcp_cert_store_register(load_fn)` | 注册证书读取回调，存储介质与位置由实现方决定（NVS / 文件系统等）。`load_fn` 由 `xcp_cert_load()` 调用来读取已存储的证书；为 `NULL` 返回 `-1` |
| `xcp_cert_load(info)` | 通过已注册的 `load_fn` 读取本地存储的证书到 `info`，用于跳过申请流程；未注册 `load_fn`、无存储的证书或读取失败均返回 `-1` |
| `xcp_cert_request_info_dump(info)` | 以 `hal_log_debug` 打印证书 did（证书与私钥内容不打印，仅提示已签发） |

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

- 请求通过 `xcp_http_post()` 发送（见下文平台适配层，可被注册的 HTTP hooks 接管），`_cert_response_process()` 作为接收回调解析响应，`_parse_response_head()` 负责 JSON 解析、`code == SUCCESS` 校验并把 `data` 从 root 中脱离（`cJSON_DetachItemViaPointer`）以转移所有权，避免悬空指针
- 请求 URL 自动追加京东Color网关签名：`t`（毫秒时间戳）与 `sign`（`appid&functionId&t` 的 HMAC-SHA256 十六进制值）；URL 中无 `functionId` 参数时按原样使用。签名时间戳取自系统时钟，调用前须保证系统时间已同步（如 BLE 配网流程会先校时）
- 所有字段写入 `info` 前均做长度校验，防止缓冲区溢出；任一字段缺失或为空均返回 `XCP_CERT_ERR`
- 申请成功后可将 `info->cert` / `info->private_key` 直接传给 `xcp_client_new()`，`info->did` 用于拼接接入点 URL
- 证书持久化解耦为两条路径：save 不走注册、而是 `xcp_cert_request_dev_cert()` 的入参（落盘这个副作用在调用点显式可见，每次调用可传不同实现，NULL 即不落盘）；load 通过 `xcp_cert_store_register()` 注册、由 `xcp_cert_load()` 转发（`xcp_cert_request.c` 自身不接触任何存储介质）。`xcp_cert_request_dev_cert()` 在返回前调用 `save_fn` 落盘新证书（尽力而为：失败仅告警、仍返回成功，`info` 中已有完整证书，调用方可自行存储），重启后用 `xcp_cert_load()` 恢复即可跳过申请

### 使用示例

```c
xcp_cert_info_t cert;

/* 0. 注册证书读取实现（存储介质由实现方决定，一次性动作） */
xcp_cert_store_register(my_cert_load);

/* 1. 优先读取本地已存储的证书；没有才申请
 *    （申请成功会经 save_fn 入参落盘） */
if (xcp_cert_load(&cert) == 0) {
    /* 已有证书，跳过申请 */
} else if (xcp_cert_request_dev_cert(DEV_CERT_TOKEN, TEST_CERT_REQUEST_URL,
                                     my_cert_save, &cert) != XCP_CERT_OK) {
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

## 平台适配层（hooks）

库内三处平台相关实现支持运行期替换，便于在 ESP-IDF 等平台上复用系统网络栈，或在 Linux 上直接使用内置 POSIX 实现。均须在 `xcp_client_start()` 之前注册；注册后库内所有对应调用都走 hooks，未注册时使用内置实现。

| 模块 | 注册 / 恢复 | 替换内容 |
|---|---|---|
| `xcp_ws.h` | `xcp_ws_hooks_register(hooks)` / `xcp_ws_hooks_unregister()` | WebSocket 连接、断开、二进制/文本帧收发（`connect` / `disconnect` / `write` / `write_text` / `read`，各成员均可选，`NULL` 回退内置实现） |
| `xcp_http.h` | `xcp_http_hooks_register(hooks)` / `xcp_http_hooks_unregister()` | HTTP POST（`post`，成功时把完整响应体一次性交给接收回调） |
| `xcp_mem.h` | `xcp_mem_register(malloc_fn, free_fn)` | 库内所有堆分配/释放（见上表 `xcp_mem_register` 说明） |

配套接口均带 `*_is_registered()` 查询。hooks 表在连接/请求进行期间必须保持有效且不可被替换。

ESP-IDF 适配参考实现在 [src/xcp_demo.c](src/xcp_demo.c)：编译宏 `XCP_DEMO_USE_ESP_WEBSOCKET` 启用基于 `esp_websocket_client` 的 WebSocket 适配（含接收环形缓冲与事件处理），`XCP_DEMO_USE_ESP_HTTP` 启用基于 `esp_http_client` 的 HTTP 适配（服务器校验使用 IDF 证书包，需开启 `CONFIG_MBEDTLS_CERTIFICATE_BUNDLE`）。两个开关相互独立，可分别移植。注意 WebSocket 适配器不支持 PSK 模式。

```c
/* xcp_demo.c 中的用法（ESP-IDF 平台） */
#if XCP_DEMO_USE_ESP_WEBSOCKET
    xcp_ws_hooks_register(&g_esp_ws_hooks);
#endif
#if XCP_DEMO_USE_ESP_HTTP
    xcp_http_hooks_register(&g_esp_http_hooks);
#endif
```

## 连接模式配置

在 `src/xcp_client.h` 中修改宏后重新编译：

```c
#define XCP_CONNECT_MODE   XCP_TLS_CRT_MODE   /* 可选 XCP_KEY_PAIR_MODE / XCP_TLS_PSK_MODE / XCP_TLS_CRT_MODE */
```

| 模式 | 认证方式 | 需要的凭证 | 说明 |
|---|---|---|---|
| `XCP_TLS_CRT_MODE`（默认） | TLS 双向证书 | 设备证书 + 设备私钥（`xcp_client_new` 传入），CA 证书内置（`XCP_CA_CRT_PEM`） | 生产推荐；设备证书可通过 [设备证书申请](#设备证书申请xcp_cert_request) 模块获取 |
| `XCP_TLS_PSK_MODE` | TLS-PSK | 传输层 `dev_info_t` 的 `psk` / `psk_id` / `product_id`（PSK 握手消息使用） |  |
| `XCP_KEY_PAIR_MODE` | 应用层 Curve25519+Ed25519 握手 | 设备公私钥对 `DEVICELTPK`/`DEVICELTSK` + 服务端公钥 `SERVERLTPK`（由 `xcp_client.c` 内部 `dev_info_t` 提供，需按产品配置），握手后 ChaCha20-Poly1305 加密通道 |  |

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

云端→设备消息在 `msg_cb` 中通过 `msg->type` 分发（枚举定义见 `src/xiot_protocol.h`）：属性读写、动作调用、查询子设备、RPC、绑定/解绑通知、连接状态通知（`XIOT_MSG_TYPE_MESSAGE_STATUS_CHANGED`，携带 `ready` 标志）等。`ping`/`byebye` 等协议层消息已由 SDK 内部处理，不会透传给回调。解析按消息 topic（transmission / ownership / connection / device）路由，各 topic 有独立的解析函数；device topic 下的 bind/unbind 类型消息可正常解析。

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
