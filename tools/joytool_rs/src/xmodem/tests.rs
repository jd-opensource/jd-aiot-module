/* ========================== XModem 测试框架卡 ==========================
 * 职责：直接驱动真实纯会话与 jproto，覆盖线协议、超时、六故障和末包。
 *
 *   来源（入口 3）                  关键链路（本模块）                    去向（出口 3）
 * ① AT/包分片 ──► XmodemSession::feed ─► 检查 Send/Write/Finished
 * ② 虚拟毫秒 ──► XmodemSession::tick ─► 检查 500ms/1s/60s/120s
 * ③ 六故障 ────► XmodemSession::trigger_fault ─► 检查互斥/恢复/按钮
 *
 * [前置条件] 测试不打开串口、不创建文件；make_packet 复用 jproto CRC
 * ==================================================================== */

use jproto::at::{decode_at_frame, encode_at_frame};
use jproto::xmodem::{
    crc16_xmodem, ACK, CAN, CRC_REQUEST, EOT, NACK, SOH, STX,
    XMODEM_1K_BLOCK_SIZE, XMODEM_BLOCK_SIZE,
};

use super::session::{XmodemAction, XmodemSession};
use super::worker::session_snapshot;
use super::{WorkerStatus, XmodemFault, XmodemSnapshot};

fn at(aid: u16, payload: &[u8]) -> Vec<u8>
{
    encode_at_frame(aid, payload).unwrap()
}

fn enter_xmodem(firmware_size: u32) -> XmodemSession
{
    let mut session = XmodemSession::new(0);
    session.feed(&at(0x0801, &firmware_size.to_be_bytes()), 0);
    session.feed(&at(0x8802, &[1]), 0);
    assert!(session.buttons().faults_enabled);
    session
}

fn make_packet(sequence: u8, preamble: u8) -> Vec<u8>
{
    let payload_len = if preamble == SOH
    {
        XMODEM_BLOCK_SIZE
    }
    else
    {
        XMODEM_1K_BLOCK_SIZE
    };
    let mut frame = vec![preamble, sequence, !sequence];
    frame.extend((0..payload_len).map(|index| index as u8));
    let crc = crc16_xmodem(&frame[3..]);
    frame.extend_from_slice(&crc.to_be_bytes());
    frame
}

fn sent(actions: &[XmodemAction]) -> Vec<Vec<u8>>
{
    actions.iter().filter_map(|action| match action
    {
        XmodemAction::Send(data) => Some(data.clone()),
        _ => None,
    }).collect()
}

fn written(actions: &[XmodemAction]) -> Vec<Vec<u8>>
{
    actions.iter().filter_map(|action| match action
    {
        XmodemAction::Write(data) => Some(data.clone()),
        _ => None,
    }).collect()
}

fn finished(actions: &[XmodemAction]) -> Option<bool>
{
    actions.iter().find_map(|action| match action
    {
        XmodemAction::Finished { ok, .. } => Some(*ok),
        _ => None,
    })
}

#[test]
fn handshake_repeats_0802_every_500ms_and_c_every_second()
{
    let mut session = XmodemSession::new(0);
    assert!(session.tick(0).is_empty());
    let actions = session.feed(&at(0x0801, &128_u32.to_be_bytes()), 10);
    assert_eq!(sent(&actions), vec![at(0x8801, &[0])]);
    assert_eq!(sent(&session.tick(10)), vec![at(0x0802, &[])]);
    assert!(sent(&session.tick(509)).is_empty());
    assert_eq!(sent(&session.tick(510)), vec![at(0x0802, &[])]);
    session.feed(&at(0x8802, &[0]), 510);
    assert!(session.buttons().faults_enabled);
    assert_eq!(sent(&session.tick(510)), vec![vec![CRC_REQUEST]]);
    assert!(sent(&session.tick(1_509)).is_empty());
    assert_eq!(sent(&session.tick(1_510)), vec![vec![CRC_REQUEST]]);
}

