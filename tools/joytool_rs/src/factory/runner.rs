/* ========================== 产测五步流程框架卡 ==========================
 * 职责：顺序执行版本、进入、WiFi、轮询和人工回环，统一停止音频并结算。
 *
 *   来源（入口 3）                 关键链路（本模块）                    去向（出口 2）
 * ① 控制通道 ─► check_active ─[取消/断线]─► 终止当前等待 ─► Reporter/finished=false
 * ② AT 订阅 ─► query ─► 清旧帧/发请求/只收响应 aid ─► 当前步骤判定
 * ③ 人工通道 ─► wait_manual ─[120 秒]─► 回环结果 ─► 0F06 停止
 *
 * [前置条件] 单命令 3 秒；WiFi 每秒查询共 30 秒；所有等待按 100ms 查取消
 * 时序：0F03 → 0F01 → 0F02 → 0F04 轮询 → 0F06 回环/停止 → PASS/FAIL
 * ================================================================== */

use super::protocol::*;
use super::report::{FactoryStep, Reporter};
use super::transport::{FactoryTransport, ReceiveError};
use crate::events::UiEvent;
use crossbeam_channel::{Receiver, Sender, TryRecvError};
use jproto::at::{AtFrame, response_aid};
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::thread;
use std::time::{Duration, Instant};

const COMMAND_TIMEOUT: Duration = Duration::from_secs(3);
const WIFI_TOTAL_TIMEOUT: Duration = Duration::from_secs(30);
const WIFI_POLL_INTERVAL: Duration = Duration::from_secs(1);
const MANUAL_TIMEOUT: Duration = Duration::from_secs(120);
const CANCEL_POLL_INTERVAL: Duration = Duration::from_millis(100);
const RESULT_COUNT: usize = 5;

/// 各阶段时长；测试只缩短数字，不改变流程判断。
#[derive(Clone, Copy)]
struct FactoryTiming
{
    command: Duration,
    wifi_total: Duration,
    wifi_interval: Duration,
    manual: Duration,
    poll: Duration,
}

/// worker 私有控制通道；manual 只在回环等待期间由控制器接受。
pub(crate) struct RunChannels
{
    pub(crate) cancel: Receiver<()>,
    pub(crate) manual: Receiver<bool>,
    pub(crate) awaiting_manual: Arc<AtomicBool>,
}

/// 终止原因；普通响应超时只是一步失败，不与取消混用。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum StopReason
{
    Cancelled,
    Disconnected,
}

/// 总结原因；提前判失败属于 Completed，但 PASS 仍为 false。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum RunStatus
{
    Completed,
    Cancelled,
    Disconnected,
}

/// 一轮流程的可测结果；results 下标与 FactoryStep 一致。
#[derive(Debug)]
pub(crate) struct FactoryOutcome
{
    results: [bool; RESULT_COUNT],
    status: RunStatus,
}

/// 一轮产测的全部上下文；只有 worker 线程修改。
struct FactoryFlow<'a>
{
    transport: &'a mut dyn FactoryTransport,
    channels: RunChannels,
    reporter: Reporter,
    credentials: WifiCredentials,
    timing: FactoryTiming,
    results: [bool; RESULT_COUNT],
    current: FactoryStep,
    audio_attempted: bool,
}

impl Default for FactoryTiming
{
    /// 使用规格中的真实秒数；返回生产计时配置。
    fn default() -> Self
    {
        Self {
            command: COMMAND_TIMEOUT,
            wifi_total: WIFI_TOTAL_TIMEOUT,
            wifi_interval: WIFI_POLL_INTERVAL,
            manual: MANUAL_TIMEOUT,
            poll: CANCEL_POLL_INTERVAL,
        }
    }
}

impl StopReason
{
    /// 返回当前步骤和日志共用的大白话原因。
    fn detail(self) -> &'static str
    {
        match self
        {
            Self::Cancelled => "已取消",
            Self::Disconnected => "设备离线",
        }
    }
}

impl FactoryOutcome
{
    /// 计算总结果；只有正常跑完且 WiFi、回环均成功才是 PASS。
    fn is_pass(&self) -> bool
    {
        self.status == RunStatus::Completed
            && self.results[FactoryStep::WifiConnect.index()]
            && self.results[FactoryStep::Loopback.index()]
    }
}

