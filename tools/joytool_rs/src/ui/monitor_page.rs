/* ========================== MonitorPage 框架卡 ==========================
 * 职责：监视页控件与 Flexbox 布局，不处理串口、文件和发送业务。
 *
 * 来源（入口 2）             关键链路（本模块）                         去向（出口 1）
 * ① root partial ─► build_partial ─► 创建控件/布局 ─► pub 控件事件字段
 * ② root 调用 init ─► init_command_table ─► 写入表头/默认文本 ─► 已初始化页面
 *
 * 日志区 ─► root_layout ─► content_layout ─► log_layout ─► log
 * 发送面板 ─[root 调 set_send_panel_visible]─► content_layout ─► send_layout
 * 时序：root 构建 → init → root 绑定事件 → root 读写 pub 控件
 * 文件职责：monitor_page.rs 只声明监视页 UI、固定行高和初始值。
 * ==================================================================== */

use native_windows_derive::NwgPartial;
use native_windows_gui as nwg;
use std::cell::RefCell;
use super::splitter::{SplitDirection, Splitter};
use nwg::stretch::{
    geometry::{Rect, Size},
    style::{AlignItems, Dimension as D, FlexDirection},
};

const LOG_MIN_WIDTH: f32 = 340.0;
const CONTROL_HEIGHT: f32 = 30.0;
const HEADER_HEIGHT: f32 = 38.0;
const SETTINGS_HEIGHT: f32 = 40.0;
const SETTINGS_CARD_HEIGHT: f32 = 140.0;

const ZERO_RECT: Rect<D> = Rect {
    start: D::Points(0.0),
    end: D::Points(0.0),
    top: D::Points(0.0),
    bottom: D::Points(0.0),
};
const PAGE_PADDING: Rect<D> = Rect {
    start: D::Points(16.0),
    end: D::Points(16.0),
    top: D::Points(16.0),
    bottom: D::Points(16.0),
};
const CARD_PADDING: Rect<D> = Rect {
    start: D::Points(12.0),
    end: D::Points(12.0),
    top: D::Points(8.0),
    bottom: D::Points(12.0),
};
const SETTINGS_PADDING: Rect<D> = Rect {
    start: D::Points(12.0),
    end: D::Points(12.0),
    top: D::Points(4.0),
    bottom: D::Points(4.0),
};
const RIGHT_XS: Rect<D> = Rect {
    start: D::Points(0.0),
    end: D::Points(4.0),
    top: D::Points(0.0),
    bottom: D::Points(0.0),
};
const TOP_XS: Rect<D> = Rect {
    start: D::Points(0.0),
    end: D::Points(0.0),
    top: D::Points(4.0),
    bottom: D::Points(0.0),
};
const TOP_SM: Rect<D> = Rect {
    start: D::Points(0.0),
    end: D::Points(0.0),
    top: D::Points(8.0),
    bottom: D::Points(0.0),
};

