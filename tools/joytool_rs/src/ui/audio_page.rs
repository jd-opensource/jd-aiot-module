/* ========================== AudioPage 框架卡 ==========================
 * 职责：音频控件与只读回包展示；业务动作由 root 统一绑定。
 *
 *   来源（入口 1）              关键链路（本模块）                 去向（出口 1）
 * ① root 父 Frame ─► build_partial ─► root_layout ─► 三行 Flexbox ─► 公有控件句柄
 *
 * 控制顺序：音量 → MIC/AEC 增益 → 灵敏度 → 录音/播放 → 曲线参数。
 * 显示顺序：曲线预览与设备回包位于控制区下方。
 * 时序：build_partial → init → root 绑定事件 → 外部更新只读文本。
 * 文件职责：audio_page.rs 只创建控件、设置初值和范围，不发送命令。
 * ==================================================================== */
use native_windows_derive::NwgPartial;

use native_windows_gui as nwg;

use std::cell::RefCell;

use super::splitter::{SplitDirection, Splitter};

use nwg::stretch::{
    geometry::{Rect, Size},
    style::{AlignContent, AlignItems, Dimension as D, FlexDirection, FlexWrap, Style},
};
const PAGE_PAD: Rect<D> = Rect {
    start: D::Points(12.0),
    end: D::Points(12.0),
    top: D::Points(12.0),
    bottom: D::Points(12.0),
};
const CARD_PAD: Rect<D> = Rect {
    start: D::Points(12.0),
    end: D::Points(12.0),
    top: D::Points(8.0),
    bottom: D::Points(8.0),
};
const FULL: D = D::Percent(1.0);

const PRIMARY_SIZE: Size<D> = Size { width: FULL, height: D::Points(220.0) };

const DISPLAY_SIZE: Size<D> = Size { width: FULL, height: D::Points(320.0) };

const VOLUME_HEIGHT: u32 = 90; // 音量卡片的完整内容高度。

const VOLUME_CARD: Size<D> = Size { width: FULL, height: D::Points(VOLUME_HEIGHT as f32) };

const GAIN_HEIGHT: u32 = 150; // 增益卡片的完整内容高度。

const GAIN_CARD: Size<D> = Size { width: FULL, height: D::Points(GAIN_HEIGHT as f32) };

const SENS_HEIGHT: u32 = 250; // 灵敏度卡片的完整内容高度。

const SENS_CARD: Size<D> = Size { width: FULL, height: D::Points(SENS_HEIGHT as f32) };

const RECORD_HEIGHT: u32 = 290; // 录音卡片的完整内容高度。

const RECORD_CARD: Size<D> = Size { width: FULL, height: D::Points(RECORD_HEIGHT as f32) };

const CURVE_HEIGHT: u32 = 320; // 曲线卡片的完整内容高度。

const CURVE_CARD: Size<D> = Size { width: FULL, height: D::Points(CURVE_HEIGHT as f32) };

const PREVIEW_CARD: Size<D> = Size { width: D::Percent(0.52), height: FULL };

const STATE_CARD: Size<D> = Size { width: D::Percent(0.48), height: FULL };

const TITLE: Size<D> = Size { width: FULL, height: D::Points(22.0) };

const CAPTION: Size<D> = Size { width: FULL, height: D::Points(28.0) };

const SLIDER_ROW: Size<D> = Size { width: FULL, height: D::Points(34.0) };

const ROW_LABEL: Size<D> = Size { width: D::Points(120.0), height: D::Points(34.0) };

const ROW_VALUE: Size<D> = Size { width: D::Points(70.0), height: D::Points(34.0) };

const SLIDER_GROW: Size<D> = Size { width: D::Auto, height: D::Points(34.0) };

const FULL_ROW: Size<D> = Size { width: FULL, height: D::Points(25.0) };

const LABEL: Size<D> = Size { width: D::Points(140.0), height: D::Points(26.0) };

const WIDE_INPUT: Size<D> = Size { width: D::Points(260.0), height: D::Points(26.0) };

const WIFI_TEXT: Size<D> = Size { width: D::Points(240.0), height: D::Points(26.0) };

const IP_LABEL: Size<D> = Size { width: D::Points(80.0), height: D::Points(26.0) };

const IP_VALUE: Size<D> = Size { width: D::Points(150.0), height: D::Points(26.0) };

const MODE_LABEL: Size<D> = Size { width: D::Points(90.0), height: D::Points(26.0) };

const MODE_ONE: Size<D> = Size { width: D::Points(420.0), height: D::Points(26.0) };

const MODE_TWO: Size<D> = Size { width: D::Points(390.0), height: D::Points(26.0) };

const RECORD_BUTTON: Size<D> = Size { width: D::Points(72.0), height: D::Points(28.0) };

const RECORD_STATE: Size<D> = Size { width: D::Points(220.0), height: D::Points(28.0) };

const CHOOSE_BUTTON: Size<D> = Size { width: D::Points(160.0), height: D::Points(28.0) };

const PLAY_BUTTON: Size<D> = Size { width: D::Points(72.0), height: D::Points(28.0) };

const LOOP_CHECK: Size<D> = Size { width: D::Points(110.0), height: D::Points(28.0) };

const CURVE_BUTTON: Size<D> = Size { width: D::Points(90.0), height: D::Points(28.0) };

