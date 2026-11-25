//! AT 负载显示格式，与 serial_page.py 的 fmt_at_payload 对齐。

/// commands.json 的 fmt 字段支持的负载格式。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PayloadFormat
{
    Auto,
    Str,
    U8,
    U16,
    U32,
    Status,
    AudioTest,
    Raw,
}

impl PayloadFormat
{
    /// 把 commands.json 的字符串变成格式；未知值按 Python 的 auto 规则处理。
    pub fn from_kind(kind: &str) -> Self
    {
        match kind
        {
            "str" => Self::Str,
            "u8" => Self::U8,
            "u16" => Self::U16,
            "u32" => Self::U32,
            "status" => Self::Status,
            "audio_test" => Self::AudioTest,
            "raw" => Self::Raw,
            _ => Self::Auto,
        }
    }
}

/// 把二进制负载转成 Python 相同的大写、空格分隔 HEX。
pub fn hex_upper(payload: &[u8]) -> String
{
    payload
        .iter()
        .map(|byte| format!("{byte:02X}"))
        .collect::<Vec<_>>()
        .join(" ")
}

/// Python ascii/replace 会把每个非 ASCII 字节分别替换成 U+FFFD。
fn ascii_lossy(payload: &[u8]) -> String
{
    payload
        .iter()
        .map(|byte| if byte.is_ascii() { char::from(*byte) } else { '\u{FFFD}' })
        .collect()
}

fn format_status(status: u8) -> String
{
    match status
    {
        0x00 => "OK".to_string(),
        0xFF => "FAIL".to_string(),
        0x01 => "BAD_ARG".to_string(),
        _ => format!("0x{status:02X}"),
    }
}

fn format_audio_result(result: u8) -> String
{
    match result
    {
        0 => "OK".to_string(),
        1 => "BAD_ARG".to_string(),
        2 => "BUSY".to_string(),
        3 => "NO_NETWORK".to_string(),
        4 => "START_FAIL".to_string(),
        5 => "CLEANUP_FAIL".to_string(),
        _ => format!("0x{result:02X}"),
    }
}

/// 解析 0x8FEE 的固定 8 字节状态：结果、开关、IPv4 和大端端口。
fn format_audio_test(payload: &[u8]) -> String
{
    let result = format_audio_result(payload[0]);
    let enabled = payload[1];
    let ip = payload[2..6]
        .iter()
        .map(u8::to_string)
        .collect::<Vec<_>>()
        .join(".");
    let port = u16::from_be_bytes([payload[6], payload[7]]);
    format!("result={result}, enabled={enabled}, ws={ip}:{port}")
}

/// 未指定格式或指定格式长度不够时，使用 Python 的自动显示规则。
fn format_auto(payload: &[u8]) -> String
{
    let printable = !payload.is_empty() && payload.iter().all(|byte| (32..127).contains(byte));
    if printable
    {
        return format!("\"{}\"", ascii_lossy(payload));
    }
    if matches!(payload.len(), 1 | 2 | 4)
    {
        let mut number = 0_u32;
        for byte in payload
        {
            number = (number << 8) | u32::from(*byte);
        }
        let hex = payload
            .iter()
            .map(|byte| format!("{byte:02X}"))
            .collect::<String>();
        return format!("0x{hex} ({number})");
    }
    hex_upper(payload)
}

/// 按指定格式解释负载；返回可直接给日志或状态区显示的文本。
pub fn format_payload(payload: &[u8], format: PayloadFormat) -> String
{
    match format
    {
        PayloadFormat::Str => format!("\"{}\"", ascii_lossy(payload)),
        PayloadFormat::U8 if !payload.is_empty() => payload[0].to_string(),
        PayloadFormat::U16 if payload.len() >= 2 =>
        {
            u16::from_be_bytes([payload[0], payload[1]]).to_string()
        }
        PayloadFormat::U32 if payload.len() >= 4 =>
        {
            u32::from_be_bytes([payload[0], payload[1], payload[2], payload[3]]).to_string()
        }
        PayloadFormat::Status if !payload.is_empty() => format_status(payload[0]),
        PayloadFormat::AudioTest if payload.len() == 8 => format_audio_test(payload),
        PayloadFormat::Raw => hex_upper(payload),
        _ => format_auto(payload),
    }
}

/// 给直接读取 commands.json 的 worker 使用，未知字符串不会报错。
pub fn format_payload_kind(payload: &[u8], kind: &str) -> String
{
    format_payload(payload, PayloadFormat::from_kind(kind))
}

#[cfg(test)]
mod tests
{
    use super::*;

    #[test]
    fn formats_strings_like_python_ascii_replace()
    {
        assert_eq!(format_payload_kind(b"2.1.13", "str"), "\"2.1.13\"");
        assert_eq!(format_payload_kind(&[b'A', 0xE4, 0xBD], "str"), "\"A\u{FFFD}\u{FFFD}\"");
    }

    #[test]
    fn formats_big_endian_numbers_and_ignores_extra_bytes()
    {
        assert_eq!(format_payload_kind(&[0x7F, 1], "u8"), "127");
        assert_eq!(format_payload_kind(&[0x12, 0x34, 9], "u16"), "4660");
        assert_eq!(format_payload_kind(&[0x68, 0xDC, 0x6F, 0], "u32"), "1759276800");
    }

    #[test]
    fn short_numeric_payload_falls_back_to_auto()
    {
        assert_eq!(format_payload_kind(&[], "u8"), "");
        assert_eq!(format_payload_kind(&[0xFF], "u16"), "0xFF (255)");
        assert_eq!(format_payload_kind(&[1, 2], "u32"), "0x0102 (258)");
    }

    #[test]
    fn formats_status_names_and_unknown_values()
    {
        assert_eq!(format_payload_kind(&[0], "status"), "OK");
        assert_eq!(format_payload_kind(&[1], "status"), "BAD_ARG");
        assert_eq!(format_payload_kind(&[0xFF], "status"), "FAIL");
        assert_eq!(format_payload_kind(&[2], "status"), "0x02");
    }

    #[test]
    fn formats_audio_test_fixed_layout()
    {
        let payload = [0, 1, 192, 168, 1, 20, 0x1F, 0x90];
        assert_eq!(
            format_payload_kind(&payload, "audio_test"),
            "result=OK, enabled=1, ws=192.168.1.20:8080"
        );
    }

    #[test]
    fn formats_all_audio_results_and_bad_length_fallback()
    {
        assert!(format_payload_kind(&[2, 0, 0, 0, 0, 0, 0, 0], "audio_test").contains("BUSY"));
        assert!(format_payload_kind(&[3, 0, 0, 0, 0, 0, 0, 0], "audio_test").contains("NO_NETWORK"));
        assert!(format_payload_kind(&[4, 0, 0, 0, 0, 0, 0, 0], "audio_test").contains("START_FAIL"));
        assert!(format_payload_kind(&[5, 0, 0, 0, 0, 0, 0, 0], "audio_test").contains("CLEANUP_FAIL"));
        assert_eq!(format_payload_kind(&[1, 2], "audio_test"), "0x0102 (258)");
    }

    #[test]
    fn formats_raw_and_auto_branches()
    {
        assert_eq!(format_payload_kind(&[0, 0xAB, 0xFF], "raw"), "00 AB FF");
        assert_eq!(format_payload_kind(b"abc", "auto"), "\"abc\"");
        assert_eq!(format_payload_kind(&[1, 2, 3], "unknown"), "01 02 03");
        assert_eq!(format_payload_kind(&[0x12, 0x34], "auto"), "0x1234 (4660)");
        assert_eq!(format_payload_kind(b"", "auto"), "");
    }
}
