# XCP 协议详解

XCP 是本平台设备接入云端的**连接协议**：设备与云端建立 WebSocket 长连接，在其上收发 **XIOT JSON 报文**，完成鉴权、心跳保活、属性读写、动作调用、事件上报、子设备管理与数据传输。

本文描述报文结构、消息类型与字段语义，供云端对接、模组固件与 MCU 侧开发人员查阅；协议实现参考 `xcp_client` SDK 的 `src/xiot_protocol.c` / `src/xiot_protocol.h`。

术语（`did`、`siid`、`piid`、`aiid`、`eiid`、AccessKey 等）见 [名词解释](definition.md)；物模型的业务含义与取值见 [Spec 协议详解](spec_protocol.md)。

!!! note "阅读约定"
    - 报文中的 `id`、`did`、`method` 等均为**区分大小写**的字符串；本文示例为便于阅读做了换行缩进，实际发送为无格式紧凑 JSON（`cJSON_PrintUnformatted`）。
    - 「设备 → 云」指明发送方向；`query` 由云端发起、设备应答，`result` 则相反，具体见每节的「方向」。
    - 单条报文上限 **4096 字节**（`XIOT_PROTOCOL_MAX_MESSAGE_SIZE`），JSON 嵌套深度上限 16，单个数组成员上限 128。

## 1. 协议总览

```mermaid
graph TB
    subgraph Transport[传输层]
        T1["WebSocket（wss://）"] --> T2["TLS：证书 / PSK 双向认证"]
        T1 --> T3["密钥对模式：Curve25519 + Ed25519 握手后 ChaCha20-Poly1305 加密"]
    end
    subgraph Message[报文层 XIOT JSON]
        M1["IQ：iq.id / type / method / content"]
        M2["Message：message.id / topic / type / payload"]
    end
    Transport --> Message
    Message --> D1["device：属性、动作、事件、摘要、子设备"]
    Message --> D2["ownership：绑定 / 解绑"]
    Message --> D3["transmission：透传会话"]
    Message --> D4["connection：连接状态"]
```

