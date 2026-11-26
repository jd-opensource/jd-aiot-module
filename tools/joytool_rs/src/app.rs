/* ========================== 主窗口框架卡 ==========================
 * 职责：左导航、两顶层页、五个串口子页、全局状态栏与事件分派。
 *
 * 来源（入口 5）          关键链路（本模块）                    去向（出口 4）
 * ① 顶部导航 ─► show_top_page ─► 显隐 serial/cloud ─► 对应页面
 * ② 五个子标签 ─► show_serial_view ─► 显隐一个子页 ─► 监视/产测/音频/MCU/升级
 * ③ UI Timer ─► drain_events ─► 取有界事件 ─► 页面控件与状态栏
 * ④ 左轨/拖动条 ─► set_sidebar_visible/resize_sidebar ─► 重排主分栏
 * ⑤ 关闭按钮 ─► shutdown ─► 停后台任务 → 释放串口/音频 ─► 退出进程
 *
 * 时序：建窗口 → 建各页 → 读配置/端口 → 事件循环 → 统一关闭
 * 文件职责：ui 页面文件管控件 | serial 模块管串口 | events.rs 管有界事件
 * ================================================================== */

use crate::commands::CommandBook;
use crate::events::{EventBus, UiEvent, EVENTS_PER_TICK};
use crate::log::LogBuffer;
use crate::ui::{
    AudioPage, CloudPage, FactoryPage, MonitorPage, UpgradePage, XmodemPage,
};
use crate::win32;
use native_windows_derive::NwgUi;
use native_windows_gui as nwg;
use nwg::stretch::{
    geometry::{Rect, Size},
    style::{AlignItems, Dimension as D, FlexDirection},
};
use std::cell::{Cell, RefCell};

const NO_MARGIN: Rect<D> = Rect {
    start: D::Points(0.0),
    end: D::Points(0.0),
    top: D::Points(0.0),
    bottom: D::Points(0.0),
};
const PAGE_MARGIN: Rect<D> = Rect {
    start: D::Points(12.0),
    end: D::Points(12.0),
    top: D::Points(8.0),
    bottom: D::Points(8.0),
};
const NAV_DEFAULT_WIDTH: f32 = 280.0;
const NAV_MIN_WIDTH: f32 = 240.0;
const NAV_MAX_WIDTH: f32 = 420.0;
const SIDEBAR_SHARE_MIN_WIDTH: u32 = 1200;
const STATUS_PADDING: Rect<D> = Rect {
    start: D::Points(12.0),
    end: D::Points(12.0),
    top: D::Points(0.0),
    bottom: D::Points(0.0),
};

#[derive(Clone, Copy, PartialEq)]
enum TopPage {
    Serial,
    Cloud,
}

#[derive(Clone, Copy, PartialEq)]
enum SerialView {
    Monitor,
    Factory,
    Audio,
    Xmodem,
    Upgrade,
}

struct ShellState {
    top_page: TopPage,
    serial_view: SerialView,
    sidebar_visible: bool,
    nav_width: f32,
    pending_nav_width: f32,
    nav_drag: Option<(i32, f32)>,
    send_panel_visible: bool,
}

impl Default for ShellState {
    fn default() -> Self {
        Self {
            top_page: TopPage::Serial,
            serial_view: SerialView::Monitor,
            sidebar_visible: true,
            nav_width: NAV_DEFAULT_WIDTH,
            pending_nav_width: NAV_DEFAULT_WIDTH,
            nav_drag: None,
            send_panel_visible: false,
        }
    }
}

