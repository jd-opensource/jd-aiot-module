/* ========================== AudioController 框架卡 ==========================
 * 职责：无 GUI 音频控制；串口 AT、WS RPC、裸 PCM WAV 与单文件 HTTP 播放。
 *
 *   来源（入口 6）             关键链路（本模块）                     去向（出口 4）
 * ① root 录音/播放 API ─► submit ─[无录音动作运行]─► 单动作 worker ─► flow/playback
 * ② root 普通 AT ─► at::apply/query ─► SerialSendHandle ─► 设备
 * ③ root AT 回包 ─► on_at_frame ─► at_waiters/状态事件 ─► 动作 worker/root
 * ④ WS reader ─► ws::consume_text ─► request_id+command ─► RPC waiter
 *              └─► record::enqueue_pcm ─► 有界 PCM 队列 ─► WAV/统计
 * ⑤ 串口掉线 ─► on_disconnect ─► 关 WS/清端点 ─► UiEvent
 * ⑥ shutdown ─► 唤醒等待 ─► 有序清理 ─► join 动作/WS/PCM/HTTP 线程
 *
 * [前置条件] root 用 serial.subscribe_at() 投递回包；普通 AT 不占录音动作锁
 * 时序：0FEE/01 → 8FEE → /ws → configure → 录音或播放 → 停止 → 0FEE/00
 * 文件职责：at AT | ws RPC | record PCM/WAV | playback HTTP | flow 完整动作
 * ==================================================================== */

mod at;
mod flow;
mod playback;
mod record;
mod shared;
mod ws;

pub use at::{CurveParams, VoiceParams};
pub(crate) use at::quantize_db;

use crate::events::UiEvent;
use crate::serial::SerialSendHandle;
use crossbeam_channel::{Receiver, Sender, bounded};
use std::fmt::{Display, Formatter};
use std::path::{Path, PathBuf};
use std::sync::atomic::Ordering;
use std::sync::{Arc, Mutex};
use std::thread::{self, JoinHandle};
use std::time::Duration;

const SHUTDOWN_ACK_MS: u64 = 20_000;
const SHUTDOWN_JOIN_MS: u64 = 1_000;

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum AudioError
{
    ActionBusy(String),
    QueueFull,
    Shutdown,
    AtTimeout(u16),
    RpcTimeout(String),
    Message(String),
}

pub type AudioResult<T = ()> = Result<T, AudioError>;

enum Action
{
    Enter(u8),
    StartRecording(u8),
    StopRecording,
    Exit,
    SelectWav(PathBuf),
    Play(bool),
    StopPlayback,
    Shutdown(Sender<()>),
}

pub struct AudioController
{
    shared: Arc<shared::Shared>,
    actions: Sender<Action>,
    worker: Mutex<Option<JoinHandle<()>>>,
}

