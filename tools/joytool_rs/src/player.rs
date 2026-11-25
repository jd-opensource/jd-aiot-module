/* ========================== AudioPlayer 框架卡 ==========================
 * 职责：收集流式 TTS，专用线程独占声卡、播放顶替、书恢复与临时文件。
 * 来源（入口 7）          关键链路（本模块）                              去向（出口 4）
 * ① begin/feed ─► TtsSession ─[达到阈值]─► start_tts ─► 暂停书 ─► 声卡
 * ② play ─► play_tts ─[实际连接解码器]─► TtsPlayStatus              同步返回值
 * ③ play_file ─► request_preview ─► 暂停书/TTS ─► FileStarted/Failed 事件
 * ④ play_book ─► request_book ─[正在播其他音频]─► pending_book      等待事件
 * ⑤ interrupt ─► 停当前音频 ─[有待恢复书]─► start_pending_book      同步返回值
 * ⑥ stop_book/stop/Drop ─► 停 Player 并释放句柄 ─► 有界删除临时文件  同步返回值
 * ⑦ poll_event ─► Started/Paused/Ended/Failed ─────────────────────► 调用方
 * 时序：书下载完成 → 等当前 TTS/试听自然结束 → 起播；被顶替后保留书并恢复。
 * 文件职责：player.rs 公开 API/TTS 缓冲 | player_worker.rs 声卡与文件事件。
 * ========================================================================== */

use rodio::{DeviceSinkBuilder, MixerDeviceSink, Player};
use std::fs::{File, OpenOptions};
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::mpsc::{self, Receiver, RecvTimeoutError, Sender};
use std::sync::{Arc, Condvar, Mutex};
use std::thread::{self, JoinHandle};
use std::time::Duration;

mod worker {
    include!("cloud/player_worker.rs");
}
use worker::{create_temp_file, run_audio_thread};

const TTS_START_THRESHOLD: usize = 8192;
const AUDIO_POLL_INTERVAL: Duration = Duration::from_millis(20);
const TEMP_FILE_ATTEMPTS: usize = 128;
const TEMP_REMOVE_ATTEMPTS: usize = 5;
const TEMP_REMOVE_RETRY_INTERVAL: Duration = Duration::from_millis(20);
static NEXT_TEMP_ID: AtomicU64 = AtomicU64::new(0);

/// 音频线程送往调用方的事件，文件事件总能用路径对应到书或试听。
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum PlayerEvent {
    /// 声卡、流式 TTS 或临时文件清理失败。
    Error(String),
    /// 文件已连接解码器并开始播放；恢复书时也会再次发送。
    FileStarted(PathBuf),
    /// 书被 TTS、试听或打断临时顶替，文件保留且稍后自动恢复。
    FilePaused(PathBuf),
    /// 文件自然播完；主动停止、打开失败和解码失败不产生此事件。
    FileEnded(PathBuf),
    /// 指定文件打开或解码失败；书文件此时已做有界清理。
    FileFailed { path: PathBuf, error: String },
}

/// play 返回时已经确定的本轮 TTS 播放结果，不代表异步入队成功。
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TtsPlayStatus {
    Playing,
    Stopped,
    Empty,
}

#[derive(Default)]
struct SharedTtsState {
    buffered_bytes: usize,
    played: bool,
    round_path: Option<PathBuf>,
}

#[derive(Default)]
struct SharedTts {
    state: Mutex<SharedTtsState>,
}

impl SharedTts {
    fn begin(&self, path: &Path)
    {
        let mut state = self.state.lock().unwrap();
        state.buffered_bytes = 0;
        state.played = false;
        state.round_path = Some(path.to_path_buf());
    }

    fn add_bytes(&self, count: usize)
    {
        self.state.lock().unwrap().buffered_bytes += count;
    }

    fn mark_played(&self, path: &Path)
    {
        let mut state = self.state.lock().unwrap();
        if state.round_path.as_deref() == Some(path)
        {
            state.played = true;
        }
    }

    fn buffered_kb(&self) -> usize
    {
        self.state.lock().unwrap().buffered_bytes / 1024
    }

    fn was_playing(&self) -> bool
    {
        self.state.lock().unwrap().played
    }
}

#[derive(Default)]
struct StreamState {
    written: u64,
    complete: bool,
    stopped: bool,
}

#[derive(Default)]
struct StreamControl {
    state: Mutex<StreamState>,
    changed: Condvar,
}

impl StreamControl {
    fn add_written(&self, count: usize)
    {
        self.state.lock().unwrap().written += count as u64;
        self.changed.notify_all();
    }

    fn finish(&self)
    {
        self.state.lock().unwrap().complete = true;
        self.changed.notify_all();
    }

    fn stop(&self)
    {
        self.state.lock().unwrap().stopped = true;
        self.changed.notify_all();
    }

