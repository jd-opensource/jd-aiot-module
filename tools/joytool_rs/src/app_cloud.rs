/* ========================== 云页面动作框架卡 ==========================
 * 职责：把凭据、连接、文字、TTS、日志和有声书按钮接到 CloudController。
 *
 * 来源（入口 8）          关键链路（本模块）                    去向（出口 5）
 * ① 保存/重载/清除 ─► collect/set/load/clear ─► credentials.json 与输入框
 * ② 连接/断开 ─► connect/disconnect ─► fetch_token + WSS ─► 状态按钮
 * ③ 发送/打断 ─► send_text/interrupt ─► WSS 命令 ─► 对话日志
 * ④ 合成/试听 ─► synthesize(_batch)/preview ─► MP3 文件/播放器
 * ⑤ 停止有声书 ─► cancel_book(true) ─► STOP + 本地停音/删临时文件
 * ⑥ 双日志 ─► 显隐/清空/复制 ─► RichTextBox/剪贴板
 * ⑦ CloudEvent ─► handle_cloud_event ─► 状态/对话/原始帧/合成/书
 * ⑧ 定时/关窗 ─► poll/shutdown ─► 下载、超时、PING 与资源释放
 * ================================================================== */

use super::*;
use crate::cloud::SynthParams;
use native_windows_gui::Clipboard;

impl App {
    /// 把文件中的七个凭据字段填入页面，不主动联网。
    pub(super) fn initialize_cloud(&self) {
        self.populate_credentials();
        self.cloud.chat_log.set_text("未连接 · 连接后在这里显示收发记录");
        self.cloud.frame_log.set_text("还没有收发报文");
        self.sync_cloud_buttons();
        self.update_cloud_scroll();
    }

    /// 按内容高度更新云控制区滚动范围和偏移。
    pub(super) fn update_cloud_scroll(&self) {
        crate::ui::size_scroll_area(&self.cloud.controls_panel, &self.cloud.controls_content,
            &self.cloud.controls_scroll, self.cloud.content_height());
    }

    /// 从控制器当前凭据刷新输入框与 botId 提示。
    fn populate_credentials(&self) {
        let credentials = self.cloud_controller.borrow().credentials().clone();
        self.cloud.access_key_id_input.set_text(&credentials.access_key_id);
        self.cloud.access_key_secret_input.set_text(&credentials.access_key_secret);
        self.cloud.app_id_input.set_text(&credentials.app_id);
        self.cloud.vendor_id_input.set_text(&credentials.vendor_id);
        self.cloud.device_id_input.set_text(&credentials.sn);
        self.cloud.bot_id_input.set_text(&credentials.bot_id);
        self.cloud.device_token_input.set_text(&credentials.device_token);
        self.update_bot_label(&credentials.bot_id);
    }

    /// 读取七个输入框，返回去掉首尾空白的草稿及已有扩展字段；读取本身不修改当前配置。
    fn collect_credentials(&self) -> jcloud::Credentials
    {
        jcloud::Credentials
        {
            access_key_id: self.cloud.access_key_id_input.text().trim().into(),
            access_key_secret: self.cloud.access_key_secret_input.text().trim().into(),
            app_id: self.cloud.app_id_input.text().trim().into(),
            vendor_id: self.cloud.vendor_id_input.text().trim().into(),
            sn: self.cloud.device_id_input.text().trim().into(),
            bot_id: self.cloud.bot_id_input.text().trim().into(),
            device_token: self.cloud.device_token_input.text().trim().into(),
            extra: self.cloud_controller.borrow().credentials().extra.clone(),
        }
    }

    /// 保存当前草稿；写文件失败时保留界面输入，但不把失败的草稿作为上次成功配置。
    pub(super) fn save_cloud_credentials(&self)
    {
        let draft = self.collect_credentials(); // 在借用控制器前收集控件内容。
        let saved = self.cloud_controller.borrow_mut().save_credentials(draft); // 弹错误框前释放借用。
        if let Err(error) = saved // 仅显式保存失败时提示文件错误。
        {
            nwg::modal_error_message(&self.window, "保存失败", &error.to_string());
        }
    }

    /// 重新读取凭据文件并刷新输入框。
    pub(super) fn reload_cloud_credentials(&self) {
        self.cloud_controller.borrow_mut().load_credentials();
        self.populate_credentials();
    }

    /// 清除旧 botId，换产品后下次连接重新注册。
    pub(super) fn clear_cloud_bot_id(&self) {
        let cleared = self.cloud_controller.borrow_mut().clear_bot_id(); // 控制器只在写入成功后提交清除。
        if cleared.is_ok() // 保存失败保留当前输入值和文件值，状态栏显示控制器的错误。
        {
            self.cloud.bot_id_input.set_text("");
            self.update_bot_label("");
        }
    }

