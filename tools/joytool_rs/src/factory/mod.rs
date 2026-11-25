#![allow(unused_imports)]

/* ========================== 产测模块框架卡 ==========================
 * 职责：导出唯一控制器、文件配置和 WiFi 参数检查；内部流程不暴露给 UI。
 *
 *   来源（入口 1）                 关键链路（本模块）                    去向（出口 1）
 * ① root 控制 ──► controller::FactoryController ─► 配置/协议/工作流 ─► UiEvent::Task
 *
 * [前置条件] AT 订阅由 root 从 SerialController 独立创建
 * 文件职责：controller 控制线程 | runner 五步流程 | protocol 参数协议 | config 文件
 * ================================================================== */

mod config;
mod controller;
mod protocol;
mod report;
mod runner;
mod transport;

pub use config::FactoryConfig;
pub use controller::{FactoryController, FactoryError};
pub use protocol::{MIN_FACTORY_VERSION, WifiCredentials, WifiError, parse_version_text};
