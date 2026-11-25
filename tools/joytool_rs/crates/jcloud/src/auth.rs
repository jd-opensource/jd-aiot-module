use std::time::Duration;

use serde_json::{json, Value};

use crate::config::Credentials;
use crate::crypto::{joyinside_sign, md5_hex};
use crate::error::{JcloudError, Result};
use crate::util;

pub const GET_TOKEN_URL: &str = "https://joyinside.jd.com/auth/getToken";
pub const DEVICE_REGISTER_URL: &str = "https://joyinside.jd.com/device/register";
pub const WS_BASE_URI: &str = "wss://joyinside.jd.com/soulmate/voiceCall/v4";

const HTTP_TIMEOUT: Duration = Duration::from_secs(10);
const NONCE_BYTES: usize = 16;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct TokenPair {
    pub access_token: String,
    pub bot_id: String,
}

/// 用固定签名参数构造 getToken JSON；timestamp 为毫秒字符串。
pub fn build_get_token_body(credentials: &Credentials, timestamp: &str, nonce: &str) -> Value {
    let sign = joyinside_sign(
        &credentials.access_key_id,
        &credentials.access_key_secret,
        timestamp,
        nonce,
        None,
    );
    json!({
        "accessVersion": "V2",
        "accessTimestamp": timestamp,
        "accessNonce": nonce,
        "accessKeyId": credentials.access_key_id,
        "accessSign": sign,
        "vendorId": credentials.vendor_id,
    })
}

/// 构造 device/register JSON；deviceId 为 "<sn>#<md5(sn)>"。
pub fn build_register_body(credentials: &Credentials) -> Value {
    json!({
        "appId": credentials.app_id,
        "deviceId": format!("{}#{}", credentials.sn, md5_hex(&credentials.sn)),
        "type": "PHYSICAL_ROBOT",
        "vendorId": credentials.vendor_id,
        "name": "JD_AIoT",
        "resourceAuthedList": ["WANG_YI_CLOUD"],
    })
}

/// 同步 POST getToken，成功时返回 accessToken，不访问 WSS。
pub fn get_token(credentials: &Credentials) -> Result<String> {
    get_token_logged(credentials, |_| {})
}

/// 带 HTTP 状态日志的 getToken；log 由调用方决定去向。
pub fn get_token_logged<F>(credentials: &Credentials, mut log: F) -> Result<String>
where
    F: FnMut(String),
{
    if credentials.access_key_id.is_empty() || credentials.access_key_secret.is_empty() {
        return Err(JcloudError::InvalidInput(
            "accessKeyID/accessKeySecret must not be empty".into(),
        ));
    }
    let timestamp = util::timestamp_ms();
    let nonce = util::random_hex(NONCE_BYTES);
    let body = build_get_token_body(credentials, &timestamp, &nonce);
    log("POST getToken ...".into());
    let (status, root) = post_json(GET_TOKEN_URL, &body, None, "application/json")?;
    log(format!("getToken HTTP {status}"));
    parse_token_response(&root)
}

/// 同步 POST device/register，成功时返回并保存前使用的 botId 字符串。
pub fn register_device(credentials: &Credentials, access_token: &str) -> Result<String> {
    register_device_logged(credentials, access_token, |_| {})
}

/// 带 HTTP 状态日志的 device/register；log 由调用方决定去向。
pub fn register_device_logged<F>(credentials: &Credentials, access_token: &str, mut log: F) -> Result<String>
where
    F: FnMut(String),
{
    if credentials.sn.is_empty() {
        return Err(JcloudError::InvalidInput("sn must not be empty".into()));
    }
    let body = build_register_body(credentials);
    let authorization = format!("Bearer {access_token}");
    log("POST device/register ...".into());
    let (status, root) = post_json(
        DEVICE_REGISTER_URL,
        &body,
        Some(&authorization),
        "application/json; charset=utf-8",
    )?;
    log(format!("register HTTP {status}"));
    parse_register_response(&root)
}

/// 顺序执行 getToken 和 register，并把新 botId 写回调用方凭据。
pub fn fetch_token(credentials: &mut Credentials) -> Result<TokenPair> {
    fetch_token_with_logger(credentials, |_| {})
}

