/* ========================== XModem 故障框架卡 ==========================
 * 职责：保存六个故障按钮的语义，不读串口、不发送事件。
 *
 *   来源（入口 2）             关键链路（本模块）                 去向（出口 2）
 * ① 故障按钮 ──► FaultState::trigger ─► 切换持续故障/设置一次故障 ─► XmodemSession
 * ② 按钮轮询 ──► FaultState::buttons ──► 汇总启用与故障开关 ──► XmodemController
 *
 * [前置条件] 只有 XMODEM 数据阶段允许注入；EOT 两种故障互相排斥
 * 时序：按钮触发 → 修改故障 → 下一包/EOT/下一节拍消费 → 查询最新按钮
 * ==================================================================== */

/// 六个异常模拟按钮；持续故障再次触发即恢复。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum XmodemFault
{
    CanAbort,
    DropAck,
    RebootPid,
    EotFirstNack,
    EotNoAck,
    NextPacketNack,
}

/// 主线程查询的停止键与六故障状态；CAN 按钮只使用 faults_enabled。
#[derive(Debug, Default, Clone, Copy, PartialEq, Eq)]
pub struct XmodemButtonState
{
    pub stop_enabled:             bool, /* 是否允许停止接收 */
    pub faults_enabled:           bool, /* 是否允许六个故障按钮 */
    pub drop_ack_active:          bool, /* 是否持续丢弃数据 ACK */
    pub reboot_active:            bool, /* 是否持续发送 PID 干扰 */
    pub eot_first_nack_pending:   bool, /* 下次 EOT 是否先 NACK */
    pub eot_no_ack_active:        bool, /* 是否持续丢弃 EOT ACK */
    pub next_packet_nack_pending: bool, /* 下个有效包是否 NACK */
}

/// 故障只由接收 worker 修改，按钮查询读取它的快照。
#[derive(Debug, Default)]
pub(crate) struct FaultState
{
    pub(crate) drop_ack:   bool, /* 是否吞掉所有数据 ACK */
    pub(crate) reboot_pid: bool, /* 是否丢弃 RX 并周期发 PID */
    pub(crate) eot_no_ack: bool, /* 是否吞掉所有 EOT ACK */
    eot_first_nack:         bool, /* 下次 EOT 是否回 NACK */
    next_packet_nack:       bool, /* 下个校验有效包是否回 NACK */
}

impl FaultState
{
    /// 返回按钮状态；stop_enabled 仅在接收中有效，faults_enabled 仅控制六故障。
    pub(crate) fn buttons(&self, faults_enabled: bool, stop_enabled: bool) -> XmodemButtonState
    {
        XmodemButtonState {
            stop_enabled,
            faults_enabled,
            drop_ack_active: self.drop_ack,
            reboot_active: self.reboot_pid,
            eot_first_nack_pending: self.eot_first_nack,
            eot_no_ack_active: self.eot_no_ack,
            next_packet_nack_pending: self.next_packet_nack,
        }
    }

    /// 应用一次按钮触发；CanAbort 由会话直接结束，不在这里保存。
    pub(crate) fn trigger(&mut self, fault: XmodemFault)
    {
        match fault
        {
            XmodemFault::CanAbort => {}
            XmodemFault::DropAck =>
            {
                self.drop_ack = !self.drop_ack;
            }
            XmodemFault::RebootPid =>
            {
                self.reboot_pid = true;
            }
            XmodemFault::EotFirstNack =>
            {
                self.eot_first_nack = true;
                self.eot_no_ack = false;
            }
            XmodemFault::EotNoAck =>
            {
                self.eot_no_ack = !self.eot_no_ack;
                if self.eot_no_ack
                {
                    self.eot_first_nack = false;
                }
            }
            XmodemFault::NextPacketNack =>
            {
                self.next_packet_nack = true;
            }
        }
    }

    /// 取走“下一包 NACK”；返回本次有效数据包是否应 NACK。
    pub(crate) fn take_next_packet_nack(&mut self) -> bool
    {
        std::mem::take(&mut self.next_packet_nack)
    }

    /// 取走“EOT 首次 NACK”；返回本次 EOT 是否应 NACK。
    pub(crate) fn take_eot_first_nack(&mut self) -> bool
    {
        std::mem::take(&mut self.eot_first_nack)
    }

    /// 复位全部故障，开始、完成和关闭后按钮都恢复初始状态。
    pub(crate) fn reset(&mut self)
    {
        *self = Self::default();
    }
}