const GROW_SIZE: Size<D> = Size {
    width: D::Auto,
    height: D::Auto,
};
const FILL_ROW: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Points(HEADER_HEIGHT),
};
const SETTINGS_ROW: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Points(SETTINGS_HEIGHT),
};
const SETTINGS_CARD: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Points(SETTINGS_CARD_HEIGHT),
};
const LOG_CARD_SIZE: Size<D> = Size {
    width: D::Auto,
    height: D::Auto,
};
const LOG_CARD_MIN: Size<D> = Size {
    width: D::Points(LOG_MIN_WIDTH),
    height: D::Points(160.0),
};
const INPUT_SIZE: Size<D> = Size {
    width: D::Auto,
    height: D::Points(CONTROL_HEIGHT),
};
const BUTTON_SIZE: Size<D> = Size {
    width: D::Points(88.0),
    height: D::Points(CONTROL_HEIGHT),
};
const SMALL_BUTTON_SIZE: Size<D> = Size {
    width: D::Points(64.0),
    height: D::Points(CONTROL_HEIGHT),
};
const WIDE_BUTTON_SIZE: Size<D> = Size {
    width: D::Points(110.0),
    height: D::Points(CONTROL_HEIGHT),
};
const PANEL_BUTTON_SIZE: Size<D> = Size {
    width: D::Points(140.0),
    height: D::Points(CONTROL_HEIGHT),
};
const CAPTION_SIZE: Size<D> = Size {
    width: D::Points(64.0),
    height: D::Points(CONTROL_HEIGHT),
};
const SHORT_CAPTION_SIZE: Size<D> = Size {
    width: D::Points(48.0),
    height: D::Points(CONTROL_HEIGHT),
};
const CHECK_SIZE: Size<D> = Size {
    width: D::Points(100.0),
    height: D::Points(CONTROL_HEIGHT),
};
const ONLY_MATCH_CHECK_SIZE: Size<D> = Size {
    width: D::Points(120.0),
    height: D::Points(CONTROL_HEIGHT),
};
const AUTOSCROLL_CHECK_SIZE: Size<D> = Size {
    width: D::Points(140.0),
    height: D::Points(CONTROL_HEIGHT),
};
const OPEN_LOG_BUTTON_SIZE: Size<D> = Size {
    width: D::Points(100.0),
    height: D::Points(CONTROL_HEIGHT),
};
const LEVEL_CHECK_SIZE: Size<D> = Size {
    width: D::Points(110.0),
    height: D::Points(CONTROL_HEIGHT),
};
const RAW_CHECK_SIZE: Size<D> = Size {
    width: D::Points(140.0),
    height: D::Points(CONTROL_HEIGHT),
};
const SEARCH_STEP_SIZE: Size<D> = Size {
    width: D::Points(40.0),
    height: D::Points(CONTROL_HEIGHT),
};
const COMBO_SIZE: Size<D> = Size {
    width: D::Points(120.0),
    height: D::Points(CONTROL_HEIGHT),
};
const SEARCH_SIZE: Size<D> = Size {
    width: D::Points(160.0),
    height: D::Points(CONTROL_HEIGHT),
};
const MATCH_SIZE: Size<D> = Size {
    width: D::Points(56.0),
    height: D::Points(CONTROL_HEIGHT),
};

const COMMAND_COLUMNS: [(&str, i32, bool); 5] = [
    ("循环", 44, true),
    ("HEX", 44, true),
    ("数据", 280, false),
    ("备注", 120, false),
    ("延时ms", 56, true),
];

#[derive(Default, NwgPartial)]
pub struct MonitorPage
{
    /// 页面根容器，供 root 嵌入父 Frame。
    #[nwg_control(flags: "VISIBLE")]
    pub frame: nwg::Frame,

    /// 日志等宽字体。
    #[nwg_resource(family: "Consolas", size: 18)]
    pub log_font: nwg::Font,

    /// 页面纵向布局，上部伸缩、设置区固定三行。
    #[nwg_layout(parent: frame, flex_direction: FlexDirection::Column, padding: PAGE_PADDING)]
    pub root_layout: nwg::FlexboxLayout,

    /// 上部日志与发送面板所在行。
    #[nwg_control(parent: frame, flags: "VISIBLE")]
    #[nwg_layout_item(layout: root_layout, flex_grow: 1.0, size: GROW_SIZE)]
    pub content_row: nwg::Frame,

    /// 上部横向布局，发送面板展开时插入右侧。
    #[nwg_layout(parent: content_row, flex_direction: FlexDirection::Row, padding: ZERO_RECT)]
    pub content_layout: nwg::FlexboxLayout,

