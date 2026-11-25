/* ========================= UpgradePage 框架卡 =======================
 * 职责：提供升级工具导航与 US673 固件升级详情控件，不处理烧录业务。
 *
 * 来源（入口 2）             关键链路（本模块）                     去向（出口 2）
 * ① root PartialUi ─► NwgPartial 构建 ─► layout ─► 控件树 ─► root 页面容器
 * ② root 调用 init ─► 设置文件/进度/按钮初值 ─► pub 控件字段
 *
 * root 事件绑定 ─► 选择固件/开始/取消按钮 ─► root US673 升级业务
 * 时序：构建控件 ─► init 初值 ─► root 绑定事件 ─► root 更新公开字段
 * 文件职责：upgrade_page.rs 只声明 US673 升级页布局与初始值。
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
/// 详情卡内部留白。
const CARD_PADDING: Rect<D> = Rect {
    start: D::Points(12.0),
    end: D::Points(12.0),
    top: D::Points(10.0),
    bottom: D::Points(10.0),
};
/// 顶部升级工具导航尺寸。
const NAV_PANEL_SIZE: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Points(64.0),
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
    width: D::Points(104.0),
    height: D::Points(32.0),
};

#[derive(Default, NwgPartial)]
pub struct UpgradePage {
    /// 页面根布局，上为工具导航，下为升级详情。
    #[nwg_layout(flex_direction: FlexDirection::Column, auto_spacing: Some(8), padding: PAGE_PADDING)]
    pub layout: nwg::FlexboxLayout,

    /// 升级工具导航容器。
    #[nwg_control(flags: "VISIBLE")]
    #[nwg_layout_item(layout: layout, size: NAV_PANEL_SIZE)]
    pub nav_panel: nwg::Frame,
    /// 工具导航横向布局。
    #[nwg_layout(parent: nav_panel, flex_direction: FlexDirection::Row, auto_spacing: Some(10))]
    pub nav_layout: nwg::FlexboxLayout,
    /// 升级工具导航标题。
    #[nwg_control(parent: nav_panel, text: "升级工具")]
    #[nwg_layout_item(layout: nav_layout,
        size: Size { width: D::Points(100.0), height: D::Points(32.0) })]
    pub nav_title_label: nwg::Label,
    /// US673 升级工具导航按钮。
    #[nwg_control(parent: nav_panel, text: "US673 固件升级")]
    #[nwg_layout_item(layout: nav_layout,
        size: Size { width: D::Points(150.0), height: D::Points(32.0) })]
    pub us673_nav_btn: nwg::Button,

    /// 工具导航与详情之间的拖动手柄。
    #[nwg_control(flags: "VISIBLE")]
    #[nwg_layout_item(layout: layout,
        size: Size { width: D::Percent(1.0), height: D::Points(6.0) })]
    pub split_handle: nwg::Frame,
    /// 页面分栏状态。
    pub split: RefCell<Splitter>,

    /// US673 升级详情卡。
    #[nwg_control(flags: "VISIBLE")]
    #[nwg_layout_item(layout: layout, flex_grow: 1.0, size: PANEL_SIZE)]
    pub detail_panel: nwg::Frame,
    /// 升级详情纵向布局。
    #[nwg_layout(parent: detail_panel, flex_direction: FlexDirection::Column,
        auto_spacing: Some(7), padding: CARD_PADDING)]
    pub detail_layout: nwg::FlexboxLayout,

    /// 工具标题与连接提示所在行。
    #[nwg_control(parent: detail_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: detail_layout, size: ROW_SIZE)]
    pub title_row: nwg::Frame,
    /// 标题行横向布局。
    #[nwg_layout(parent: title_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub title_layout: nwg::FlexboxLayout,
    /// US673 固件升级标题。
    #[nwg_control(parent: title_row, text: "US673 固件升级")]
    #[nwg_layout_item(layout: title_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(32.0) })]
    pub title_label: nwg::Label,
    /// 需要先在监视页连接 ESP32 的提示。
    #[nwg_control(parent: title_row, text: "需先在『监视』页连接 ESP32")]
    #[nwg_layout_item(layout: title_layout,
        size: Size { width: D::Points(270.0), height: D::Points(30.0) })]
    pub need_conn_label: nwg::Label,

    /// 固件类型与 CIAS 透传说明。
    #[nwg_control(parent: detail_panel,
        text: "选 *_ota.bin，经 ESP32 原生USB 透传直连 US673 烧录 (CIAS OTA)")]
    #[nwg_layout_item(layout: detail_layout,
        size: Size { width: D::Percent(1.0), height: D::Points(30.0) })]
    pub description_label: nwg::Label,

    /// 固件选择与升级操作所在行。
    #[nwg_control(parent: detail_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: detail_layout, size: ROW_SIZE)]
    pub file_row: nwg::Frame,
    /// 固件选择行横向布局。
    #[nwg_layout(parent: file_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub file_layout: nwg::FlexboxLayout,
    /// 打开固件文件选择对话框的按钮。
    #[nwg_control(parent: file_row, text: "选择固件")]
    #[nwg_layout_item(layout: file_layout, size: BUTTON_SIZE)]
    pub choose_file_btn: nwg::Button,
    /// 已选固件 basename 或未选择提示。
    #[nwg_control(parent: file_row)]
    #[nwg_layout_item(layout: file_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(30.0) })]
    pub file_name_label: nwg::Label,
    /// 开始 US673 升级按钮。
    #[nwg_control(parent: file_row, text: "开始升级")]
    #[nwg_layout_item(layout: file_layout, size: BUTTON_SIZE)]
    pub start_btn: nwg::Button,
    /// 请求取消当前升级的按钮。
    #[nwg_control(parent: file_row, text: "取消")]
    #[nwg_layout_item(layout: file_layout,
        size: Size { width: D::Points(76.0), height: D::Points(32.0) })]
    pub cancel_btn: nwg::Button,

    /// PC 到 US673 的进度条所在行。
    #[nwg_control(parent: detail_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: detail_layout, size: ROW_SIZE)]
    pub progress_row: nwg::Frame,
    /// 进度条行横向布局。
    #[nwg_layout(parent: progress_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub progress_layout: nwg::FlexboxLayout,
    /// 升级方向标题。
    #[nwg_control(parent: progress_row, text: "PC→US673")]
    #[nwg_layout_item(layout: progress_layout,
        size: Size { width: D::Points(90.0), height: D::Points(28.0) })]
    pub progress_label: nwg::Label,
    /// PC 到 US673 的百分比进度条。
    #[nwg_control(parent: progress_row, range: 0..100, pos: 0)]
    #[nwg_layout_item(layout: progress_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(24.0) })]
    pub progress: nwg::ProgressBar,

    /// 升级开始、进度、成功、失败或中止状态。
    #[nwg_control(parent: detail_panel)]
    #[nwg_layout_item(layout: detail_layout,
        size: Size { width: D::Percent(1.0), height: D::Points(32.0) })]
    pub status_label: nwg::Label,
    /// 完成后的自动重启与版本核对提示。
    #[nwg_control(parent: detail_panel,
        text: "完成后 US673 自动重启；若 30 秒内未重启，请断电重连后再核对版本号。")]
    #[nwg_layout_item(layout: detail_layout,
        size: Size { width: D::Percent(1.0), height: D::Points(34.0) })]
    pub finish_hint_label: nwg::Label,
}

impl UpgradePage {
    /// 设置 US673 升级页初始值；无参数、无返回值，业务事件由 root 绑定。
    pub fn init(&self)
    {
        self.file_name_label.set_text("(未选择 *_ota.bin)");
        *self.split.borrow_mut() = Splitter::new(SplitDirection::Vertical, 0.06, 72.0, 260.0);
        self.status_label.set_text("就绪");
        self.progress.set_range(0..100);
        self.progress.set_pos(0);
        self.choose_file_btn.set_enabled(true);
        self.start_btn.set_enabled(true);
        self.cancel_btn.set_enabled(false);
    }
}
