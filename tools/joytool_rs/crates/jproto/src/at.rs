//! AT 帧、请求响应 aid，以及文本和二进制帧共存的增量拆流。

use std::error::Error;
use std::fmt::{Display, Formatter};

pub const AT_SIGNATURE: [u8; 4] = [0x41, 0x54, 0x00, 0x01];
pub const AT_HEADER_LEN: usize = 8;
pub const AT_FRAME_OVERHEAD: usize = 9;
pub const AT_STREAM_MAX_PAYLOAD: usize = 512;
pub const AT_RESPONSE_BIT: u16 = 0x8000;

/// 一帧已检查的 AT 数据，aid 含响应最高位。
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AtFrame
{
    pub aid: u16,
    pub payload: Vec<u8>,
}

impl AtFrame
{
    /// 用当前帧内容重新组包，便于 worker 转发或构造响应。
    pub fn encode(&self) -> Result<Vec<u8>, AtError>
    {
        encode_at_frame(self.aid, &self.payload)
    }
}

/// AT 错误保留实际值，调用方可直接写进日志定位坏帧。
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum AtError
{
    FrameTooShort { actual: usize, minimum: usize },
    BadHeader { found: [u8; 2] },
    UnsupportedVersion { found: u16 },
    PayloadTooLong { length: usize, maximum: usize },
    FrameLengthMismatch { expected: usize, actual: usize },
    ChecksumMismatch { received: u8, calculated: u8 },
}

