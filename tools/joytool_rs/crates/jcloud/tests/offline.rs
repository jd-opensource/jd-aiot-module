use std::collections::BTreeMap;

use jcloud::{
    book_ping_message, book_play_message, book_stop_message, build_get_token_body,
    build_register_body, interrupt_messages, joyinside_sign, jwt_hs256_at, load_config, md5_hex,
    parse_incoming_text, save_config, session_begin_message, signed_ws_uri_at, summarize_rx,
    text_chat_message, text_to_speech_message, tts_synthesis_message, voice_config_message,
    AiTextSource, BookEvent, CloudEvent, Config, Credentials, JcloudError, JoyinsideClient,
    TtsEvent, VoiceConfig,
};
use serde_json::{json, Value};

const TIMESTAMP_MS: &str = "1700000000123";
const NONCE_32: &str = "00112233445566778899aabbccddeeff";
const NONCE_16: &str = "0011223344556677";
const REQUEST_ID: &str = "123e4567-e89b-42d3-a456-426614174000";

fn config_test_dir() -> tempfile::TempDir {
    tempfile::Builder::new()
        .prefix(".config-test-")
        .tempdir_in(env!("CARGO_MANIFEST_DIR"))
        .expect("temporary directory inside jcloud")
}

fn sample_credentials() -> Credentials {
    Credentials {
        access_key_id: "ak-id".into(),
        access_key_secret: "secret".into(),
        app_id: "11669".into(),
        vendor_id: "100294".into(),
        sn: "010203040506".into(),
        bot_id: "bot-32".into(),
        device_token: "device-secret".into(),
        extra: BTreeMap::new(),
    }
}

#[test]
fn crypto_fixed_vectors_match_python() {
    let sign4 = joyinside_sign("ak-id", "secret", TIMESTAMP_MS, NONCE_32, None);
    let sign5 = joyinside_sign("ak-id", "secret", TIMESTAMP_MS, NONCE_16, Some("bot-32"));
    assert_eq!(sign4, "a800a28230d6dff1085bfe095512ba46");
    assert_eq!(sign5, "1db01cabeceb1c3375906d49a4633b54");
    assert_eq!(md5_hex("010203040506"), "2f22af9cb71469c8cd7ade2d5f9d69db");
    assert_eq!(
        jwt_hs256_at("010203040506", "device-secret", 1_700_000_000),
        concat!(
            "eyJ0eXAiOiJKV1QiLCJhbGciOiJIUzI1NiJ9.",
            "eyJkaWQiOiIwMTAyMDMwNDA1MDYiLCJ0aW1lc3RhbXAiOiAxNzAwMDAwMDAwfQ.",
            "k1m_8t0px2mgDbLx4wnu7abmY9g6oAwUW6WrjkQFNtk"
        )
    );
}

#[test]
fn config_defaults_and_missing_file_match_python() {
    let directory = config_test_dir();
    let path = directory.path().join("missing.json");
    let config = load_config(&path);
    assert_eq!(config, Config::default());
    assert_eq!(config.joyinside.access_key_id, "bfffdef5c2ea4f05aa175cfd");
    assert_eq!(config.joyinside.access_key_secret, "a509b775092643eab6a4fb7a791214a7");
    assert_eq!(config.joyinside.app_id, "11669");
    assert_eq!(config.joyinside.vendor_id, "100294");
    assert_eq!(config.joyinside.sn, "010203040506");
    assert_eq!(config.joyinside.bot_id, "");
    assert_eq!(config.joyinside.device_token, "");
}

#[test]
fn config_round_trip_preserves_names_unicode_and_unknown_fields() {
    let directory = config_test_dir();
    let path = directory.path().join("credentials.json");
    let mut config = Config::default();
    config.joyinside.bot_id = "bot-saved".into();
    config.joyinside.extra.insert("自定义".into(), json!("保留"));
    save_config(&path, &config).expect("save config");
    let text = std::fs::read_to_string(&path).expect("read saved JSON");
    assert!(text.contains("\"accessKeyID\""));
    assert!(text.contains("自定义"));
    assert!(text.contains("\n  \"joyinside\": {"));
    assert_eq!(load_config(&path), config);
}

