/* ========================== 完整音频动作框架卡 ==========================
 * 职责：串联 enter/start/stop/exit/shutdown，统一设备关闭、断线和错误优先级。
 *
 *   来源（入口 6）             关键链路（本模块）                    去向（出口 3）
 * ① enter ─► 两轮 0FEE ─► 8FEE 端点 ─► WS configure ─► 已进入
 * ② start ─► configure ─► 开 WAV/PCM ─► start_recording RPC ─► record
 * ③ stop ─► stop RPC ─► force 指标/flush ─► 关 WAV ─► 完整性
 * ④ exit/shutdown ─► 有序 RPC ─► 0FEE/00 ─► 关 WS/HTTP/临时文件
 * ⑤ 串口掉线 ─► 唤醒 AT/关 WS ─► 清端点 ─► 离线事件
 *
 * [前置条件] 仅 device_enabled=true 才发 0FEE/00；关闭后等待 3 秒重启保护
 * 时序：进入 → 录音/播放 → 停止 → 退出；AT 关闭错误优先于 WS 清理错误
 * ==================================================================== */

use crate::audio::at;
use crate::audio::playback;
use crate::audio::record;
use crate::audio::shared::{Endpoint, Shared, emit_audio, emit_error, is_recording, lock};
use crate::audio::ws;
use crate::audio::{AudioError, AudioResult};
use serde_json::json;
use std::sync::Arc;
use std::thread;
use std::time::{Duration, Instant};

const ENABLE_TIMEOUT_S: u64 = 10;
const ENABLE_ATTEMPTS: usize = 2;
const ENABLE_RETRY_GAP_MS: u64 = 1_500;
const REBOOT_GUARD_S: u64 = 3;
const CONNECT_DISABLE_TIMEOUT_S: u64 = 1;
const EXIT_DISABLE_TIMEOUT_S: u64 = 2;
const CLEANUP_RPC_TIMEOUT_MS: u64 = 1_500;
const SHUTDOWN_DISABLE_TIMEOUT_S: u64 = 1;

/// 进入录音服务；shared/mode 为状态和 configure 模式，重复连接只合成成功事件。
pub(crate) fn enter(shared: &Arc<Shared>, mode: u8) -> AudioResult
{
    at::validate_mode(mode)?;
    lock(&shared.control).mode = mode;
    if ws::is_connected(shared)
    {
        emit_audio(
            shared,
            "state",
            json!
            ({
                "state": {},
                "response": { "ok": true, "command": "configure" },
            }),
        );
        return Ok(());
    }
    connect_device(shared)?;
    match ws::rpc_default(shared, "configure", ws::configure_params(mode))
    {
        Ok(_) => Ok(()),
        Err(error) =>
        {
            let _ = disable_service(shared, false);
            Err(error)
        }
    }
}

/// 连接设备并保留原始失败；shared 为状态，任何失败都清理半连接。
fn connect_device(shared: &Arc<Shared>) -> AudioResult
{
    let result = connect_device_steps(shared);
    if let Err(error) = result
    {
        let _ = disable_device(shared, Duration::from_secs(CONNECT_DISABLE_TIMEOUT_S));
        ws::close_ws(shared, "连接关闭");
        lock(&shared.control).endpoint = None;
        emit_audio(
            shared,
            "connection",
            json!
            ({
                "state": "disconnected",
                "text": "连接失败",
            }),
        );
        return Err(error);
    }
    Ok(())
}

/// 执行开启和 WS 建链；shared 为状态，最多两轮 10 秒 AT 等待。
fn connect_device_steps(shared: &Arc<Shared>) -> AudioResult
{
    emit_audio(shared, "wifi", json!({ "text": "正在连接 test1…", "ip": "--" }));
    let endpoint = enable_with_retry(shared)?;
    lock(&shared.control).endpoint = Some(endpoint);
    emit_audio(
        shared,
        "wifi",
        json!
        ({
            "text": format!("test1 已连接 {}", endpoint.ip),
            "ip": endpoint.ip.to_string(),
        }),
    );
    ws::connect(shared, endpoint)
}

