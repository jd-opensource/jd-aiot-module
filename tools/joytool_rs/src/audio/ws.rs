/* ========================== WebSocket 与 RPC 框架卡 ==========================
 * 职责：建立 /ws，匹配 JSON RPC，分发裸 PCM/stats，并按连接代次清理。
 *
 *   来源（入口 4）             关键链路（本模块）                    去向（出口 4）
 * ① enter ─► connect ─► TcpStream/client ─► 唯一 reader ─► connected
 * ② RPC 调用 ─► request_id ─► send/wait ─[双匹配]─► 容量 1 waiter
 * ③ WS 文本 ─► consume_text ─► stats/response/event ─► UiEvent/RPC
 * ④ WS 二进制/退出 ─► enqueue_pcm/reader_finished ─► PCM/关 WAV/HTTP
 *
 * [前置条件] response 五字段齐全且 ok 为 bool；旧 reader 不得清新连接
 * 时序：5 秒建链 → 0.5 秒读超时 → 文本分派/PCM 入队 → pending 全唤醒
 * ==================================================================== */

use crate::audio::playback;
use crate::audio::record;
use crate::audio::shared::{
    Endpoint, PendingRpc, RpcReply, Shared, emit_audio, emit_error, is_recording, join_bounded, lock,
    random_hex,
};
use crate::audio::{AudioError, AudioResult};
use crossbeam_channel::bounded;
use serde_json::{Value, json};
use std::net::{SocketAddr, TcpStream};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread::{self, JoinHandle};
use std::time::Duration;
use tungstenite::client::{IntoClientRequest, client};
use tungstenite::{Message, WebSocket};

const WS_CONNECT_TIMEOUT_S: u64 = 5;
const WS_READ_TIMEOUT_MS: u64 = 50; // 只给半帧读取留短等待，完整 RPC 使用自己的截止时间。
const WS_WRITE_TIMEOUT_S: u64 = 5;
const WS_READER_JOIN_MS: u64 = 1_000;
const RPC_DEFAULT_TIMEOUT_S: u64 = 5;

pub(crate) struct WsSession
{
    pub id: u64,
    pub closing: AtomicBool,
    pub socket: Mutex<WebSocket<TcpStream>>,
}

/// 建立设备 WS 并启动 reader/PCM；shared/endpoint 为状态和 8FEE 端点。
pub(crate) fn connect(shared: &Arc<Shared>, endpoint: Endpoint) -> AudioResult
{
    close_ws(shared, "连接关闭");
    emit_audio(
        shared,
        "connection",
        json!({ "state": "connecting", "text": endpoint.ws_url() }),
    );
    let socket = open_socket(endpoint)?;
    let readiness = socket.get_ref().try_clone().map_err(|error| AudioError::Message(format!("建立 WS 可读通知失败: {error}")))?; // 只用 peek，不抢协议数据。
    let session = Arc::new(WsSession
    {
        id: shared.allocate_ws_id(),
        closing: AtomicBool::new(false),
        socket: Mutex::new(socket),
    });
    lock(&shared.control).ws = Some(session.clone());
    let reader = spawn_reader(shared, session.clone(), readiness)?;
    lock(&shared.control).ws_reader = Some(reader);
    record::start_pcm(shared)?;
    emit_audio(
        shared,
        "connection",
        json!
        ({
            "state": "connected",
            "text": endpoint.ws_url(),
        }),
    );
    Ok(())
}

/// 建立带 5 秒上限的 WS；endpoint 为设备地址，返回已设读超时的 Socket。
fn open_socket(endpoint: Endpoint) -> AudioResult<WebSocket<TcpStream>>
{
    let address = SocketAddr::from((endpoint.ip, endpoint.port));
    let timeout = Duration::from_secs(WS_CONNECT_TIMEOUT_S);
    let stream = TcpStream::connect_timeout(&address, timeout)
        .map_err(|error| AudioError::Message(format!("WebSocket TCP 连接失败 {address}: {error}")))?;
    stream.set_read_timeout(Some(timeout)).ok();
    stream.set_write_timeout(Some(timeout)).ok();
    let request = endpoint
        .ws_url()
        .into_client_request()
        .map_err(|error| AudioError::Message(format!("WebSocket 地址无效: {error}")))?;
    let (mut socket, _) = client(request, stream)
        .map_err(|error| AudioError::Message(format!("WebSocket 握手失败: {error}")))?;
    socket
        .get_mut()
        .set_read_timeout(Some(Duration::from_millis(WS_READ_TIMEOUT_MS)))
        .ok();
    socket
        .get_mut()
        .set_write_timeout(Some(Duration::from_secs(WS_WRITE_TIMEOUT_S)))
        .ok();
    Ok(socket)
}