/// 验证文件只把 appId/vendorId 写成数字时，不回退整组配置，也不丢掉未来字段。
#[test]
fn numeric_ids_do_not_discard_other_credential_fields()
{
    let directory = tempfile::tempdir().unwrap(); // 使用本轮 TEMP 中的人工样本，不读取用户文件。
    let path = directory.path().join("credentials.json"); // 已有配置使用 UTF-8 JSON。
    let fixture = json!({"joyinside":{"appId":731,"vendorId":0,"sn":"测试设备-A","accessKeyID":"dummy-id","botId":"dummy-bot","extension":{"n":17}}});
    std::fs::write(&path, fixture.to_string()).unwrap();
    let loaded = load_config(&path).joyinside; // Python 输入框显示的是字段的文本形式。
    assert_eq!(loaded.app_id, "731");
    assert_eq!(loaded.vendor_id, "0");
    assert_eq!(loaded.sn, "测试设备-A");
    assert_eq!(loaded.access_key_id, "dummy-id");
    assert_eq!(loaded.bot_id, "dummy-bot");
    assert_eq!(loaded.extra.get("extension"), Some(&json!({"n":17})));
}

/// 保存后新读者得到新 JSON，保存前已打开的只读句柄始终能读到完整旧 JSON。
#[test]
fn saving_credentials_does_not_truncate_an_existing_readers_file()
{
    use std::io::Read;
    let directory = tempfile::tempdir().unwrap(); // 所有测试写入限定在独立目录内。
    let path = directory.path().join("credentials.json"); // 各窗口共享的逻辑文件名。
    let initial = br#"{"joyinside":{"sn":"old","extension":7}}"#; // 用原始字节检查旧快照没有被改写。
    std::fs::write(&path, initial).unwrap();
    let mut reader = std::fs::File::open(&path).unwrap(); // 模拟另一个窗口正在读取。
    let mut next = load_config(&path); // 保存者更改本次设备编号。
    next.joyinside.sn = "新设备".into();
    save_config(&path, &next).unwrap();
    let mut previous = Vec::new(); // 从原句柄读取，而非按路径重新打开。
    reader.read_to_end(&mut previous).unwrap();
    assert!(previous == initial, "保存不得截断另一窗口已打开的凭据文件");
    assert_eq!(load_config(&path).joyinside.sn, "新设备");
    assert_eq!(std::fs::read_dir(directory.path()).unwrap().count(), 1);
}

#[test]
fn config_invalid_json_returns_defaults() {
    let directory = config_test_dir();
    let path = directory.path().join("credentials.json");
    std::fs::write(&path, "{not-json").expect("write invalid JSON");
    assert_eq!(load_config(&path), Config::default());
}

#[test]
fn config_partial_json_merges_defaults_like_python() {
    let directory = config_test_dir();
    let path = directory.path().join("credentials.json");
    std::fs::write(
        &path,
        r#"{"rootUnknown":1,"joyinside":{"sn":"abc","futureField":"kept"}}"#,
    )
    .expect("write partial JSON");
    let config = load_config(&path);
    assert_eq!(config.joyinside.sn, "abc");
    assert_eq!(config.joyinside.app_id, "11669");
    assert_eq!(config.joyinside.extra.get("futureField"), Some(&json!("kept")));
    let text = serde_json::to_string(&config).expect("serialize config");
    assert!(!text.contains("rootUnknown"));
}

#[test]
fn auth_bodies_match_fixed_python_contract() {
    let credentials = sample_credentials();
    assert_eq!(
        build_get_token_body(&credentials, TIMESTAMP_MS, NONCE_32),
        json!({
            "accessVersion": "V2",
            "accessTimestamp": TIMESTAMP_MS,
            "accessNonce": NONCE_32,
            "accessKeyId": "ak-id",
            "accessSign": "a800a28230d6dff1085bfe095512ba46",
            "vendorId": "100294"
        })
    );
    assert_eq!(
        build_register_body(&credentials),
        json!({
            "appId": "11669",
            "deviceId": "010203040506#2f22af9cb71469c8cd7ade2d5f9d69db",
            "type": "PHYSICAL_ROBOT",
            "vendorId": "100294",
            "name": "JD_AIoT",
            "resourceAuthedList": ["WANG_YI_CLOUD"]
        })
    );
}