#[derive(NwgUi)]
pub struct App {
    #[nwg_control(size: (1500, 960), position: (60, 40),
        title: "JOYTOOL · 设备调试中心", flags: "MAIN_WINDOW|MAXIMIZED")]
    #[nwg_events(
        OnWindowClose: [App::shutdown],
        OnInit: [App::initialize],
        OnMinMaxInfo: [App::set_min_size(SELF, EVT_DATA)],
        OnResizeEnd: [App::enforce_sidebar_fit]
    )]
    pub window: nwg::Window,

    #[nwg_layout(parent: window, flex_direction: FlexDirection::Column, auto_spacing: Some(0), padding: NO_MARGIN)]
    root_layout: nwg::FlexboxLayout,

    #[nwg_control(flags: "VISIBLE")]
    #[nwg_layout_item(layout: root_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Auto })]
    body: nwg::Frame,

    #[nwg_layout(parent: body, flex_direction: FlexDirection::Row, auto_spacing: Some(0), padding: NO_MARGIN)]
    body_layout: nwg::FlexboxLayout,

    #[nwg_control(parent: body, flags: "VISIBLE")]
    #[nwg_layout_item(layout: body_layout,
        size: Size { width: D::Points(34.0), height: D::Auto })]
    rail: nwg::Frame,

    #[nwg_layout(parent: rail, flex_direction: FlexDirection::Column, auto_spacing: Some(1))]
    rail_layout: nwg::FlexboxLayout,

    #[nwg_control(parent: rail, text: "◀")]
    #[nwg_layout_item(layout: rail_layout,
        size: Size { width: D::Auto, height: D::Points(34.0) })]
    #[nwg_events(OnButtonClick: [App::toggle_sidebar])]
    sidebar_toggle: nwg::Button,

    #[nwg_control(parent: body, flags: "VISIBLE")]
    #[nwg_layout_item(layout: body_layout,
        size: Size { width: D::Points(NAV_DEFAULT_WIDTH), height: D::Auto })]
    nav: nwg::Frame,

    #[nwg_layout(parent: nav, flex_direction: FlexDirection::Column, auto_spacing: Some(6), padding: PAGE_MARGIN)]
    nav_layout: nwg::FlexboxLayout,

    #[nwg_control(parent: nav, flags: "VISIBLE")]
    #[nwg_layout_item(layout: nav_layout,
        size: Size { width: D::Auto, height: D::Points(44.0) })]
    brand_row: nwg::Frame,

    #[nwg_layout(parent: brand_row, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center, auto_spacing: Some(8))]
    brand_layout: nwg::FlexboxLayout,

    #[nwg_control(parent: brand_row, text: "✈")]
    #[nwg_layout_item(layout: brand_layout,
        size: Size { width: D::Points(30.0), height: D::Points(30.0) })]
    brand_icon: nwg::Label,

    #[nwg_control(parent: brand_row, text: "JOYTOOL")]
    #[nwg_layout_item(layout: brand_layout,
        size: Size { width: D::Points(180.0), height: D::Points(32.0) })]
    brand: nwg::Label,

    #[nwg_control(parent: nav, text: "设备调试中心")]
    #[nwg_layout_item(layout: nav_layout,
        size: Size { width: D::Auto, height: D::Points(22.0) })]
    brand_sub: nwg::Label,

    #[nwg_control(parent: nav, text: "串口助手")]
    #[nwg_layout_item(layout: nav_layout,
        size: Size { width: D::Auto, height: D::Points(38.0) })]
    #[nwg_events(OnButtonClick: [App::show_serial])]
    serial_nav: nwg::Button,

    #[nwg_control(parent: nav, text: "JOYINSIDE")]
    #[nwg_layout_item(layout: nav_layout,
        size: Size { width: D::Auto, height: D::Points(38.0) })]
    #[nwg_events(OnButtonClick: [App::show_cloud])]
    cloud_nav: nwg::Button,

    #[nwg_control(parent: nav, flags: "VISIBLE")]
    #[nwg_layout_item(layout: nav_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Auto })]
    nav_spacer: nwg::Frame,

    #[nwg_control(parent: nav, collection: vec![
        "VS Code", "极夜", "松林", "咖啡", "紫夜", "玄武", "象牙", "纸白", "雾灰", "沙丘"
    ], selected_index: Some(7))]
    #[nwg_layout_item(layout: nav_layout,
        size: Size { width: D::Auto, height: D::Points(32.0) })]
    #[nwg_events(OnComboxBoxSelection: [App::change_theme])]
    theme_choice: nwg::ComboBox<&'static str>,

    #[nwg_control(parent: body, flags: "BORDER|VISIBLE")]
    #[nwg_layout_item(layout: body_layout,
        size: Size { width: D::Points(6.0), height: D::Auto })]
    #[nwg_events(
        MousePressLeftDown: [App::begin_nav_drag],
        OnMouseMove: [App::update_nav_drag],
        MousePressLeftUp: [App::end_nav_drag]
    )]
    nav_splitter: nwg::Frame,

    #[nwg_control(parent: body, flags: "VISIBLE")]
    #[nwg_layout_item(layout: body_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Auto })]
    content: nwg::Frame,

    #[nwg_layout(parent: content, spacing: 0, margin: [0; 4])]
    content_layout: nwg::GridLayout,

    #[nwg_control(parent: content, flags: "VISIBLE")]
    #[nwg_layout_item(layout: content_layout, row: 0, col: 0)]
    serial_root: nwg::Frame,

    #[nwg_layout(parent: serial_root, flex_direction: FlexDirection::Column, auto_spacing: Some(0), padding: NO_MARGIN)]
    serial_layout: nwg::FlexboxLayout,

    #[nwg_control(parent: serial_root, flags: "VISIBLE")]
    #[nwg_layout_item(layout: serial_layout,
        size: Size { width: D::Auto, height: D::Points(46.0) })]
    serial_tabs: nwg::Frame,

    #[nwg_layout(parent: serial_tabs, flex_direction: FlexDirection::Row, auto_spacing: Some(6), padding: PAGE_MARGIN)]
    tabs_layout: nwg::FlexboxLayout,

    #[nwg_control(parent: serial_tabs, text: "监视")]
    #[nwg_layout_item(layout: tabs_layout, size: Size { width: D::Points(82.0), height: D::Auto })]
    #[nwg_events(OnButtonClick: [App::show_monitor])]
    monitor_tab: nwg::Button,

    #[nwg_control(parent: serial_tabs, text: "产测")]
    #[nwg_layout_item(layout: tabs_layout, size: Size { width: D::Points(82.0), height: D::Auto })]
    #[nwg_events(OnButtonClick: [App::show_factory])]
    factory_tab: nwg::Button,

    #[nwg_control(parent: serial_tabs, text: "音频")]
    #[nwg_layout_item(layout: tabs_layout, size: Size { width: D::Points(82.0), height: D::Auto })]
    #[nwg_events(OnButtonClick: [App::show_audio])]
    audio_tab: nwg::Button,

    #[nwg_control(parent: serial_tabs, text: "MCU 升级")]
    #[nwg_layout_item(layout: tabs_layout, size: Size { width: D::Points(102.0), height: D::Auto })]
    #[nwg_events(OnButtonClick: [App::show_xmodem])]
    xmodem_tab: nwg::Button,

    #[nwg_control(parent: serial_tabs, text: "升级")]
    #[nwg_layout_item(layout: tabs_layout, size: Size { width: D::Points(82.0), height: D::Auto })]
    #[nwg_events(OnButtonClick: [App::show_upgrade])]
    upgrade_tab: nwg::Button,

    #[nwg_control(parent: serial_tabs, flags: "VISIBLE")]
    #[nwg_layout_item(layout: tabs_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Auto })]
    tabs_spacer: nwg::Frame,

    #[nwg_control(parent: serial_tabs, text: "停止循环")]
    #[nwg_layout_item(layout: tabs_layout, size: Size { width: D::Points(92.0), height: D::Auto })]
    #[nwg_events(OnButtonClick: [App::toggle_loop])]
    loop_global_btn: nwg::Button,

    #[nwg_control(parent: serial_root, flags: "VISIBLE")]
    #[nwg_layout_item(layout: serial_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Auto })]
    pages_host: nwg::Frame,

    #[nwg_layout(parent: pages_host, spacing: 0, margin: [0; 4])]
    pages_layout: nwg::GridLayout,

    #[nwg_control(parent: pages_host, flags: "VISIBLE")]
    #[nwg_layout_item(layout: pages_layout, row: 0, col: 0)]
    monitor_frame: nwg::Frame,

    #[nwg_layout(parent: monitor_frame, spacing: 0, margin: [0; 4])]
    monitor_host_layout: nwg::GridLayout,

    #[nwg_control(parent: pages_host, flags: "VISIBLE")]
    #[nwg_layout_item(layout: pages_layout, row: 0, col: 0)]
    factory_frame: nwg::Frame,

    #[nwg_control(parent: pages_host, flags: "VISIBLE")]
    #[nwg_layout_item(layout: pages_layout, row: 0, col: 0)]
    audio_frame: nwg::Frame,

    #[nwg_control(parent: pages_host, flags: "VISIBLE")]
    #[nwg_layout_item(layout: pages_layout, row: 0, col: 0)]
    xmodem_frame: nwg::Frame,

    #[nwg_control(parent: pages_host, flags: "VISIBLE")]
    #[nwg_layout_item(layout: pages_layout, row: 0, col: 0)]
    upgrade_frame: nwg::Frame,

    #[nwg_partial(parent: monitor_frame)]
    #[nwg_events(
        (toggle_send_panel_button, OnButtonClick): [App::toggle_send_panel],
        (refresh_ports_button, OnButtonClick): [App::refresh_ports],
        (connect_button, OnButtonClick): [App::toggle_serial],
        (choose_directory_button, OnButtonClick): [App::choose_project_directory],
        (build_button, OnButtonClick): [App::run_build],
        (flash_button, OnButtonClick): [App::run_flash],
        (build_flash_button, OnButtonClick): [App::run_build_flash],
        (copy_log_path_button, OnButtonClick): [App::copy_log_path],
        (open_log_button, OnButtonClick): [App::open_log_files],
        (clear_button, OnButtonClick): [App::clear_log],
        (pause_button, OnButtonClick): [App::toggle_pause],
        (only_match_check, OnButtonClick): [App::apply_log_filter],
        (autoscroll_check, OnButtonClick): [App::toggle_autoscroll],
        (level_v_check, OnButtonClick): [App::apply_log_filter],
        (level_d_check, OnButtonClick): [App::apply_log_filter],
        (level_i_check, OnButtonClick): [App::apply_log_filter],
        (level_w_check, OnButtonClick): [App::apply_log_filter],
        (level_e_check, OnButtonClick): [App::apply_log_filter],
        (level_raw_check, OnButtonClick): [App::apply_log_filter],
        (search_input, OnTextInput): [App::mark_search_changed],
        (search_prev_button, OnButtonClick): [App::search_previous],
        (search_next_button, OnButtonClick): [App::search_next_log],
        (free_send_button, OnButtonClick): [App::send_free_text],
        (free_send_input, OnKeyEnter): [App::send_free_text],
        (search_input, OnKeyEnter): [App::search_next_log],
        (send_row_button, OnButtonClick): [App::send_selected_command],
        (edit_loop_check, OnButtonClick): [App::apply_command_edit],
        (edit_hex_check, OnButtonClick): [App::apply_command_edit],
        (edit_data_input, OnTextInput): [App::apply_command_edit],
        (edit_note_input, OnTextInput): [App::apply_command_edit],
        (edit_delay_input, OnTextInput): [App::apply_command_edit],
        (delete_row_button, OnButtonClick): [App::delete_command],
        (add_row_button, OnButtonClick): [App::add_command],
        (save_commands_button, OnButtonClick): [App::save_commands],
        (import_ini_button, OnButtonClick): [App::import_ini],
        (loop_send_button, OnButtonClick): [App::toggle_loop],
        (command_table, OnListViewItemChanged): [App::select_command(SELF, EVT_DATA)],
        (command_table, OnListViewClick): [App::click_command_cell(SELF, EVT_DATA)],
        (command_table, OnResize): [App::resize_command_table],
        (split_handle, MousePressLeftDown): [App::start_split(SELF, HANDLE)],
        (split_handle, OnMouseMove): [App::update_split],
        (split_handle, MousePressLeftUp): [App::end_split],
        (log, OnKeyPress): [App::log_highlight_key(SELF, EVT_DATA)]
    )]
    pub monitor: MonitorPage,

    #[nwg_partial(parent: factory_frame)]
    #[nwg_events(
        (start_btn, OnButtonClick): [App::toggle_factory],
        (manual_ok_btn, OnButtonClick): [App::factory_manual_ok],
        (manual_ng_btn, OnButtonClick): [App::factory_manual_ng],
        (reset_btn, OnButtonClick): [App::factory_reset],
        (outer_split_handle, MousePressLeftDown): [App::start_split(SELF, HANDLE)],
        (outer_split_handle, OnMouseMove): [App::update_split],
        (outer_split_handle, MousePressLeftUp): [App::end_split],
        (inner_split_handle, MousePressLeftDown): [App::start_split(SELF, HANDLE)],
        (inner_split_handle, OnMouseMove): [App::update_split],
        (inner_split_handle, MousePressLeftUp): [App::end_split]
    )]
    pub factory: FactoryPage,

    #[nwg_partial(parent: audio_frame)]
    #[nwg_events(
        (state_card, OnResize): [App::resize_audio_state],
        (controls_frame, OnResize): [App::resize_audio_controls],
        (volume_slider, OnHorizontalScroll): [App::update_volume_label],
        (volume_slider, MousePressLeftUp): [App::apply_audio_volume],
        (mic_gain_slider, OnHorizontalScroll): [App::update_gain_labels],
        (mic_gain_slider, MousePressLeftUp): [App::apply_audio_voice],
        (aec_gain_slider, OnHorizontalScroll): [App::update_gain_labels],
        (aec_gain_slider, MousePressLeftUp): [App::apply_audio_voice],
        (sens_wakeup_slider, OnHorizontalScroll): [App::update_sens_labels],
        (sens_cmd_slider, OnHorizontalScroll): [App::update_sens_labels],
        (sens_apply_button, OnButtonClick): [App::apply_audio_sens],
        (record_enter_button, OnButtonClick): [App::enter_recording],
        (record_start_button, OnButtonClick): [App::start_recording],
        (record_stop_button, OnButtonClick): [App::stop_recording],
        (record_exit_button, OnButtonClick): [App::exit_recording],
        (wav_choose_button, OnButtonClick): [App::choose_record_wav],
        (play_start_button, OnButtonClick): [App::play_record_wav],
        (play_stop_button, OnButtonClick): [App::stop_record_playback],
        (curve_type_combo, OnComboxBoxSelection): [App::curve_type_changed],
        (curve_apply_button, OnButtonClick): [App::apply_audio_voice],
        (curve_max_input, OnTextInput): [App::curve_edited],
        (curve_min_input, OnTextInput): [App::curve_edited],
        (curve_k_input, OnTextInput): [App::curve_edited],
        (curve_v1_input, OnTextInput): [App::curve_edited],
        (curve_v10_input, OnTextInput): [App::curve_edited],
        (curve_v20_input, OnTextInput): [App::curve_edited],
        (curve_v30_input, OnTextInput): [App::curve_edited],
        (curve_v40_input, OnTextInput): [App::curve_edited],
        (curve_v50_input, OnTextInput): [App::curve_edited],
        (curve_v60_input, OnTextInput): [App::curve_edited],
        (curve_v70_input, OnTextInput): [App::curve_edited],
        (curve_v80_input, OnTextInput): [App::curve_edited],
        (curve_v90_input, OnTextInput): [App::curve_edited],
        (curve_v100_input, OnTextInput): [App::curve_edited],
        (audio_refresh_button, OnButtonClick): [App::query_audio_all],
        (outer_split_handle, MousePressLeftDown): [App::start_split(SELF, HANDLE)],
        (outer_split_handle, OnMouseMove): [App::update_split],
        (outer_split_handle, MousePressLeftUp): [App::end_split],
        (inner_split_handle, MousePressLeftDown): [App::start_split(SELF, HANDLE)],
        (inner_split_handle, OnMouseMove): [App::update_split],
        (inner_split_handle, MousePressLeftUp): [App::end_split]
    )]
    pub audio: AudioPage,

    #[nwg_partial(parent: xmodem_frame)]
    #[nwg_events(
        (open_btn, OnButtonClick): [App::toggle_xmodem_port],
        (stop_btn, OnButtonClick): [App::close_xmodem_port],
        (refresh_btn, OnButtonClick): [App::refresh_ports],
        (open_logs_btn, OnButtonClick): [App::open_logs_directory],
        (fault_can_btn, OnButtonClick): [App::xmodem_fault_can],
        (fault_drop_ack_btn, OnButtonClick): [App::xmodem_fault_drop_ack],
        (fault_pid_reboot_btn, OnButtonClick): [App::xmodem_fault_pid],
        (fault_eot_nack_btn, OnButtonClick): [App::xmodem_fault_eot_nack],
        (fault_eot_no_ack_btn, OnButtonClick): [App::xmodem_fault_eot_no_ack],
        (fault_nack_once_btn, OnButtonClick): [App::xmodem_fault_next_nack],
        (split_handle, MousePressLeftDown): [App::start_split(SELF, HANDLE)],
        (split_handle, OnMouseMove): [App::update_split],
        (split_handle, MousePressLeftUp): [App::end_split]
    )]
    pub xmodem: XmodemPage,

    #[nwg_partial(parent: upgrade_frame)]
    #[nwg_events(
        (choose_file_btn, OnButtonClick): [App::choose_ota_file],
        (start_btn, OnButtonClick): [App::start_ota],
        (cancel_btn, OnButtonClick): [App::cancel_ota],
        (split_handle, MousePressLeftDown): [App::start_split(SELF, HANDLE)],
        (split_handle, OnMouseMove): [App::update_split],
        (split_handle, MousePressLeftUp): [App::end_split]
    )]
    pub upgrade: UpgradePage,

    #[nwg_control(parent: content, flags: "VISIBLE")]
    #[nwg_layout_item(layout: content_layout, row: 0, col: 0)]
    cloud_root: nwg::Frame,

    #[nwg_layout(parent: cloud_root, spacing: 0, margin: [0; 4])]
    cloud_host_layout: nwg::GridLayout,

    #[nwg_partial(parent: cloud_root)]
    #[nwg_events(
        (toggle_credentials_button, OnButtonClick): [App::toggle_cloud_credentials],
        (save_credentials_button, OnButtonClick): [App::save_cloud_credentials],
        (reload_credentials_button, OnButtonClick): [App::reload_cloud_credentials],
        (clear_bot_id_button, OnButtonClick): [App::clear_cloud_bot_id],
        (connect_button, OnButtonClick): [App::connect_cloud],
        (disconnect_button, OnButtonClick): [App::disconnect_cloud],
        (send_button, OnButtonClick): [App::send_cloud_text],
        (chat_input, OnKeyEnter): [App::cloud_chat_enter],
        (interrupt_button, OnButtonClick): [App::interrupt_cloud],
        (synth_button, OnButtonClick): [App::synth_cloud],
        (batch_synth_button, OnButtonClick): [App::synth_cloud_batch],
        (preview_button, OnButtonClick): [App::preview_cloud_synth],
        (stop_book_button, OnButtonClick): [App::stop_cloud_book],
        (chat_tab_button, OnButtonClick): [App::show_cloud_chat_log],
        (frame_tab_button, OnButtonClick): [App::show_cloud_frame_log],
        (clear_chat_log_button, OnButtonClick): [App::clear_cloud_chat_log],
        (copy_chat_log_button, OnButtonClick): [App::copy_cloud_chat_log],
        (clear_frame_log_button, OnButtonClick): [App::clear_cloud_frame_log],
        (copy_frame_log_button, OnButtonClick): [App::copy_cloud_frame_log],
        (split_handle, MousePressLeftDown): [App::start_split(SELF, HANDLE)],
        (split_handle, OnMouseMove): [App::update_split],
        (split_handle, MousePressLeftUp): [App::end_split],
        (controls_panel, OnResize): [App::update_cloud_scroll]
    )]
    pub cloud: CloudPage,

    #[nwg_control(flags: "VISIBLE")]
    #[nwg_layout_item(layout: root_layout,
        size: Size { width: D::Auto, height: D::Points(28.0) })]
    status_bar: nwg::Frame,

    #[nwg_layout(parent: status_bar, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center, padding: STATUS_PADDING)]
    status_layout: nwg::FlexboxLayout,

    #[nwg_control(parent: status_bar, text: "就绪")]
    #[nwg_layout_item(layout: status_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Auto })]
    status: nwg::Label,

    #[nwg_resource(title: "选择日志文件 (可多选, 可重复加载)", action: nwg::FileDialogAction::Open,
        multiselect: true, filters: "日志(*.log)|文本(*.txt)|所有文件(*.*)")]
    log_dialog: nwg::FileDialog,

    #[nwg_resource(title: "选择 sscom ini", action: nwg::FileDialogAction::Open,
        filters: "ini(*.ini)|所有文件(*.*)")]
    ini_dialog: nwg::FileDialog,

    #[nwg_resource(title: "选择 US673 固件 (*_ota.bin)", action: nwg::FileDialogAction::Open,
        filters: "US673 OTA bin(*_ota.bin)|bin(*.bin)|所有文件(*.*)")]
    firmware_dialog: nwg::FileDialog,

    #[nwg_resource(title: "选择单声道 WAV", action: nwg::FileDialogAction::Open,
        filters: "WAV(*.wav)|所有文件(*.*)")]
    wav_dialog: nwg::FileDialog,

    #[nwg_resource(title: "选择 ESP-IDF 工程目录", action: nwg::FileDialogAction::OpenDirectory)]
    project_dialog: nwg::FileDialog,

    #[nwg_control]
    #[nwg_events(OnNotice: [App::drain_events])]
    ui_notice: nwg::Notice,

    state: RefCell<ShellState>,
    draining_events: Cell<bool>,
    split_drag: RefCell<Option<(split_actions::ActiveSplit, i32, i32)>>,
    pub events: EventBus,
    pub commands: std::sync::Arc<std::sync::RwLock<CommandBook>>,
    pub log_model: RefCell<LogBuffer>,
    pub paths: crate::paths::AppPaths,
    pub settings: RefCell<crate::settings::Settings>,
    pub serial: RefCell<crate::serial::SerialController>,
    pub build: RefCell<crate::serial::BuildController>,
    pub factory_controller: RefCell<crate::factory::FactoryController>,
    pub ota_controller: RefCell<crate::ota::Us673OtaController>,
    pub xmodem_controller: crate::xmodem::XmodemController,
    pub cloud_controller: RefCell<crate::cloud::CloudController>,
    pub audio_controller: RefCell<crate::audio::AudioController>,
    monitor_runtime: RefCell<monitor_actions::MonitorRuntime>,
    ota_file: RefCell<Option<std::path::PathBuf>>,
    factory_version: RefCell<String>,
    factory_wifi: RefCell<String>,
    audio_busy: Cell<bool>,
    audio_connected: Cell<bool>,
    cloud_chat_hint: Cell<bool>,
    cloud_frame_hint: Cell<bool>,
    record_active: Cell<bool>,
    curve_handler: RefCell<Option<nwg::EventHandler>>,
    scroll_handlers: RefCell<Vec<nwg::RawEventHandler>>, // 页面滚动回调，销毁子控件前解绑。
    command_table_handler: RefCell<Option<nwg::RawEventHandler>>, // 命令表自绘回调，关窗前解绑。
    ticker: RefCell<Option<crate::ticker::UiTicker>>,
    dark_theme: Cell<bool>,
}

