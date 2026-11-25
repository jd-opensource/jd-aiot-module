//! US673 CIAS 16 字节头、OTA 命令和增量接收。

use std::error::Error;
use std::fmt::{Display, Formatter};

pub const CIAS_MAGIC: u32 = 0x5A5A_A5A5;
pub const CIAS_VERSION: u16 = 1;
pub const CIAS_DEFAULT_FILL: u32 = 0x1234_5678;
pub const CIAS_HEADER_LEN: usize = 16;
pub const CIAS_MAX_PAYLOAD: usize = 1024;
pub const CIAS_SCAN_MAX_PAYLOAD: usize = 2048;
pub const OTA_DATA_CHUNK_SIZE: usize = 1020;

pub const CMD_OTA_START: u16 = 0x0501;
pub const CMD_OTA_DATA: u16 = 0x0502;
pub const CMD_OTA_SUCCESS: u16 = 0x0503;
pub const CMD_OTA_FAIL: u16 = 0x050F;
pub const CMD_OTA_CHECKSUM_ERROR: u16 = 0x0513;
pub const CMD_OTA_DATA_OK: u16 = 0x0514;
pub const CMD_OTA_DATA_FINISH: u16 = 0x0515;

/// 一帧 CIAS 数据；version 和 fill 保留线上值，便于 worker 记录或分发。
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct CiasFrame
{
    pub cmd: u16,
    pub payload: Vec<u8>,
    pub version: u16,
    pub fill: u32,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum CiasError
{
    FrameTooShort { actual: usize, minimum: usize },
    BadMagic { found: u32 },
    PayloadTooLong { length: usize, maximum: usize },
    FrameLengthMismatch { expected: usize, actual: usize },
    ChecksumMismatch { received: u16, calculated: u16 },
}

impl Display for CiasError
{
    fn fmt(&self, output: &mut Formatter<'_>) -> std::fmt::Result
    {
        match self
        {
            Self::FrameTooShort { actual, minimum } =>
            {
                write!(output, "CIAS 帧只有 {actual} 字节，至少需要 {minimum} 字节")
            }
            Self::BadMagic { found } => write!(output, "CIAS 魔数错误: 0x{found:08X}"),
            Self::PayloadTooLong { length, maximum } =>
            {
                write!(output, "CIAS 负载 {length} 字节，超过上限 {maximum}")
            }
            Self::FrameLengthMismatch { expected, actual } =>
            {
                write!(output, "CIAS 声明帧长 {expected} 字节，实际 {actual} 字节")
            }
            Self::ChecksumMismatch { received, calculated } =>
            {
                write!(output, "CIAS 校验和收到 0x{received:04X}，算出 0x{calculated:04X}")
            }
        }
    }
}

impl Error for CiasError {}

/// 保存 CIAS 分片；push 只产出 Python 工具会投递给 OTA worker 的响应。
#[derive(Debug, Default)]
pub struct CiasDecoder
{
    buffer: Vec<u8>,
}

/// CIAS 校验只覆盖负载，累加后保留低 16 位，不计算 16 字节头。
pub fn cias_checksum(payload: &[u8]) -> u16
{
    payload.iter().fold(0_u16, |sum, byte| sum.wrapping_add(u16::from(*byte)))
}

/// 用固定 version=1、fill=0x12345678 组 CIAS 帧，所有整数按小端发送。
pub fn encode_cias_frame(cmd: u16, payload: &[u8]) -> Result<Vec<u8>, CiasError>
{
    if payload.len() > CIAS_MAX_PAYLOAD
    {
        return Err(CiasError::PayloadTooLong {
            length: payload.len(),
            maximum: CIAS_MAX_PAYLOAD,
        });
    }

    let payload_len = payload.len() as u16;
    let mut frame = Vec::with_capacity(CIAS_HEADER_LEN + payload.len());
    frame.extend_from_slice(&CIAS_MAGIC.to_le_bytes());
    frame.extend_from_slice(&cias_checksum(payload).to_le_bytes());
    frame.extend_from_slice(&cmd.to_le_bytes());
    frame.extend_from_slice(&payload_len.to_le_bytes());
    frame.extend_from_slice(&CIAS_VERSION.to_le_bytes());
    frame.extend_from_slice(&CIAS_DEFAULT_FILL.to_le_bytes());
    frame.extend_from_slice(payload);
    Ok(frame)
}

fn payload_len_from_header(bytes: &[u8]) -> usize
{
    usize::from(u16::from_le_bytes([bytes[8], bytes[9]]))
}

fn parse_frame_fields(bytes: &[u8], payload_len: usize) -> CiasFrame
{
    CiasFrame {
        cmd: u16::from_le_bytes([bytes[6], bytes[7]]),
        payload: bytes[CIAS_HEADER_LEN..CIAS_HEADER_LEN + payload_len].to_vec(),
        version: u16::from_le_bytes([bytes[10], bytes[11]]),
        fill: u32::from_le_bytes([bytes[12], bytes[13], bytes[14], bytes[15]]),
    }
}

/// 解码完整 CIAS 帧；与固件接收端一样拒绝负载校验和错误的帧。
pub fn decode_cias_frame(bytes: &[u8]) -> Result<CiasFrame, CiasError>
{
    if bytes.len() < CIAS_HEADER_LEN
    {
        return Err(CiasError::FrameTooShort {
            actual: bytes.len(),
            minimum: CIAS_HEADER_LEN,
        });
    }
    let magic = u32::from_le_bytes([bytes[0], bytes[1], bytes[2], bytes[3]]);
    if magic != CIAS_MAGIC
    {
        return Err(CiasError::BadMagic { found: magic });
    }
    validate_cias_frame(bytes)?;
    Ok(parse_frame_fields(bytes, payload_len_from_header(bytes)))
}

fn validate_cias_frame(bytes: &[u8]) -> Result<(), CiasError>
{
    let payload_len = payload_len_from_header(bytes);
    if payload_len > CIAS_SCAN_MAX_PAYLOAD
    {
        return Err(CiasError::PayloadTooLong {
            length: payload_len,
            maximum: CIAS_SCAN_MAX_PAYLOAD,
        });
    }
    let expected = CIAS_HEADER_LEN + payload_len;
    if bytes.len() != expected
    {
        return Err(CiasError::FrameLengthMismatch {
            expected,
            actual: bytes.len(),
        });
    }

    let received = u16::from_le_bytes([bytes[4], bytes[5]]);
    let calculated = cias_checksum(&bytes[CIAS_HEADER_LEN..]);
    if received != calculated
    {
        return Err(CiasError::ChecksumMismatch { received, calculated });
    }
    Ok(())
}

/// OTA worker 只消费这六类响应；0x0502 是主机发出的数据，不作为响应入队。
pub const fn is_ota_response(cmd: u16) -> bool
{
    matches!(
        cmd,
        CMD_OTA_START | CMD_OTA_DATA_OK | CMD_OTA_SUCCESS |
            CMD_OTA_FAIL | CMD_OTA_CHECKSUM_ERROR | CMD_OTA_DATA_FINISH
    )
}

fn find_magic(bytes: &[u8]) -> Option<usize>
{
    let magic = CIAS_MAGIC.to_le_bytes();
    bytes.windows(magic.len()).position(|window| window == magic)
}

impl CiasDecoder
{
    /// 新建空解析器；每次连接或重进桥接时由 worker 重新创建。
    pub fn new() -> Self
    {
        Self::default()
    }

    /// 返回留在解析器里的杂字节、半个魔数或未收全帧的字节数。
    pub fn buffered_len(&self) -> usize
    {
        self.buffer.len()
    }

    /// 没有完整魔数时只留末尾 3 字节，避免丢掉跨分片的魔数。
    fn keep_magic_suffix(&mut self)
    {
        if self.buffer.len() > 3
        {
            let keep_from = self.buffer.len() - 3;
            self.buffer.drain(..keep_from);
        }
    }

    fn discard_false_magic(&mut self, index: usize)
    {
        if index > 0
        {
            self.buffer.drain(..index);
        }
    }

    /// 喂入任意 CIAS 分片，返回已收全且校验通过的 OTA 响应。
    pub fn push(&mut self, data: &[u8]) -> Vec<CiasFrame>
    {
        self.buffer.extend_from_slice(data);
        let mut frames = Vec::new();
        loop
        {
            let Some(index) = find_magic(&self.buffer) else
            {
                self.keep_magic_suffix();
                break;
            };
            self.discard_false_magic(index);
            if self.buffer.len() < CIAS_HEADER_LEN
            {
                break;
            }
            if !self.prepare_complete_frame(&mut frames)
            {
                break;
            }
        }
        frames
    }

    /// buffer 已以魔数开头；false 表示还要等字节，true 表示可以继续找下一帧。
    fn prepare_complete_frame(&mut self, frames: &mut Vec<CiasFrame>) -> bool
    {
        let payload_len = payload_len_from_header(&self.buffer);
        if payload_len > CIAS_SCAN_MAX_PAYLOAD
        {
            self.buffer.drain(..1);
            return true;
        }
        let total_len = CIAS_HEADER_LEN + payload_len;
        if self.buffer.len() < total_len
        {
            return false;
        }

        let bytes = self.buffer[..total_len].to_vec();
        self.buffer.drain(..total_len);
        if let Ok(frame) = decode_cias_frame(&bytes)
        {
            if is_ota_response(frame.cmd)
            {
                frames.push(frame);
            }
        }
        true
    }
}

#[cfg(test)]
mod tests
{
    use super::*;

    fn header_with_payload_len(payload_len: u16) -> Vec<u8>
    {
        let mut bytes = Vec::new();
        bytes.extend_from_slice(&CIAS_MAGIC.to_le_bytes());
        bytes.extend_from_slice(&0_u16.to_le_bytes());
        bytes.extend_from_slice(&CMD_OTA_START.to_le_bytes());
        bytes.extend_from_slice(&payload_len.to_le_bytes());
        bytes.extend_from_slice(&CIAS_VERSION.to_le_bytes());
        bytes.extend_from_slice(&CIAS_DEFAULT_FILL.to_le_bytes());
        bytes
    }

    #[test]
    fn start_frame_matches_python_little_endian_layout()
    {
        let size = 0x1234_5678_u32;
        let frame = encode_cias_frame(CMD_OTA_START, &size.to_le_bytes()).unwrap();
        let expected = [
            0xA5, 0xA5, 0x5A, 0x5A, 0x14, 0x01, 0x01, 0x05,
            0x04, 0x00, 0x01, 0x00, 0x78, 0x56, 0x34, 0x12,
            0x78, 0x56, 0x34, 0x12,
        ];
        assert_eq!(frame, expected);
    }

    #[test]
    fn empty_finish_frame_has_zero_checksum_and_no_payload()
    {
        let frame = encode_cias_frame(CMD_OTA_DATA_FINISH, &[]).unwrap();
        assert_eq!(frame.len(), CIAS_HEADER_LEN);
        assert_eq!(&frame[4..6], &[0, 0]);
        assert_eq!(decode_cias_frame(&frame).unwrap().cmd, CMD_OTA_DATA_FINISH);
    }

    #[test]
    fn checksum_covers_only_payload_and_wraps_u16()
    {
        assert_eq!(cias_checksum(&[0xFF; 256]), 0xFF00);
        assert_eq!(cias_checksum(&[]), 0);
    }

    #[test]
    fn encode_rejects_more_than_1024_payload_bytes()
    {
        assert_eq!(
            encode_cias_frame(CMD_OTA_DATA, &vec![0; 1025]),
            Err(CiasError::PayloadTooLong { length: 1025, maximum: 1024 })
        );
        assert!(encode_cias_frame(CMD_OTA_DATA, &vec![0; 1024]).is_ok());
    }

    #[test]
    fn decode_reports_bad_magic_length_and_checksum()
    {
        let mut bad_magic = encode_cias_frame(CMD_OTA_START, &[]).unwrap();
        bad_magic[0] = 0;
        assert!(matches!(decode_cias_frame(&bad_magic), Err(CiasError::BadMagic { .. })));
        let short = encode_cias_frame(CMD_OTA_START, &[1]).unwrap();
        assert!(matches!(decode_cias_frame(&short[..16]), Err(CiasError::FrameLengthMismatch { .. })));
        let mut bad_sum = encode_cias_frame(CMD_OTA_START, &[1]).unwrap();
        bad_sum[4] ^= 1;
        assert!(matches!(decode_cias_frame(&bad_sum), Err(CiasError::ChecksumMismatch { .. })));
    }

    #[test]
    fn decoder_reassembles_one_byte_splits()
    {
        let bytes = encode_cias_frame(CMD_OTA_DATA_OK, &1_u32.to_le_bytes()).unwrap();
        let mut decoder = CiasDecoder::new();
        let mut frames = Vec::new();
        for byte in bytes
        {
            frames.extend(decoder.push(&[byte]));
        }
        assert_eq!(frames.len(), 1);
        assert_eq!(frames[0].payload, 1_u32.to_le_bytes());
        assert_eq!(decoder.buffered_len(), 0);
    }

    #[test]
    fn decoder_filters_outgoing_data_and_returns_two_responses()
    {
        let mut bytes = encode_cias_frame(CMD_OTA_DATA, &[1, 2]).unwrap();
        bytes.extend(encode_cias_frame(CMD_OTA_DATA_OK, &0_u32.to_le_bytes()).unwrap());
        bytes.extend(encode_cias_frame(CMD_OTA_SUCCESS, &[]).unwrap());
        let frames = CiasDecoder::new().push(&bytes);
        let commands = frames.iter().map(|frame| frame.cmd).collect::<Vec<_>>();
        assert_eq!(commands, [CMD_OTA_DATA_OK, CMD_OTA_SUCCESS]);
    }

    #[test]
    fn decoder_discards_noise_and_keeps_split_magic_suffix()
    {
        let frame = encode_cias_frame(CMD_OTA_START, &[]).unwrap();
        let mut decoder = CiasDecoder::new();
        assert!(decoder.push(b"noise\xA5\xA5").is_empty());
        assert_eq!(decoder.buffered_len(), 3);
        let frames = decoder.push(&frame[2..]);
        assert_eq!(frames.len(), 1);
    }

    #[test]
    fn decoder_rejects_bad_checksum_like_firmware()
    {
        let mut bytes = encode_cias_frame(CMD_OTA_START, &[1]).unwrap();
        bytes[16] ^= 1;
        bytes.extend(encode_cias_frame(CMD_OTA_SUCCESS, &[]).unwrap());
        let frames = CiasDecoder::new().push(&bytes);
        assert_eq!(frames.len(), 1);
        assert_eq!(frames[0].cmd, CMD_OTA_SUCCESS);
    }

    #[test]
    fn decoder_recovers_from_oversize_false_magic()
    {
        let mut bytes = header_with_payload_len(2049);
        bytes.extend(encode_cias_frame(CMD_OTA_SUCCESS, &[]).unwrap());
        let frames = CiasDecoder::new().push(&bytes);
        assert_eq!(frames.len(), 1);
        assert_eq!(frames[0].cmd, CMD_OTA_SUCCESS);
    }

    #[test]
    fn decoder_waits_for_declared_2048_byte_payload()
    {
        let header = header_with_payload_len(2048);
        let mut decoder = CiasDecoder::new();
        assert!(decoder.push(&header).is_empty());
        assert_eq!(decoder.buffered_len(), CIAS_HEADER_LEN);
    }
}