#[test]
fn first_full_packet_stops_periodic_crc_requests()
{
    let mut session = enter_xmodem(256);
    assert_eq!(sent(&session.tick(0)), vec![vec![CRC_REQUEST]]);
    session.feed(&make_packet(1, SOH), 1);
    assert!(sent(&session.tick(1)).is_empty());
    assert!(sent(&session.tick(1_000)).is_empty());
    assert!(sent(&session.tick(1_001)).is_empty());
    assert!(sent(&session.tick(5_000)).is_empty());
}

#[test]
fn at_handshake_reassembles_every_single_byte_split()
{
    let mut session = XmodemSession::new(0);
    let mut frames = Vec::new();
    for byte in at(0x0801, &128_u32.to_be_bytes())
    {
        frames.extend(sent(&session.feed(&[byte], 0)));
    }
    assert_eq!(frames, vec![at(0x8801, &[0])]);
    for byte in at(0x8802, &[1])
    {
        session.feed(&[byte], 1);
    }
    assert!(session.buttons().faults_enabled);
}

#[test]
fn direct_packet_does_not_skip_8802_and_failure_response_is_accepted()
{
    let mut session = XmodemSession::new(0);
    session.feed(&at(0x0801, &128_u32.to_be_bytes()), 0);
    let actions = session.feed(&make_packet(1, SOH), 1);
    assert!(written(&actions).is_empty());
    assert!(!session.buttons().faults_enabled);
    session.feed(&at(0x8802, &[0]), 2);
    assert!(session.buttons().faults_enabled);
}

#[test]
fn crc_uses_standard_xmodem_check_value()
{
    assert_eq!(crc16_xmodem(b"123456789"), 0x31C3);
    assert_eq!(crc16_xmodem(&[]), 0);
}

#[test]
fn fragmented_bad_packets_nack_without_consuming_next_packet_fault()
{
    let mut session = enter_xmodem(512);
    session.trigger_fault(XmodemFault::NextPacketNack, 0);
    let mut bad_id = make_packet(1, SOH);
    bad_id[2] = 0;
    assert!(session.feed(&bad_id[..40], 1).iter().all(|action| {
        !matches!(action, XmodemAction::Send(bytes) if bytes == &vec![NACK])
    }));
    let actions = session.feed(&bad_id[40..], 2);
    assert_eq!(sent(&actions), vec![vec![NACK]]);
    assert!(session.buttons().next_packet_nack_pending);
    let mut bad_crc = make_packet(1, SOH);
    bad_crc[131] ^= 1;
    assert_eq!(sent(&session.feed(&bad_crc, 3)), vec![vec![NACK]]);
    assert!(session.buttons().next_packet_nack_pending);
    let actions = session.feed(&make_packet(1, SOH), 4);
    assert!(written(&actions).is_empty());
    assert!(!session.buttons().next_packet_nack_pending);
    assert_eq!(written(&session.feed(&make_packet(1, SOH), 5)).len(), 1);
    assert_eq!(session.statistics(), (128, 1, 3));
}

#[test]
fn sequence_wrap_duplicate_ack_and_final_trim_match_firmware_size()
{
    let mut session = enter_xmodem(130);
    let first = session.feed(&make_packet(0xFF, SOH), 1);
    assert_eq!(written(&first)[0].len(), 128);
    let duplicate = session.feed(&make_packet(0xFF, SOH), 2);
    assert!(written(&duplicate).is_empty());
    assert!(sent(&duplicate).contains(&vec![ACK]));
    let wrapped = session.feed(&make_packet(1, SOH), 3);
    assert_eq!(written(&wrapped)[0].len(), 2);
    assert_eq!(session.statistics(), (130, 2, 0));
    let extra = session.feed(&make_packet(2, SOH), 4);
    assert!(written(&extra).is_empty());
    assert!(sent(&extra).contains(&vec![ACK]));
    assert_eq!(session.statistics(), (130, 2, 0));
    assert!(wrapped.iter().any(|action| {
        matches!(action, XmodemAction::Progress { progress: Some(100), .. })
    }));
}

