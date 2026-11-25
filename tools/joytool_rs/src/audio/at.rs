/* ========================== 音频 AT 框架卡 ==========================
 * 职责：编码全部普通 AT 与 0FEE，匹配容量 1 的回包等待者并发布响应。
 *
 *   来源（入口 3）             关键链路（本模块）                   去向（出口 3）
 * ① apply/query ─► validate ─► encode_* ─► send_at ─► SerialSendHandle
 * ② enter/disable ─► at_request ─► 0x8FEE waiter ─► 严格端点/关闭校验
 * ③ root AT 回包 ─► on_at_frame ─► try_send/状态映射 ─► waiter/UiEvent
 *
 * [前置条件] 先注册 waiter 再发送；重复回包不得阻塞 root 串口线程
 * 时序：payload 编码 → 完整 AT 帧 → 回包 aid=请求|0x8000 → 状态事件
 * ==================================================================== */

use crate::audio::shared::{AtReply, Endpoint, Shared, emit_audio, lock};
use crate::audio::{AudioError, AudioResult};
use crossbeam_channel::{Receiver, Sender, bounded};
use serde_json::{Value, json};
use std::net::Ipv4Addr;
use std::time::Duration;

pub(crate) const AT_RECORD_ENABLE: u16 = 0x0fee;
const AT_VOLUME_GET: u16 = 0x0401;
const AT_VOLUME_SET: u16 = 0x0402;
const AT_VOICE_PARAMS: u16 = 0x0204;
const AT_SENS_SET: u16 = 0x041e;
const AT_RESPONSE_BIT: u16 = 0x8000;
const AT_HEADER: [u8; 4] = [0x41, 0x54, 0x00, 0x01];
const CURVE_DB_LIMIT: f64 = -1.0;
const DB_SCALE: f64 = 100.0;
const SENS_SCALE: f32 = 10.0;
const CUSTOM_POINTS: usize = 11;

#[derive(Clone, Debug, PartialEq)]
pub struct VoiceParams
{
    pub mic: f32,
    pub aec: f32,
}

#[derive(Clone, Debug, PartialEq)]
pub enum CurveParams
{
    Default,
    Log
    {
        max_db: f64,
        min_db: f64,
        k: f64,
    },
    Custom([f64; CUSTOM_POINTS]),
}

impl Default for VoiceParams
{
    /// 建立 Python 默认语音参数；MIC/AEC 都为 4。
    fn default() -> Self
    {
        Self
        {
            mic: 4.0,
            aec: 4.0,
        }
    }
}

impl Default for CurveParams
{
    /// 默认使用模组内置音量表；无参数。
    fn default() -> Self
    {
        Self::Default
    }
}

/// 校验录音模式；mode 只接受 1/2，失败时不启动动作。
pub(crate) fn validate_mode(mode: u8) -> AudioResult
{
    if mode != 1 && mode != 2
    {
        return Err(AudioError::Message("录音模式仅支持1或2".into()));
    }
    Ok(())
}

/// 校验音量；volume 必须为 0..100。
pub(crate) fn validate_volume(volume: u8) -> AudioResult
{
    if volume > 100
    {
        return Err(AudioError::Message("音量必须在 0..100".into()));
    }
    Ok(())
}

/// 校验两路增益；params 的 MIC/AEC 必须为 0..19 的有限数值。
pub(crate) fn validate_voice(params: &VoiceParams) -> AudioResult
{
    let valid = params.mic.is_finite() && params.aec.is_finite();
    if !valid || !(0.0..=19.0).contains(&params.mic) || !(0.0..=19.0).contains(&params.aec)
    {
        return Err(AudioError::Message("MIC/AEC 增益必须是 0..19 的有限数值".into()));
    }
    Ok(())
}

