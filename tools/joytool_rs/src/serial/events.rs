/* ========================== 串口事件框架卡 ==========================
 * 职责：集中串口事件构造与 AT/CIAS 有界订阅，不向 root 事件枚举加变体。
 *
 * 来源（入口 3）          关键链路（本模块）                    去向（出口 3）
 * ① worker 控制 ─► emit_serial ─► crate::events::emit ─► UI 可靠事件
 * ② AT 帧 ─► Subscribers<AtFrame>::publish ─► 各自 Receiver ─► 产测/音频
 * ③ CIAS 帧 ─► Subscribers<CiasFrame>::publish ─► 各自 Receiver ─► US673 worker
 *
 * [前置条件] 订阅队列满只记该订阅的 dropped；控制事件不采用 try_send
 * 时序：协议帧 → 广播克隆 → 慢订阅计数/断订阅移除 → 串口 worker 继续读
 * ================================================================== */

use crate::events::{SerialEvent, UiEvent, emit};
use crossbeam_channel::{Receiver, Sender, TrySendError, bounded};
use jproto::at::AtFrame;
use jproto::fmt::{format_payload_kind, hex_upper};
use std::sync::Arc;
use std::sync::atomic::{AtomicU64, Ordering};

pub const AT_SUBSCRIPTION_CAPACITY: usize = 256;
pub const CIAS_SUBSCRIPTION_CAPACITY: usize = 256;

/// 一个独立接收通道；receiver 可移交给产测、音频或升级 worker。
pub struct FrameSubscription<T>
{
    pub receiver: Receiver<T>,
    dropped: Arc<AtomicU64>,
}

/// 一类帧的全部订阅；只有串口 worker 调用 publish。
pub(crate) struct Subscribers<T>
{
    entries: Vec<SubscriptionEntry<T>>,
}

struct SubscriptionEntry<T>
{
    sender: Sender<T>,
    dropped: Arc<AtomicU64>,
}

impl<T> FrameSubscription<T>
{
    #[allow(dead_code)]
    /// 返回此订阅因队列满未收到的帧数；文件日志和 UI 丢弃计数与此无关。
    pub fn dropped(&self) -> u64
    {
        self.dropped.load(Ordering::Relaxed)
    }
}

impl<T> Default for Subscribers<T>
{
    /// 建立空订阅表，无返回值。
    fn default() -> Self
    {
        Self {
            entries: Vec::new(),
        }
    }
}

impl<T: Clone> Subscribers<T>
{
    /// 新建订阅；capacity 为单消费者队列上限，返回接收端和丢帧计数。
    pub(crate) fn subscribe(&mut self, capacity: usize) -> FrameSubscription<T>
    {
        let (sender, receiver) = bounded(capacity);
        let dropped = Arc::new(AtomicU64::new(0));
        self.entries.push(SubscriptionEntry {
            sender,
            dropped: dropped.clone(),
        });
        FrameSubscription {
            receiver,
            dropped,
        }
    }

    /// 广播一帧；frame 为协议对象，满队列计数，断开的订阅即时移除。
    pub(crate) fn publish(&mut self, frame: T)
    {
        let mut index = 0;
        while index < self.entries.len()
        {
            let entry = &self.entries[index];
            match entry.sender.try_send(frame.clone())
            {
                Ok(()) => index += 1,
                Err(TrySendError::Full(_)) =>
                {
                    entry.dropped.fetch_add(1, Ordering::Relaxed);
                    index += 1;
                }
                Err(TrySendError::Disconnected(_)) =>
                {
                    self.entries.remove(index);
                }
            }
        }
    }
}

/// 可靠发送串口控制事件；ui 为统一事件通道，event 为连接/帧/发送结果。
pub(crate) fn emit_serial(ui: &Sender<UiEvent>, event: SerialEvent)
{
    emit(ui, UiEvent::Serial(event));
}

/// 生成 Python 相同的 AT 显示文本；frame 为已校验帧，返回 DEV-RX 行。
pub(crate) fn at_display(
    frame: &AtFrame,
    specs: &std::collections::BTreeMap<u16, crate::commands::ResponseSpec>,
) -> String
{
    let raw = frame.encode().map(|bytes| hex_upper(&bytes)).unwrap_or_default();
    let (name, kind) = specs.get(&frame.aid)
        .map(|spec| (spec.name.as_deref(), spec.format.as_str()))
        .unwrap_or((None, "auto"));
    let mut text = format!("DEV-RX> {raw}  | 0x{:04X}", frame.aid);
    if let Some(name) = name
    {
        text.push_str(&format!(" {name}"));
    }
    text.push_str(&format!(" len={}", frame.payload.len()));
    if !frame.payload.is_empty()
    {
        let detail = format_payload_kind(&frame.payload, kind);
        text.push_str(&format!(" = {detail}"));
    }
    text
}

/// 将 frame 的命令和负载发给 UI；ui 是接收队列，display 是本次已写入文件的回包文本。
pub(crate) fn emit_at(ui: &Sender<UiEvent>, frame: &AtFrame, display: String)
{
    let event = SerialEvent::AtFrame {
        aid: frame.aid,
        payload: frame.payload.clone(),
        display,
    };
    emit_serial(ui, event);
}

#[cfg(test)]
mod tests
{
    use super::*;

    #[test]
    fn subscriptions_broadcast_independently_and_count_overflow()
    {
        let mut subscribers = Subscribers::<u32>::default();
        let first = subscribers.subscribe(1);
        let second = subscribers.subscribe(1);
        subscribers.publish(7);
        subscribers.publish(8);
        assert_eq!(first.receiver.recv().unwrap(), 7);
        assert_eq!(second.receiver.recv().unwrap(), 7);
        assert_eq!(first.dropped(), 1);
        assert_eq!(second.dropped(), 1);
        drop(first);
        subscribers.publish(9);
        assert_eq!(subscribers.entries.len(), 1);
    }
}