/// 带认证日志的顺序流程；log 由调用方决定去向。
pub fn fetch_token_with_logger<F>(credentials: &mut Credentials, log: F) -> Result<TokenPair>
where
    F: FnMut(String),
{
    let mut log = log;
    let access_token = get_token_logged(credentials, &mut log)?;
    let bot_id = register_device_logged(credentials, &access_token, &mut log)?;
    credentials.bot_id = bot_id.clone();
    Ok(TokenPair {
        access_token,
        bot_id,
    })
}

/// 用随机 nonce、UUID 和当前毫秒时间构造带五键签名的 WSS URI。
pub fn signed_ws_uri(credentials: &Credentials) -> Result<String> {
    let timestamp = util::timestamp_ms();
    let nonce = util::random_hex(NONCE_BYTES);
    let request_id = util::random_request_id();
    signed_ws_uri_at(credentials, &timestamp, &nonce, &request_id)
}

/// 用指定参数构造 WSS URI；requestId 同时作为 sessionId 前缀。
pub fn signed_ws_uri_at(
    credentials: &Credentials,
    timestamp: &str,
    nonce: &str,
    request_id: &str,
) -> Result<String> {
    let incomplete = credentials.access_key_id.is_empty()
        || credentials.access_key_secret.is_empty()
        || credentials.bot_id.is_empty();
    if incomplete {
        return Err(JcloudError::InvalidInput(
            "accessKeyID/accessKeySecret/botId must not be empty".into(),
        ));
    }
    let sign = joyinside_sign(
        &credentials.access_key_id,
        &credentials.access_key_secret,
        timestamp,
        nonce,
        Some(&credentials.bot_id),
    );
    let session_id = format!("{request_id}-{timestamp}");
    Ok(format!(
        concat!(
            "{}?interruptCleanAsrBuf=true&feature=AUDIO_BOOK_V2",
            "&botId={}&sessionId={}&requestId={}&accessKeyId={}",
            "&accessTimestamp={}&accessNonce={}&accessVersion=V2&accessSign={}"
        ),
        WS_BASE_URI,
        credentials.bot_id,
        session_id,
        request_id,
        credentials.access_key_id,
        timestamp,
        nonce,
        sign,
    ))
}

fn parse_token_response(root: &Value) -> Result<String> {
    if root.get("code").and_then(Value::as_i64) != Some(0) {
        return Err(JcloudError::protocol(format!(
            "getToken code={} msg={}",
            root.get("code").unwrap_or(&Value::Null),
            root.get("msg").unwrap_or(&Value::Null),
        )));
    }
    root.get("accessToken")
        .and_then(Value::as_str)
        .filter(|token| !token.is_empty())
        .map(str::to_owned)
        .ok_or_else(|| JcloudError::protocol("getToken response lacks accessToken"))
}

fn parse_register_response(root: &Value) -> Result<String> {
    if root.get("state").and_then(Value::as_str) != Some("SUCCESS") {
        return Err(JcloudError::protocol(format!(
            "register state={}",
            root.get("state").unwrap_or(&Value::Null),
        )));
    }
    root.get("data")
        .and_then(Value::as_str)
        .filter(|bot_id| !bot_id.is_empty())
        .map(str::to_owned)
        .ok_or_else(|| JcloudError::protocol("register response lacks botId"))
}

fn post_json(
    url: &str,
    body: &Value,
    authorization: Option<&str>,
    content_type: &str,
) -> Result<(u16, Value)> {
    let mut request = ureq::post(url)
        .set("Content-Type", content_type)
        .timeout(HTTP_TIMEOUT);
    if let Some(authorization) = authorization {
        request = request.set("Authorization", authorization);
    }
    let response = match request.send_string(&body.to_string()) {
        Ok(response) => response,
        Err(ureq::Error::Status(_, response)) => response,
        Err(ureq::Error::Transport(error)) => {
            return Err(JcloudError::transport(error.to_string()));
        }
    };
    let status = response.status();
    let root = serde_json::from_str(&response.into_string()?)?;
    Ok((status, root))
}
