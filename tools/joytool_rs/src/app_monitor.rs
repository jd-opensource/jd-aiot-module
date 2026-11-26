/* ========================== 监视页动作框架卡 ==========================
 * 职责：把监视页控件事件接到命令、日志、文件与串口动作。
 *
 * 来源（入口 8）          关键链路（本模块）                    去向（出口 5）
 * ① 发送面板开关 ─► toggle_send_panel ─[循环已停]─► set_send_panel_visible ─► 右侧布局
 * ② 命令表/编辑器 ─► load/apply/update ─► CommandBook ─► ListView / commands.json
 * ③ 过滤/搜索 ─► apply_log_filter/search_next ─► LogBuffer ─► RichTextBox
 * ④ 暂停/清屏 ─► set_paused/clear ─► LogBuffer ─► 日志控件
 * ⑤ 打开日志 ─► 文件对话框 + 后台逐行读取 ─► UiEvent::Log ─► 日志模型
 * ⑥ 连接/发送/循环 ─► app_serial 方法 ─► SerialController ─► COM 口
 * ⑦ 编译烧录 ─► run_tool ─► PowerShell worker ─► 事件与状态栏
 * ⑧ 定时器 ─► process_monitor_timers ─[搜索已停 200ms]─► apply_log_filter / flush_log_render
 *
 * 日志合批：push_log_lines 只把行交给模型，flush_log_render 按 30ms 间隔统一绘制
 * ================================================================== */

use super::*;
use crate::commands::CommandRow;
use crate::log::LogLine;
use native_windows_gui::Clipboard;
use std::fs::File;
use std::io::{BufRead, BufReader};
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, RwLock};
use std::thread;
use std::time::{Duration, Instant};
use winapi::um::commctrl::{
    CDDS_ITEMPREPAINT, CDDS_PREPAINT, CDDS_SUBITEM, CDRF_NEWFONT, CDRF_NOTIFYITEMDRAW,
    LVIS_SELECTED, LVM_GETITEMSTATE, NMLVCUSTOMDRAW, NM_CUSTOMDRAW,
};
use winapi::um::winuser::{NMHDR, WM_NOTIFY};

const SEARCH_DEBOUNCE: Duration = Duration::from_millis(200);
const LOG_RENDER_INTERVAL: Duration = Duration::from_millis(30); // 日志绘制间隔，与参照实现的 30ms 渲染节拍一致。
const LOG_RENDER_MAX_LINES: usize = 1_000; // 单次最多画多少行；一次插入过多非 ASCII 行时 RichEdit 会明显变慢。

/// 命令表自绘颜色：正文、行底色、选中底色、选中文字，均为 COLORREF。
static COMMAND_TABLE_COLORS: RwLock<[u32; 4]> = RwLock::new([0; 4]);

/// 监视页运行数据；控件只读快照，后台句柄在关窗时统一释放。
pub(super) struct MonitorRuntime {
    selected_command: Option<usize>,
    pub(super) search_changed: Option<Instant>, // 最后输入时间；防抖到期前主窗口保留节拍。
    pub(super) pending_first: Option<u64>, // 已进模型但尚未画到控件的首批日志绝对序号。
    pending_removed: u32, // 尚未画到控件的淘汰前缀长度，单位为 RichEdit UTF-16 码元。
    last_render: Option<Instant>, // 上次绘制日志的时间，用于限制重绘频率。
    pub rx_count: u64,
    pub loop_running: Arc<AtomicBool>,
    pub loop_thread: Option<thread::JoinHandle<()>>,
    pub tool_reconnect: bool,
    status_updated: Option<Instant>,
    status_text: String,
    log_hint: bool,
}

impl Default for MonitorRuntime {
    fn default() -> Self {
        Self {
            selected_command: None,
            search_changed: None,
            pending_first: None,
            pending_removed: 0,
            last_render: None,
            rx_count: 0,
            loop_running: Arc::new(AtomicBool::new(false)),
            loop_thread: None,
            tool_reconnect: false,
            status_updated: None,
            status_text: String::new(),
            log_hint: true,
        }
    }
}

impl App {
    /// 读取命令文件并初始化日志与工程目录。
    pub(super) fn initialize_monitor(&self) {
        match self.paths.ensure_commands().and_then(|path| CommandBook::load(&path)) {
            Ok(book) => *self.commands_write() = book,
            Err(error) => self.push_monitor_log("MON", format!("!! 读取命令失败: {error}")),
        }
        self.monitor.project_dir_input.set_text(&self.default_project_root());
        self.render_monitor_log();
        self.refresh_command_table();
        self.resize_command_table();
        self.sync_response_specs();
    }

    /// 把当前命令解码表同步给串口文件写线程。
    fn sync_response_specs(&self) {
        let specs = self.commands_read().response_specs();
        self.serial.borrow().set_response_specs(specs);
    }

    /// 切换右侧发送面板，循环运行时禁止隐藏停止入口。
    pub(super) fn toggle_send_panel(&self) {
        let visible = !self.state.borrow().send_panel_visible;
        if !visible && self.monitor_runtime.borrow().loop_running.load(Ordering::Relaxed) {
            self.push_monitor_log("MON", "!! 循环发送中，请先停止循环".into());
            return;
        }
        self.state.borrow_mut().send_panel_visible = visible;
        self.monitor.set_send_panel_visible(visible);
        self.apply_command_table_theme(); // 面板重新显示时再套一次主题，避免隐藏期间丢失深色外观。
        self.resize_command_table(); // 显示后列表才有真实宽度，数据列此时才能拉满。
        self.enforce_sidebar_fit();
    }