#[test]
fn sequence_jump_nacks_then_expected_packet_recovers()
{
    let mut session = enter_xmodem(512);
    session.feed(&make_packet(1, SOH), 1);
    let jumped = session.feed(&make_packet(3, SOH), 2);
    assert!(written(&jumped).is_empty());
    assert!(sent(&jumped).contains(&vec![NACK]));
    assert_eq!(session.statistics(), (128, 1, 1));
    let recovered = session.feed(&make_packet(2, SOH), 3);
    assert_eq!(written(&recovered).len(), 1);
    assert_eq!(session.statistics(), (256, 2, 1));
}

#[test]
fn xmodem_1k_frames_are_1029_bytes_and_trim_to_one_byte()
{
    let mut session = enter_xmodem(1_025);
    let first = session.feed(&make_packet(1, STX), 1);
    assert_eq!(written(&first)[0].len(), 1_024);
    let second = session.feed(&make_packet(2, STX), 2);
    assert_eq!(written(&second)[0].len(), 1);
    assert_eq!(session.statistics().0, 1_025);
}

#[test]
fn eot_finishes_with_ack_and_peer_can_preserves_failure()
{
    let mut completed = enter_xmodem(128);
    completed.feed(&make_packet(1, SOH), 1);
    let actions = completed.feed(&[EOT], 2);
    assert!(sent(&actions).contains(&vec![ACK]));
    assert_eq!(finished(&actions), Some(true));
    assert!(!completed.buttons().faults_enabled);
    let mut cancelled = enter_xmodem(128);
    let actions = cancelled.feed(&[CAN], 1);
    assert_eq!(finished(&actions), Some(false));
    assert!(sent(&actions).is_empty());
}

#[test]
fn done_snapshot_disables_stop_and_faults_but_keeps_serial_open()
{
    let mut completed = enter_xmodem(128);
    let running = session_snapshot(&completed);
    assert_eq!(running.status, WorkerStatus::Running);
    assert!(running.running());
    assert!(!running.completed());
    assert!(running.open());
    assert!(running.buttons.stop_enabled);
    completed.feed(&make_packet(1, SOH), 1);
    completed.feed(&[EOT], 2);
    let done = session_snapshot(&completed);
    assert_eq!(done.status, WorkerStatus::Done);
    assert!(!done.running());
    assert!(done.completed());
    assert!(done.open());
    assert_eq!(done.buttons, Default::default());
    let mut failed = enter_xmodem(128);
    failed.fail("串口读失败".to_string());
    let failed_done = session_snapshot(&failed);
    assert_eq!(failed_done.status, WorkerStatus::Done);
    assert!(failed_done.completed());
    assert!(failed_done.open());
    assert_eq!(failed_done.buttons, Default::default());
}

#[test]
fn idle_and_closed_snapshots_are_not_running_completed_or_open()
{
    let idle = XmodemSnapshot::default();
    assert_eq!(idle.status, WorkerStatus::Idle);
    assert!(!idle.running());
    assert!(!idle.completed());
    assert!(!idle.open());
    assert_eq!(idle.buttons, Default::default());
    let closed = XmodemSnapshot::closed();
    assert_eq!(closed.status, WorkerStatus::Closed);
    assert!(!closed.running());
    assert!(!closed.completed());
    assert!(!closed.open());
    assert_eq!(closed.buttons, Default::default());
}

#[test]
fn first_full_bad_frame_switches_from_60s_deadline_to_120s_idle()
{
    let mut session = enter_xmodem(128);
    let mut bad = make_packet(1, SOH);
    bad[130] ^= 1;
    session.feed(&bad, 1_000);
    assert_eq!(finished(&session.tick(61_000)), None);
    assert_eq!(finished(&session.tick(120_999)), None);
    assert_eq!(finished(&session.tick(121_000)), Some(false));
}

#[test]
fn initial_deadline_is_60s_and_noise_refreshes_only_started_idle()
{
    let mut initial = XmodemSession::new(0);
    assert_eq!(finished(&initial.tick(59_999)), None);
    assert_eq!(finished(&initial.tick(60_000)), Some(false));
    let mut started = enter_xmodem(128);
    started.feed(&make_packet(1, SOH), 1_000);
    started.feed(&[0xFF], 5_000);
    assert_eq!(finished(&started.tick(124_999)), None);
    assert_eq!(finished(&started.tick(125_000)), Some(false));
}