impl<'a> FactoryFlow<'a>
{
    /// 组装一轮流程；transport/channels 由控制器独占交给 worker。
    fn new(
        transport: &'a mut dyn FactoryTransport,
        channels: RunChannels,
        ui: Sender<UiEvent>,
        credentials: WifiCredentials,
        timing: FactoryTiming,
    ) -> Self
    {
        Self {
            transport,
            channels,
            reporter: Reporter::new(ui),
            credentials,
            timing,
            results: [false; RESULT_COUNT],
            current: FactoryStep::Version,
            audio_attempted: false,
        }
    }

    /// 运行并统一上报；返回包含逐步结果和终止原因的总结。
    fn run(mut self) -> FactoryOutcome
    {
        self.reporter.start();
        let step_result = self.run_steps();
        let status = self.finish_status(step_result);
        self.stop_audio();
        let outcome = FactoryOutcome {
            results: self.results,
            status,
        };
        let message = format!(
            "=== 产测结束: {}  (wifi={} loop={}) ===",
            if outcome.is_pass() { "PASS" } else { "FAIL" },
            self.results[FactoryStep::WifiConnect.index()],
            self.results[FactoryStep::Loopback.index()],
        );
        self.reporter.finish(outcome.is_pass(), message);
        outcome
    }

    /// 顺序执行五步；前三步失败终止，WiFi 失败仍进入人工回环。
    fn run_steps(&mut self) -> Result<(), StopReason>
    {
        if !self.version_step()?
        {
            return Ok(());
        }
        if !self.enter_step()?
        {
            return Ok(());
        }
        if !self.wifi_config_step()?
        {
            return Ok(());
        }
        self.results[FactoryStep::WifiConnect.index()] = self.wifi_connect_step()?;
        self.results[FactoryStep::Loopback.index()] = self.loopback_step()?;
        Ok(())
    }

    /// 把终止原因写到当前步骤；result 为五步执行结果，返回总结原因。
    fn finish_status(&self, result: Result<(), StopReason>) -> RunStatus
    {
        match result
        {
            Ok(()) => RunStatus::Completed,
            Err(reason) =>
            {
                self.reporter.finish_step(self.current, false, reason.detail());
                self.reporter.log(format!("=== 产测终止: {} ===", reason.detail()));
                match reason
                {
                    StopReason::Cancelled => RunStatus::Cancelled,
                    StopReason::Disconnected => RunStatus::Disconnected,
                }
            }
        }
    }

    /// 已尝试回环就直发停止；断线或发送失败只记录，不延长产测。
    fn stop_audio(&mut self)
    {
        if !self.audio_attempted || !self.transport.is_connected()
        {
            return;
        }
        if let Err(error) = self.transport.send(AID_AUDIO, &[AUDIO_MODE_STOP])
        {
            self.reporter.log(format!("停止回环发送失败: {error}"));
        }
    }

    /// 查询 0F03 并检查最低版本；返回 false 表示版本步骤终止流程。
    fn version_step(&mut self) -> Result<bool, StopReason>
    {
        self.current = FactoryStep::Version;
        self.reporter.run(self.current, "查询中…");
        let frame = self.query(AID_VERSION, &[])?;
        match checked_version(frame)
        {
            Ok(version) => Ok(self.finish_current(true, &version)),
            Err(detail) =>
            {
                self.reporter.log(format!("✗ 固件版本不符合要求: {detail}"));
                Ok(self.finish_current(false, &detail))
            }
        }
    }

    /// 查询 0F01；首字节 0 才进入后续 WiFi 步骤。
    fn enter_step(&mut self) -> Result<bool, StopReason>
    {
        self.ack_step(FactoryStep::Enter, AID_FACTORY_ENTER, &[], "无响应/失败")
    }

    /// 下发长度前缀 WiFi 参数；日志只包含 SSID，不包含密码。
    fn wifi_config_step(&mut self) -> Result<bool, StopReason>
    {
        let payload = self.credentials.payload();
        let passed = self.ack_step(
            FactoryStep::WifiConfig,
            AID_WIFI_CONFIG,
            &payload,
            "参数错/无响应",
        )?;
        if passed
        {
            self.reporter.log(format!("已下发 WiFi: {}", self.credentials.ssid()));
        }
        Ok(passed)
    }