    fn allow_reading(&self)
    {
        self.state.lock().unwrap().stopped = false;
    }

    fn is_stopped(&self) -> bool
    {
        self.state.lock().unwrap().stopped
    }
}

struct TtsSession {
    path: PathBuf,
    writer: Mutex<File>,
    collected: AtomicUsize,
    started: AtomicBool,
    control: Arc<StreamControl>,
}

impl TtsSession {
    fn create() -> io::Result<Arc<Self>>
    {
        let (path, file) = create_temp_file()?;
        Ok(Arc::new(Self {
            path,
            writer: Mutex::new(file),
            collected: AtomicUsize::new(0),
            started: AtomicBool::new(false),
            control: Arc::new(StreamControl::default()),
        }))
    }

    fn append(&self, data: &[u8]) -> io::Result<()>
    {
        self.collected.fetch_add(data.len(), Ordering::Relaxed);
        let mut writer = self.writer.lock().unwrap();
        writer.write_all(data)?;
        writer.flush()?;
        drop(writer);
        self.control.add_written(data.len());
        Ok(())
    }

    fn collected(&self) -> usize
    {
        self.collected.load(Ordering::Relaxed)
    }

    fn has_started(&self) -> bool
    {
        self.started.load(Ordering::Relaxed)
    }

    fn mark_started(&self)
    {
        self.started.store(true, Ordering::Relaxed);
    }
}

struct GrowingFile {
    file: File,
    control: Arc<StreamControl>,
}

impl GrowingFile {
    fn open(session: &Arc<TtsSession>) -> io::Result<Self>
    {
        Ok(Self {
            file: File::open(&session.path)?,
            control: session.control.clone(),
        })
    }
}

impl Read for GrowingFile {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize>
    {
        if buf.is_empty()
        {
            return Ok(0);
        }
        let position = self.file.stream_position()?;
        let mut state = self.control.state.lock().unwrap();
        while is_waiting_for_bytes(&state, position)
        {
            state = self.control.changed.wait(state).unwrap();
        }
        let stopped = state.stopped;
        let available = state.written.saturating_sub(position);
        drop(state);
        if stopped || available == 0
        {
            return Ok(0);
        }
        let read_len = capped_read_len(available, buf.len());
        self.file.read(&mut buf[..read_len])
    }
}

impl Seek for GrowingFile {
    fn seek(&mut self, position: SeekFrom) -> io::Result<u64>
    {
        self.file.seek(position)
    }
}

enum Command {
    Begin(Option<Arc<TtsSession>>),
    Feed(Arc<TtsSession>),
    Play { session: Arc<TtsSession>, reply: Sender<Result<TtsPlayStatus, String>> },
    PlayFile(PathBuf),
    PlayBook(PathBuf),
    Interrupt(Sender<Result<(), String>>),
    StopBook(Sender<Result<(), String>>),
    Stop(Sender<Result<(), String>>),
    Shutdown(Option<Arc<TtsSession>>),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum PlaybackKind {
    Tts,
    Preview,
    Book,
}

struct Playback {
    player: Player,
    path: PathBuf,
    kind: PlaybackKind,
    stream: Option<Arc<StreamControl>>,
}

/// 独立音频播放器；每个实例拥有自己的音频线程和 mixer。
pub struct AudioPlayer {
    commands: Sender<Command>,
    events: Receiver<PlayerEvent>,
    thread: Option<JoinHandle<()>>,
    current_tts: Arc<Mutex<Option<Arc<TtsSession>>>>,
    active_stream: Arc<Mutex<Option<Arc<StreamControl>>>>,
    shared: Arc<SharedTts>,
}

impl AudioPlayer {
    /// 创建实例并启动专用音频线程；线程创建失败时返回错误字符串。
    pub fn new() -> Result<Self, String>
    {
        let (command_tx, command_rx) = mpsc::channel();
        let (event_tx, event_rx) = mpsc::channel();
        let shared = Arc::new(SharedTts::default());
        let active_stream = Arc::new(Mutex::new(None));
        let worker_shared = shared.clone();
        let worker_active = active_stream.clone();
        let thread = thread::Builder::new()
            .name("joytool-audio".to_string())
            .spawn(move || run_audio_thread(command_rx, event_tx, worker_shared, worker_active))
            .map_err(|error| format!("创建音频线程失败: {error}"))?;
        Ok(Self {
            commands: command_tx,
            events: event_rx,
            thread: Some(thread),
            current_tts: Arc::new(Mutex::new(None)),
            active_stream,
            shared,
        })
    }

    /// 开始新一轮收集；本轮起播标志立即清零，旧轮次保留已起播尾音。
    pub fn begin(&self) -> Result<(), String>
    {
        let session = TtsSession::create()
            .map_err(|error| format!("创建 TTS 临时文件失败: {error}"))?;
        self.shared.begin(&session.path);
        let old = self.current_tts.lock().unwrap().replace(session);
        if let Some(old_session) = &old
        {
            match old_session.has_started()
            {
                true => old_session.control.finish(),
                false => old_session.control.stop(),
            }
        }
        self.send(Command::Begin(old))
    }