    /// 日志卡片容器，无额外边框。
    #[nwg_control(parent: content_row, flags: "VISIBLE")]
    #[nwg_layout_item(layout: content_layout, flex_grow: 1.0, size: LOG_CARD_SIZE,
        min_size: LOG_CARD_MIN)]
    pub log_card: nwg::Frame,

    /// 日志标题与日志体的纵向布局。
    #[nwg_layout(parent: log_card, flex_direction: FlexDirection::Column, padding: CARD_PADDING)]
    pub log_layout: nwg::FlexboxLayout,

    /// 日志与发送面板之间的拖动手柄，默认隐藏。
    #[nwg_control(parent: content_row, flags: "NONE")]
    pub split_handle: nwg::Frame,
    /// 日志/发送面板分栏状态。
    pub split: RefCell<Splitter>,

    /// 日志标题栏。
    #[nwg_control(parent: log_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: log_layout, size: FILL_ROW)]
    pub log_header: nwg::Frame,

    /// 日志标题栏横向布局。
    #[nwg_layout(parent: log_header, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center, padding: ZERO_RECT)]
    pub log_header_layout: nwg::FlexboxLayout,

    /// 日志标题，伸缩以把动作按钮推到右侧。
    #[nwg_control(parent: log_header, text: "日志输出", v_align: VTextAlign::Center)]
    #[nwg_layout_item(layout: log_header_layout, flex_grow: 1.0, size: INPUT_SIZE)]
    pub log_title: nwg::Label,

    /// 只显示搜索匹配行。
    #[nwg_control(parent: log_header, text: "仅匹配", check_state: CheckBoxState::Unchecked)]
    #[nwg_layout_item(layout: log_header_layout, size: ONLY_MATCH_CHECK_SIZE, margin: RIGHT_XS)]
    pub only_match_check: nwg::CheckBox,

    /// 新日志到达时自动滚到底部。
    #[nwg_control(parent: log_header, text: "自动滚动", check_state: CheckBoxState::Checked)]
    #[nwg_layout_item(layout: log_header_layout, size: AUTOSCROLL_CHECK_SIZE, margin: RIGHT_XS)]
    pub autoscroll_check: nwg::CheckBox,

    /// 暂停或继续日志显示。
    #[nwg_control(parent: log_header, text: "暂停")]
    #[nwg_layout_item(layout: log_header_layout, size: SMALL_BUTTON_SIZE, margin: RIGHT_XS)]
    pub pause_button: nwg::Button,

    /// 清空日志视图。
    #[nwg_control(parent: log_header, text: "清屏")]
    #[nwg_layout_item(layout: log_header_layout, size: SMALL_BUTTON_SIZE, margin: RIGHT_XS)]
    pub clear_button: nwg::Button,

    /// 打开日志文件。
    #[nwg_control(parent: log_header, text: "打开日志")]
    #[nwg_layout_item(layout: log_header_layout, size: OPEN_LOG_BUTTON_SIZE, margin: RIGHT_XS)]
    pub open_log_button: nwg::Button,

    /// 展开或收起右侧发送面板。
    #[nwg_control(parent: log_header, text: "显示发送面板")]
    #[nwg_layout_item(layout: log_header_layout, size: PANEL_BUTTON_SIZE)]
    pub toggle_send_panel_button: nwg::Button,

    /// 串口日志显示框，由 root 写入内容。
    #[nwg_control(parent: log_card, font: Some(&data.log_font), readonly: true,
        flags: "VSCROLL|AUTOVSCROLL|VISIBLE|TAB_STOP|SAVE_SELECTION")]
    #[nwg_layout_item(layout: log_layout, flex_grow: 1.0, size: GROW_SIZE, margin: TOP_XS)]
    pub log: nwg::RichTextBox,

    /// 右侧发送面板，初始不参与布局且不可见。
    #[nwg_control(parent: content_row, flags: "NONE")]
    pub send_panel: nwg::Frame,

    /// 发送面板纵向布局。
    #[nwg_layout(parent: send_panel, flex_direction: FlexDirection::Column, padding: CARD_PADDING)]
    pub send_layout: nwg::FlexboxLayout,

    /// 自由发送行。
    #[nwg_control(parent: send_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: send_layout, size: FILL_ROW)]
    pub free_send_row: nwg::Frame,

    /// 自由发送行横向布局。
    #[nwg_layout(parent: free_send_row, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center, padding: ZERO_RECT)]
    pub free_send_layout: nwg::FlexboxLayout,

    /// 自由发送标题。
    #[nwg_control(parent: free_send_row, text: "串口发送", v_align: VTextAlign::Center)]
    #[nwg_layout_item(layout: free_send_layout, size: CAPTION_SIZE, margin: RIGHT_XS)]
    pub free_send_title: nwg::Label,

    /// 自由发送数据输入框。
    #[nwg_control(parent: free_send_row)]
    #[nwg_layout_item(layout: free_send_layout, flex_grow: 1.0, size: INPUT_SIZE,
        margin: RIGHT_XS)]
    pub free_send_input: nwg::TextInput,

    /// 自由发送按 HEX 解析。
    #[nwg_control(parent: free_send_row, text: "HEX", check_state: CheckBoxState::Checked)]
    #[nwg_layout_item(layout: free_send_layout, size: SMALL_BUTTON_SIZE, margin: RIGHT_XS)]
    pub free_hex_check: nwg::CheckBox,

    /// 文本发送末尾追加 CRLF。
    #[nwg_control(parent: free_send_row, text: "加\\r\\n", check_state: CheckBoxState::Unchecked)]
    #[nwg_layout_item(layout: free_send_layout, size: CHECK_SIZE, margin: RIGHT_XS)]
    pub free_crlf_check: nwg::CheckBox,

    /// 发送自由输入的数据。
    #[nwg_control(parent: free_send_row, text: "发送")]
    #[nwg_layout_item(layout: free_send_layout, size: SMALL_BUTTON_SIZE)]
    pub free_send_button: nwg::Button,

    /// 五列命令表，行数据由 root 维护。
    #[nwg_control(parent: send_panel, list_style: nwg::ListViewStyle::Detailed,
        ex_flags: nwg::ListViewExFlags::GRID | nwg::ListViewExFlags::FULL_ROW_SELECT)]
    #[nwg_layout_item(layout: send_layout, flex_grow: 1.0, size: GROW_SIZE, margin: TOP_XS)]
    pub command_table: nwg::ListView,

    /// 选中行数据编辑行。
    #[nwg_control(parent: send_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: send_layout, size: FILL_ROW, margin: TOP_SM)]
    pub edit_top_row: nwg::Frame,

    /// 选中行数据编辑区横向布局。
    #[nwg_layout(parent: edit_top_row, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center, padding: ZERO_RECT)]
    pub edit_top_layout: nwg::FlexboxLayout,

    /// 选中行编辑标题。
    #[nwg_control(parent: edit_top_row, text: "选中行", v_align: VTextAlign::Center)]
    #[nwg_layout_item(layout: edit_top_layout, size: CAPTION_SIZE, margin: RIGHT_XS)]
    pub selected_row_label: nwg::Label,

    /// 当前行是否参与循环发送。
    #[nwg_control(parent: edit_top_row, text: "循环", check_state: CheckBoxState::Unchecked)]
    #[nwg_layout_item(layout: edit_top_layout, size: SMALL_BUTTON_SIZE, margin: RIGHT_XS)]
    pub edit_loop_check: nwg::CheckBox,

    /// 当前行数据是否按 HEX 解析。
    #[nwg_control(parent: edit_top_row, text: "HEX", check_state: CheckBoxState::Checked)]
    #[nwg_layout_item(layout: edit_top_layout, size: SMALL_BUTTON_SIZE, margin: RIGHT_XS)]
    pub edit_hex_check: nwg::CheckBox,

    /// 当前行数据编辑框。
    #[nwg_control(parent: edit_top_row)]
    #[nwg_layout_item(layout: edit_top_layout, flex_grow: 1.0, size: INPUT_SIZE,
        margin: RIGHT_XS)]
    pub edit_data_input: nwg::TextInput,

    /// 发送命令表选中行。
    #[nwg_control(parent: edit_top_row, text: "发送本行")]
    #[nwg_layout_item(layout: edit_top_layout, size: BUTTON_SIZE)]
    pub send_row_button: nwg::Button,

    /// 备注与延时编辑行。
    #[nwg_control(parent: send_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: send_layout, size: FILL_ROW, margin: TOP_XS)]
    pub edit_bottom_row: nwg::Frame,

    /// 备注与延时编辑区横向布局。
    #[nwg_layout(parent: edit_bottom_row, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center, padding: ZERO_RECT)]
    pub edit_bottom_layout: nwg::FlexboxLayout,

    /// 备注字段标题。
    #[nwg_control(parent: edit_bottom_row, text: "备注", v_align: VTextAlign::Center)]
    #[nwg_layout_item(layout: edit_bottom_layout, size: SHORT_CAPTION_SIZE, margin: RIGHT_XS)]
    pub note_label: nwg::Label,

    /// 当前行备注编辑框。
    #[nwg_control(parent: edit_bottom_row)]
    #[nwg_layout_item(layout: edit_bottom_layout, flex_grow: 1.0, size: INPUT_SIZE,
        margin: RIGHT_XS)]
    pub edit_note_input: nwg::TextInput,

    /// 延时字段标题。
    #[nwg_control(parent: edit_bottom_row, text: "延时 ms", v_align: VTextAlign::Center)]
    #[nwg_layout_item(layout: edit_bottom_layout, size: CAPTION_SIZE, margin: RIGHT_XS)]
    pub delay_label: nwg::Label,

    /// 当前行循环间隔，单位 ms。
    #[nwg_control(parent: edit_bottom_row, flags: "NUMBER|VISIBLE|TAB_STOP")]
    #[nwg_layout_item(layout: edit_bottom_layout, size: BUTTON_SIZE, margin: RIGHT_XS)]
    pub edit_delay_input: nwg::TextInput,

    /// 删除命令表选中行。
    #[nwg_control(parent: edit_bottom_row, text: "删除")]
    #[nwg_layout_item(layout: edit_bottom_layout, size: SMALL_BUTTON_SIZE)]
    pub delete_row_button: nwg::Button,

    /// 命令表操作按钮行。
    #[nwg_control(parent: send_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: send_layout, size: FILL_ROW, margin: TOP_XS)]
    pub command_bottom_row: nwg::Frame,

    /// 命令表操作按钮横向布局。
    #[nwg_layout(parent: command_bottom_row, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center, padding: ZERO_RECT)]
    pub command_bottom_layout: nwg::FlexboxLayout,

    /// 添加命令行。
    #[nwg_control(parent: command_bottom_row, text: "＋添加")]
    #[nwg_layout_item(layout: command_bottom_layout, size: BUTTON_SIZE, margin: RIGHT_XS)]
    pub add_row_button: nwg::Button,

    /// 保存命令表。
    #[nwg_control(parent: command_bottom_row, text: "保存")]
    #[nwg_layout_item(layout: command_bottom_layout, size: SMALL_BUTTON_SIZE, margin: RIGHT_XS)]
    pub save_commands_button: nwg::Button,

    /// 从 sscom ini 导入命令。
    #[nwg_control(parent: command_bottom_row, text: "导入 ini")]
    #[nwg_layout_item(layout: command_bottom_layout, size: BUTTON_SIZE, margin: RIGHT_XS)]
    pub import_ini_button: nwg::Button,

    /// 循环发送说明。
    #[nwg_control(parent: command_bottom_row, text: "勾选「循环」列反复发",
        v_align: VTextAlign::Center)]
    #[nwg_layout_item(layout: command_bottom_layout, flex_grow: 1.0, size: INPUT_SIZE,
        margin: RIGHT_XS)]
    pub loop_hint_label: nwg::Label,

    /// 启动或停止循环发送。
    #[nwg_control(parent: command_bottom_row, text: "循环发送")]
    #[nwg_layout_item(layout: command_bottom_layout, size: BUTTON_SIZE)]
    pub loop_send_button: nwg::Button,

    /// 第一行设置：串口连接。
    #[nwg_control(parent: frame, flags: "VISIBLE")]
    #[nwg_layout_item(layout: root_layout, size: SETTINGS_CARD, margin: TOP_SM)]
    pub settings_card: nwg::Frame,

    /// 设置卡纵向布局，三行设置共用一张卡片。
    #[nwg_layout(parent: settings_card, flex_direction: FlexDirection::Column,
        auto_spacing: Some(2), padding: CARD_PADDING)]
    pub settings_layout: nwg::FlexboxLayout,

    /// 第一行设置：串口连接。
    #[nwg_control(parent: settings_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: settings_layout, size: SETTINGS_ROW)]
    pub connection_row: nwg::Frame,

    /// 串口连接行横向布局。
    #[nwg_layout(parent: connection_row, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center, padding: SETTINGS_PADDING)]
    pub connection_layout: nwg::FlexboxLayout,

    /// 端口字段标题。
    #[nwg_control(parent: connection_row, text: "端口", v_align: VTextAlign::Center)]
    #[nwg_layout_item(layout: connection_layout, size: SHORT_CAPTION_SIZE, margin: RIGHT_XS)]
    pub port_label: nwg::Label,

    /// 串口端口下拉框，选项由 root 刷新。
    #[nwg_control(parent: connection_row)]
    #[nwg_layout_item(layout: connection_layout, size: COMBO_SIZE, margin: RIGHT_XS)]
    pub port: nwg::ComboBox<String>,

    /// 刷新串口列表。
    #[nwg_control(parent: connection_row, text: "刷新")]
    #[nwg_layout_item(layout: connection_layout, size: SMALL_BUTTON_SIZE, margin: RIGHT_XS)]
    pub refresh_ports_button: nwg::Button,

    /// 波特率字段标题。
    #[nwg_control(parent: connection_row, text: "波特率", v_align: VTextAlign::Center)]
    #[nwg_layout_item(layout: connection_layout, size: CAPTION_SIZE, margin: RIGHT_XS)]
    pub baud_label: nwg::Label,

    /// 波特率下拉框，默认 115200。
    #[nwg_control(parent: connection_row, selected_index: Some(0),
        collection: vec!["115200", "74880", "230400", "460800", "921600"])]
    #[nwg_layout_item(layout: connection_layout, size: COMBO_SIZE, margin: RIGHT_XS)]
    pub baud_combo: nwg::ComboBox<&'static str>,

    /// 连接或断开串口。
    #[nwg_control(parent: connection_row, text: "连接")]
    #[nwg_layout_item(layout: connection_layout, size: SMALL_BUTTON_SIZE, margin: RIGHT_XS)]
    pub connect_button: nwg::Button,

    /// 连接串口后是否复位设备。
    #[nwg_control(parent: connection_row, text: "连接时复位",
        check_state: CheckBoxState::Unchecked)]
    #[nwg_layout_item(layout: connection_layout, size: PANEL_BUTTON_SIZE)]
    pub reset_on_connect_check: nwg::CheckBox,

    /// 第二行设置：工程、编译烧录与日志路径。
    #[nwg_control(parent: settings_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: settings_layout, size: SETTINGS_ROW)]
    pub paths_row: nwg::Frame,

    /// 工程与日志路径行横向布局。
    #[nwg_layout(parent: paths_row, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center, padding: SETTINGS_PADDING)]
    pub paths_layout: nwg::FlexboxLayout,

    /// 工程目录字段标题。
    #[nwg_control(parent: paths_row, text: "工程目录", v_align: VTextAlign::Center)]
    #[nwg_layout_item(layout: paths_layout, size: CAPTION_SIZE, margin: RIGHT_XS)]
    pub project_label: nwg::Label,

    /// 工程目录输入框，留空表示默认目录。
    #[nwg_control(parent: paths_row)]
    #[nwg_layout_item(layout: paths_layout, flex_grow: 1.0, size: INPUT_SIZE, margin: RIGHT_XS)]
    pub project_dir_input: nwg::TextInput,

    /// 选择工程目录。
    #[nwg_control(parent: paths_row, text: "选择目录")]
    #[nwg_layout_item(layout: paths_layout, size: BUTTON_SIZE, margin: RIGHT_XS)]
    pub choose_directory_button: nwg::Button,

    /// 编译工程。
    #[nwg_control(parent: paths_row, text: "编译")]
    #[nwg_layout_item(layout: paths_layout, size: SMALL_BUTTON_SIZE, margin: RIGHT_XS)]
    pub build_button: nwg::Button,

    /// 烧录工程。
    #[nwg_control(parent: paths_row, text: "烧录")]
    #[nwg_layout_item(layout: paths_layout, size: SMALL_BUTTON_SIZE, margin: RIGHT_XS)]
    pub flash_button: nwg::Button,

    /// 依次编译并烧录工程。
    #[nwg_control(parent: paths_row, text: "编译+烧录")]
    #[nwg_layout_item(layout: paths_layout, size: WIDE_BUTTON_SIZE, margin: RIGHT_XS)]
    pub build_flash_button: nwg::Button,

    /// 日志文件字段标题。
    #[nwg_control(parent: paths_row, text: "日志文件", v_align: VTextAlign::Center)]
    #[nwg_layout_item(layout: paths_layout, size: CAPTION_SIZE, margin: RIGHT_XS)]
    pub log_file_label: nwg::Label,

    /// 当前日志文件完整路径，可选择复制但不能编辑。
    #[nwg_control(parent: paths_row, readonly: true)]
    #[nwg_layout_item(layout: paths_layout, flex_grow: 1.0, size: INPUT_SIZE, margin: RIGHT_XS)]
    pub log_file_input: nwg::TextInput,

    /// 复制当前日志文件路径。
    #[nwg_control(parent: paths_row, text: "复制")]
    #[nwg_layout_item(layout: paths_layout, size: SMALL_BUTTON_SIZE)]
    pub copy_log_path_button: nwg::Button,

    /// 第三行设置：日志等级过滤与搜索。
    #[nwg_control(parent: settings_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: settings_layout, size: SETTINGS_ROW)]
    pub filter_row: nwg::Frame,

    /// 等级过滤与搜索行横向布局。
    #[nwg_layout(parent: filter_row, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center, padding: SETTINGS_PADDING)]
    pub filter_layout: nwg::FlexboxLayout,

    /// 日志等级字段标题。
    #[nwg_control(parent: filter_row, text: "显示等级", v_align: VTextAlign::Center)]
    #[nwg_layout_item(layout: filter_layout, size: CAPTION_SIZE, margin: RIGHT_XS)]
    pub level_label: nwg::Label,

    /// Verbose 日志过滤，默认关闭。
    #[nwg_control(parent: filter_row, text: "V 详细", check_state: CheckBoxState::Unchecked)]
    #[nwg_layout_item(layout: filter_layout, size: LEVEL_CHECK_SIZE, margin: RIGHT_XS)]
    pub level_v_check: nwg::CheckBox,

    /// Debug 日志过滤，默认开启。
    #[nwg_control(parent: filter_row, text: "D 调试", check_state: CheckBoxState::Checked)]
    #[nwg_layout_item(layout: filter_layout, size: LEVEL_CHECK_SIZE, margin: RIGHT_XS)]
    pub level_d_check: nwg::CheckBox,

    /// Info 日志过滤，默认开启。
    #[nwg_control(parent: filter_row, text: "I 信息", check_state: CheckBoxState::Checked)]
    #[nwg_layout_item(layout: filter_layout, size: LEVEL_CHECK_SIZE, margin: RIGHT_XS)]
    pub level_i_check: nwg::CheckBox,

    /// Warning 日志过滤，默认开启。
    #[nwg_control(parent: filter_row, text: "W 警告", check_state: CheckBoxState::Checked)]
    #[nwg_layout_item(layout: filter_layout, size: LEVEL_CHECK_SIZE, margin: RIGHT_XS)]
    pub level_w_check: nwg::CheckBox,

    /// Error 日志过滤，默认开启。
    #[nwg_control(parent: filter_row, text: "E 错误", check_state: CheckBoxState::Checked)]
    #[nwg_layout_item(layout: filter_layout, size: LEVEL_CHECK_SIZE, margin: RIGHT_XS)]
    pub level_e_check: nwg::CheckBox,

    /// 未识别等级日志过滤，默认开启。
    #[nwg_control(parent: filter_row, text: "RAW 原始", check_state: CheckBoxState::Checked)]
    #[nwg_layout_item(layout: filter_layout, size: RAW_CHECK_SIZE, margin: RIGHT_XS)]
    pub level_raw_check: nwg::CheckBox,

    /// 搜索字段标题。
    #[nwg_control(parent: filter_row, text: "搜索", v_align: VTextAlign::Center)]
    #[nwg_layout_item(layout: filter_layout, size: SHORT_CAPTION_SIZE, margin: RIGHT_XS)]
    pub search_label: nwg::Label,

    /// 日志搜索文本。
    #[nwg_control(parent: filter_row)]
    #[nwg_layout_item(layout: filter_layout, size: SEARCH_SIZE, margin: RIGHT_XS)]
    pub search_input: nwg::TextInput,

    /// 跳到上一个匹配项。
    #[nwg_control(parent: filter_row, text: "上")]
    #[nwg_layout_item(layout: filter_layout, size: SEARCH_STEP_SIZE, margin: RIGHT_XS)]
    pub search_prev_button: nwg::Button,

    /// 跳到下一个匹配项。
    #[nwg_control(parent: filter_row, text: "下")]
    #[nwg_layout_item(layout: filter_layout, size: SEARCH_STEP_SIZE, margin: RIGHT_XS)]
    pub search_next_button: nwg::Button,

    /// 当前匹配序号与总匹配数。
    #[nwg_control(parent: filter_row, text: "0/0", h_align: HTextAlign::Center,
        v_align: VTextAlign::Center)]
    #[nwg_layout_item(layout: filter_layout, size: MATCH_SIZE)]
    pub match_count_label: nwg::Label,
}