    /// 查询一个首字节 0 为成功的步骤；failure 为失败显示文本。
    fn ack_step(
        &mut self,
        step: FactoryStep,
        aid: u16,
        payload: &[u8],
        failure: &str,
    ) -> Result<bool, StopReason>
    {
        self.current = step;
        self.reporter.run(step, "查询中…");
        let response = self.query(aid, payload)?;
        let passed = response.and_then(|frame| frame.payload.first().copied()) == Some(0);
        let detail = if passed { "OK" } else { failure };
        Ok(self.finish_current(passed, detail))
    }

    /// 每秒查询 0F04；状态 0 成功、3 提前失败，其余响应继续到总超时。
    fn wifi_connect_step(&mut self) -> Result<bool, StopReason>
    {
        self.current = FactoryStep::WifiConnect;
        self.reporter.run(self.current, "连接中…");
        let deadline = Instant::now() + self.timing.wifi_total;
        while Instant::now() < deadline
        {
            let response = self.query(AID_WIFI_STATUS, &[])?;
            match response.and_then(|frame| frame.payload.first().copied())
            {
                Some(0) => return Ok(self.finish_current(true, "已连接")),
                Some(3) => return Ok(self.finish_current(false, "连接失败，检查 WiFi 名/密码")),
                _ => self.cancellable_sleep(self.timing.wifi_interval)?,
            }
        }
        Ok(self.finish_current(false, "连接超时"))
    }

    /// 启动 0F06 回环并等待人工；超时/异常后由 run 统一发送停止。
    fn loopback_step(&mut self) -> Result<bool, StopReason>
    {
        self.current = FactoryStep::Loopback;
        self.reporter.run(self.current, "启动回环…");
        self.audio_attempted = true;
        if self.query(AID_AUDIO, &[AUDIO_MODE_LOOPBACK])?.is_none()
        {
            self.reporter.log("回环启动未确认，仍等待人工判定");
        }
        self.reporter.run(self.current, "对 MIC 说话是否有回放? 点 正常 / 异常");
        self.channels.awaiting_manual.store(true, Ordering::Release);
        let answer = self.wait_manual();
        self.channels.awaiting_manual.store(false, Ordering::Release);
        let passed = answer?.unwrap_or(false);
        let detail = if passed { "正常" } else { "异常/未确认" };
        Ok(self.finish_current(passed, detail))
    }

    /// 记录并上报当前步骤结果；返回 passed 供顺序流程判断是否继续。
    fn finish_current(&mut self, passed: bool, detail: &str) -> bool
    {
        self.results[self.current.index()] = passed;
        self.reporter.finish_step(self.current, passed, detail);
        passed
    }

    /// 清空旧帧后发送请求，只等待对应响应 aid；普通失败统一返回 None。
    fn query(&mut self, aid: u16, payload: &[u8]) -> Result<Option<AtFrame>, StopReason>
    {
        self.check_active()?;
        self.drain_frames()?;
        if let Err(error) = self.transport.send(aid, payload)
        {
            self.check_active()?;
            self.reporter.log(format!("AT {aid:04X} 发送失败: {error}"));
            return Ok(None);
        }
        self.wait_response(response_aid(aid), Instant::now() + self.timing.command)
    }

    /// 丢弃本次查询前的全部旧帧，防止上一轮同 aid 回包冒充新结果。
    fn drain_frames(&mut self) -> Result<(), StopReason>
    {
        loop
        {
            match self.transport.receive(Duration::ZERO)
            {
                Ok(_) => {}
                Err(ReceiveError::Timeout) => return Ok(()),
                Err(ReceiveError::Disconnected) => return Err(StopReason::Disconnected),
            }
        }
    }

    /// 在截止时间内筛选响应；非期望 aid 丢弃，等待切片同时检查取消和断线。
    fn wait_response(
        &mut self,
        expected_aid: u16,
        deadline: Instant,
    ) -> Result<Option<AtFrame>, StopReason>
    {
        loop
        {
            self.check_active()?;
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero()
            {
                return Ok(None);
            }
            match self.transport.receive(remaining.min(self.timing.poll))
            {
                Ok(frame) if frame.aid == expected_aid => return Ok(Some(frame)),
                Ok(_) => {}
                Err(ReceiveError::Timeout) => {}
                Err(ReceiveError::Disconnected) => return Err(StopReason::Disconnected),
            }
        }
    }