const CURVE_STATE: Size<D> = Size { width: D::Points(220.0), height: D::Points(28.0) };

const CURVE_SECTION: Size<D> = Size { width: FULL, height: D::Points(20.0) };

const LOG_LABEL: Size<D> = Size { width: D::Percent(0.10), height: D::Points(24.0) };

const LOG_INPUT: Size<D> = Size { width: D::Percent(0.22), height: D::Points(24.0) };

const CUSTOM_LABEL: Size<D> = Size { width: D::Percent(0.07), height: D::Points(24.0) };

const CUSTOM_INPUT: Size<D> = Size { width: D::Percent(0.17), height: D::Points(24.0) };

const PREVIEW_HEADER: Size<D> = Size { width: FULL, height: D::Points(24.0) };

const PREVIEW_TITLE: Size<D> = Size { width: D::Auto, height: D::Points(24.0) };

const PREVIEW_CAPTION: Size<D> = Size { width: D::Auto, height: D::Points(24.0) };

const STATE_TITLE: Size<D> = Size { width: D::Percent(0.74), height: D::Points(25.0) };

const REFRESH_BUTTON: Size<D> = Size { width: D::Percent(0.24), height: D::Points(25.0) };

const STATE_MINI_LABEL: Size<D> = Size { width: D::Percent(0.12), height: D::Points(24.0) };

const STATE_MINI_VALUE: Size<D> = Size { width: D::Percent(0.20), height: D::Points(24.0) };

const STATE_LABEL: Size<D> = Size { width: D::Percent(0.12), height: D::Points(24.0) };

const STATE_VALUE: Size<D> = Size { width: D::Percent(0.86), height: D::Points(24.0) };

const METRICS_BOX: Size<D> = Size { width: D::Percent(0.86), height: D::Points(78.0) };

const DEVICE_BOX: Size<D> = Size { width: D::Percent(0.86), height: D::Points(56.0) };

const ACTUAL_BOX: Size<D> = Size { width: FULL, height: D::Points(56.0) };

const DEFAULT_TEXT: Size<D> = Size { width: FULL, height: D::Points(30.0) };

