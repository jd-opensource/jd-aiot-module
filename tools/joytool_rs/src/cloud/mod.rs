/* ========================== CloudController 框架卡 ==========================
 * 职责：无 GUI 地组合 jcloud、AudioPlayer、TTS 合成和有声书后台流程。
 *
 * 来源（入口 6）           关键链路（本模块）                         去向（出口 4）
 * ① load/save/connect ─► 凭据文件/连接 worker ─► fetch_token ─► connect ─► WSS
 * ② send/interrupt ───► JoyinsideClient 命令通道 ───────────────────► WSS TX
 * ③ poll/jcloud event ─► handle_jcloud_event ─► 对话去重/合成/书 ─► UiEvent
 * ④ TTS 参数/文本 ────► SynthState ─► update_voice_config ─► send_tts ─► WSS
 * ⑤ 下载/播放器事件 ─► 等待前音频/Started/Paused/Failed ─► play_book/书状态
 * ⑥ disconnect/shutdown ► 作废旧连接与下载 ─► stop ────────────────► 状态事件
 *
 * [前置条件] 所有可变状态由 poll 调用线程写；worker 只发消息，不碰 UI/播放器
 * 时序：connect → state=true/session ready → TEXT/TTS/BOOK → poll → UiEvent
 * 文件职责：mod.rs 公开 API | dispatch.rs 事件分派 | synth.rs 合成 | book.rs 下载
 * ========================================================================== */

mod book;
mod dispatch;
mod output;
mod synth;

pub use synth::SynthParams;

use crate::events::UiEvent;
use crate::player::AudioPlayer;
use book::{BookState, DownloadEvent};
use crossbeam_channel::Sender;
use jcloud::{load_config, save_config, Config, Credentials, JoyinsideClient, LogLevel};
use output::{emit_dialogue, emit_kind, emit_log, emit_status, AiTextDedup};
use serde_json::json;
use std::collections::VecDeque;
use std::io;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{mpsc, Arc};
use std::thread;
use std::time::Instant;
use synth::{SynthRequest, SynthSave, SynthState};

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct CloudSnapshot {
    pub connected: bool,
    pub connecting: bool,
    pub chat_ready: bool,
    pub can_connect: bool,
    pub can_disconnect: bool,
    pub synthesizing: bool,
    pub book_active: bool,
}

#[derive(Clone, Debug, PartialEq, Eq)]
struct ConnectionKey {
    access_key_id: String,
    app_id: String,
    vendor_id: String,
    sn: String,
}

struct ConnectEvent {
    connection_id: u64,
    result: Result<(), String>,
}

/// 单一状态所有者为调用 poll 的线程；公开方法只排队网络命令和创建 worker。
pub struct CloudController {
    pub(crate) events: Sender<UiEvent>,
    pub(crate) config: Config,
    pub(crate) credentials_path: PathBuf,
    pub(crate) mp3_dir: PathBuf,
    pub(crate) player: AudioPlayer,
    pub(crate) client: Option<Arc<JoyinsideClient>>,
    pub(crate) jcloud_rx: Option<mpsc::Receiver<jcloud::CloudEvent>>,
    pub(crate) download_tx: mpsc::Sender<DownloadEvent>,
    pub(crate) connecting: bool,
    pub(crate) chat_ready: bool,
    pub(crate) reply_inflight: bool,
    pub(crate) dedup: AiTextDedup,
    pub(crate) synth: SynthState,
    pub(crate) book: Option<BookState>,
    pub(crate) next_book_id: u64,
    pub(crate) shutdown: bool,
    connect_tx: mpsc::Sender<ConnectEvent>,
    connect_rx: mpsc::Receiver<ConnectEvent>,
    connect_cancel: Option<Arc<AtomicBool>>,
    download_rx: mpsc::Receiver<DownloadEvent>,
    connection_id: u64,
    last_conn_key: Option<ConnectionKey>,
}

impl CloudController {
    /// 创建控制器；读取指定凭据文件并启动 AudioPlayer，不发起任何网络请求。
    pub fn new(
        events: Sender<UiEvent>,
        credentials_path: impl Into<PathBuf>,
        mp3_dir: impl Into<PathBuf>,
    ) -> Result<Self, String>
    {
        let credentials_path = credentials_path.into();
        let (connect_tx, connect_rx) = mpsc::channel();
        let (download_tx, download_rx) = mpsc::channel();
        Ok(Self {
            events,
            config: load_config(&credentials_path),
            credentials_path,
            mp3_dir: mp3_dir.into(),
            player: AudioPlayer::new()?,
            client: None,
            jcloud_rx: None,
            download_tx,
            connecting: false,
            chat_ready: false,
            reply_inflight: false,
            dedup: AiTextDedup::default(),
            synth: SynthState::new(),
            book: None,
            next_book_id: 0,
            shutdown: false,
            connect_tx,
            connect_rx,
            connect_cancel: None,
            download_rx,
            connection_id: 0,
            last_conn_key: None,
        })
    }

