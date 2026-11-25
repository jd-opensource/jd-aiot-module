//! 自由发送和命令表的输入解析。

use std::error::Error;
use std::fmt::{Display, Formatter};

use crate::at::AT_SIGNATURE;

/// 发送输入的错误，位置是去掉空白和逗号后的字符下标（从 0 开始）。
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum TxParseError
{
    EmptyData,
    OddHexDigits { digits: usize },
    InvalidHexDigit { index: usize, character: char },
}

impl Display for TxParseError
{
    fn fmt(&self, output: &mut Formatter<'_>) -> std::fmt::Result
    {
        match self
        {
            Self::EmptyData => write!(output, "空数据"),
            Self::OddHexDigits { digits } => write!(output, "HEX 位数为奇数: {digits}"),
            Self::InvalidHexDigit { index, character } =>
            {
                write!(output, "HEX 第 {index} 个字符不是十六进制: {character:?}")
            }
        }
    }
}

impl Error for TxParseError {}

fn compact_hex(input: &str) -> Vec<char>
{
    input
        .chars()
        .filter(|character| !character.is_whitespace() && *character != ',')
        .collect()
}

fn parse_hex_pair(high: char, low: char, index: usize) -> Result<u8, TxParseError>
{
    let high_value = high.to_digit(16).ok_or(TxParseError::InvalidHexDigit {
        index,
        character: high,
    })?;
    let low_value = low.to_digit(16).ok_or(TxParseError::InvalidHexDigit {
        index: index + 1,
        character: low,
    })?;
    Ok(((high_value << 4) | low_value) as u8)
}

/// 解析 HEX 输入；所有 Unicode 空白和逗号都可作分隔符，忽略它们的位置。
pub fn parse_hex(input: &str) -> Result<Vec<u8>, TxParseError>
{
    let digits = compact_hex(input);
    if digits.is_empty()
    {
        return Err(TxParseError::EmptyData);
    }
    if digits.len() % 2 != 0
    {
        return Err(TxParseError::OddHexDigits { digits: digits.len() });
    }

    let mut bytes = Vec::with_capacity(digits.len() / 2);
    for (pair_index, pair) in digits.chunks_exact(2).enumerate()
    {
        bytes.push(parse_hex_pair(pair[0], pair[1], pair_index * 2)?);
    }
    Ok(bytes)
}

/// 文本输入按 UTF-8 发送；空文本允许，append_crlf 时只补一组 CR LF。
pub fn parse_text(input: &str, append_crlf: bool) -> Vec<u8>
{
    let mut bytes = input.as_bytes().to_vec();
    if append_crlf
    {
        bytes.extend_from_slice(b"\r\n");
    }
    bytes
}

/// 对应 Python `_parse_tx`，由 is_hex 选择 HEX 或 UTF-8 文本解析。
pub fn parse_tx(input: &str, is_hex: bool, append_crlf: bool) -> Result<Vec<u8>, TxParseError>
{
    if is_hex
    {
        parse_hex(input)
    }
    else
    {
        Ok(parse_text(input, append_crlf))
    }
}

/// 从命令表的一条 AT 请求取 aid；文本、坏 HEX、短帧和非 AT 头都返回 None。
pub fn request_aid_of(input: &str, is_hex: bool) -> Option<u16>
{
    if !is_hex
    {
        return None;
    }
    let bytes = parse_hex(input).ok()?;
    if bytes.len() < 8 || bytes[..4] != AT_SIGNATURE
    {
        return None;
    }
    Some(u16::from_be_bytes([bytes[4], bytes[5]]))
}

#[cfg(test)]
mod tests
{
    use super::*;

    #[test]
    fn hex_accepts_spaces_commas_case_and_unicode_whitespace()
    {
        assert_eq!(parse_hex("41 54,00\t01\n0f\u{2003}ee").unwrap(), [0x41, 0x54, 0, 1, 0x0F, 0xEE]);
    }

    #[test]
    fn hex_reports_empty_odd_and_bad_digit()
    {
        assert_eq!(parse_hex(" , \n"), Err(TxParseError::EmptyData));
        assert_eq!(parse_hex("A 0 1"), Err(TxParseError::OddHexDigits { digits: 3 }));
        assert_eq!(
            parse_hex("41 5G"),
            Err(TxParseError::InvalidHexDigit { index: 3, character: 'G' })
        );
    }

    #[test]
    fn text_is_utf8_and_crlf_is_optional()
    {
        assert_eq!(parse_text("你好", false), "你好".as_bytes());
        assert_eq!(parse_text("AT", true), b"AT\r\n");
        assert_eq!(parse_tx("", false, false).unwrap(), b"");
    }

    #[test]
    fn reads_version_request_aid_from_commands_json_shape()
    {
        assert_eq!(request_aid_of("41 54 00 01 01 03 00 00 9A", true), Some(0x0103));
    }

    #[test]
    fn rejects_non_hex_short_and_non_at_request()
    {
        assert_eq!(request_aid_of("0103", false), None);
        assert_eq!(request_aid_of("41 54 00", true), None);
        assert_eq!(request_aid_of("41 54 00 02 01 03 00 00 9B", true), None);
        assert_eq!(request_aid_of("GG", true), None);
    }
}
