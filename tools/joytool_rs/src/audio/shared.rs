/* ========================== 音频共享状态框架卡 ==========================
 * 职责：集中控制状态、事件出口、PCM 队列和有界等待，不执行网络或文件业务。
 *
 *   来源（入口 3）              关键链路（本模块）                    去向（出口 3）
 * ① AudioController ─► Shared::new ─► 唯一控制/录音/播放状态 ─► flow/at/ws
 * ② worker/reader ─► emit_audio/emit_task ─► UiEvent ─► root 主线程
 * ③ 慢线程退出 ─► join_bounded ─[线程已结束]─► join ─► 有界等待
 *
 * [前置条件] 业务锁内不做网络或 WAV I/O；PCM 队列固定 512 包
 * 时序：root 调用 → 动作 worker → WS/PCM/HTTP → UiEvent → root 消费
 * ==================================================================== */

use crate::audio::at::{CurveParams, VoiceParams};
use crate::audio::playback::HttpWorker;
use crate::audio::record::{MetricsClock, PcmWorker, WavSlot};
use crate::audio::ws::WsSession;
use crate::events::{TaskEvent, UiEvent, emit};
use crate::serial::SerialSendHandle;
use crossbeam_channel::{Receiver, Sender, bounded};
use jaudio::{RecordStats, SelectedWav};
use serde_json::{Value, json};
use std::collections::HashMap;
use std::net::Ipv4Addr;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex, MutexGuard};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

pub(crate) const ACTION_CAPACITY: usize = 1;
pub(crate) const PCM_CAPACITY: usize = 512;
pub(crate) const JOIN_POLL_MS: u64 = 10;
pub(crate) const RANDOM_ID_BYTES: usize = 16;

pub(crate) type AtReply = Result<Vec<u8>, String>;
pub(crate) type RpcReply = Result<Value, String>;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) struct Endpoint
{
    pub ip: Ipv4Addr,
    pub port: u16,
}

impl Endpoint
{
    /// 生成设备 WS 地址；无参数，返回 0x8FEE 端点对应的 /ws URL。
    pub fn ws_url(&self) -> String
    {
        format!("ws://{}:{}/ws", self.ip, self.port)
    }
}

pub(crate) struct PendingRpc
{
    pub command: String,
    pub response: Sender<RpcReply>,
}

pub(crate) struct ControlState
{
    pub mode: u8,
    pub volume: u8,
    pub voice: VoiceParams,
    pub curve: CurveParams,
    pub endpoint: Option<Endpoint>,
    pub device_enabled: bool,
    pub reboot_guard: Option<Instant>,
    pub ws: Option<Arc<WsSession>>,
    pub ws_reader: Option<JoinHandle<()>>,
}

impl Default for ControlState
{
    /// 建立 Python 对应的默认音频参数；无参数，返回未连接控制状态。
    fn default() -> Self
    {
        Self
        {
            mode: 1,
            volume: 50,
            voice: VoiceParams::default(),
            curve: CurveParams::Default,
            endpoint: None,
            device_enabled: false,
            reboot_guard: None,
            ws: None,
            ws_reader: None,
        }
    }
}

pub(crate) struct PcmLane
{
    pub sender: Sender<Vec<u8>>,
    pub receiver: Receiver<Vec<u8>>,
    pub worker: Mutex<Option<PcmWorker>>,
}

pub(crate) struct RecordLane
{
    pub recording: AtomicBool,
    pub wav: Mutex<Option<WavSlot>>,
    pub stats: Mutex<RecordStats>,
    pub clock: Mutex<MetricsClock>,
}

pub(crate) struct PlaybackLane
{
    pub selected: Mutex<Option<SelectedWav>>,
    pub http: Mutex<Option<HttpWorker>>,
    pub http_bytes: AtomicU64,
}

pub(crate) struct Shared
{
    pub dir: PathBuf,
    pub serial: SerialSendHandle,
    pub ui: Sender<UiEvent>,
    pub control: Mutex<ControlState>,
    pub at_waiters: Mutex<HashMap<u16, Sender<AtReply>>>,
    pub rpc_pending: Mutex<HashMap<String, PendingRpc>>,
    pub pcm: PcmLane,
    pub record: RecordLane,
    pub playback: PlaybackLane,
    pub current_action: Mutex<String>,
    pub action_running: AtomicBool,
    /// 测试用串口硬件替代出口；元组为 AT 命令和原始负载。
    #[cfg(test)]
    pub test_at_sender: Mutex<Option<Sender<(u16, Vec<u8>)>>>,
    pub shutting_down: AtomicBool,
    pub next_ws_id: AtomicU64,
}

