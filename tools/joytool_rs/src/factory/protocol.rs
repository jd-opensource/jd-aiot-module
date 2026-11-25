/* ========================== 产测参数与协议框架卡 ==========================
 * 职责：校验 WiFi 参数、编码长度前缀负载并比较固件版本，不读写串口。
 *
 *   来源（入口 3）                 关键链路（本模块）                 去向（出口 2）
 * ① SSID + 密码 ──► WifiCredentials::new ─► UTF-8 字节检查 ─► 已校验参数
 * ② 已校验参数 ─────► WifiCredentials::payload ─► 长度前缀编码 ─► 0F02 负载
 * ③ 版本文本 ───────► parse_version_text ─► 首个三段数字 ─► 版本比较
 *
 * [前置条件] SSID/密码均非空，UTF-8 分别不超过 31/63 字节
 * 时序：字符串 → 字节数检查 → 保留原字符串 → 发送前编码
 * ================================================================== */

use std::error::Error;
use std::fmt::{Display, Formatter};

pub const MIN_FACTORY_VERSION: [u32; 3] = [2, 1, 1];
pub(crate) const AID_FACTORY_ENTER: u16 = 0x0F01;
pub(crate) const AID_RESET: u16 = 0x0203;
pub(crate) const AID_WIFI_CONFIG: u16 = 0x0F02;
pub(crate) const AID_VERSION: u16 = 0x0F03;
pub(crate) const AID_WIFI_STATUS: u16 = 0x0F04;
pub(crate) const AID_AUDIO: u16 = 0x0F06;
pub(crate) const AUDIO_MODE_STOP: u8 = 0;
pub(crate) const AUDIO_MODE_LOOPBACK: u8 = 3;
const MAX_SSID_BYTES: usize = 31;
const MAX_PASSWORD_BYTES: usize = 63;

/// WiFi 参数错误；消息与产测页面提示一致。
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum WifiError
{
    Missing,
    SsidTooLong,
    PasswordTooLong,
}

/// 已通过字节数检查的参数；密码只允许用于编码，不写日志。
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct WifiCredentials
{
    ssid: String,
    password: String,
}

impl Display for WifiError
{
    /// 格式化参数错误；output 为目标，返回格式结果。
    fn fmt(&self, output: &mut Formatter<'_>) -> std::fmt::Result
    {
        match self
        {
            Self::Missing => write!(output, "请先填写 WiFi 名和密码"),
            Self::SsidTooLong => write!(output, "WiFi 名超长 (UTF-8 最多 31 字节)"),
            Self::PasswordTooLong => write!(output, "WiFi 密码超长 (最多 63 字节)"),
        }
    }
}

impl Error for WifiError {}

impl WifiCredentials
{
    /// 检查 WiFi 参数；ssid/password 为原始输入，返回可用于组包的副本。
    pub fn new(ssid: &str, password: &str) -> Result<Self, WifiError>
    {
        if ssid.is_empty() || password.is_empty()
        {
            return Err(WifiError::Missing);
        }
        if ssid.len() > MAX_SSID_BYTES
        {
            return Err(WifiError::SsidTooLong);
        }
        if password.len() > MAX_PASSWORD_BYTES
        {
            return Err(WifiError::PasswordTooLong);
        }
        Ok(Self {
            ssid: ssid.to_owned(),
            password: password.to_owned(),
        })
    }

    /// 返回用于产测日志的 SSID；不暴露密码。
    pub fn ssid(&self) -> &str
    {
        &self.ssid
    }