    /// 最多等待人工结果 120 秒；None 表示超时，取消和断线立即返回错误。
    fn wait_manual(&mut self) -> Result<Option<bool>, StopReason>
    {
        let deadline = Instant::now() + self.timing.manual;
        loop
        {
            self.check_active()?;
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero()
            {
                return Ok(None);
            }
            match self.channels.manual.recv_timeout(remaining.min(self.timing.poll))
            {
                Ok(passed) => return Ok(Some(passed)),
                Err(crossbeam_channel::RecvTimeoutError::Timeout) => {}
                Err(crossbeam_channel::RecvTimeoutError::Disconnected) => return Ok(None),
            }
        }
    }

    /// 可取消地等待一个轮询间隔；每次睡眠都不超过检查切片。
    fn cancellable_sleep(&self, duration: Duration) -> Result<(), StopReason>
    {
        let deadline = Instant::now() + duration;
        loop
        {
            self.check_active()?;
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero()
            {
                return Ok(());
            }
            thread::sleep(remaining.min(self.timing.poll));
        }
    }

    /// 检查取消和物理连接；两个条件任一成立都终止整个流程。
    fn check_active(&self) -> Result<(), StopReason>
    {
        match self.channels.cancel.try_recv()
        {
            Ok(()) | Err(TryRecvError::Disconnected) => return Err(StopReason::Cancelled),
            Err(TryRecvError::Empty) => {}
        }
        if !self.transport.is_connected()
        {
            return Err(StopReason::Disconnected);
        }
        Ok(())
    }
}

/// 解析版本响应；frame 为可空 0F03 回包，返回原文或不支持原因。
fn checked_version(frame: Option<AtFrame>) -> Result<String, String>
{
    let Some(frame) = frame else
    {
        return Err("无响应/无法解析".into());
    };
    let text = String::from_utf8_lossy(&frame.payload).trim().to_owned();
    let Some(version) = parse_version_text(&text) else
    {
        return Err("无响应/无法解析".into());
    };
    if version < MIN_FACTORY_VERSION
    {
        return Err(format!("{text} 不支持 (需 ≥V2.1.1)"));
    }
    Ok(text)
}

/// 生产流程入口；返回总结，串口适配仍由调用方取回订阅。
pub(crate) fn run_workflow(
    transport: &mut dyn FactoryTransport,
    channels: RunChannels,
    ui: Sender<UiEvent>,
    credentials: WifiCredentials,
) -> FactoryOutcome
{
    FactoryFlow::new(transport, channels, ui, credentials, FactoryTiming::default()).run()
}

#[cfg(test)]
mod tests
{
    use super::*;
    use crate::events::TaskEvent;
    use crossbeam_channel::unbounded;
    use std::collections::VecDeque;

    /// 可控串口边界；发送记录用于核对真实流程的命令顺序。
    struct MockTransport
    {
        sent: Vec<(u16, Vec<u8>)>,
        responses: VecDeque<Vec<AtFrame>>,
        response_sender: Sender<AtFrame>,
        receiver: Receiver<AtFrame>,
        connected: bool,
        disconnect_on_send: bool,
    }

    /// 用例选项；只控制硬件边界和外部输入，不替换流程实现。
    #[derive(Default)]
    struct CaseOptions
    {
        manual: Option<bool>,
        cancel_before: bool,
        disconnect_on_send: bool,
    }

    impl MockTransport
    {
        /// 建立按请求分批回包的模拟串口；每批可在同 aid 前插入无关帧。
        fn new(responses: Vec<Vec<AtFrame>>, disconnect_on_send: bool) -> Self
        {
            let (response_sender, receiver) = unbounded();
            Self {
                sent: vec![],
                responses: responses.into(),
                response_sender,
                receiver,
                connected: true,
                disconnect_on_send,
            }
        }
    }

    impl FactoryTransport for MockTransport
    {
        /// 记录请求并投当前请求的一批回包；可模拟发送后掉线。
        fn send(&mut self, aid: u16, payload: &[u8]) -> Result<(), String>
        {
            self.sent.push((aid, payload.to_vec()));
            if self.disconnect_on_send
            {
                self.connected = false;
                return Ok(());
            }
            if let Some(frames) = self.responses.pop_front()
            {
                for frame in frames
                {
                    self.response_sender.send(frame).unwrap();
                }
            }
            Ok(())
        }