/// 启动唯一 WS reader；shared 是共享状态，session 是连接，readiness 用于锁外等数据，返回线程句柄。
fn spawn_reader(shared: &Arc<Shared>, session: Arc<WsSession>, readiness: TcpStream) -> AudioResult<JoinHandle<()>>
{
    let worker_shared = shared.clone();
    thread::Builder::new()
        .name("joytool-audio-ws".into())
        .spawn(move || ws_reader(worker_shared, session, readiness))
        .map_err(|error| AudioError::Message(format!("创建 WebSocket 接收线程失败: {error}")))
}

/// 持续接收一个连接；shared 为共享状态，session 为当前连接，readiness 在锁外等待网络数据。
fn ws_reader(shared: Arc<Shared>, session: Arc<WsSession>, readiness: TcpStream)
{
    let mut receive_error = None;
    let mut wait_for_input = false; // 先处理握手或上次读取中 tungstenite 已缓存的帧。
    while !session.closing.load(Ordering::Acquire) && is_current(&shared, session.id)
    {
        if wait_for_input // 解码器耗尽缓存后才等底层流；等数据时 RPC 发送方可以直接使用协议锁。
        {
            match readiness.peek(&mut [0u8; 1])
            {
                Ok(0) => break,
                Ok(_) => wait_for_input = false,
                Err(error) if matches!(error.kind(), std::io::ErrorKind::WouldBlock | std::io::ErrorKind::TimedOut | std::io::ErrorKind::Interrupted) => continue,
                Err(error) =>
                {
                    receive_error = Some(error.to_string());
                    break;
                }
            }
        }
        let message = lock(&session.socket).read();
        match message
        {
            Err(error) if is_read_timeout(&error) =>
            {
                wait_for_input = true;
                continue;
            }
            Err(error) =>
            {
                receive_error = Some(error.to_string());
                break;
            }
            Ok(Message::Close(_)) => break,
            Ok(Message::Text(text)) if text.is_empty() => break,
            Ok(Message::Text(text)) => consume_text(&shared, text.as_str()),
            Ok(Message::Binary(packet)) => record::enqueue_pcm(&shared, packet.to_vec()),
            Ok(_) =>
            {}
        }
    }
    reader_finished(&shared, &session, receive_error);
}

/// 判断读错误是否为短周期超时；error 为 tungstenite 错误，返回是否继续接收。
fn is_read_timeout(error: &tungstenite::Error) -> bool
{
    matches!(error, tungstenite::Error::Io(error)
        if matches!(error.kind(), std::io::ErrorKind::WouldBlock | std::io::ErrorKind::TimedOut))
}

/// 判断 reader 仍属于当前连接；shared/id 为状态和代次，返回身份结论。
fn is_current(shared: &Shared, id: u64) -> bool
{
    lock(&shared.control).ws.as_ref().map(|session| session.id) == Some(id)
}

/// 清理 reader 自己持有的连接；shared/session/error 为状态、代次和接收异常。
fn reader_finished(shared: &Shared, session: &Arc<WsSession>, error: Option<String>)
{
    let current = detach_reader(shared, session.id);
    let unexpected = current && !session.closing.load(Ordering::Acquire);
    if current
    {
        session.closing.store(true, Ordering::Release);
        fail_pending(shared, "WebSocket 已断开");
        if unexpected && is_recording(shared)
        {
            record::mark_aborted(shared);
        }
        record::stop_pcm(shared, true);
        record::close_wav(shared, "连接断开");
        let _ = playback::stop_http(shared);
    }
    close_session(session);
    if let Some(error) = error.filter(|_| unexpected)
    {
        emit_error(shared, "websocket", &format!("WebSocket 断开：{error}"));
    }
    if unexpected
    {
        emit_audio(
            shared,
            "connection",
            json!
            ({
                "state": "disconnected",
                "text": "WebSocket 已断开",
            }),
        );
    }
}

/// 摘除匹配的 reader 连接；shared/id 为状态和代次，旧 reader 返回 false。
fn detach_reader(shared: &Shared, id: u64) -> bool
{
    let mut control = lock(&shared.control);
    if control.ws.as_ref().map(|session| session.id) != Some(id)
    {
        return false;
    }
    control.ws.take();
    control.ws_reader.take();
    true
}

