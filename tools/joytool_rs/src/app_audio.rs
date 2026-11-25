/* ========================== 音频动作框架卡 ==========================
 * 职责：把音量、增益、灵敏度、曲线、录音与 WAV 按钮接到 AudioController。
 *
 * 来源（入口 8）          关键链路（本模块）                    去向（出口 5）
 * ① 音量/增益 ─► 松手 apply ─► 0402/0204 ─► 设备回包状态
 * ② 灵敏度 ─► apply_sens ─► 041E ─► 实际阈值与结果
 * ③ 曲线 ─► 解析参数 → apply/default ─► 0204 + GDI 预览
 * ④ 进入/开始/停止/退出 ─► AudioController 动作队列 ─► WS/PCM/WAV
 * ⑤ WAV 选择/播放 ─► select_wav/play/stop ─► 单文件 HTTP + RPC
 * ⑥ AT/音频事件 ─► on_at_frame/apply_audio_event ─► 状态与指标
 * ⑦ 音频任务 ─► on_audio_task ─► busy/动作结果 ─► 设备区与发送互斥
 * ⑧ 掉线/关窗 ─► on_disconnect/shutdown ─► 关 WS/HTTP/线程 ─► 资源释放
 * ================================================================== */

use super::*;
use crate::audio::{quantize_db, CurveParams, VoiceParams};
use std::path::PathBuf;

impl App {
    /// 更新音量数字，不在拖动过程中发送。
    pub(super) fn update_volume_label(&self) {
        self.audio.volume_value.set_text(&self.audio.volume_slider.pos().to_string());
    }

    /// 松开音量滑条时读取当前档位；仅在允许普通 AT 的情况下发送 0402。
    pub(super) fn apply_audio_volume(&self)
    {
        self.update_volume_label();
        if !self.can_send_audio_at() // 独占任务正在使用串口时不发送音量命令。
        {
            return;
        }
        let value = self.audio.volume_slider.pos() as u8; // 滑条限制为 0..100 的当前音量。
        self.audio_action(self.audio_controller.borrow().apply_volume(value));
    }

    /// 拖动 MIC/AEC 滑条时只更新本地数值，不发送命令。
    pub(super) fn update_gain_labels(&self)
    {
        self.audio.mic_gain_value.set_text(&self.audio.mic_gain_slider.pos().to_string());
        self.audio.aec_gain_value.set_text(&self.audio.aec_gain_slider.pos().to_string());
    }

    /// 增益松手和曲线按钮共用此入口，读取当时界面上的增益与曲线；不读取上次发送值。
    pub(super) fn apply_audio_voice(&self)
    {
        self.update_gain_labels();
        if !self.can_send_audio_at() // 产测、透传等独占状态下不发送普通 AT。
        {
            return;
        }
        let gains = VoiceParams
        {
            mic: self.audio.mic_gain_slider.pos() as f32, // 当前 MIC 档位。
            aec: self.audio.aec_gain_slider.pos() as f32, // 当前 AEC 档位。
        };
        match self.current_curve_params()
        {
            Ok(curve) => self.audio_action(self.audio_controller.borrow().apply_voice(gains, curve)),
            Err(error) => self.audio_error(&error),
        }
    }

    /// 更新两路灵敏度偏移和实际阈值，只标记待下发。
    pub(super) fn update_sens_labels(&self) {
        let wakeup = slider_offset(self.audio.sens_wakeup_slider.pos());
        let command = slider_offset(self.audio.sens_cmd_slider.pos());
        self.audio.sens_wakeup_value.set_text(&format!("{wakeup:.1}"));
        self.audio.sens_cmd_value.set_text(&format!("{command:.1}"));
        self.audio.sens_state_text.set_text("待下发");
        self.audio.sens_actual_text.set_text(&format!(
            "US673 默认阈值: 唤醒词 -4 / 命令词 -4\r\n-> 实际阈值: 唤醒词 {:.1} / 命令词 {:.1}",
            -4.0 + wakeup,
            -4.0 + command,
        ));
    }

    /// 显式下发两路灵敏度偏移。
    pub(super) fn apply_audio_sens(&self) {
        if !self.can_send_audio_at() {
            return;
        }
        let wakeup = slider_offset(self.audio.sens_wakeup_slider.pos());
        let command = slider_offset(self.audio.sens_cmd_slider.pos());
        self.audio_action(self.audio_controller.borrow().apply_sens(wakeup, command));
    }

    /// 曲线类型切换后更新待下发状态和预览。
    pub(super) fn curve_type_changed(&self) {
        self.audio.curve_state_text.set_text("待下发");
        self.update_curve_inputs();
        self.redraw_curve_preview();
    }

    /// 按曲线类型显隐对应参数区。
    pub(super) fn update_curve_inputs(&self) {
        let kind = self.audio.curve_type_combo.selection().unwrap_or(0);
        self.audio.set_curve_kind(kind);
    }

