#![allow(unused_imports)]

/* ========================== serial 模块框架卡 ==========================
 * 职责：native 无 GUI 串口引擎、日志滚动、AT/CIAS 分发及 ESP-IDF 子进程。
 *
 *   来源（入口 5）            关键链路（本模块）                     去向（出口 4）
 * ① SerialController API ─► controller ─► 有界命令 ─► worker ─► SerialPort
 * ② SerialPort RX ─► worker ─► jproto AT/CIAS ─► UI 事件/订阅/滚动日志
 * ③ 端口刷新 ─► ports ─► serialport 枚举 ─► VID 303A 自动选择
 * ④ BuildRequest ─► build ─► PowerShell/idf.py ─► 逐行事件/结束状态
 * ⑤ stop/shutdown ─► controller ─► join ─► 串口、日志与线程全部释放
 *
 * [前置条件] 只有 worker 碰 SerialPort；只有 UI 主线程碰控件；jproto 只读复用
 * 时序：控制入队 → worker write_all/read → 协议事件 → Stop → join
 * 文件职责：controller 公共 API | worker 独占执行 | events 订阅 | log 日志
 *           ports 枚举打开 | reset 复位表 | build 编译烧录
 * ================================================================== */

pub mod build;
mod controller;
mod events;
mod log;
mod ports;
mod reset;
mod worker;

pub use build::{
    BuildController, BuildError, BuildRequest, DEFAULT_IDF_PROFILE, ToolKind, build_tool_command,
};
pub use controller::{
    MAX_SEND_BYTES, SerialConfig, SerialController, SerialError, SerialSendHandle, SerialStatus,
};
pub use events::FrameSubscription;
pub use jproto::at::AtFrame;
pub use jproto::cias::CiasFrame;
pub use log::{parse_level, strip_ansi};
pub use ports::{DEFAULT_BAUD, ESP32_VID, detect_esp32_port, find_esp32_port, list_ports, port_vid};
