use serde_json::{json, Map, Value};

use crate::config::Credentials;
use crate::crypto::jwt_hs256_at;
use crate::event::{
    AiTextSource, BookEvent, CloudEvent, Direction, FrameEvent, ServerEvent, TtsEvent,
};

#[derive(Debug, Clone, Default, PartialEq)]
pub struct VoiceConfig {
    pub sample_rate: Option<u32>,
    pub voice_speed: Option<f64>,
    pub voice_volume: Option<f64>,
    pub voice_id: Option<String>,
    pub role_code: Option<String>,
}

#[derive(Debug, Clone, PartialEq)]
pub struct ParsedMessage {
    pub frame: FrameEvent,
    pub events: Vec<CloudEvent>,
}

/// 构造 CLIENT_VOICE_CHAT_UPDATE；三个凭据都非空时附带 MCP JWT。
pub fn session_begin_message(
    mid: &str,
    credentials: &Credentials,
    timestamp_seconds: i64,
) -> Value {
    let has_mcp = !credentials.sn.is_empty()
        && !credentials.bot_id.is_empty()
        && !credentials.device_token.is_empty();
    let mut event_data = json!({
        "audio": {
            "binary": true,
            "output": {
                "codec": "mp3",
                "frameSizeMs": "20",
                "sampleRate": "16000",
                "enableOpusCbr": true
            },
            "input": {"codec": "opus", "sampleRate": "16000"}
        }
    });
    if has_mcp {
        let jwt = jwt_hs256_at(&credentials.sn, &credentials.device_token, timestamp_seconds);
        event_data["features"] = json!({
            "mcp": {"serverInfo": {"label": "jd-iot", "properties": {
                "did": credentials.sn,
                "botId": credentials.bot_id,
                "deviceToken": format!("Bearer {jwt}")
            }}}
        });
    }
    event_message(mid, "CLIENT_VOICE_CHAT_UPDATE", event_data)
}

/// 打断固定先发 CLIENT_AUDIO_FINISH，再发 CLIENT_INTERRUPT。
pub fn interrupt_messages(mid: &str) -> [Value; 2] {
    [
        event_message(mid, "CLIENT_AUDIO_FINISH", Value::Null),
        event_message(mid, "CLIENT_INTERRUPT", Value::Null),
    ]
}

pub fn text_to_speech_message(mid: &str, text: &str) -> Value {
    event_message(mid, "CLIENT_INPUT_TEXT_TO_SPEECH", json!({"text": text}))
}

pub fn text_chat_message(new_mid: &str, text: &str) -> Value {
    json!({"mid": new_mid, "contentType": "TEXT", "content": {"input": text}})
}

pub fn voice_config_message(mid: &str, config: &VoiceConfig) -> Value {
    let mut output = json!({"codec": "mp3"});
    if let Some(sample_rate) = config.sample_rate.filter(|rate| *rate != 0) {
        output["sampleRate"] = json!(sample_rate.to_string());
    }
    let mut timbre = Map::new();
    insert_nonzero_f64(&mut timbre, "voiceSpeed", config.voice_speed);
    insert_nonzero_f64(&mut timbre, "voiceVolume", config.voice_volume);
    insert_nonempty_string(&mut timbre, "voiceId", config.voice_id.as_deref());
    let mut audio = json!({"output": output});
    if !timbre.is_empty() {
        audio["timbre"] = Value::Object(timbre);
    }
    let mut event_data = json!({"audio": audio});
    if let Some(role_code) = config.role_code.as_deref().filter(|code| !code.is_empty()) {
        event_data["chat"] = json!({"roleCode": role_code});
    }
    event_message(mid, "CLIENT_VOICE_CHAT_UPDATE", event_data)
}

pub fn tts_synthesis_message(
    new_mid: &str,
    text: &str,
    pitch: Option<f64>,
    emotion: Option<&str>,
) -> Value {
    let mut event_data = json!({"text": text});
    if let Some(pitch) = pitch {
        event_data["pitch"] = json!(pitch);
    }
    if let Some(emotion) = emotion.filter(|emotion| !emotion.is_empty()) {
        event_data["emotion"] = json!(emotion);
    }
    event_message(new_mid, "CLIENT_INPUT_TEXT_TO_SPEECH", event_data)
}