impl Default for App {
    fn default() -> Self {
        let paths = crate::paths::AppPaths::discover()
            .unwrap_or_else(|_| crate::paths::AppPaths::from_root("."));
        let settings = crate::settings::Settings::load(paths.settings_path());
        let log_capacity = settings.log_capacity();
        let events = EventBus::new();
        let serial = crate::serial::SerialController::new(events.sender(), events.dropped_counter());
        let build = crate::serial::BuildController::new(events.sender(), events.dropped_counter());
        let factory_controller = crate::factory::FactoryController::new(
            serial.send_handle(),
            serial.subscribe_at(),
            events.sender(),
        );
        let ota_controller = crate::ota::Us673OtaController::new(&serial, events.sender());
        let xmodem_controller = crate::xmodem::XmodemController::new(events.sender());
        let cloud_controller = crate::cloud::CloudController::new(
            events.sender(),
            paths.credentials_path(),
            paths.root().join("mp3"),
        ).expect("创建云控制器失败");
        let audio_controller = crate::audio::AudioController::new(
            paths.root(),
            serial.send_handle(),
            events.sender(),
        ).expect("创建音频控制器失败");
        Self {
            window: Default::default(),
            root_layout: Default::default(),
            body: Default::default(),
            body_layout: Default::default(),
            rail: Default::default(),
            rail_layout: Default::default(),
            sidebar_toggle: Default::default(),
            nav: Default::default(),
            nav_layout: Default::default(),
            brand_row: Default::default(),
            brand_layout: Default::default(),
            brand_icon: Default::default(),
            brand: Default::default(),
            brand_sub: Default::default(),
            serial_nav: Default::default(),
            cloud_nav: Default::default(),
            nav_spacer: Default::default(),
            theme_choice: Default::default(),
            nav_splitter: Default::default(),
            content: Default::default(),
            content_layout: Default::default(),
            serial_root: Default::default(),
            serial_layout: Default::default(),
            serial_tabs: Default::default(),
            tabs_layout: Default::default(),
            monitor_tab: Default::default(),
            factory_tab: Default::default(),
            audio_tab: Default::default(),
            xmodem_tab: Default::default(),
            upgrade_tab: Default::default(),
            tabs_spacer: Default::default(),
            loop_global_btn: Default::default(),
            pages_host: Default::default(),
            pages_layout: Default::default(),
            monitor_frame: Default::default(),
            monitor_host_layout: Default::default(),
            factory_frame: Default::default(),
            audio_frame: Default::default(),
            xmodem_frame: Default::default(),
            upgrade_frame: Default::default(),
            monitor: Default::default(),
            factory: Default::default(),
            audio: Default::default(),
            xmodem: Default::default(),
            upgrade: Default::default(),
            cloud_root: Default::default(),
            cloud_host_layout: Default::default(),
            cloud: Default::default(),
            status: Default::default(),
            status_bar: Default::default(),
            status_layout: Default::default(),
            log_dialog: Default::default(),
            ini_dialog: Default::default(),
            firmware_dialog: Default::default(),
            wav_dialog: Default::default(),
            project_dialog: Default::default(),
            ui_notice: Default::default(),
            state: Default::default(),
            draining_events: Cell::new(false),
            split_drag: RefCell::new(None),
            events,
            commands: Default::default(),
            log_model: RefCell::new(LogBuffer::new(log_capacity)),
            paths,
            settings: RefCell::new(settings),
            serial: RefCell::new(serial),
            build: RefCell::new(build),
            factory_controller: RefCell::new(factory_controller),
            ota_controller: RefCell::new(ota_controller),
            xmodem_controller,
            cloud_controller: RefCell::new(cloud_controller),
            audio_controller: RefCell::new(audio_controller),
            monitor_runtime: RefCell::new(monitor_actions::MonitorRuntime::default()),
            ota_file: RefCell::new(None),
            factory_version: RefCell::new(String::new()),
            factory_wifi: RefCell::new(String::new()),
            audio_busy: Cell::new(false),
            audio_connected: Cell::new(false),
            cloud_chat_hint: Cell::new(true),
            cloud_frame_hint: Cell::new(true),
            record_active: Cell::new(false),
            curve_handler: RefCell::new(None),
            scroll_handlers: RefCell::new(Vec::new()),
            command_table_handler: RefCell::new(None),
            ticker: RefCell::new(None),
            dark_theme: Cell::new(false),
        }
    }
}

