/* ========================== 双升级动作框架卡 ==========================
 * 职责：接 XModem 第二路串口、六故障和 US673 OTA 文件/进度/取消。
 *
 * 来源（入口 6）          关键链路（本模块）                    去向（出口 4）
 * ① 打开/关闭 XModem ─► open/close ─► 第二路串口 worker ─► 自动接收
 * ② 六故障按钮 ─► trigger_fault ─► XmodemSession ─► ACK/NACK/CAN/PID
 * ③ logs 目录 ─► open_in_explorer ─► Windows 资源管理器
 * ④ 选择固件 ─► FileDialog ─► ota_file ─► 文件名校验
 * ⑤ 开始/取消 OTA ─► start/cancel ─► CIAS worker ─► 进度与完成事件
 * ⑥ 定时/关窗 ─► sync buttons/shutdown ─► 按钮快照/释放线程 ─► 一致状态
 * ================================================================== */

use super::*;
use crate::xmodem::XmodemFault;
use std::path::PathBuf;

impl App {
    /// 设置 XModem 与 US673 初始按钮状态。
    pub(super) fn initialize_upgrades(&self) {
        self.sync_xmodem_buttons();
        self.upgrade.cancel_btn.set_enabled(false);
    }

    /// 打开或关闭第二路串口；打开即自动进入接收。
    pub(super) fn toggle_xmodem_port(&self) {
        if self.xmodem_controller.is_open() {
            self.close_xmodem_port();
            return;
        }
        let port = win32::control_text(&self.xmodem.port.handle).trim().to_string();
        if port.is_empty() {
            self.xmodem_log("!! 未选择端口", "E");
            return;
        }
        let baud = win32::control_text(&self.xmodem.baud_combo.handle)
            .trim().parse().unwrap_or(115200);
        match self.xmodem_controller.open(&port, baud, self.paths.logs_dir()) {
            Ok(()) => {
                self.xmodem.open_btn.set_text("关闭串口");
                self.xmodem.port_state_label.set_text(&format!("已打开 {port} @ {baud}"));
                self.xmodem_log(&format!("=== 已打开 {port} @ {baud}, 自动进入接收 ==="), "MON");
            }
            Err(error) => self.xmodem_log(&format!("!! 打开 {port} 失败: {error}"), "E"),
        }
        self.sync_xmodem_buttons();
    }

    /// 停止接收并关闭第二路串口。
    pub(super) fn close_xmodem_port(&self) {
        self.xmodem_controller.stop();
        self.xmodem.open_btn.set_text("打开串口");
        self.xmodem.port_state_label.set_text("未打开");
        self.sync_xmodem_buttons();
    }

    /// 打开 exe 旁 logs 目录。
    pub(super) fn open_logs_directory(&self) {
        let path = self.paths.logs_dir();
        if let Err(error) = std::fs::create_dir_all(&path).and_then(|_| win32::open_in_explorer(&path)) {
            self.xmodem_log(&format!("!! 打开目录失败: {error}"), "E");
        }
    }

    /// 触发双 CAN 中止。
    pub(super) fn xmodem_fault_can(&self) {
        self.trigger_xmodem_fault(XmodemFault::CanAbort);
    }

    /// 切换持续丢数据 ACK。
    pub(super) fn xmodem_fault_drop_ack(&self) {
        self.trigger_xmodem_fault(XmodemFault::DropAck);
    }

    /// 模拟 MCU 重启和 PID 干扰。
    pub(super) fn xmodem_fault_pid(&self) {
        self.trigger_xmodem_fault(XmodemFault::RebootPid);
    }

    /// 下一个 EOT 先回 NACK。
    pub(super) fn xmodem_fault_eot_nack(&self) {
        self.trigger_xmodem_fault(XmodemFault::EotFirstNack);
    }

    /// 切换持续丢 EOT ACK。
    pub(super) fn xmodem_fault_eot_no_ack(&self) {
        self.trigger_xmodem_fault(XmodemFault::EotNoAck);
    }

    /// 下一包回 NACK。
    pub(super) fn xmodem_fault_next_nack(&self) {
        self.trigger_xmodem_fault(XmodemFault::NextPacketNack);
    }