    /// 重建命令表全部行，只在加载、增删和导入时调用；回包表由启动和保存成功时单独同步。
    pub(super) fn refresh_command_table(&self) {
        let table = &self.monitor.command_table;
        table.set_redraw(false);
        table.clear();
        let count = self.commands_read().rows().len(); // 通知可能同步回调，不能持有命令表锁操作窗口。
        for index in 0..count
        {
            let cells = self.commands_read().row(index).map(command_view); // 只复制本行显示文字。
            if let Some(cells) = cells // 行仍存在时才插入控件。
            {
                table.insert_items_row(None, &cells);
            }
        }
        table.set_redraw(true);
    }

    /// 按列表实际宽度把数据列拉满，固定列按 DPI 缩放，避免右侧留大片空白。
    pub(super) fn resize_command_table(&self) {
        let (width, _) = self.monitor.command_table.size(); // 列表客户区宽度，不含外部面板边距。
        let scale = crate::ui::kit::scale();
        let fixed = ((44 + 44 + 120 + 56) as f32 * scale) as i32; // 循环/HEX/备注/延时四列。
        let data = (width as i32 - fixed - 8).max((240.0 * scale) as i32); // 留出滚动条和边框。
        self.monitor.command_table.set_column_width(2, data as isize);
    }

    /// 给命令表和表头套当前主题；显示发送面板和切换主题时都要重新调用。
    pub(super) fn apply_command_table_theme(&self) {
        let palette = crate::theme::resolve_palette(self.settings.borrow().theme());
        let color = |rgb: crate::theme::Rgb| u32::from_le_bytes([rgb.r, rgb.g, rgb.b, 0]);
        *COMMAND_TABLE_COLORS.write().unwrap_or_else(|error| error.into_inner()) = [
            color(palette.text),
            color(palette.card),
            color(palette.select),
            color(palette.text),
        ];
        win32::set_list_theme(&self.monitor.command_table.handle, palette.mode.is_dark());
        self.monitor.command_table.set_background_color(palette.card.r, palette.card.g, palette.card.b);
        self.monitor.command_table.set_text_color(palette.text.r, palette.text.g, palette.text.b);
    }