    /// 展开或折叠凭据区，不销毁输入框。
    pub(super) fn toggle_cloud_credentials(&self) {
        self.cloud.toggle_credentials();
        self.update_cloud_scroll();
    }

    /// 收集最新凭据后启动一键连接。
    pub(super) fn connect_cloud(&self)
    {
        let draft = self.collect_credentials(); // 主动连接采用当前输入而非强制先保存。
        let result =
        {
            let mut controller = self.cloud_controller.borrow_mut(); // 只在提交本次连接请求期间持有。
            controller.set_credentials(draft);
            controller.connect()
        };
        if let Err(error) = result // 预检或启动失败只报告到云页，不改变其他页面。
        {
            self.cloud_dialogue("E", &format!("连接失败: {error}"));
        }
        self.sync_cloud_buttons();
    }

    /// 断开云连接并停止播放与下载。
    pub(super) fn disconnect_cloud(&self) {
        self.cloud_controller.borrow_mut().disconnect();
        self.sync_cloud_buttons();
    }

    /// 发送文字对话并清空输入框；发送失败保留原文便于修改。
    pub(super) fn send_cloud_text(&self) {
        let text = self.cloud.chat_input.text();
        match self.cloud_controller.borrow_mut().send_text(&text) {
            Ok(()) => self.cloud.chat_input.set_text(""),
            Err(error) => self.cloud_dialogue("E", &error),
        }
    }

    /// 回车发送，Shift+Enter 保留多行输入。
    pub(super) fn cloud_chat_enter(&self) {
        let shift_down = unsafe { winapi::um::winuser::GetKeyState(winapi::um::winuser::VK_SHIFT) } < 0;
        if !shift_down {
            self.send_cloud_text();
        }
    }

    /// 打断当前 AI 回复并停止本地 TTS。
    pub(super) fn interrupt_cloud(&self) {
        if let Err(error) = self.cloud_controller.borrow_mut().interrupt() {
            self.cloud_dialogue("E", &error);
        }
    }

    /// 单条 TTS 合成。
    pub(super) fn synth_cloud(&self) {
        self.start_cloud_synth(false);
    }

    /// 按行批量 TTS 合成。
    pub(super) fn synth_cloud_batch(&self) {
        self.start_cloud_synth(true);
    }

    /// 读取参数并启动单条或批量合成。
    fn start_cloud_synth(&self, batch: bool) {
        let params = match self.cloud_synth_params() {
            Ok(params) => params,
            Err(error) => {
                self.cloud_dialogue("E", &error);
                return;
            }
        };
        let text = self.cloud.synth_input.text();
        let result = if batch {
            self.cloud_controller.borrow_mut().synthesize_batch(&text, params)
        }
        else {
            self.cloud_controller.borrow_mut().synthesize(&text, params)
        };
        if let Err(error) = result {
            self.cloud_dialogue("E", &error);
        }
    }

    /// 试听最后一次成功保存的 MP3。
    pub(super) fn preview_cloud_synth(&self) {
        if let Err(error) = self.cloud_controller.borrow_mut().preview_synthesis() {
            self.cloud_dialogue("E", &error);
        }
    }

    /// 将界面六个参数转换为云端合成参数。
    fn cloud_synth_params(&self) -> Result<SynthParams, String> {
        let sample_rate = win32::control_text(&self.cloud.sample_rate_input.handle);
        let speed = self.cloud.speed_input.text();
        let volume = self.cloud.volume_input.text();
        let voice = win32::control_text(&self.cloud.voice_input.handle);
        let pitch = win32::control_text(&self.cloud.pitch_input.handle);
        let emotion = win32::control_text(&self.cloud.emotion_input.handle);
        SynthParams::from_ui(&sample_rate, &speed, &volume, &voice, &pitch, &emotion)
    }

    /// 停止当前有声书并通知云端 finish=false。
    pub(super) fn stop_cloud_book(&self) {
        self.cloud_controller.borrow_mut().cancel_book(true);
    }

    /// 显示对话日志。
    pub(super) fn show_cloud_chat_log(&self) {
        self.cloud.show_chat_log();
    }

    /// 显示原始帧日志。
    pub(super) fn show_cloud_frame_log(&self) {
        self.cloud.show_frame_log();
    }

