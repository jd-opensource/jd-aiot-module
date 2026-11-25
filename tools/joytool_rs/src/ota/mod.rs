#![allow(unused_imports)]

/* ========================== US673 OTA 框架卡 ==========================
 * 职责：经现有串口透传链路完成一次 US673 CIAS 固件升级。
 *
 *   来源（入口 3）             关键链路（本模块）                    去向（出口 3）
 * ① start(path) ─► controller ─► worker ─► transport ─► SerialSendHandle
 * ② subscribe_cias ─► transport ─► worker ─► UiEvent::Task(kind=us673)
 * ③ cancel/shutdown ─► controller ─► 取消标志/join ─► 退出魔术字/文本模式
 *
 * [前置条件] 串口已连接；固件为 1 字节到 2MiB；同一时间只跑一轮升级
 * 时序：0F0B → 切 CIAS → START → DATA 逐包 ACK → FINISH → 退出桥接
 * 文件职责：controller 控制与文件检查 | worker 升级步骤 | protocol 组帧
 *           transport 串口边界与独立 CIAS 接收
 * ==================================================================== */

mod controller;
mod protocol;
mod transport;
mod worker;

pub use controller::{Us673OtaController, Us673OtaError};