#[test]
fn drop_ack_is_persistent_recoverable_and_does_not_drop_nack()
{
    let mut session = enter_xmodem(256);
    session.trigger_fault(XmodemFault::DropAck, 0);
    assert!(session.buttons().drop_ack_active);
    let packet = make_packet(1, SOH);
    assert!(!sent(&session.feed(&packet, 1)).contains(&vec![ACK]));
    assert!(!sent(&session.feed(&packet, 2)).contains(&vec![ACK]));
    session.trigger_fault(XmodemFault::DropAck, 3);
    assert!(!session.buttons().drop_ack_active);
    assert!(sent(&session.feed(&packet, 4)).contains(&vec![ACK]));
    let mut bad = make_packet(2, SOH);
    bad[2] = 0;
    assert!(sent(&session.feed(&bad, 5)).contains(&vec![NACK]));
}

#[test]
fn reboot_pid_clears_partial_rx_discards_new_rx_and_repeats_at_request()
{
    let mut session = enter_xmodem(256);
    let packet = make_packet(1, SOH);
    session.feed(&packet[..20], 1);
    session.trigger_fault(XmodemFault::RebootPid, 2);
    let actions = session.feed(&packet[20..], 3);
    assert!(written(&actions).is_empty());
    assert!(session.buttons().reboot_active);
    let actions = session.tick(3);
    let pid = sent(&actions).into_iter().find(|bytes| bytes.starts_with(b"AT")).unwrap();
    let frame = decode_at_frame(&pid).unwrap();
    assert_eq!(frame.aid, 0x0105);
    assert_eq!(frame.payload, [6]);
}

#[test]
fn eot_first_nack_is_one_shot_then_second_eot_succeeds()
{
    let mut session = enter_xmodem(128);
    session.trigger_fault(XmodemFault::EotFirstNack, 0);
    let first = session.feed(&[EOT], 1);
    assert_eq!(sent(&first), vec![vec![NACK]]);
    assert_eq!(finished(&first), None);
    assert!(!session.buttons().eot_first_nack_pending);
    let second = session.feed(&[EOT], 2);
    assert!(sent(&second).contains(&vec![ACK]));
    assert_eq!(finished(&second), Some(true));
}

#[test]
fn eot_no_ack_is_persistent_recoverable_and_mutually_exclusive()
{
    let mut session = enter_xmodem(128);
    session.trigger_fault(XmodemFault::EotNoAck, 0);
    assert!(sent(&session.feed(&[EOT], 1)).is_empty());
    session.trigger_fault(XmodemFault::EotFirstNack, 2);
    assert!(!session.buttons().eot_no_ack_active);
    assert!(session.buttons().eot_first_nack_pending);
    session.trigger_fault(XmodemFault::EotNoAck, 3);
    assert!(!session.buttons().eot_first_nack_pending);
    session.trigger_fault(XmodemFault::EotNoAck, 4);
    let actions = session.feed(&[EOT], 5);
    assert!(sent(&actions).contains(&vec![ACK]));
    assert_eq!(finished(&actions), Some(true));
}

#[test]
fn can_fault_sends_double_can_and_resets_all_buttons()
{
    let mut session = enter_xmodem(128);
    session.trigger_fault(XmodemFault::DropAck, 0);
    let actions = session.trigger_fault(XmodemFault::CanAbort, 1);
    assert_eq!(sent(&actions), vec![vec![CAN, CAN]]);
    assert_eq!(finished(&actions), Some(false));
    assert_eq!(session.buttons(), Default::default());
}

#[test]
fn short_0801_means_unknown_size_and_keeps_whole_payload()
{
    let mut session = XmodemSession::new(0);
    session.feed(&at(0x0801, &[1, 2]), 0);
    session.feed(&at(0x8802, &[]), 0);
    let actions = session.feed(&make_packet(7, SOH), 1);
    assert_eq!(written(&actions)[0].len(), 128);
    assert!(actions.iter().any(|action| {
        matches!(action, XmodemAction::Progress { progress: None, .. })
    }));
}
