/* ========================== 事件分派框架卡 ==========================
 * 职责：把统一 UiEvent 转为页面控件与状态更新。
 *
 * 来源（入口 5）          关键链路（本模块）                    去向（出口 5）
 * ① SerialEvent ─► on_serial_event ─► 连接状态/日志/AT分发 ─► 监视与音频
 * ② TaskEvent ─► forward_task_event ─► 产测/升级任务 ─► 对应页面
 * ③ CloudEvent ─► on_cloud_event ─► 云页面控制器 ─► 对话与原始帧
 * ④ AudioEvent ─► on_audio_event ─► 音频控制器 ─► 指标与播放状态
 * ⑤ XmodemEvent ─► on_xmodem_event ─► 限 1500 行追加 ─► XModem 日志
 * ================================================================== */

use super::*;
use crate::events::SerialEvent;

impl App {
    /// 处理串口连接、日志、AT 回包与实际发送结果。
    pub(super) fn on_serial_event(&self, event: UiEvent) {
        let UiEvent::Serial(event) = event else {
            return;
        };
        match event {
            SerialEvent::Connected { port, baud } => {
                self.status.set_text(&format!("● 已连接 {port}@{baud}"));
            }
            SerialEvent::Waiting { port } => {
                self.status.set_text(&format!("◐ 等待 {port} 重连…"));
            }
            SerialEvent::Disconnected => {
                self.on_audio_disconnect();
            }
            SerialEvent::Stopped =>
            {
                if !self.serial.borrow().query().active // 快速重连后迟到的旧 Stopped 不能覆盖新监视的按钮。
                {
                    self.monitor.connect_button.set_text("连接");
                }
            }
            SerialEvent::Log { level, text, record } => self.push_log_lines(std::iter::once((level, text)), record),
            SerialEvent::AtFrame { aid, payload, display } => {
                self.push_log_lines(std::iter::once(("MON", display)), false); // 串口线程已记录实际回包。
                self.on_at_frame(aid, &payload);
            }
            SerialEvent::SendComplete { ok, message } => {
                self.ota_controller.borrow().on_send_complete(ok, message.clone());
                if !ok {
                    self.status.set_text(&message);
                }
                let ota_active = self.ota_controller.borrow().is_running();
                if !ok || !ota_active || !message.starts_with("PC-TX>") {
                    self.push_log_lines(std::iter::once(("MON", message)), false); // 发送结果已由唯一写者记录。
                }
            }
        }
    }

    /// 处理 JOYINSIDE 客户端事件。
    pub(super) fn on_cloud_event(&self, event: UiEvent) {
        let UiEvent::Cloud(event) = event else {
            return;
        };
        self.handle_cloud_event(event);
    }

    /// 处理音频录音、WAV 与 HTTP 播放事件。
    pub(super) fn on_audio_event(&self, event: UiEvent) {
        let UiEvent::Audio { action, payload } = event else {
            return;
        };
        self.handle_audio_event(action, payload);
    }

    /// 追加 XModem 日志并限制为 1500 行，避免大固件传输越来越卡。
    pub(super) fn on_xmodem_event(&self, event: UiEvent) {
        let UiEvent::Xmodem { message, level } = event else {
            return;
        };
        crate::ui::text::append_colored(&self.xmodem.log, &level, &message, self.dark_theme.get());
        let lines = self.xmodem.log.linecount();
        if lines > 1500 {
            crate::ui::text::remove_first_lines(&self.xmodem.log, lines - 1500);
        }
        self.xmodem.log.scroll_lastline();
    }
}