    /// 返回 11 个自定义曲线输入框；标签保留用于列对齐。
    fn custom_curve_inputs(&self) -> [&nwg::TextInput; 11] {
        [
            &self.audio.curve_v1_input,
            &self.audio.curve_v10_input,
            &self.audio.curve_v20_input,
            &self.audio.curve_v30_input,
            &self.audio.curve_v40_input,
            &self.audio.curve_v50_input,
            &self.audio.curve_v60_input,
            &self.audio.curve_v70_input,
            &self.audio.curve_v80_input,
            &self.audio.curve_v90_input,
            &self.audio.curve_v100_input,
        ]
    }

    /// 标记曲线参数已编辑并重绘预览。
    pub(super) fn curve_edited(&self) {
        self.audio.curve_state_text.set_text("待下发");
        self.redraw_curve_preview();
    }

    /// 读取曲线类型和参数，非法输入给出具体字段错误。
    pub(super) fn current_curve_params(&self) -> Result<CurveParams, String> {
        match self.audio.curve_type_combo.selection().unwrap_or(0) {
            0 => Ok(CurveParams::Default),
            1 => Ok(CurveParams::Log {
                max_db: parse_number(&self.audio.curve_max_input, "最大dB")?,
                min_db: parse_number(&self.audio.curve_min_input, "最小dB")?,
                k: parse_number(&self.audio.curve_k_input, "系数K")?,
            }),
            _ => {
                let mut points = Vec::with_capacity(11);
                for (index, input) in self.custom_curve_inputs().into_iter().enumerate() {
                    points.push(parse_number(input, &format!("第{}个曲线点", index + 1))?);
                }
                let points: [f64; 11] = points.try_into().map_err(|_| "曲线点数量不是11个".to_string())?;
                Ok(CurveParams::Custom(points))
            }
        }
    }

    /// 主动查询设备音量，其他字段由对应命令的回包更新。
    pub(super) fn query_audio_all(&self) {
        if !self.can_send_audio_at() {
            return;
        }
        self.audio_action(self.audio_controller.borrow().query_all());
    }

    /// 普通音频 AT 与产测/OTA 互斥，录音 WS 自身动作不受影响。
    fn can_send_audio_at(&self) -> bool {
        let busy = self.factory_controller.borrow().is_running()
            || self.ota_controller.borrow().is_running();
        if busy {
            self.audio_error("产测或 US673 升级进行中，暂停普通音频 AT");
        }
        !busy
    }

    /// 检查串口独占后进入录音服务。
    pub(super) fn enter_recording(&self) {
        if !self.record_serial_ready("进入录音") {
            return;
        }
        self.audio_action(self.audio_controller.borrow().enter(self.record_mode()));
    }

    /// 按当前模式开始录音。
    pub(super) fn start_recording(&self) {
        self.audio_action(self.audio_controller.borrow().start_recording(self.record_mode()));
    }

    /// 停止录音并等待最终指标。
    pub(super) fn stop_recording(&self) {
        self.audio_action(self.audio_controller.borrow().stop_recording());
    }

    /// 有序退出录音和设备服务。
    pub(super) fn exit_recording(&self) {
        self.audio_action(self.audio_controller.borrow().exit());
    }

    /// 返回界面选择的录音模式 1/2。
    fn record_mode(&self) -> u8 {
        if self.audio.record_mode2_radio.check_state() == nwg::RadioButtonState::Checked {
            2
        }
        else {
            1
        }
    }

    /// 选择并校验单声道 WAV，必要时后台转成 16kHz。
    pub(super) fn choose_record_wav(&self) {
        if !self.wav_dialog.run(Some(&self.window)) {
            return;
        }
        let Ok(path) = self.wav_dialog.get_selected_item() else {
            return;
        };
        self.audio_action(self.audio_controller.borrow().select_wav(PathBuf::from(path)));
    }

    /// 播放已选择 WAV，循环选项与 Python 一致。
    pub(super) fn play_record_wav(&self) {
        let loop_playback = monitor_actions::is_checked(&self.audio.play_loop_check);
        self.audio_action(self.audio_controller.borrow().play(loop_playback));
    }

    /// 停止设备播放并关闭临时 HTTP 服务。
    pub(super) fn stop_record_playback(&self) {
        self.audio_action(self.audio_controller.borrow().stop_playback());
    }

    /// 检查连接与任务互斥，循环发送先停止。
    fn record_serial_ready(&self, title: &str) -> bool {
        if !self.serial.borrow().query().connected {
            nwg::modal_error_message(&self.window, title, "请先在监视页连接 ESP32 串口");
            return false;
        }
        let busy = self.factory_controller.borrow().is_running()
            || self.build.borrow().is_running()
            || self.ota_controller.borrow().is_running()
            || self.xmodem_controller.snapshot().running();
        if busy {
            nwg::modal_error_message(&self.window, title, "当前有其它串口或升级任务运行");
            return false;
        }
        self.stop_loop_send();
        true
    }

