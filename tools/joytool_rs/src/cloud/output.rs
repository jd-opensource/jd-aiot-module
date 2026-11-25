/* ========================== Cloud UI 输出框架卡 ==========================
 * 职责：把控制器状态、对话和 jcloud 原始事件转换成统一 UiEvent。
 *
 * 来源（入口 4）          关键链路（本模块）                     去向（出口 1）
 * ① 状态变化 ───────► emit_status / emit_state ──────────────► UI 事件通道
 * ② 对话文本 ───────► AiTextDedup ─[AGENT/TTS 且不重复]─► emit_dialogue
 * ③ jcloud 日志 ────► emit_log ─────────────────────────────► 原始帧日志
 * ④ jcloud Frame ───► emit_frame ─► 丢弃二进制正文保留占位 ──► 原始帧日志
 *
 * [前置条件] 去重只比较 AGENT 与 TTS 字幕；ASR 不更新去重文本
 * 时序：jcloud 事件 → 分类 → UiEvent::Cloud → 主线程日志或状态控件
 * 文件职责：output.rs 只组装事件 payload，不读写连接和播放状态。
 * ====================================================================== */

use crate::events::{emit, CloudEvent as UiCloudEvent, UiEvent};
use crossbeam_channel::Sender;
use jcloud::{AiTextSource, FrameEvent, LogLevel};
use serde_json::{json, Value};

#[derive(Default)]
pub(crate) struct AiTextDedup {
    last_text: String,
}

pub(crate) fn emit_kind(sender: &Sender<UiEvent>, kind: &str, payload: Value)
{
    emit(
        sender,
        UiEvent::Cloud(UiCloudEvent {
            kind: kind.to_string(),
            payload,
        }),
    );
}

pub(crate) fn emit_status(sender: &Sender<UiEvent>, text: impl Into<String>, tone: &str)
{
    emit_kind(sender, "status", json!({"text": text.into(), "tone": tone}));
}

pub(crate) fn emit_dialogue(sender: &Sender<UiEvent>, level: &str, text: impl Into<String>)
{
    emit_kind(sender, "dialogue", json!({"level": level, "text": text.into()}));
}

pub(crate) fn emit_log(sender: &Sender<UiEvent>, level: LogLevel, message: impl Into<String>)
{
    emit_kind(
        sender,
        "log",
        json!({"level": log_level_text(level), "msg": message.into()}),
    );
}

pub(crate) fn emit_frame(sender: &Sender<UiEvent>, frame: &FrameEvent)
{
    emit_kind(
        sender,
        "frame",
        json!({
            "dir": frame.direction.as_str(),
            "contentType": frame.content_type,
            "summary": frame.summary,
            "raw": frame.raw,
        }),
    );
}

impl AiTextDedup {
    /// 返回文本是否应显示；ASR 独立输出且不影响 AGENT/TTS 的跨轮去重。
    pub(crate) fn accept(&mut self, source: AiTextSource, text: &str) -> Option<String>
    {
        if text.is_empty()
        {
            return None;
        }
        if source == AiTextSource::Asr
        {
            return Some(format!("[RX] AI(ASR): {text}"));
        }
        if text == self.last_text
        {
            return None;
        }
        self.last_text = text.to_string();
        Some(format!("[RX] AI: {text}"))
    }
}

fn log_level_text(level: LogLevel) -> &'static str
{
    match level
    {
        LogLevel::Debug => "D",
        LogLevel::Info => "I",
        LogLevel::Warning => "W",
        LogLevel::Error => "E",
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn agent_and_tts_share_cross_round_dedup()
    {
        let mut dedup = AiTextDedup::default();
        assert_eq!(
            dedup.accept(AiTextSource::Agent, "同一句"),
            Some("[RX] AI: 同一句".to_string())
        );
        assert_eq!(dedup.accept(AiTextSource::TtsSentence, "同一句"), None);
        assert_eq!(dedup.accept(AiTextSource::Agent, ""), None);
        assert_eq!(
            dedup.accept(AiTextSource::TtsSentence, "下一句"),
            Some("[RX] AI: 下一句".to_string())
        );
    }

    #[test]
    fn asr_bypasses_dedup_without_replacing_agent_text()
    {
        let mut dedup = AiTextDedup::default();
        let _ = dedup.accept(AiTextSource::Agent, "回答");
        assert_eq!(
            dedup.accept(AiTextSource::Asr, "回答"),
            Some("[RX] AI(ASR): 回答".to_string())
        );
        assert_eq!(dedup.accept(AiTextSource::Agent, "回答"), None);
    }
}
