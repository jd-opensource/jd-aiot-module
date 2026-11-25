/* ========================== 串口端口框架卡 ==========================
 * 职责：枚举端口、选择 VID 303A，并以短读超时和不复位配置打开串口。
 *
 * 来源（入口 3）          关键链路（本模块）                    去向（出口 3）
 * ① UI 刷新 ─► list_ports ─► serialport::available_ports ─► 端口列表
 * ② 自动选择 ─► detect_esp32_port ─► find_esp32_port ─► 首个 VID 303A 名称
 * ③ worker 打开 ─► open_port ─[DTR/RTS=false]─► apply_reset ─► Box<dyn SerialPort>
 *
 * [前置条件] 只有 open_port 创建句柄；创建后立即交给同一个串口 worker
 * 时序：打开 → 两根控制线置 false → 仅用户勾选时复位 → 开始读写
 * ================================================================== */

use crate::serial::reset::apply_reset;
use serialport::{SerialPort, SerialPortInfo, SerialPortType};
use std::time::Duration;

pub const ESP32_VID: u16 = 0x303A;
pub const DEFAULT_BAUD: u32 = 115_200;
pub const READ_TIMEOUT: Duration = Duration::from_millis(20);

/// 枚举系统串口；返回操作系统给出的端口列表或枚举错误。
pub fn list_ports() -> serialport::Result<Vec<SerialPortInfo>>
{
    serialport::available_ports()
}

/// 从 ports 找首个原生 ESP32；ports 为一次枚举结果，返回端口名的克隆。
pub fn find_esp32_port(ports: &[SerialPortInfo]) -> Option<String>
{
    ports
        .iter()
        .find(|port| port_vid(port) == Some(ESP32_VID))
        .map(|port| port.port_name.clone())
}

/// 自动选择原生 ESP32；无匹配或枚举失败时返回 None。
pub fn detect_esp32_port() -> Option<String>
{
    let ports = list_ports().ok()?;
    find_esp32_port(&ports)
}

/// 取一个端口的 USB VID；info 为枚举项，非 USB 或未知设备返回 None。
pub fn port_vid(info: &SerialPortInfo) -> Option<u16>
{
    match &info.port_type
    {
        SerialPortType::UsbPort(usb) => Some(usb.vid),
        _ => None,
    }
}

/// 按端口名查 VID；port_name 为配置端口，查不到时按普通桥处理。
pub(crate) fn find_port_vid(port_name: &str) -> Option<u16>
{
    let ports = list_ports().ok()?;
    ports
        .iter()
        .find(|port| port.port_name == port_name)
        .and_then(port_vid)
}

/// 打开串口；baud 为波特率，reset 决定是否额外复位，返回 worker 独占句柄。
pub(crate) fn open_port(port_name: &str, baud: u32, reset: bool) -> serialport::Result<Box<dyn SerialPort>>
{
    let mut port = serialport::new(port_name, baud)
        .timeout(READ_TIMEOUT)
        .dtr_on_open(false)
        .open()?;
    port.write_data_terminal_ready(false)?;
    port.write_request_to_send(false)?;
    if reset
    {
        let vid = find_port_vid(port_name);
        apply_reset(port.as_mut(), vid)?;
    }
    Ok(port)
}