#[test]
fn signed_wss_uri_matches_fixed_python_contract() {
    let uri = signed_ws_uri_at(&sample_credentials(), TIMESTAMP_MS, NONCE_16, REQUEST_ID)
        .expect("signed URI");
    let expected = format!(
        concat!(
            "wss://joyinside.jd.com/soulmate/voiceCall/v4?interruptCleanAsrBuf=true",
            "&feature=AUDIO_BOOK_V2&botId=bot-32&sessionId={}-{}",
            "&requestId={}&accessKeyId=ak-id&accessTimestamp={}",
            "&accessNonce={}&accessVersion=V2",
            "&accessSign=1db01cabeceb1c3375906d49a4633b54"
        ),
        REQUEST_ID,
        TIMESTAMP_MS,
        REQUEST_ID,
        TIMESTAMP_MS,
        NONCE_16,
    );
    assert_eq!(uri, expected);
    let mut missing = sample_credentials();
    missing.bot_id.clear();
    assert!(matches!(
        signed_ws_uri_at(&missing, TIMESTAMP_MS, NONCE_16, REQUEST_ID),
        Err(JcloudError::InvalidInput(_))
    ));
}

#[test]
fn session_begin_audio_only_matches_python() {
    let mut credentials = sample_credentials();
    credentials.device_token.clear();
    assert_eq!(
        session_begin_message("mid-1", &credentials, 1_700_000_000),
        json!({
            "mid": "mid-1",
            "contentType": "EVENT",
            "content": {
                "eventType": "CLIENT_VOICE_CHAT_UPDATE",
                "eventData": {"audio": {
                    "binary": true,
                    "output": {
                        "codec": "mp3",
                        "frameSizeMs": "20",
                        "sampleRate": "16000",
                        "enableOpusCbr": true
                    },
                    "input": {"codec": "opus", "sampleRate": "16000"}
                }}
            }
        })
    );
}

#[test]
fn session_begin_mcp_contains_fixed_jwt() {
    let message = session_begin_message("mid-1", &sample_credentials(), 1_700_000_000);
    let properties = &message["content"]["eventData"]["features"]["mcp"]["serverInfo"]
        ["properties"];
    assert_eq!(properties["did"], "010203040506");
    assert_eq!(properties["botId"], "bot-32");
    let jwt = jwt_hs256_at("010203040506", "device-secret", 1_700_000_000);
    assert_eq!(properties["deviceToken"], format!("Bearer {jwt}"));
}

#[test]
fn interrupt_and_text_messages_match_python() {
    assert_eq!(
        interrupt_messages("mid-1"),
        [
            json!({"mid": "mid-1", "contentType": "EVENT", "content": {
                "eventType": "CLIENT_AUDIO_FINISH"
            }}),
            json!({"mid": "mid-1", "contentType": "EVENT", "content": {
                "eventType": "CLIENT_INTERRUPT"
            }}),
        ]
    );
    assert_eq!(
        text_to_speech_message("mid-1", "朗读"),
        json!({"mid": "mid-1", "contentType": "EVENT", "content": {
            "eventType": "CLIENT_INPUT_TEXT_TO_SPEECH", "eventData": {"text": "朗读"}
        }})
    );
    assert_eq!(
        text_chat_message("new-mid", "你好"),
        json!({"mid": "new-mid", "contentType": "TEXT", "content": {"input": "你好"}})
    );
}

