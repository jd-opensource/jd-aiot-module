/* ========================== XModem 上报框架卡 ==========================
 * 职责：统一构造 UiEvent，并在每次发送前检查 worker 代际。
 *
 *   来源（入口 2）              关键链路（本模块）                 去向（出口 2）
 * ① 会话日志 ──► Reporter::log ──[代际相同]─► UiEvent::Xmodem ─► EventBus
 * ② 会话进度 ──► Reporter::task ─[代际相同]─► UiEvent::Task ───► EventBus
 *
 * [前置条件] open 增加代际；close 先使旧代际失效再取消 worker
 * 时序：worker 产生结果 → 比较代际 → 入有界 UI 队列 → 主线程读取
 * ==================================================================== */

use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;

use crossbeam_channel::Sender;

use crate::events::{emit, TaskEvent, UiEvent};

/// 单调递增的 worker 编号；旧 worker 即使晚醒也不能上报。
#[derive(Debug, Clone)]
pub(crate) struct Generation
{
    current: Arc<AtomicU64>, /* 当前允许上报的 worker 编号 */
}

/// 一个 worker 的上报口；所有事件都经过同一代际检查。
#[derive(Clone)]
pub(crate) struct Reporter
{
    bus: Sender<UiEvent>, /* UI 有界通道的发送端 */
    generation: Generation, /* 当前控制器代际 */
    mine: u64, /* 本 worker 启动时取得的编号 */
}

impl Generation
{
    /// 从 0 开始建立代际计数；第一次 open 得到 1。
    pub(crate) fn new() -> Self
    {
        Self {
            current: Arc::new(AtomicU64::new(0)),
        }
    }

    /// 增加并返回新编号，使此前所有 worker 的上报失效。
    pub(crate) fn next(&self) -> u64
    {
        self.current.fetch_add(1, Ordering::SeqCst) + 1
    }

    /// 判断 worker 编号是否仍是当前编号。
    pub(crate) fn is_current(&self, generation: u64) -> bool
    {
        self.current.load(Ordering::SeqCst) == generation
    }
}

impl Reporter
{
    /// 为一个 worker 建立上报口；bus 是 UI 通道，mine 是启动编号。
    pub(crate) fn new(bus: Sender<UiEvent>, generation: Generation, mine: u64) -> Self
    {
        Self {
            bus,
            generation,
            mine,
        }
    }

    /// 上报一条 XModem 日志；level 使用 ok/warn/err/mon。
    pub(crate) fn log(&self, message: String, level: &str)
    {
        if !self.generation.is_current(self.mine)
        {
            return;
        }
        emit(&self.bus, UiEvent::Xmodem {
            message,
            level: level.to_string(),
        });
    }

    /// 上报 XModem 任务状态；progress 为 None 表示总大小未知或不变。
    pub(crate) fn task(&self, message: String, progress: Option<u32>, finished: Option<bool>)
    {
        if !self.generation.is_current(self.mine)
        {
            return;
        }
        let event = TaskEvent {
            kind: "xmodem".to_string(),
            message,
            progress,
            finished,
        };
        emit(&self.bus, UiEvent::Task(event));
    }
}

#[cfg(test)]
mod tests
{
    use super::*;
    use crossbeam_channel::unbounded;

    #[test]
    fn old_worker_cannot_emit_log_or_task_after_reopen()
    {
        let generation = Generation::new();
        let old_id = generation.next();
        let new_id = generation.next();
        let (sender, receiver) = unbounded();
        let old = Reporter::new(sender.clone(), generation.clone(), old_id);
        let new = Reporter::new(sender, generation, new_id);
        old.log("旧日志".to_string(), "err");
        old.task("旧完成".to_string(), Some(100), Some(true));
        new.log("新日志".to_string(), "ok");
        new.task("新进度".to_string(), Some(3), Some(false));
        assert_eq!(receiver.try_iter().count(), 2);
    }
}