const CURVE_ITEM_GAP: Rect<D> = Rect {
    start: D::Points(4.0),
    end: D::Points(4.0),
    top: D::Points(4.0),
    bottom: D::Points(4.0),
};
#[derive(Default, NwgPartial)]
pub struct AudioPage {
    #[nwg_layout(flex_direction: FlexDirection::Column, padding: PAGE_PAD, auto_spacing: Some(6))]
    pub root_layout: nwg::FlexboxLayout,
    #[nwg_control(flags: "VISIBLE")]
    #[nwg_layout_item(layout: root_layout, size: PRIMARY_SIZE)]
    pub controls_frame: nwg::Frame,
    #[nwg_control(parent: controls_frame, flags: "VISIBLE")]
    pub controls_content: nwg::Frame, // 五张控制卡的滚动内容层。
    #[nwg_layout(parent: controls_content, flex_direction: FlexDirection::Column, auto_spacing: Some(6))]
    pub controls_layout: nwg::FlexboxLayout,
    #[nwg_control(parent: controls_frame, range: Some(0..1), pos: Some(0), flags: "VERTICAL")]
    pub controls_scroll: nwg::ScrollBar, // 小窗口下仍可访问最后一张卡。
    /// 控制区与预览/回包之间的拖动手柄。
    #[nwg_control(flags: "VISIBLE")]
    #[nwg_layout_item(layout: root_layout,
        size: Size { width: D::Percent(1.0), height: D::Points(6.0) })]
    pub outer_split_handle: nwg::Frame,
    /// 音频外层分栏状态。
    pub outer_split: RefCell<Splitter>,
    #[nwg_control(flags: "VISIBLE")]
    #[nwg_layout_item(layout: root_layout, size: DISPLAY_SIZE)]
    pub display_frame: nwg::Frame,
    #[nwg_layout(parent: display_frame, flex_direction: FlexDirection::Row, auto_spacing: Some(4))]
    pub display_layout: nwg::FlexboxLayout,

    #[nwg_control(parent: controls_content, flags: "VISIBLE")]
    #[nwg_layout_item(layout: controls_layout, size: VOLUME_CARD)]
    pub volume_card: nwg::Frame,
    #[nwg_layout(parent: volume_card, flex_direction: FlexDirection::Column,
        padding: CARD_PAD, auto_spacing: Some(2))]
    pub volume_layout: nwg::FlexboxLayout,
    #[nwg_control(parent: volume_card, text: "音量")]
    #[nwg_layout_item(layout: volume_layout, size: TITLE)]
    pub volume_title: nwg::Label,
    #[nwg_control(parent: volume_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: volume_layout, size: SLIDER_ROW)]
    pub volume_row: nwg::Frame,
    #[nwg_layout(parent: volume_row, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center, auto_spacing: Some(6))]
    pub volume_row_layout: nwg::FlexboxLayout,
    #[nwg_control(parent: volume_row, text: "音量 0~100")]
    #[nwg_layout_item(layout: volume_row_layout, size: ROW_LABEL)]
    pub volume_label: nwg::Label,
    #[nwg_control(parent: volume_row)]
    #[nwg_layout_item(layout: volume_row_layout, flex_grow: 1.0, size: SLIDER_GROW)]
    pub volume_slider: nwg::TrackBar,
    #[nwg_control(parent: volume_row, text: "50")]
    #[nwg_layout_item(layout: volume_row_layout, size: ROW_VALUE)]
    pub volume_value: nwg::Label,

    #[nwg_control(parent: controls_content, flags: "VISIBLE")]
    #[nwg_layout_item(layout: controls_layout, size: GAIN_CARD)]
    pub gain_card: nwg::Frame,
    #[nwg_layout(parent: gain_card, flex_direction: FlexDirection::Column,
        padding: CARD_PAD, auto_spacing: Some(2))]
    pub gain_layout: nwg::FlexboxLayout,
    #[nwg_control(parent: gain_card, text: "MIC / AEC 增益")]
    #[nwg_layout_item(layout: gain_layout, size: TITLE)]
    pub gain_title: nwg::Label,
    #[nwg_control(parent: gain_card, text: "0~19, 4 = 0dB")]
    #[nwg_layout_item(layout: gain_layout, size: CAPTION)]
    pub gain_caption: nwg::Label,
    #[nwg_control(parent: gain_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: gain_layout, size: SLIDER_ROW)]
    pub mic_row: nwg::Frame,
    #[nwg_layout(parent: mic_row, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center, auto_spacing: Some(6))]
    pub mic_row_layout: nwg::FlexboxLayout,
    #[nwg_control(parent: mic_row, text: "MIC")]
    #[nwg_layout_item(layout: mic_row_layout, size: ROW_LABEL)]
    pub mic_gain_label: nwg::Label,
    #[nwg_control(parent: mic_row)]
    #[nwg_layout_item(layout: mic_row_layout, flex_grow: 1.0, size: SLIDER_GROW)]
    pub mic_gain_slider: nwg::TrackBar,
    #[nwg_control(parent: mic_row, text: "4")]
    #[nwg_layout_item(layout: mic_row_layout, size: ROW_VALUE)]
    pub mic_gain_value: nwg::Label,
    #[nwg_control(parent: gain_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: gain_layout, size: SLIDER_ROW)]
    pub aec_row: nwg::Frame,
    #[nwg_layout(parent: aec_row, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center, auto_spacing: Some(6))]
    pub aec_row_layout: nwg::FlexboxLayout,
    #[nwg_control(parent: aec_row, text: "AEC")]
    #[nwg_layout_item(layout: aec_row_layout, size: ROW_LABEL)]
    pub aec_gain_label: nwg::Label,
    #[nwg_control(parent: aec_row)]
    #[nwg_layout_item(layout: aec_row_layout, flex_grow: 1.0, size: SLIDER_GROW)]
    pub aec_gain_slider: nwg::TrackBar,
    #[nwg_control(parent: aec_row, text: "4")]
    #[nwg_layout_item(layout: aec_row_layout, size: ROW_VALUE)]
    pub aec_gain_value: nwg::Label,

    #[nwg_control(parent: controls_content, flags: "VISIBLE")]
    #[nwg_layout_item(layout: controls_layout, size: SENS_CARD)]
    pub sens_card: nwg::Frame,
    #[nwg_layout(parent: sens_card, flex_direction: FlexDirection::Column,
        padding: CARD_PAD, auto_spacing: Some(2))]
    pub sens_layout: nwg::FlexboxLayout,
    #[nwg_control(parent: sens_card, text: "唤醒 / 命令词灵敏度 (0x041E)")]
    #[nwg_layout_item(layout: sens_layout, size: TITLE)]
    pub sens_title: nwg::Label,
    #[nwg_control(parent: sens_card, text: "偏移 ±10, 步进 0.1, 叠加在 US673 默认阈值上")]
    #[nwg_layout_item(layout: sens_layout, size: CAPTION)]
    pub sens_caption: nwg::Label,
    #[nwg_control(parent: sens_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: sens_layout, size: SLIDER_ROW)]
    pub wakeup_row: nwg::Frame,
    #[nwg_layout(parent: wakeup_row, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center, auto_spacing: Some(6))]
    pub wakeup_row_layout: nwg::FlexboxLayout,
    #[nwg_control(parent: wakeup_row, text: "唤醒词")]
    #[nwg_layout_item(layout: wakeup_row_layout, size: ROW_LABEL)]
    pub sens_wakeup_label: nwg::Label,
    #[nwg_control(parent: wakeup_row)]
    #[nwg_layout_item(layout: wakeup_row_layout, flex_grow: 1.0, size: SLIDER_GROW)]
    pub sens_wakeup_slider: nwg::TrackBar,
    #[nwg_control(parent: wakeup_row, text: "0.0")]
    #[nwg_layout_item(layout: wakeup_row_layout, size: ROW_VALUE)]
    pub sens_wakeup_value: nwg::Label,
    #[nwg_control(parent: sens_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: sens_layout, size: SLIDER_ROW)]
    pub cmd_row: nwg::Frame,
    #[nwg_layout(parent: cmd_row, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center, auto_spacing: Some(6))]
    pub cmd_row_layout: nwg::FlexboxLayout,
    #[nwg_control(parent: cmd_row, text: "命令词")]
    #[nwg_layout_item(layout: cmd_row_layout, size: ROW_LABEL)]
    pub sens_cmd_label: nwg::Label,
    #[nwg_control(parent: cmd_row)]
    #[nwg_layout_item(layout: cmd_row_layout, flex_grow: 1.0, size: SLIDER_GROW)]
    pub sens_cmd_slider: nwg::TrackBar,
    #[nwg_control(parent: cmd_row, text: "0.0")]
    #[nwg_layout_item(layout: cmd_row_layout, size: ROW_VALUE)]
    pub sens_cmd_value: nwg::Label,
    #[nwg_control(parent: sens_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: sens_layout, size: SLIDER_ROW)]
    pub sens_action_row: nwg::Frame,
    #[nwg_layout(parent: sens_action_row, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center, auto_spacing: Some(6))]
    pub sens_action_layout: nwg::FlexboxLayout,
    #[nwg_control(parent: sens_action_row, text: "下发")]
    #[nwg_layout_item(layout: sens_action_layout, size: CURVE_BUTTON)]
    pub sens_apply_button: nwg::Button,
    #[nwg_control(parent: sens_action_row, text: "待下发")]
    #[nwg_layout_item(layout: sens_action_layout, size: WIDE_INPUT)]
    pub sens_state_text: nwg::Label,
    #[nwg_control(parent: sens_card, readonly: true, flags: "VISIBLE")]
    #[nwg_layout_item(layout: sens_layout, size: ACTUAL_BOX)]
    pub sens_actual_text: nwg::TextBox,

    #[nwg_control(parent: controls_content, flags: "VISIBLE")]
    #[nwg_layout_item(layout: controls_layout, size: RECORD_CARD)]
    pub record_card: nwg::Frame,
    #[nwg_layout(parent: record_card, flex_direction: FlexDirection::Row,
        flex_wrap: FlexWrap::Wrap, align_content: AlignContent::FlexStart,
        padding: CARD_PAD, auto_spacing: Some(4))]
    pub record_layout: nwg::FlexboxLayout,
    #[nwg_control(parent: record_card, text: "局域网录音 / WAV 播放")]
    #[nwg_layout_item(layout: record_layout, size: TITLE, flex_shrink: 0.0)]
    pub record_title: nwg::Label,
    #[nwg_control(parent: record_card, text: "test1 未连接", readonly: true)]
    #[nwg_layout_item(layout: record_layout, size: WIFI_TEXT, flex_shrink: 0.0)]
    pub record_wifi_text: nwg::TextInput,
    #[nwg_control(parent: record_card, text: "设备 IP")]
    #[nwg_layout_item(layout: record_layout, size: IP_LABEL, flex_shrink: 0.0)]
    pub record_ip_label: nwg::Label,
    #[nwg_control(parent: record_card, text: "--", readonly: true)]
    #[nwg_layout_item(layout: record_layout, size: IP_VALUE, flex_shrink: 0.0)]
    pub record_ip_text: nwg::TextInput,
    #[nwg_control(parent: record_card, text: "录音模式")]
    #[nwg_layout_item(layout: record_layout, size: MODE_LABEL, flex_shrink: 0.0)]
    pub record_mode_label: nwg::Label,
    #[nwg_control(parent: record_card, text: "模式1  MIC_RAW + AEC_REF", flags: "VISIBLE|GROUP")]
    #[nwg_layout_item(layout: record_layout, size: MODE_ONE, flex_shrink: 0.0)]
    pub record_mode1_radio: nwg::RadioButton,
    #[nwg_control(parent: record_card, text: "模式2  MIC_RAW + AEC_OUT")]
    #[nwg_layout_item(layout: record_layout, size: MODE_TWO, flex_shrink: 0.0)]
    pub record_mode2_radio: nwg::RadioButton,
    #[nwg_control(parent: record_card, text: "进入")]
    #[nwg_layout_item(layout: record_layout, size: RECORD_BUTTON, flex_shrink: 0.0)]
    pub record_enter_button: nwg::Button,
    #[nwg_control(parent: record_card, text: "开始")]
    #[nwg_layout_item(layout: record_layout, size: RECORD_BUTTON, flex_shrink: 0.0)]
    pub record_start_button: nwg::Button,
    #[nwg_control(parent: record_card, text: "停止")]
    #[nwg_layout_item(layout: record_layout, size: RECORD_BUTTON, flex_shrink: 0.0)]
    pub record_stop_button: nwg::Button,
    #[nwg_control(parent: record_card, text: "退出")]
    #[nwg_layout_item(layout: record_layout, size: RECORD_BUTTON, flex_shrink: 0.0)]
    pub record_exit_button: nwg::Button,
    #[nwg_control(parent: record_card, text: "空闲", readonly: true)]
    #[nwg_layout_item(layout: record_layout, size: RECORD_STATE, flex_shrink: 0.0)]
    pub record_state_text: nwg::TextInput,
    #[nwg_control(parent: record_card, text: "选择单声道 WAV")]
    #[nwg_layout_item(layout: record_layout, size: CHOOSE_BUTTON, flex_shrink: 0.0)]
    pub wav_choose_button: nwg::Button,
    #[nwg_control(parent: record_card, text: "循环")]
    #[nwg_layout_item(layout: record_layout, size: LOOP_CHECK, flex_shrink: 0.0)]
    pub play_loop_check: nwg::CheckBox,
    #[nwg_control(parent: record_card, text: "播放")]
    #[nwg_layout_item(layout: record_layout, size: PLAY_BUTTON, flex_shrink: 0.0)]
    pub play_start_button: nwg::Button,
    #[nwg_control(parent: record_card, text: "停止")]
    #[nwg_layout_item(layout: record_layout, size: PLAY_BUTTON, flex_shrink: 0.0)]
    pub play_stop_button: nwg::Button,
    #[nwg_control(parent: record_card, readonly: true)]
    #[nwg_layout_item(layout: record_layout, size: FULL_ROW, flex_shrink: 0.0)]
    pub play_file_text: nwg::TextInput,
    #[nwg_control(parent: record_card, text: "HTTP 地址")]
    #[nwg_layout_item(layout: record_layout, size: LABEL, flex_shrink: 0.0)]
    pub http_address_label: nwg::Label,
    #[nwg_control(parent: record_card, text: "--", readonly: true)]
    #[nwg_layout_item(layout: record_layout, size: WIDE_INPUT, flex_shrink: 0.0)]
    pub http_address_text: nwg::TextInput,

    #[nwg_control(parent: controls_content, flags: "VISIBLE")]
    #[nwg_layout_item(layout: controls_layout, size: CURVE_CARD)]
    pub curve_card: nwg::Frame,
    #[nwg_layout(parent: curve_card, flex_direction: FlexDirection::Row,
        flex_wrap: FlexWrap::Wrap, align_content: AlignContent::FlexStart,
        padding: CARD_PAD, auto_spacing: Some(4))]
    pub curve_layout: nwg::FlexboxLayout,
    #[nwg_control(parent: curve_card, text: "音量曲线 (0x0204)")]
    #[nwg_layout_item(layout: curve_layout, size: TITLE)]
    pub curve_title: nwg::Label,
    #[nwg_control(parent: curve_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: curve_layout, size: SLIDER_ROW)]
    pub curve_row: nwg::Frame,
    #[nwg_layout(parent: curve_row, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center, auto_spacing: Some(6))]
    pub curve_row_layout: nwg::FlexboxLayout,
    #[nwg_control(parent: curve_row, text: "曲线类型")]
    #[nwg_layout_item(layout: curve_row_layout,
        size: Size { width: D::Points(120.0), height: D::Points(30.0) })]
    pub curve_type_label: nwg::Label,
    #[nwg_control(parent: curve_row, collection: vec!["默认曲线", "对数曲线", "自定义曲线"])]
    #[nwg_layout_item(layout: curve_row_layout,
        size: Size { width: D::Points(260.0), height: D::Points(30.0) })]
    pub curve_type_combo: nwg::ComboBox<&'static str>,
    #[nwg_control(parent: curve_row, text: "下发曲线")]
    #[nwg_layout_item(layout: curve_row_layout, size: CURVE_BUTTON)]
    pub curve_apply_button: nwg::Button,
    #[nwg_control(parent: curve_row, text: "待下发")]
    #[nwg_layout_item(layout: curve_row_layout, size: CURVE_STATE)]
    pub curve_state_text: nwg::Label,
    #[nwg_control(parent: curve_card, text: "使用模组内置默认音量表，下发后清除模组中保存的曲线")]
    #[nwg_layout_item(layout: curve_layout, size: DEFAULT_TEXT)]
    pub curve_default_text: nwg::Label,
    #[nwg_control(parent: curve_card, text: "最大dB")]
    #[nwg_layout_item(layout: curve_layout, size: LOG_LABEL)]
    pub curve_max_label: nwg::Label,
    #[nwg_control(parent: curve_card, text: "-1.00")]
    #[nwg_layout_item(layout: curve_layout, size: LOG_INPUT)]
    pub curve_max_input: nwg::TextInput,
    #[nwg_control(parent: curve_card, text: "最小dB")]
    #[nwg_layout_item(layout: curve_layout, size: LOG_LABEL)]
    pub curve_min_label: nwg::Label,
    #[nwg_control(parent: curve_card, text: "-30.00")]
    #[nwg_layout_item(layout: curve_layout, size: LOG_INPUT)]
    pub curve_min_input: nwg::TextInput,
    #[nwg_control(parent: curve_card, text: "系数K")]
    #[nwg_layout_item(layout: curve_layout, size: LOG_LABEL)]
    pub curve_k_label: nwg::Label,
    #[nwg_control(parent: curve_card, text: "3.00")]
    #[nwg_layout_item(layout: curve_layout, size: LOG_INPUT)]
    pub curve_k_input: nwg::TextInput,
    #[nwg_control(parent: curve_card, text: "v1")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_LABEL)]
    pub curve_v1_label: nwg::Label,
    #[nwg_control(parent: curve_card, text: "-30.00")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_INPUT)]
    pub curve_v1_input: nwg::TextInput,
    #[nwg_control(parent: curve_card, text: "v10")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_LABEL)]
    pub curve_v10_label: nwg::Label,
    #[nwg_control(parent: curve_card, text: "-16.94")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_INPUT)]
    pub curve_v10_input: nwg::TextInput,
    #[nwg_control(parent: curve_card, text: "v20")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_LABEL)]
    pub curve_v20_label: nwg::Label,
    #[nwg_control(parent: curve_card, text: "-13.01")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_INPUT)]
    pub curve_v20_input: nwg::TextInput,
    #[nwg_control(parent: curve_card, text: "v30")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_LABEL)]
    pub curve_v30_label: nwg::Label,
    #[nwg_control(parent: curve_card, text: "-10.61")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_INPUT)]
    pub curve_v30_input: nwg::TextInput,
    #[nwg_control(parent: curve_card, text: "v40")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_LABEL)]
    pub curve_v40_label: nwg::Label,
    #[nwg_control(parent: curve_card, text: "-9.08")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_INPUT)]
    pub curve_v40_input: nwg::TextInput,
    #[nwg_control(parent: curve_card, text: "v50")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_LABEL)]
    pub curve_v50_label: nwg::Label,
    #[nwg_control(parent: curve_card, text: "-7.81")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_INPUT)]
    pub curve_v50_input: nwg::TextInput,
    #[nwg_control(parent: curve_card, text: "v60")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_LABEL)]
    pub curve_v60_label: nwg::Label,
    #[nwg_control(parent: curve_card, text: "-6.78")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_INPUT)]
    pub curve_v60_input: nwg::TextInput,
    #[nwg_control(parent: curve_card, text: "v70")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_LABEL)]
    pub curve_v70_label: nwg::Label,
    #[nwg_control(parent: curve_card, text: "-5.90")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_INPUT)]
    pub curve_v70_input: nwg::TextInput,
    #[nwg_control(parent: curve_card, text: "v80")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_LABEL)]
    pub curve_v80_label: nwg::Label,
    #[nwg_control(parent: curve_card, text: "-5.14")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_INPUT)]
    pub curve_v80_input: nwg::TextInput,
    #[nwg_control(parent: curve_card, text: "v90")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_LABEL)]
    pub curve_v90_label: nwg::Label,
    #[nwg_control(parent: curve_card, text: "-4.48")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_INPUT)]
    pub curve_v90_input: nwg::TextInput,
    #[nwg_control(parent: curve_card, text: "v100")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_LABEL)]
    pub curve_v100_label: nwg::Label,
    #[nwg_control(parent: curve_card, text: "-3.88")]
    #[nwg_layout_item(layout: curve_layout, size: CUSTOM_INPUT)]
    pub curve_v100_input: nwg::TextInput,

    #[nwg_control(parent: display_frame, flags: "VISIBLE")]
    #[nwg_layout_item(layout: display_layout, size: PREVIEW_CARD)]
    pub preview_card: nwg::Frame,
    #[nwg_layout(parent: preview_card, flex_direction: FlexDirection::Column,
        padding: CARD_PAD, auto_spacing: Some(4))]
    pub preview_layout: nwg::FlexboxLayout,
    /// 曲线预览标题行，标题与坐标说明并排。
    #[nwg_control(parent: preview_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: preview_layout, size: PREVIEW_HEADER)]
    pub preview_header: nwg::Frame,
    #[nwg_layout(parent: preview_header, flex_direction: FlexDirection::Row,
        align_items: AlignItems::Center)]
    pub preview_header_layout: nwg::FlexboxLayout,
    #[nwg_control(parent: preview_header, text: "音量曲线预览")]
    #[nwg_layout_item(layout: preview_header_layout, flex_grow: 1.0, size: PREVIEW_TITLE)]
    pub preview_title: nwg::Label,
    #[nwg_control(parent: preview_header, text: "横轴音量 0~100 · 纵轴 dB")]
    #[nwg_layout_item(layout: preview_header_layout, size: PREVIEW_CAPTION)]
    pub preview_caption: nwg::Label,
    pub curve_canvas: RefCell<nwg::ExternCanvas>,
    /// 曲线预览与设备回包之间的拖动手柄。

    #[nwg_control(parent: display_frame, flags: "VISIBLE")]
    #[nwg_layout_item(layout: display_layout,
        size: Size { width: D::Points(6.0), height: D::Percent(1.0) })]
    pub inner_split_handle: nwg::Frame,
    /// 音频内层分栏状态。
    pub inner_split: RefCell<Splitter>,

    #[nwg_control(parent: display_frame, flags: "VISIBLE")]
    #[nwg_layout_item(layout: display_layout, size: STATE_CARD)]
    pub state_card: nwg::Frame,
    #[nwg_control(parent: state_card, flags: "VISIBLE")]
    pub state_content: nwg::Frame, // 完整设备回包内容，不随分栏变小而丢字段。
    #[nwg_control(parent: state_card, range: Some(0..1), pos: Some(0), flags: "VERTICAL")]
    pub state_scroll: nwg::ScrollBar, // 下方分栏过矮时可滚动查看结果。
    #[nwg_layout(parent: state_content, flex_direction: FlexDirection::Row,
        flex_wrap: FlexWrap::Wrap, align_content: AlignContent::FlexStart,
        padding: CARD_PAD, auto_spacing: Some(4))]
    pub state_layout: nwg::FlexboxLayout,
    #[nwg_control(parent: state_content, text: "设备回包")]
    #[nwg_layout_item(layout: state_layout, size: STATE_TITLE)]
    pub state_title: nwg::Label,
    #[nwg_control(parent: state_content, text: "刷新")]
    #[nwg_layout_item(layout: state_layout, size: REFRESH_BUTTON)]
    pub audio_refresh_button: nwg::Button,
    #[nwg_control(parent: state_content, text: "音量")]
    #[nwg_layout_item(layout: state_layout, size: STATE_MINI_LABEL)]
    pub state_volume_label: nwg::Label,
    #[nwg_control(parent: state_content, text: "--", readonly: true)]
    #[nwg_layout_item(layout: state_layout, size: STATE_MINI_VALUE)]
    pub state_volume_text: nwg::TextInput,
    #[nwg_control(parent: state_content, text: "MIC 增益")]
    #[nwg_layout_item(layout: state_layout, size: STATE_MINI_LABEL)]
    pub state_mic_label: nwg::Label,
    #[nwg_control(parent: state_content, text: "--", readonly: true)]
    #[nwg_layout_item(layout: state_layout, size: STATE_MINI_VALUE)]
    pub state_mic_text: nwg::TextInput,
    #[nwg_control(parent: state_content, text: "AEC 增益")]
    #[nwg_layout_item(layout: state_layout, size: STATE_MINI_LABEL)]
    pub state_aec_label: nwg::Label,
    #[nwg_control(parent: state_content, text: "--", readonly: true)]
    #[nwg_layout_item(layout: state_layout, size: STATE_MINI_VALUE)]
    pub state_aec_text: nwg::TextInput,
    #[nwg_control(parent: state_content, text: "录音指标")]
    #[nwg_layout_item(layout: state_layout, size: CURVE_SECTION)]
    pub record_metrics_title: nwg::Label,
    #[nwg_control(parent: state_content, text: "连接")]
    #[nwg_layout_item(layout: state_layout, size: STATE_LABEL)]
    pub record_conn_label: nwg::Label,
    #[nwg_control(parent: state_content, text: "未连接", readonly: true)]
    #[nwg_layout_item(layout: state_layout, size: STATE_VALUE)]
    pub record_conn_text: nwg::TextInput,
    #[nwg_control(parent: state_content, text: "文件")]
    #[nwg_layout_item(layout: state_layout, size: STATE_LABEL)]
    pub record_file_label: nwg::Label,
    #[nwg_control(parent: state_content, text: "--", readonly: true)]
    #[nwg_layout_item(layout: state_layout, size: STATE_VALUE)]
    pub record_file_integrity_text: nwg::TextInput,
    #[nwg_control(parent: state_content, text: "采集")]
    #[nwg_layout_item(layout: state_layout, size: STATE_LABEL)]
    pub record_metrics_label: nwg::Label,
    #[nwg_control(parent: state_content, readonly: true, flags: "VISIBLE")]
    #[nwg_layout_item(layout: state_layout, size: METRICS_BOX)]
    pub record_metrics_text: nwg::TextBox,
    #[nwg_control(parent: state_content, text: "播放")]
    #[nwg_layout_item(layout: state_layout, size: STATE_LABEL)]
    pub play_state_label: nwg::Label,
    #[nwg_control(parent: state_content, text: "未播放", readonly: true)]
    #[nwg_layout_item(layout: state_layout, size: STATE_VALUE)]
    pub play_state_text: nwg::TextInput,
    #[nwg_control(parent: state_content, text: "设备")]
    #[nwg_layout_item(layout: state_layout, size: STATE_LABEL)]
    pub record_detail_label: nwg::Label,
    #[nwg_control(parent: state_content, text: "等待设备状态", readonly: true, flags: "VISIBLE")]
    #[nwg_layout_item(layout: state_layout, size: DEVICE_BOX)]
    pub record_detail_text: nwg::TextBox,
}
/// 同时设置滑条最小和最大档位。

