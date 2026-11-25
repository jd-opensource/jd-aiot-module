/* ========================== XModem 会话框架卡 ==========================
 * 职责：纯状态推进 AT 握手、XMODEM 接收、超时和六类故障，不碰串口与文件。
 *
 *   来源（入口 4）                 关键链路（本模块）                    去向（出口 4）
 * ① AT/RX 字节 ──► XmodemSession::feed ─► 找帧/验包/记序号 ─► Send/Write
 * ② 500ms/1s 节拍 ─► XmodemSession::tick ─[时间到]─► 0802/C/PID ─► Send
 * ③ 故障按钮 ────► XmodemSession::trigger_fault ─► CAN/故障设置 ─► Action
 * ④ I/O 错误 ────► XmodemSession::fail ─► 保留已写数据 ─► Finished
 *
 * [前置条件] 首包前 60 秒无进展失败；首包后 120 秒无任何 RX 失败
 * 时序：0801 → 8801 → 0802 每 500ms → 8802 → 首包前 C 每 1s → 数据/EOT
 * ==================================================================== */

use jproto::at::{
    decode_at_frame, encode_at_frame, find_at_frame, AtFrame, AT_HEADER_LEN, AT_SIGNATURE,
};
use jproto::xmodem::{
    frame_len_for_preamble, next_sequence, parse_packet, trim_final_payload, SequenceDisposition,
    SequenceTracker, XmodemPacket, ACK, CAN, CRC_REQUEST, EOT, NACK, SOH,
    XMODEM_BLOCK_SIZE,
};

use crate::xmodem::fault::{FaultState, XmodemButtonState, XmodemFault};

const WRITE_OTA_START: u16 = 0x0801;
const WRITE_OTA_START_RSP: u16 = 0x8801;
const READ_OTA_START: u16 = 0x0802;
const READ_OTA_START_RSP: u16 = 0x8802;
const READ_PID_REQ: u16 = 0x0105;
const AT_SUFFIX_LEN: usize = 4;
const REQUEST_INTERVAL_MS: u64 = 500;
const CRC_INTERVAL_MS: u64 = 1_000;
const PREVIEW_INTERVAL_MS: u64 = 1_000;
const DROP_LOG_INTERVAL_MS: u64 = 1_000;
const PROGRESS_TIMEOUT_MS: u64 = 60_000;
const IDLE_TIMEOUT_MS: u64 = 120_000;
const RX_PREVIEW_LEN: usize = 16;

