/* ========================== CIAS 组帧框架卡 ==========================
 * 职责：只生成 US673 OTA 线上字节并解释 ACK 序号，不读写串口。
 *
 *   来源（入口 3）              关键链路（本模块）                 去向（出口 1）
 * ① 进入桥接 ─► enter_bridge_frame ─► jproto AT ─► 0F0B 字节
 * ② 固件与 seq ─► start/data/finish_frame ─► jproto CIAS ─► 小端帧
 * ③ DATA_OK ─► sequence_after_ack ─[payload>=4B]─► 下一轮 seq
 *
 * [前置条件] DATA 固件片段不超过 1020 字节；短 ACK 不改变当前 seq
 * ==================================================================== */

use jproto::at::encode_at_frame;
use jproto::cias::{
    CiasError, CiasFrame, encode_cias_frame, CMD_OTA_DATA, CMD_OTA_DATA_FINISH, CMD_OTA_START,
    OTA_DATA_CHUNK_SIZE,
};

pub(crate) const PT_ENTER_AID: u16 = 0x0F0B;
pub(crate) const PT_EXIT_MAGIC: [u8; 8] = [0x5E, 0x71, 0x3D, 0xB0, 0x0B, 0xE1, 0x17, 0x99];
pub(crate) const MAX_FIRMWARE_SIZE: usize = 2 * 1024 * 1024;
const SEQUENCE_SIZE: usize = 4;

/// 生成无负载的 0F0B AT 帧；返回九字节进入桥接请求。
pub(crate) fn enter_bridge_frame() -> Vec<u8>
{
    encode_at_frame(PT_ENTER_AID, &[]).expect("空 AT 帧长度固定合法")
}

/// 生成 START 帧；size 为固件字节数，返回小端 size 负载的 CIAS 帧。
pub(crate) fn start_frame(size: u32) -> Vec<u8>
{
    encode_cias_frame(CMD_OTA_START, &size.to_le_bytes()).expect("START 负载固定四字节")
}

/// 生成 DATA 帧；sequence 从 0 开始，data 最多 1020 字节，返回带序号的 CIAS 帧。
pub(crate) fn data_frame(sequence: u32, data: &[u8]) -> Result<Vec<u8>, CiasError>
{
    if data.len() > OTA_DATA_CHUNK_SIZE
    {
        return Err(CiasError::PayloadTooLong {
            length: data.len(),
            maximum: OTA_DATA_CHUNK_SIZE,
        });
    }
    let mut payload = Vec::with_capacity(SEQUENCE_SIZE + data.len());
    payload.extend_from_slice(&sequence.to_le_bytes());
    payload.extend_from_slice(data);
    encode_cias_frame(CMD_OTA_DATA, &payload)
}

/// 生成 FINISH 帧；无参数，返回 16 字节空负载 CIAS 帧。
pub(crate) fn finish_frame() -> Vec<u8>
{
    encode_cias_frame(CMD_OTA_DATA_FINISH, &[]).expect("FINISH 负载固定为空")
}

/// 按 DATA_OK 校准下一包序号；frame 为 ACK，current 为刚确认的序号。
pub(crate) fn sequence_after_ack(frame: &CiasFrame, current: usize) -> usize
{
    if frame.payload.len() < SEQUENCE_SIZE
    {
        return current + 1;
    }
    let bytes = [frame.payload[0], frame.payload[1], frame.payload[2], frame.payload[3]];
    usize::try_from(u32::from_le_bytes(bytes)).unwrap_or(usize::MAX) + 1
}

#[cfg(test)]
mod tests
{
    use super::*;
    use jproto::cias::{cias_checksum, decode_cias_frame, CIAS_HEADER_LEN};

    #[test]
    fn enter_and_start_frames_match_wire_layout()
    {
        assert_eq!(enter_bridge_frame(), [0x41, 0x54, 0, 1, 0x0F, 0x0B, 0, 0, 0xB0]);
        let frame = start_frame(0x1234_5678);
        assert_eq!(&frame[..4], &[0xA5, 0xA5, 0x5A, 0x5A]);
        assert_eq!(&frame[6..10], &[0x01, 0x05, 0x04, 0x00]);
        assert_eq!(&frame[16..], &[0x78, 0x56, 0x34, 0x12]);
    }

    #[test]
    fn data_frames_bound_payload_and_keep_short_tail()
    {
        let full = data_frame(7, &vec![0xA5; OTA_DATA_CHUNK_SIZE]).unwrap();
        assert_eq!(full.len(), CIAS_HEADER_LEN + SEQUENCE_SIZE + OTA_DATA_CHUNK_SIZE);
        assert_eq!(&full[16..20], &7_u32.to_le_bytes());
        assert_eq!(cias_checksum(&full[16..]), u16::from_le_bytes([full[4], full[5]]));
        assert!(data_frame(0, &[0; OTA_DATA_CHUNK_SIZE + 1]).is_err());
        assert_eq!(data_frame(9, &[1, 2, 3]).unwrap().len(), 23);
    }

    #[test]
    fn finish_is_empty_and_ack_can_move_sequence()
    {
        let finish = finish_frame();
        assert_eq!(finish.len(), CIAS_HEADER_LEN);
        assert_eq!(decode_cias_frame(&finish).unwrap().payload, Vec::<u8>::new());
        let mut ack = CiasFrame { cmd: 0x0514, payload: vec![], version: 1, fill: 0x1234_5678 };
        assert_eq!(sequence_after_ack(&ack, 4), 5);
        ack.payload = 9_u32.to_le_bytes().to_vec();
        assert_eq!(sequence_after_ack(&ack, 4), 10);
    }
}