impl App {
    /// 初始化全部页面、端口与默认显隐状态。
    fn initialize(&self) {
        self.monitor.init();
        self.monitor_host_layout.add_child(0, 0, &self.monitor.frame);
        self.initialize_monitor();
        self.register_command_table_draw();
        self.factory.init();
        self.initialize_factory();
        self.audio.init();
        self.update_curve_inputs();
        self.register_curve_handler();
        let _ = self.wav_dialog.set_default_folder(&self.paths.wav_dir().to_string_lossy());
        self.xmodem.init();
        self.upgrade.init();
        self.initialize_upgrades();
        self.cloud.init();
        self.cloud_host_layout.add_child(0, 0, &self.cloud.root);
        self.initialize_cloud();
        self.scroll_handlers.borrow_mut().extend([
            crate::ui::bind_scroll_area(&self.audio.controls_frame, &self.audio.controls_content, &self.audio.controls_scroll),
            crate::ui::bind_scroll_area(&self.audio.state_card, &self.audio.state_content, &self.audio.state_scroll),
            crate::ui::bind_scroll_area(&self.cloud.controls_panel, &self.cloud.controls_content, &self.cloud.controls_scroll),
        ]);
        self.resize_audio_controls();
        self.resize_audio_state();
        self.initialize_splitters();
        self.loop_global_btn.set_visible(false);
        let theme_name = self.settings.borrow().theme().to_string();
        let theme_index = crate::theme::palettes().iter().position(|palette| palette.name == theme_name);
        self.theme_choice.set_selection(theme_index.or(Some(0)));
        self.apply_shell_style();
        self.change_theme();
        self.show_top_page(TopPage::Serial);
        self.show_serial_view(SerialView::Monitor);
        self.refresh_ports();
        let notice_sender = crate::events::PostedNoticeSender::new(&self.ui_notice);
        crate::events::set_notifier(notice_sender);
        // 子页尺寸和默认显隐都确定后再显示主窗口，避免多实例启动时反复绘制重叠控件。
        self.window.maximize();
        self.drain_events();
    }

