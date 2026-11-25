/* ========================== 产测动作框架卡 ==========================
 * 职责：把 WiFi 参数、五步事件与人工判定接到 FactoryController。
 *
 * 来源（入口 5）          关键链路（本模块）                    去向（出口 4）
 * ① 启动/停止 ─► start/cancel ─► 唯一产测 worker ─► AT 五步流程
 * ② 人工正常/异常 ─► manual_result ─► 回环等待通道 ─► PASS/FAIL
 * ③ 恢复出厂 ─[二次确认]─► reset_now ─► 0203 → 设备重启
 * ④ 步骤事件 ─► on_factory_task ─► 步骤徽章/总结/日志 ─► 产测页
 * ⑤ 关窗 ─► stop ─► join worker → 收回 AT 订阅 ─► 资源释放
 * ================================================================== */

use super::*;

impl App {
    /// 读取 WiFi 配置并设置人工按钮初态。
    pub(super) fn initialize_factory(&self) {
        let config = crate::factory::FactoryController::load_config(&self.paths.factory_config_path());
        self.factory.ssid_input.set_text(&config.wifi_ssid);
        self.factory.password_input.set_text(&config.wifi_password);
        self.factory.manual_ok_btn.set_enabled(false);
        self.factory.manual_ng_btn.set_enabled(false);
    }

    /// 启动或取消产测；启动前保存 WiFi 并停止循环发送。
    pub(super) fn toggle_factory(&self) {
        if self.factory_controller.borrow().is_running() {
            self.factory_controller.borrow().cancel();
            self.factory.start_btn.set_enabled(false);
            return;
        }
        if self.build.borrow().is_running() {
            self.factory_log("!! 编译/烧录进行中, 请稍候");
            return;
        }
        if self.ota_controller.borrow().is_running() {
            self.factory_log("!! US673 串口烧录进行中, 请稍候");
            return;
        }
        if self.audio_busy.get() || self.audio_connected.get() {
            self.factory_log("!! 录音控制进行中, 请稍候");
            return;
        }
        self.stop_loop_send();
        let ssid = self.factory.ssid_input.text();
        let password = self.factory.password_input.text();
        let started = self.factory_controller.borrow_mut().start(&ssid, &password); // 校验通过并受理后才保存配置。
        match started
        {
            Ok(()) => {
                self.factory.start_btn.set_text("停止产测");
                self.factory.start_btn.set_enabled(true);
                self.reset_factory_display();
                if let Err(error) = crate::factory::FactoryController::save_config(
                    &self.paths.factory_config_path(), &ssid, &password,
                ) {
                    self.factory_log(&format!("!! 保存产测配置失败: {error}"));
                }
                self.factory.verdict_label.set_text("测试中…");
                self.factory.manual_ok_btn.set_enabled(false);
                self.factory.manual_ng_btn.set_enabled(false);
            }
            Err(error) => self.factory_log(&format!("!! 启动产测失败: {error}")),
        }
    }

    /// 人工确认回环正常。
    pub(super) fn factory_manual_ok(&self) {
        self.submit_factory_manual(true);
    }

    /// 人工确认回环异常。
    pub(super) fn factory_manual_ng(&self) {
        self.submit_factory_manual(false);
    }

    /// 清空上一轮五步、汇总和日志，避免提前失败后残留 PASS。
    fn reset_factory_display(&self) {
        for label in [
            &self.factory.version_status_label,
            &self.factory.enter_status_label,
            &self.factory.wifi_send_status_label,
            &self.factory.wifi_conn_status_label,
            &self.factory.loop_status_label,
        ] {
            label.set_text("—");
        }
        self.factory.summary_label.set_text("版本 —  ·  WiFi —");
        self.factory.log.clear();
        self.factory_version.borrow_mut().clear();
        self.factory_wifi.borrow_mut().clear();
    }

    /// 提交人工结果后禁用两个按钮，避免重复判定。
    fn submit_factory_manual(&self, passed: bool) {
        if self.factory_controller.borrow().manual_result(passed) {
            self.factory.manual_ok_btn.set_enabled(false);
            self.factory.manual_ng_btn.set_enabled(false);
        }
    }