    /// 追加 MP3 字节；文件写入成功后唤醒读取，达到 8192 字节后起播。
    pub fn feed(&self, data: &[u8]) -> Result<(), String>
    {
        let session = self.current_or_begin()?;
        if !session.has_started()
        {
            session.control.allow_reading();
        }
        self.shared.add_bytes(data.len());
        let write_result = session.append(data)
            .map_err(|error| format!("写入 TTS 临时文件失败: {error}"));
        self.send(Command::Feed(session))?;
        write_result
    }

    /// 等待音频线程给出真实结果；只有连接解码器成功才返回 Playing。
    pub fn play(&self) -> Result<TtsPlayStatus, String>
    {
        let Some(session) = self.current_session() else {
            return Ok(TtsPlayStatus::Empty);
        };
        if !session.has_started()
        {
            session.control.allow_reading();
        }
        session.control.finish();
        self.exchange(|reply| Command::Play { session, reply })?
    }

    /// 临时打断当前音频；被顶替的书保留文件并立即或稍后恢复。
    pub fn interrupt(&self) -> Result<(), String>
    {
        self.interrupt_streams();
        self.exchange(Command::Interrupt)?
    }

    /// 只停止当前或待恢复的书，不打断正在播放的 TTS 或试听。
    pub fn stop_book(&self) -> Result<(), String>
    {
        self.exchange(Command::StopBook)?
    }

    /// 停止全部播放和待恢复书，等待句柄释放及临时文件有界清理。
    pub fn stop(&self) -> Result<(), String>
    {
        self.interrupt_streams();
        self.exchange(Command::Stop)?
    }

    /// 播放试听文件；FileStarted 之前不得记录试听成功。
    pub fn play_file<P: AsRef<Path>>(&self, path: P) -> Result<(), String>
    {
        self.interrupt_streams();
        self.send(Command::PlayFile(path.as_ref().to_path_buf()))
    }

    /// 播放下载完成的书；当前 TTS 或试听自然结束后才实际起播。
    pub fn play_book<P: AsRef<Path>>(&self, path: P) -> Result<(), String>
    {
        self.send(Command::PlayBook(path.as_ref().to_path_buf()))
    }

    /// 取走一个音频事件；当前没有事件时返回 None。
    pub fn poll_event(&self) -> Option<PlayerEvent>
    {
        self.events.try_recv().ok()
    }

    /// 返回本轮已交给播放器的字节数，单位为 KB。
    pub fn buffered_kb(&self) -> usize
    {
        self.shared.buffered_kb()
    }

    /// 返回本轮是否确实连接过解码器；begin 会清除上一轮标志。
    pub fn tts_was_playing(&self) -> bool
    {
        self.shared.was_playing()
    }

    fn send(&self, command: Command) -> Result<(), String>
    {
        self.commands.send(command).map_err(|_| "音频线程已退出".to_string())
    }

    fn exchange<T>(&self, command: impl FnOnce(Sender<T>) -> Command) -> Result<T, String>
    {
        let (reply, result) = mpsc::channel();
        self.send(command(reply))?;
        result.recv().map_err(|_| "音频线程未返回处理结果".to_string())
    }

    fn current_session(&self) -> Option<Arc<TtsSession>>
    {
        self.current_tts.lock().unwrap().clone()
    }

    fn current_or_begin(&self) -> Result<Arc<TtsSession>, String>
    {
        if let Some(session) = self.current_session()
        {
            return Ok(session);
        }
        self.begin()?;
        self.current_session().ok_or_else(|| "TTS 收集未初始化".to_string())
    }

    fn interrupt_streams(&self)
    {
        if let Some(session) = self.current_session()
        {
            session.control.stop();
        }
        let active = self.active_stream.lock().unwrap().clone();
        if let Some(control) = active
        {
            control.stop();
        }
    }
}

impl Drop for AudioPlayer {
    fn drop(&mut self)
    {
        self.interrupt_streams();
        let session = self.current_tts.lock().unwrap().take();
        let _ = self.commands.send(Command::Shutdown(session));
        if let Some(thread) = self.thread.take()
        {
            let _ = thread.join();
        }
    }
}

fn is_waiting_for_bytes(state: &StreamState, position: u64) -> bool
{
    position >= state.written && !state.complete && !state.stopped
}

fn capped_read_len(available: u64, requested: usize) -> usize
{
    available.min(requested as u64) as usize
}

fn should_start_tts(collected: usize, started: bool, fallback: bool) -> bool
{
    if started || collected == 0
    {
        return false;
    }
    fallback || collected >= TTS_START_THRESHOLD
}