    /// 标记导航、标签页、卡片和按钮外观；无入口参数，须在全部控件建好后调用。
    fn apply_shell_style(&self)
    {
        use crate::ui::kit::{self, ButtonKind, TextRole};
        // 外壳：导航、状态栏和内容区各用一种底色。
        kit::nav(&self.nav);
        kit::status(&self.status_bar);
        kit::page(&self.content);
        kit::text(&self.brand, TextRole::Brand);
        kit::text(&self.brand_icon, TextRole::Accent);
        kit::text(&self.brand_sub, TextRole::BrandSubMuted);
        kit::text(&self.status, TextRole::Muted);
        kit::button(&self.serial_nav, ButtonKind::Nav);
        kit::button(&self.cloud_nav, ButtonKind::Nav);
        for tab in [
            &self.monitor_tab,
            &self.factory_tab,
            &self.audio_tab,
            &self.xmodem_tab,
            &self.upgrade_tab,
        ]
        {
            kit::button(tab, ButtonKind::Tab);
        }
        // 监视页：日志卡、发送面板和主要动作。
        kit::card(&self.monitor.log_card);
        kit::card(&self.monitor.send_panel);
        kit::card(&self.monitor.settings_card);
        kit::text(&self.monitor.log_title, TextRole::Title);
        kit::button(&self.monitor.connect_button, ButtonKind::Primary);
        kit::button(&self.monitor.free_send_button, ButtonKind::Primary);
        kit::button(&self.monitor.send_row_button, ButtonKind::Primary);
        kit::button(&self.monitor.loop_send_button, ButtonKind::Danger);
        kit::button(&self.monitor.toggle_send_panel_button, ButtonKind::Subtle);
        kit::button(&self.monitor.pause_button, ButtonKind::Subtle);
        kit::button(&self.monitor.clear_button, ButtonKind::Subtle);
        kit::button(&self.monitor.open_log_button, ButtonKind::Subtle);
        kit::button(&self.monitor.refresh_ports_button, ButtonKind::Subtle);
        // 产测页：参数卡、判定卡和日志卡。
        kit::card(&self.factory.controls_panel);
        kit::card(&self.factory.result_panel);
        kit::card(&self.factory.log_panel);
        kit::text(&self.factory.title_label, TextRole::Title);
        kit::text(&self.factory.result_title_label, TextRole::Title);
        kit::text(&self.factory.log_title_label, TextRole::Title);
        kit::button(&self.factory.start_btn, ButtonKind::Primary);
        kit::button(&self.factory.manual_ng_btn, ButtonKind::Danger);
        // 音频页：五张控制卡、曲线预览和设备回包。
        for card in [
            &self.audio.volume_card,
            &self.audio.gain_card,
            &self.audio.sens_card,
            &self.audio.record_card,
            &self.audio.curve_card,
            &self.audio.preview_card,
            &self.audio.state_card,
        ]
        {
            kit::card(card);
        }
        for title in [
            &self.audio.volume_title,
            &self.audio.gain_title,
            &self.audio.sens_title,
            &self.audio.record_title,
            &self.audio.curve_title,
            &self.audio.preview_title,
            &self.audio.state_title,
        ]
        {
            kit::text(title, TextRole::Title);
        }
        kit::text(&self.audio.sens_state_text, TextRole::Muted);
        kit::text(&self.audio.curve_state_text, TextRole::Muted);
        kit::button(&self.audio.sens_apply_button, ButtonKind::Primary);
        kit::button(&self.audio.curve_apply_button, ButtonKind::Primary);
        kit::button(&self.audio.record_enter_button, ButtonKind::Primary);
        kit::button(&self.audio.record_start_button, ButtonKind::Primary);
        kit::button(&self.audio.play_start_button, ButtonKind::Primary);
        kit::button(&self.audio.audio_refresh_button, ButtonKind::Subtle);
        // MCU 升级页：串口卡、异常模拟卡和日志卡。
        kit::card(&self.xmodem.control_panel);
        kit::card(&self.xmodem.fault_panel);
        kit::card(&self.xmodem.log_panel);
        kit::button(&self.xmodem.open_btn, ButtonKind::Primary);
        kit::button(&self.xmodem.stop_btn, ButtonKind::Danger);
        kit::button(&self.xmodem.refresh_btn, ButtonKind::Subtle);
        kit::button(&self.xmodem.open_logs_btn, ButtonKind::Subtle);
        // US673 升级页：左侧工具卡和右侧详情卡。
        kit::card(&self.upgrade.nav_panel);
        kit::card(&self.upgrade.detail_panel);
        kit::button(&self.upgrade.start_btn, ButtonKind::Primary);
        kit::button(&self.upgrade.cancel_btn, ButtonKind::Danger);
        // 云页：凭据、对话、合成和日志四张卡。
        kit::card(&self.cloud.credential_card);
        kit::card(&self.cloud.chat_card);
        kit::card(&self.cloud.synth_card);
        kit::card(&self.cloud.log_panel);
        for title in [
            &self.cloud.credential_title,
            &self.cloud.chat_title,
            &self.cloud.synth_title,
            &self.cloud.log_title,
        ]
        {
            kit::text(title, TextRole::Title);
        }
        kit::button(&self.cloud.connect_button, ButtonKind::Primary);
        kit::button(&self.cloud.send_button, ButtonKind::Primary);
        kit::button(&self.cloud.synth_button, ButtonKind::Primary);
        kit::button(&self.cloud.save_credentials_button, ButtonKind::Primary);
        kit::button(&self.cloud.disconnect_button, ButtonKind::Danger);
        kit::button(&self.cloud.interrupt_button, ButtonKind::Danger);
        kit::button(&self.cloud.stop_book_button, ButtonKind::Danger);
        kit::button(&self.cloud.clear_bot_id_button, ButtonKind::Danger);
        kit::button(&self.cloud.toggle_credentials_button, ButtonKind::Subtle);
        kit::button(&self.cloud.chat_tab_button, ButtonKind::Tab);
        kit::button(&self.cloud.frame_tab_button, ButtonKind::Tab);
        // 日志统一用等宽字体，行首等级列才能对齐。
        self.monitor.log.set_font(Some(&kit::fonts().mono));
        self.factory.log.set_font(Some(&kit::fonts().mono));
        self.xmodem.log.set_font(Some(&kit::fonts().mono));
        self.cloud.chat_log.set_font(Some(&kit::fonts().mono));
        self.cloud.frame_log.set_font(Some(&kit::fonts().mono));
    }