/// 校验灵敏度；wakeup/command 为浮点偏移，换算后必须在 [-100,100]。
pub(crate) fn validate_sens(wakeup: f32, command: f32) -> AudioResult
{
    if !wakeup.is_finite() || !command.is_finite()
    {
        return Err(AudioError::Message("两路偏移都必须在 ±10 之间".into()));
    }
    let wakeup = (wakeup * SENS_SCALE).round();
    let command = (command * SENS_SCALE).round();
    if !(-100.0..=100.0).contains(&wakeup) || !(-100.0..=100.0).contains(&command)
    {
        return Err(AudioError::Message("两路偏移都必须在 ±10 之间".into()));
    }
    Ok(())
}

/// 校验曲线类型和参数；curve 使用 dB/K 浮点值，失败给出具体参数。
pub(crate) fn validate_curve(curve: &CurveParams) -> AudioResult
{
    match curve
    {
        CurveParams::Default => Ok(()),
        CurveParams::Log
        {
            max_db,
            min_db,
            k,
        } => validate_log_curve(*max_db, *min_db, *k),
        CurveParams::Custom(points) => validate_custom_curve(points),
    }
}

/// 校验对数曲线；max_db/min_db 不超过 -1dB，min 不高于 max，K 非负。
fn validate_log_curve(max_db: f64, min_db: f64, k: f64) -> AudioResult
{
    validate_db(max_db)?;
    validate_db(min_db)?;
    if !k.is_finite()
    {
        return Err(AudioError::Message("系数 K 必须是有限数字".into()));
    }
    if min_db > max_db
    {
        return Err(AudioError::Message("最小 dB 不能高于最大 dB".into()));
    }
    if k < 0.0
    {
        return Err(AudioError::Message("系数 K 不能为负数".into()));
    }
    validate_scaled(k)
}

/// 校验自定义 11 点；points 每项都不超过 -1dB，不要求单调。
fn validate_custom_curve(points: &[f64; CUSTOM_POINTS]) -> AudioResult
{
    for point in points
    {
        validate_db(*point)?;
    }
    Ok(())
}

/// 校验一个 dB 值；value 必须有限、可转 i32 且不超过 -1dB。
fn validate_db(value: f64) -> AudioResult
{
    if !value.is_finite()
    {
        return Err(AudioError::Message("曲线参数必须是有限数字".into()));
    }
    if value > CURVE_DB_LIMIT
    {
        return Err(AudioError::Message(format!(
            "参数 {value:.2} dB 超过上限 -1.00 dB（模组最大增益 14602）"
        )));
    }
    validate_scaled(value)
}

/// 校验百分之一单位换算；value 为源浮点数，溢出 i32 时拒绝。
fn validate_scaled(value: f64) -> AudioResult
{
    let scaled = value * DB_SCALE;
    if scaled < i32::MIN as f64 || scaled > i32::MAX as f64
    {
        return Err(AudioError::Message("曲线参数超出协议数值范围".into()));
    }
    Ok(())
}

/// 把 dB 输入量化为 dB×100 后回填；对齐 Python 的 int(round(value*100))，含半数取偶。
pub(crate) fn quantize_db(value: f64) -> AudioResult<f64>
{
    let scaled = (value * DB_SCALE).round_ties_even();
    if scaled < i32::MIN as f64 || scaled > i32::MAX as f64
    {
        return Err(AudioError::Message("曲线参数超出协议数值范围".into()));
    }
    Ok(scaled / DB_SCALE)
}

/// 编码完整 AT 帧；aid/payload 为命令和负载，返回含 sum8 的字节串。
pub(crate) fn encode_at(aid: u16, payload: &[u8]) -> Vec<u8>
{
    let mut frame = Vec::with_capacity(9 + payload.len());
    frame.extend_from_slice(&AT_HEADER);
    frame.extend_from_slice(&aid.to_be_bytes());
    frame.extend_from_slice(&(payload.len() as u16).to_be_bytes());
    frame.extend_from_slice(payload);
    let checksum = frame.iter().fold(0_u8, |sum, byte| sum.wrapping_add(*byte));
    frame.push(checksum);
    frame
}