    /// 返回按钮和会话状态快照；connected 直接取 jcloud，不保存第二份真值。
    pub fn snapshot(&self) -> CloudSnapshot
    {
        CloudSnapshot {
            connected: self.is_connected(),
            connecting: self.connecting,
            chat_ready: self.chat_ready,
            can_connect: self.can_connect(),
            can_disconnect: self.can_disconnect(),
            synthesizing: self.synth.is_active(),
            book_active: self.book.is_some(),
        }
    }

    pub fn credentials(&self) -> &Credentials
    {
        &self.config.joyinside
    }

    /// 替换七个界面字段对应的凭据；连接 worker 使用本方法的最新副本。
    pub fn set_credentials(&mut self, credentials: Credentials)
    {
        self.config.joyinside = credentials;
    }

    /// 从构造时指定路径重新读取凭据，读取失败由 jcloud 回退默认值。
    pub fn load_credentials(&mut self)
    {
        self.config = load_config(&self.credentials_path);
        emit_status(&self.events, "凭据已重新加载", "idle");
    }

    /// 把 draft 写入凭据文件；成功更新当前配置，失败返回 I/O 错误并保留原配置供重试。
    pub fn save_credentials(&mut self, draft: Credentials) -> io::Result<()>
    {
        let next = Config { joyinside: draft }; // 独立于当前配置，避免失败的编辑被其他按钮意外保存。
        match save_config(&self.credentials_path, &next)
        {
            Ok(()) =>
            {
                self.config = next;
                emit_status(&self.events, "凭据已保存", "idle");
                Ok(())
            }
            Err(error) =>
            {
                emit_log(&self.events, LogLevel::Error, format!("保存失败: {error}"));
                Err(error)
            }
        }
    }

    /// 仅清除已经保存的 botId，不提交界面其他未保存输入。写文件成功返回 Ok，否则保留源值并报告错误。
    pub fn clear_bot_id(&mut self) -> io::Result<()>
    {
        let previous = std::mem::take(&mut self.config.joyinside.bot_id); // 锁文件导致保存失败时原样恢复。
        match save_config(&self.credentials_path, &self.config)
        {
            Ok(()) =>
            {
                emit_status(&self.events, "botId 已清除, 下次连接自动重新获取", "idle");
                Ok(())
            }
            Err(error) =>
            {
                self.config.joyinside.bot_id = previous;
                emit_status(&self.events, &format!("清除 botId 失败，凭据未更改: {error}"), "err");
                Err(error)
            }
        }
    }

    /// 后台按需 fetch_token 后启动 WSS；重复点击或已连接时直接返回。
    pub fn connect(&mut self) -> Result<(), String>
    {
        // 关闭后的控制器不再创建网络线程。
        if self.shutdown
        {
            return Err("云控制器已关闭".to_string());
        }
        // 正在连接或已连接时不重复获取 token。
        if self.connecting || self.is_connected()
        {
            return Ok(());
        }
        self.prepare_connection_credentials()?;
        self.connection_id += 1;
        self.connecting = true;
        self.chat_ready = false;
        if let Err(error) = self.spawn_connect_worker()
        {
            self.finish_connecting(false);
            self.emit_state();
            return Err(error);
        }
        self.emit_state();
        emit_status(&self.events, "连接中 ...", "busy");
        Ok(())
    }

    /// 立即作废旧连接和下载结果；网络线程退出后也不能再改变按钮或起播。
    pub fn disconnect(&mut self)
    {
        self.finish_connecting(false);
        self.connection_id += 1;
        if let Some(cancel) = self.connect_cancel.take()
        {
            cancel.store(true, Ordering::Release);
        }
        if let Some(client) = self.client.take()
        {
            client.disconnect();
        }
        self.jcloud_rx = None;
        self.chat_ready = false;
        self.reply_inflight = false;
        self.synth.cancel();
        self.cancel_book(false);
        self.report_player(self.player.stop());
        self.emit_state();
        self.emit_synth_state();
        emit_status(&self.events, "已断开", "idle");
    }

