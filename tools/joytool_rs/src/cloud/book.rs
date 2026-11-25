/* ========================== 有声书框架卡 ==========================
 * 职责：保存当前书请求，后台完整下载 MP3，并提供播放/PING 状态判断。
 *
 * 来源（入口 5）          关键链路（本模块）                       去向（出口 3）
 * ① AUDIO_BOOK_PLAY ─► BookState::new ─[includeTTS]─► 等待前导 TTS
 * ② 前导完成/免等待 ─► start_download ─► spawn_download ───────► curl/临时 MP3
 * ③ 下载结果 ───────► is_download_stale ─[已停止或换新书]─► 删除，不起播
 * ④ 文件事件 ───────► WaitingPlayback/Playing ─[仅自然结束]─────► finish=true
 * ⑤ 播放时钟 ───────► is_ping_due / note_ping ──────────────────► AUDIO_BOOK_PING
 *
 * [前置条件] 只有当前 id 且仍在 Downloading 的结果可进入等待起播；STOP 使 book=None
 * 时序：PLAY → 下载线程 → 等前音频 → FileStarted → 每秒 PING → FileEnded
 * 文件职责：book.rs 不持有 JoyinsideClient/AudioPlayer，网络只在线程执行。
 * ====================================================================== */

use std::fs::{self, File, OpenOptions};
use std::io;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::mpsc::Sender;
use std::thread;
use std::time::{Duration, Instant};

pub(crate) const BOOK_PING_INTERVAL: Duration = Duration::from_secs(1);
const BOOK_DOWNLOAD_TIMEOUT_SECONDS: &str = "30";
const TEMP_FILE_ATTEMPTS: usize = 128;
const REMOVE_ATTEMPTS: usize = 5;
const REMOVE_RETRY_INTERVAL: Duration = Duration::from_millis(20);
static NEXT_BOOK_FILE: AtomicU64 = AtomicU64::new(0);

#[derive(Clone, Debug, PartialEq, Eq)]
pub(crate) struct BookRequest {
    pub(crate) book_id: String,
    pub(crate) chapter_id: String,
    pub(crate) audio_url: String,
    pub(crate) include_tts: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum BookStage {
    WaitingTts,
    Downloading,
    WaitingPlayback,
    Playing,
}

pub(crate) struct BookState {
    pub(crate) id: u64,
    pub(crate) request: BookRequest,
    pub(crate) stage: BookStage,
    pub(crate) path: Option<PathBuf>,
    next_ping: Instant,
}

pub(crate) struct DownloadEvent {
    pub(crate) book_id: u64,
    result: Option<Result<PathBuf, String>>,
}

impl DownloadEvent {
    pub(crate) fn new(book_id: u64, result: Result<PathBuf, String>) -> Self
    {
        Self { book_id, result: Some(result) }
    }

    /// 主线程领取结果后，文件清理由当前书或播放器负责。
    pub(crate) fn take_result(&mut self) -> Result<PathBuf, String>
    {
        self.result.take().expect("download result consumed once")
    }
}

impl Drop for DownloadEvent {
    fn drop(&mut self)
    {
        // 关闭控制器或丢弃未读通道时，未领取的下载不能留在磁盘。
        if let Some(Ok(path)) = &self.result
        {
            remove_download(path);
        }
    }
}

impl BookStage {
    pub(crate) fn as_str(self) -> &'static str
    {
        match self
        {
            Self::WaitingTts => "waiting_tts",
            Self::Downloading => "downloading",
            Self::WaitingPlayback => "waiting_playback",
            Self::Playing => "playing",
        }
    }
}

impl BookState {
    /// 新 PLAY 总是从等待前导 TTS 开始；include_tts=false 由控制器立即启动。
    pub(crate) fn new(id: u64, request: BookRequest, now: Instant) -> Self
    {
        Self {
            id,
            request,
            stage: BookStage::WaitingTts,
            path: None,
            next_ping: now,
        }
    }