impl Display for AtError
{
    fn fmt(&self, output: &mut Formatter<'_>) -> std::fmt::Result
    {
        match self
        {
            Self::FrameTooShort { actual, minimum } =>
            {
                write!(output, "AT 帧只有 {actual} 字节，至少需要 {minimum} 字节")
            }
            Self::BadHeader { found } => write!(output, "AT 帧头错误: {:02X?}", found),
            Self::UnsupportedVersion { found } => write!(output, "AT 协议版本不支持: 0x{found:04X}"),
            Self::PayloadTooLong { length, maximum } =>
            {
                write!(output, "AT 负载 {length} 字节，超过长度字段上限 {maximum}")
            }
            Self::FrameLengthMismatch { expected, actual } =>
            {
                write!(output, "AT 声明帧长 {expected} 字节，实际 {actual} 字节")
            }
            Self::ChecksumMismatch { received, calculated } =>
            {
                write!(output, "AT 校验和收到 0x{received:02X}，算出 0x{calculated:02X}")
            }
        }
    }
}

impl Error for AtError {}

/// 帧定位结果；complete=false 表示帧头可信但还要继续收字节。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct AtFrameMatch
{
    pub index: usize,
    pub total_len: usize,
    pub complete: bool,
}

/// 混流输出。文本行不含 LF，末尾所有 CR 与 Python 一样被去掉。
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum AtStreamEvent
{
    TextLine(Vec<u8>),
    Frame(AtFrame),
}

/// 保存串口分片之间的残行和残帧；一个串口使用一个实例。
#[derive(Debug, Default)]
pub struct AtStreamDecoder
{
    buffer: Vec<u8>,
}

/// 所有字节求和，只保留低 8 位。
pub fn checksum(data: &[u8]) -> u8
{
    data.iter().fold(0_u8, |sum, byte| sum.wrapping_add(*byte))
}

/// 请求 aid 置最高位就是响应 aid，例如 0x0103 -> 0x8103。
pub const fn response_aid(request_aid: u16) -> u16
{
    request_aid | AT_RESPONSE_BIT
}

/// 去掉响应最高位，取它对应的请求 aid。
pub const fn request_aid(response_aid: u16) -> u16
{
    response_aid & !AT_RESPONSE_BIT
}

/// 判断 aid 是否带固件约定的响应位。
pub const fn is_response_aid(aid: u16) -> bool
{
    aid & AT_RESPONSE_BIT != 0
}

/// 组 AT 帧：签名、aid 大端、负载长大端、负载、8 位累加校验和。
pub fn encode_at_frame(aid: u16, payload: &[u8]) -> Result<Vec<u8>, AtError>
{
    if payload.len() > u16::MAX as usize
    {
        return Err(AtError::PayloadTooLong {
            length: payload.len(),
            maximum: u16::MAX as usize,
        });
    }

    let payload_len = payload.len() as u16;
    let mut frame = Vec::with_capacity(AT_FRAME_OVERHEAD + payload.len());
    frame.extend_from_slice(&AT_SIGNATURE);
    frame.extend_from_slice(&aid.to_be_bytes());
    frame.extend_from_slice(&payload_len.to_be_bytes());
    frame.extend_from_slice(payload);
    frame.push(checksum(&frame));
    Ok(frame)
}

fn frame_from_valid_bytes(bytes: &[u8]) -> AtFrame
{
    let aid = u16::from_be_bytes([bytes[4], bytes[5]]);
    let payload_len = usize::from(u16::from_be_bytes([bytes[6], bytes[7]]));
    AtFrame {
        aid,
        payload: bytes[AT_HEADER_LEN..AT_HEADER_LEN + payload_len].to_vec(),
    }
}

/// 解码单独一帧，并逐项检查帧头、版本、声明长度和校验和。
pub fn decode_at_frame(bytes: &[u8]) -> Result<AtFrame, AtError>
{
    if bytes.len() < AT_FRAME_OVERHEAD
    {
        return Err(AtError::FrameTooShort {
            actual: bytes.len(),
            minimum: AT_FRAME_OVERHEAD,
        });
    }
    if bytes[..2] != AT_SIGNATURE[..2]
    {
        return Err(AtError::BadHeader { found: [bytes[0], bytes[1]] });
    }

    let version = u16::from_be_bytes([bytes[2], bytes[3]]);
    if version != 1
    {
        return Err(AtError::UnsupportedVersion { found: version });
    }
    validate_frame_length_and_checksum(bytes)?;
    Ok(frame_from_valid_bytes(bytes))
}

fn validate_frame_length_and_checksum(bytes: &[u8]) -> Result<(), AtError>
{
    let payload_len = usize::from(u16::from_be_bytes([bytes[6], bytes[7]]));
    let expected = AT_FRAME_OVERHEAD + payload_len;
    if bytes.len() != expected
    {
        return Err(AtError::FrameLengthMismatch {
            expected,
            actual: bytes.len(),
        });
    }

    let calculated = checksum(&bytes[..bytes.len() - 1]);
    let received = bytes[bytes.len() - 1];
    if received != calculated
    {
        return Err(AtError::ChecksumMismatch { received, calculated });
    }
    Ok(())
}

fn find_signature(bytes: &[u8], start: usize) -> Option<usize>
{
    bytes.get(start..)?
        .windows(AT_SIGNATURE.len())
        .position(|window| window == AT_SIGNATURE)
        .map(|relative| start + relative)
}

/// 对应 Python `_find_at_frame`：混流只接受负载不超过 512 字节的候选帧。
pub fn find_at_frame(bytes: &[u8]) -> Option<AtFrameMatch>
{
    let mut start = 0;
    while let Some(index) = find_signature(bytes, start)
    {
        if index + AT_HEADER_LEN > bytes.len()
        {
            return None;
        }
        let payload_len = usize::from(u16::from_be_bytes([bytes[index + 6], bytes[index + 7]]));
        if payload_len <= AT_STREAM_MAX_PAYLOAD
        {
            let total_len = AT_FRAME_OVERHEAD + payload_len;
            if index + total_len > bytes.len()
            {
                return Some(AtFrameMatch { index, total_len, complete: false });
            }
            let frame = &bytes[index..index + total_len];
            if checksum(&frame[..total_len - 1]) == frame[total_len - 1]
            {
                return Some(AtFrameMatch { index, total_len, complete: true });
            }
        }
        start = index + 1;
    }
    None
}

fn strip_carriage_returns(mut line: Vec<u8>) -> Vec<u8>
{
    while line.last() == Some(&b'\r')
    {
        line.pop();
    }
    line
}

/// 输出 chunk 中所有完整行，返回没有 LF 结尾的残行。
fn take_text_lines(chunk: &[u8], events: &mut Vec<AtStreamEvent>) -> Vec<u8>
{
    let Some(last_lf) = chunk.iter().rposition(|byte| *byte == b'\n') else
    {
        return chunk.to_vec();
    };
    for line in chunk[..last_lf].split(|byte| *byte == b'\n')
    {
        events.push(AtStreamEvent::TextLine(strip_carriage_returns(line.to_vec())));
    }
    chunk[last_lf + 1..].to_vec()
}

impl AtStreamDecoder
{
    /// 新建拆流器；没有堆外资源，也不需要随串口线程加锁。
    pub fn new() -> Self
    {
        Self::default()
    }