#[test]
fn voice_config_and_tts_synthesis_match_python_types() {
    let config = VoiceConfig {
        sample_rate: Some(16_000),
        voice_speed: Some(1.0),
        voice_volume: Some(5.0),
        voice_id: Some("40228".into()),
        role_code: Some("role-a".into()),
    };
    let message = voice_config_message("mid-1", &config);
    let event_data = &message["content"]["eventData"];
    assert_eq!(event_data["audio"]["output"]["sampleRate"], "16000");
    assert_eq!(event_data["audio"]["timbre"]["voiceSpeed"], 1.0);
    assert_eq!(event_data["audio"]["timbre"]["voiceVolume"], 5.0);
    assert_eq!(event_data["audio"]["timbre"]["voiceId"], "40228");
    assert_eq!(event_data["chat"]["roleCode"], "role-a");
    assert_eq!(
        tts_synthesis_message("new-mid", "合成", Some(0.0), Some("0")),
        json!({"mid": "new-mid", "contentType": "EVENT", "content": {
            "eventType": "CLIENT_INPUT_TEXT_TO_SPEECH",
            "eventData": {"text": "合成", "pitch": 0.0, "emotion": "0"}
        }})
    );
}

#[test]
fn zero_voice_values_are_omitted_like_python() {
    let config = VoiceConfig {
        sample_rate: Some(0),
        voice_speed: Some(0.0),
        voice_volume: Some(0.0),
        voice_id: Some(String::new()),
        role_code: Some(String::new()),
    };
    let message = voice_config_message("mid-1", &config);
    let event_data = &message["content"]["eventData"];
    assert_eq!(event_data["audio"]["output"], json!({"codec": "mp3"}));
    assert!(event_data["audio"].get("timbre").is_none());
    assert!(event_data.get("chat").is_none());
}

#[test]
fn book_messages_match_python() {
    assert_eq!(
        book_play_message("mid-1", "book-a", "chapter-b", TIMESTAMP_MS),
        json!({"mid": "mid-1", "t": TIMESTAMP_MS, "contentType": "AUDIO_BOOK", "content": {
            "eventType": "AUDIO_BOOK_PLAY",
            "eventData": {"bookId": "book-a", "chapterId": "chapter-b"}
        }})
    );
    assert_eq!(
        book_stop_message("mid-1", "book-a", "chapter-b", 42, true, TIMESTAMP_MS),
        json!({"mid": "mid-1", "t": TIMESTAMP_MS, "contentType": "AUDIO_BOOK", "content": {
            "eventType": "AUDIO_BOOK_STOP",
            "eventData": {"bookId": "book-a", "chapterId": "chapter-b", "progress": 42, "finish": true}
        }})
    );
    assert_eq!(
        book_ping_message("mid-1", TIMESTAMP_MS),
        json!({"mid": "mid-1", "t": TIMESTAMP_MS, "contentType": "AUDIO_BOOK", "content": {
            "eventType": "AUDIO_BOOK_PING", "eventData": {}
        }})
    );
}

#[test]
fn incoming_session_and_ai_text_are_classified() {
    let ready = parse_incoming_text(
        r#"{"contentType":"EVENT","content":{"eventType":"SERVER_VOICE_CHAT_UPDATED"}}"#,
    )
    .expect("session frame");
    assert!(ready.events.contains(&CloudEvent::Session { ready: true }));
    let sentence = parse_incoming_text(
        r#"{"contentType":"EVENT","content":{"eventType":"TTS_SENTENCE_START","eventData":{"text":"你好"}}}"#,
    )
    .expect("sentence frame");
    assert!(sentence.events.contains(&CloudEvent::AiText {
        source: AiTextSource::TtsSentence,
        text: "你好".into(),
    }));
    assert!(sentence.events.contains(&CloudEvent::Tts(TtsEvent::SentenceStart {
        text: "你好".into(),
    })));
}

