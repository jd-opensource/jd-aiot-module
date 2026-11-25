/* ========================= XmodemPage 框架卡 ========================
 * 职责：提供第二路串口、异常模拟、接收进度与日志控件，不处理传输业务。
 *
 * 来源（入口 2）             关键链路（本模块）                     去向（出口 2）
 * ① root PartialUi ─► NwgPartial 构建 ─► layout ─► 控件树 ─► root 页面容器
 * ② root 调用 init ─► 设置串口/状态/按钮初值 ─► pub 控件字段
 *
 * root 事件绑定 ─► 串口/停止/六异常/打开目录按钮 ─► root XModem 业务
 * 时序：构建控件 ─► init 初值 ─► root 绑定事件 ─► root 更新公开字段
 * 文件职责：xmodem_page.rs 只声明 MCU XModem 页布局与初始值。
 * ================================================================== */

use native_windows_derive::NwgPartial;
use native_windows_gui as nwg;
use std::cell::RefCell;
use super::splitter::{SplitDirection, Splitter};
use nwg::stretch::{
    geometry::{Rect, Size},
    style::{Dimension as D, FlexDirection},
};

/// 页面四周留白。
const PAGE_PADDING: Rect<D> = Rect {
    start: D::Points(12.0),
    end: D::Points(12.0),
    top: D::Points(12.0),
    bottom: D::Points(12.0),
};
/// 卡片内部留白。
const CARD_PADDING: Rect<D> = Rect {
    start: D::Points(10.0),
    end: D::Points(10.0),
    top: D::Points(8.0),
    bottom: D::Points(8.0),
};
/// 串口与异常模拟卡尺寸。
const CONTROL_PANEL_SIZE: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Points(240.0),
};
/// 普通水平行尺寸。
const ROW_SIZE: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Points(38.0),
};
/// 可扩展面板尺寸。
const PANEL_SIZE: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Auto,
};
/// 普通按钮尺寸。
const BUTTON_SIZE: Size<D> = Size {
    width: D::Points(100.0),
    height: D::Points(32.0),
};
/// 异常模拟按钮尺寸。
const FAULT_BUTTON_SIZE: Size<D> = Size {
    width: D::Points(170.0),
    height: D::Points(32.0),
};
/// 短标签尺寸。
const CAPTION_SIZE: Size<D> = Size {
    width: D::Points(64.0),
    height: D::Points(28.0),
};

#[derive(Default, NwgPartial)]
pub struct XmodemPage {
    /// 页面根布局，上为串口控制，下为接收日志。
    #[nwg_layout(flex_direction: FlexDirection::Column, auto_spacing: Some(8), padding: PAGE_PADDING)]
    pub layout: nwg::FlexboxLayout,

