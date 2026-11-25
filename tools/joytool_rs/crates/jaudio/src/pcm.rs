use crate::{AudioError, Result};

pub const WS_PCM_FRAME_BYTES: usize = 2048;
pub const WIRE_CHANNELS: usize = 4;
pub const OUTPUT_CHANNELS: usize = 2;
pub const SAMPLE_BYTES: usize = 2;
pub const WIRE_FRAME_BYTES: usize = WIRE_CHANNELS * SAMPLE_BYTES;

/// 解码当前 WS 裸 PCM；`packet` 是四声道交织数据，返回只含 CH0/CH1 的双声道样本。
pub fn decode_ws_pcm(packet: &[u8]) -> Result<Vec<i16>>
{
    // Python 只拒绝空包和非 8 字节对齐包，不把长度固定为 2048 字节。
    if packet.is_empty() || packet.len() % WIRE_FRAME_BYTES != 0
    {
        return Err(AudioError::InvalidPcmLength);
    }

    let mut output = Vec::with_capacity(packet.len() / WIRE_FRAME_BYTES * OUTPUT_CHANNELS);
    for group in packet.chunks_exact(WIRE_FRAME_BYTES)
    {
        for sample in group[..OUTPUT_CHANNELS * SAMPLE_BYTES].chunks_exact(SAMPLE_BYTES)
        {
            output.push(i16::from_le_bytes([sample[0], sample[1]]));
        }
    }
    Ok(output)
}

#[cfg(test)]
mod tests
{
    use super::*;

    #[test]
    // 每组四声道只保留 CH0/CH1，并保持小端有符号样本值。
    fn extracts_only_first_two_channels()
    {
        let pcm = [
            1, 0, 255, 255, 3, 0, 4, 0,
            0, 128, 255, 127, 7, 0, 8, 0,
        ];
        let samples = decode_ws_pcm(&pcm).expect("完整采样组应转换成功");
        assert_eq!(samples, [1, -1, -32768, 32767]);
    }

    #[test]
    // 当前正常 2048 字节 WS 帧应产生 512 个双声道样本。
    fn decodes_normal_ws_frame()
    {
        let packet = vec![0_u8; WS_PCM_FRAME_BYTES];
        let samples = decode_ws_pcm(&packet).expect("正常 WS 帧应转换成功");
        assert_eq!(samples.len(), WS_PCM_FRAME_BYTES / (SAMPLE_BYTES * OUTPUT_CHANNELS));
    }

    #[test]
    // 空 PCM、尾字节和正常长度加一都应被拒绝。
    fn rejects_empty_or_partial_channel_groups()
    {
        for length in [0, 1, 7, WS_PCM_FRAME_BYTES + 1]
        {
            let packet = vec![0_u8; length];
            assert!(matches!(decode_ws_pcm(&packet), Err(AudioError::InvalidPcmLength)));
        }
    }

    #[test]
    // PC 接受小于或大于 2048 字节的非空对齐包，不设置单包上限。
    fn accepts_any_nonempty_aligned_packet_length()
    {
        for length in [WIRE_FRAME_BYTES, WS_PCM_FRAME_BYTES + WIRE_FRAME_BYTES]
        {
            let packet = vec![0_u8; length];
            let samples = decode_ws_pcm(&packet).expect("非空对齐包应转换成功");
            assert_eq!(samples.len(), length / WIRE_FRAME_BYTES * OUTPUT_CHANNELS);
        }
    }
}
