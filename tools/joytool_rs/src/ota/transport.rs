/* ========================== OTA 串口边界框架卡 ==========================
 * 职责：把 OTA worker 的字节与 CIAS 接收需求映射到现有串口 API。
 *
 *   来源（入口 3）             关键链路（本模块）                   去向（出口 2）
 * ① worker send/mode ─► SerialOtaTransport ─► SerialSendHandle ─► 串口命令队列
 * ② SerialController::subscribe_cias ─► Receiver ─► receive ─► OTA worker
 * ③ root SendComplete ─► complete_send ─► OtaSendCompletion ─► OTA worker
 *
 * [前置条件] CIAS 只从自己的订阅队列读取；worker 不接触文本 AT 解码器
 * ==================================================================== */

use crate::serial::{CiasFrame, SerialController, SerialSendHandle};
use crossbeam_channel::{bounded, Receiver, RecvTimeoutError, Sender};
use std::collections::VecDeque;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Mutex;
use std::time::Duration;

/// 一次已入队发送的写线结果；只有 receive 返回成功才表示 write_all 成功。
pub(crate) struct OtaSendCompletion
{
    receiver: Receiver<Result<(), String>>,
}

impl OtaSendCompletion
{
    /// 等待真实写线结果；timeout 为本次阻塞上限，Ok(None) 表示尚未完成。
    pub(crate) fn receive(&self, timeout: Duration) -> Result<Option<()>, String>
    {
        match self.receiver.recv_timeout(timeout)
        {
            Ok(Ok(())) => Ok(Some(())),
            Ok(Err(error)) => Err(error),
            Err(RecvTimeoutError::Timeout) => Ok(None),
            Err(RecvTimeoutError::Disconnected) => Err("串口发送结果通道已断开".to_string()),
        }
    }

    /// 构造已经确定的写线结果；result 由 mock 的 write_all 边界提供。
    #[cfg(test)]
    fn resolved(result: Result<(), String>) -> Self
    {
        let (sender, receiver) = bounded(1);
        sender.send(result).expect("mock 写线结果接收端有效");
        Self { receiver }
    }
}

/// OTA 使用的串口边界；测试只替换这个硬件与响应入口。
pub(crate) trait OtaTransport: Send + Sync
{
    fn is_connected(&self) -> bool;
    /// 将 data 入队；返回的 completion 才携带真实 write_all 结果。
    fn send(&self, data: Vec<u8>) -> Result<OtaSendCompletion, String>;
    /// 接收串口 worker 的实际发送结果；ok/message 来自 SendComplete。
    fn complete_send(&self, ok: bool, message: String);
    fn set_passthrough(&self, active: bool) -> Result<(), String>;
    fn clear_responses(&self);
    fn receive(&self, timeout: Duration) -> Result<Option<CiasFrame>, String>;
}

/// 生产串口边界；发送句柄与 CIAS 订阅都来自同一个 SerialController。
pub(crate) struct SerialOtaTransport
{
    sender: SerialSendHandle,
    responses: Receiver<CiasFrame>,
    pending_sends: Mutex<VecDeque<(u64, Sender<Result<(), String>>)>>,
    next_send_id: AtomicU64,
}

impl SerialOtaTransport
{
    /// 建立串口边界；serial 提供发送句柄和独立 CIAS 订阅。
    pub(crate) fn new(serial: &SerialController) -> Self
    {
        let subscription = serial.subscribe_cias();
        Self {
            sender: serial.send_handle(),
            responses: subscription.receiver,
            pending_sends: Mutex::new(VecDeque::new()),
            next_send_id: AtomicU64::new(0),
        }
    }

    /// 移除未入队请求的回执；send_id 标识不会等到 SendComplete 的请求。
    fn remove_pending(&self, send_id: u64)
    {
        let mut pending = self.pending_sends.lock().unwrap_or_else(|error| error.into_inner());
        if let Some(index) = pending.iter().position(|(id, _)| *id == send_id)
        {
            pending.remove(index);
        }
    }
}

impl OtaTransport for SerialOtaTransport
{
    /// 返回当前原生 USB 串口是否已连接。
    fn is_connected(&self) -> bool
    {
        self.sender.query().connected
    }

    /// 登记并发送原始字节；返回值只表示入队，写线结果由 completion 给出。
    fn send(&self, data: Vec<u8>) -> Result<OtaSendCompletion, String>
    {
        let send_id = self.next_send_id.fetch_add(1, Ordering::Relaxed);
        let (sender, receiver) = bounded(1);
        self.pending_sends
            .lock().unwrap_or_else(|error| error.into_inner())
            .push_back((send_id, sender));
        if let Err(error) = self.sender.send(data)
        {
            self.remove_pending(send_id);
            return Err(error.to_string());
        }
        Ok(OtaSendCompletion { receiver })
    }

    /// 按串口命令 FIFO 顺序完成最早一条 OTA 发送；ok/message 为实际写线结果。
    fn complete_send(&self, ok: bool, message: String)
    {
        let pending = self.pending_sends
            .lock().unwrap_or_else(|error| error.into_inner())
            .pop_front();
        if let Some((_, sender)) = pending
        {
            let result = if ok { Ok(()) } else { Err(message) };
            let _ = sender.send(result);
        }
    }

    /// 切换串口解析模式；active=true 为 CIAS，false 为文本与 AT。
    fn set_passthrough(&self, active: bool) -> Result<(), String>
    {
        self.sender.set_passthrough(active).map_err(|error| error.to_string())
    }