| 层次 | 说明 |
| --- | --- |
| 传输 | 单个 WebSocket 连接，`host[:port]/path` 形式的接入点地址；三种安全模式见 [名词解释](definition.md#auth-modes) |
| 报文 | 一个 WebSocket 文本帧承载一条 JSON 报文，根对象只有一个 `iq` **或**一个 `message` 字段 |
| 标识 | 属性/动作/事件均以 `did.siid.iid` 三元组寻址，见第 4 节 |

## 2. 报文结构

### 2.1 IQ（请求 / 应答）

`iq` 用于一问一答的交互，应答必须回显请求的 `id`：

```json
{
  "iq": {
    "id": "1685673924923#1",
    "type": "query",
    "method": "urn:xiot:get-properties",
    "content": { }
  }
}
```

| 字段 | 类型 | 必需 | 说明 |
| --- | --- | --- | --- |
| `id` | string | 是 | 报文标识，格式 `<时间戳>#<序号>`；应答必须回显，用于请求与响应配对 |
| `type` | string | 是 | `query` 请求 / `result` 应答 / `error` 错误 |
| `method` | string | 是 | 方法名，`urn:xiot:` 前缀，见 [方法名一览](#methods) |
| `content` | object | 否 | 方法参数或返回数据；无内容的方法（如 `ping`）省略该字段 |

- `id` 由 `xcp_client_get_packet_id()` 生成：`<秒级时间戳>#<自增序号>`，长度上限 21 字节。
- 云端回包时 `id`、`method`、`type` 三者必须与请求一致，否则设备侧丢弃该应答。

### 2.2 Message（通知）

`message` 用于设备主动上报或云端主动通知，不要求应答：

```json
{
  "message": {
    "id": "1685673924923#12",
    "topic": "urn:xiot:device",
    "type": "properties-changed",
    "payload": {
      "timestamp": 1685673924,
      "properties": [ ]
    }
  }
}
```

| 字段 | 类型 | 必需 | 说明 |
| --- | --- | --- | --- |
| `id` | string | 否 | 报文标识；部分 topic（如 `transmission`）可省略 |
| `topic` | string | 是 | 路由主题：`urn:xiot:device` / `ownership` / `transmission` / `connection` |
| `type` | string | 是 | 通知类型，见 [通知类型一览](#notifications) |
| `payload` | object | 是 | 通知内容；设备侧报文统一携带 `timestamp`（秒级） |

解析按 `topic` 路由到各自的处理函数（`transmission` → `ownership` → `connection` → `device`），同一 `type` 字符串在不同 topic 下的语义以 topic 为准。

## 3. 消息分类

### 3.1 方法名一览 { #methods }

| 方法（`method`） | `type` | 方向 | 用途 |
| --- | --- | --- | --- |
| `urn:xiot:get-properties` | query / result | 云 → 设备 / 设备 → 云 | 读取属性 |
| `urn:xiot:set-properties` | query / result | 云 → 设备 / 设备 → 云 | 写入属性 |
| `urn:xiot:invoke-actions` | query / result | 云 → 设备 / 设备 → 云 | 调用动作 |
| `urn:xiot:get-children` | query / result | 云 → 设备 / 设备 → 云 | 查询子设备列表 |
| `urn:xiot:rpc` | query / result | 双向 | 自定义 RPC 透传 |
| `urn:xiot:get-access-key` | query / result | 设备 → 云 | 申请 AccessKey |
| `urn:xiot:set-access-key` | query / result | 设备 → 云 | 更新 AccessKey |
| `urn:xiot:get-timestamp` | query / result | 设备 → 云 | 与云端对时 |
| `urn:xiot:ping` | query / result | 双向 | 心跳保活 |
| `urn:xiot:bye-bye` | query / result | 双向 | 主动下线 |
| `urn:xiot:start-transmission` | query / result | 设备 → 云 | 申请建立透传会话 |
| `urn:xiot:transmit` | query / result | 双向 | 会话数据传输 |
| `urn:xiot:stop-transmission` | query / result | 设备 → 云 | 结束透传会话 |
| `urn:xiot:initialize` | query / result | 设备 → 云 | 密钥对模式握手第 1 步 |
| `urn:xiot:verify-start` | query / result | 设备 → 云 | 密钥对模式握手第 2 步 |
| `urn:xiot:verify-finish` | query / result | 设备 → 云 | 密钥对模式握手第 3 步 |
| `urn:xiot:handshake` | query / result | 设备 → 云 | PSK 模式握手 |

### 3.2 通知类型一览 { #notifications }

| 主题（`topic`） | 类型（`type`） | 方向 | 用途 |
| --- | --- | --- | --- |
| `urn:xiot:device` | `properties-changed` | 设备 → 云 | 属性变化上报 |
| `urn:xiot:device` | `properties-notify` | 设备 → 云 | 属性通知 / 全量上报 |
| `urn:xiot:device` | `event-occurred` | 设备 → 云 | 事件上报 |
| `urn:xiot:device` | `summary-changed` | 设备 → 云 | 设备摘要变化 |
| `urn:xiot:device` | `children-added` | 设备 → 云 | 子设备上线 |
| `urn:xiot:device` | `children-removed` | 设备 → 云 | 子设备下线 |
| `urn:xiot:ownership` | `ownership-taken` | 云 → 设备 | 设备被绑定 |
| `urn:xiot:ownership` | `ownership-disclaimed` | 云 → 设备 | 设备被解绑 |
| `urn:xiot:transmission` | `session-created` | 云 → 设备 | 透传会话建立 |
| `urn:xiot:transmission` | `transmit` | 双向 | 透传数据 |
| `urn:xiot:transmission` | `exception` | 云 → 设备 | 透传异常 |
| `urn:xiot:connection` | `status-changed` | 云 → 设备 | 连接就绪状态变化 |

设备侧只需处理与自身业务相关的消息：`ping` / `bye-bye` 等协议层消息由 SDK 内部消费，不下发到业务回调。

## 4. 实例标识 { #instance-id }

属性、动作、事件共用同一套三元组标识，格式为 `did.siid.iid`，`iid` 分别对应 `piid`（属性）、`aiid`（动作）、`eiid`（事件）：

| 标识 | 格式 | 用途 |
| --- | --- | --- |
| 属性 `pid` | `<did>.<siid>.<piid>` | 属性读写、属性上报 |
| 动作 `aid` | `<did>.<siid>.<aiid>` | 动作调用与结果 |
| 事件 `eid` | `<did>.<siid>.<eiid>` | 事件上报 |

```json
{ "pid": "00@115mu.2.1", "value": true }
{ "aid": "00@115mu.5.1", "status": 0 }
{ "eid": "00@115mu.5.3", "oid": "", "arguments": [] }
```

- `siid` / `piid` / `aiid` / `eiid` 均为 **0~65535 的无符号整数**，十进制书写，不做补零。
- 多元组的**第 3 段单独出现**在动作参数的 `piid` 字段与组合属性的数组成员中（此时不重复 `did` / `siid`）。
- 复合属性（如 SRV 6 定时器）的值是数组，成员为 `{"piid": <n>, "value": <v>}`。

## 5. 属性

属性读写是设备控制的主要通道。设备侧收到请求后按 `siid` 处理响应数据。

### 5.1 读取属性（`get-properties`）

云端请求只携带属性标识数组：

```json
{ "iq": { "id": "1685673924923#1", "type": "query", "method": "urn:xiot:get-properties",
          "content": { "properties": ["00@115mu.2.1", "00@115mu.6.10"] } } }
```

设备应答 `type: "result"`，同一 `method`，逐条返回取值或错误：

```json
{ "iq": { "id": "1685673924923#1", "type": "result", "method": "urn:xiot:get-properties",
          "content": { "properties": [
              { "pid": "00@115mu.2.1", "value": true },
              { "pid": "00@115mu.6.10", "status": 1, "description": "unsupported" } ] } } }
```

### 5.2 写入属性（`set-properties`）

云端请求携带 `pid` 与 `value`：

```json
{ "iq": { "id": "1685673924930#2", "type": "query", "method": "urn:xiot:set-properties",
          "content": { "properties": [ { "pid": "00@115mu.2.1", "value": false } ] } } }
```

应答只回结果状态，不回显写入值（`status` 为 0 表示成功）：

```json
{ "iq": { "id": "1685673924930#2", "type": "result", "method": "urn:xiot:set-properties",
          "content": { "properties": [ { "pid": "00@115mu.2.1", "status": 0 } ] } } }
```

### 5.3 属性上报（`properties-changed` / `properties-notify`）

```json
{ "message": { "id": "1685673924940#3", "topic": "urn:xiot:device", "type": "properties-changed",
               "payload": { "timestamp": 1685673924,
                            "properties": [ { "pid": "00@115mu.2.1", "value": true } ] } } }
```

| 类型 | 语义 |
| --- | --- |
| `properties-changed` | 属性发生变化后的增量上报，由设备侧状态变化触发 |
| `properties-notify` | 属性主动通知；连接建立、升级结束等场景用于**全量上报**，把全部属性同步给云端 |

### 5.4 属性值类型 { #value-types }

`value` 是原生 JSON 值，设备侧按以下类型表转换（枚举见 `xiot_property_type_t`）：

| JSON 形式 | 类型 | 说明 |
| --- | --- | --- |
| `true` / `false` | `BOOL` | 布尔量 |
| 整数 | `INT32` / `UINT8` / `UINT16` / `UINT32` / `INT8` / `INT16` | 按位宽取值的整数；超出 32 位且不超过 2⁵³-1 时按 `INT64` 处理 |
| 小数 | `FLOAT` / `NUMBER` | 浮点或通用数值 |
| 字符串 | `STRING` | UTF-8 字符串 |
| 数组 | `COMBINATION` | 组合属性，数组成员为 `{"piid": n, "value": v}`，可嵌套 |

!!! warning "整数精度"
    JSON 数字在设备侧统一按 IEEE 754 双精度解析，超过 2⁵³-1 的整数会被拒绝而不是静默取整。需要更大范围的取值请改用字符串承载。

## 6. 动作（`invoke-actions`）

动作由云端调用，参数放在 `in` 数组，每项为 `{"piid": n, "values": [...]}`（`values` 为数组，可承载多值参数）：

```json
{ "iq": { "id": "1685673924950#4", "type": "query", "method": "urn:xiot:invoke-actions",
          "content": { "actions": [ { "aid": "00@115mu.5.1",
                                      "in": [ { "piid": 1, "values": ["https://.../fw.bin"] } ] } ] } } }
```

设备应答携带 `status`、可选 `description` 与输出参数 `out`：

```json
{ "iq": { "id": "1685673924950#4", "type": "result", "method": "urn:xiot:invoke-actions",
          "content": { "actions": [ { "aid": "00@115mu.5.1", "status": 0,
                                      "out": [ { "piid": 1, "values": [1] } ] } ] } } }
```

| 字段 | 说明 |
| --- | --- |
| `aid` | 动作标识 `<did>.<siid>.<aiid>` |
| `in` | 入参数组，可省略表示无参 |
| `out` | 出参数组，结构同 `in`，成功时返回 |
| `status` | 结果码，0 表示成功；非 0 时通常附 `description` |

本平台的典型动作是 SRV 5 的 OTA 升级（`type` 为 `Firmware` 或 `MCU-Firmware`），进度与结果另行以事件上报，见 [MCU 固件升级（XMODEM）](../../resource/xmodem/MCU_OTA.md)。

## 7. 事件（`event-occurred`）

```json
{ "message": { "id": "1685673924960#5", "topic": "urn:xiot:device", "type": "event-occurred",
               "payload": { "timestamp": 1685673924,
                            "event": { "eid": "00@115mu.5.3", "oid": "",
                                       "arguments": [ { "piid": 1, "values": [30] } ] } } } }
```

| 字段 | 说明 |
| --- | --- |
| `eid` | 事件标识 `<did>.<siid>.<eiid>` |
| `oid` | 事件关联对象标识；设备主动上报时为空字符串 |
| `arguments` | 事件参数数组，结构同动作的 `in` |

OTA 的进行中 / 成功 / 失败通过 SRV 5 的事件上报，携带进度百分比、新版本号或错误码。事件的上行链路与属性的差异见 [代码架构说明](../../firmware_exploit/WiFi_SDK/ARCHITECTURE.md)。

## 8. 子设备

| 方向 | 报文 | 说明 |
| --- | --- | --- |
| 设备 → 云 | `children-added` | 上报子设备上线，`payload.children` 为摘要数组 |
| 设备 → 云 | `children-removed` | 上报子设备下线，`payload.children` 为 `did` 字符串数组 |
| 云 → 设备 | `get-children` | 查询子设备，`content.did` 为父设备标识 |
| 设备 → 云 | `get-children` 的 `result` | 返回子设备摘要数组 |

```json
{ "message": { "id": "1685673924970#6", "topic": "urn:xiot:device", "type": "children-added",
               "payload": { "timestamp": 1685673924, "did": "00@115mu",
                            "children": [ { "did": "00@115mu-child",
                                            "summary": { "productId": 14776108, "productVersion": 1,
                                                         "online": true, "protocol": "xcp",
                                                         "parentId": "00@115mu" } } ] } } }
```

**设备摘要（summary）字段：**

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `type` | string | 设备类型 URN；填写该字段时不再使用 `productId` / `productVersion` |
| `productId` | number | 产品 PID |
| `productVersion` | number | 物模型功能版本 `feature_ver` |
| `online` | bool | 是否在线 |
| `protocol` | string | 接入协议名，本平台为 `xcp` |
| `parentId` | string | 父设备 `did`，顶层设备填自身 |

`summary-changed` 通知复用同一份摘要结构，用于上报设备自身摘要变化。

## 9. 绑定与连接状态

**绑定 / 解绑**（云 → 设备，`topic` 为 `urn:xiot:ownership`）：

```json
{ "message": { "id": "1685673924980#7", "topic": "urn:xiot:ownership", "type": "ownership-taken",
               "payload": { "appId": "app-xxx", "ownerId": "user-yyy", "did": "00@115mu" } } }
```

| 类型 | 说明 |
| --- | --- |
| `ownership-taken` | 设备被某个 App / 用户绑定，`payload` 携带 `appId`、`ownerId`、`did` |
| `ownership-disclaimed` | 设备被解绑，字段同上 |

**连接状态**（云 → 设备，`topic` 为 `urn:xiot:connection`）：

```json
{ "message": { "id": "1685673924990#8", "topic": "urn:xiot:connection", "type": "status-changed",
               "payload": { "ready": true } } }
```

`ready` 为 `true` 表示云端已完成该设备的会话准备，可以开始业务交互。

## 10. 保活、鉴权与对时

### 10.1 心跳与重连

| 项 | 默认值 | 说明 |
| --- | --- | --- |
| 心跳间隔 | 20 s | 设备发送 `urn:xiot:ping` 的 `query`，云端回 `result` |
| 心跳超时判定 | 连续 3 次未收到 `result` | 判定链路异常，主动断开并重连 |
| 重连间隔 | 10 s | 连接失败或断开后按固定间隔重试 |
| 连接超时 | 5 s | 单次接入点连接的超时 |
| 发送超时 | 4 s | 单次写超时 |

- 设备收到云端的 `ping` **请求**时应立即回 `result`（同 `id`、同 `method`），该过程由 SDK 内部完成。
- 主动下线发送 `urn:xiot:bye-bye` 的 `query`，收到 `result` 后关闭连接。

### 10.2 AccessKey

```json
{ "iq": { "id": "1685673925000#9", "type": "query", "method": "urn:xiot:get-access-key" } }
```

云端返回：

```json
{ "iq": { "id": "1685673925000#9", "type": "result", "method": "urn:xiot:get-access-key",
          "content": { "key": "…" } } }
```

设备侧用「原始密钥」经 SHA-512 派生出访问密钥（`xcp_client_generate_accesskey()`）：输入为偶数长度的十六进制字符串（≤128 字符），先按十六进制解码为字节再哈希，输出 128 字符的小写十六进制串。更新密钥使用 `urn:xiot:set-access-key`，`content` 为 `{"key": "…"}`。

### 10.3 时间戳同步

```json
{ "iq": { "id": "1685673925010#10", "type": "query", "method": "urn:xiot:get-timestamp",
          "content": { "originate": "1685673925" } } }
```

云端返回 `content.receive` / `content.transmit` 两个时间戳，设备据此计算与云端的时差。云端时间是**本地定时器**生效的前提，与 NTP 的关系见 [名词解释](definition.md#storage-and-time)。

### 10.4 自定义 RPC

`urn:xiot:rpc` 用于承载平台未定义的业务数据：请求 `content` 为 `{"did": "…", "data": {…}}`，应答 `content` 为 `{"data": {…}}`，`data` 由业务双方约定。

## 11. 透传会话（transmission）

透传用于在设备与云端之间建立一段会话通道，把外部服务的数据经云端转发到设备（如音频流），全程仍是同一 WebSocket 上的 JSON 报文。

| 方法 | 方向 | `content` 关键字段 |
| --- | --- | --- |
| `start-transmission` | 设备 → 云 | `sessionId`、`target.ws.{host,path}`、`params`、`keepalive`、`headers` |
| `transmit` | 双向 | `sessionId`、`data` |
| `stop-transmission` | 设备 → 云 | `sessionId` |

```json
{ "iq": { "id": "1685673925020#11", "type": "query", "method": "urn:xiot:start-transmission",
          "content": { "sessionId": "sess-001",
                       "target": { "ws": { "host": "upstream.example.com", "path": "/stream" } },
                       "keepalive": 60 } } }
```

| 字段 | 说明 |
| --- | --- |
| `sessionId` | 会话标识，后续 `transmit` / `stop-transmission` 引用同一值 |
| `target.ws` | 转发目标：接收端 WebSocket 的 `host` 与 `path` |
| `params` | 可选查询参数，透传给接收端 |
| `keepalive` | 会话结束后保持连接的秒数，取值 0~300，0 表示用服务端默认值 |
| `headers` | 可选转发头，JSON 对象形式 |

云端建立会话后下发 `session-created` 通知；转发过程中若出现异常，下发 `exception` 通知并携带 `exception` 文本。子设备的数据透传使用 `message` 形式的 `transmit`，`payload` 携带 `did`、`sessionId`、`data`。

## 12. 连接流程

### 12.1 证书模式（默认）

```mermaid
sequenceDiagram
    participant D as 设备
    participant C as 云端
    D->>C: TCP + TLS 握手（设备证书 / 私钥，校验内置 CA）
    Note over D,C: 地址为 host:port/did/productId/featureVersion
    D->>C: get-access-key（query）
    C-->>D: result { key }
    D->>C: get-timestamp（query）
    C-->>D: result { receive, transmit }
    D->>C: properties-notify（全量属性上报）
    C-->>D: status-changed { ready: true }
    loop 每 20 s
        D->>C: ping（query）
        C-->>D: result
    end
```

### 12.2 密钥对模式握手

`XCP_KEY_PAIR_MODE` 在 WebSocket 建立后进行三段式应用层握手，报文同样是 `iq` 形式（方法与字段见下表），完成后以 ChaCha20-Poly1305 加密会话：

| 步骤 | 方法 | 关键字段 | 说明 |
| --- | --- | --- | --- |
| 1 | `urn:xiot:initialize` | `version`、`authentication: "device-type"` | 协商协议版本与认证方式 |
| 2 | `urn:xiot:verify-start` | `public-key` | 设备上报 Curve25519 会话公钥，云端回自己的公钥与签名 |
| 3 | `urn:xiot:verify-finish` | `device-id`、`device-type`、`signature`、`codec` | 设备以 Ed25519 长期私钥对摘要签名，云端校验通过后握手完成 |

握手应答同样以 `id`（`<时间戳>#<序号>`）配对校验，序号依次为 1、2、3；`codec: 1` 表示会话使用 ChaCha20-Poly1305。PSK 模式则用 `urn:xiot:handshake` 一步完成，`content` 携带 `device-id`、`device-type`、`product-id`。

## 13. 局域网发现与配网（UDP）

除 WebSocket 主通道外，SDK 内置 UDP 服务（端口 **22991**），供 App 在局域网内发现设备并下发配网凭据。报文为独立于 XCP 的 JSON-RPC 风格对象，不与云端报文混用：

| 方法 | 方向 | 说明 |
| --- | --- | --- |
| `discoveryReq` | App → 设备 | 广播发现请求 |
| `discoveryResp` | 设备 → App | 应答 `params`：`productId`、`did`、`protocol`（`xcp`）、`bindstatus` |
| `deviceSetup` | App → 设备 | 下发配网信息 |

```json
{ "id": 1, "version": "2.0.0", "method": "discoveryResp", "timestamp": 0,
  "params": { "productId": 14776108, "did": "00@115mu", "protocol": "xcp", "bindstatus": false } }
```

`deviceSetup` 的 `params` 中，`ssid` 与 `psk` 为 **Base64 编码**的凭据（`psk64` 为备用字段，与 `psk` 一致时忽略）；设备侧解码后再与固定串做异或还原出真实 Wi-Fi 密码。BLE 配网是另一条独立通道，二者关系见 [名词解释](definition.md#provisioning)。

## 14. 报文边界

| 限制 | 值 | 说明 |
| --- | --- | --- |
| 单条报文长度 | 4096 字节 | 超过即拒绝解析 |
| JSON 嵌套深度 | 16 | 解析前预扫描，超限拒绝 |
| 单个数组成员数 | 128 | 属性、动作、事件数组均受限 |
| `id` 长度 | 21 字节 | `<10 位时间戳>#<序号>` |
| 应用层单包明文 | 4080 字节 | 密钥对模式下加密后（含 16 字节 MAC）不超过 4096 字节 |
| 整数精度 | 2⁵³-1 | 超出范围拒绝，见 [属性值类型](#value-types) |

## 15. 相关文档

| 文档 | 内容 |
| --- | --- |
| [名词解释](definition.md) | 术语、标识与缩略语 |
| [Spec 协议详解](spec_protocol.md) | 物模型、`siid` / `piid` / `aiid` / `eiid` 与取值类型 |
| [通用模组串口协议详解](uart_protocol.md) | 模组与 MCU 之间的 AT 帧协议 |
| [xcp_client SDK 说明](../../quickstart/xcp_client/xcp_client.md) | SDK 目录结构、API 与接入方式 |
| [代码架构说明](../../firmware_exploit/WiFi_SDK/ARCHITECTURE.md) | 模组固件中的云端业务与数据流 |

## 16. 修订历史

| 版本 | 日期 | 修订人 | 说明 |
| --- | --- | --- | --- |
| v1.0 | 2026-10-13 | zhaoxing | 首次发布：整理 XCP/XIOT 报文结构、消息分类、属性与动作事件语义、保活鉴权、透传与配网报文 |