impl Shared
{
    /// 建立共享状态；dir 为 WAV 根目录，serial/ui 为 root 提供的两个出口。
    pub(crate) fn new(dir: PathBuf, serial: SerialSendHandle, ui: Sender<UiEvent>) -> Self
    {
        let (sender, receiver) = bounded(PCM_CAPACITY);
        Self
        {
            dir,
            serial,
            ui,
            control: Mutex::new(ControlState::default()),
            at_waiters: Mutex::new(HashMap::new()),
            rpc_pending: Mutex::new(HashMap::new()),
            pcm: PcmLane
            {
                sender,
                receiver,
                worker: Mutex::new(None),
            },
            record: RecordLane
            {
                recording: AtomicBool::new(false),
                wav: Mutex::new(None),
                stats: Mutex::new(RecordStats::default()),
                clock: Mutex::new(MetricsClock::default()),
            },
            playback: PlaybackLane
            {
                selected: Mutex::new(None),
                http: Mutex::new(None),
                http_bytes: AtomicU64::new(0),
            },
            current_action: Mutex::new(String::new()),
            action_running: AtomicBool::new(false),
            #[cfg(test)]
            test_at_sender: Mutex::new(None),
            shutting_down: AtomicBool::new(false),
            next_ws_id: AtomicU64::new(1),
        }
    }

    /// 分配连接代次；无参数，返回单调递增编号，旧 reader 据此退出。
    pub(crate) fn allocate_ws_id(&self) -> u64
    {
        self.next_ws_id.fetch_add(1, Ordering::Relaxed)
    }
}

/// 读取可能中毒的互斥锁；mutex 为状态锁，返回最后一个一致快照。
pub(crate) fn lock<T>(mutex: &Mutex<T>) -> MutexGuard<'_, T>
{
    mutex.lock().unwrap_or_else(|error| error.into_inner())
}

/// 发布可靠音频事件；action 为 Python 事件名，payload 为结构化参数。
pub(crate) fn emit_audio(shared: &Shared, action: &str, payload: Value)
{
    emit(
        &shared.ui,
        UiEvent::Audio
        {
            action: action.to_string(),
            payload,
        },
    );
}

/// 发布动作开始或结束；action 为动作名，finished=false 开始、true 结束。
pub(crate) fn emit_task(shared: &Shared, action: &str, finished: bool)
{
    let event = TaskEvent
    {
        kind: format!("audio/{action}"),
        message: action.to_string(),
        progress: None,
        finished: Some(finished),
    };
    emit(&shared.ui, UiEvent::Task(event));
}

/// 发布具体错误；action 为失败动作，message 已含协议或系统原因。
pub(crate) fn emit_error(shared: &Shared, action: &str, message: &str)
{
    emit_audio(shared, "error", json!({ "action": action, "message": message }));
}

/// 尝试发布高频指标；队列满时丢弃本次快照，下一周期仍会刷新。
pub(crate) fn try_emit_metrics(shared: &Shared, payload: Value)
{
    let event = UiEvent::Audio
    {
        action: "metrics".to_string(),
        payload,
    };
    let _ = shared.ui.try_send(event);
}

/// 等待线程但有明确上限；handle 为待 join 线程，timeout 为最长等待。
/// 已结束返回 Ok；超时返回 Err 并交还原 handle，调用者不得另起同类线程。
pub(crate) fn join_bounded(handle: JoinHandle<()>, timeout: Duration) -> Result<(), JoinHandle<()>>
{
    let deadline = Instant::now() + timeout;
    while !handle.is_finished() && Instant::now() < deadline
    {
        thread::sleep(Duration::from_millis(JOIN_POLL_MS));
    }
    if !handle.is_finished()
    {
        return Err(handle);
    }
    let _ = handle.join();
    Ok(())
}

/// 生成 UUIDv4 形状的 32 位小写随机 hex；无参数，用于 RPC 和 HTTP 独占路径。
pub(crate) fn random_hex() -> String
{
    let mut bytes = rand::random::<[u8; RANDOM_ID_BYTES]>();
    bytes[6] = (bytes[6] & 0x0f) | 0x40;
    bytes[8] = (bytes[8] & 0x3f) | 0x80;
    bytes.iter().map(|byte| format!("{byte:02x}")).collect()
}

/// 返回当前录音是否正在写文件；shared 为状态源，返回原子标志。
pub(crate) fn is_recording(shared: &Shared) -> bool
{
    shared.record.recording.load(Ordering::Acquire)
}