    /// 尚未输出的残行或残帧字节数，可用于诊断和测试。
    pub fn buffered_len(&self) -> usize
    {
        self.buffer.len()
    }

    fn wait_for_frame(&mut self, found: AtFrameMatch, events: &mut Vec<AtStreamEvent>)
    {
        let mut residual = take_text_lines(&self.buffer[..found.index], events);
        residual.extend_from_slice(&self.buffer[found.index..]);
        self.buffer = residual;
    }

    fn take_frame(&mut self, found: AtFrameMatch, events: &mut Vec<AtStreamEvent>)
    {
        let mut residual = take_text_lines(&self.buffer[..found.index], events);
        let end = found.index + found.total_len;
        let frame = frame_from_valid_bytes(&self.buffer[found.index..end]);
        residual.extend_from_slice(&self.buffer[end..]);
        self.buffer = residual;
        events.push(AtStreamEvent::Frame(frame));
    }

    /// 喂入任意分片；返回本次已经完整的文本行和 AT 帧，顺序与线上顺序一致。
    pub fn push(&mut self, data: &[u8]) -> Vec<AtStreamEvent>
    {
        self.buffer.extend_from_slice(data);
        let mut events = Vec::new();
        loop
        {
            match find_at_frame(&self.buffer)
            {
                None =>
                {
                    self.buffer = take_text_lines(&self.buffer, &mut events);
                    break;
                }
                Some(found) if !found.complete =>
                {
                    self.wait_for_frame(found, &mut events);
                    break;
                }
                Some(found) => self.take_frame(found, &mut events),
            }
        }
        events
    }

    /// 连接结束时把剩余字节作为一行文本取出；残帧也由调用方决定如何记录。
    pub fn finish(&mut self) -> Option<AtStreamEvent>
    {
        if self.buffer.is_empty()
        {
            return None;
        }
        let line = strip_carriage_returns(std::mem::take(&mut self.buffer));
        Some(AtStreamEvent::TextLine(line))
    }
}

#[cfg(test)]
mod tests
{
    use super::*;

    const VERSION_REQUEST: [u8; 9] = [0x41, 0x54, 0, 1, 1, 3, 0, 0, 0x9A];
    // COM44 已验证 0103→8103；版本负载取当前固件 version.h 的 2.1.13。
    const COM44_VERSION_RESPONSE: [u8; 15] = [
        0x41, 0x54, 0, 1, 0x81, 3, 0, 6, b'2', b'.', b'1', b'.', b'1', b'3', 0x43,
    ];

    #[test]
    fn version_request_matches_commands_json_bytes()
    {
        assert_eq!(encode_at_frame(0x0103, &[]).unwrap(), VERSION_REQUEST);
    }

    #[test]
    fn com44_version_exchange_0103_maps_to_8103()
    {
        let frame = decode_at_frame(&COM44_VERSION_RESPONSE).unwrap();
        assert_eq!(response_aid(0x0103), 0x8103);
        assert_eq!(request_aid(frame.aid), 0x0103);
        assert!(is_response_aid(frame.aid));
        assert_eq!(frame.aid, 0x8103);
        assert_eq!(frame.payload, b"2.1.13");
        assert_eq!(frame.encode().unwrap(), COM44_VERSION_RESPONSE);
    }

    #[test]
    fn checksum_wraps_and_signature_inside_payload_is_data()
    {
        let frame = encode_at_frame(0x1234, &[0xFF, 0xFF, 0x41, 0x54, 0, 1]).unwrap();
        assert_eq!(decode_at_frame(&frame).unwrap().payload, [0xFF, 0xFF, 0x41, 0x54, 0, 1]);
        assert_eq!(checksum(&[0xFF, 0xFF, 2]), 0);
    }

    #[test]
    fn decode_reports_header_version_length_and_checksum()
    {
        assert!(matches!(decode_at_frame(&[0; 8]), Err(AtError::FrameTooShort { .. })));
        assert!(matches!(decode_at_frame(&[0, 0, 0, 1, 0, 0, 0, 0, 1]), Err(AtError::BadHeader { .. })));
        let mut bad_version = VERSION_REQUEST;
        bad_version[3] = 2;
        assert_eq!(decode_at_frame(&bad_version), Err(AtError::UnsupportedVersion { found: 2 }));
        assert!(matches!(decode_at_frame(&VERSION_REQUEST[..8]), Err(AtError::FrameTooShort { .. })));
        let mut bad_sum = VERSION_REQUEST;
        bad_sum[8] ^= 1;
        assert!(matches!(decode_at_frame(&bad_sum), Err(AtError::ChecksumMismatch { .. })));
    }