fn set_track_range(slider: &nwg::TrackBar, minimum: usize, maximum: usize)
{
    slider.set_range_min(minimum);
    slider.set_range_max(maximum);
}

impl AudioPage {
    /// 根据设备回包字段所需高度调整滚动范围，空间足够时隐藏滚动条。

    pub fn resize_state(&self)
    {
        super::size_scroll_area(&self.state_card, &self.state_content, &self.state_scroll, 410);
    }
    /// 按五张卡片和实际视口高度更新滚动范围，无返回值。

    pub fn resize_controls(&self)
    {
        // 五张卡片各 6px 上下外边距，加内容层 6px 上下内边距。
        let height = VOLUME_HEIGHT + GAIN_HEIGHT + SENS_HEIGHT + RECORD_HEIGHT + CURVE_HEIGHT + 72;
        super::size_scroll_area(&self.controls_frame, &self.controls_content, &self.controls_scroll, height);
    }
    /// 设置音量与 MIC/AEC 增益的档位；self 为已创建的音频页。

    fn init_gain_sliders(&self)
    {
        set_track_range(&self.volume_slider, 0, 100);
        self.volume_slider.set_pos(50);
        set_track_range(&self.mic_gain_slider, 0, 19);
        self.mic_gain_slider.set_pos(4);
        set_track_range(&self.aec_gain_slider, 0, 19);
        self.aec_gain_slider.set_pos(4);
    }
    /// 设置两路灵敏度滑条；0..200 对应 -10.0..10.0，步进 0.1。