#[test]
fn incoming_agent_and_asr_text_are_classified() {
    let agent = parse_incoming_text(r#"{"contentType":"AGENT","content":{"content":"回答"}}"#)
        .expect("agent frame");
    assert!(agent.events.contains(&CloudEvent::AiText {
        source: AiTextSource::Agent,
        text: "回答".into(),
    }));
    let asr = parse_incoming_text(
        r#"{"contentType":"ASR","content":{"textType":"FINAL","eventType":"ASR_RESULT","text":"识别"}}"#,
    )
    .expect("ASR frame");
    assert!(asr.events.contains(&CloudEvent::AiText {
        source: AiTextSource::Asr,
        text: "识别".into(),
    }));
    assert_eq!(asr.frame.summary, "FINAL ASR_RESULT: 识别");
}

#[test]
fn incoming_book_play_preserves_page_fields() {
    let parsed = parse_incoming_text(
        concat!(
            r#"{"contentType":"AUDIO_BOOK","content":{"eventType":"AUDIO_BOOK_PLAY","#,
            r#""eventData":{"bookId":"book-a","chapterId":"chapter-b","#,
            r#""audioURL":"https://example.invalid/a.mp3","includeTTS":false}}}"#
        ),
    )
    .expect("book frame");
    assert_eq!(parsed.frame.summary, "PLAY book=book-a chapter=chapter-b");
    assert!(parsed.events.contains(&CloudEvent::Book(BookEvent::Play {
        book_id: "book-a".into(),
        chapter_id: "chapter-b".into(),
        audio_url: "https://example.invalid/a.mp3".into(),
        include_tts: false,
    })));
}

#[test]
fn incoming_server_status_and_raw_summary_are_preserved() {
    let parsed = parse_incoming_text(r#"{"code":400,"msg":"bad","contentType":"EXCEPTION"}"#)
        .expect("exception frame");
    let Some(CloudEvent::Server(server)) = parsed.events.first() else {
        panic!("missing server event");
    };
    assert_eq!(server.code, Some(400));
    assert_eq!(server.message, "bad");
    assert_eq!(server.content_type, "EXCEPTION");
    assert_eq!(summarize_rx("TTS", &json!({"audioBase64": "abcd"})), "audioBase64 len=4");
    assert_eq!(summarize_rx("X", &Value::Null), "");
    let config = parse_incoming_text(
        concat!(
            r#"{"contentType":"EVENT","content":{"eventType":"CFG_BOT_EVENT","#,
            r#""eventData":{"timbre":{"voiceId":"40228","voiceName":"小犀"}}}}"#
        ),
    )
    .expect("bot config frame");
    let Some(CloudEvent::Server(server)) = config.events.first() else {
        panic!("missing bot config event");
    };
    assert_eq!(server.content["eventData"]["timbre"]["voiceId"], "40228");
    assert_eq!(server.content["eventData"]["timbre"]["voiceName"], "小犀");
}

#[test]
fn incoming_book_stop_and_pang_are_classified() {
    let stop = parse_incoming_text(
        r#"{"contentType":"AUDIO_BOOK","content":{"eventType":"AUDIO_BOOK_STOP","eventData":{}}}"#,
    )
    .expect("book stop frame");
    assert!(stop.events.contains(&CloudEvent::Book(BookEvent::Stop)));
    let pang = parse_incoming_text(
        r#"{"contentType":"AUDIO_BOOK","content":{"eventType":"AUDIO_BOOK_PANG","eventData":{}}}"#,
    )
    .expect("book pang frame");
    assert!(pang.events.contains(&CloudEvent::Book(BookEvent::Pang)));
}

#[test]
fn callback_and_channel_both_receive_events() {
    let calls = std::sync::Arc::new(std::sync::atomic::AtomicUsize::new(0));
    let callback_calls = std::sync::Arc::clone(&calls);
    let (client, receiver) = JoyinsideClient::with_callback(sample_credentials(), move |_| {
        callback_calls.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    });
    assert!(client.send_interrupt().is_err());
    assert!(receiver.recv().is_ok());
    assert_eq!(calls.load(std::sync::atomic::Ordering::Relaxed), 1);
}

#[test]
fn disconnected_client_does_not_touch_network() {
    let (client, receiver) = JoyinsideClient::new(sample_credentials());
    let result = client.send_text_chat("offline");
    assert!(matches!(result, Err(JcloudError::NotConnected)));
    let event = receiver.recv().expect("drop log event");
    assert!(matches!(event, CloudEvent::Log { .. }));
}
