# 工程内 IDF 组件补丁

`components/net/tcp_transport/` 是 ESP-IDF v5.5.4 的 `components/tcp_transport` 副本
（上游 commit 73550728 "change(version): Update version to 5.5.4"，已排除
`host_test/`、`test_apps/`），放在工程里做同名覆盖，带上 v5.5.4 缺失的 WebSocket
帧状态修复。放在 `net/` 下是因为它属于网络传输层，与 `http_util`、`xmodem` 同级。

## 0001-tcp_transport-ws-payload-timeout.patch

**上游来源**：ESP-IDF 提交 9feedcb（"fix(transport_ws): optimize ws polling and fix
read error logging"，从 v5.5.5 起包含）。对应上游问题：esp-protocols issue #680 /
IDFGH-13952。

**上游问题**：v5.5.4 的 `transport_ws.c` 在读完帧头后，若 payload 在传输读超时内没读完，
`ws_read()` 会无条件把 `frame_state.bytes_remaining` 清零并返回 0。该帧剩余字节仍留在
数据流里，下一次读会把它们当成新的帧头解析，帧对齐永久错位；而 `esp_websocket_client`
把 0 当成"没数据"继续跑，连接不断开也不报错，于是链路静默假死（设备"在线但不应答"）。

**本补丁分两部分：**

1. **上游修复（backport）**——`ws_read_payload()` / `ws_read()`：payload 读超时
   （`rlen == 0`）保留 `bytes_remaining` 让下次续读，只有硬错误（`rlen < 0`）才清状态并打
   日志。原提交里围绕 `buffer_len` 改的 `ws_read_header()` / `ws_poll_read()` 两处**未包含**
   （属于轮询优化，与本问题无关）。
2. **本地扩展**——payload 连续读超时计数 `frame_state.payload_timeouts`：上游修复只做到
   "续读"，若对端**永久**不发剩余字节，客户端会卡在 `esp_websocket_client_recv()` 的
   `do/while (payload_offset < payload_len)` 里无限重试（不进状态机、不发 PING、no-PONG
   兜底也失效）。因此连续 `WS_PAYLOAD_TIMEOUT_ABORT`（3）次读超时且无任何进展时返回 -1，
   让库按硬错误断开链路，由 `ai_reconnect` 指数退避重连。计数在帧头读完和每次成功读到
   payload 时清零，正常抖动（秒级）不会触发。

**应用侧为什么不做"检测后主动 close"**：`esp_websocket_client_close()/stop()` 在 WS 任务
内会被库直接拒绝，从别的任务调用时 `stop_wait_task()` 用 `portMAX_DELAY` 等 `STOPPED_BIT`；
一旦读任务卡在 recv 循环里就永远等不到，会把调用方（事件泵）一起卡死。所以"发现帧收不完
就断链"必须放在持有帧状态的 transport 层，而不是应用层。

**应用侧保留的兜底**（`ai_session.c` 的 `is_text_frame_broken`）：文本帧首块（跳过前导空白）
首字节不是 `{` 时，**立即丢弃这一块并清空累积缓冲**，绝不写进缓冲；该帧的续块
（`payload_offset != 0`）跟随丢弃；只有以 `{` 开头的合法首块才清零"连续坏帧计数"，计数只用于
日志：`WS text frame misaligned, drop frame (consecutive=N)`。

之所以"首块就丢"而不是"连续 N 次再丢"：若按阈值丢弃，第一个坏帧仍会被追加进缓冲，之后紧跟
的合法 JSON 拼在垃圾后面，`cJSON` 会一直解析失败，直到缓冲涨到 24.5 KB 被溢出分支清空——期间
只有 debug 级日志，表现为"设备几分钟不应答"，比掉线更难查。

## 应用/校验

```powershell
# 打补丁（组件副本已含补丁，仅供重建时使用）
git apply --check patches/0001-tcp_transport-ws-payload-timeout.patch
git apply patches/0001-tcp_transport-ws-payload-timeout.patch

# 校验当前副本确实等于"上游 + 本补丁"
git apply --check --reverse patches/0001-tcp_transport-ws-payload-timeout.patch
```

编译日志里 `transport_ws.c` 的路径应指向工程目录
(`components/net/tcp_transport/transport_ws.c`)，而不是 `IDF_PATH/components/...`。

## 什么时候可以删掉这个覆盖

ESP-IDF 升级到 v5.5.5 或更新版本后，可以删除 `components/net/tcp_transport/` 整个目录
（先确认新版本已含 9feedcb）。注意：**上游只含"续读"，不含本地扩展的"连续超时断链"**，
删掉覆盖前需确认对端永久停发剩余字节的场景是否还需要额外兜底。