    fn init_sens_sliders(&self)
    {
        set_track_range(&self.sens_wakeup_slider, 0, 200);
        self.sens_wakeup_slider.set_pos(100);
        set_track_range(&self.sens_cmd_slider, 0, 200);
        self.sens_cmd_slider.set_pos(100);
        self.sens_actual_text.set_text(concat!(
            "US673 默认阈值: 唤醒词 -4 / 命令词 -4\r\n",
            "-> 实际阈值: 唤醒词 -4.0 / 命令词 -4.0"
        ));
    }
    /// 设置录音模式、循环选项和文件提示；self 为已创建的音频页。

    fn init_record_controls(&self)
    {
        self.record_mode1_radio.set_check_state(nwg::RadioButtonState::Checked);
        self.record_mode2_radio.set_check_state(nwg::RadioButtonState::Unchecked);
        self.play_loop_check.set_check_state(nwg::CheckBoxState::Unchecked);
        self.play_file_text.set_text("未选择 WAV（16bit/单声道，自动转16kHz）");
    }
    /// 设置曲线默认类型；参数初值已随输入框创建。

    fn init_curve_controls(&self)
    {
        self.curve_type_combo.set_selection(Some(0));
    }
    /// 设置录音采集的完整指标占位文本；self 为已创建的音频页。