    /// 只有尚未开始且 URL 非空的书能进入下载，重复前导事件直接忽略。
    pub(crate) fn start_download(&mut self) -> bool
    {
        // 已开始或缺少下载地址时不重复上行 PLAY、不创建线程。
        if self.stage != BookStage::WaitingTts || self.request.audio_url.is_empty()
        {
            return false;
        }
        self.stage = BookStage::Downloading;
        true
    }

    /// 下载完成后只进入等待起播，FileStarted 之前不能记播放成功。
    pub(crate) fn prepare_playback(&mut self, path: PathBuf)
    {
        self.path = Some(path);
        self.stage = BookStage::WaitingPlayback;
    }

    /// 文件真实起播或恢复后进入 Playing，并立即安排首次 PING。
    pub(crate) fn start_playing(&mut self, now: Instant)
    {
        self.stage = BookStage::Playing;
        self.next_ping = now;
    }

    /// 书被临时顶替时停止 PING，但保留路径等待恢复。
    pub(crate) fn pause_playing(&mut self)
    {
        if self.stage == BookStage::Playing
        {
            self.stage = BookStage::WaitingPlayback;
        }
    }

    /// 播放中且到达一秒节拍时才需要发送 PING。
    pub(crate) fn is_ping_due(&self, now: Instant) -> bool
    {
        self.stage == BookStage::Playing && now >= self.next_ping
    }