/// 开启设备服务；shared 为状态，只对 AT 超时重试，返回严格解析的端点。
fn enable_with_retry(shared: &Arc<Shared>) -> AudioResult<Endpoint>
{
    for attempt in 0..ENABLE_ATTEMPTS
    {
        wait_reboot(shared);
        let request = at::at_request(
            shared,
            at::AT_RECORD_ENABLE,
            &[1],
            Duration::from_secs(ENABLE_TIMEOUT_S),
        );
        match request
        {
            Ok(payload) =>
            {
                lock(&shared.control).device_enabled = true;
                return at::parse_endpoint(&payload);
            }
            Err(AudioError::AtTimeout(_)) if attempt + 1 < ENABLE_ATTEMPTS =>
            {
                thread::sleep(Duration::from_millis(ENABLE_RETRY_GAP_MS));
            }
            Err(AudioError::AtTimeout(_)) =>
            {
                return Err(AudioError::Message(
                    "设备未响应录音服务开启请求：可能仍在重启，请等 3 秒后重试".into(),
                ));
            }
            Err(error) => return Err(error),
        }
    }
    Err(AudioError::Message("录音服务开启未执行".into()))
}

/// 等待设备重启保护；shared 为保护截止时间，保护期内发布固定提示。
fn wait_reboot(shared: &Shared)
{
    let remain =
    {
        let control = lock(&shared.control);
        control
            .reboot_guard
            .map(|until| until.saturating_duration_since(Instant::now()))
    };
    let Some(remain) = remain.filter(|remain| !remain.is_zero())
    else
    {
        lock(&shared.control).reboot_guard = None;
        return;
    };
    emit_audio(
        shared,
        "wifi",
        json!({ "text": "设备正在重启，请稍候…", "ip": "--" }),
    );
    thread::sleep(remain);
    lock(&shared.control).reboot_guard = None;
}

/// 开始一轮录音；shared/mode 为状态与模式，设备未确认启动时关闭新 WAV。
pub(crate) fn start_recording(shared: &Arc<Shared>, mode: u8) -> AudioResult
{
    at::validate_mode(mode)?;
    lock(&shared.control).mode = mode;
    ws::rpc_default(shared, "configure", ws::configure_params(mode))?;
    record::open_wav(shared, mode)?;
    record::set_recording(shared, true);
    let result = start_device_record(shared);
    if let Err(error) = result
    {
        record::set_recording(shared, false);
        record::stop_pcm(shared, false);
        record::close_wav(shared, "启动失败");
        return Err(error);
    }
    emit_audio(shared, "record", json!({ "active": true }));
    Ok(())
}

/// 启动 PCM 后请求设备录音；shared 为状态，返回线程或 RPC 的具体失败。
fn start_device_record(shared: &Arc<Shared>) -> AudioResult
{
    record::start_pcm(shared)?;
    ws::rpc_default(shared, "start_recording", json!({}))?;
    Ok(())
}

/// 正常停止录音；shared 为状态，按 RPC→指标→flush→关文件→事件顺序执行。
pub(crate) fn stop_recording(shared: &Arc<Shared>) -> AudioResult
{
    let response = ws::rpc_default(shared, "stop_recording", json!({}))?;
    record::emit_metrics(shared, true);
    if !record::stop_pcm(shared, true)
    {
        emit_error(shared, "stop", "PCM 消费线程未在 5 秒内退出");
    }
    record::set_recording(shared, false);
    record::close_wav(shared, "停止");
    emit_audio(
        shared,
        "record",
        json!
        ({
            "active": false,
            "complete": record::is_complete(shared),
            "state": response.get("state").cloned().unwrap_or_else(|| json!({})),
        }),
    );
    Ok(())
}