/// 会话产生的副作用，由 worker 按 Vec 顺序执行。
#[derive(Debug, Clone, PartialEq, Eq)]
pub(crate) enum XmodemAction
{
    Send(Vec<u8>),
    Write(Vec<u8>),
    Log { message: String, level: &'static str },
    Progress { message: String, progress: Option<u32> },
    Finished { ok: bool, message: String },
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Phase
{
    WaitOtaStart,
    WaitReadStartRsp,
    Xmodem,
    Done,
}

/// 可变状态只由接收 worker 写入；时间统一为启动后的毫秒数。
pub(crate) struct XmodemSession
{
    phase: Phase, /* 当前握手/接收/结束阶段 */
    rx: Vec<u8>, /* 跨 read 保留的 AT 或 XMODEM 字节 */
    sequence: SequenceTracker, /* 最近接受的新包序号 */
    faults: FaultState, /* 六个故障按钮对应状态 */
    firmware_size: usize, /* 0801 声明的固件字节数 */
    received_bytes: usize, /* 已交给文件写入的字节数 */
    received_packets: u64, /* 已接受且未重复的数据包数 */
    bad_packets: u64, /* 校验、序号和注入坏包数 */
    total_packets: Option<u64>, /* 按当前块长估算的总包数 */
    started: bool, /* 是否已收满任意 SOH/STX 帧 */
    deadline_ms: u64, /* 首包前无进展超时时刻 */
    last_rx_ms: u64, /* 最近一次收到任意字节的时间 */
    next_request_ms: u64, /* 下次发送 0802 的时间 */
    next_crc_ms: u64, /* 下次发送 C 的时间 */
    next_pid_ms: u64, /* 下次发送 PID 干扰的时间 */
    last_preview_ms: Option<u64>, /* 上次 RX 预览时间 */
    last_drop_log_ms: Option<u64>, /* 上次丢 ACK 日志时间 */
}

fn send_at(aid: u16, payload: &[u8]) -> XmodemAction
{
    let frame = encode_at_frame(aid, payload).expect("固定 AT 请求长度必须合法");
    XmodemAction::Send(frame)
}

fn send_byte(byte: u8) -> XmodemAction
{
    XmodemAction::Send(vec![byte])
}

fn log(message: impl Into<String>, level: &'static str) -> XmodemAction
{
    XmodemAction::Log {
        message: message.into(),
        level,
    }
}

fn total_packets(firmware_size: usize, block_size: usize) -> Option<u64>
{
    if firmware_size == 0
    {
        return None;
    }
    let blocks = firmware_size / block_size + usize::from(firmware_size % block_size != 0);
    Some(blocks as u64)
}

fn preview_hex(data: &[u8]) -> String
{
    data.iter()
        .take(RX_PREVIEW_LEN)
        .map(|byte| format!("{byte:02X}"))
        .collect::<Vec<_>>()
        .join(" ")
}

fn payload_firmware_size(payload: &[u8]) -> usize
{
    if payload.len() < 4
    {
        return 0;
    }
    u32::from_be_bytes([payload[0], payload[1], payload[2], payload[3]]) as usize
}

impl XmodemSession
{
    /// 建立等待 0801 的会话；now_ms 是 worker 启动后的毫秒数。
    pub(crate) fn new(now_ms: u64) -> Self
    {
        Self {
            phase: Phase::WaitOtaStart,
            rx: Vec::new(),
            sequence: SequenceTracker::new(),
            faults: FaultState::default(),
            firmware_size: 0,
            received_bytes: 0,
            received_packets: 0,
            bad_packets: 0,
            total_packets: None,
            started: false,
            deadline_ms: now_ms + PROGRESS_TIMEOUT_MS,
            last_rx_ms: now_ms,
            next_request_ms: now_ms,
            next_crc_ms: now_ms,
            next_pid_ms: now_ms,
            last_preview_ms: None,
            last_drop_log_ms: None,
        }
    }

    /// 返回主线程所需的停止键和六个故障按钮状态。
    pub(crate) fn buttons(&self) -> XmodemButtonState
    {
        let faults_enabled = self.phase == Phase::Xmodem;
        let stop_enabled = !self.is_finished();
        self.faults.buttons(faults_enabled, stop_enabled)
    }

    /// 返回会话是否已经结束，worker 据此停止解析但保持串口打开。
    pub(crate) fn is_finished(&self) -> bool
    {
        self.phase == Phase::Done
    }

    #[cfg(test)]
    pub(crate) fn statistics(&self) -> (usize, u64, u64)
    {
        (self.received_bytes, self.received_packets, self.bad_packets)
    }

    fn progress(&self) -> Option<u32>
    {
        let total = self.total_packets?;
        if total == 0
        {
            return Some(100);
        }
        Some(((self.received_packets.saturating_mul(100) / total).min(100)) as u32)
    }

    fn status_text(&self, prefix: &str) -> String
    {
        format!("{prefix}  ({} 包 / {} 字节)", self.received_packets, self.received_bytes)
    }

    fn progress_action(&self) -> XmodemAction
    {
        XmodemAction::Progress {
            message: self.status_text("接收中..."),
            progress: self.progress(),
        }
    }

    fn finish(&mut self, ok: bool, reason: Option<String>) -> Vec<XmodemAction>
    {
        if self.is_finished()
        {
            return Vec::new();
        }
        self.phase = Phase::Done;
        self.faults.reset();
        self.rx.clear();
        let message = if ok
        {
            self.status_text("接收完成")
        }
        else
        {
            let detail = reason.unwrap_or_else(|| "未知错误".to_string());
            format!("{}: {detail}", self.status_text("接收中止"))
        };
        vec![XmodemAction::Finished { ok, message }]
    }

    /// 串口或文件失败时结束会话；已经写出的部分文件由 worker 保留。
    pub(crate) fn fail(&mut self, reason: String) -> Vec<XmodemAction>
    {
        self.finish(false, Some(reason))
    }

    fn start_ota_request(&mut self, payload: &[u8], now_ms: u64) -> Vec<XmodemAction>
    {
        self.firmware_size = payload_firmware_size(payload);
        self.total_packets = total_packets(self.firmware_size, XMODEM_BLOCK_SIZE);
        self.phase = Phase::WaitReadStartRsp;
        self.deadline_ms = now_ms + PROGRESS_TIMEOUT_MS;
        self.next_request_ms = now_ms;
        vec![
            send_at(WRITE_OTA_START_RSP, &[0]),
            log(format!("收到 WRITE_OTA_START, size={}", self.firmware_size), "ok"),
            XmodemAction::Progress {
                message: self.status_text("收到 WRITE_OTA_START..."),
                progress: self.progress(),
            },
        ]
    }

    fn start_xmodem(&mut self, now_ms: u64) -> Vec<XmodemAction>
    {
        self.phase = Phase::Xmodem;
        self.deadline_ms = now_ms + PROGRESS_TIMEOUT_MS;
        self.next_crc_ms = now_ms;
        self.last_rx_ms = now_ms;
        vec![
            log("收到 READ_OTA_START_RSP, 进入 XMODEM", "ok"),
            XmodemAction::Progress {
                message: self.status_text("接收中..."),
                progress: self.progress(),
            },
        ]
    }

    fn handle_at_frame(&mut self, frame: AtFrame, now_ms: u64) -> Vec<XmodemAction>
    {
        if self.phase == Phase::WaitOtaStart && frame.aid == WRITE_OTA_START
        {
            return self.start_ota_request(&frame.payload, now_ms);
        }
        if self.phase == Phase::WaitReadStartRsp && frame.aid == READ_OTA_START_RSP
        {
            return self.start_xmodem(now_ms);
        }
        vec![log(format!("握手阶段收到未预期 aid=0x{:04X}", frame.aid), "warn")]
    }

    fn incomplete_signature(&self) -> Option<usize>
    {
        let index = self.rx.windows(AT_SIGNATURE.len()).rposition(|window| window == AT_SIGNATURE)?;
        if self.rx.len() - index >= AT_HEADER_LEN
        {
            return None;
        }
        Some(index)
    }

    fn keep_at_suffix(&mut self)
    {
        if let Some(index) = self.incomplete_signature()
        {
            self.rx.drain(..index);
            return;
        }
        let keep = self.rx.len().min(AT_SUFFIX_LEN);
        let drop = self.rx.len() - keep;
        self.rx.drain(..drop);
    }

    fn feed_at(&mut self, now_ms: u64, actions: &mut Vec<XmodemAction>)
    {
        loop
        {
            let Some(found) = find_at_frame(&self.rx) else
            {
                self.keep_at_suffix();
                return;
            };
            if !found.complete
            {
                self.rx.drain(..found.index);
                return;
            }
            let end = found.index + found.total_len;
            let frame = decode_at_frame(&self.rx[found.index..end])
                .expect("查帧成功必须能通过完整校验");
            self.rx.drain(..end);
            actions.extend(self.handle_at_frame(frame, now_ms));
            if self.phase == Phase::Xmodem
            {
                self.feed_packets(now_ms, actions);
                return;
            }
        }
    }

    fn note_rx_preview(&mut self, data: &[u8], now_ms: u64) -> Option<XmodemAction>
    {
        let due = self.last_preview_ms.map_or(true, |last| {
            now_ms.saturating_sub(last) >= PREVIEW_INTERVAL_MS
        });
        if self.started && !due
        {
            return None;
        }
        self.last_preview_ms = Some(now_ms);
        let suffix = if data.len() > RX_PREVIEW_LEN
        {
            "…"
        }
        else
        {
            ""
        };
        Some(log(format!("RX<{}B> {}{suffix}", data.len(), preview_hex(data)), "mon"))
    }

    /// 喂入任意串口分片；返回需要顺序执行的发送、写文件和上报动作。
    pub(crate) fn feed(&mut self, data: &[u8], now_ms: u64) -> Vec<XmodemAction>
    {
        if self.is_finished() || data.is_empty()
        {
            return Vec::new();
        }
        let mut actions = Vec::new();
        self.last_rx_ms = now_ms;
        actions.extend(self.note_rx_preview(data, now_ms));
        if self.faults.reboot_pid
        {
            return actions;
        }
        self.rx.extend_from_slice(data);
        if self.phase == Phase::Xmodem
        {
            self.feed_packets(now_ms, &mut actions);
        }
        else
        {
            self.feed_at(now_ms, &mut actions);
        }
        actions
    }

    fn reject_packet(&mut self, message: String, actions: &mut Vec<XmodemAction>)
    {
        self.bad_packets += 1;
        actions.push(log(message, "err"));
        actions.push(send_byte(NACK));
    }

    fn ack_data(&mut self, now_ms: u64, actions: &mut Vec<XmodemAction>)
    {
        if !self.faults.drop_ack
        {
            actions.push(send_byte(ACK));
            return;
        }
        let should_log = self.last_drop_log_ms.map_or(true, |last| {
            now_ms.saturating_sub(last) >= DROP_LOG_INTERVAL_MS
        });
        if should_log
        {
            self.last_drop_log_ms = Some(now_ms);
            actions.push(log("故障注入：丢弃数据 ACK", "warn"));
        }
    }

    fn note_full_frame(&mut self, preamble: u8, actions: &mut Vec<XmodemAction>)
    {
        let block_size = if preamble == SOH
        {
            128
        }
        else
        {
            1024
        };
        self.total_packets = total_packets(self.firmware_size, block_size);
        if self.started
        {
            return;
        }
        self.started = true;
        let mode = if preamble == SOH
        {
            "XMODEM-128"
        }
        else
        {
            "XMODEM-1K"
        };
        actions.push(log(format!("{mode} 模式 (块 {block_size}B)"), "ok"));
    }

    fn accept_new_packet(
        &mut self,
        packet: XmodemPacket<'_>,
        now_ms: u64,
        actions: &mut Vec<XmodemAction>,
    )
    {
        if self.firmware_size > 0 && self.received_bytes >= self.firmware_size
        {
            self.ack_data(now_ms, actions);
            return;
        }
        let data = trim_final_payload(packet.payload, self.firmware_size, self.received_bytes);
        self.received_bytes += data.len();
        self.received_packets += 1;
        actions.push(XmodemAction::Write(data.to_vec()));
        actions.push(self.progress_action());
        self.ack_data(now_ms, actions);
    }

    fn accept_valid_packet(
        &mut self,
        packet: XmodemPacket<'_>,
        now_ms: u64,
        actions: &mut Vec<XmodemAction>,
    )
    {
        if self.sequence.last().is_none() && packet.sequence != 1
        {
            actions.push(log(format!("首包序号 {} 不是 1, 以它为基准", packet.sequence), "warn"));
        }
        match self.sequence.accept(packet.sequence)
        {
            Ok(SequenceDisposition::Duplicate) => self.ack_data(now_ms, actions),
            Ok(SequenceDisposition::New) => self.accept_new_packet(packet, now_ms, actions),
            Err(_) =>
            {
                let expected = next_sequence(self.sequence.last().unwrap_or(0));
                let message = format!("包 {} 序号跳变, expect={expected}", packet.sequence);
                self.reject_packet(message, actions);
            }
        }
    }

    fn process_frame(&mut self, frame: &[u8], now_ms: u64, actions: &mut Vec<XmodemAction>)
    {
        self.note_full_frame(frame[0], actions);
        let packet = match parse_packet(frame)
        {
            Ok(packet) => packet,
            Err(error) =>
            {
                self.reject_packet(error.to_string(), actions);
                return;
            }
        };
        if self.faults.take_next_packet_nack()
        {
            self.reject_packet(format!("故障注入：包 {} NACK", packet.sequence), actions);
            return;
        }
        self.accept_valid_packet(packet, now_ms, actions);
    }

    fn process_eot(&mut self, actions: &mut Vec<XmodemAction>)
    {
        if self.faults.take_eot_first_nack()
        {
            actions.push(log("故障注入：EOT 首次 NACK", "warn"));
            actions.push(send_byte(NACK));
            return;
        }
        if self.faults.eot_no_ack
        {
            actions.push(log("故障注入：丢弃 EOT ACK", "warn"));
            return;
        }
        actions.push(send_byte(ACK));
        actions.extend(self.finish(true, None));
    }

    fn feed_packets(&mut self, now_ms: u64, actions: &mut Vec<XmodemAction>)
    {
        while let Some(&preamble) = self.rx.first()
        {
            if preamble == EOT
            {
                self.rx.drain(..1);
                self.process_eot(actions);
                return;
            }
            if preamble == CAN
            {
                self.rx.drain(..1);
                actions.extend(self.finish(false, Some("对端 CAN 中止".to_string())));
                return;
            }
            let Some(frame_len) = frame_len_for_preamble(preamble) else
            {
                self.rx.drain(..1);
                continue;
            };
            if self.rx.len() < frame_len
            {
                return;
            }
            let frame: Vec<u8> = self.rx.drain(..frame_len).collect();
            self.process_frame(&frame, now_ms, actions);
        }
    }

    /// 触发六个故障；未进入 XMODEM 或已经结束时直接忽略。
    pub(crate) fn trigger_fault(&mut self, fault: XmodemFault, now_ms: u64) -> Vec<XmodemAction>
    {
        if self.phase != Phase::Xmodem
        {
            return Vec::new();
        }
        if fault == XmodemFault::CanAbort
        {
            let mut actions = vec![XmodemAction::Send(vec![CAN, CAN])];
            actions.extend(self.finish(false, Some("故障注入：已发送双 CAN".to_string())));
            return actions;
        }
        self.faults.trigger(fault);
        if fault == XmodemFault::RebootPid
        {
            self.rx.clear();
            self.next_pid_ms = now_ms;
        }
        vec![log(format!("故障注入：{fault:?}"), "warn")]
    }

    fn timeout_reason(&self, now_ms: u64) -> Option<String>
    {
        if self.started
        {
            if now_ms.saturating_sub(self.last_rx_ms) >= IDLE_TIMEOUT_MS
            {
                return Some("传输中断 (120s 无数据)".to_string());
            }
            return None;
        }
        if now_ms < self.deadline_ms
        {
            return None;
        }
        if self.phase == Phase::Xmodem
        {
            return Some("等待 ESP32 超时 (未收到 XMODEM 首包)".to_string());
        }
        Some("等待 ESP32 超时 (无 OTA 请求)".to_string())
    }

    /// 判断是否到达首包前的 CRC 请求时刻；now_ms 使用会话单调时钟。
    fn should_request_crc(&self, now_ms: u64) -> bool
    {
        self.phase == Phase::Xmodem && !self.started && now_ms >= self.next_crc_ms
    }

    fn periodic_requests(&mut self, now_ms: u64, actions: &mut Vec<XmodemAction>)
    {
        if self.faults.reboot_pid && now_ms >= self.next_pid_ms
        {
            self.next_pid_ms = now_ms + REQUEST_INTERVAL_MS;
            actions.push(send_at(READ_PID_REQ, &[6]));
        }
        if self.phase == Phase::WaitReadStartRsp && now_ms >= self.next_request_ms
        {
            self.next_request_ms = now_ms + REQUEST_INTERVAL_MS;
            actions.push(send_at(READ_OTA_START, &[]));
        }
        // 只有 XMODEM 首包前需要周期协商 CRC；收满首包后不再发送 C。
        if self.should_request_crc(now_ms)
        {
            self.next_crc_ms = now_ms + CRC_INTERVAL_MS;
            actions.push(send_byte(CRC_REQUEST));
        }
    }

    /// 推进超时与周期请求；now_ms 必须来自同一个单调时钟。
    pub(crate) fn tick(&mut self, now_ms: u64) -> Vec<XmodemAction>
    {
        if self.is_finished()
        {
            return Vec::new();
        }
        if let Some(reason) = self.timeout_reason(now_ms)
        {
            return self.finish(false, Some(reason));
        }
        let mut actions = Vec::new();
        self.periodic_requests(now_ms, &mut actions);
        actions
    }
}