/// 编码 041E；wakeup/command 为 ±10 偏移，返回两个有符号字节。
pub(crate) fn encode_sens(wakeup: f32, command: f32) -> [u8; 2]
{
    let wakeup = (wakeup * SENS_SCALE).round() as i8;
    let command = (command * SENS_SCALE).round() as i8;
    [wakeup as u8, command as u8]
}

/// 编码 0204；params/curve 为两路增益和曲线，返回 22/34/66 字节负载。
pub(crate) fn encode_voice_params(params: &VoiceParams, curve: &CurveParams) -> AudioResult<Vec<u8>>
{
    validate_voice(params)?;
    validate_curve(curve)?;
    let size = match curve // 默认、对数、自定义分别追加 0、3、11 个大端定点参数。
    {
        CurveParams::Default => 22,
        CurveParams::Log { .. } => 34,
        CurveParams::Custom(_) => 66,
    };
    let mut payload = Vec::with_capacity(size);
    payload.extend_from_slice(&params.mic.to_be_bytes());
    payload.extend_from_slice(&params.aec.to_be_bytes());
    payload.push(1);
    push_i32(&mut payload, 120_900);
    push_i32(&mut payload, -168_956);
    push_i32(&mut payload, 0);
    append_curve(&mut payload, curve)?;
    Ok(payload)
}

/// 追加一个大端 i32；payload 为目标负载，value 为协议整数。
fn push_i32(payload: &mut Vec<u8>, value: i32)
{
    payload.extend_from_slice(&value.to_be_bytes());
}

/// 追加曲线类型和参数；payload 已有 22 字节固定段，curve 为待编码曲线。
fn append_curve(payload: &mut Vec<u8>, curve: &CurveParams) -> AudioResult
{
    match curve
    {
        CurveParams::Default => payload.push(0),
        CurveParams::Log
        {
            max_db,
            min_db,
            k,
        } =>
        {
            payload.push(1);
            append_scaled(payload, *max_db)?;
            append_scaled(payload, *min_db)?;
            append_scaled(payload, *k)?;
        }
        CurveParams::Custom(points) =>
        {
            payload.push(2);
            for point in points
            {
                append_scaled(payload, *point)?;
            }
        }
    }
    Ok(())
}

/// 追加 dB×100 或 K×100；payload 为曲线段，value 为源浮点数。
fn append_scaled(payload: &mut Vec<u8>, value: f64) -> AudioResult
{
    validate_scaled(value)?;
    push_i32(payload, (value * DB_SCALE).round() as i32);
    Ok(())
}

/// 通过主串口发送 AT；shared 提供 SerialSendHandle，aid/payload 为请求。
pub(crate) fn send_at(shared: &Shared, aid: u16, payload: &[u8]) -> AudioResult
{
    #[cfg(test)]
    {
        let test_sender = lock(&shared.test_at_sender).clone();
        // 测试注入了串口硬件替代出口，直接记录真实实现要发送的请求。
        if let Some(sender) = test_sender
        {
            let _ = sender.send((aid, payload.to_vec()));
            return Ok(());
        }
    }
    let status = shared.serial.query();
    if !status.active || !status.connected
    {
        return Err(AudioError::Message(format!(
            "AT 0x{aid:04X} 发送失败: 串口未连接"
        )));
    }
    if status.passthrough
    {
        return Err(AudioError::Message(format!(
            "AT 0x{aid:04X} 发送失败: 串口透传中"
        )));
    }
    let frame = encode_at(aid, payload);
    let display = format!("PC-TX> {}", hex_upper(&frame));
    shared
        .serial
        .send_display(frame, display)
        .map_err(|error| AudioError::Message(format!("AT 0x{aid:04X} 发送失败: {error}")))
}

/// 转大写空格 HEX；frame 为完整字节串，返回监视日志显示文本。
fn hex_upper(frame: &[u8]) -> String
{
    frame
        .iter()
        .map(|byte| format!("{byte:02X}"))
        .collect::<Vec<_>>()
        .join(" ")
}

