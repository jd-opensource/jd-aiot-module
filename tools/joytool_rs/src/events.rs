/* ========================== UI 事件框架卡 ==========================
 * 职责：用一条有界通道把后台结果送到 Win32 主线程。
 *
 * 来源（入口 N）          关键链路（本模块）                    去向（出口 2）
 * ① 串口/音频/云 worker ─► EventBus::emit ─► 有界通道 ─► App::drain_events ─► 对应页面
 * ② 高频日志 ─► EventBus::emit_log ─[队列未满]─► 有界通道 ─► 批量日志刷新
 *
 * [前置条件] 所有控件读写只能发生在主线程；满队列计数不丢重要控制事件
 * 时序：后台产生事件 → 主线程定时取最多 2048 条 → 更新控件 → 更新状态栏
 * ================================================================== */

use crossbeam_channel::{Receiver, Sender, TrySendError, bounded};
use native_windows_gui as nwg;
use std::sync::{Mutex, OnceLock};
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};

pub const EVENT_CAPACITY: usize = 16_384;
pub const EVENTS_PER_TICK: usize = 2_048;

/// 串口连接与接收状态，由串口 worker 发往主线程。
#[derive(Clone, Debug)]
pub enum SerialEvent
{
    Connected
    {
        port: String,
        baud: u32,
    },
    Waiting
    {
        port: String,
    },
    Disconnected,
    Stopped,
    Log
    {
        level: &'static str, // 设备等级或固定 MON，整条队列共用静态名称。
        text: String,
        record: bool, // 本地工具提示尚需写入会话；设备、回放正文和磁盘错误只显示。
    },
    AtFrame
    {
        aid: u16,
        payload: Vec<u8>,
        display: String, // 接收时按命令表解码的原文，与文件中的回包一致。
    },
    SendComplete
    {
        ok: bool,
        message: String,
    },
}

/// 后台任务进度，kind 对应编译、烧录、产测、升级等任务名。
#[derive(Clone, Debug)]
pub struct TaskEvent
{
    pub kind: String,
    pub message: String,
    pub progress: Option<u32>,
    pub finished: Option<bool>,
}

/// JOYINSIDE 客户端事件保持 JSON，以覆盖云端新增事件而不改 UI 通道。
#[derive(Clone, Debug)]
pub struct CloudEvent
{
    pub kind: String,
    pub payload: serde_json::Value,
}

/// 主程序支持的全部跨线程事件。
#[derive(Clone, Debug)]
pub enum UiEvent
{
    Serial(SerialEvent),
    Task(TaskEvent),
    Cloud(CloudEvent),
    Audio
    {
        action: String,
        payload: serde_json::Value,
    },
    Xmodem
    {
        message: String,
        level: String,
    },
}

/// 有界事件总线；队列占用与丢弃计数可查询，便于多实例内存验收。
pub struct EventBus
{
    sender: Sender<UiEvent>,
    receiver: Receiver<UiEvent>,
    dropped_logs: Arc<AtomicU64>,
}

impl EventBus
{
    /// 建立容量为 EVENT_CAPACITY 的通道。
    pub fn new() -> Self
    {
        let (sender, receiver) = bounded(EVENT_CAPACITY);
        Self {
            sender,
            receiver,
            dropped_logs: Arc::new(AtomicU64::new(0)),
        }
    }

    /// 取得供 worker 使用的发送端。
    pub fn sender(&self) -> Sender<UiEvent>
    {
        self.sender.clone()
    }

    /// 取得供主线程逐批读取的接收端。
    pub fn receiver(&self) -> Receiver<UiEvent>
    {
        self.receiver.clone()
    }

    /// 返回因 UI 队列满而暂未显示的日志行数；原始串口文件不受影响。
    pub fn dropped_logs(&self) -> u64
    {
        self.dropped_logs.load(Ordering::Relaxed)
    }

    /// 返回与队列统计共享的日志丢弃计数器，供串口 worker 使用。
    pub fn dropped_counter(&self) -> Arc<AtomicU64>
    {
        self.dropped_logs.clone()
    }

    /// 返回当前排队事件数，用于内存与负载状态显示。
    pub fn pending(&self) -> usize
    {
        self.receiver.len()
    }
}

const NWG_NOTICE_MESSAGE: u32 = winapi::um::winuser::WM_USER + 100;

/// NWG Notice 的异步发送端；同线程调用也只排队，不进入窗口回调。
#[derive(Clone, Copy)]
pub struct PostedNoticeSender
{
    hwnd: usize,
    id: u32,
}