    /// 丢弃上一轮遗留响应；只在进入桥接前调用。
    fn clear_responses(&self)
    {
        while self.responses.try_recv().is_ok() {}
    }

    /// 等待一条 CIAS 响应；timeout 为本次阻塞上限，断流返回文字错误。
    fn receive(&self, timeout: Duration) -> Result<Option<CiasFrame>, String>
    {
        match self.responses.recv_timeout(timeout)
        {
            Ok(frame) => Ok(Some(frame)),
            Err(RecvTimeoutError::Timeout) => Ok(None),
            Err(RecvTimeoutError::Disconnected) => Err("CIAS 订阅已断开".to_string()),
        }
    }
}

#[cfg(test)]
pub(crate) mod mock
{
    use super::*;
    use jproto::cias::{decode_cias_frame, CIAS_DEFAULT_FILL, CIAS_VERSION};
    use crossbeam_channel::{bounded, Sender};
    use std::collections::VecDeque;
    use std::sync::atomic::{AtomicBool, Ordering};
    use std::sync::{Arc, Mutex};

    /// 模拟串口外部边界；每次 CIAS 发送弹出对应的一组设备响应。
    pub(crate) struct MockTransport
    {
        pub(crate) connected: AtomicBool,
        sent: Mutex<Vec<Vec<u8>>>,
        modes: Mutex<Vec<bool>>,
        scripts: Mutex<VecDeque<Vec<CiasFrame>>>,
        write_errors: Mutex<VecDeque<String>>,
        response_sender: Sender<CiasFrame>,
        responses: Receiver<CiasFrame>,
    }

    impl MockTransport
    {
        /// 建立已连接模拟边界；返回可由测试直接配置响应的共享对象。
        pub(crate) fn new() -> Arc<Self>
        {
            let (response_sender, responses) = bounded(2048);
            Arc::new(Self {
                connected: AtomicBool::new(true),
                sent: Mutex::new(Vec::new()),
                modes: Mutex::new(Vec::new()),
                scripts: Mutex::new(VecDeque::new()),
                write_errors: Mutex::new(VecDeque::new()),
                response_sender,
                responses,
            })
        }

        /// 预置逐次发送的响应；steps 的顺序对应 START、DATA、FINISH。
        pub(crate) fn set_scripts(&self, steps: Vec<Vec<CiasFrame>>)
        {
            *self.scripts.lock().unwrap() = steps.into();
        }

        /// 让下一次已入队发送在 write_all 阶段失败；message 为模拟硬件错误。
        pub(crate) fn fail_next_write(&self, message: &str)
        {
            self.write_errors.lock().unwrap().push_back(message.to_string());
        }

        /// 复制已发送字节；用于检查重试、序号和退出顺序。
        pub(crate) fn sent(&self) -> Vec<Vec<u8>>
        {
            self.sent.lock().unwrap().clone()
        }

        /// 复制模式切换记录；true 为 CIAS，false 为文本与 AT。
        pub(crate) fn modes(&self) -> Vec<bool>
        {
            self.modes.lock().unwrap().clone()
        }

        /// 统计某个 CIAS 命令的发送次数；cmd 为协议命令字。
        pub(crate) fn command_count(&self, cmd: u16) -> usize
        {
            self.sent()
                .iter()
                .filter_map(|bytes| decode_cias_frame(bytes).ok())
                .filter(|frame| frame.cmd == cmd)
                .count()
        }
    }

    /// 构造合法模拟响应；cmd/payload 为设备命令与原始负载。
    pub(crate) fn response(cmd: u16, payload: Vec<u8>) -> CiasFrame
    {
        CiasFrame { cmd, payload, version: CIAS_VERSION, fill: CIAS_DEFAULT_FILL }
    }

    impl OtaTransport for MockTransport
    {
        fn is_connected(&self) -> bool
        {
            self.connected.load(Ordering::Acquire)
        }

        fn send(&self, data: Vec<u8>) -> Result<OtaSendCompletion, String>
        {
            self.sent.lock().unwrap().push(data.clone());
            let write_error = self.write_errors.lock().unwrap().pop_front();
            // 配置了写线错误时仍返回入队成功，用回执单独报告失败。
            if let Some(error) = write_error
            {
                return Ok(OtaSendCompletion::resolved(Err(error)));
            }
            let Ok(_) = decode_cias_frame(&data) else
            {
                return Ok(OtaSendCompletion::resolved(Ok(())));
            };
            let replies = self.scripts.lock().unwrap().pop_front().unwrap_or_default();
            for reply in replies
            {
                self.response_sender.send(reply).unwrap();
            }
            Ok(OtaSendCompletion::resolved(Ok(())))
        }

        fn complete_send(&self, _ok: bool, _message: String) {}

        fn set_passthrough(&self, active: bool) -> Result<(), String>
        {
            self.modes.lock().unwrap().push(active);
            Ok(())
        }

        fn clear_responses(&self)
        {
            while self.responses.try_recv().is_ok() {}
        }

        fn receive(&self, timeout: Duration) -> Result<Option<CiasFrame>, String>
        {
            match self.responses.recv_timeout(timeout)
            {
                Ok(frame) => Ok(Some(frame)),
                Err(RecvTimeoutError::Timeout) => Ok(None),
                Err(RecvTimeoutError::Disconnected) => Err("模拟 CIAS 订阅断开".to_string()),
            }
        }
    }
}