/// 注册并等待一个 AT 回包；shared/aid/payload/timeout 为状态、请求和超时。
pub(crate) fn at_request(shared: &Shared, aid: u16, payload: &[u8], timeout: Duration)
-> AudioResult<Vec<u8>>
{
    let response_aid = aid | AT_RESPONSE_BIT;
    let (sender, receiver) = bounded(1);
    register_waiter(shared, response_aid, sender)?;
    let result = send_and_wait_at(shared, aid, payload, timeout, receiver);
    lock(&shared.at_waiters).remove(&response_aid);
    result
}

/// 注册容量 1 的回包通道；shared/aid/sender 为等待表、响应命令和通道。
fn register_waiter(shared: &Shared, aid: u16, sender: Sender<AtReply>) -> AudioResult
{
    let mut waiters = lock(&shared.at_waiters);
    if waiters.contains_key(&aid)
    {
        return Err(AudioError::Message(format!(
            "AT 0x{:04X} 正在等待响应",
            aid ^ AT_RESPONSE_BIT
        )));
    }
    waiters.insert(aid, sender);
    Ok(())
}

/// 发送并接收一个 AT；receiver 为容量 1 通道，返回负载或具体超时/发送错误。
fn send_and_wait_at(
    shared: &Shared,
    aid: u16,
    payload: &[u8],
    timeout: Duration,
    receiver: Receiver<AtReply>,
) -> AudioResult<Vec<u8>>
{
    send_at(shared, aid, payload)?;
    match receiver.recv_timeout(timeout)
    {
        Ok(Ok(payload)) => Ok(payload),
        Ok(Err(message)) => Err(AudioError::Message(message)),
        Err(_) => Err(AudioError::AtTimeout(aid | AT_RESPONSE_BIT)),
    }
}

/// 唤醒全部 AT 等待者；shared 为等待表，reason 为断线或关闭原因。
pub(crate) fn fail_waiters(shared: &Shared, reason: &str)
{
    let waiters = lock(&shared.at_waiters)
        .drain()
        .map(|(_, sender)| sender)
        .collect::<Vec<_>>();
    for sender in waiters
    {
        let _ = sender.try_send(Err(reason.to_string()));
    }
}

/// 严格解析开启端点；payload 必须为 8 字节，返回有效 IPv4 和非零端口。
pub(crate) fn parse_endpoint(payload: &[u8]) -> AudioResult<Endpoint>
{
    let (result, enabled, endpoint) = parse_server_status(payload)?;
    if result != 0 || enabled != 1 || endpoint.ip.is_unspecified() || endpoint.port == 0
    {
        return Err(AudioError::Message(format!(
            "录音服务未开启：result={result}, enabled={enabled}, {}:{}",
            endpoint.ip, endpoint.port
        )));
    }
    Ok(endpoint)
}

/// 解析固定服务状态；payload 为 8FEE，返回 result、enabled 和端点。
fn parse_server_status(payload: &[u8]) -> AudioResult<(u8, u8, Endpoint)>
{
    if payload.len() != 8
    {
        return Err(AudioError::Message(format!(
            "8FEE 长度错误：{}，应为8",
            payload.len()
        )));
    }
    let ip = Ipv4Addr::new(payload[2], payload[3], payload[4], payload[5]);
    let port = u16::from_be_bytes([payload[6], payload[7]]);
    Ok((
        payload[0],
        payload[1],
        Endpoint
        {
            ip,
            port,
        },
    ))
}

/// 校验关闭响应；payload 必须为 result=0、enabled=0 的 8 字节状态。
pub(crate) fn validate_disabled(payload: &[u8]) -> AudioResult
{
    if payload.len() != 8 || payload[0] != 0 || payload[1] != 0
    {
        return Err(AudioError::Message("录音测试服务关闭失败".into()));
    }
    Ok(())
}