impl PostedNoticeSender
{
    /// 从已创建的 NWG Notice 取父窗口和通知 ID。
    pub fn new(notice: &nwg::Notice) -> Self
    {
        let (hwnd, id) = notice.handle.notice().expect("Notice 尚未绑定窗口");
        Self {
            hwnd: hwnd as usize,
            id,
        }
    }

    /// 把 Notice 放入窗口线程消息队列，调用方立即返回。
    pub fn notice(&self) -> bool
    {
        use winapi::shared::minwindef::{LPARAM, WPARAM};
        use winapi::shared::windef::HWND;
        use winapi::um::winuser::PostMessageW;
        unsafe
        {
            PostMessageW(
                self.hwnd as HWND,
                NWG_NOTICE_MESSAGE,
                self.id as WPARAM,
                self.hwnd as LPARAM,
            ) != 0
        }
    }
}

static NOTIFIER: OnceLock<Mutex<Option<PostedNoticeSender>>> = OnceLock::new();

/// 设置窗口事件唤醒入口；后台只发消息，不直接操作控件。
pub fn set_notifier(sender: PostedNoticeSender) {
    let notifier = NOTIFIER.get_or_init(|| Mutex::new(None));
    *notifier.lock().unwrap_or_else(|error| error.into_inner()) = Some(sender);
}

// 一次通知可处理一批事件，避免每行日志都占用一条窗口消息。
static NOTICE_PENDING: AtomicBool = AtomicBool::new(false);

/// 主线程开始取事件时解除通知标记，之后入队的事件仍能唤醒窗口。
pub fn notice_received()
{
    NOTICE_PENDING.store(false, Ordering::Release);
}

/// 事件入队后异步唤醒主线程；已有唤醒消息时不重复投递。
pub fn notify()
{
    let Some(notifier) = NOTIFIER.get() else { return; }; // 窗口初始化前的数据由首次 drain 处理。
    if NOTICE_PENDING.swap(true, Ordering::AcqRel) // 已有通知在途，数据仍保留在队列内。
    {
        return;
    }
    let sender = *notifier.lock().unwrap_or_else(|error| error.into_inner()); // 仅复制窗口和通知编号。
    if !sender.is_some_and(|sender| sender.notice()) // 窗口关闭或系统队列已满，下一次入队可重试。
    {
        notice_received();
    }
}

/// 发送控制事件；队列满时最多等 100ms，避免关窗时 UI 与 worker 互相等待。
pub fn emit(bus: &Sender<UiEvent>, event: UiEvent)
{
    let _ = bus.send_timeout(event, std::time::Duration::from_millis(100));
    notify();
}

/// 将 level/text 投到 bus；record 表示工具提示需写会话文件，队列满时累加 dropped。
pub fn emit_log(bus: &Sender<UiEvent>, dropped: &AtomicU64, level: &'static str, text: String, record: bool)
{
    let event = UiEvent::Serial(SerialEvent::Log {
        level,
        text,
        record,
    });
    match bus.try_send(event)
    {
        Ok(()) => notify(),
        Err(TrySendError::Full(_)) =>
        {
            dropped.fetch_add(1, Ordering::Relaxed);
        }
        Err(TrySendError::Disconnected(_)) =>
        {}
    }
}

#[cfg(test)]
mod tests
{
    use super::*;

    #[test]
    fn queue_is_bounded_and_counts_dropped_logs()
    {
        let bus = EventBus::new();
        let dropped = AtomicU64::new(0);
        for index in 0..=EVENT_CAPACITY
        {
            emit_log(&bus.sender, &dropped, "I", index.to_string(), false);
        }
        assert_eq!(bus.pending(), EVENT_CAPACITY);
        assert_eq!(dropped.load(Ordering::Relaxed), 1);
    }

    #[test]
    fn posted_notice_waits_in_the_window_message_queue()
    {
        use winapi::um::winuser::{PeekMessageW, MSG, PM_REMOVE};
        nwg::init().expect("应初始化原生控件");
        let mut window = nwg::Window::default();
        nwg::Window::builder().size((32, 32)).build(&mut window).expect("应创建测试窗口");
        let mut notice = nwg::Notice::default();
        nwg::Notice::builder().parent(&window).build(&mut notice).expect("应创建测试通知");
        let (_, id) = notice.handle.notice().expect("应取得通知 ID");
        PostedNoticeSender::new(&notice).notice();
        let mut message = MSG::default();
        let found = unsafe {
            PeekMessageW(
                &mut message,
                window.handle.hwnd().expect("应取得窗口句柄"),
                NWG_NOTICE_MESSAGE,
                NWG_NOTICE_MESSAGE,
                PM_REMOVE,
            )
        };
        assert_ne!(found, 0, "PostMessageW 应保留待派发通知");
        assert_eq!(message.wParam, id as usize);
    }
}