/// 主动关闭 WS 并释放录音；shared/reason 为状态和 WAV 关闭原因。
pub(crate) fn close_ws(shared: &Shared, reason: &str)
{
    let (session, reader) =
    {
        let mut control = lock(&shared.control);
        (control.ws.take(), control.ws_reader.take())
    };
    if is_recording(shared)
    {
        record::mark_aborted(shared);
    }
    if let Some(session) = session
    {
        session.closing.store(true, Ordering::Release);
        close_session(&session);
    }
    if let Some(reader) = reader
    {
        let _ = join_bounded(reader, Duration::from_millis(WS_READER_JOIN_MS));
    }
    record::stop_pcm(shared, true);
    record::close_wav(shared, reason);
    fail_pending(shared, "WebSocket 已关闭");
}

/// 关闭一个 Socket；session 为连接，重复关闭错误不影响本地清理。
fn close_session(session: &WsSession)
{
    let _ = lock(&session.socket).close(None);
}

/// 唤醒在途 RPC 等待；shared/reason 为等待表和关闭原因，保留 WS 供有序清理。
pub(crate) fn interrupt(shared: &Shared, reason: &str)
{
    fail_pending(shared, reason);
}

/// 唤醒全部 RPC；shared/reason 为等待表和失败原因，容量 1 通道不阻塞 reader。
fn fail_pending(shared: &Shared, reason: &str)
{
    let pending = lock(&shared.rpc_pending)
        .drain()
        .map(|(_, pending)| pending)
        .collect::<Vec<_>>();
    for pending in pending
    {
        let _ = pending.response.try_send(Err(reason.to_string()));
    }
}

/// 发送 RPC 并等待双匹配响应；shared/command/params/timeout 为完整请求。
pub(crate) fn rpc_request(
    shared: &Shared,
    command: &str,
    params: Value,
    timeout: Duration,
) -> AudioResult<Value>
{
    let session = lock(&shared.control)
        .ws
        .clone()
        .ok_or_else(|| AudioError::Message("WebSocket 未连接".into()))?;
    if session.closing.load(Ordering::Acquire)
    {
        return Err(AudioError::Message("WebSocket 未连接".into()));
    }
    let request_id = random_hex();
    let (sender, receiver) = bounded(1);
    register_rpc(shared, &request_id, command, sender);
    let result = send_and_wait_rpc(shared, &session, &request_id, command, params, timeout, receiver);
    lock(&shared.rpc_pending).remove(&request_id);
    result
}

/// 注册 RPC 等待者；shared/id/command/sender 为等待表、请求和容量 1 通道。
pub(crate) fn register_rpc(
    shared: &Shared,
    id: &str,
    command: &str,
    sender: crossbeam_channel::Sender<RpcReply>,
)
{
    lock(&shared.rpc_pending).insert(
        id.to_string(),
        PendingRpc
        {
            command: command.to_string(),
            response: sender,
        },
    );
}

/// 发送并等待 RPC；session/id/command/params/timeout/receiver 为完整调用上下文。
fn send_and_wait_rpc(
    shared: &Shared,
    session: &WsSession,
    id: &str,
    command: &str,
    params: Value,
    timeout: Duration,
    receiver: crossbeam_channel::Receiver<RpcReply>,
) -> AudioResult<Value>
{
    let request = json!
    ({
        "request_id": id,
        "command": command,
        "params": if params.is_null() { json!({}) } else { params },
    });
    let text = serde_json::to_string(&request)
        .map_err(|error| AudioError::Message(format!("{command} JSON 编码失败: {error}")))?;
    lock(&session.socket)
        .send(Message::Text(text.into()))
        .map_err(|error| AudioError::Message(format!("{command} 发送失败: {error}")))?;
    let response = wait_rpc(shared, command, timeout, receiver)?;
    check_rpc_ok(command, response)
}

/// 等待 RPC 结果；shared 仅保留参数位置，command/timeout/receiver 决定错误与等待。
fn wait_rpc(
    _shared: &Shared,
    command: &str,
    timeout: Duration,
    receiver: crossbeam_channel::Receiver<RpcReply>,
) -> AudioResult<Value>
{
    match receiver.recv_timeout(timeout)
    {
        Ok(Ok(response)) => Ok(response),
        Ok(Err(message)) => Err(AudioError::Message(message)),
        Err(_) => Err(AudioError::RpcTimeout(command.to_string())),
    }
}

