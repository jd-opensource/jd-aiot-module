/* ========================== 产测上报框架卡 ==========================
 * 职责：把步骤、日志和总结果转换成 UiEvent::Task，不接触控件。
 *
 *   来源（入口 3）              关键链路（本模块）                   去向（出口 1）
 * ① 步骤号 + 状态 ─► Reporter::step ─► kind=factory:step:N/JSON ─► UI 事件通道
 * ② 普通日志 ──────► Reporter::log ─► kind=factory ───────────────► UI 事件通道
 * ③ 总结算 ────────► Reporter::finish ─► progress=100/finished ──► UI 事件通道
 *
 * [前置条件] 步骤 JSON 含 step/name/status/detail，status=run/ok/ng
 * 时序：开始 → 每步 run/ok/ng → 总结果 finished=Some(PASS)
 * ================================================================== */

use crate::events::{TaskEvent, UiEvent, emit};
use crossbeam_channel::Sender;
use serde_json::json;

const STEP_COUNT_PERCENT: u32 = 20;
const FINAL_PROGRESS_PERCENT: u32 = 100;

/// 五个固定步骤；编号同时用于 kind 和 JSON，root 不需要猜文本。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum FactoryStep
{
    Version,
    Enter,
    WifiConfig,
    WifiConnect,
    Loopback,
}

/// 一步的显示状态；NG 同时覆盖失败、取消和断线。
#[derive(Debug, Clone, Copy)]
pub(crate) enum StepStatus
{
    Run,
    Ok,
    Ng,
}

/// 统一任务事件出口；ui 为 root 提供的可靠事件通道。
pub(crate) struct Reporter
{
    ui: Sender<UiEvent>,
}

impl FactoryStep
{
    /// 返回一至五的协议步骤号。
    pub(crate) fn number(self) -> u8
    {
        match self
        {
            Self::Version => 1,
            Self::Enter => 2,
            Self::WifiConfig => 3,
            Self::WifiConnect => 4,
            Self::Loopback => 5,
        }
    }

    /// 返回结果数组下标，保证步骤和 PASS 计算使用同一顺序。
    pub(crate) fn index(self) -> usize
    {
        usize::from(self.number() - 1)
    }

    /// 返回页面五步名称。
    fn label(self) -> &'static str
    {
        match self
        {
            Self::Version => "固件版本",
            Self::Enter => "进入产测",
            Self::WifiConfig => "下发 WiFi",
            Self::WifiConnect => "WiFi 连接",
            Self::Loopback => "回环 (MIC+SPK)",
        }
    }
}

impl StepStatus
{
    /// 返回结构化上报使用的稳定英文状态。
    fn as_str(self) -> &'static str
    {
        match self
        {
            Self::Run => "run",
            Self::Ok => "ok",
            Self::Ng => "ng",
        }
    }
}

/// 发一条任务事件；kind/message/progress/finished 原样交给 root。
fn emit_task(
    ui: &Sender<UiEvent>,
    kind: String,
    message: String,
    progress: Option<u32>,
    finished: Option<bool>,
)
{
    let event = TaskEvent {
        kind,
        message,
        progress,
        finished,
    };
    emit(ui, UiEvent::Task(event));
}

impl Reporter
{
    /// 建立上报器；ui 为统一 UI 事件发送端。
    pub(crate) fn new(ui: Sender<UiEvent>) -> Self
    {
        Self { ui }
    }

    /// 上报总任务开始；progress=0，finished 留空表示仍在运行。
    pub(crate) fn start(&self)
    {
        emit_task(&self.ui, "factory".into(), "测试中…".into(), Some(0), None);
    }

    /// 上报一条普通产测日志；message 不得包含 WiFi 密码。
    pub(crate) fn log(&self, message: impl Into<String>)
    {
        emit_task(&self.ui, "factory".into(), message.into(), None, None);
    }

    /// 上报一步开始；detail 为查询或人工提示。
    pub(crate) fn run(&self, step: FactoryStep, detail: &str)
    {
        self.step(step, StepStatus::Run, detail);
    }

    /// 上报一步结果；passed 决定 ok/ng，detail 为结果或错误。
    pub(crate) fn finish_step(&self, step: FactoryStep, passed: bool, detail: &str)
    {
        let status = if passed
        {
            StepStatus::Ok
        }
        else
        {
            StepStatus::Ng
        };
        self.step(step, status, detail);
    }

    /// 转换一步状态；detail 为版本、错误或人工提示。
    fn step(&self, step: FactoryStep, status: StepStatus, detail: &str)
    {
        let number = step.number();
        let message = json!({
            "step": number,
            "name": step.label(),
            "status": status.as_str(),
            "detail": detail,
        }).to_string();
        let progress = match status
        {
            StepStatus::Run => u32::from(number - 1) * STEP_COUNT_PERCENT,
            _ => u32::from(number) * STEP_COUNT_PERCENT,
        };
        emit_task(&self.ui, format!("factory:step:{number}"), message, Some(progress), None);
    }

    /// 上报总结算；pass 同时写入 message 和 finished，progress 固定 100。
    pub(crate) fn finish(&self, pass: bool, message: String)
    {
        emit_task(&self.ui, "factory".into(), message, Some(FINAL_PROGRESS_PERCENT), Some(pass));
    }
}
