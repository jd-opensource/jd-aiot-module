/* ========================== 产测串口适配框架卡 ==========================
 * 职责：把 FactoryController 的串口句柄和独立 AT 订阅适配成工作流边界。
 *
 *   来源（入口 2）                 关键链路（本模块）                   去向（出口 2）
 * ① aid + payload ──► encode_at_frame ─► SerialSendHandle::send ─► 串口命令队列
 * ② FrameSubscription ─► Receiver::recv_timeout ─► AtFrame/超时 ─► 五步工作流
 *
 * [前置条件] 连接状态只从 SerialSendHandle::query 读取
 * 时序：组 AT 帧 → 入队发送 → 独立订阅等响应；物理断线由轮询发现
 * ================================================================== */

use crate::serial::{FrameSubscription, SerialSendHandle};
use crossbeam_channel::RecvTimeoutError;
use jproto::at::{AtFrame, encode_at_frame};
use std::time::Duration;

/// AT 接收结果；Timeout 可继续等，Disconnected 必须终止产测。
pub(crate) enum ReceiveError
{
    Timeout,
    Disconnected,
}

/// 工作流使用的硬件边界；测试只替换这一处，不复制业务流程。
pub(crate) trait FactoryTransport
{
    /// 发送一条 AT 请求；aid/payload 为协议字段，返回入队错误文本。
    fn send(&mut self, aid: u16, payload: &[u8]) -> Result<(), String>;

    /// 等待一帧；timeout 为本次等待上限，返回帧、超时或接收端断开。
    fn receive(&mut self, timeout: Duration) -> Result<AtFrame, ReceiveError>;

    /// 查询当前物理连接；返回 true 才允许继续产测。
    fn is_connected(&self) -> bool;
}

/// 生产串口适配；订阅只归当前产测 worker 消费。
pub(crate) struct SerialTransport
{
    serial: SerialSendHandle,
    subscription: FrameSubscription<AtFrame>,
}

impl SerialTransport
{
    /// 建立串口适配；serial 为发送句柄，subscription 为独立 AT 接收端。
    pub(crate) fn new(
        serial: SerialSendHandle,
        subscription: FrameSubscription<AtFrame>,
    ) -> Self
    {
        Self {
            serial,
            subscription,
        }
    }

    /// 归还 AT 订阅，供同一控制器下一次产测使用。
    pub(crate) fn into_subscription(self) -> FrameSubscription<AtFrame>
    {
        self.subscription
    }
}

impl FactoryTransport for SerialTransport
{
    /// 组包并发送；返回编码或串口队列错误。
    fn send(&mut self, aid: u16, payload: &[u8]) -> Result<(), String>
    {
        let bytes = encode_at_frame(aid, payload).map_err(|error| error.to_string())?;
        self.serial.send(bytes).map_err(|error| error.to_string())
    }

    /// 从本任务独立订阅接收；超时不断开订阅，供后续轮询继续读取。
    fn receive(&mut self, timeout: Duration) -> Result<AtFrame, ReceiveError>
    {
        self.subscription.receiver.recv_timeout(timeout).map_err(|error| match error
        {
            RecvTimeoutError::Timeout => ReceiveError::Timeout,
            RecvTimeoutError::Disconnected => ReceiveError::Disconnected,
        })
    }

    /// 读取串口一致快照；active 但未连接同样返回 false。
    fn is_connected(&self) -> bool
    {
        self.serial.query().connected
    }
}