/// 下发音量；shared/volume 为状态和 0..100 音量，返回串口入队结果。
pub(crate) fn apply_volume(shared: &Shared, volume: u8) -> AudioResult
{
    validate_volume(volume)?;
    lock(&shared.control).volume = volume;
    send_at(shared, AT_VOLUME_SET, &[volume])
}

/// 将 params 两路增益与 curve 编成一条 0204；shared 指定串口，返回校验或发送结果。
pub(crate) fn apply_voice(shared: &Shared, params: VoiceParams, curve: CurveParams) -> AudioResult
{
    let payload = encode_voice_params(&params, &curve)?; // 编码入口同时检查两路增益与曲线参数。
    send_at(shared, AT_VOICE_PARAMS, &payload)?;
    let mut control = lock(&shared.control); // 只在成功交给串口后保留下发快照，用于显示相应回执。
    control.voice = params;
    control.curve = curve;
    Ok(())
}

/// 下发两路灵敏度；shared/wakeup/command 为状态和偏移，返回串口入队结果。
pub(crate) fn apply_sens(shared: &Shared, wakeup: f32, command: f32) -> AudioResult
{
    validate_sens(wakeup, command)?;
    send_at(shared, AT_SENS_SET, &encode_sens(wakeup, command))
}

/// 查询音量；shared 为串口状态，只发送 0401。
pub(crate) fn query_all(shared: &Shared) -> AudioResult
{
    send_at(shared, AT_VOLUME_GET, &[])
}

/// 处理 root 投递的回包；shared/aid/payload 为状态、响应命令和原始负载。
pub(crate) fn on_at_frame(shared: &Shared, aid: u16, payload: &[u8])
{
    let waiter = lock(&shared.at_waiters).get(&aid).cloned();
    if let Some(waiter) = waiter
    {
        let _ = waiter.try_send(Ok(payload.to_vec()));
    }
    match aid
    {
        0x8401 => on_volume(shared, payload),
        0x8204 => on_voice_params(shared, payload),
        0x841e => on_sens_result(shared, payload),
        _ =>
        {}
    }
}

/// 发布音量读回；shared/payload 为事件出口和 8401 负载。
fn on_volume(shared: &Shared, payload: &[u8])
{
    if let Some(volume) = payload.first()
    {
        emit_audio(shared, "volume", json!({ "value": volume }));
    }
}

/// 发布 0204 结果；shared/payload 为当前参数快照和设备状态。
fn on_voice_params(shared: &Shared, payload: &[u8])
{
    let Some(status) = payload.first().copied()
    else
    {
        return;
    };
    let (voice, curve) =
    {
        let control = lock(&shared.control);
        (control.voice.clone(), control.curve.clone())
    };
    let mut event = status_json(status);
    event["mic"] = json!(voice.mic);
    event["aec"] = json!(voice.aec);
    event["curve"] = json!(curve_name(&curve));
    event["curve_state"] = json!(if status == 0 { "已下发" } else { "下发失败" });
    emit_audio(shared, "voice_params", event);
}

/// 发布灵敏度结果；shared/payload 为事件出口和 841E 状态。
fn on_sens_result(shared: &Shared, payload: &[u8])
{
    if let Some(status) = payload.first()
    {
        let mut event = status_json(*status);
        event["state"] = json!(if *status == 0 { "已下发" } else { "下发失败" });
        emit_audio(shared, "sens", event);
    }
}

/// 生成统一设置状态；status 为设备首字节，返回 ok/status 两个字段。
fn status_json(status: u8) -> Value
{
    json!({ "ok": status == 0, "status": status })
}

/// 返回曲线事件名；curve 为当前待下发曲线，返回稳定字符串。
fn curve_name(curve: &CurveParams) -> &'static str
{
    match curve
    {
        CurveParams::Default => "default",
        CurveParams::Log
        {
            ..
        } => "log",
        CurveParams::Custom(_) => "custom",
    }
}