        /// 从预置通道接收；返回真实 crossbeam 超时或断开结果。
        fn receive(&mut self, timeout: Duration) -> Result<AtFrame, ReceiveError>
        {
            self.receiver.recv_timeout(timeout).map_err(|error| match error
            {
                crossbeam_channel::RecvTimeoutError::Timeout => ReceiveError::Timeout,
                crossbeam_channel::RecvTimeoutError::Disconnected => ReceiveError::Disconnected,
            })
        }

        /// 返回用例设置的连接状态。
        fn is_connected(&self) -> bool
        {
            self.connected
        }
    }

    /// 构造请求对应的 AT 响应；payload 为原始负载。
    fn response(aid: u16, payload: &[u8]) -> AtFrame
    {
        AtFrame {
            aid: response_aid(aid),
            payload: payload.to_vec(),
        }
    }

    /// 返回版本、进入和 WiFi 参数三步的成功回包。
    fn success_prefix() -> Vec<AtFrame>
    {
        vec![
            response(AID_VERSION, b"V2.1.1"),
            response(AID_FACTORY_ENTER, &[0]),
            response(AID_WIFI_CONFIG, &[0]),
        ]
    }

    /// 缩短全部等待以便单测；返回与生产同结构的计时配置。
    fn test_timing() -> FactoryTiming
    {
        FactoryTiming {
            command: Duration::from_millis(5),
            wifi_total: Duration::from_millis(20),
            wifi_interval: Duration::from_millis(1),
            manual: Duration::from_millis(10),
            poll: Duration::from_millis(1),
        }
    }

    /// 每条请求投一帧；返回总结、发送记录和全部结构化 UI 事件。
    fn run_case(
        responses: Vec<AtFrame>,
        options: CaseOptions,
    ) -> (FactoryOutcome, Vec<(u16, Vec<u8>)>, Vec<TaskEvent>)
    {
        let batches = responses.into_iter().map(|frame| vec![frame]).collect();
        run_batches(batches, options)
    }

    /// 每条请求投一批帧，驱动与生产完全相同的流程实现。
    fn run_batches(
        responses: Vec<Vec<AtFrame>>,
        options: CaseOptions,
    ) -> (FactoryOutcome, Vec<(u16, Vec<u8>)>, Vec<TaskEvent>)
    {
        let mut transport = MockTransport::new(responses, options.disconnect_on_send);
        let (cancel_sender, cancel) = crossbeam_channel::bounded(1);
        let (manual_sender, manual) = crossbeam_channel::bounded(1);
        if options.cancel_before
        {
            cancel_sender.send(()).unwrap();
        }
        if let Some(passed) = options.manual
        {
            manual_sender.send(passed).unwrap();
        }
        let (ui, ui_receiver) = unbounded();
        let channels = RunChannels { cancel, manual, awaiting_manual: Arc::new(AtomicBool::new(false)) };
        let credentials = WifiCredentials::new("大南山", "12345678").unwrap();
        let outcome = FactoryFlow::new(&mut transport, channels, ui, credentials, test_timing()).run();
        let events = ui_receiver.try_iter().filter_map(|event| match event
        {
            UiEvent::Task(task) => Some(task),
            _ => None,
        }).collect();
        (outcome, transport.sent, events)
    }

    /// 判断指定步骤是否出现状态；events 为真实 Reporter 输出。
    fn has_step(events: &[TaskEvent], step: u8, status: &str) -> bool
    {
        events.iter().any(|event| {
            event.kind == format!("factory:step:{step}")
                && serde_json::from_str::<serde_json::Value>(&event.message)
                    .ok().and_then(|value| value["status"].as_str().map(str::to_owned))
                    .as_deref() == Some(status)
        })
    }

    #[test]
    fn full_simulation_passes_and_stops_loopback()
    {
        let mut responses = success_prefix();
        responses.extend([response(AID_WIFI_STATUS, &[0]), response(AID_AUDIO, &[0])]);
        let options = CaseOptions { manual: Some(true), ..CaseOptions::default() };
        let (outcome, sent, events) = run_case(responses, options);
        assert!(outcome.is_pass());
        assert_eq!(outcome.results, [true; RESULT_COUNT]);
        assert_eq!(sent.last(), Some(&(AID_AUDIO, vec![AUDIO_MODE_STOP])));
        for step in 1..=5
        {
            assert!(has_step(&events, step, "ok"));
        }
        assert_eq!(events.last().and_then(|event| event.finished), Some(true));
    }