pub fn book_play_message(mid: &str, book_id: &str, chapter_id: &str, timestamp: &str) -> Value {
    book_message(
        mid,
        timestamp,
        "AUDIO_BOOK_PLAY",
        json!({"bookId": book_id, "chapterId": chapter_id}),
    )
}

pub fn book_stop_message(
    mid: &str,
    book_id: &str,
    chapter_id: &str,
    progress: u64,
    finish: bool,
    timestamp: &str,
) -> Value {
    book_message(
        mid,
        timestamp,
        "AUDIO_BOOK_STOP",
        json!({
            "bookId": book_id,
            "chapterId": chapter_id,
            "progress": progress,
            "finish": finish
        }),
    )
}

pub fn book_ping_message(mid: &str, timestamp: &str) -> Value {
    book_message(mid, timestamp, "AUDIO_BOOK_PING", json!({}))
}

/// 解析文本帧并生成原始摘要与页面需要的分类事件。
pub fn parse_incoming_text(text: &str) -> crate::Result<ParsedMessage> {
    let root: Value = serde_json::from_str(text)?;
    let content_type = string_field(&root, "contentType");
    let summary = summarize_rx(&content_type, root.get("content").unwrap_or(&Value::Null));
    let frame = FrameEvent {
        direction: Direction::Rx,
        content_type,
        summary,
        raw: serde_json::to_string_pretty(&root)?,
        data: None,
    };
    Ok(ParsedMessage {
        frame,
        events: typed_events(&root),
    })
}

/// 与 Python _summarize_rx 一致地生成下行摘要。
pub fn summarize_rx(content_type: &str, content: &Value) -> String {
    let Some(content) = content.as_object() else {
        return String::new();
    };
    let event_type = content.get("eventType").and_then(Value::as_str).unwrap_or("");
    match content_type {
        "EVENT" => event_type.into(),
        "ASR" => format!(
            "{} {}: {}",
            content.get("textType").and_then(Value::as_str).unwrap_or(""),
            event_type,
            content.get("text").and_then(Value::as_str).unwrap_or(""),
        ),
        "AUDIO_BOOK" => summarize_book(content, event_type),
        "TTS" => format!(
            "audioBase64 len={}",
            content.get("audioBase64").and_then(Value::as_str).unwrap_or("").len()
        ),
        _ => content_type.into(),
    }
}

pub(crate) fn outgoing_frame(root: &Value) -> crate::Result<FrameEvent> {
    Ok(FrameEvent {
        direction: Direction::Tx,
        content_type: string_field(root, "contentType"),
        summary: root
            .get("content")
            .and_then(|content| content.get("eventType"))
            .and_then(Value::as_str)
            .unwrap_or("")
            .into(),
        raw: serde_json::to_string_pretty(root)?,
        data: None,
    })
}

fn event_message(mid: &str, event_type: &str, event_data: Value) -> Value {
    let mut content = json!({"eventType": event_type});
    if !event_data.is_null() {
        content["eventData"] = event_data;
    }
    json!({"mid": mid, "contentType": "EVENT", "content": content})
}

fn book_message(mid: &str, timestamp: &str, event_type: &str, event_data: Value) -> Value {
    json!({
        "mid": mid,
        "t": timestamp,
        "contentType": "AUDIO_BOOK",
        "content": {"eventType": event_type, "eventData": event_data}
    })
}

fn insert_nonzero_f64(map: &mut Map<String, Value>, key: &str, value: Option<f64>) {
    if let Some(value) = value.filter(|value| *value != 0.0) {
        map.insert(key.into(), json!(value));
    }
}

fn insert_nonempty_string(map: &mut Map<String, Value>, key: &str, value: Option<&str>) {
    if let Some(value) = value.filter(|value| !value.is_empty()) {
        map.insert(key.into(), json!(value));
    }
}

fn typed_events(root: &Value) -> Vec<CloudEvent> {
    let mut events = vec![CloudEvent::Server(server_event(root))];
    let classified = [
        session_event(root),
        ai_text_event(root),
        tts_event(root),
        book_event(root),
    ];
    events.extend(classified.into_iter().flatten());
    events
}