    /// 编码 0F02 负载；返回两个长度前缀及对应 UTF-8 字节。
    pub fn payload(&self) -> Vec<u8>
    {
        let mut payload = Vec::with_capacity(self.ssid.len() + self.password.len() + 2);
        payload.push(self.ssid.len() as u8);
        payload.extend_from_slice(self.ssid.as_bytes());
        payload.push(self.password.len() as u8);
        payload.extend_from_slice(self.password.as_bytes());
        payload
    }
}

/// 解析以数字开头的完整三段中的前两段；text 为单段，返回数值。
fn parse_whole_number(text: &str) -> Option<u32>
{
    if text.is_empty() || !text.bytes().all(|byte| byte.is_ascii_digit())
    {
        return None;
    }
    text.parse().ok()
}

/// 解析第三段的数字前缀；text 为点分隔后的单段，返回数值。
fn parse_leading_number(text: &str) -> Option<u32>
{
    let digits: String = text.chars().take_while(char::is_ascii_digit).collect();
    parse_whole_number(&digits)
}

/// 从指定字节下标尝试解析三段版本；start 必须指向 ASCII 数字。
fn parse_version_at(text: &str, start: usize) -> Option<[u32; 3]>
{
    let mut parts = text[start..].split('.');
    let major = parse_whole_number(parts.next()?)?;
    let minor = parse_whole_number(parts.next()?)?;
    let patch = parse_leading_number(parts.next()?)?;
    Some([major, minor, patch])
}

/// 提取文本中首个三段数字版本；text 可含前缀和后缀，返回可比较元组。
pub fn parse_version_text(text: &str) -> Option<[u32; 3]>
{
    for (index, character) in text.char_indices()
    {
        if character.is_ascii_digit()
        {
            if let Some(version) = parse_version_at(text, index)
            {
                return Some(version);
            }
        }
    }
    None
}

#[cfg(test)]
mod tests
{
    use super::*;

    #[test]
    fn version_uses_first_triplet_and_compares_numerically()
    {
        assert_eq!(parse_version_text("device V2.1.13-rc1"), Some([2, 1, 13]));
        assert_eq!(parse_version_text("2.1.1"), Some(MIN_FACTORY_VERSION));
        assert!(parse_version_text("V2.1.1").unwrap() >= MIN_FACTORY_VERSION);
        assert!(parse_version_text("V2.1.10").unwrap() > [2, 1, 9]);
        assert!(parse_version_text("V2.0.99").unwrap() < MIN_FACTORY_VERSION);
    }

    #[test]
    fn version_rejects_missing_or_malformed_triplets()
    {
        assert_eq!(parse_version_text("V2.1"), None);
        assert_eq!(parse_version_text("2.1.x"), None);
        assert_eq!(parse_version_text("2.1a.1"), None);
        assert_eq!(parse_version_text("no version"), None);
    }

    #[test]
    fn wifi_payload_uses_utf8_byte_lengths()
    {
        let credentials = WifiCredentials::new("大南山", "12345678").unwrap();
        let mut expected = vec![9];
        expected.extend_from_slice("大南山".as_bytes());
        expected.push(8);
        expected.extend_from_slice(b"12345678");
        assert_eq!(credentials.payload(), expected);
    }

    #[test]
    fn wifi_checks_empty_and_utf8_boundaries()
    {
        assert_eq!(WifiCredentials::new("", "pwd"), Err(WifiError::Missing));
        assert_eq!(WifiCredentials::new("ssid", ""), Err(WifiError::Missing));
        assert!(WifiCredentials::new(&"汉".repeat(10), "pwd").is_ok());
        assert_eq!(
            WifiCredentials::new(&"汉".repeat(11), "pwd"),
            Err(WifiError::SsidTooLong)
        );
        assert!(WifiCredentials::new("ssid", &"p".repeat(63)).is_ok());
        assert_eq!(
            WifiCredentials::new("ssid", &"p".repeat(64)),
            Err(WifiError::PasswordTooLong)
        );
    }

    #[test]
    fn wifi_payload_preserves_password_spaces()
    {
        let credentials = WifiCredentials::new("ssid", " pwd ").unwrap();
        assert_eq!(credentials.payload(), b"\x04ssid\x05 pwd ");
    }
}