    /// 无论发送结果如何都按一秒目标节奏安排下一次 PING。
    pub(crate) fn note_ping(&mut self, now: Instant)
    {
        self.next_ping = now + BOOK_PING_INTERVAL;
    }
}

/// 停止后 book=None、换新书后 id 不同，两种结果都不得再次起播。
pub(crate) fn is_download_stale(book: Option<&BookState>, id: u64) -> bool
{
    match book
    {
        Some(book) => book.id != id || book.stage != BookStage::Downloading,
        None => true,
    }
}

/// 启动独立下载线程；HTTP 状态和 curl 启动错误都经事件返回主线程。
pub(crate) fn spawn_download(
    id: u64,
    request: BookRequest,
    sender: Sender<DownloadEvent>,
) -> Result<(), String>
{
    thread::Builder::new()
        .name(format!("joyinside-book-{id}"))
        .spawn(move || run_download(id, request, sender))
        .map(|_| ())
        .map_err(|error| format!("创建有声书下载线程失败: {error}"))
}

/// 删除未交给播放器的下载；文件被占用时最多尝试五次。
pub(crate) fn remove_download(path: &Path)
{
    for attempt in 0..REMOVE_ATTEMPTS
    {
        match fs::remove_file(path)
        {
            Ok(()) => return,
            Err(error) if error.kind() == io::ErrorKind::NotFound => return,
            Err(_) if attempt + 1 < REMOVE_ATTEMPTS => thread::sleep(REMOVE_RETRY_INTERVAL),
            Err(_) => return,
        }
    }
}

fn run_download(id: u64, request: BookRequest, sender: Sender<DownloadEvent>)
{
    let result = download_book(&request.audio_url);
    // 发送失败会返回事件；事件 Drop 自动删除未领取的文件。
    let _ = sender.send(DownloadEvent::new(id, result));
}

fn download_book(url: &str) -> Result<PathBuf, String>
{
    let (path, file) = create_book_file()?;
    drop(file);
    // 主 crate 未声明 HTTP 客户端依赖，HTTPS 由 Windows 系统 curl 完成。
    let output = Command::new("curl")
        .args([
            "--silent",
            "--show-error",
            "--fail",
            "--location",
            "--max-time",
            BOOK_DOWNLOAD_TIMEOUT_SECONDS,
            "--proto",
            "=http,https",
            "--proto-redir",
            "=http,https",
            "--output",
        ])
        .arg(&path)
        .arg("--url")
        .arg(url)
        .output()
        .map_err(|error| format!("启动系统 curl 失败: {error}"));
    match output
    {
        Ok(output) if output.status.success() => Ok(path),
        Ok(output) =>
        {
            remove_download(&path);
            Err(String::from_utf8_lossy(&output.stderr).trim().to_string())
        }
        Err(error) =>
        {
            remove_download(&path);
            Err(error)
        }
    }
}

fn create_book_file() -> Result<(PathBuf, File), String>
{
    for _ in 0..TEMP_FILE_ATTEMPTS
    {
        let (path, result) = try_create_book_file();
        match result
        {
            Ok(file) => return Ok((path, file)),
            // 同名旧文件仍存在时换编号，绝不覆盖别的下载。
            Err(error) if error.kind() == io::ErrorKind::AlreadyExists => {}
            Err(error) => return Err(format!("创建有声书临时文件失败: {error}")),
        }
    }
    Err("无法分配有声书临时文件名".to_string())
}

fn try_create_book_file() -> (PathBuf, io::Result<File>)
{
    let id = NEXT_BOOK_FILE.fetch_add(1, Ordering::Relaxed);
    let name = format!("joyinside_book_{}_{}.mp3", std::process::id(), id);
    let path = std::env::temp_dir().join(name);
    let result = OpenOptions::new().write(true).create_new(true).open(&path);
    (path, result)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn request(include_tts: bool) -> BookRequest
    {
        BookRequest {
            book_id: "book-a".into(),
            chapter_id: "chapter-b".into(),
            audio_url: "https://example.invalid/book.mp3".into(),
            include_tts,
        }
    }

    #[test]
    fn stop_or_new_book_makes_download_stale_before_playback()
    {
        let now = Instant::now();
        let mut book = BookState::new(7, request(false), now);
        assert!(book.start_download());
        assert!(!book.start_download());
        assert!(!is_download_stale(Some(&book), 7));
        assert!(is_download_stale(Some(&book), 8));
        assert!(is_download_stale(None, 7));
    }

    #[test]
    fn missing_url_never_starts_and_ping_has_one_second_period()
    {
        let now = Instant::now();
        let mut empty = request(false);
        empty.audio_url.clear();
        let mut waiting = BookState::new(1, empty, now);
        assert!(!waiting.start_download());

        let mut book = BookState::new(2, request(false), now);
        assert!(book.start_download());
        book.prepare_playback(PathBuf::from("book.mp3"));
        assert!(!book.is_ping_due(now));
        book.start_playing(now);
        assert!(book.is_ping_due(now));
        book.note_ping(now);
        assert!(!book.is_ping_due(now));
        assert!(!book.is_ping_due(now + BOOK_PING_INTERVAL - Duration::from_millis(1)));
        assert!(book.is_ping_due(now + BOOK_PING_INTERVAL));
    }

    #[test]
    fn paused_book_stops_ping_and_resumes_without_new_download()
    {
        let now = Instant::now();
        let mut book = BookState::new(3, request(false), now);
        assert!(book.start_download());
        book.prepare_playback(PathBuf::from("book.mp3"));
        book.start_playing(now);
        book.pause_playing();
        assert_eq!(book.stage, BookStage::WaitingPlayback);
        assert!(!book.is_ping_due(now));
        assert!(is_download_stale(Some(&book), 3));
        book.start_playing(now);
        assert_eq!(book.stage, BookStage::Playing);
        assert!(book.is_ping_due(now));
    }

    #[test]
    fn unclaimed_download_drop_deletes_file()
    {
        let (path, file) = create_book_file().unwrap();
        drop(file);
        let mut event = DownloadEvent::new(4, Ok(path.clone()));
        assert_eq!(event.take_result().unwrap(), path);
        remove_download(&path);
        let (second, file) = create_book_file().unwrap();
        drop(file);
        drop(DownloadEvent::new(5, Ok(second.clone())));
        assert!(!second.exists());
    }
}