    /// 统一处理音频动作接受结果。
    fn audio_action(&self, result: crate::audio::AudioResult) {
        if let Err(error) = result {
            self.audio_error(&error.to_string());
        }
    }

    /// 显示音频错误，不伪造设备成功状态。
    fn audio_error(&self, message: &str) {
        self.audio.record_detail_text.set_text(&format!("错误：{message}"));
    }

    /// 把 AT 回包交给音频控制器。
    pub(super) fn forward_audio_at(&self, aid: u16, payload: &[u8]) {
        self.audio_controller.borrow().on_at_frame(aid, payload);
    }

    /// 将音频事件映射到连接、文件、指标与播放控件。
    pub(super) fn apply_audio_event(&self, action: String, payload: serde_json::Value) {
        match action.as_str() {
            "wifi" => {
                self.audio.record_wifi_text.set_text(payload["text"].as_str().unwrap_or("--"));
                self.audio.record_ip_text.set_text(payload["ip"].as_str().unwrap_or("--"));
            }
            "connection" | "state" => self.update_audio_connection(&action, &payload),
            "record" => self.update_record_state(&payload),
            "file" => self.update_record_file(&payload, false),
            "file_closed" => self.update_record_file(&payload, true),
            "metrics" => self.update_record_metrics(&payload),
            "play_file" => self.update_play_file(&payload),
            "play" => self.update_play_state(&payload),
            "http" => self.audio.play_state_text.set_text(&format!("HTTP {}", payload["text"].as_str().unwrap_or("--"))),
            "volume" => self.update_audio_volume(&payload),
            "voice_params" => self.update_voice_params(&payload),
            "sens" => self.audio.sens_state_text.set_text(payload["state"].as_str().unwrap_or("下发失败")),
            "error" => self.audio_error(payload["message"].as_str().unwrap_or("未知错误")),
            _ => self.audio.record_detail_text.set_text(&payload.to_string()),
        }
    }

    /// 更新 WS 连接状态和设备 RPC 状态。
    fn update_audio_connection(&self, action: &str, payload: &serde_json::Value) {
        if action == "connection" {
            let connected = payload["state"].as_str() == Some("connected");
            self.audio_connected.set(connected);
        }
        self.audio.record_conn_text.set_text(payload["text"].as_str().unwrap_or("--"));
        if action == "state" {
            self.audio.record_detail_text.set_text(&payload["state"].to_string());
            if payload["response"]["ok"].as_bool().unwrap_or(false) {
                let command = payload["response"]["command"].as_str().unwrap_or("");
                let text = match command {
                    "enter_recording" => "已进入录音模式",
                    "configure" => "模式配置完成",
                    "exit_recording" => "已退出录音模式",
                    _ => return,
                };
                self.audio.record_state_text.set_text(text);
            }
        }
    }

    /// 更新录音活动状态与模式按钮。
    fn update_record_state(&self, payload: &serde_json::Value) {
        let active = payload["active"].as_bool().unwrap_or(false);
        self.record_active.set(active);
        let mut text = if active { "正在录音".to_string() } else { "已停止".to_string() };
        if let Some(complete) = payload["complete"].as_bool() {
            text.push_str(if complete { "（完整）" } else { "（存在缺失）" });
        }
        self.audio.record_state_text.set_text(&text);
        self.audio.record_mode1_radio.set_enabled(!active);
        self.audio.record_mode2_radio.set_enabled(!active);
    }

    /// 显示录音文件名和关闭后的完整性。
    fn update_record_file(&self, payload: &serde_json::Value, closed: bool) {
        let path = payload["path"].as_str().unwrap_or("");
        let name = std::path::Path::new(path).file_name().unwrap_or_default().to_string_lossy();
        let complete = payload["complete"].as_bool().unwrap_or(false);
        let suffix = if closed {
            if complete { " · 完整" } else { " · 不完整" }
        }
        else {
            ""
        };
        self.audio.record_file_integrity_text.set_text(&format!("{name}{suffix}"));
    }

