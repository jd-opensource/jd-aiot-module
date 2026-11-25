use base64::engine::general_purpose::URL_SAFE_NO_PAD;
use base64::Engine;
use hmac::{Hmac, Mac};
use md5::{Digest, Md5};
use sha2::Sha256;

use crate::util;

const JWT_HEADER: &str = r#"{"typ":"JWT","alg":"HS256"}"#;

/// 计算 JOYINSIDE HMAC-MD5；bot_id 为 None 时签四键，否则签五键。
pub fn joyinside_sign(
    access_key_id: &str,
    access_key_secret: &str,
    timestamp: &str,
    nonce: &str,
    bot_id: Option<&str>,
) -> String {
    let mut joint = format!(
        "accesskeyid={access_key_id}&accessnonce={nonce}&accesstimestamp={timestamp}&accessversion=V2"
    );
    if let Some(bot_id) = bot_id {
        joint.push_str(&format!("&botid={bot_id}"));
    }
    hmac_md5_hex(access_key_secret.as_bytes(), joint.as_bytes())
}

/// 计算 UTF-8 字节的 MD5，并返回 32 个小写十六进制字符。
pub fn md5_hex(text: &str) -> String {
    hex::encode(Md5::digest(text.as_bytes()))
}

/// 用当前 Unix 秒生成 HS256 JWT，用于 features.mcp.deviceToken。
pub fn jwt_hs256(did: &str, device_token: &str) -> String {
    jwt_hs256_at(did, device_token, util::timestamp_seconds())
}

/// 用指定 Unix 秒生成 HS256 JWT；显式时间便于离线固定向量验证。
pub fn jwt_hs256_at(did: &str, device_token: &str, timestamp_seconds: i64) -> String {
    let payload = format!(r#"{{"did":"{did}","timestamp": {timestamp_seconds}}}"#);
    let header = URL_SAFE_NO_PAD.encode(JWT_HEADER.as_bytes());
    let payload = URL_SAFE_NO_PAD.encode(payload.as_bytes());
    let signing_input = format!("{header}.{payload}");
    let signature = hmac_sha256(device_token.as_bytes(), signing_input.as_bytes());
    format!("{signing_input}.{}", URL_SAFE_NO_PAD.encode(signature))
}

fn hmac_md5_hex(key: &[u8], data: &[u8]) -> String {
    let mut mac = <Hmac<Md5> as Mac>::new_from_slice(key).expect("HMAC accepts any key length");
    mac.update(data);
    hex::encode(mac.finalize().into_bytes())
}

fn hmac_sha256(key: &[u8], data: &[u8]) -> Vec<u8> {
    let mut mac = <Hmac<Sha256> as Mac>::new_from_slice(key).expect("HMAC accepts any key length");
    mac.update(data);
    mac.finalize().into_bytes().to_vec()
}