    /// 发送顺序固定为 INTERRUPT、session_begin、TEXT chat；不额外要求 chat_ready。
    pub fn send_text(&mut self, text: &str) -> Result<(), String>
    {
        let client = self.require_connected()?;
        let text = text.trim();
        // 空文本静默返回，不产生空报文和对话日志。
        if text.is_empty()
        {
            return Ok(());
        }
        client.send_interrupt().map_err(|error| error.to_string())?;
        client.session_begin().map_err(|error| error.to_string())?;
        client.send_text_chat(text).map_err(|error| error.to_string())?;
        self.reply_inflight = false;
        self.report_player(self.player.begin());
        emit_dialogue(&self.events, "me", format!("[TX] 我: {text}"));
        emit_status(&self.events, "已发送, 等待 AI 回复 ...", "busy");
        Ok(())
    }

    /// 发送云端打断并停止当前本地播放，有声书仍由独立 STOP 控制。
    pub fn interrupt(&mut self) -> Result<(), String>
    {
        let client = self.require_connected()?;
        client.send_interrupt().map_err(|error| error.to_string())?;
        self.report_player(self.player.interrupt());
        self.reply_inflight = false;
        emit_dialogue(&self.events, "sys", "-- 已打断 --");
        emit_status(&self.events, "已打断", "idle");
        Ok(())
    }

    /// 启动单条合成；多行作为一个请求并替换为中文逗号。
    pub fn synthesize(&mut self, text: &str, params: SynthParams) -> Result<(), String>
    {
        let texts = synth::prepare_single(text);
        self.start_synthesis(texts, params, false)
    }

    /// 启动批量合成；逐行 trim、忽略空行并逐条保存。
    pub fn synthesize_batch(&mut self, text: &str, params: SynthParams) -> Result<(), String>
    {
        let texts = synth::prepare_batch(text);
        self.start_synthesis(texts, params, true)
    }

    /// 请求播放最后一次成功保存的 MP3；FileStarted 后才记录试听成功。
    pub fn preview_synthesis(&mut self) -> Result<(), String>
    {
        let path = self.synth.last_path().map(Path::to_path_buf)
            .filter(|path| path.exists())
            .ok_or_else(|| "还没有合成结果, 先点「合成」".to_string())?;
        self.player.play_file(&path).map_err(|error| format!("试听失败: {error}"))
    }

    /// 排空后台消息并执行超时/PING；可由 UI timer 以 50~200 ms 节拍调用。
    pub fn poll(&mut self)
    {
        self.drain_connect_events();
        self.drain_jcloud_events();
        self.drain_download_events();
        self.drain_player_events();
        self.check_synth_timeout();
        self.check_book_ping();
    }

    /// 停止 ping、断开客户端并停音；下载线程结束后结果会被丢弃。
    pub fn shutdown(&mut self)
    {
        // 显式 shutdown 与 Drop 只执行一次。
        if self.shutdown
        {
            return;
        }
        self.shutdown = true;
        self.disconnect();
    }

    pub(crate) fn is_connected(&self) -> bool
    {
        self.client.as_ref().is_some_and(|client| client.is_connected())
    }

    pub(crate) fn emit_state(&self)
    {
        emit_kind(&self.events, "state", json!({
            "connected": self.is_connected(),
            "connecting": self.connecting,
            "chatReady": self.chat_ready,
            "canConnect": self.can_connect(),
            "canDisconnect": self.can_disconnect(),
        }));
    }

    pub(crate) fn emit_synth_state(&self)
    {
        let (index, text, completed) = self.synth.progress();
        emit_kind(&self.events, "synth", json!({
            "active": self.synth.is_active(),
            "lastPath": self.synth.last_path().map(|path| path.display().to_string()),
            "index": index,
            "text": text,
            "completed": completed,
        }));
    }

    pub(crate) fn finish_connecting(&mut self, connected: bool)
    {
        // connect_done 只对应一次真实连接完成或启动失败。
        if !self.connecting
        {
            return;
        }
        self.connecting = false;
        emit_kind(&self.events, "connect_done", json!({"connected": connected}));
    }

    pub(crate) fn report_player(&self, result: Result<(), String>)
    {
        if let Err(error) = result
        {
            emit_dialogue(&self.events, "sys", error);
        }
    }

    pub(crate) fn finish_synth(&mut self)
    {
        let Some(saved) = self.synth.finish_current(&self.mp3_dir) else {
            return;
        };
        self.emit_synth_save(saved);
        let next = self.synth.advance(Instant::now());
        match next
        {
            Some(request) => self.send_synth_request_or_log(request),
            None => self.complete_synthesis(),
        }
        self.emit_synth_state();
    }