    /// 二次确认后直接发恢复出厂命令。
    pub(super) fn factory_reset(&self) {
        let choice = nwg::modal_message(&self.window, &nwg::MessageParams {
            title: "恢复出厂设置",
            content: "确定恢复出厂设置？设备将重启。",
            buttons: nwg::MessageButtons::YesNo,
            icons: nwg::MessageIcons::Warning,
        });
        if choice != nwg::MessageChoice::Yes {
            return;
        }
        if let Err(error) = self.factory_controller.borrow().reset_now() {
            self.factory_log(&format!("!! 恢复出厂失败: {error}"));
        }
    }

    /// 处理步骤 JSON 与最终 PASS/FAIL。
    pub(super) fn on_factory_task(&self, task: crate::events::TaskEvent) {
        if task.kind.starts_with("factory:step:") {
            self.update_factory_step(&task);
            return;
        }
        self.factory_log(&task.message);
        if task.message.contains("回环") && task.finished.is_none() {
            self.factory.manual_ok_btn.set_enabled(true);
            self.factory.manual_ng_btn.set_enabled(true);
        }
        if let Some(passed) = task.finished {
            self.factory.verdict_label.set_text(if passed { "PASS" } else { "FAIL" });
            self.factory.start_btn.set_text("启动产测");
            self.factory.start_btn.set_enabled(true);
            self.factory.manual_ok_btn.set_enabled(false);
            self.factory.manual_ng_btn.set_enabled(false);
        }
    }

    /// 更新一个步骤状态，step 为 1..5，status 为 run/ok/ng。
    fn update_factory_step(&self, task: &crate::events::TaskEvent) {
        let Ok(value) = serde_json::from_str::<serde_json::Value>(&task.message) else {
            return;
        };
        let step = value["step"].as_u64().unwrap_or(0) as usize;
        let status = value["status"].as_str().unwrap_or("");
        let detail = value["detail"].as_str().unwrap_or("");
        let text = match status {
            "run" => "测试中…".to_string(),
            "ok" if detail.is_empty() => "PASS".into(),
            "ng" if detail.is_empty() => "FAIL".into(),
            "ok" => format!("PASS · {detail}"),
            _ => format!("FAIL · {detail}"),
        };
        let labels = [
            &self.factory.version_status_label,
            &self.factory.enter_status_label,
            &self.factory.wifi_send_status_label,
            &self.factory.wifi_conn_status_label,
            &self.factory.loop_status_label,
        ];
        if let Some(label) = step.checked_sub(1).and_then(|index| labels.get(index)) {
            label.set_text(&text);
        }
        match (step, status) {
            (1, "ok") => *self.factory_version.borrow_mut() = detail.to_string(),
            (4, "ok") => *self.factory_wifi.borrow_mut() = detail.to_string(),
            _ => {}
        }
        self.update_factory_summary();
        self.factory_log(detail);
        if value["name"].as_str().is_some_and(|name| name.contains("回环")) {
            self.factory.manual_ok_btn.set_enabled(status == "run");
            self.factory.manual_ng_btn.set_enabled(status == "run");
        }
    }

    /// 刷新版本与 WiFi 汇总，普通日志不改写它。
    fn update_factory_summary(&self) {
        let version = self.factory_version.borrow();
        let wifi = self.factory_wifi.borrow();
        let version = if version.is_empty() { "—" } else { version.as_str() };
        let wifi = if wifi.is_empty() { "—" } else { wifi.as_str() };
        self.factory.summary_label.set_text(&format!("版本 {version}  ·  WiFi {wifi}"));
    }

    /// 追加产测日志。
    fn factory_log(&self, message: &str) {
        crate::ui::text::append_colored(&self.factory.log, "MON", message, self.dark_theme.get());
        self.factory.log.scroll_lastline();
    }

    /// 关窗时取消并回收产测 worker。
    pub(super) fn shutdown_factory(&self) {
        self.factory_controller.borrow_mut().stop();
    }
}