/// 退出录音和设备服务；shared 为状态，本地清理后优先返回 AT 关闭错误。
pub(crate) fn exit(shared: &Arc<Shared>) -> AudioResult
{
    let mut ws_errors = Vec::new();
    if is_recording(shared)
    {
        collect_error(&mut ws_errors, stop_recording(shared));
    }
    if ws::is_connected(shared)
    {
        collect_error(
            &mut ws_errors,
            ws::rpc_default(shared, "exit_recording", json!({})).map(|_| ()),
        );
    }
    let at_error = disable_device(shared, Duration::from_secs(EXIT_DISABLE_TIMEOUT_S)).err();
    ws::close_ws(shared, "连接关闭");
    let _ = playback::stop_http(shared);
    lock(&shared.control).endpoint = None;
    emit_audio(
        shared,
        "connection",
        json!({ "state": "disconnected", "text": "已断开" }),
    );
    if let Some(error) = at_error
    {
        return Err(error);
    }
    match ws_errors.pop()
    {
        Some(error) => Err(error),
        None => Ok(()),
    }
}

/// 收集非致命清理错误；errors/result 为错误列表和刚执行的清理结果。
fn collect_error(errors: &mut Vec<AudioError>, result: AudioResult)
{
    if let Err(error) = result
    {
        errors.push(error);
    }
}

/// 关闭本轮设备服务；shared/timeout 为状态和 AT 超时，未开启时不发送。
fn disable_device(shared: &Shared, timeout: Duration) -> AudioResult
{
    {
        let mut control = lock(&shared.control);
        if !control.device_enabled
        {
            return Ok(());
        }
        control.device_enabled = false;
        control.reboot_guard = Some(Instant::now() + Duration::from_secs(REBOOT_GUARD_S));
    }
    let payload = at::at_request(shared, at::AT_RECORD_ENABLE, &[0], timeout)?;
    at::validate_disabled(&payload)
}

/// 尽力有序清理后关闭设备；shared/require_confirm 决定是否上抛 AT 错误。
fn disable_service(shared: &Arc<Shared>, require_confirm: bool) -> AudioResult
{
    orderly_ws_cleanup(shared);
    let at_error = disable_device(shared, Duration::from_secs(EXIT_DISABLE_TIMEOUT_S)).err();
    ws::close_ws(shared, "连接关闭");
    let _ = playback::stop_http(shared);
    lock(&shared.control).endpoint = None;
    emit_audio(
        shared,
        "connection",
        json!({ "state": "disconnected", "text": "已断开" }),
    );
    if require_confirm
    {
        if let Some(error) = at_error
        {
            return Err(error);
        }
    }
    Ok(())
}

/// 按序发送三个清理 RPC；shared 为状态，单项失败不阻断后续清理。
fn orderly_ws_cleanup(shared: &Arc<Shared>)
{
    if ws::is_connected(shared)
    {
        for command in ["stop_playback", "stop_recording", "exit_recording"]
        {
            let _ = ws::rpc_request(
                shared,
                command,
                json!({}),
                Duration::from_millis(CLEANUP_RPC_TIMEOUT_MS),
            );
        }
    }
    record::stop_pcm(shared, true);
    record::close_wav(shared, "连接关闭");
}

/// 处理串口掉线；shared 为状态，不发 0FEE/00，也不主动关闭 HTTP。
pub(crate) fn on_disconnect(shared: &Arc<Shared>)
{
    at::fail_waiters(shared, "ESP32 已离线");
    ws::close_ws(shared, "连接关闭");
    lock(&shared.control).endpoint = None;
    emit_audio(shared, "wifi", json!({ "text": "ESP32 已离线", "ip": "--" }));
    emit_audio(
        shared,
        "connection",
        json!({ "state": "disconnected", "text": "已断开" }),
    );
}

/// 程序关闭；shared 为状态，忽略设备关闭异常并删除控制器临时 WAV。
pub(crate) fn shutdown(shared: &Arc<Shared>)
{
    if ws::is_connected(shared)
    {
        orderly_ws_cleanup(shared);
    }
    let _ = disable_device(shared, Duration::from_secs(SHUTDOWN_DISABLE_TIMEOUT_S));
    ws::close_ws(shared, "连接关闭");
    let _ = playback::stop_http(shared);
    *lock(&shared.playback.selected) = None;
}
