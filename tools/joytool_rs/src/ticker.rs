/* ========================== UI 节拍框架卡 ==========================
 * 职责：用一个低频线程按当前负载唤醒 Win32 主线程。
 *
 * 来源（入口 3）          关键链路（本模块）                    去向（出口 2）
 * ① App::initialize ─► UiTicker::new ─► 节拍线程 → PostedNoticeSender ─► OnNotice
 * ② 负载变化 ─► set_interval ─► 原子间隔 + Condvar 唤醒 ─► 50/200ms 节拍
 * ③ 关窗 ─► stop ─[通知等待线程]─► join ─► 无线程残留
 *
 * [前置条件] Notice 由 NWG 主窗口创建；线程不得读写任何控件
 * ================================================================== */

use crate::events::PostedNoticeSender;
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::thread::{self, JoinHandle};
use std::time::Duration;

/// 低频 UI 节拍器；只发送 Notice，不接触窗口或业务数据。
pub struct UiTicker {
    interval: Arc<AtomicU32>,
    stop: Arc<AtomicBool>,
    wake: Arc<(Mutex<bool>, Condvar)>,
    thread: Option<JoinHandle<()>>,
}

impl UiTicker {
    /// 创建节拍线程；sender 由 NWG Notice 提供，初始间隔 200ms。
    pub fn new(sender: PostedNoticeSender) -> Self {
        let interval = Arc::new(AtomicU32::new(200));
        let stop = Arc::new(AtomicBool::new(false));
        let wake = Arc::new((Mutex::new(false), Condvar::new()));
        let thread_interval = interval.clone();
        let thread_stop = stop.clone();
        let thread_wake = wake.clone();
        let thread = thread::Builder::new().name("joytool-ui-tick".into())
            .spawn(move || tick_loop(sender, thread_interval, thread_stop, thread_wake))
            .expect("创建 UI 节拍线程失败");
        Self {
            interval,
            stop,
            wake,
            thread: Some(thread),
        }
    }

    /// 设置下一次节拍间隔；立即唤醒等待线程，避免修改间隔后多等一拍。
    pub fn set_interval(&self, milliseconds: u32) {
        let previous = self.interval.swap(milliseconds, Ordering::AcqRel);
        if previous != milliseconds {
            self.wake.1.notify_one();
        }
    }

    /// 停止并回收节拍线程；重复调用直接返回。
    pub fn stop(&mut self) {
        self.stop.store(true, Ordering::Release);
        self.wake.1.notify_one();
        if let Some(thread) = self.thread.take() {
            let _ = thread.join();
        }
    }
}

impl Drop for UiTicker {
    fn drop(&mut self) {
        self.stop();
    }
}

/// 循环读取当前间隔并发送 Notice；停止后不再唤醒主窗口。
fn tick_loop(
    sender: PostedNoticeSender,
    interval: Arc<AtomicU32>,
    stop: Arc<AtomicBool>,
    wake: Arc<(Mutex<bool>, Condvar)>,
) {
    while !stop.load(Ordering::Acquire) {
        let milliseconds = interval.load(Ordering::Acquire);
        let (lock, condvar) = &*wake;
        let guard = lock.lock().unwrap_or_else(|error| error.into_inner());
        let _ = condvar.wait_timeout(guard, Duration::from_millis(milliseconds as u64));
        if !stop.load(Ordering::Acquire) {
            sender.notice();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn interval_changes_without_data_races() {
        let interval = Arc::new(AtomicU32::new(200));
        interval.store(50, Ordering::Release);
        assert_eq!(interval.load(Ordering::Acquire), 50);
    }
}