fn session_event(root: &Value) -> Option<CloudEvent> {
    match (content_type(root), event_type(root)) {
        ("EVENT", "SERVER_VOICE_CHAT_UPDATED") => Some(CloudEvent::Session { ready: true }),
        ("EVENT", "VOICE_CHAT_EXIT_EVENT") => Some(CloudEvent::Session { ready: false }),
        _ => None,
    }
}

fn ai_text_event(root: &Value) -> Option<CloudEvent> {
    let content = root.get("content")?;
    match (content_type(root), event_type(root)) {
        ("EVENT", "TTS_SENTENCE_START") => {
            ai_text(AiTextSource::TtsSentence, nested_text(content, "eventData", "text"))
        }
        ("ASR", _) => ai_text(AiTextSource::Asr, content.get("text").and_then(Value::as_str)),
        ("AGENT", "") => ai_text(
            AiTextSource::Agent,
            content.get("content").and_then(Value::as_str),
        ),
        _ => None,
    }
}

fn tts_event(root: &Value) -> Option<CloudEvent> {
    let event = match (content_type(root), event_type(root)) {
        ("EVENT", "TTS_SENTENCE_START") => TtsEvent::SentenceStart {
            text: nested_text(root.get("content")?, "eventData", "text")
                .unwrap_or("")
                .into(),
        },
        ("EVENT", "TTS_COMPLETE") => TtsEvent::Complete,
        ("EVENT", "COMPLETE") => TtsEvent::ConversationComplete,
        ("EVENT", "CALL_AGENT_INTERRUPTED") | ("EVENT", "INTERRUPT") => TtsEvent::Interrupted,
        _ => return None,
    };
    Some(CloudEvent::Tts(event))
}

fn book_event(root: &Value) -> Option<CloudEvent> {
    if content_type(root) != "AUDIO_BOOK" {
        return None;
    }
    let data = root.get("content")?.get("eventData")?;
    let event = match event_type(root) {
        "AUDIO_BOOK_PLAY" => BookEvent::Play {
            book_id: string_field(data, "bookId"),
            chapter_id: string_field(data, "chapterId"),
            audio_url: string_field(data, "audioURL"),
            include_tts: data.get("includeTTS").and_then(Value::as_bool).unwrap_or(true),
        },
        "AUDIO_BOOK_STOP" => BookEvent::Stop,
        "AUDIO_BOOK_PANG" => BookEvent::Pang,
        _ => return None,
    };
    Some(CloudEvent::Book(event))
}

fn server_event(root: &Value) -> ServerEvent {
    ServerEvent {
        content_type: content_type(root).into(),
        event_type: event_type(root).into(),
        code: root.get("code").and_then(Value::as_i64),
        message: string_field(root, "msg"),
        content: root.get("content").cloned().unwrap_or_else(|| json!({})),
    }
}

fn summarize_book(content: &Map<String, Value>, event_type: &str) -> String {
    if event_type != "AUDIO_BOOK_PLAY" {
        return event_type.into();
    }
    let empty = Map::new();
    let data = content
        .get("eventData")
        .and_then(Value::as_object)
        .unwrap_or(&empty);
    format!(
        "PLAY book={} chapter={}",
        python_value_text(data.get("bookId")),
        python_value_text(data.get("chapterId")),
    )
}

fn python_value_text(value: Option<&Value>) -> String {
    match value {
        None | Some(Value::Null) => "None".into(),
        Some(Value::String(text)) => text.clone(),
        Some(value) => value.to_string(),
    }
}

fn ai_text(source: AiTextSource, text: Option<&str>) -> Option<CloudEvent> {
    text.filter(|text| !text.is_empty())
        .map(|text| CloudEvent::AiText {
            source,
            text: text.into(),
        })
}

fn nested_text<'a>(value: &'a Value, outer: &str, inner: &str) -> Option<&'a str> {
    value.get(outer)?.get(inner)?.as_str()
}

fn content_type(root: &Value) -> &str {
    root.get("contentType").and_then(Value::as_str).unwrap_or("")
}

fn event_type(root: &Value) -> &str {
    root.get("content")
        .and_then(|content| content.get("eventType"))
        .and_then(Value::as_str)
        .unwrap_or("")
}

fn string_field(value: &Value, key: &str) -> String {
    value.get(key).and_then(Value::as_str).unwrap_or("").into()
}
