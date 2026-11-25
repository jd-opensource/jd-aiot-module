//! XMODEM-CRC 包、序号和末包辅助；串口收发与 ACK 由 worker 决定。

use std::error::Error;
use std::fmt::{Display, Formatter};

pub const SOH: u8 = 0x01;
pub const STX: u8 = 0x02;
pub const EOT: u8 = 0x04;
pub const ACK: u8 = 0x06;
pub const NACK: u8 = 0x15;
pub const ETB: u8 = 0x17;
pub const CAN: u8 = 0x18;
pub const CRC_REQUEST: u8 = 0x43;
pub const CTRL_Z: u8 = 0x1A;
pub const XMODEM_BLOCK_SIZE: usize = 128;
pub const XMODEM_1K_BLOCK_SIZE: usize = 1024;
pub const XMODEM_PACKET_OVERHEAD: usize = 5;

/// 已通过序号互补和 CRC 检查的借用数据包，payload 长 128 或 1024 字节。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct XmodemPacket<'a>
{
    pub sequence: u8,
    pub payload: &'a [u8],
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum XmodemError
{
    EmptyPacket,
    UnsupportedPreamble { found: u8 },
    PacketLengthMismatch { expected: usize, actual: usize },
    InvalidSequenceComplement { sequence: u8, complement: u8 },
    CrcMismatch { received: u16, calculated: u16 },
    UnexpectedSequence { expected: u8, received: u8 },
}

impl Display for XmodemError
{
    fn fmt(&self, output: &mut Formatter<'_>) -> std::fmt::Result
    {
        match self
        {
            Self::EmptyPacket => write!(output, "XModem 空包"),
            Self::UnsupportedPreamble { found } => write!(output, "XModem 帧头不支持: 0x{found:02X}"),
            Self::PacketLengthMismatch { expected, actual } =>
            {
                write!(output, "XModem 包应为 {expected} 字节，实际 {actual} 字节")
            }
            Self::InvalidSequenceComplement { sequence, complement } =>
            {
                write!(output, "XModem 包 {sequence} 的序号互补字节错误: 0x{complement:02X}")
            }
            Self::CrcMismatch { received, calculated } =>
            {
                write!(output, "XModem CRC 收到 0x{received:04X}，算出 0x{calculated:04X}")
            }
            Self::UnexpectedSequence { expected, received } =>
            {
                write!(output, "XModem 序号跳变：期望 {expected}，收到 {received}")
            }
        }
    }
}

impl Error for XmodemError {}

/// 序号处理结果：New 才写文件，Duplicate 只回 ACK，不重复写文件。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SequenceDisposition
{
    New,
    Duplicate,
}

/// 保存最后一个新包序号；首包可以是任意值，与 Python 接收端一致。
#[derive(Debug, Default)]
pub struct SequenceTracker
{
    last: Option<u8>,
}

/// XMODEM-CRC16：多项式 0x1021、初值 0、不翻转、输出不异或。
pub fn crc16_xmodem(data: &[u8]) -> u16
{
    let mut crc = 0_u16;
    for byte in data
    {
        crc ^= u16::from(*byte) << 8;
        for _ in 0..8
        {
            crc = if crc & 0x8000 != 0
            {
                (crc << 1) ^ 0x1021
            }
            else
            {
                crc << 1
            };
        }
    }
    crc
}

/// 由 SOH/STX 得到完整包长；控制字节 EOT/CAN 不是数据包，返回 None。
pub const fn frame_len_for_preamble(preamble: u8) -> Option<usize>
{
    match preamble
    {
        SOH => Some(XMODEM_BLOCK_SIZE + XMODEM_PACKET_OVERHEAD),
        STX => Some(XMODEM_1K_BLOCK_SIZE + XMODEM_PACKET_OVERHEAD),
        _ => None,
    }
}

fn validate_packet_length(bytes: &[u8]) -> Result<usize, XmodemError>
{
    let Some(&preamble) = bytes.first() else
    {
        return Err(XmodemError::EmptyPacket);
    };
    let Some(expected) = frame_len_for_preamble(preamble) else
    {
        return Err(XmodemError::UnsupportedPreamble { found: preamble });
    };
    if bytes.len() != expected
    {
        return Err(XmodemError::PacketLengthMismatch {
            expected,
            actual: bytes.len(),
        });
    }
    Ok(expected - XMODEM_PACKET_OVERHEAD)
}

fn validate_sequence_complement(bytes: &[u8]) -> Result<(), XmodemError>
{
    let sequence = bytes[1];
    let complement = bytes[2];
    if complement != !sequence
    {
        return Err(XmodemError::InvalidSequenceComplement { sequence, complement });
    }
    Ok(())
}

fn validate_packet_crc(bytes: &[u8], payload_len: usize) -> Result<(), XmodemError>
{
    let crc_index = 3 + payload_len;
    let received = u16::from_be_bytes([bytes[crc_index], bytes[crc_index + 1]]);
    let calculated = crc16_xmodem(&bytes[3..crc_index]);
    if received != calculated
    {
        return Err(XmodemError::CrcMismatch { received, calculated });
    }
    Ok(())
}

/// 解析 SOH/序号/反码/数据/CRC 大端尾；CRC 使用完整的 128 或 1024 字节数据。
pub fn parse_packet(bytes: &[u8]) -> Result<XmodemPacket<'_>, XmodemError>
{
    let payload_len = validate_packet_length(bytes)?;
    validate_sequence_complement(bytes)?;
    validate_packet_crc(bytes, payload_len)?;
    Ok(XmodemPacket {
        sequence: bytes[1],
        payload: &bytes[3..3 + payload_len],
    })
}

/// 发送端在 0xFF 后跳到 0x01，协议序号 0 不使用。
pub const fn next_sequence(last: u8) -> u8
{
    if last == 0xFF
    {
        1
    }
    else
    {
        last + 1
    }
}

impl SequenceTracker
{
    /// 新建序号记录；None 表示下一个合法 CRC 包作为首包。
    pub fn new() -> Self
    {
        Self::default()
    }

    /// 返回最后一个新包序号；重复包和跳号不会改变这个值。
    pub fn last(&self) -> Option<u8>
    {
        self.last
    }

    /// 首包和新序号推进记录，重复包不推进，跳号返回期望序号且不修改记录。
    pub fn accept(&mut self, sequence: u8) -> Result<SequenceDisposition, XmodemError>
    {
        let Some(last) = self.last else
        {
            self.last = Some(sequence);
            return Ok(SequenceDisposition::New);
        };
        if sequence == last
        {
            return Ok(SequenceDisposition::Duplicate);
        }

        let expected = next_sequence(last);
        if sequence != expected
        {
            return Err(XmodemError::UnexpectedSequence {
                expected,
                received: sequence,
            });
        }
        self.last = Some(sequence);
        Ok(SequenceDisposition::New)
    }
}

/// 按固件实际大小截掉末包填充；大小未知返回整包，已收超过大小时返回空切片。
pub fn trim_final_payload(
    payload: &[u8],
    firmware_size: usize,
    received_before: usize,
) -> &[u8]
{
    if firmware_size == 0
    {
        return payload;
    }
    let remaining = firmware_size.saturating_sub(received_before);
    let take = remaining.min(payload.len());
    &payload[..take]
}

#[cfg(test)]
mod tests
{
    use super::*;

    fn make_packet(sequence: u8, payload_len: usize) -> Vec<u8>
    {
        let preamble = if payload_len == XMODEM_BLOCK_SIZE { SOH } else { STX };
        let mut bytes = vec![preamble, sequence, !sequence];
        bytes.extend((0..payload_len).map(|index| index as u8));
        let crc = crc16_xmodem(&bytes[3..]);
        bytes.extend_from_slice(&crc.to_be_bytes());
        bytes
    }

    #[test]
    fn crc_matches_standard_check_value()
    {
        assert_eq!(crc16_xmodem(b"123456789"), 0x31C3);
        assert_eq!(crc16_xmodem(&[]), 0);
    }

    #[test]
    fn parses_128_byte_packet_and_borrowed_payload()
    {
        let bytes = make_packet(7, XMODEM_BLOCK_SIZE);
        let packet = parse_packet(&bytes).unwrap();
        assert_eq!(packet.sequence, 7);
        assert_eq!(packet.payload.len(), 128);
        assert_eq!(packet.payload[127], 127);
        assert_eq!(bytes.len(), 133);
    }

    #[test]
    fn parses_1024_byte_xmodem_1k_packet()
    {
        let bytes = make_packet(0xFF, XMODEM_1K_BLOCK_SIZE);
        let packet = parse_packet(&bytes).unwrap();
        assert_eq!(packet.sequence, 0xFF);
        assert_eq!(packet.payload.len(), 1024);
        assert_eq!(bytes.len(), 1029);
        assert_eq!(frame_len_for_preamble(STX), Some(1029));
    }

    #[test]
    fn rejects_empty_bad_preamble_and_partial_packet()
    {
        assert_eq!(parse_packet(&[]), Err(XmodemError::EmptyPacket));
        assert_eq!(
            parse_packet(&[EOT]),
            Err(XmodemError::UnsupportedPreamble { found: EOT })
        );
        let bytes = make_packet(1, XMODEM_BLOCK_SIZE);
        assert!(matches!(
            parse_packet(&bytes[..132]),
            Err(XmodemError::PacketLengthMismatch { expected: 133, actual: 132 })
        ));
    }

    #[test]
    fn rejects_bad_sequence_complement()
    {
        let mut bytes = make_packet(0x42, XMODEM_BLOCK_SIZE);
        bytes[2] = 0;
        assert_eq!(
            parse_packet(&bytes),
            Err(XmodemError::InvalidSequenceComplement { sequence: 0x42, complement: 0 })
        );
    }

    #[test]
    fn rejects_bad_crc_with_received_and_calculated_values()
    {
        let mut bytes = make_packet(1, XMODEM_BLOCK_SIZE);
        bytes[131] ^= 1;
        assert!(matches!(parse_packet(&bytes), Err(XmodemError::CrcMismatch { .. })));
    }

    #[test]
    fn sequence_accepts_first_next_and_duplicate_without_duplicate_write()
    {
        let mut tracker = SequenceTracker::new();
        assert_eq!(tracker.accept(9), Ok(SequenceDisposition::New));
        assert_eq!(tracker.accept(10), Ok(SequenceDisposition::New));
        assert_eq!(tracker.accept(10), Ok(SequenceDisposition::Duplicate));
        assert_eq!(tracker.last(), Some(10));
    }

    #[test]
    fn sequence_reports_jump_and_keeps_last_good_number()
    {
        let mut tracker = SequenceTracker::new();
        tracker.accept(1).unwrap();
        assert_eq!(
            tracker.accept(3),
            Err(XmodemError::UnexpectedSequence { expected: 2, received: 3 })
        );
        assert_eq!(tracker.last(), Some(1));
        assert_eq!(tracker.accept(2), Ok(SequenceDisposition::New));
    }

    #[test]
    fn sequence_wraps_ff_to_one_instead_of_zero()
    {
        assert_eq!(next_sequence(0xFE), 0xFF);
        assert_eq!(next_sequence(0xFF), 1);
        let mut tracker = SequenceTracker::new();
        tracker.accept(0xFF).unwrap();
        assert_eq!(tracker.accept(1), Ok(SequenceDisposition::New));
        assert_eq!(tracker.accept(0), Err(XmodemError::UnexpectedSequence { expected: 2, received: 0 }));
    }

    #[test]
    fn final_packet_is_trimmed_to_firmware_size()
    {
        let payload = [CTRL_Z; 128];
        assert_eq!(trim_final_payload(&payload, 130, 128).len(), 2);
        assert_eq!(trim_final_payload(&payload, 128, 0).len(), 128);
        assert_eq!(trim_final_payload(&payload, 128, 128).len(), 0);
        assert_eq!(trim_final_payload(&payload, 128, 129).len(), 0);
    }

    #[test]
    fn unknown_firmware_size_keeps_whole_payload()
    {
        let payload = [0x55; 128];
        assert_eq!(trim_final_payload(&payload, 0, 12345), payload);
    }
}
