/* ========================== 工作流绑定框架卡 ==========================
 * 职责：把通用任务事件与 AT/音频/云事件映射到页面。
 * ================================================================== */

use super::*;

impl App {
    /// 转发产测、XModem 与 US673 的通用进度事件。
    pub(super) fn forward_task_event(&self, task: crate::events::TaskEvent) {
        match task.kind.as_str() {
            kind if kind.starts_with("factory") => self.on_factory_task(task),
            "us673" => {
                if let Some(progress) = task.progress {
                    self.upgrade.progress.set_pos(progress);
                }
                self.upgrade.status_label.set_text(&task.message);
                if let Some(ok) = task.finished {
                    self.upgrade.start_btn.set_enabled(true);
                    self.upgrade.cancel_btn.set_enabled(false);
                    self.set_tool_buttons(true);
                    self.push_monitor_log("MON", format!("=== US673 升级结束 ({}) ===", if ok { "成功" } else { "失败/中止" }));
                }
            }
            "xmodem" => {
                if let Some(progress) = task.progress {
                    self.xmodem.progress.set_pos(progress);
                }
                self.xmodem.status_label.set_text(&task.message);
            }
            kind if kind.starts_with("audio/") => self.on_audio_task(task),
            _ => {
                self.factory.log.set_readonly(false);
                crate::ui::text::append_colored(&self.factory.log, "MON", &task.message, self.dark_theme.get());
            }
        }
    }

    /// 串口掉线时先更新音频状态；控制器清理由音频工作流继续处理。
    pub(super) fn on_audio_disconnect(&self) {
        self.audio.record_conn_text.set_text("ESP32 已离线");
        self.audio_connected.set(false);
        self.audio_controller.borrow().on_disconnect();
    }

    /// 更新音频相关 AT 回包；录音控制帧由音频控制器继续消费。
    pub(super) fn on_at_frame(&self, aid: u16, payload: &[u8]) {
        self.forward_audio_at(aid, payload);
    }

    /// 音频事件统一进入音频工作流的界面映射。
    pub(super) fn handle_audio_event(&self, action: String, payload: serde_json::Value) {
        self.apply_audio_event(action, payload);
    }
}
