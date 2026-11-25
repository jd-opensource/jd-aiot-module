use std::io::ErrorKind;
use std::net::{SocketAddr, TcpStream, ToSocketAddrs};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{mpsc, Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

use tungstenite::client::IntoClientRequest;
use tungstenite::client_tls;
use tungstenite::stream::MaybeTlsStream;
use tungstenite::{Message, WebSocket};

use crate::auth::{fetch_token_with_logger as fetch_token_http, signed_ws_uri, TokenPair};
use crate::config::Credentials;
use crate::error::{JcloudError, Result};
use crate::event::{CloudEvent, Direction, FrameEvent, LogLevel, TtsEvent};
use crate::protocol::{self, VoiceConfig};
use crate::util;

const WS_CONNECT_TIMEOUT: Duration = Duration::from_secs(5);
const WS_PING_INTERVAL: Duration = Duration::from_secs(15);
const WS_PONG_TIMEOUT: Duration = Duration::from_secs(10);
const WS_READ_TICK: Duration = Duration::from_millis(100);
const MID_BYTES: usize = 16;

type Socket = WebSocket<MaybeTlsStream<TcpStream>>;
type Callback = dyn Fn(&CloudEvent) + Send + Sync + 'static;

#[derive(Debug)]
enum Command {
    SessionBegin,
    Interrupt,
    TextToSpeech(String),
    TextChat(String),
    VoiceConfig(VoiceConfig),
    TtsSynthesis {
        text: String,
        pitch: Option<f64>,
        emotion: Option<String>,
    },
    BookPlay {
        book_id: String,
        chapter_id: String,
    },
    BookStop {
        book_id: String,
        chapter_id: String,
        progress: u64,
        finish: bool,
    },
    BookPing,
    Disconnect,
}

struct Control {
    sender: Mutex<Option<mpsc::Sender<Command>>>,
    connected: AtomicBool,
    running: AtomicBool,
}

#[derive(Clone)]
struct EventDispatcher {
    sender: mpsc::Sender<CloudEvent>,
    callback: Option<Arc<Callback>>,
}

/// 无线 GUI 依赖的 JOYINSIDE 客户端；网络回调在连接线程执行。
pub struct JoyinsideClient {
    credentials: Arc<Mutex<Credentials>>,
    control: Arc<Control>,
    events: EventDispatcher,
}

struct Worker {
    credentials: Arc<Mutex<Credentials>>,
    control: Arc<Control>,
    events: EventDispatcher,
    receiver: mpsc::Receiver<Command>,
    mid: String,
    last_ping: Instant,
    ping_sent_at: Option<Instant>,
}

impl EventDispatcher {
    fn emit(&self, event: CloudEvent) {
        let _ = self.sender.send(event.clone());
        if let Some(callback) = &self.callback {
            callback(&event);
        }
    }

    fn log(&self, level: LogLevel, message: impl Into<String>) {
        self.emit(CloudEvent::Log {
            level,
            message: message.into(),
        });
    }
}

impl JoyinsideClient {
    /// 创建客户端和事件通道；调用方可在任意线程轮询 Receiver。
    pub fn new(credentials: Credentials) -> (Self, mpsc::Receiver<CloudEvent>) {
        Self::build(credentials, None)
    }

    /// 创建带回调的客户端；回调和事件通道都会收到每份事件。
    pub fn with_callback<F>(credentials: Credentials, callback: F) -> (Self, mpsc::Receiver<CloudEvent>)
    where
        F: Fn(&CloudEvent) + Send + Sync + 'static,
    {
        Self::build(credentials, Some(Arc::new(callback)))
    }

    fn build(
        credentials: Credentials,
        callback: Option<Arc<Callback>>,
    ) -> (Self, mpsc::Receiver<CloudEvent>) {
        let (sender, receiver) = mpsc::channel();
        let client = Self {
            credentials: Arc::new(Mutex::new(credentials)),
            control: Arc::new(Control {
                sender: Mutex::new(None),
                connected: AtomicBool::new(false),
                running: AtomicBool::new(false),
            }),
            events: EventDispatcher { sender, callback },
        };
        (client, receiver)
    }

    /// 同步执行 getToken 和 register，成功后更新 botId 并发出 Token 事件。
    pub fn fetch_token(&self) -> Result<TokenPair> {
        let pair = {
            let mut credentials = lock(&self.credentials);
            fetch_token_http(&mut credentials, |message| {
                self.events.log(LogLevel::Info, message);
            })?
        };
        self.events.emit(CloudEvent::Token {
            access_token: pair.access_token.clone(),
            bot_id: pair.bot_id.clone(),
        });
        self.events.log(LogLevel::Info, format!("botId={}", pair.bot_id));
        Ok(pair)
    }

    pub fn credentials(&self) -> Credentials {
        lock(&self.credentials).clone()
    }

    /// 启动唯一连接线程；线程已运行时重复调用直接返回。
    pub fn connect(&self) -> Result<()> {
        if self.control.running.swap(true, Ordering::AcqRel) {
            return Ok(());
        }
        let (sender, receiver) = mpsc::channel();
        *lock(&self.control.sender) = Some(sender);
        let worker = Worker {
            credentials: Arc::clone(&self.credentials),
            control: Arc::clone(&self.control),
            events: self.events.clone(),
            receiver,
            mid: String::new(),
            last_ping: Instant::now(),
            ping_sent_at: None,
        };
        if let Err(error) = thread::Builder::new()
            .name("joyinside-ws".into())
            .spawn(move || worker.run())
        {
            *lock(&self.control.sender) = None;
            self.control.running.store(false, Ordering::Release);
            return Err(JcloudError::transport(error.to_string()));
        }
        Ok(())
    }

    /// 通知连接线程关闭，不在调用线程等待网络操作。
    pub fn disconnect(&self) {
        self.control.connected.store(false, Ordering::Release);
        let sender = lock(&self.control.sender).clone();
        if let Some(sender) = sender {
            let _ = sender.send(Command::Disconnect);
        }
    }

    pub fn is_connected(&self) -> bool {
        self.control.connected.load(Ordering::Acquire)
    }

    pub fn session_begin(&self) -> Result<()> {
        self.send_command(Command::SessionBegin)
    }

    pub fn send_interrupt(&self) -> Result<()> {
        self.send_command(Command::Interrupt)
    }

    pub fn send_text_to_speech(&self, text: impl Into<String>) -> Result<()> {
        self.send_command(Command::TextToSpeech(text.into()))
    }

    pub fn send_text_chat(&self, text: impl Into<String>) -> Result<()> {
        self.send_command(Command::TextChat(text.into()))
    }

    pub fn update_voice_config(&self, config: VoiceConfig) -> Result<()> {
        self.send_command(Command::VoiceConfig(config))
    }

    pub fn send_tts_synthesis(
        &self,
        text: impl Into<String>,
        pitch: Option<f64>,
        emotion: Option<String>,
    ) -> Result<()> {
        self.send_command(Command::TtsSynthesis {
            text: text.into(),
            pitch,
            emotion,
        })
    }

    pub fn book_play(&self, book_id: impl Into<String>, chapter_id: impl Into<String>) -> Result<()> {
        self.send_command(Command::BookPlay {
            book_id: book_id.into(),
            chapter_id: chapter_id.into(),
        })
    }

    pub fn book_stop(
        &self,
        book_id: impl Into<String>,
        chapter_id: impl Into<String>,
        progress: u64,
        finish: bool,
    ) -> Result<()> {
        self.send_command(Command::BookStop {
            book_id: book_id.into(),
            chapter_id: chapter_id.into(),
            progress,
            finish,
        })
    }

    pub fn book_ping(&self) -> Result<()> {
        self.send_command(Command::BookPing)
    }

    fn send_command(&self, command: Command) -> Result<()> {
        if !self.is_connected() {
            self.events.log(LogLevel::Warning, "not connected; outgoing message dropped");
            return Err(JcloudError::NotConnected);
        }
        let sender = lock(&self.control.sender).clone().ok_or(JcloudError::NotConnected)?;
        sender.send(command).map_err(|_| JcloudError::NotConnected)
    }
}

impl Drop for JoyinsideClient {
    fn drop(&mut self) {
        self.disconnect();
    }
}

impl Worker {
    fn run(mut self) {
        match self.open_socket() {
            Ok(mut socket) => {
                if let Err(error) = self.run_connected(&mut socket) {
                    self.events.log(LogLevel::Error, format!("WSS error: {error}"));
                }
                let _ = socket.close(None);
            }
            Err(error) => {
                self.events.log(LogLevel::Error, format!("connect failed: {error}"));
            }
        }
        self.finish();
    }

    fn open_socket(&self) -> Result<Socket> {
        let uri = signed_ws_uri(&lock(&self.credentials))?;
        self.events.log(LogLevel::Info, "WSS connecting ...");
        let request = uri.into_client_request()?;
        let address = socket_address(&request.uri())?;
        let tcp = TcpStream::connect_timeout(&address, WS_CONNECT_TIMEOUT)?;
        tcp.set_read_timeout(Some(WS_CONNECT_TIMEOUT))?;
        tcp.set_write_timeout(Some(WS_CONNECT_TIMEOUT))?;
        let (mut socket, _) = client_tls(request, tcp)
            .map_err(|error| JcloudError::transport(error.to_string()))?;
        set_socket_timeout(&mut socket, WS_READ_TICK)?;
        Ok(socket)
    }

    fn run_connected(&mut self, socket: &mut Socket) -> Result<()> {
        self.control.connected.store(true, Ordering::Release);
        self.events.emit(CloudEvent::State { connected: true });
        self.events.log(LogLevel::Info, "WebSocket connected");
        self.begin_session(socket)?;
        self.run_loop(socket)
    }

    fn run_loop(&mut self, socket: &mut Socket) -> Result<()> {
        loop {
            if !self.process_commands(socket)? {
                return Ok(());
            }
            self.maintain_heartbeat(socket)?;
            match socket.read() {
                Ok(message) => self.on_socket_message(socket, message)?,
                Err(tungstenite::Error::Io(error)) if is_timeout(&error) => {}
                Err(tungstenite::Error::ConnectionClosed | tungstenite::Error::AlreadyClosed) => {
                    return Ok(());
                }
                Err(error) => return Err(error.into()),
            }
        }
    }

    fn process_commands(&mut self, socket: &mut Socket) -> Result<bool> {
        loop {
            match self.receiver.try_recv() {
                Ok(command) => {
                    if !self.handle_command(socket, command)? {
                        return Ok(false);
                    }
                }
                Err(mpsc::TryRecvError::Empty) => return Ok(true),
                Err(mpsc::TryRecvError::Disconnected) => return Ok(false),
            }
        }
    }

    fn handle_command(&mut self, socket: &mut Socket, command: Command) -> Result<bool> {
        match command {
            Command::SessionBegin => self.begin_session(socket)?,
            Command::Interrupt => self.send_interrupt(socket)?,
            Command::TextToSpeech(text) => {
                let mid = self.mid.clone();
                self.send_value(socket, protocol::text_to_speech_message(&mid, &text))?;
            }
            Command::TextChat(text) => {
                let mid = util::random_hex(MID_BYTES);
                self.send_value(socket, protocol::text_chat_message(&mid, &text))?;
            }
            Command::VoiceConfig(config) => {
                let mid = self.mid.clone();
                self.send_value(socket, protocol::voice_config_message(&mid, &config))?;
            }
            Command::TtsSynthesis {
                text,
                pitch,
                emotion,
            } => self.send_tts_synthesis(socket, &text, pitch, emotion.as_deref())?,
            Command::BookPlay { book_id, chapter_id } => {
                self.send_book_play(socket, &book_id, &chapter_id)?;
            }
            Command::BookStop {
                book_id,
                chapter_id,
                progress,
                finish,
            } => {
                self.send_book_stop(socket, &book_id, &chapter_id, progress, finish)?;
            }
            Command::BookPing => self.send_book_ping(socket)?,
            Command::Disconnect => return Ok(false),
        }
        Ok(true)
    }

    fn send_tts_synthesis(
        &mut self,
        socket: &mut Socket,
        text: &str,
        pitch: Option<f64>,
        emotion: Option<&str>,
    ) -> Result<()> {
        let mid = util::random_hex(MID_BYTES);
        let message = protocol::tts_synthesis_message(&mid, text, pitch, emotion);
        self.send_value(socket, message)
    }

    fn send_book_play(
        &mut self,
        socket: &mut Socket,
        book_id: &str,
        chapter_id: &str,
    ) -> Result<()> {
        let mid = self.mid.clone();
        let timestamp = util::timestamp_ms();
        let message = protocol::book_play_message(&mid, book_id, chapter_id, &timestamp);
        self.send_value(socket, message)
    }

    fn send_book_ping(&mut self, socket: &mut Socket) -> Result<()> {
        let mid = self.mid.clone();
        let timestamp = util::timestamp_ms();
        let message = protocol::book_ping_message(&mid, &timestamp);
        self.send_value(socket, message)
    }

    fn begin_session(&mut self, socket: &mut Socket) -> Result<()> {
        self.mid = util::random_hex(MID_BYTES);
        let credentials = lock(&self.credentials).clone();
        let message = protocol::session_begin_message(&self.mid, &credentials, util::timestamp_seconds());
        self.send_value(socket, message)
    }

    fn send_interrupt(&mut self, socket: &mut Socket) -> Result<()> {
        let mid = self.mid.clone();
        for message in protocol::interrupt_messages(&mid) {
            self.send_value(socket, message)?;
        }
        Ok(())
    }

    fn send_book_stop(
        &mut self,
        socket: &mut Socket,
        book_id: &str,
        chapter_id: &str,
        progress: u64,
        finish: bool,
    ) -> Result<()> {
        let mid = self.mid.clone();
        let timestamp = util::timestamp_ms();
        let message = protocol::book_stop_message(
            &mid,
            book_id,
            chapter_id,
            progress,
            finish,
            &timestamp,
        );
        self.send_value(socket, message)
    }

    fn send_value(&mut self, socket: &mut Socket, value: serde_json::Value) -> Result<()> {
        socket.send(Message::Text(value.to_string()))?;
        self.events.emit(CloudEvent::Frame(protocol::outgoing_frame(&value)?));
        Ok(())
    }

    fn maintain_heartbeat(&mut self, socket: &mut Socket) -> Result<()> {
        if let Some(sent_at) = self.ping_sent_at {
            if sent_at.elapsed() > WS_PONG_TIMEOUT {
                return Err(JcloudError::transport("WebSocket pong timeout"));
            }
        }
        if self.last_ping.elapsed() < WS_PING_INTERVAL {
            return Ok(());
        }
        socket.send(Message::Ping(Vec::new()))?;
        self.last_ping = Instant::now();
        self.ping_sent_at = Some(self.last_ping);
        Ok(())
    }

    fn on_socket_message(&mut self, socket: &mut Socket, message: Message) -> Result<()> {
        match message {
            Message::Text(text) => self.on_text(&text),
            Message::Binary(data) => self.on_binary(data),
            Message::Ping(payload) => socket.send(Message::Pong(payload))?,
            Message::Pong(_) => self.ping_sent_at = None,
            Message::Close(_) => return Err(JcloudError::transport("server closed WebSocket")),
            Message::Frame(_) => {}
        }
        Ok(())
    }

    fn on_text(&mut self, text: &str) {
        match protocol::parse_incoming_text(text) {
            Ok(parsed) => {
                self.events.emit(CloudEvent::Frame(parsed.frame));
                for event in parsed.events {
                    self.events.emit(event);
                }
            }
            Err(error) => {
                self.events.log(LogLevel::Warning, format!("JSON parse failed: {error}"));
            }
        }
    }

    fn on_binary(&mut self, data: Vec<u8>) {
        let size = data.len();
        let frame = FrameEvent {
            direction: Direction::Rx,
            content_type: "BINARY".into(),
            summary: format!("TTS mp3 {size} bytes"),
            raw: format!("<binary {size} bytes>"),
            data: Some(data.clone()),
        };
        self.events.emit(CloudEvent::Frame(frame));
        self.events.emit(CloudEvent::Tts(TtsEvent::Audio { data }));
    }

    fn finish(self) {
        self.control.connected.store(false, Ordering::Release);
        *lock(&self.control.sender) = None;
        self.events.emit(CloudEvent::State { connected: false });
        self.control.running.store(false, Ordering::Release);
    }
}

fn socket_address(uri: &tungstenite::http::Uri) -> Result<SocketAddr> {
    let host = uri
        .host()
        .ok_or_else(|| JcloudError::protocol("WSS URI lacks host"))?;
    let port = uri.port_u16().unwrap_or(443);
    let mut addresses = (host, port).to_socket_addrs()?;
    addresses
        .next()
        .ok_or_else(|| JcloudError::transport("DNS returned no socket address"))
}

fn set_socket_timeout(socket: &mut Socket, timeout: Duration) -> Result<()> {
    match socket.get_mut() {
        MaybeTlsStream::Plain(stream) => stream.set_read_timeout(Some(timeout))?,
        MaybeTlsStream::NativeTls(stream) => stream.get_ref().set_read_timeout(Some(timeout))?,
        _ => return Err(JcloudError::transport("unsupported WebSocket stream")),
    }
    Ok(())
}

fn is_timeout(error: &std::io::Error) -> bool {
    matches!(error.kind(), ErrorKind::WouldBlock | ErrorKind::TimedOut)
}

fn lock<T>(mutex: &Mutex<T>) -> std::sync::MutexGuard<'_, T> {
    mutex.lock().unwrap_or_else(std::sync::PoisonError::into_inner)
}