    #[test]
    fn decode_rejects_declared_and_actual_length_mismatch()
    {
        let mut frame = VERSION_REQUEST.to_vec();
        frame.push(0);
        assert_eq!(
            decode_at_frame(&frame),
            Err(AtError::FrameLengthMismatch { expected: 9, actual: 10 })
        );
        let mut short = VERSION_REQUEST.to_vec();
        short[7] = 1;
        assert_eq!(
            decode_at_frame(&short),
            Err(AtError::FrameLengthMismatch { expected: 10, actual: 9 })
        );
    }

    #[test]
    fn encode_checks_the_u16_length_field_boundary()
    {
        let largest = encode_at_frame(1, &vec![0; u16::MAX as usize]).unwrap();
        assert_eq!(largest.len(), AT_FRAME_OVERHEAD + u16::MAX as usize);
        assert_eq!(
            encode_at_frame(1, &vec![0; u16::MAX as usize + 1]),
            Err(AtError::PayloadTooLong { length: 65536, maximum: 65535 })
        );
    }

    #[test]
    fn finder_skips_bad_checksum_before_valid_frame()
    {
        let mut bytes = VERSION_REQUEST;
        bytes[8] ^= 0x80;
        let mut mixed = bytes.to_vec();
        mixed.extend_from_slice(&VERSION_REQUEST);
        let found = find_at_frame(&mixed).unwrap();
        assert_eq!(found, AtFrameMatch { index: 9, total_len: 9, complete: true });
    }

    #[test]
    fn finder_accepts_512_and_ignores_513_payload_claim()
    {
        let valid = encode_at_frame(1, &vec![0x55; 512]).unwrap();
        assert!(find_at_frame(&valid).unwrap().complete);
        let oversized = encode_at_frame(1, &vec![0x55; 513]).unwrap();
        assert_eq!(find_at_frame(&oversized), None);
    }

    #[test]
    fn stream_splits_text_and_frame_in_wire_order()
    {
        let mut input = b"one\r\n".to_vec();
        input.extend_from_slice(&VERSION_REQUEST);
        input.extend_from_slice(b"two\n\n");
        let events = AtStreamDecoder::new().push(&input);
        assert_eq!(
            events,
            vec![
                AtStreamEvent::TextLine(b"one".to_vec()),
                AtStreamEvent::Frame(AtFrame { aid: 0x0103, payload: vec![] }),
                AtStreamEvent::TextLine(b"two".to_vec()),
                AtStreamEvent::TextLine(vec![]),
            ]
        );
    }

    #[test]
    fn stream_joins_text_residual_across_inserted_frame()
    {
        let mut decoder = AtStreamDecoder::new();
        assert!(decoder.push(b"prefix-hel").is_empty());
        let events = decoder.push(&VERSION_REQUEST);
        assert_eq!(events, [AtStreamEvent::Frame(AtFrame { aid: 0x0103, payload: vec![] })]);
        let events = decoder.push(b"lo\nnext");
        assert_eq!(events, [AtStreamEvent::TextLine(b"prefix-hello".to_vec())]);
        assert_eq!(decoder.finish(), Some(AtStreamEvent::TextLine(b"next".to_vec())));
    }

    #[test]
    fn stream_reassembles_every_single_byte_split()
    {
        let mut decoder = AtStreamDecoder::new();
        let mut events = Vec::new();
        for byte in COM44_VERSION_RESPONSE
        {
            events.extend(decoder.push(&[byte]));
        }
        assert_eq!(events.len(), 1);
        assert_eq!(decoder.buffered_len(), 0);
        assert_eq!(events[0], AtStreamEvent::Frame(decode_at_frame(&COM44_VERSION_RESPONSE).unwrap()));
    }

    #[test]
    fn stream_waits_for_incomplete_frame_without_flushing_residual()
    {
        let mut decoder = AtStreamDecoder::new();
        let events = decoder.push(b"partial");
        assert!(events.is_empty());
        let events = decoder.push(&VERSION_REQUEST[..8]);
        assert!(events.is_empty());
        assert!(decoder.buffered_len() > 8);
        let events = decoder.push(&VERSION_REQUEST[8..]);
        assert_eq!(events.len(), 1);
        assert_eq!(decoder.finish(), Some(AtStreamEvent::TextLine(b"partial".to_vec())));
    }
}