    /// 故障入口统一检查控制器是否接受，然后刷新按钮文案。
    fn trigger_xmodem_fault(&self, fault: XmodemFault) {
        if !self.xmodem_controller.trigger_fault(fault) {
            self.xmodem_log("!! 进入 XMODEM 数据阶段后才能模拟异常", "W");
        }
        self.sync_xmodem_buttons();
    }

    /// 按 worker 快照同步六个故障按钮与停止按钮。
    pub(super) fn sync_xmodem_buttons(&self) {
        let state = self.xmodem_controller.button_state();
        if self.xmodem_controller.snapshot().completed() {
            self.xmodem.port_state_label.set_text("已完成 · 串口未关闭");
        }
        self.xmodem.stop_btn.set_enabled(state.stop_enabled);
        self.xmodem.fault_can_btn.set_enabled(state.faults_enabled);
        self.xmodem.fault_drop_ack_btn.set_enabled(state.faults_enabled);
        self.xmodem.fault_pid_reboot_btn.set_enabled(state.faults_enabled);
        self.xmodem.fault_eot_nack_btn.set_enabled(state.faults_enabled);
        self.xmodem.fault_eot_no_ack_btn.set_enabled(state.faults_enabled);
        self.xmodem.fault_nack_once_btn.set_enabled(state.faults_enabled);
        self.xmodem.fault_drop_ack_btn.set_text(if state.drop_ack_active { "恢复 ACK" } else { "丢 ACK 至超时" });
        self.xmodem.fault_eot_no_ack_btn.set_text(if state.eot_no_ack_active { "恢复 EOT ACK" } else { "EOT 不 ACK" });
    }

    /// 选择 US673 OTA 文件，仅记录路径，开始升级时再检查内容。
    pub(super) fn choose_ota_file(&self) {
        if !self.firmware_dialog.run(Some(&self.window)) {
            return;
        }
        let Ok(path) = self.firmware_dialog.get_selected_item() else {
            return;
        };
        let path = PathBuf::from(path);
        let name = path.file_name().unwrap_or_default().to_string_lossy().to_string();
        self.upgrade.file_name_label.set_text(&name);
        *self.ota_file.borrow_mut() = Some(path);
    }

    /// 开始 US673 升级，检查任务互斥、连接和文件。
    pub(super) fn start_ota(&self) {
        if self.ota_controller.borrow().is_running() {
            return;
        }
        if self.build.borrow().is_running() || self.factory_controller.borrow().is_running() {
            self.upgrade.status_label.set_text("!! 编译/烧录或产测进行中, 请稍候");
            return;
        }
        if !self.serial.borrow().query().connected {
            self.upgrade.status_label.set_text("!! 未连接, 无法升级 US673");
            return;
        }
        let path = self.ota_file.borrow().clone();
        let Some(path) = path else {
            self.upgrade.status_label.set_text("!! 请先选择 US673 固件 (*_ota.bin)");
            return;
        };
        self.stop_loop_send();
        match self.ota_controller.borrow_mut().start(&path) {
            Ok(()) => {
                self.upgrade.progress.set_pos(0);
                self.upgrade.start_btn.set_enabled(false);
                self.upgrade.cancel_btn.set_enabled(true);
                self.set_tool_buttons(false);
            }
            Err(error) => self.upgrade.status_label.set_text(&format!("!! {error}")),
        }
    }

    /// 请求取消升级，取消后仍由 worker 退出桥接并恢复文本模式。
    pub(super) fn cancel_ota(&self) {
        self.ota_controller.borrow().cancel();
        self.upgrade.status_label.set_text("=== 请求取消 US673 升级 ===");
    }

    /// 关窗时关闭两路升级任务并恢复串口文本模式。
    pub(super) fn shutdown_upgrades(&self) {
        self.ota_controller.borrow_mut().shutdown();
        self.xmodem_controller.shutdown();
    }

    /// 追加 XModem 日志。
    fn xmodem_log(&self, message: &str, level: &str) {
        crate::ui::text::append_colored(&self.xmodem.log, level, message, self.dark_theme.get());
        self.xmodem.log.scroll_lastline();
    }
}
