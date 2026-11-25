#![allow(unused_imports)]

/* ========================== MCU XModem 模块框架卡 ==========================
 * 职责：第二路独立串口自动接收 MCU 固件；不连接监视串口，不读写 GUI。
 *
 *   来源（入口 4）                  关键链路（本模块）                       去向（出口 4）
 * ① open ──► XmodemController ─► 新代际/独立串口/新 bin ─► worker 自动接收
 * ② RX/时钟/故障 ─► worker ─► XmodemSession ─► jproto 校验 ─► TX/文件
 * ③ 会话动作 ──► Reporter ─[代际相同]─► UiEvent::Xmodem / Task ─► EventBus
 * ④ close/stop/shutdown ─► 代际加一 ─► cancel+join ─► 保留 bin/关闭串口
 *
 * [前置条件] 只有 XMODEM 阶段可注入故障；主线程只读状态快照
 * 时序：0801→8801→0802→8802→首包前 C→SOH/STX→EOT；任一路径均保留部分 bin
 * 文件职责：controller 控制 | worker I/O | session 状态 | fault 故障 | report 上报
 * ==================================================================== */

mod controller;
mod fault;
mod report;
mod session;
mod worker;

pub use controller::XmodemController;
pub use fault::{XmodemButtonState, XmodemFault};
pub use worker::{WorkerStatus, XmodemSnapshot};

#[cfg(test)]
mod tests;