impl Display for AudioError
{
    /// 格式化可直接展示的错误；output 为目标，返回具体动作和协议原因。
    fn fmt(&self, output: &mut Formatter<'_>) -> std::fmt::Result
    {
        match self
        {
            Self::ActionBusy(action) => write!(output, "上一个录音操作（{action}）还没结束，请稍候"),
            Self::QueueFull => output.write_str("音频动作队列已满，请稍候"),
            Self::Shutdown => output.write_str("音频控制器已关闭"),
            Self::AtTimeout(aid) => write!(output, "AT 0x{aid:04X} 响应超时"),
            Self::RpcTimeout(command) => write!(output, "{command} 响应超时"),
            Self::Message(message) => output.write_str(message),
        }
    }
}

impl std::error::Error for AudioError {}

impl From<jaudio::AudioError> for AudioError
{
    /// 保留 jaudio 的具体错误；error 为解析、WAV 或 HTTP 映射失败。
    fn from(error: jaudio::AudioError) -> Self
    {
        Self::Message(error.to_string())
    }
}

impl Action
{
    /// 返回动作目录名；无参数，用于 TaskEvent 和冲突提示。
    fn name(&self) -> &'static str
    {
        match self
        {
            Self::Enter(_) => "enter",
            Self::StartRecording(_) => "start",
            Self::StopRecording => "stop",
            Self::Exit => "exit",
            Self::SelectWav(_) => "select",
            Self::Play(_) => "play",
            Self::StopPlayback => "stop-play",
            Self::Shutdown(_) => "shutdown",
        }
    }
}

/// 分派一个普通动作；shared 为唯一状态源，action 为已从队列取出的动作。
fn execute_action(shared: &Arc<shared::Shared>, action: Action) -> AudioResult
{
    match action
    {
        Action::Enter(mode) => flow::enter(shared, mode),
        Action::StartRecording(mode) => flow::start_recording(shared, mode),
        Action::StopRecording => flow::stop_recording(shared),
        Action::Exit => flow::exit(shared),
        Action::SelectWav(path) => playback::select_wav(shared, &path),
        Action::Play(loop_playback) => playback::play(shared, loop_playback),
        Action::StopPlayback => playback::stop_playback(shared),
        Action::Shutdown(_) => Ok(()),
    }
}

/// 消费动作队列；receiver 为容量 1 的队列，shared 为全部 worker 共享状态。
fn action_task(receiver: Receiver<Action>, shared: Arc<shared::Shared>)
{
    while let Ok(action) = receiver.recv()
    {
        if let Action::Shutdown(done) = action
        {
            flow::shutdown(&shared);
            let _ = done.try_send(());
            break;
        }
        run_one_action(&shared, action);
    }
}

/// 执行并上报一个录音动作；shared 为状态源，完成事件先于最终错误发布。
fn run_one_action(shared: &Arc<shared::Shared>, action: Action)
{
    let name = action.name();
    *shared::lock(&shared.current_action) = name.to_string();
    shared::emit_task(shared, name, false);
    let result = execute_action(shared, action);
    shared::emit_task(shared, name, true);
    shared::lock(&shared.current_action).clear();
    shared.action_running.store(false, Ordering::Release);
    if let Err(error) = result
    {
        shared::emit_error(shared, name, &error.to_string());
    }
}

impl AudioController
{
    /// 创建控制器；dir 为程序目录，serial 为串口发送端，ui 为统一事件出口。
    pub fn new(dir: impl Into<PathBuf>, serial: SerialSendHandle, ui: Sender<UiEvent>) -> AudioResult<Self>
    {
        let shared = Arc::new(shared::Shared::new(dir.into(), serial, ui));
        let (sender, receiver) = bounded(shared::ACTION_CAPACITY);
        let thread_shared = shared.clone();
        let worker = thread::Builder::new()
            .name("joytool-audio-actions".into())
            .spawn(move || action_task(receiver, thread_shared))
            .map_err(|error| AudioError::Message(format!("创建音频动作线程失败: {error}")))?;
        Ok(Self
        {
            shared,
            actions: sender,
            worker: Mutex::new(Some(worker)),
        })
    }

    /// 提交一个录音或播放动作；action 为完整参数，忙时拒绝排队并返回具体动作名。
    fn submit(&self, action: Action) -> AudioResult
    {
        if self.shared.shutting_down.load(Ordering::Acquire)
        {
            return Err(AudioError::Shutdown);
        }
        if self.shared.action_running.swap(true, Ordering::AcqRel)
        {
            let running = shared::lock(&self.shared.current_action).clone();
            let running = if running.is_empty()
            {
                "上一个动作".into()
            }
            else
            {
                running
            };
            let error = AudioError::ActionBusy(running);
            shared::emit_error(&self.shared, action.name(), &error.to_string());
            return Err(error);
        }
        if let Err(error) = self.actions.try_send(action)
        {
            self.shared.action_running.store(false, Ordering::Release);
            let error = match error
            {
                crossbeam_channel::TrySendError::Full(_) => AudioError::QueueFull,
                crossbeam_channel::TrySendError::Disconnected(_) =>
                {
                    AudioError::Message("音频动作线程已退出".into())
                }
            };
            return Err(error);
        }
        Ok(())
    }

    /// 独立执行普通 AT；apply 为具体下发函数，不读取或修改录音动作锁。
    fn execute_at(&self, apply: impl FnOnce(&shared::Shared) -> AudioResult) -> AudioResult
    {
        if self.shared.shutting_down.load(Ordering::Acquire)
        {
            return Err(AudioError::Shutdown);
        }
        apply(&self.shared)
    }

    /// 进入录音服务；mode 为 configure 的 1/2，返回动作是否接受。
    pub fn enter(&self, mode: u8) -> AudioResult
    {
        at::validate_mode(mode)?;
        self.submit(Action::Enter(mode))
    }

