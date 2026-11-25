use serde_json::Value;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Direction {
    Rx,
    Tx,
}

impl Direction {
    pub fn as_str(self) -> &'static str {
        match self {
            Self::Rx => "rx",
            Self::Tx => "tx",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum LogLevel {
    Debug,
    Info,
    Warning,
    Error,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum AiTextSource {
    Agent,
    Asr,
    TtsSentence,
}

#[derive(Debug, Clone, PartialEq)]
pub enum TtsEvent {
    Audio { data: Vec<u8> },
    SentenceStart { text: String },
    Complete,
    ConversationComplete,
    Interrupted,
}

#[derive(Debug, Clone, PartialEq)]
pub enum BookEvent {
    Play {
        book_id: String,
        chapter_id: String,
        audio_url: String,
        include_tts: bool,
    },
    Stop,
    Pang,
}

/// 原始帧摘要；文本帧的 data 为 None，二进制帧包含完整 MP3 字节。
#[derive(Debug, Clone, PartialEq)]
pub struct FrameEvent {
    pub direction: Direction,
    pub content_type: String,
    pub summary: String,
    pub raw: String,
    pub data: Option<Vec<u8>>,
}

/// 未单独建模的服务端状态和 CFG_BOT_EVENT 等报文，避免丢失页面需要的字段。
#[derive(Debug, Clone, PartialEq)]
pub struct ServerEvent {
    pub content_type: String,
    pub event_type: String,
    pub code: Option<i64>,
    pub message: String,
    pub content: Value,
}

#[derive(Debug, Clone, PartialEq)]
pub enum CloudEvent {
    Log {
        level: LogLevel,
        message: String,
    },
    State {
        connected: bool,
    },
    Token {
        access_token: String,
        bot_id: String,
    },
    Session {
        ready: bool,
    },
    AiText {
        source: AiTextSource,
        text: String,
    },
    Tts(TtsEvent),
    Book(BookEvent),
    Server(ServerEvent),
    Frame(FrameEvent),
}