    /// 限制还原窗口不小于 Python 版的 1180×740。
    fn set_min_size(&self, data: &nwg::EventData) {
        data.on_min_max().set_min_size(1180, 740);
    }

    pub(super) fn commands_read(&self) -> std::sync::RwLockReadGuard<'_, CommandBook> {
        self.commands.read().unwrap_or_else(|error| error.into_inner())
    }

    /// 返回命令表写锁；后台循环每轮只在读锁内取快照。
    pub(super) fn commands_write(&self) -> std::sync::RwLockWriteGuard<'_, CommandBook> {
        self.commands.write().unwrap_or_else(|error| error.into_inner())
    }

    /// 显示串口顶层页。
    fn show_serial(&self) {
        self.show_top_page(TopPage::Serial);
    }

    /// 显示 JOYINSIDE 顶层页。
    fn show_cloud(&self) {
        self.show_top_page(TopPage::Cloud);
        self.update_cloud_scroll();
    }

    /// 音频控制区尺寸改变时更新滚动内容，保持五张卡可达。
    fn resize_audio_controls(&self)
    {
        self.audio.resize_controls();
    }

    /// 尺寸改变时维护设备回包区域的滚动范围。
    fn resize_audio_state(&self)
    {
        self.audio.resize_state();
    }

    /// 五个串口子标签共用同一显隐入口。
    fn show_monitor(&self) {
        self.show_serial_view(SerialView::Monitor);
    }

    fn show_factory(&self) {
        self.show_serial_view(SerialView::Factory);
    }

    fn show_audio(&self) {
        self.show_serial_view(SerialView::Audio);
    }

    fn show_xmodem(&self) {
        self.show_serial_view(SerialView::Xmodem);
    }

    fn show_upgrade(&self) {
        self.show_serial_view(SerialView::Upgrade);
    }

    /// 切换顶层页，隐藏页不再接收绘制与状态刷新。
    fn show_top_page(&self, page: TopPage) {
        self.state.borrow_mut().top_page = page;
        self.serial_root.set_visible(page == TopPage::Serial);
        self.cloud_root.set_visible(page == TopPage::Cloud);
        crate::ui::kit::set_active(&self.serial_nav, page == TopPage::Serial);
        crate::ui::kit::set_active(&self.cloud_nav, page == TopPage::Cloud);
        self.status.set_text(match page {
            TopPage::Serial => "串口助手 · 就绪",
            TopPage::Cloud => "JOYINSIDE · 就绪",
        });
    }

    /// 切换串口子页，其他页只隐藏不销毁。
    fn show_serial_view(&self, view: SerialView) {
        self.state.borrow_mut().serial_view = view;
        self.monitor_frame.set_visible(view == SerialView::Monitor);
        self.factory_frame.set_visible(view == SerialView::Factory);
        self.audio_frame.set_visible(view == SerialView::Audio);
        self.xmodem_frame.set_visible(view == SerialView::Xmodem);
        self.upgrade_frame.set_visible(view == SerialView::Upgrade);
        crate::ui::kit::set_active(&self.monitor_tab, view == SerialView::Monitor);
        crate::ui::kit::set_active(&self.factory_tab, view == SerialView::Factory);
        crate::ui::kit::set_active(&self.audio_tab, view == SerialView::Audio);
        crate::ui::kit::set_active(&self.xmodem_tab, view == SerialView::Xmodem);
        crate::ui::kit::set_active(&self.upgrade_tab, view == SerialView::Upgrade);
    }

    /// 记录导航拖动起点，拖动中只更新预览宽度。
    fn begin_nav_drag(&self) {
        nwg::GlobalCursor::set_capture(&self.nav_splitter.handle);
        let width = self.state.borrow().nav_width;
        self.state.borrow_mut().pending_nav_width = width;
        self.state.borrow_mut().nav_drag = Some((nwg::GlobalCursor::position().0, width));
    }

    /// 更新待应用导航宽度，松鼠标前不重排整个窗口。
    fn update_nav_drag(&self) {
        let drag = self.state.borrow().nav_drag;
        let Some((start_x, start_width)) = drag else {
            return;
        };
        let delta = nwg::GlobalCursor::position().0 - start_x;
        let width = (start_width + delta as f32).clamp(NAV_MIN_WIDTH, NAV_MAX_WIDTH);
        self.state.borrow_mut().pending_nav_width = width;
        self.status.set_text(&format!("导航宽度 {width:.0} px · 松开生效"));
    }

    /// 松开鼠标后一次应用导航宽度。
    fn end_nav_drag(&self) {
        if self.state.borrow_mut().nav_drag.take().is_none() {
            return;
        }
        nwg::GlobalCursor::release();
        let width = self.state.borrow().pending_nav_width;
        self.state.borrow_mut().nav_width = width;
        self.rebuild_body_layout();
    }

    /// 展开或收起左导航；循环发送时仍保留右侧停止入口。
    fn toggle_sidebar(&self) {
        let visible = !self.state.borrow().sidebar_visible;
        self.set_sidebar_visible(visible);
    }

    /// 设置导航显隐并同步左轨图标。
    fn set_sidebar_visible(&self, visible: bool) {
        if visible && self.state.borrow().send_panel_visible && self.window.size().0 < SIDEBAR_SHARE_MIN_WIDTH {
            if self.monitor_runtime.borrow().loop_running.load(std::sync::atomic::Ordering::Relaxed) {
                return;
            }
            self.state.borrow_mut().send_panel_visible = false;
            self.monitor.set_send_panel_visible(false);
        }
        self.state.borrow_mut().sidebar_visible = visible;
        self.nav.set_visible(visible);
        self.nav_splitter.set_visible(visible);
        self.sidebar_toggle.set_text(if visible { "◀" } else { "☰" });
        self.rebuild_body_layout();
    }

    /// 根据当前导航宽度和显隐状态重排主分栏。
    fn rebuild_body_layout(&self) {
        let state = self.state.borrow();
        // 此布局只拥有主分栏；隐藏的导航已不在其中，清空布局项不会销毁窗口。
        self.body_layout.children_mut().children().clear();
        add_body_child(&self.body_layout, &self.rail, 34.0);
        if state.sidebar_visible {
            add_body_child(&self.body_layout, &self.nav, state.nav_width);
            add_body_child(&self.body_layout, &self.nav_splitter, 6.0);
        }
        add_growing_child(&self.body_layout, &self.content);
    }

    /// 发送面板展开且窗口过窄时自动收起导航。
    fn enforce_sidebar_fit(&self) {
        let state = self.state.borrow();
        let must_collapse = state.send_panel_visible
            && state.sidebar_visible
            && self.window.size().0 < SIDEBAR_SHARE_MIN_WIDTH;
        drop(state);
        if must_collapse {
            self.set_sidebar_visible(false);
        }
    }

    /// 主题切换只重刷已有控件，不重建页面。
    fn change_theme(&self) {
        let palette = self.theme_choice.selection()
            .map(|index| &crate::theme::palettes()[index])
            .unwrap_or_else(|| crate::theme::resolve_palette("graphite"));
        let dark = palette.mode.is_dark();
        if self.settings.borrow().theme() != palette.name // 启动只应用读到的主题，显式切换才写设置文件。
        {
            self.settings.borrow_mut().set_theme(palette.name);
            let _ = self.settings.borrow().save(self.paths.settings_path());
        }
        crate::ui::text::set_palette(palette.name);
        self.status.set_text(&format!("已切换{}主题 · {}", palette.mode.as_str(), palette.label));
        self.dark_theme.set(dark);
        win32::set_dark_title_bar(&self.window, dark);
        self.apply_log_theme(dark);
    }

    /// 刷新日志和表格配色；输入控件保持系统可读配色。
    fn apply_log_theme(&self, dark: bool) {
        let palette = crate::theme::resolve_palette(self.settings.borrow().theme());
        let background = [palette.terminal_bg.r, palette.terminal_bg.g, palette.terminal_bg.b];
        self.monitor.log.set_background_color(background);
        self.factory.log.set_background_color(background);
        self.xmodem.log.set_background_color(background);
        self.cloud.chat_log.set_background_color(background);
        self.cloud.frame_log.set_background_color(background);
        self.render_monitor_log();
        win32::set_native_theme(&self.window, palette);
        crate::ui::text::retint_log(&self.factory.log, dark);
        crate::ui::text::retint_log(&self.xmodem.log, dark);
        crate::ui::text::retint_log(&self.cloud.chat_log, dark);
        crate::ui::text::retint_log(&self.cloud.frame_log, dark);
        self.apply_command_table_theme();
    }

    /// 重新枚举两路串口并优先选择 ESP32 原生 USB。
    fn refresh_ports(&self) {
        let ports = crate::serial::list_ports().unwrap_or_default();
        let serial_choice = win32::control_text(&self.monitor.port.handle); // 无原生 USB 时保留用户选择。
        let mcu_choice = win32::control_text(&self.xmodem.port.handle); // MCU 用独立串口，不被 ESP32 的选择覆盖。
        let native = crate::serial::find_esp32_port(&ports);
        let names: Vec<_> = ports.into_iter().map(|info| info.port_name).collect(); // 两个列表来自同一次枚举。
        for (combo, preferred) in [(&self.monitor.port, native.as_deref().unwrap_or(&serial_choice)), (&self.xmodem.port, mcu_choice.as_str())]
        {
            let index = names.iter().position(|name| name == preferred).or_else(|| (!names.is_empty()).then_some(0)); // 必须精确匹配 COM1 与 COM10。
            combo.set_collection(names.clone());
            combo.set_selection(index);
        }
    }

    /// 主线程分批消费后台事件，单次不让日志洪水阻塞窗口操作。
    fn drain_events(&self) {
        if self.draining_events.replace(true) {
            return;
        }
        let receiver = self.events.receiver();
        crate::events::notice_received();
        let mut stream = receiver.try_iter().take(EVENTS_PER_TICK).peekable(); // 保留控制事件和日志的原始先后次序。
        while let Some(event) = stream.next()
        {
            // 仅合并连续日志；控制事件必须在它前面的日志显示后再执行。
            if let UiEvent::Serial(crate::events::SerialEvent::Log { level, text, record }) = event // 同批共用一种落盘规则。
            {
                let tail = std::iter::from_fn(|| // 本批后续的同类日志，遇到其他类型即停。
                {
                    match stream.next_if(|next| matches!(next, UiEvent::Serial(crate::events::SerialEvent::Log { record: next_record, .. }) if *next_record == record))
                    {
                        Some(UiEvent::Serial(crate::events::SerialEvent::Log { level, text, .. })) => Some((level, text)),
                        _ => None,
                    }
                });
                self.push_log_lines(std::iter::once((level, text)).chain(tail), record);
            }
            else
            {
                self.dispatch_event(event);
            }
        }
        if self.events.pending() > 0 // 本批到达上限时再投一条异步通知，让出窗口消息循环。
        {
            crate::events::notify();
        }
        self.process_monitor_timers();
        self.adjust_timer_interval();
        self.draining_events.set(false);
    }

    /// 活跃时保持低延迟，空闲时降低定时唤醒频率；攒着日志待绘制时也要靠节拍收尾。
    pub(super) fn adjust_timer_interval(&self) {
        let busy = self.monitor_runtime.borrow().search_changed.is_some()
            || self.monitor_runtime.borrow().pending_first.is_some() // 还有日志没画到控件，需要节拍收尾。
            || !self.events.receiver().is_empty()
            || self.serial.borrow().query().active
            || self.build.borrow().is_running()
            || self.ota_controller.borrow().is_running()
            || self.factory_controller.borrow().is_running()
            || self.audio_busy.get()
            || self.record_active.get()
            || self.xmodem_controller.snapshot().running();
        let Ok(cloud) = self.cloud_controller.try_borrow() else {
            return;
        };
        let cloud = cloud.snapshot();
        let active = busy || cloud.connected || cloud.connecting;
        if !active {
            if let Some(mut ticker) = self.ticker.borrow_mut().take() {
                ticker.stop();
                self.update_status_metrics(true);
            }
            return;
        }
        if self.ticker.borrow().is_none() {
            self.ensure_ticker();
        }
        if let Some(ticker) = self.ticker.borrow().as_ref() {
            // 云连接和检索防抖需短节拍；单纯连接串口时数据自带 Notice，只按状态栏周期采样。
            let fast = cloud.connected || cloud.connecting || self.monitor_runtime.borrow().search_changed.is_some()
                || self.monitor_runtime.borrow().pending_first.is_some() // 有日志待绘制时用短节拍收尾。
                || self.xmodem_controller.is_open();
            ticker.set_interval(if fast { 50 } else { 500 });
        }
    }

    /// 有工作时创建节拍线程，空闲时由 adjust_timer_interval 停止。
    fn ensure_ticker(&self) {
        if self.ticker.borrow().is_none() {
            *self.ticker.borrow_mut() = Some(crate::ticker::UiTicker::new(
                crate::events::PostedNoticeSender::new(&self.ui_notice),
            ));
        }
    }

    /// 将后台事件路由到所属页面；具体行为在各页面控制器中完成。
    fn dispatch_event(&self, event: UiEvent) {
        match event {
            UiEvent::Serial(_) => self.on_serial_event(event),
            UiEvent::Task(_) => self.on_task_event(event),
            UiEvent::Cloud(_) => self.on_cloud_event(event),
            UiEvent::Audio { .. } => self.on_audio_event(event),
            UiEvent::Xmodem { .. } => self.on_xmodem_event(event),
        }
    }

    /// 关闭所有后台资源后结束消息循环。
    fn shutdown(&self) {
        if let Some(ticker) = self.ticker.borrow_mut().as_mut() {
            ticker.stop();
        }
        self.stop_loop_send();
        self.shutdown_audio();
        self.shutdown_factory();
        self.shutdown_upgrades();
        self.shutdown_cloud();
        self.shutdown_serial();
        if let Some(handler) = self.curve_handler.borrow_mut().take() {
            nwg::unbind_event_handler(&handler);
        }
        for handler in self.scroll_handlers.borrow_mut().drain(..)
        {
            let _ = nwg::unbind_raw_event_handler(&handler);
        }
        if let Some(handler) = self.command_table_handler.borrow_mut().take()
        {
            let _ = nwg::unbind_raw_event_handler(&handler);
        }
        nwg::stop_thread_dispatch();
    }
}