    /// 刷新帧数、速率、丢包和双声道电平。
    fn update_record_metrics(&self, payload: &serde_json::Value) {
        let sequence = payload["sequence"].as_u64().map(|value| value.to_string()).unwrap_or("--".into());
        let peaks = payload["peaks"].as_array().cloned().unwrap_or_default();
        let rms = payload["rms"].as_array().cloned().unwrap_or_default();
        let clips = payload["clips"].as_array().cloned().unwrap_or_default();
        let text = format!(
            "帧 {} · PCM {} B · {:.2}s · {:.1}KB/s · 序号 {}\r\n缺失 {} · 不完整 {} · 设备队列丢帧 {} · WS错误 {}\r\nCH1 peak/rms {}/{:.1} clip {} · CH2 peak/rms {}/{:.1} clip {}",
            payload["frames"].as_u64().unwrap_or(0),
            payload["pcm_bytes"].as_u64().unwrap_or(0),
            payload["seconds"].as_f64().unwrap_or(0.0),
            payload["rate"].as_f64().unwrap_or(0.0) / 1024.0,
            sequence,
            payload["gaps"].as_u64().unwrap_or(0),
            payload["incomplete"].as_u64().unwrap_or(0),
            payload["queue_drops"].as_u64().unwrap_or(0),
            payload["ws_errors"].as_u64().unwrap_or(0),
            json_number(peaks.first()),
            json_float(rms.first()),
            clips.first().and_then(serde_json::Value::as_u64).unwrap_or(0),
            json_number(peaks.get(1)),
            json_float(rms.get(1)),
            clips.get(1).and_then(serde_json::Value::as_u64).unwrap_or(0),
        );
        self.audio.record_metrics_text.set_text(&text);
    }

    /// 显示用户源 WAV 与可选的 16kHz 转换信息。
    fn update_play_file(&self, payload: &serde_json::Value) {
        let path = payload["path"].as_str().unwrap_or("");
        let info = &payload["info"];
        let name = std::path::Path::new(path).file_name().unwrap_or_default().to_string_lossy();
        let mut rate = info["sample_rate"].as_u64().unwrap_or(0) as f64 / 1000.0;
        let mut text = format!("{name} · {:.1}s · {:.1}kHz", info["seconds"].as_f64().unwrap_or(0.0), rate);
        if let Some(converted) = info["converted_rate"].as_u64() {
            rate = converted as f64 / 1000.0;
            text.push_str(&format!("→{rate:.1}kHz"));
        }
        self.audio.play_file_text.set_text(&text);
    }

    /// 更新播放状态与循环标志。
    fn update_play_state(&self, payload: &serde_json::Value) {
        let active = payload["active"].as_bool().unwrap_or(false);
        let loop_playback = payload["loop"].as_bool().unwrap_or(false);
        let text = match (active, loop_playback) {
            (true, true) => "循环播放",
            (true, false) => "正在播放",
            _ => "已停止",
        };
        self.audio.play_state_text.set_text(text);
    }

    /// 更新音量读回。
    fn update_audio_volume(&self, payload: &serde_json::Value) {
        if let Some(volume) = payload["value"].as_u64() {
            self.audio.state_volume_text.set_text(&volume.to_string());
        }
    }

    /// 更新 MIC/AEC 与曲线下发结果。
    fn update_voice_params(&self, payload: &serde_json::Value) {
        let ok = payload["ok"].as_bool().unwrap_or(false);
        if ok {
            self.audio.state_mic_text.set_text(&json_number(payload.get("mic")));
            self.audio.state_aec_text.set_text(&json_number(payload.get("aec")));
        }
        else {
            self.audio.state_mic_text.set_text("失败");
            self.audio.state_aec_text.set_text("失败");
        }
        self.audio.curve_state_text.set_text(payload["curve_state"].as_str().unwrap_or("下发失败"));
    }

    /// 音频动作开始/结束更新忙状态和设备区。
    pub(super) fn on_audio_task(&self, task: crate::events::TaskEvent) {
        self.audio_busy.set(task.finished == Some(false));
    }

    /// 关窗时释放全部音频线程、WAV、WS 与 HTTP。
    pub(super) fn shutdown_audio(&self) {
        self.audio_controller.borrow().shutdown();
    }
}

/// 把 0..200 滑条位置映射为 -10.0..10.0。
fn slider_offset(position: usize) -> f32 {
    (position as f32 - 100.0) / 10.0
}

/// 解析一个曲线浮点输入并量化为 dB×100；空值、非法值和越界都给出字段名。
fn parse_number(input: &nwg::TextInput, label: &str) -> Result<f64, String>
{
    let text = input.text();
    let raw: f64 = text.trim().parse().map_err(|_| format!("{label}不是有效数字: {text}"))?;
    // Python 先 int(round(value*100)) 再校验，这里同样先量化，-0.999 与 -1.00 等价。
    quantize_db(raw).map_err(|error| format!("{label}: {error}"))
}

/// 把 JSON 数值转成不带多余小数的显示文本。
fn json_number(value: Option<&serde_json::Value>) -> String {
    match value {
        Some(serde_json::Value::Number(number)) => number.to_string(),
        _ => "0".into(),
    }
}

/// 把 JSON 数值转成一位小数。
fn json_float(value: Option<&serde_json::Value>) -> String {
    format!("{:.1}", value.and_then(serde_json::Value::as_f64).unwrap_or(0.0))
}
