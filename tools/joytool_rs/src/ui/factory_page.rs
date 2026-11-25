/* ======================== FactoryPage 框架卡 ========================
 * 职责：提供产测参数、五步判定与日志的原生控件，不处理产测业务。
 *
 * 来源（入口 2）             关键链路（本模块）                     去向（出口 2）
 * ① root PartialUi ─► NwgPartial 构建 ─► layout ─► 控件树 ─► root 页面容器
 * ② root 调用 init ─► 设置输入/徽章/步骤/按钮初值 ─► pub 控件字段
 *
 * root 事件绑定 ─► start/ok/ng/reset 按钮 ─► root 产测业务
 * 时序：构建控件 ─► init 初值 ─► root 绑定事件 ─► root 更新公开字段
 * 文件职责：factory_page.rs 只声明产测页布局与初始值。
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
/// 参数卡整行尺寸。
const CONTROL_PANEL_SIZE: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Points(190.0),
};
/// 普通水平行尺寸。
const ROW_SIZE: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Points(36.0),
};
/// 可扩展面板尺寸。
const PANEL_SIZE: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Auto,
};
/// 普通按钮尺寸。
const BUTTON_SIZE: Size<D> = Size {
    width: D::Points(104.0),
    height: D::Points(32.0),
};
/// 输入框尺寸。
const INPUT_SIZE: Size<D> = Size {
    width: D::Points(220.0),
    height: D::Points(28.0),
};
/// 短标签尺寸。
const CAPTION_SIZE: Size<D> = Size {
    width: D::Points(70.0),
    height: D::Points(28.0),
};
/// 步骤行尺寸。
const STEP_ROW_SIZE: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Points(34.0),
};

#[derive(Default, NwgPartial)]
pub struct FactoryPage {
    /// 页面根布局，上为参数卡，下为判定与日志。
    #[nwg_layout(flex_direction: FlexDirection::Column, auto_spacing: Some(8), padding: PAGE_PADDING)]
    pub layout: nwg::FlexboxLayout,

    /// 参数与操作卡容器。
    #[nwg_control(flags: "VISIBLE")]
    #[nwg_layout_item(layout: layout, size: CONTROL_PANEL_SIZE)]
    pub controls_panel: nwg::Frame,
    /// 参数卡纵向布局。
    #[nwg_layout(parent: controls_panel, flex_direction: FlexDirection::Column,
        auto_spacing: Some(5), padding: CARD_PADDING)]
    pub controls_layout: nwg::FlexboxLayout,

    /// 参数区与结果区之间的拖动手柄。
    #[nwg_control(flags: "VISIBLE")]
    #[nwg_layout_item(layout: layout,
        size: Size { width: D::Percent(1.0), height: D::Points(6.0) })]
    pub outer_split_handle: nwg::Frame,
    /// 外层分栏状态。
    pub outer_split: RefCell<Splitter>,

    /// 标题与总判定所在行。
    #[nwg_control(parent: controls_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: controls_layout, size: ROW_SIZE)]
    pub header_row: nwg::Frame,
    /// 标题行横向布局。
    #[nwg_layout(parent: header_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub header_layout: nwg::FlexboxLayout,
    /// 参数卡标题。
    #[nwg_control(parent: header_row, text: "产测参数")]
    #[nwg_layout_item(layout: header_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(30.0) })]
    pub title_label: nwg::Label,
    /// 总 PASS/FAIL/测试中徽章。
    #[nwg_control(parent: header_row)]
    #[nwg_layout_item(layout: header_layout,
        size: Size { width: D::Points(110.0), height: D::Points(32.0) })]
    pub verdict_label: nwg::Label,

    /// WiFi 参数所在行。
    #[nwg_control(parent: controls_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: controls_layout, size: ROW_SIZE)]
    pub wifi_row: nwg::Frame,
    /// WiFi 参数横向布局。
    #[nwg_layout(parent: wifi_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub wifi_layout: nwg::FlexboxLayout,
    /// WiFi 名标题。
    #[nwg_control(parent: wifi_row, text: "WiFi 名")]
    #[nwg_layout_item(layout: wifi_layout, size: CAPTION_SIZE)]
    pub ssid_label: nwg::Label,
    /// WiFi SSID 输入框。
    #[nwg_control(parent: wifi_row)]
    #[nwg_layout_item(layout: wifi_layout, size: INPUT_SIZE)]
    pub ssid_input: nwg::TextInput,
    /// WiFi 密码标题。
    #[nwg_control(parent: wifi_row, text: "密码")]
    #[nwg_layout_item(layout: wifi_layout,
        size: Size { width: D::Points(58.0), height: D::Points(28.0) })]
    pub password_label: nwg::Label,
    /// WiFi 密码输入框。
    #[nwg_control(parent: wifi_row)]
    #[nwg_layout_item(layout: wifi_layout, size: INPUT_SIZE)]
    pub password_input: nwg::TextInput,

    /// 产测操作按钮所在行。
    #[nwg_control(parent: controls_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: controls_layout, size: ROW_SIZE)]
    pub action_row: nwg::Frame,
    /// 操作按钮横向布局。
    #[nwg_layout(parent: action_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub action_layout: nwg::FlexboxLayout,
    /// 启动/停止产测共用的按钮。
    #[nwg_control(parent: action_row)]
    #[nwg_layout_item(layout: action_layout, size: BUTTON_SIZE)]
    pub start_btn: nwg::Button,
    /// 人工回环判定正常按钮。
    #[nwg_control(parent: action_row, text: "✓ 正常")]
    #[nwg_layout_item(layout: action_layout, size: BUTTON_SIZE)]
    pub manual_ok_btn: nwg::Button,
    /// 人工回环判定异常按钮。
    #[nwg_control(parent: action_row, text: "✗ 异常")]
    #[nwg_layout_item(layout: action_layout, size: BUTTON_SIZE)]
    pub manual_ng_btn: nwg::Button,
    /// 独立恢复出厂设置按钮。
    #[nwg_control(parent: action_row, text: "恢复出厂设置")]
    #[nwg_layout_item(layout: action_layout,
        size: Size { width: D::Points(132.0), height: D::Points(32.0) })]
    pub reset_btn: nwg::Button,

    /// 版本/WiFi 摘要与人工提示所在行。
    #[nwg_control(parent: controls_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: controls_layout, size: ROW_SIZE)]
    pub status_row: nwg::Frame,
    /// 摘要行横向布局。
    #[nwg_layout(parent: status_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub status_layout: nwg::FlexboxLayout,
    /// 版本和 WiFi 结果摘要。
    #[nwg_control(parent: status_row)]
    #[nwg_layout_item(layout: status_layout,
        size: Size { width: D::Points(360.0), height: D::Points(28.0) })]
    pub summary_label: nwg::Label,
    /// 人工判定按钮可用时机与操作提示。
    #[nwg_control(parent: status_row)]
    #[nwg_layout_item(layout: status_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(28.0) })]
    pub manual_hint_label: nwg::Label,

    /// 下方判定结果与日志的横向容器。
    #[nwg_control(flags: "VISIBLE")]
    #[nwg_layout_item(layout: layout, flex_grow: 1.0, size: PANEL_SIZE)]
    pub lower_panel: nwg::Frame,
    /// 下方面板横向布局。
    #[nwg_layout(parent: lower_panel, flex_direction: FlexDirection::Row, auto_spacing: Some(8))]
    pub lower_layout: nwg::FlexboxLayout,

    /// 五步判定结果卡。
    #[nwg_control(parent: lower_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: lower_layout,
        size: Size { width: D::Percent(0.36), height: D::Percent(1.0) })]
    pub result_panel: nwg::Frame,
    /// 判定结果纵向布局。
    #[nwg_layout(parent: result_panel, flex_direction: FlexDirection::Column,
        auto_spacing: Some(3), padding: CARD_PADDING)]
    pub result_layout: nwg::FlexboxLayout,
    /// 判定结果标题。
    #[nwg_control(parent: result_panel, text: "判定结果")]
    #[nwg_layout_item(layout: result_layout,
        size: Size { width: D::Percent(1.0), height: D::Points(32.0) })]
    pub result_title_label: nwg::Label,

    /// 第一步固件版本所在行。
    #[nwg_control(parent: result_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: result_layout, size: STEP_ROW_SIZE)]
    pub version_row: nwg::Frame,
    /// 固件版本行横向布局。
    #[nwg_layout(parent: version_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub version_layout: nwg::FlexboxLayout,
    /// 固件版本状态圆点。
    #[nwg_control(parent: version_row, text: "●")]
    #[nwg_layout_item(layout: version_layout,
        size: Size { width: D::Points(24.0), height: D::Points(28.0) })]
    pub version_dot_label: nwg::Label,
    /// 固件版本步骤名称。
    #[nwg_control(parent: version_row, text: "① 固件版本")]
    #[nwg_layout_item(layout: version_layout,
        size: Size { width: D::Points(150.0), height: D::Points(28.0) })]
    pub version_name_label: nwg::Label,
    /// 固件版本步骤状态。
    #[nwg_control(parent: version_row)]
    #[nwg_layout_item(layout: version_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(28.0) })]
    pub version_status_label: nwg::Label,

    /// 第二步进入产测所在行。
    #[nwg_control(parent: result_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: result_layout, size: STEP_ROW_SIZE)]
    pub enter_row: nwg::Frame,
    /// 进入产测行横向布局。
    #[nwg_layout(parent: enter_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub enter_layout: nwg::FlexboxLayout,
    /// 进入产测状态圆点。
    #[nwg_control(parent: enter_row, text: "●")]
    #[nwg_layout_item(layout: enter_layout,
        size: Size { width: D::Points(24.0), height: D::Points(28.0) })]
    pub enter_dot_label: nwg::Label,
    /// 进入产测步骤名称。
    #[nwg_control(parent: enter_row, text: "② 进入产测")]
    #[nwg_layout_item(layout: enter_layout,
        size: Size { width: D::Points(150.0), height: D::Points(28.0) })]
    pub enter_name_label: nwg::Label,
    /// 进入产测步骤状态。
    #[nwg_control(parent: enter_row)]
    #[nwg_layout_item(layout: enter_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(28.0) })]
    pub enter_status_label: nwg::Label,

    /// 第三步下发 WiFi 所在行。
    #[nwg_control(parent: result_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: result_layout, size: STEP_ROW_SIZE)]
    pub wifi_send_row: nwg::Frame,
    /// 下发 WiFi 行横向布局。
    #[nwg_layout(parent: wifi_send_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub wifi_send_layout: nwg::FlexboxLayout,
    /// 下发 WiFi 状态圆点。
    #[nwg_control(parent: wifi_send_row, text: "●")]
    #[nwg_layout_item(layout: wifi_send_layout,
        size: Size { width: D::Points(24.0), height: D::Points(28.0) })]
    pub wifi_send_dot_label: nwg::Label,
    /// 下发 WiFi 步骤名称。
    #[nwg_control(parent: wifi_send_row, text: "③ 下发 WiFi")]
    #[nwg_layout_item(layout: wifi_send_layout,
        size: Size { width: D::Points(150.0), height: D::Points(28.0) })]
    pub wifi_send_name_label: nwg::Label,
    /// 下发 WiFi 步骤状态。
    #[nwg_control(parent: wifi_send_row)]
    #[nwg_layout_item(layout: wifi_send_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(28.0) })]
    pub wifi_send_status_label: nwg::Label,

    /// 第四步 WiFi 连接所在行。
    #[nwg_control(parent: result_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: result_layout, size: STEP_ROW_SIZE)]
    pub wifi_conn_row: nwg::Frame,
    /// WiFi 连接行横向布局。
    #[nwg_layout(parent: wifi_conn_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub wifi_conn_layout: nwg::FlexboxLayout,
    /// WiFi 连接状态圆点。
    #[nwg_control(parent: wifi_conn_row, text: "●")]
    #[nwg_layout_item(layout: wifi_conn_layout,
        size: Size { width: D::Points(24.0), height: D::Points(28.0) })]
    pub wifi_conn_dot_label: nwg::Label,
    /// WiFi 连接步骤名称。
    #[nwg_control(parent: wifi_conn_row, text: "④ WiFi 连接")]
    #[nwg_layout_item(layout: wifi_conn_layout,
        size: Size { width: D::Points(150.0), height: D::Points(28.0) })]
    pub wifi_conn_name_label: nwg::Label,
    /// WiFi 连接步骤状态。
    #[nwg_control(parent: wifi_conn_row)]
    #[nwg_layout_item(layout: wifi_conn_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(28.0) })]
    pub wifi_conn_status_label: nwg::Label,

    /// 第五步音频回环所在行。
    #[nwg_control(parent: result_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: result_layout, size: STEP_ROW_SIZE)]
    pub loop_row: nwg::Frame,
    /// 音频回环行横向布局。
    #[nwg_layout(parent: loop_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub loop_layout: nwg::FlexboxLayout,
    /// 音频回环状态圆点。
    #[nwg_control(parent: loop_row, text: "●")]
    #[nwg_layout_item(layout: loop_layout,
        size: Size { width: D::Points(24.0), height: D::Points(28.0) })]
    pub loop_dot_label: nwg::Label,
    /// 音频回环步骤名称。
    #[nwg_control(parent: loop_row, text: "⑤ 回环 (MIC+SPK)")]
    #[nwg_layout_item(layout: loop_layout,
        size: Size { width: D::Points(170.0), height: D::Points(28.0) })]
    pub loop_name_label: nwg::Label,
    /// 音频回环步骤状态。
    #[nwg_control(parent: loop_row)]
    #[nwg_layout_item(layout: loop_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(28.0) })]
    pub loop_status_label: nwg::Label,

    /// 判定结果与日志之间的拖动手柄。
    #[nwg_control(parent: lower_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: lower_layout,
        size: Size { width: D::Points(6.0), height: D::Percent(1.0) })]
    pub inner_split_handle: nwg::Frame,
    /// 内层分栏状态。
    pub inner_split: RefCell<Splitter>,

    /// 产测日志卡。
    #[nwg_control(parent: lower_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: lower_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Percent(1.0) })]
    pub log_panel: nwg::Frame,
    /// 日志卡纵向布局。
    #[nwg_layout(parent: log_panel, flex_direction: FlexDirection::Column,
        auto_spacing: Some(4), padding: CARD_PADDING)]
    pub log_layout: nwg::FlexboxLayout,
    /// 产测日志标题。
    #[nwg_control(parent: log_panel, text: "产测日志")]
    #[nwg_layout_item(layout: log_layout,
        size: Size { width: D::Percent(1.0), height: D::Points(30.0) })]
    pub log_title_label: nwg::Label,
    /// 只读产测日志。
    #[nwg_control(parent: log_panel, readonly: true,
        flags: "VSCROLL|AUTOVSCROLL|VISIBLE|TAB_STOP|SAVE_SELECTION")]
    #[nwg_layout_item(layout: log_layout, flex_grow: 1.0, size: PANEL_SIZE)]
    pub log: nwg::RichTextBox,
}

impl FactoryPage {
    /// 设置产测页初始值；无参数、无返回值，业务事件由 root 绑定。
    pub fn init(&self)
    {
        self.ssid_input.set_text("");
        *self.outer_split.borrow_mut() = Splitter::new(SplitDirection::Vertical, 0.12, 190.0, 196.0);
        *self.inner_split.borrow_mut() = Splitter::new(SplitDirection::Horizontal, 0.36, 300.0, 360.0);
        self.password_input.set_text("");
        self.start_btn.set_text("启动产测");
        self.verdict_label.set_text("未测试");
        self.summary_label.set_text("版本 —  ·  WiFi —");
        self.manual_hint_label.set_text("(回环步骤时启用)");
        self.version_status_label.set_text("—");
        self.enter_status_label.set_text("—");
        self.wifi_send_status_label.set_text("—");
        self.wifi_conn_status_label.set_text("—");
        self.loop_status_label.set_text("—");
        self.log.set_text("");
        self.manual_ok_btn.set_enabled(false);
        self.manual_ng_btn.set_enabled(false);
    }
}