/// 校验设备 ok；command/response 为命令和完整响应，失败返回设备 error。
fn check_rpc_ok(command: &str, response: Value) -> AudioResult<Value>
{
    if response.get("ok").and_then(Value::as_bool) == Some(true)
    {
        return Ok(response);
    }
    let message = response
        .get("error")
        .and_then(Value::as_str)
        .filter(|error| !error.is_empty())
        .map(str::to_string)
        .unwrap_or_else(|| format!("{command} 失败"));
    Err(AudioError::Message(message))
}

/// 处理一条 WS 文本；shared/message 为状态与 JSON，非法文本只上报错误。
pub(crate) fn consume_text(shared: &Shared, message: &str)
{
    let data: Value = match serde_json::from_str(message)
    {
        Ok(data) => data,
        Err(_) =>
        {
            emit_error(shared, "websocket", "收到无效 WebSocket JSON");
            return;
        }
    };
    update_stats(shared, message);
    if data.get("type").and_then(Value::as_str) != Some("response")
    {
        consume_event(shared, &data);
        return;
    }
    if !is_complete_response(&data)
    {
        emit_error(shared, "websocket", "收到不完整的 WebSocket response");
        return;
    }
    deliver_response(shared, &data);
    emit_state(shared, &data);
}

/// 更新设备统计；shared/message 为录音统计和原始 JSON，录音中触发节流指标。
fn update_stats(shared: &Shared, message: &str)
{
    let updated =
    {
        let mut stats = lock(&shared.record.stats);
        stats.update_stats_json(message)
    };
    match updated
    {
        Ok(true) if is_recording(shared) => record::emit_metrics(shared, false),
        Ok(_) =>
        {}
        Err(error) => emit_error(shared, "stats", &error.to_string()),
    }
}

/// 处理非 response 事件；shared/data 为 HTTP 状态和完整 JSON。
fn consume_event(shared: &Shared, data: &Value)
{
    let event = data.get("event").and_then(Value::as_str).unwrap_or_default();
    let is_playback_end = data.get("type").and_then(Value::as_str) == Some("event")
        && matches!(event, "completed" | "stopped" | "error");
    if is_playback_end
    {
        let _ = playback::stop_http(shared);
    }
    emit_state(shared, data);
}

/// 校验 response 必需字段；data 为 JSON，五字段齐全且 ok 为 bool 才通过。
fn is_complete_response(data: &Value) -> bool
{
    let required = ["request_id", "command", "ok", "state", "error"];
    required.iter().all(|key| data.get(*key).is_some()) && data.get("ok").and_then(Value::as_bool).is_some()
}

/// 匹配并投递 response；shared/data 为 pending 表和已校验响应。
fn deliver_response(shared: &Shared, data: &Value)
{
    let id = data.get("request_id").and_then(Value::as_str).unwrap_or_default();
    let command = data.get("command").and_then(Value::as_str).unwrap_or_default();
    let pending = lock(&shared.rpc_pending)
        .get(id)
        .map(|pending| (pending.command.clone(), pending.response.clone()));
    if let Some((_, sender)) = pending.filter(|(expected, _)| expected == command)
    {
        let _ = sender.try_send(Ok(data.clone()));
    }
}

/// 发布通用设备状态；shared/data 为事件出口和完整响应或事件。
fn emit_state(shared: &Shared, data: &Value)
{
    emit_audio(
        shared,
        "state",
        json!
        ({
            "state": data.get("state").cloned().unwrap_or_else(|| json!({})),
            "response": data,
        }),
    );
}

/// 生成固定 configure 参数；mode 为 1/2，返回六项 MRNN 配置且不带 volume。
pub(crate) fn configure_params(mode: u8) -> Value
{
    json!
    ({
        "sample_rate": 16000,
        "bits_per_sample": 16,
        "channels": 4,
        "mic_gain": 34,
        "channel_type": "MRNN",
        "joytool_mode": mode,
    })
}

/// 返回是否持有未关闭 WS；shared 为状态，供完整动作选择清理路径。
pub(crate) fn is_connected(shared: &Shared) -> bool
{
    lock(&shared.control)
        .ws
        .as_ref()
        .is_some_and(|session| !session.closing.load(Ordering::Acquire))
}

/// 发送默认超时的 RPC；shared/command/params 为请求，供普通控制动作复用。
pub(crate) fn rpc_default(shared: &Shared, command: &str, params: Value) -> AudioResult<Value>
{
    rpc_request(
        shared,
        command,
        params,
        Duration::from_secs(RPC_DEFAULT_TIMEOUT_S),
    )
}