    fn init_record_metrics(&self)
    {
        self.record_metrics_text.set_text(concat!(
            "帧 0 · PCM 0 B · 0.00s · 0.0KB/s · 序号 --\r\n",
            "缺失 0 · 不完整 0 · 设备队列丢帧 0 · WS错误 0\r\n",
            "CH1 peak/rms 0/0.0 clip 0 · CH2 peak/rms 0/0.0 clip 0"
        ));
    }
    /// 父卡片建好后创建曲线画布，避免 ExternCanvas 先于父窗口创建。

    fn init_curve_canvas(&self)
    {
        if !self.curve_canvas.borrow().handle.blank()
        {
            return;
        }
        nwg::ExternCanvas::builder()
            .parent(Some(&self.preview_card))
            .build(&mut *self.curve_canvas.borrow_mut())
            .expect("创建音量曲线画布失败");
        let style = Style {
            size: Size { width: FULL, height: D::Auto },
            flex_grow: 1.0,
            ..Default::default()
        };
        self.preview_layout.add_child(&*self.curve_canvas.borrow(), style)
            .expect("音量曲线画布加入布局失败");
    }

    /// 按曲线类型只把当前参数组放回布局；隐藏控件不再占位，避免切换后留下空槽。
    pub fn set_curve_kind(&self, kind: usize)
    {
        self.set_curve_label(&self.curve_default_text, kind == 0, DEFAULT_TEXT);
        for label in [&self.curve_max_label, &self.curve_min_label, &self.curve_k_label]
        {
            self.set_curve_label(label, kind == 1, LOG_LABEL);
        }
        for input in [&self.curve_max_input, &self.curve_min_input, &self.curve_k_input]
        {
            self.set_curve_input(input, kind == 1, LOG_INPUT);
        }
        for label in [
            &self.curve_v1_label, &self.curve_v10_label, &self.curve_v20_label,
            &self.curve_v30_label, &self.curve_v40_label, &self.curve_v50_label,
            &self.curve_v60_label, &self.curve_v70_label, &self.curve_v80_label,
            &self.curve_v90_label, &self.curve_v100_label,
        ]
        {
            self.set_curve_label(label, kind == 2, CUSTOM_LABEL);
        }
        for input in [
            &self.curve_v1_input, &self.curve_v10_input, &self.curve_v20_input,
            &self.curve_v30_input, &self.curve_v40_input, &self.curve_v50_input,
            &self.curve_v60_input, &self.curve_v70_input, &self.curve_v80_input,
            &self.curve_v90_input, &self.curve_v100_input,
        ]
        {
            self.set_curve_input(input, kind == 2, CUSTOM_INPUT);
        }
        let _ = self.curve_layout.fit();
    }