    /// 命令表行自绘：不依赖系统视觉样式，保证任何主题下都是深底浅字。
    pub(super) fn register_command_table_draw(&self) {
        let table = self.monitor.command_table.handle.hwnd().unwrap(); // 只处理这张列表的通知。
        let handler = nwg::bind_raw_event_handler(&self.monitor.send_panel.handle, 0x10081, move |_, msg, _, l|
        {
            if msg != WM_NOTIFY // 其它消息继续交给 NWG。
            {
                return None;
            }
            let header = unsafe { &*(l as *const NMHDR) };
            if header.hwndFrom != table || header.code != NM_CUSTOMDRAW // 只接管命令表的自绘阶段。
            {
                return None;
            }
            let draw = unsafe { &mut *(l as *mut NMLVCUSTOMDRAW) };
            let stage = draw.nmcd.dwDrawStage;
            if stage == CDDS_PREPAINT // 先声明后续要逐行自绘。
            {
                return Some(CDRF_NOTIFYITEMDRAW as isize);
            }
            if stage == CDDS_ITEMPREPAINT || stage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM) // 行或单元格绘制前改颜色。
            {
                let colors = *COMMAND_TABLE_COLORS.read().unwrap_or_else(|error| error.into_inner());
                // 自绘通知里的 uItemState 在部分系统上恒为 CDIS_SELECTED，直接查列表真实选中状态。
                let state = unsafe { winapi::um::winuser::SendMessageW(table, LVM_GETITEMSTATE.into(), draw.nmcd.dwItemSpec, LVIS_SELECTED as isize) };
                let selected = state & LVIS_SELECTED as isize != 0;
                draw.clrText = if selected { colors[3] } else { colors[0] };
                draw.clrTextBk = if selected { colors[2] } else { colors[1] };
                return Some(CDRF_NEWFONT as isize);
            }
            None
        }).expect("绑定命令表自绘失败");
        *self.command_table_handler.borrow_mut() = Some(handler);
    }

    /// 选中命令行前先把上一行编辑内容写回模型。
    pub(super) fn select_command(&self, data: &nwg::EventData) {
        let (row, _, selected) = data.on_list_view_item_changed(); // 列表写文字也会发 ITEMCHANGED。
        if !selected || self.monitor_runtime.borrow().selected_command == Some(row) // 只响应选中新行，忽略取消与同一行重入。
        {
            return;
        }
        self.apply_command_edit();
        self.load_command_editor(row);
    }

    /// 把选中行载入编辑控件。
    fn load_command_editor(&self, index: usize) {
        let Some(row) = self.commands_read().row(index).cloned() else {
            return;
        };
        self.monitor_runtime.borrow_mut().selected_command = None; // 填充期间的文本通知不是用户编辑。
        set_check(&self.monitor.edit_loop_check, row.loop_enabled);
        set_check(&self.monitor.edit_hex_check, row.hex);
        self.monitor.edit_data_input.set_text(&row.data);
        self.monitor.edit_note_input.set_text(&row.label);
        self.monitor.edit_delay_input.set_text(&row.delay_ms.to_string());
        self.monitor_runtime.borrow_mut().selected_command = Some(index);
        self.monitor.command_table.select_item(index, true);
    }

    /// 将编辑区写回当前行，保留 fmt 与未知扩展字段。
    pub(super) fn apply_command_edit(&self) {
        let index = self.monitor_runtime.borrow().selected_command;
        let Some(index) = index else {
            return;
        };
        let Some(mut row) = self.commands_read().row(index).cloned() else {
            return;
        };
        row.loop_enabled = is_checked(&self.monitor.edit_loop_check);
        row.hex = is_checked(&self.monitor.edit_hex_check);
        row.data = self.monitor.edit_data_input.text().trim().to_string();
        row.label = self.monitor.edit_note_input.text();
        row.delay_ms = parse_delay_ms(&self.monitor.edit_delay_input.text());
        self.commands_write().update_row(index, row);
        self.refresh_command_row(index);
    }

    /// 刷新一行五列，避免编辑时重建整张表；不重建回包表。
    fn refresh_command_row(&self, index: usize) {
        let Some(row) = self.commands_read().row(index).cloned() else {
            return;
        };
        for (column, text) in command_view(&row).into_iter().enumerate() {
            self.monitor.command_table.update_item(index, nwg::InsertListViewItem {
                index: Some(index as i32),
                column_index: column as i32,
                text: Some(text),
            });
        }
    }

    /// 点击循环或 HEX 列直接切换布尔值。
    pub(super) fn click_command_cell(&self, data: &nwg::EventData) {
        let (row, column) = data.on_list_view_item_index();
        let field = match column {
            0 => "loop",
            1 => "hex",
            _ => return,
        };
        if self.commands_write().toggle_field(row, field) {
            self.refresh_command_row(row);
            self.load_command_editor(row);
        }
    }

    /// 添加一条空命令并立即进入编辑。
    pub(super) fn add_command(&self) {
        self.apply_command_edit();
        let index = self.commands_write().add_row();
        self.refresh_command_table();
        self.load_command_editor(index);
    }

    /// 删除当前命令，未选中时给出提示。
    pub(super) fn delete_command(&self) {
        let index = self.monitor_runtime.borrow().selected_command;
        let Some(index) = index else {
            self.push_monitor_log("MON", "!! 未选中要删除的命令行".into());
            return;
        };
        self.commands_write().delete_row(index);
        self.monitor_runtime.borrow_mut().selected_command = None;
        self.clear_command_editor();
        self.refresh_command_table();
    }

    /// 清空编辑区，不影响命令模型。
    fn clear_command_editor(&self) {
        self.monitor.edit_data_input.set_text("");
        self.monitor.edit_note_input.set_text("");
        self.monitor.edit_delay_input.set_text("1000");
        set_check(&self.monitor.edit_loop_check, false);
        set_check(&self.monitor.edit_hex_check, true);
    }

    /// 保存命令到 exe 旁 commands.json；保存成功后重建回包表。
    pub(super) fn save_commands(&self) {
        self.apply_command_edit();
        let count = self.commands_read().rows().len();
        match self.commands_read().save(&self.paths.commands_path()) {
            Ok(()) =>
            {
                self.sync_response_specs(); // 保存成功后才重建回包表，和 Python 的 _save_commands 一致。
                self.push_monitor_log("MON", format!("命令已保存 ({count} 条) -> commands.json"));
            }
            Err(error) => self.push_monitor_log("MON", format!("!! 保存命令失败: {error}")),
        }
    }

    /// 从 sscom ini 追加命令，保存仍需用户点保存。
    pub(super) fn import_ini(&self) {
        if !self.ini_dialog.run(Some(&self.window)) {
            return;
        }
        let Ok(path) = self.ini_dialog.get_selected_item() else {
            return;
        };
        let imported = self.commands_write().import_ini(PathBuf::from(path).as_path()); // 刷新列表前释放写锁，回调要读取命令行。
        match imported
        {
            Ok(count) => {
                if count > 0 // Python 只在真正新增命令时重建表格，0 条时保留当前选中行。
                {
                    self.refresh_command_table();
                }
                self.push_monitor_log("MON", format!("从 ini 导入 {count} 条命令 (记得点'保存')"));
            }
            Err(error) => self.push_monitor_log("MON", format!("!! 导入 ini 失败: {error}")),
        }
    }

    /// 发送自由输入区的文本或 HEX。
    pub(super) fn send_free_text(&self) {
        let data = self.monitor.free_send_input.text();
        let hex = is_checked(&self.monitor.free_hex_check);
        let crlf = is_checked(&self.monitor.free_crlf_check);
        self.send_serial_text(data, hex, crlf);
    }

    /// 发送当前命令行，先写回编辑内容。
    pub(super) fn send_selected_command(&self) {
        self.apply_command_edit();
        let index = self.monitor_runtime.borrow().selected_command;
        let Some(row) = index.and_then(|index| self.commands_read().row(index).cloned()) else {
            self.push_monitor_log("MON", "!! 未选中要发送的命令行".into());
            return;
        };
        self.send_serial_text(row.data, row.hex, false);
    }

    /// 数字键 1..9 设置选中文本高亮槽，0 清空全部高亮。
    pub(super) fn log_highlight_key(&self, data: &nwg::EventData) {
        let slot = match data.on_key() // 主键区和数字小键盘使用不同的虚拟键值。
        {
            key @ 0x30..=0x39 => key - 0x30,
            key @ 0x60..=0x69 => key - 0x60,
            _ => return,
        };
        if slot == 0 // 数字零清除所有槽，其余数字只更新指定颜色。
        {
            self.log_model.borrow_mut().clear_highlights();
        }
        else
        {
            let selected = crate::ui::text::selected_text(&self.monitor.log); // 保留跨行和中文选区。
            self.log_model.borrow_mut().set_highlight(slot as usize - 1, &selected);
        }
        self.render_monitor_log();
    }

    /// 搜索输入只记录时间，200ms 后统一重过滤。
    pub(super) fn mark_search_changed(&self) {
        self.monitor_runtime.borrow_mut().search_changed = Some(Instant::now());
        self.ensure_ticker();
    }

    /// 定时处理搜索防抖与状态栏，空操作时不格式化字符串。
    pub(super) fn process_monitor_timers(&self) {
        let changed = self.monitor_runtime.borrow().search_changed;
        if changed.is_some_and(|time| time.elapsed() >= SEARCH_DEBOUNCE) {
            self.monitor_runtime.borrow_mut().search_changed = None;
            self.apply_log_filter();
        }
        self.flush_log_render(); // 到刷新间隔就把攒下的日志补画出来，日志停流时也能收尾。
        if self.xmodem_controller.is_open() // 普通串口监视不重写七个闲置的 MCU 按钮。
        {
            self.sync_xmodem_buttons();
        }
        self.poll_cloud();
        self.update_status_metrics(false);
    }

    /// 更新连接、队列和内存；final_sample 在节拍停止前强制刷新，防止残留中间计数。
    pub(super) fn update_status_metrics(&self, final_sample: bool) {
        if self.state.borrow().top_page == TopPage::Cloud {
            return;
        }
        let now = Instant::now();
        if !final_sample && self.monitor_runtime.borrow().status_updated.is_some_and(|time| {
            now.duration_since(time) < Duration::from_millis(500)
        }) {
            return;
        }
        self.monitor_runtime.borrow_mut().status_updated = Some(now);
        let status = self.serial.borrow().query();
        let model = self.log_model.borrow();
        let connection = if status.connected {
            format!("● 已连接 {}@{}", status.port, status.baud)
        }
        else if status.active {
            format!("◐ 等待 {} 重连…", status.port)
        }
        else {
            "未连接".into()
        };
        let paused = if model.is_paused() { " · ⏸ 已暂停" } else { "" };
        let evicted = model.evicted();
        let evicted_text = if evicted > 0 { format!(" · 淘汰 {evicted}") } else { String::new() };
        let counters = format!(
            "↓ {} 行 · 记录 {} · 显示 {}{}{}",
            self.monitor_runtime.borrow().rx_count,
            model.total(),
            model.visible_count(),
            paused,
            evicted_text,
        );
        let memory = self.memory_status_text();
        let file = Self::log_file_status_text(status.log_path.as_deref());
        let queue = format!("队列 {} · 丢弃 {}", self.events.pending(), self.events.dropped_logs());
        let text = [connection, counters, file, queue, memory]
            .into_iter().filter(|part| !part.is_empty()).collect::<Vec<_>>().join("   ");
        if self.monitor_runtime.borrow().status_text != text {
            self.status.set_text(&text);
            self.monitor_runtime.borrow_mut().status_text = text;
        }
    }

    /// 返回进程私有内存和日志估算，进程读取失败时仍给日志估算。
    fn memory_status_text(&self) -> String {
        let log_kib = self.log_model.borrow().estimated_bytes() / 1024;
        match win32::process_memory() {
            Ok(usage) => format!(
                "工作集 {:.1}MiB · 私有 {:.1}MiB · 日志 {}KiB",
                usage.working_set as f64 / 1048576.0,
                usage.private_bytes as f64 / 1048576.0,
                log_kib,
            ),
            Err(_) => format!("日志 {}KiB", log_kib),
        }
    }

    /// path 为最近一次会话文件；返回文件名与大小，从未记录时返回空串。
    fn log_file_status_text(path: Option<&std::path::Path>) -> String
    {
        let Some(path) = path else {
            return String::new();
        };
        let size = std::fs::metadata(path).map(|meta| meta.len()).unwrap_or(0);
        let name = path.file_name().unwrap_or_default().to_string_lossy();
        format!("▤ {name} ({:.0}KB)", size as f64 / 1024.0) // 与参照的零位小数格式一致，不向下截断。
    }

    /// 应用等级、搜索和仅匹配条件并刷新日志。
    pub(super) fn apply_log_filter(&self) {
        let allowed = self.selected_levels();
        let search = self.monitor.search_input.text();
        let only = is_checked(&self.monitor.only_match_check);
        self.log_model.borrow_mut().set_filter(allowed, search, only);
        self.render_monitor_log();
        self.update_match_label(None);
    }

    /// 收集六个等级复选框，V 默认关闭由控件初始值决定。
    fn selected_levels(&self) -> std::collections::BTreeSet<String> {
        let checks = [
            ("V", &self.monitor.level_v_check),
            ("D", &self.monitor.level_d_check),
            ("I", &self.monitor.level_i_check),
            ("W", &self.monitor.level_w_check),
            ("E", &self.monitor.level_e_check),
            ("RAW", &self.monitor.level_raw_check),
        ];
        checks.into_iter().filter(|(_, check)| is_checked(check))
            .map(|(level, _)| level.to_string()).collect()
    }

    /// 跳到上一个搜索匹配。
    pub(super) fn search_previous(&self) {
        self.search_log(-1);
    }

    /// 跳到下一个搜索匹配。
    pub(super) fn search_next_log(&self) {
        self.search_log(1);
    }

    /// 上/下搜索匹配并关闭自动滚动。
    pub(super) fn search_log(&self, direction: i32) {
        let found = self.log_model.borrow_mut().search_next(direction);
        let Some(found) = found else {
            self.monitor.match_count_label.set_text("0/0");
            return;
        };
        set_check(&self.monitor.autoscroll_check, false);
        self.render_monitor_log();
        if let Some(range) = self.log_model.borrow().line_range(found.line_index) // 导航只移动视口，不替换用户的文字选择。
        {
            crate::ui::text::reveal_range(&self.monitor.log, range);
        }
        self.update_match_label(Some(found.position));
    }

    /// 更新匹配计数，position 为 None 时显示当前位置或 0。
    fn update_match_label(&self, position: Option<usize>) {
        let model = self.log_model.borrow();
        let current = position.unwrap_or(0);
        self.monitor.match_count_label.set_text(&format!("{current}/{}", model.match_count()));
    }

    /// 切换自动滚动；开启时立即回到底部，关闭时不再跟随新行。
    pub(super) fn toggle_autoscroll(&self) {
        if is_checked(&self.monitor.autoscroll_check) {
            self.monitor.log.scroll_lastline();
        }
    }

    /// 暂停或继续；继续时一次性补入暂停期间日志。
    pub(super) fn toggle_pause(&self) {
        let paused = !self.log_model.borrow().is_paused();
        self.log_model.borrow_mut().set_paused(paused);
        self.monitor.pause_button.set_text(if paused { "继续" } else { "暂停" });
        if !paused {
            self.render_monitor_log();
        }
    }

    /// 清空显示模型和控件，不碰串口日志文件与接收总数。
    pub(super) fn clear_log(&self) {
        self.log_model.borrow_mut().clear();
        self.monitor_runtime.borrow_mut().log_hint = true;
        self.render_monitor_log();
        self.monitor.match_count_label.set_text("0/0");
    }

    /// 多选日志文件后逐行后台读取，避免一次性把大文件读进内存。
    pub(super) fn open_log_files(&self) {
        if !self.log_dialog.run(Some(&self.window)) {
            return;
        }
        let Ok(paths) = self.log_dialog.get_selected_items() else {
            return;
        };
        let sender = self.events.sender();
        thread::spawn(move || load_log_files(paths, sender));
    }

    /// 把最近一次会话路径复制到剪贴板；无参数，无返回值。
    pub(super) fn copy_log_path(&self) {
        let path = self.serial.borrow().query().log_path; // 停止写入不清上次路径；从未记录才提示无路径。
        let Some(path) = path else {
            self.status.set_text("!! 当前未在记录日志");
            return;
        };
        let text = path.to_string_lossy().to_string();
        Clipboard::set_data_text(&self.window, &text);
        self.status.set_text(&format!("已复制日志路径: {text}"));
    }

    /// 选择 ESP-IDF 工程根目录。
    pub(super) fn choose_project_directory(&self) {
        if !self.project_dialog.run(Some(&self.window)) {
            return;
        }
        if let Ok(path) = self.project_dialog.get_selected_item() {
            self.monitor.project_dir_input.set_text(&PathBuf::from(path).to_string_lossy());
        }
    }

    /// 显示 level/text 对应的本地操作提示，并交由正在记录的会话写入；不计作设备行。
    pub(super) fn push_monitor_log(&self, level: &'static str, text: String)
    {
        self.push_log_lines(std::iter::once((level, text)), true);
    }

    /// 显示当前过滤结果或空提示，保留自动滚动设置。
    pub(super) fn render_monitor_log(&self)
    {
        {
            let mut runtime = self.monitor_runtime.borrow_mut(); // 全量重绘已覆盖全部待绘制区间。
            runtime.pending_first = None;
            runtime.pending_removed = 0;
            runtime.last_render = Some(Instant::now());
        }
        if self.monitor_runtime.borrow().log_hint // 尚无日志时显示提示，不写入日志模型。
        {
            let hint = "尚未连接设备 · 连接后这里显示串口日志"; // 空日志提示不写入模型或日志文件。
            self.monitor.log.set_text(hint);
            crate::ui::text::color_range(&self.monitor.log, 0..crate::ui::text::utf16_len(hint), crate::ui::text::palette_color("RAW"));
        }
        else
        {
            self.log_model.borrow().render(&self.monitor.log, None, 0, usize::MAX, is_checked(&self.monitor.autoscroll_check));
        }
    }

    /// 把待绘制日志画到控件；到刷新间隔或积压过多时画一批，剩余行留给下一次节拍。
    fn flush_log_render(&self)
    {
        let mut runtime = self.monitor_runtime.borrow_mut(); // 待绘制区间与上次绘制时间都在这里。
        let Some(first) = runtime.pending_first else
        {
            return;
        };
        let model = self.log_model.borrow();
        let backlog = (model.evicted() + model.total() as u64).saturating_sub(first) as usize; // 还没画到控件的行数。
        let due = runtime.last_render.is_none_or(|time| time.elapsed() >= LOG_RENDER_INTERVAL); // 是否已到刷新间隔。
        if !due && backlog < LOG_RENDER_MAX_LINES // 未到间隔且积压不多，继续攒着，避免每行日志都重绘。
        {
            return;
        }
        let removed = runtime.pending_removed; // 本次要一并删除的已淘汰可见前缀。
        runtime.pending_removed = 0;
        runtime.pending_first = None;
        runtime.last_render = Some(Instant::now());
        drop(runtime);
        let painted = model.render(
            &self.monitor.log,
            Some(first),
            removed,
            LOG_RENDER_MAX_LINES,
            is_checked(&self.monitor.autoscroll_check),
        );
        let tail = model.evicted() + model.total() as u64; // 模型当前末端，用来判断是否还有剩余行。
        drop(model);
        if painted < tail // 本次只画了一部分，下一拍从 painted 继续。
        {
            self.monitor_runtime.borrow_mut().pending_first = Some(painted);
        }
    }

    /// 追加同来源的 lines（等级和正文）；record 为本批是否还需写文件，绘制频率由 flush_log_render 控制。
    pub(super) fn push_log_lines(&self, lines: impl Iterator<Item = (&'static str, String)>, record: bool)
    {
        let mut model = self.log_model.borrow_mut(); // 单次消费的有界模型。
        let first = model.evicted() + model.total() as u64; // 批前已有日志末端的绝对序号。
        let mut removed = 0u32; // 本批淘汰的可见 UTF-16 码元总数。
        let mut count = 0; // 本批实际收到的行数。
        let recording = record && self.serial.borrow().query().active; // 只为未记录的工具提示查询会话；设备洪峰不复制正文。
        let mut to_file = Vec::new(); // 只在监视开启且本批要写文件时分配。
        for (level, text) in lines
        {
            if recording // UI 保留原文，副本交给现有串口线程写文件。
            {
                to_file.push(text.clone());
            }
            let line = LogLine { level, text }; // 模型始终保留原等级与正文。
            count += u64::from(line.level != "MON"); // 连接等工具提示不属于收到的设备行。
            removed = removed.saturating_add(model.push(line));
        }
        if !to_file.is_empty() // 暂停显示也要入写盘队列；不能把入队失败提示再次送去写文件。
        {
            if let Err((missed, error)) = self.serial.borrow().record_monitor(to_file) // 只有这次未入队的提示计为缺行。
            {
                let text = format!("!! {missed} 条工具提示未写入串口日志：{error}"); // 告知文件缺口，不阻塞界面。
                removed = removed.saturating_add(model.push(LogLine { level: "MON", text }));
            }
        }
        let mut runtime = self.monitor_runtime.borrow_mut(); // 更新页面统计和空提示。
        runtime.rx_count += count;
        if model.is_paused() // 暂停期间只更新模型，恢复时统一重绘。
        {
            runtime.log_hint = model.total() == 0;
            runtime.pending_first = None; // 暂停期间不再补画，避免把暂停后收到的行显示出来。
            runtime.pending_removed = 0;
            return;
        }
        if runtime.log_hint // 第一批到达时移除界面提示，它不是一行日志。
        {
            self.monitor.log.clear();
            runtime.log_hint = false;
        }
        runtime.pending_first.get_or_insert(first); // 连续多批只保留最早的未绘制起点。
        runtime.pending_removed = runtime.pending_removed.saturating_add(removed);
        drop(runtime);
        drop(model);
        self.flush_log_render();
        self.adjust_timer_interval(); // 本批被攒下时靠节拍补画，按钮等非事件路径也能收尾。
    }

    /// 启动或停止命令表循环发送。
    pub(super) fn toggle_loop(&self) {
        self.toggle_loop_send();
    }

    /// 启动编译。
    pub(super) fn run_build(&self) {
        self.run_tool("build");
    }

    /// 启动烧录。
    pub(super) fn run_flash(&self) {
        self.run_tool("flash");
    }

    /// 启动编译并烧录。
    pub(super) fn run_build_flash(&self) {
        self.run_tool("buildflash");
    }
}

/// 生成一行的五列显示文本。
fn command_view(row: &CommandRow) -> [String; 5] {
    [
        if row.loop_enabled { "✓".into() } else { String::new() },
        if row.hex { "✓".into() } else { String::new() },
        row.data.clone(),
        row.label.clone(),
        row.delay_ms.to_string(),
    ]
}

/// 读取复选框是否选中。
pub(crate) fn is_checked(control: &nwg::CheckBox) -> bool {
    control.check_state() == nwg::CheckBoxState::Checked
}

/// 设置复选框选中状态。
fn set_check(control: &nwg::CheckBox, checked: bool) {
    control.set_check_state(if checked {
        nwg::CheckBoxState::Checked
    }
    else {
        nwg::CheckBoxState::Unchecked
    });
}

/// 后台逐行读取多个日志文件，文件不存在或读取失败也回报到监视区。
fn load_log_files(
    paths: Vec<std::ffi::OsString>,
    sender: crossbeam_channel::Sender<UiEvent>,
) {
    for path in paths {
        let path = PathBuf::from(path);
        match File::open(&path) {
            Ok(file) => read_log_file(path, BufReader::new(file), &sender),
            Err(error) => report_file_result(&sender, format!("!! 打开日志失败 {}: {error}", path.display())),
        }
    }
}

/// 从 reader 分块解码 path 对应的日志，依次向 sender 投递正文和结果；窗口关闭即停止读取。
fn read_log_file(path: PathBuf, mut reader: impl BufRead, sender: &crossbeam_channel::Sender<UiEvent>)
{
    let mut count = 0usize; // 已成功送达队列的逻辑行数，含空行。
    let mut decoder = encoding_rs::UTF_8.new_decoder_without_bom_handling(); // 保留 BOM，跨块的 UTF-8 字符不拆坏。
    let mut decoded = String::with_capacity(8 * 1024); // 固定解码缓冲；满时仅消费本次已解码的输入。
    let mut partial = String::new(); // 只保留当前未结束的逻辑行，完成后直接移交队列。
    let mut after_cr = false; // 即使 CR 和 LF 分处两块，也只算一个行尾。
    let mut send_line = |text: String| // text 是完整正文；返回是否仍有界面接收数据。
    {
        let level = crate::log::parse_level(&text); // 原始文件正文重新判级，但不回写会话。
        let event = UiEvent::Serial(crate::events::SerialEvent::Log { level, text, record: false });
        if sender.send(event).is_err() // 窗口已退出，文件线程不再继续解码。
        {
            return false;
        }
        count += 1;
        crate::events::notify();
        true
    };
    loop
    {
        let input = match reader.fill_buf() // 读取失败只结束当前文件，调用方继续处理其它选择。
        {
            Ok(bytes) => bytes,
            Err(error) if error.kind() == std::io::ErrorKind::Interrupted => continue,
            Err(error) =>
            {
                report_file_result(sender, format!("!! 读取日志失败 {}: {error}", path.display()));
                return;
            }
        };
        let eof = input.is_empty(); // 最后一轮还需解码文件末尾不完整的 UTF-8 序列。
        decoded.clear();
        let (_, used, _) = decoder.decode_to_string(input, &mut decoded, eof); // 非法 UTF-8 用替换字符显示。
        reader.consume(used);
        for part in decoded.split_inclusive(crate::TEXT_LINE_ENDS)
        {
            if after_cr && part == "\n" // 上一段以 CR 结尾且当前只有 LF：合并 CRLF。
            {
                after_cr = false;
                continue;
            }
            let end = part.chars().next_back().expect("分段不会返回空片段"); // 本段最后一个完整字符。
            after_cr = end == '\r';
            if crate::TEXT_LINE_ENDS.contains(&end) // 行尾不属于正文，连续行尾之间应保留空行。
            {
                partial.push_str(&part[..part.len() - end.len_utf8()]);
                if !send_line(std::mem::take(&mut partial)) // 接收端已关闭，立即退出。
                {
                    return;
                }
            }
            else
            {
                partial.push_str(part);
            }
        }
        if eof // 无行尾的最后一行照常显示，但末尾行尾不额外产生空行。
        {
            if !partial.is_empty() && !send_line(partial) // 仅剩非空正文且接收端关闭时无需报告完成。
            {
                return;
            }
            break;
        }
    }
    let name = path.file_name().unwrap_or_default().to_string_lossy();
    report_file_result(sender, format!("▤ 已读取 {name} ({count} 行)"));
}

/// 将每个文件的处理结果 text 送往 sender；只阻塞文件读取线程，接收端关闭即返回。
fn report_file_result(sender: &crossbeam_channel::Sender<UiEvent>, text: String)
{
    let event = UiEvent::Serial(crate::events::SerialEvent::Log { level: "MON", text, record: true }); // 不是一次串口发送完成。
    if sender.send(event).is_ok() // 完成或失败提示与回放正文按同一队列顺序到达。
    {
        crate::events::notify();
    }
}

/// 解析手工编辑的延时；全角数字按半角处理，非法输入回退 1000 ms。
fn parse_delay_ms(text: &str) -> i64
{
    let mut normalized = String::with_capacity(text.len()); // 半角化后的文本，供标准整数解析。
    for ch in text.trim().chars()
    {
        // 全角数字 U+FF10..U+FF19 与半角 0..9 一一对应，Python int() 也接受。
        if ('\u{FF10}'..='\u{FF19}').contains(&ch)
        {
            normalized.push(char::from(b'0' + (ch as u32 - 0xFF10) as u8));
        }
        else
        {
            normalized.push(ch);
        }
    }
    normalized.parse().unwrap_or(1000)
}

#[cfg(test)]
mod file_tests
{
    use super::*;
    use crate::events::SerialEvent;

    /// 手工延时接受全角数字，非法输入回退 1000 ms；与 INI 导入的延时规则相互独立。
    #[test]
    fn manual_delay_accepts_full_width_digits()
    {
        assert_eq!(parse_delay_ms("500"), 500);
        assert_eq!(parse_delay_ms(" 500 "), 500);
        assert_eq!(parse_delay_ms("５００"), 500);
        assert_eq!(parse_delay_ms("-5"), -5);
        assert_eq!(parse_delay_ms(""), 1000);
        assert_eq!(parse_delay_ms("abc"), 1000);
    }

    /// 无设备、单格队列：界面超过 100 ms 才取正文，文件名和完成数仍须到达且不能冒充发送结果。
    #[test]
    fn replay_completion_survives_slow_receiver()
    {
        let dir = tempfile::tempdir().unwrap(); // 只在本次测试目录创建回放文件。
        let file = dir.path().join("probe.txt"); // 正文占满唯一队列槽。
        std::fs::write(&file, b"I [test] body\n").unwrap();
        let (sender, receiver) = crossbeam_channel::bounded(1); // 模拟被其它事件占满的界面队列。
        let join = thread::spawn(move || load_log_files(vec![file.into_os_string()], sender)); // 使用实际读取入口。
        let start = Instant::now(); // 检查后台确实已经发送了正文，再验证完成提示。
        while receiver.is_empty() && start.elapsed() < Duration::from_secs(2)
        {
            thread::sleep(Duration::from_millis(1));
        }
        assert_eq!(receiver.len(), 1);
        thread::sleep(Duration::from_millis(180));
        assert!(matches!(receiver.recv().unwrap(), UiEvent::Serial(SerialEvent::Log { text, record: false, .. }) if text == "I [test] body"));
        assert!(matches!(receiver.recv_timeout(Duration::from_secs(2)), Ok(UiEvent::Serial(SerialEvent::Log { level: "MON", text, record: true })) if text.contains("probe.txt (1 行)")));
        join.join().unwrap();
    }

    /// 缺文件和空文件各有一个 MON 结果；无参数，核对名字、顺序和写盘标志。
    #[test]
    fn replay_reports_missing_and_empty_files_in_order()
    {
        let dir = tempfile::tempdir().unwrap(); // 不读取实际会话数据。
        let missing = dir.path().join("缺失.txt"); // 首个路径不存在。
        let empty = dir.path().join("空文件.log"); // 第二个文件必须读完，即使前一个失败。
        File::create(&empty).unwrap();
        let (sender, receiver) = crossbeam_channel::bounded(2); // 两个终态各占一条。
        load_log_files(vec![missing.into_os_string(), empty.into_os_string()], sender);
        assert!(matches!(receiver.recv().unwrap(), UiEvent::Serial(SerialEvent::Log { level: "MON", text, record: true }) if text.contains("打开日志失败") && text.contains("缺失.txt")));
        assert!(matches!(receiver.recv().unwrap(), UiEvent::Serial(SerialEvent::Log { level: "MON", text, record: true }) if text.ends_with("已读取 空文件.log (0 行)")));
        assert!(receiver.try_recv().is_err());
    }
    /// 无参数；用真实文件长度核对 Python 的整 KB 显示，包括半数取偶和文件消失。
    #[test]
    fn last_log_size_matches_reference_rounding()
    {
        let dir = tempfile::tempdir().unwrap(); // 文件仅用于查询元数据。
        let path = dir.path().join("last.log"); // 最近会话路径在停止后仍可显示。
        let file = File::create(&path).unwrap(); // 调整长度，不需要实际设备数据。
        assert!(App::log_file_status_text(None).is_empty());
        for (bytes, kb) in [(512, 0), (513, 1), (1536, 2), (2560, 2)] // 在 .5 两侧核对，不向下截断。
        {
            file.set_len(bytes).unwrap();
            assert_eq!(App::log_file_status_text(Some(&path)), format!("▤ last.log ({kb}KB)"));
        }
        drop(file);
        std::fs::remove_file(&path).unwrap();
        assert_eq!(App::log_file_status_text(Some(&path)), "▤ last.log (0KB)");
    }

    /// 无参数；把同一份数据按不同字节宽度读入，核对跨块 CRLF、中文、非法字节及重复行尾。
    #[test]
    fn replay_splitlines_is_independent_of_utf8_chunk_boundaries()
    {
        let mut input = "\u{feff}甲\r\n乙\r\r丙\n\u{b}丁\u{c}戊\u{1c}己\u{1d}庚\u{1e}辛\u{85}壬\u{2028}癸\u{2029}😀".as_bytes().to_vec(); // 覆盖十个行尾字符及 BOM。
        input.extend_from_slice(&[0xff, 0xe2, 0x82]); // 无效字节和文件末尾不完整的三字节字符，各替换一次。
        let expected = ["\u{feff}甲", "乙", "", "丙", "", "丁", "戊", "己", "庚", "辛", "壬", "癸", "😀��"]; // 与 Python decode(errors='replace').splitlines() 相同。
        for capacity in [1, 2, 3, 7, 17, 8192] // 逐字节和普通读取必须给出相同的正文与完成数。
        {
            let (tx, rx) = crossbeam_channel::bounded(32); // 可容纳全部正文及完成事件。
            read_log_file(PathBuf::from("split.log"), BufReader::with_capacity(capacity, input.as_slice()), &tx);
            for text in expected
            {
                assert!(matches!(rx.try_recv(), Ok(UiEvent::Serial(SerialEvent::Log { text: actual, record: false, .. })) if actual == text), "分块 {capacity}，应为 {text:?}");
            }
            assert!(matches!(rx.try_recv(), Ok(UiEvent::Serial(SerialEvent::Log { text, record: true, .. })) if text.ends_with("(13 行)")));
            assert!(rx.is_empty());
        }
    }

}