    fn can_connect(&self) -> bool
    {
        !self.shutdown && !self.connecting && !self.is_connected()
    }

    fn can_disconnect(&self) -> bool
    {
        !self.shutdown && (self.connecting || self.is_connected())
    }

    fn require_connected(&self) -> Result<Arc<JoyinsideClient>, String>
    {
        self.client.as_ref().filter(|client| client.is_connected()).cloned()
            .ok_or_else(|| "未连接, 请先点「连接」".to_string())
    }

    fn prepare_connection_credentials(&mut self) -> Result<(), String>
    {
        // 设备 SN 是 register 的必需字段，在创建后台线程前检查。
        if self.config.joyinside.sn.trim().is_empty()
        {
            return Err("请先填 sn (在「显示凭据」里填设备 SN/MAC)".to_string());
        }
        let key = ConnectionKey::new(&self.config.joyinside);
        // 仅第二次起更换四元组才清 botId，首次连接信任文件里的值。
        if self.last_conn_key.as_ref().is_some_and(|last| last != &key)
        {
            self.config.joyinside.bot_id.clear();
            emit_kind(&self.events, "token_clear", json!({}));
            emit_dialogue(&self.events, "sys", "检测到凭证变更, 清除旧 botId 重新获取 ...");
            if let Err(error) = save_config(&self.credentials_path, &self.config) // 产品已换，当前连接不得再用旧值，但需要提示文件未更新。
            {
                emit_log(&self.events, LogLevel::Warning, format!("旧 botId 已从本次连接清除，凭据文件更新失败: {error}"));
            }
        }
        self.last_conn_key = Some(key);
        Ok(())
    }

    fn spawn_connect_worker(&mut self) -> Result<(), String>
    {
        let (client, receiver) = JoyinsideClient::new(self.config.joyinside.clone());
        let client = Arc::new(client);
        self.client = Some(Arc::clone(&client));
        self.jcloud_rx = Some(receiver);
        let sender = self.connect_tx.clone();
        let connection_id = self.connection_id;
        let cancel = Arc::new(AtomicBool::new(false));
        self.connect_cancel = Some(Arc::clone(&cancel));
        thread::Builder::new().name("joyinside-connect".into())
            .spawn(move || run_connect(client, sender, connection_id, cancel))
            .map(|_| ()).map_err(|error| {
                self.client = None;
                self.jcloud_rx = None;
                self.connect_cancel = None;
                format!("创建连接线程失败: {error}")
            })
    }

    fn start_synthesis(
        &mut self,
        texts: VecDeque<String>,
        params: SynthParams,
        batch: bool,
    ) -> Result<(), String>
    {
        // 防重入优先于连接检查，避免批量进行中出现误导性的未连接提示。
        if self.synth.is_active()
        {
            return Err("合成进行中, 请等待完成".to_string());
        }
        let _ = self.require_connected()?;
        // 单条/批量空文本使用各自提示。
        if texts.is_empty()
        {
            let message = if batch { "批量合成: 每行一条文本" } else { "请输入要合成的文本" };
            return Err(message.to_string());
        }
        if batch
        {
            emit_dialogue(&self.events, "sys", format!("批量合成 {} 条 ...", texts.len()));
        }
        let request = self.synth.start(texts, params, Instant::now());
        // 非空队列一定产生首条请求。
        let request = request.ok_or_else(|| "合成队列为空".to_string())?;
        if let Err(error) = self.send_synth_request(request)
        {
            self.synth.cancel();
            self.emit_synth_state();
            return Err(error);
        }
        self.emit_synth_state();
        Ok(())
    }

    fn send_synth_request(&self, request: SynthRequest) -> Result<(), String>
    {
        let client = self.require_connected()?;
        client.update_voice_config(request.params.voice_config()).map_err(|error| error.to_string())?;
        client.send_tts_synthesis(
            request.text.clone(),
            request.params.pitch,
            request.params.emotion.clone(),
        ).map_err(|error| error.to_string())?;
        self.emit_synth_progress(&request);
        Ok(())
    }

    fn send_synth_request_or_log(&mut self, request: SynthRequest)
    {
        if let Err(error) = self.send_synth_request(request)
        {
            emit_log(&self.events, LogLevel::Error, format!("合成发送失败: {error}"));
            self.synth.cancel();
            emit_status(&self.events, "合成发送失败", "err");
        }
    }

    fn emit_synth_progress(&self, request: &SynthRequest)
    {
        let log_text = prefix_chars(&request.text, 24);
        let status_text = prefix_chars(&request.text, 18);
        emit_dialogue(&self.events, "sys", format!("合成[{}]: {log_text}", request.index));
        emit_status(&self.events, format!("合成中 {}: {status_text} ...", request.index), "busy");
    }

