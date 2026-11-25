/* ========================== jcloud 框架卡 ==========================
 * 职责：JOYINSIDE 凭据、签名、HTTP 注册、WSS 会话和事件分发，不含 GUI。
 *
 * 来源（入口 4）             关键链路（本模块）                       去向（出口 4）
 * ① 文件路径 ───────► config::load_config ─► config::save_config ─► JSON 文件
 * ② 凭据 ──────────► auth::get_token ─► auth::register_device ─► HTTPS / botId
 * ③ 公开 API ──────► client::send_command ─[已连接]─► protocol 构造函数 ─► WSS TX
 * ④ WSS 帧 ────────► client::on_message ─► protocol::parse_incoming_text ─► 事件通道/回调
 *
 * [前置条件] connect 已启动且 WSS 已打开；session_begin 由连接线程自动调用
 * 时序：getToken → register → signed_ws_uri → connect → session_begin → 收发事件
 * 文件职责：config 凭据 | crypto 签名 | auth 鉴权 | protocol 报文 | client 线程
 * ================================================================== */

mod auth;
mod client;
mod config;
mod crypto;
mod error;
mod event;
mod protocol;
mod util;

pub use auth::{
    build_get_token_body, build_register_body, fetch_token, get_token, register_device,
    signed_ws_uri, signed_ws_uri_at, TokenPair, DEVICE_REGISTER_URL, GET_TOKEN_URL, WS_BASE_URI,
};
pub use client::JoyinsideClient;
pub use config::{load_config, save_config, Config, Credentials};
pub use crypto::{joyinside_sign, jwt_hs256, jwt_hs256_at, md5_hex};
pub use error::{JcloudError, Result};
pub use event::{
    AiTextSource, BookEvent, CloudEvent, Direction, FrameEvent, LogLevel, ServerEvent, TtsEvent,
};
pub use protocol::{
    book_ping_message, book_play_message, book_stop_message, interrupt_messages,
    parse_incoming_text, session_begin_message, summarize_rx, text_chat_message,
    text_to_speech_message, tts_synthesis_message, voice_config_message, ParsedMessage,
    VoiceConfig,
};