    #[test]
    fn unsupported_version_stops_before_other_commands()
    {
        let (outcome, sent, events) = run_case(
            vec![response(AID_VERSION, b"V2.0.9")],
            CaseOptions::default(),
        );
        assert_eq!(outcome.status, RunStatus::Completed);
        assert!(!outcome.is_pass());
        assert_eq!(sent, [(AID_VERSION, vec![])]);
        assert!(has_step(&events, 1, "ng"));
        assert_eq!(events.last().and_then(|event| event.finished), Some(false));
    }

    #[test]
    fn wifi_failure_still_runs_loopback_but_cannot_pass()
    {
        let mut responses = success_prefix();
        responses.extend([response(AID_WIFI_STATUS, &[3]), response(AID_AUDIO, &[0])]);
        let options = CaseOptions { manual: Some(true), ..CaseOptions::default() };
        let (outcome, sent, _) = run_case(responses, options);
        assert!(outcome.results[FactoryStep::Loopback.index()]);
        assert!(!outcome.results[FactoryStep::WifiConnect.index()]);
        assert!(!outcome.is_pass());
        assert!(sent.iter().any(|(aid, payload)| *aid == AID_AUDIO && payload == &[3]));
    }

    #[test]
    fn wifi_retries_disconnected_and_connecting_states()
    {
        let mut responses = success_prefix();
        responses.extend([
            response(AID_WIFI_STATUS, &[1]),
            response(AID_WIFI_STATUS, &[2]),
            response(AID_WIFI_STATUS, &[0]),
            response(AID_AUDIO, &[0]),
        ]);
        let options = CaseOptions { manual: Some(true), ..CaseOptions::default() };
        let (outcome, sent, _) = run_case(responses, options);
        assert!(outcome.is_pass());
        assert_eq!(sent.iter().filter(|(aid, _)| *aid == AID_WIFI_STATUS).count(), 3);
    }

    #[test]
    fn manual_timeout_marks_ng_and_still_sends_stop()
    {
        let mut responses = success_prefix();
        responses.extend([response(AID_WIFI_STATUS, &[0]), response(AID_AUDIO, &[0])]);
        let (outcome, sent, events) = run_case(responses, CaseOptions::default());
        assert!(!outcome.results[FactoryStep::Loopback.index()]);
        assert!(has_step(&events, 5, "ng"));
        assert_eq!(sent.last(), Some(&(AID_AUDIO, vec![AUDIO_MODE_STOP])));
    }

    #[test]
    fn cancel_interrupts_wait_before_first_send()
    {
        let options = CaseOptions { cancel_before: true, ..CaseOptions::default() };
        let (outcome, sent, events) = run_case(vec![], options);
        assert_eq!(outcome.status, RunStatus::Cancelled);
        assert!(sent.is_empty());
        assert_eq!(events.last().and_then(|event| event.finished), Some(false));
    }

    #[test]
    fn disconnect_during_command_wait_terminates_run()
    {
        let options = CaseOptions { disconnect_on_send: true, ..CaseOptions::default() };
        let (outcome, sent, events) = run_case(vec![], options);
        assert_eq!(outcome.status, RunStatus::Disconnected);
        assert_eq!(sent, [(AID_VERSION, vec![])]);
        assert!(has_step(&events, 1, "ng"));
        assert_eq!(events.last().and_then(|event| event.finished), Some(false));
    }

    #[test]
    fn unrelated_response_aid_is_ignored()
    {
        let mut prefix = success_prefix().into_iter();
        let version = prefix.next().unwrap();
        let mut batches = vec![vec![response(0x0103, b"wrong"), version]];
        batches.extend(prefix.map(|frame| vec![frame]));
        batches.push(vec![response(AID_WIFI_STATUS, &[0])]);
        batches.push(vec![response(AID_AUDIO, &[0])]);
        let options = CaseOptions { manual: Some(true), ..CaseOptions::default() };
        let (outcome, _, _) = run_batches(batches, options);
        assert!(outcome.is_pass());
    }
}