    fn emit_synth_save(&self, saved: SynthSave)
    {
        match saved
        {
            SynthSave::Empty { index } => emit_dialogue(
                &self.events,
                "sys",
                format!("合成[{index}] 无音频返回 (检查参数/服务端)"),
            ),
            SynthSave::Saved { index, path, bytes } => self.emit_saved_file(index, path, bytes),
            SynthSave::Failed { index, error } => emit_dialogue(
                &self.events,
                "sys",
                format!("合成[{index}] 保存失败: {error}"),
            ),
        }
    }

    /// 按 index 显示本条合成结果，path 为成功文件，bytes 为实际写出的完整字节数。
    fn emit_saved_file(&self, index: usize, path: PathBuf, bytes: u64)
    {
        emit_dialogue(
            &self.events,
            "sys",
            format!("合成[{index}] 已保存: {} ({} KB)", path.display(), bytes / 1024),
        );
        let name = path.file_name().unwrap_or_default().to_string_lossy();
        emit_status(&self.events, format!("已保存: {name}"), "ok");
    }

    fn complete_synthesis(&self)
    {
        emit_status(&self.events, "完成", "ok");
        emit_dialogue(
            &self.events,
            "sys",
            format!("合成完成, 文件目录: {}", self.mp3_dir.display()),
        );
        self.emit_synth_state();
    }

    fn drain_jcloud_events(&mut self)
    {
        let mut pending = Vec::new();
        if let Some(receiver) = &self.jcloud_rx
        {
            while let Ok(event) = receiver.try_recv()
            {
                pending.push(event);
            }
        }
        for event in pending
        {
            self.handle_jcloud_event(event);
        }
    }

    fn drain_connect_events(&mut self)
    {
        while let Ok(event) = self.connect_rx.try_recv()
        {
            self.handle_connect_event(event);
        }
    }

    fn handle_connect_event(&mut self, event: ConnectEvent)
    {
        // 旧 worker 晚到的结果不能改变新连接或手动断开后的按钮。
        if event.connection_id != self.connection_id
        {
            return;
        }
        match event.result
        {
            Ok(()) => emit_status(&self.events, "WSS 连接中, 等待会话就绪 ...", "busy"),
            Err(error) =>
            {
                emit_log(&self.events, LogLevel::Error, format!("连接失败: {error}"));
                self.finish_connecting(false);
                self.emit_state();
            }
        }
    }

    fn check_synth_timeout(&mut self)
    {
        // 只在当前条最近一帧超过 5 秒时保存并推进。
        if !self.synth.is_timed_out(Instant::now())
        {
            return;
        }
        emit_dialogue(
            &self.events,
            "sys",
            format!("合成[{}] 超时(5s 无音频), 结束本条", self.synth.current_index()),
        );
        self.finish_synth();
    }
}

impl ConnectionKey {
    fn new(credentials: &Credentials) -> Self
    {
        Self {
            access_key_id: credentials.access_key_id.clone(),
            app_id: credentials.app_id.clone(),
            vendor_id: credentials.vendor_id.clone(),
            sn: credentials.sn.clone(),
        }
    }
}

impl Drop for CloudController {
    fn drop(&mut self)
    {
        self.shutdown();
    }
}

fn run_connect(
    client: Arc<JoyinsideClient>,
    sender: mpsc::Sender<ConnectEvent>,
    connection_id: u64,
    cancel: Arc<AtomicBool>,
)
{
    let result = connect_client(&client, &cancel);
    let _ = sender.send(ConnectEvent { connection_id, result });
}

fn connect_client(client: &JoyinsideClient, cancel: &AtomicBool) -> Result<(), String>
{
    // 已取消时不再发起 HTTP；fetch 期间取消则在返回后阻止 WSS。
    if cancel.load(Ordering::Acquire)
    {
        return Ok(());
    }
    if client.credentials().bot_id.is_empty()
    {
        client.fetch_token().map_err(|error| error.to_string())?;
    }
    if cancel.load(Ordering::Acquire)
    {
        return Ok(());
    }
    client.connect().map_err(|error| error.to_string())?;
    // connect 与 disconnect 同时发生时，补发一次关闭命令给新 WSS worker。
    if cancel.load(Ordering::Acquire)
    {
        client.disconnect();
    }
    Ok(())
}

fn prefix_chars(text: &str, count: usize) -> String
{
    text.chars().take(count).collect()
}
