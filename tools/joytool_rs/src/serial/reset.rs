/* ========================== 芯片复位框架卡 ==========================
 * 职责：按 VID 生成并执行 ESP32 运行模式复位时序，不含串口打开与枚举。
 *
 * 来源（入口 1）          关键链路（本模块）                    去向（出口 1）
 * ① VID + SerialPort ─► reset_actions ─► apply_reset ─► DTR/RTS/短等待 ─► 设备运行模式
 *
 * [前置条件] VID=0x303A 走原生 USB-JTAG；其余或未知 VID 走普通 USB-UART 桥
 * 时序：DTR/RTS false 打开 → 用户要求复位 → 查 VID → 执行对应动作表
 * ================================================================== */

use serialport::SerialPort;
use std::time::Duration;

const ESP32_VID: u16 = 0x303A;
const RESET_PULSE_MS: u64 = 100;
const BRIDGE_RELEASE_MS: u64 = 50;

/// 单个复位动作；表中的重复 RTS 写入不能合并，Windows 需要再次设置才传播 DTR。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum ResetAction
{
    Dtr(bool),
    Rts(bool),
    Sleep(Duration),
}

pub(crate) const USB_JTAG_RESET: &[ResetAction] = &[
    ResetAction::Rts(false),
    ResetAction::Dtr(false),
    ResetAction::Sleep(Duration::from_millis(RESET_PULSE_MS)),
    ResetAction::Rts(true),
    ResetAction::Dtr(false),
    ResetAction::Rts(true),
    ResetAction::Sleep(Duration::from_millis(RESET_PULSE_MS)),
    ResetAction::Rts(false),
    ResetAction::Dtr(false),
];

pub(crate) const USB_BRIDGE_RESET: &[ResetAction] = &[
    ResetAction::Dtr(false),
    ResetAction::Rts(true),
    ResetAction::Sleep(Duration::from_millis(RESET_PULSE_MS)),
    ResetAction::Dtr(false),
    ResetAction::Rts(false),
    ResetAction::Sleep(Duration::from_millis(BRIDGE_RELEASE_MS)),
];

/// 选择复位动作表；vid 来自端口枚举，返回静态动作序列，不访问硬件。
pub(crate) fn reset_actions(vid: Option<u16>) -> &'static [ResetAction]
{
    if vid == Some(ESP32_VID)
    {
        return USB_JTAG_RESET;
    }
    USB_BRIDGE_RESET
}

/// 执行复位；port 为 worker 独占串口，vid 决定动作表，返回首个控制线写入错误。
pub(crate) fn apply_reset(port: &mut dyn SerialPort, vid: Option<u16>) -> serialport::Result<()>
{
    for action in reset_actions(vid)
    {
        match *action
        {
            ResetAction::Dtr(level) => port.write_data_terminal_ready(level)?,
            ResetAction::Rts(level) => port.write_request_to_send(level)?,
            ResetAction::Sleep(duration) => std::thread::sleep(duration),
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests
{
    use super::*;

    #[test]
    fn native_usb_keeps_dtr_low_and_repeats_rts_assert()
    {
        let actions = reset_actions(Some(ESP32_VID));
        assert_eq!(actions, USB_JTAG_RESET);
        assert!(actions.iter().all(|action| *action != ResetAction::Dtr(true)));
        assert_eq!(
            actions
                .iter()
                .filter(|action| **action == ResetAction::Rts(true))
                .count(),
            2
        );
        assert_eq!(actions.last(), Some(&ResetAction::Dtr(false)));
    }

    #[test]
    fn bridge_and_unknown_vid_use_classic_run_mode_pulse()
    {
        for vid in [Some(0x10C4), None]
        {
            let actions = reset_actions(vid);
            assert_eq!(actions, USB_BRIDGE_RESET);
            assert_eq!(actions.first(), Some(&ResetAction::Dtr(false)));
            assert!(actions.contains(&ResetAction::Sleep(Duration::from_millis(BRIDGE_RELEASE_MS))));
            assert!(actions.iter().all(|action| *action != ResetAction::Dtr(true)));
        }
    }
}