    /// 按 active 增删曲线标签；size 为标签在曲线卡里的固定尺寸。
    fn set_curve_label(&self, label: &nwg::Label, active: bool, size: Size<D>)
    {
        if active && !self.curve_layout.has_child(label)
        {
            let _ = self.curve_layout.add_child(label, Style { size, margin: CURVE_ITEM_GAP, ..Default::default() });
        }
        else if !active && self.curve_layout.has_child(label)
        {
            self.curve_layout.remove_child(label);
        }
        label.set_visible(active);
    }

    /// 按 active 增删曲线输入框；size 为输入框在曲线卡里的固定尺寸。
    fn set_curve_input(&self, input: &nwg::TextInput, active: bool, size: Size<D>)
    {
        if active && !self.curve_layout.has_child(input)
        {
            let _ = self.curve_layout.add_child(input, Style { size, margin: CURVE_ITEM_GAP, ..Default::default() });
        }
        else if !active && self.curve_layout.has_child(input)
        {
            self.curve_layout.remove_child(input);
        }
        input.set_visible(active);
    }
    /// 初始化全部音频控件；self 为已完成 build_partial 的音频页，无返回值。

    pub fn init(&self)
    {
        self.init_gain_sliders();
        *self.outer_split.borrow_mut() = Splitter::new(SplitDirection::Vertical, 0.58, 260.0, 160.0);
        *self.inner_split.borrow_mut() = Splitter::new(SplitDirection::Horizontal, 0.52, 300.0, 300.0);
        self.init_sens_sliders();
        self.init_record_controls();
        self.init_curve_controls();
        self.init_record_metrics();
        self.init_curve_canvas();
    }
}