    /// 清空对话日志。
    pub(super) fn clear_cloud_chat_log(&self) {
        self.cloud.chat_log.set_text("暂无对话 · 连接后这里显示 AI 对话");
        self.cloud_chat_hint.set(true);
    }

    /// 清空原始帧日志。
    pub(super) fn clear_cloud_frame_log(&self) {
        self.cloud.frame_log.set_text("暂无原始帧 · 连接后这里显示 WS 帧");
        self.cloud_frame_hint.set(true);
    }

    /// 复制对话日志全文。
    pub(super) fn copy_cloud_chat_log(&self) {
        Clipboard::set_data_text(&self.window, &self.cloud.chat_log.text());
    }

    /// 复制原始帧日志全文。
    pub(super) fn copy_cloud_frame_log(&self) {
        Clipboard::set_data_text(&self.window, &self.cloud.frame_log.text());
    }

    /// 处理控制器状态、对话、原始帧与后台状态。
    pub(super) fn handle_cloud_event(&self, event: crate::events::CloudEvent) {
        match event.kind.as_str() {
            "status" => self.update_cloud_status(&event.payload),
            "dialogue" => {
                let level = event.payload["level"].as_str().unwrap_or("MON");
                let text = event.payload["text"].as_str().unwrap_or("");
                self.cloud_dialogue(level, text);
            }
            "log" => self.cloud_frame(&event.payload),
            "frame" => self.cloud_raw_frame(&event.payload),
            "state" | "connect_done" => self.sync_cloud_buttons(),
            "token" => self.update_cloud_token(&event.payload),
            "token_clear" => {
                self.cloud.bot_id_input.set_text("");
                self.cloud.credential_token_label.set_text("botId: 未获取");
            }
            "synth" => self.update_cloud_synth(&event.payload),
            "book" => self.update_cloud_book(&event.payload),
            "voice" => self.update_cloud_voice(&event.payload),
            _ => self.cloud_frame(&event.payload),
        }
    }

    /// 更新云页和全局状态栏，隐藏云页时不抢串口状态。
    fn update_cloud_status(&self, payload: &serde_json::Value) {
        let text = payload["text"].as_str().unwrap_or("");
        self.cloud.status_label.set_text(text);
        if self.state.borrow().top_page == TopPage::Cloud {
            self.status.set_text(text);
        }
    }

    /// 更新连接按钮和状态点。
    fn sync_cloud_buttons(&self) {
        let snapshot = self.cloud_controller.borrow().snapshot();
        self.cloud.connect_button.set_enabled(snapshot.can_connect);
        self.cloud.disconnect_button.set_enabled(snapshot.can_disconnect);
        self.cloud.connect_button.set_text(if snapshot.connected { "已连接" } else { "连接" });
        let status = if snapshot.connected {
            "● 已连接"
        }
        else if snapshot.connecting {
            "◐ 连接中"
        }
        else {
            "● 未连接"
        };
        self.cloud.connection_status_label.set_text(status);
        self.cloud.stop_book_button.set_enabled(snapshot.book_active);
    }

    /// 用 payload 中已由控制器校验的注册结果更新输入框和标题；不再次处理文件或令牌。
    fn update_cloud_token(&self, payload: &serde_json::Value)
    {
        if let Some(bot_id) = payload["botId"].as_str() // 仅解析实际收到的字段，不把缺失字段当成清空操作。
        {
            self.cloud.bot_id_input.set_text(bot_id);
            self.update_bot_label(bot_id);
        }
    }

    /// 更新 botId 标题提示。
    fn update_bot_label(&self, bot_id: &str) {
        let text = if bot_id.is_empty() {
            "botId: 未获取".to_string()
        }
        else {
            format!("botId: {bot_id}")
        };
        self.cloud.credential_token_label.set_text(&text);
    }

    /// CFG_BOT_EVENT 学习到的音色去重加入并选中。
    fn update_cloud_voice(&self, payload: &serde_json::Value) {
        let label = payload["label"].as_str().unwrap_or("");
        if label.is_empty() {
            return;
        }
        let exists = self.cloud.voice_input.collection().iter().any(|item| item == label);
        if !exists {
            self.cloud.voice_input.push(label.to_string());
        }
        if win32::control_text(&self.cloud.voice_input.handle).trim().is_empty() {
            self.cloud.voice_input.set_selection_string(label);
        }
    }