impl MonitorPage
{
    /// 初始化命令表表头、默认文本和发送面板显隐；调用者须在控件构建后调用，无返回值。
    pub fn init(&self)
    {
        self.log.set_limit(i32::MAX as usize); // 模型限制总行数，不让 RichEdit 默认字符数截断日志。
        self.init_command_table();
        self.log_file_input.set_text("未在记录日志 (连接串口后自动生成)");
        self.match_count_label.set_text("0/0");
        self.edit_delay_input.set_text("1000");
        *self.split.borrow_mut() = Splitter::new(SplitDirection::Horizontal, 0.56, 340.0, 520.0);
        self.set_send_panel_visible(false);
    }

    /// 显示或隐藏发送面板；手柄与面板一起显隐，比例保持用户拖动结果。
    pub fn set_send_panel_visible(&self, visible: bool)
    {
        let is_shown = self.content_layout.has_child(&self.send_panel);
        if visible == is_shown
        {
            return;
        }
        self.send_panel.set_visible(visible);
        self.toggle_send_panel_button.set_text(if visible { "隐藏发送面板" } else { "显示发送面板" });
        let total = self.content_row.size().0 as f32;
        self.split.borrow_mut().apply(
            &self.content_layout,
            &self.log_card,
            &self.split_handle,
            &self.send_panel,
            total,
            visible,
        );
    }

    /// 按 Python 命令表顺序创建五列表头，并设置与原界面一致的列宽。
    fn init_command_table(&self)
    {
        let scale = crate::ui::kit::scale(); // 列宽跟随 DPI，避免 150% 下表头和内容被截断。
        for (index, (title, width, centered)) in COMMAND_COLUMNS.iter().enumerate()
        {
            let format = if *centered
            {
                nwg::ListViewColumnFlags::CENTER
            }
            else
            {
                nwg::ListViewColumnFlags::LEFT
            };
            self.command_table.insert_column(nwg::InsertListViewColumn {
                index: Some(index as i32),
                fmt: Some(format),
                width: Some((*width as f32 * scale) as i32),
                text: Some((*title).to_string()),
            });
        }

        self.command_table.set_headers_enabled(true);
    }
}