    /// 第二路串口与异常模拟卡。
    #[nwg_control(flags: "VISIBLE")]
    #[nwg_layout_item(layout: layout, size: CONTROL_PANEL_SIZE)]
    pub control_panel: nwg::Frame,
    /// 控制卡纵向布局。
    #[nwg_layout(parent: control_panel, flex_direction: FlexDirection::Column,
        auto_spacing: Some(5), padding: CARD_PADDING)]
    pub control_layout: nwg::FlexboxLayout,

    /// 串口标题与端口状态所在行。
    #[nwg_control(parent: control_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: control_layout, size: ROW_SIZE)]
    pub header_row: nwg::Frame,
    /// 标题行横向布局。
    #[nwg_layout(parent: header_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub header_layout: nwg::FlexboxLayout,
    /// 第二路串口标题。
    #[nwg_control(parent: header_row, text: "MCU 串口 (第二路独立串口)")]
    #[nwg_layout_item(layout: header_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(30.0) })]
    pub title_label: nwg::Label,
    /// 当前端口、波特率或未打开状态。
    #[nwg_control(parent: header_row)]
    #[nwg_layout_item(layout: header_layout,
        size: Size { width: D::Points(300.0), height: D::Points(30.0) })]
    pub port_state_label: nwg::Label,

    /// 第二路串口参数与操作所在行。
    #[nwg_control(parent: control_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: control_layout, size: ROW_SIZE)]
    pub port_row: nwg::Frame,
    /// 串口参数横向布局。
    #[nwg_layout(parent: port_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub port_layout: nwg::FlexboxLayout,
    /// 端口标题。
    #[nwg_control(parent: port_row, text: "端口")]
    #[nwg_layout_item(layout: port_layout, size: CAPTION_SIZE)]
    pub port_label: nwg::Label,
    /// 第二路串口端口选择框，由 root 填充端口。
    #[nwg_control(parent: port_row, collection: Vec::<String>::new())]
    #[nwg_layout_item(layout: port_layout,
        size: Size { width: D::Points(150.0), height: D::Points(28.0) })]
    pub port: nwg::ComboBox<String>,
    /// 刷新端口按钮。
    #[nwg_control(parent: port_row, text: "刷新")]
    #[nwg_layout_item(layout: port_layout,
        size: Size { width: D::Points(70.0), height: D::Points(32.0) })]
    pub refresh_btn: nwg::Button,
    /// 波特率标题。
    #[nwg_control(parent: port_row, text: "波特率")]
    #[nwg_layout_item(layout: port_layout,
        size: Size { width: D::Points(66.0), height: D::Points(28.0) })]
    pub baud_label: nwg::Label,
    /// 五种可选波特率。
    #[nwg_control(parent: port_row,
        collection: vec!["115200", "230400", "460800", "921600", "1000000"],
        selected_index: Some(0))]
    #[nwg_layout_item(layout: port_layout,
        size: Size { width: D::Points(130.0), height: D::Points(28.0) })]
    pub baud_combo: nwg::ComboBox<&'static str>,
    /// 打开/关闭串口共用按钮，打开后自动接收。
    #[nwg_control(parent: port_row)]
    #[nwg_layout_item(layout: port_layout, size: BUTTON_SIZE)]
    pub open_btn: nwg::Button,
    /// 停止接收并关闭串口按钮。
    #[nwg_control(parent: port_row, text: "停止接收")]
    #[nwg_layout_item(layout: port_layout, size: BUTTON_SIZE)]
    pub stop_btn: nwg::Button,

    /// 异常模拟标题与两行按钮容器。
    #[nwg_control(parent: control_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: control_layout,
        size: Size { width: D::Percent(1.0), height: D::Points(100.0) })]
    pub fault_panel: nwg::Frame,
    /// 异常模拟区横向布局。
    #[nwg_layout(parent: fault_panel, flex_direction: FlexDirection::Row, auto_spacing: Some(8))]
    pub fault_layout: nwg::FlexboxLayout,
    /// 异常模拟标题。
    #[nwg_control(parent: fault_panel, text: "异常模拟")]
    #[nwg_layout_item(layout: fault_layout,
        size: Size { width: D::Points(74.0), height: D::Points(30.0) })]
    pub fault_label: nwg::Label,
    /// 两行异常按钮的容器。
    #[nwg_control(parent: fault_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: fault_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Percent(1.0) })]
    pub fault_buttons_panel: nwg::Frame,
    /// 两行异常按钮的纵向布局。
    #[nwg_layout(parent: fault_buttons_panel, flex_direction: FlexDirection::Column, auto_spacing: Some(0))]
    pub fault_buttons_layout: nwg::FlexboxLayout,

    /// 第一行三个异常模拟按钮。
    #[nwg_control(parent: fault_buttons_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: fault_buttons_layout, size: ROW_SIZE)]
    pub fault_row_one: nwg::Frame,
    /// 第一行异常按钮横向布局。
    #[nwg_layout(parent: fault_row_one, flex_direction: FlexDirection::Row, auto_spacing: Some(1))]
    pub fault_row_one_layout: nwg::FlexboxLayout,
    /// 发送双 CAN 并中止接收。
    #[nwg_control(parent: fault_row_one, text: "CAN 中止")]
    #[nwg_layout_item(layout: fault_row_one_layout, size: FAULT_BUTTON_SIZE)]
    pub fault_can_btn: nwg::Button,
    /// 持续丢弃数据 ACK 或恢复 ACK。
    #[nwg_control(parent: fault_row_one, text: "丢 ACK 至超时")]
    #[nwg_layout_item(layout: fault_row_one_layout, size: FAULT_BUTTON_SIZE)]
    pub fault_drop_ack_btn: nwg::Button,
    /// 模拟 MCU 重启并发送 PID 干扰。
    #[nwg_control(parent: fault_row_one, text: "MCU 重启/PID 干扰")]
    #[nwg_layout_item(layout: fault_row_one_layout, size: FAULT_BUTTON_SIZE)]
    pub fault_pid_reboot_btn: nwg::Button,

    /// 第二行三个异常模拟按钮。
    #[nwg_control(parent: fault_buttons_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: fault_buttons_layout, size: ROW_SIZE)]
    pub fault_row_two: nwg::Frame,
    /// 第二行异常按钮横向布局。
    #[nwg_layout(parent: fault_row_two, flex_direction: FlexDirection::Row, auto_spacing: Some(1))]
    pub fault_row_two_layout: nwg::FlexboxLayout,
    /// 下一个 EOT 首次回复 NACK。
    #[nwg_control(parent: fault_row_two, text: "EOT 首次 NACK")]
    #[nwg_layout_item(layout: fault_row_two_layout, size: FAULT_BUTTON_SIZE)]
    pub fault_eot_nack_btn: nwg::Button,
    /// 持续不回复 EOT ACK 或恢复 ACK。
    #[nwg_control(parent: fault_row_two, text: "EOT 不 ACK")]
    #[nwg_layout_item(layout: fault_row_two_layout, size: FAULT_BUTTON_SIZE)]
    pub fault_eot_no_ack_btn: nwg::Button,
    /// 下一包回复一次 NACK。
    #[nwg_control(parent: fault_row_two, text: "下一包 NACK")]
    #[nwg_layout_item(layout: fault_row_two_layout, size: FAULT_BUTTON_SIZE)]
    pub fault_nack_once_btn: nwg::Button,

    /// 控制区与接收日志之间的拖动手柄。
    #[nwg_control(flags: "VISIBLE")]
    #[nwg_layout_item(layout: layout,
        size: Size { width: D::Percent(1.0), height: D::Points(6.0) })]
    pub split_handle: nwg::Frame,
    /// 页面分栏状态。
    pub split: RefCell<Splitter>,

    /// 接收进度与日志卡。
    #[nwg_control(flags: "VISIBLE")]
    #[nwg_layout_item(layout: layout, flex_grow: 1.0, size: PANEL_SIZE)]
    pub log_panel: nwg::Frame,
    /// 日志卡纵向布局。
    #[nwg_layout(parent: log_panel, flex_direction: FlexDirection::Column,
        auto_spacing: Some(5), padding: CARD_PADDING)]
    pub log_layout: nwg::FlexboxLayout,

    /// 日志标题与打开目录按钮所在行。
    #[nwg_control(parent: log_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: log_layout, size: ROW_SIZE)]
    pub log_header_row: nwg::Frame,
    /// 日志标题行横向布局。
    #[nwg_layout(parent: log_header_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub log_header_layout: nwg::FlexboxLayout,
    /// XModem 日志标题。
    #[nwg_control(parent: log_header_row, text: "XModem 接收日志")]
    #[nwg_layout_item(layout: log_header_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(30.0) })]
    pub log_title_label: nwg::Label,
    /// 在资源管理器中打开 logs 目录。
    #[nwg_control(parent: log_header_row, text: "打开 logs 目录")]
    #[nwg_layout_item(layout: log_header_layout,
        size: Size { width: D::Points(132.0), height: D::Points(32.0) })]
    pub open_logs_btn: nwg::Button,

    /// 进度条与包数/字节状态所在行。
    #[nwg_control(parent: log_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: log_layout, size: ROW_SIZE)]
    pub status_row: nwg::Frame,
    /// 状态行横向布局。
    #[nwg_layout(parent: status_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub status_layout: nwg::FlexboxLayout,
    /// XModem 接收百分比进度条。
    #[nwg_control(parent: status_row, range: 0..100, pos: 0)]
    #[nwg_layout_item(layout: status_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(24.0) })]
    pub progress: nwg::ProgressBar,
    /// 接收阶段、包数与字节数状态。
    #[nwg_control(parent: status_row)]
    #[nwg_layout_item(layout: status_layout,
        size: Size { width: D::Points(330.0), height: D::Points(28.0) })]
    pub status_label: nwg::Label,

    /// 只读 XModem 接收日志。
    #[nwg_control(parent: log_panel, readonly: true,
        flags: "VSCROLL|AUTOVSCROLL|VISIBLE|TAB_STOP|SAVE_SELECTION")]
    #[nwg_layout_item(layout: log_layout, flex_grow: 1.0, size: PANEL_SIZE)]
    pub log: nwg::RichTextBox,
}

impl XmodemPage {
    /// 设置 XModem 页初始值；无参数、无返回值，业务事件由 root 绑定。
    pub fn init(&self)
    {
        self.open_btn.set_text("打开串口");
        *self.split.borrow_mut() = Splitter::new(SplitDirection::Vertical, 0.14, 240.0, 220.0);
        self.port_state_label.set_text("未打开");
        self.status_label.set_text("就绪  (0 包 / 0 字节)");
        self.progress.set_range(0..100);
        self.progress.set_pos(0);
        self.log.set_text("");
        self.stop_btn.set_enabled(false);
        self.fault_can_btn.set_enabled(false);
        self.fault_drop_ack_btn.set_enabled(false);
        self.fault_pid_reboot_btn.set_enabled(false);
        self.fault_eot_nack_btn.set_enabled(false);
        self.fault_eot_no_ack_btn.set_enabled(false);
        self.fault_nack_once_btn.set_enabled(false);
    }
}