    /// 更新合成按钮与结果提示。
    fn update_cloud_synth(&self, payload: &serde_json::Value) {
        let active = payload["active"].as_bool().unwrap_or(false);
        self.cloud.synth_button.set_enabled(!active);
        self.cloud.batch_synth_button.set_enabled(!active);
        if active {
            let index = payload["index"].as_u64().unwrap_or(0);
            let text = payload["text"].as_str().unwrap_or("");
            self.cloud.synth_status_label.set_text(&format!("合成中 {index} {text}"));
            return;
        }
        if payload["completed"].as_bool().unwrap_or(false) {
            self.cloud.synth_status_label.set_text("完成");
            return;
        }
        if let Some(path) = payload["lastPath"].as_str() {
            let name = std::path::Path::new(path).file_name().unwrap_or_default().to_string_lossy();
            self.cloud.synth_status_label.set_text(&format!("已保存: {name}"));
        }
    }

    /// 更新有声书状态和停止按钮。
    fn update_cloud_book(&self, payload: &serde_json::Value) {
        let active = payload["active"].as_bool().unwrap_or(false);
        let stage = payload["stage"].as_str().unwrap_or("idle");
        self.cloud.book_status_label.set_text(&format!("有声书：{stage}"));
        self.cloud.stop_book_button.set_enabled(active);
    }

    /// 首条对话到达时清除空提示。
    fn prepare_cloud_chat_log(&self) {
        if self.cloud_chat_hint.get() {
            self.cloud.chat_log.clear();
            self.cloud_chat_hint.set(false);
        }
    }

    /// 首条原始帧到达时清除空提示。
    fn prepare_cloud_frame_log(&self) {
        if self.cloud_frame_hint.get() {
            self.cloud.frame_log.clear();
            self.cloud_frame_hint.set(false);
        }
    }

    /// 追加对话日志，AI/我/系统使用不同等级色。
    fn cloud_dialogue(&self, level: &str, text: &str) {
        let mapped = match level {
            "ai" => "I",
            "me" => "D",
            "E" => "E",
            _ => "MON",
        };
        self.prepare_cloud_chat_log();
        let text = format!("{} {text}", cloud_timestamp());
        crate::ui::text::append_colored(&self.cloud.chat_log, mapped, &text, self.dark_theme.get());
        trim_cloud_log(&self.cloud.chat_log);
        self.cloud.chat_log.scroll_lastline();
    }

    /// 追加云端调试日志。
    fn cloud_frame(&self, payload: &serde_json::Value) {
        let level = payload["level"].as_str().unwrap_or("I");
        let text = payload["msg"].as_str().unwrap_or("");
        self.prepare_cloud_frame_log();
        let text = format!("{} {} {}", cloud_timestamp(), level, text);
        crate::ui::text::append_colored(&self.cloud.frame_log, level, &text, self.dark_theme.get());
        trim_cloud_log(&self.cloud.frame_log);
        self.cloud.frame_log.scroll_lastline();
    }

    /// 原始帧同时保留摘要和 JSON 原文，二进制正文只显示占位。
    fn cloud_raw_frame(&self, payload: &serde_json::Value) {
        let direction = payload["dir"].as_str().unwrap_or("");
        let content_type = payload["contentType"].as_str().unwrap_or("");
        let summary = payload["summary"].as_str().unwrap_or("");
        let raw = payload["raw"].as_str().unwrap_or("");
        self.prepare_cloud_frame_log();
        let arrow = if direction.eq_ignore_ascii_case("tx") { "↑ TX" } else { "↓ RX" };
        let text = format!(
            "{} {} [{}] {}\n{}\n{}",
            cloud_timestamp(),
            arrow,
            content_type,
            summary,
            raw,
            "-".repeat(60),
        );
        crate::ui::text::append_colored(&self.cloud.frame_log, "MON", &text, self.dark_theme.get());
        trim_cloud_log(&self.cloud.frame_log);
        self.cloud.frame_log.scroll_lastline();
    }

    /// 定时轮询连接、下载、播放器、合成超时和有声书 PING。
    pub(super) fn poll_cloud(&self) {
        if let Ok(mut controller) = self.cloud_controller.try_borrow_mut() {
            controller.poll();
        }
    }

    /// 关窗时停止云连接、下载和播放器。
    pub(super) fn shutdown_cloud(&self) {
        self.cloud_controller.borrow_mut().shutdown();
    }
}

/// 返回与 Python 相同的本地毫秒时间戳。
fn cloud_timestamp() -> String {
    chrono::Local::now().format("[%H:%M:%S%.3f]").to_string()
}

/// 云日志超过 8000 行时裁到 6000 行，保留最新内容。
fn trim_cloud_log(control: &nwg::RichTextBox) {
    let lines = control.linecount();
    if lines > 8000 {
        crate::ui::text::remove_first_lines(control, lines - 6000);
    }
}
