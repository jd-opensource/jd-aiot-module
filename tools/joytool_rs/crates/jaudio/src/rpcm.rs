//! 额外兼容解析：当前 WS 主路径在 `pcm.rs`，不得把当前二进制帧交给本模块。

use crate::{AudioError, Result};

pub const RPCM_MAGIC: [u8; 4] = *b"RPCM";
pub const RPCM_SEQUENCE_BYTES: usize = 4;
pub const RPCM_HEADER_BYTES: usize = RPCM_MAGIC.len() + RPCM_SEQUENCE_BYTES;
pub const RPCM_PCM_BYTES: usize = 1024;
pub const RPCM_PACKET_BYTES: usize = RPCM_HEADER_BYTES + RPCM_PCM_BYTES;

/// 借用兼容 RPCM 负载的一帧；`sequence` 来自小端序号，`pcm` 固定为 1024 字节。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct RpcmFrame<'a>
{
    pub sequence: u32,
    pub pcm: &'a [u8],
}

/// 解析额外兼容的 RPCM 头、小端 `u32` 序号和固定 PCM；`bytes` 是完整包。
pub fn parse_rpcm(bytes: &[u8]) -> Result<RpcmFrame<'_>>
{
    // 包头或 PCM 缺字节、包尾多字节都属于不完整包。
    if bytes.len() != RPCM_PACKET_BYTES
    {
        return Err(AudioError::InvalidRpcmLength
        {
            actual: bytes.len(),
        });
    }

    // 四字节魔数不符时不把后续内容当作序号或 PCM。
    if bytes[..RPCM_MAGIC.len()] != RPCM_MAGIC
    {
        return Err(AudioError::InvalidRpcmMagic);
    }

    let sequence = u32::from_le_bytes([
        bytes[4],
        bytes[5],
        bytes[6],
        bytes[7],
    ]);
    Ok(RpcmFrame
    {
        sequence,
        pcm: &bytes[RPCM_HEADER_BYTES..],
    })
}

#[cfg(test)]
mod tests
{
    use super::*;
    use crate::pcm::decode_ws_pcm;

    // 构造带指定序号的兼容 RPCM 包，仅供额外兼容测试使用。
    fn packet(sequence: u32) -> Vec<u8>
    {
        let mut bytes = vec![0_u8; RPCM_PACKET_BYTES];
        bytes[..4].copy_from_slice(&RPCM_MAGIC);
        bytes[4..8].copy_from_slice(&sequence.to_le_bytes());
        bytes
    }

    #[test]
    // 兼容包应解析小端序号，并借用恰好 1024 字节 PCM。
    fn parses_header_sequence_and_pcm()
    {
        let bytes = packet(0x7856_3412);
        let frame = parse_rpcm(&bytes).expect("兼容 RPCM 应解析成功");
        assert_eq!(frame.sequence, 0x7856_3412);
        assert_eq!(frame.pcm.len(), RPCM_PCM_BYTES);
        assert!(std::ptr::eq(frame.pcm.as_ptr(), bytes[8..].as_ptr()));
    }

    #[test]
    // 空包、短包和长包均应报告实际长度。
    fn rejects_wrong_packet_lengths()
    {
        for length in [0, RPCM_PACKET_BYTES - 1, RPCM_PACKET_BYTES + 1]
        {
            let bytes = vec![0_u8; length];
            assert!(matches!(
                parse_rpcm(&bytes),
                Err(AudioError::InvalidRpcmLength
                {
                    actual,
                }) if actual == length
            ));
        }
    }

    #[test]
    // 长度正确但魔数错误时不得解析序号。
    fn rejects_wrong_magic()
    {
        let mut bytes = packet(9);
        bytes[0] = b'X';
        assert!(matches!(parse_rpcm(&bytes), Err(AudioError::InvalidRpcmMagic)));
    }

    #[test]
    // 兼容负载可复用裸 PCM 声道提取，但该测试不进入当前 WS 数据流。
    fn compatibility_payload_uses_raw_channel_extraction()
    {
        let bytes = packet(1);
        let frame = parse_rpcm(&bytes).expect("兼容 RPCM 应解析成功");
        let samples = decode_ws_pcm(frame.pcm).expect("兼容 PCM 应转换成功");
        assert_eq!(samples.len(), 256);
    }
}