    /// 开始一轮录音；mode 为 1=MIC+AEC_REF、2=MIC+AEC_OUT。
    pub fn start_recording(&self, mode: u8) -> AudioResult
    {
        at::validate_mode(mode)?;
        self.submit(Action::StartRecording(mode))
    }

    /// 停止当前录音；无参数，结果经 record/file_closed/metrics 事件返回。
    pub fn stop_recording(&self) -> AudioResult
    {
        self.submit(Action::StopRecording)
    }

    /// 退出 WS 并关闭本轮设备服务；无参数，本地资源总会清理。
    pub fn exit(&self) -> AudioResult
    {
        self.submit(Action::Exit)
    }

    /// 选择单声道 WAV；path 为用户源文件，非 16 kHz 时后台生成临时副本。
    pub fn select_wav(&self, path: impl AsRef<Path>) -> AudioResult
    {
        self.submit(Action::SelectWav(path.as_ref().to_path_buf()))
    }

    /// 播放已选择 WAV；loop_playback=true 时设备循环拉取同一 URL。
    pub fn play(&self, loop_playback: bool) -> AudioResult
    {
        self.submit(Action::Play(loop_playback))
    }

    /// 停止设备播放；无参数，RPC 成败都会关闭临时 HTTP 服务。
    pub fn stop_playback(&self) -> AudioResult
    {
        self.submit(Action::StopPlayback)
    }

    /// 设置音量；volume 必须为 0..100，独立发送并等待 0x8402 回包事件。
    pub fn apply_volume(&self, volume: u8) -> AudioResult
    {
        at::validate_volume(volume)?;
        self.execute_at(|shared| at::apply_volume(shared, volume))
    }

    /// 用 params 当前增益和 curve 当前曲线发一条 0204；返回参数校验或串口发送结果。
    pub fn apply_voice(&self, params: VoiceParams, curve: CurveParams) -> AudioResult
    {
        self.execute_at(|shared| at::apply_voice(shared, params, curve))
    }

    /// 设置灵敏度；wakeup/command 为 ±10 偏移，单位 0.1。
    pub fn apply_sens(&self, wakeup: f32, command: f32) -> AudioResult
    {
        at::validate_sens(wakeup, command)?;
        self.execute_at(|shared| at::apply_sens(shared, wakeup, command))
    }

    /// 查询音量；无参数，仅独立发送 0401，不伪造其它读回。
    pub fn query_all(&self) -> AudioResult
    {
        self.execute_at(at::query_all)
    }

    /// 接收 root 投递的 AT 回包；aid/payload 来自 serial.subscribe_at()。
    pub fn on_at_frame(&self, aid: u16, payload: &[u8])
    {
        at::on_at_frame(&self.shared, aid, payload);
    }

    /// 处理 ESP32 串口掉线；无参数，不发 0FEE/00，也不声称设备服务已关闭。
    pub fn on_disconnect(&self)
    {
        flow::on_disconnect(&self.shared);
    }

    /// 关闭全部资源；无参数，等待有序清理和动作线程结束，重复调用直接返回。
    pub fn shutdown(&self)
    {
        if !self.shared.shutting_down.swap(true, Ordering::AcqRel)
        {
            if self.shared.action_running.load(Ordering::Acquire)
            {
                at::fail_waiters(&self.shared, "程序关闭");
                ws::interrupt(&self.shared, "程序关闭");
            }
            self.send_shutdown();
        }
        let handle = shared::lock(&self.worker).take();
        if let Some(handle) = handle
        {
            let _ = shared::join_bounded(handle, Duration::from_millis(SHUTDOWN_JOIN_MS));
        }
    }

    /// 发送 shutdown 动作并等待完成；无参数，超时后仍由 Drop 释放共享引用。
    fn send_shutdown(&self)
    {
        let (done, wait) = bounded(1);
        if self.actions.send(Action::Shutdown(done)).is_err()
        {
            return;
        }
        let _ = wait.recv_timeout(Duration::from_millis(SHUTDOWN_ACK_MS));
    }
}

impl Drop for AudioController
{
    /// 销毁前关闭后台资源；无参数，所有错误已通过 UiEvent 上报。
    fn drop(&mut self)
    {
        self.shutdown();
    }
}

#[cfg(test)]
mod tests;