/// 向主分栏加入固定宽控件。
fn add_body_child<C>(layout: &nwg::FlexboxLayout, control: C, width: f32)
where
    C: Into<nwg::ControlHandle>,
{
    let style = nwg::stretch::style::Style {
        size: Size { width: D::Points(width), height: D::Auto },
        ..Default::default()
    };
    let _ = layout.add_child(control, style);
}

/// 向主分栏加入吃掉剩余宽度的控件。
fn add_growing_child<C>(layout: &nwg::FlexboxLayout, control: C)
where
    C: Into<nwg::ControlHandle>,
{
    let style = nwg::stretch::style::Style {
        flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Auto },
        ..Default::default()
    };
    let _ = layout.add_child(control, style);
}

#[path = "app_monitor.rs"]
mod monitor_actions;
#[path = "app_serial.rs"]
mod serial_actions;
#[path = "app_events.rs"]
mod event_actions;
#[path = "app_bindings.rs"]
mod workflow_bindings;
#[path = "app_audio.rs"]
mod audio_actions;
#[path = "app_factory.rs"]
mod factory_actions;
#[path = "app_upgrade.rs"]
mod upgrade_actions;
#[path = "app_cloud.rs"]
mod cloud_actions;
#[path = "app_curve.rs"]
mod curve_actions;
#[path = "app_split.rs"]
mod split_actions;
