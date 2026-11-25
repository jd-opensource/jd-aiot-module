/* ========================== CloudPage 框架卡 ==========================
 * 职责：创建 JOYINSIDE 云页的全部控件与 Flexbox 布局，不执行云业务。
 *
 *   来源（入口 3）              本模块调用链                         去向（出口 1）
 * ① 根窗口 ─► nwg_partial ─► build_partial ─► 公共控件与布局字段
 * ② 根窗口 ─► init ─► 默认参数 / 折叠凭据 / 选择对话日志页
 * ③ 折叠按钮 ─[根窗口绑定事件]─► toggle_credentials ─► 凭据区显隐与高度
 *
 * [前置条件] 根窗口先构建 partial，再调用 init；按钮事件由根窗口统一绑定。
 * 时序：外部 Frame → 构建控件 → 构建 Flexbox → init → 根窗口接业务。
 * 出口：公共控件句柄；本文件不联网、不读写文件、不播放音频。
 * 文件职责：cloud_page.rs 只负责云页视图、默认显示值和凭据折叠。
 * ==================================================================== */

use native_windows_gui as nwg;
use std::cell::RefCell;
use super::splitter::{SplitDirection, Splitter};
use native_windows_derive::NwgPartial;
use nwg::stretch::{
    geometry::{Rect, Size},
    style::{Dimension as D, FlexDirection, FlexWrap, Style},
};

/// 四个 TTS 参数既允许输入又保留候选。只替换 NWG 固定为 DROPDOWNLIST 的创建步骤，
/// 创建后仍由原来的 ComboBox 管理字体、列表、选择、布局及销毁。
#[derive(Default)]
struct EditableCombo
{
    parent: Option<nwg::ControlHandle>, // 所在参数行，在构建期指定。
    values: Vec<String>,                // 初始化后交给 NWG，不长期保留第二份列表。
}

impl EditableCombo
{
    /// 返回供 NwgPartial 使用的空构建器，无入口参数。
    fn builder() -> Self
    {
        Self::default()
    }

    /// 设置参数行 parent，返回构建器以继续设置候选值。
    fn parent(mut self, parent: &nwg::Frame) -> Self
    {
        self.parent = Some(parent.handle);
        self
    }

    /// 接收候选项 values，返回构建器；用户输入不必存在于候选表。
    fn collection(mut self, values: Vec<String>) -> Self
    {
        self.values = values;
        self
    }

    /// 在目标 combo 中建立一个带编辑区的原生组合框；缺父窗口或创建失败返回 NWG 错误。
    fn build(self, combo: &mut nwg::ComboBox<String>) -> Result<(), nwg::NwgError>
    {
        use winapi::um::winuser::{CBS_AUTOHSCROLL, CBS_DROPDOWN, WS_CHILD, WS_VSCROLL};
        let parent = self.parent.ok_or_else(|| nwg::NwgError::no_parent("EditableCombo"))?; // 与原下拉框共用父容器。
        *combo = nwg::ComboBox::default();
        combo.handle = nwg::ControlBase::build_hwnd()
            .class_name(combo.class_name())
            .flags(combo.flags() | WS_CHILD | WS_VSCROLL | CBS_DROPDOWN | CBS_AUTOHSCROLL)
            .size((100, 200))
            .parent(Some(parent))
            .build()?;
        combo.set_font(nwg::Font::global_default().as_ref());
        combo.set_collection(self.values);
        Ok(())
    }
}

const CONTROL_PANEL_SIZE: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Percent(0.42),
};
const LOG_PANEL_SIZE: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Percent(0.58),
};
const ROW_SIZE: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Points(44.0),
};
const HEADER_SIZE: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Points(48.0),
};
const TEXT_INPUT_SIZE: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Points(72.0),
};
const CREDENTIAL_LABEL_SIZE: Size<D> = Size {
    width: D::Percent(0.36),
    height: D::Points(35.0),
};
const CREDENTIAL_INPUT_SIZE: Size<D> = Size {
    width: D::Percent(0.64),
    height: D::Points(35.0),
};
const BUTTON_SIZE: Size<D> = Size {
    width: D::Points(100.0),
    height: D::Points(34.0),
};
const PARAM_LABEL_SIZE: Size<D> = Size {
    width: D::Points(110.0),
    height: D::Points(35.0),
};
const PARAM_INPUT_SIZE: Size<D> = Size {
    width: D::Points(90.0),
    height: D::Points(35.0),
};
const SYNTH_CARD_SIZE: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Points(390.0),
};
const STATUS_SIZE: Size<D> = Size {
    width: D::Percent(1.0),
    height: D::Points(35.0),
};
const CARD_PADDING: Rect<D> = Rect {
    start: D::Points(12.0),
    end: D::Points(12.0),
    top: D::Points(8.0),
    bottom: D::Points(10.0),
};

const VOICE_LABELS: &[&str] = &[
    "老年 (40566)", "萌音女童-花花酱-fast (40565)",
    "元萝卜专用-童声 (40502)", "青年-甜美型 (40503)", "F09-Merge-Happy-ZH-EN (32010)",
    "童趣机械 (40261)", "张仲景 (40491)", "猪小弟 (40490)",
    "猪二哥 (40489)", "猪大哥 (40488)", "猪八戒-学而思专用 (40487)",
    "唐僧 (40486)", "孙悟空-学而思专用 (40485)", "沙和尚 (40484)",
    "哪吒-粗声-学而思专用 (40483)", "哪吒-细声-学而思专用 (40482)", "摩比豆-学而思专用 (40481)",
    "白雪公主-学而思专用 (40480)", "砹客慧销 (40470)", "喜洋洋-阴暗版 (40469)",
    "F14 青年-温柔型 (40468)", "F25 青年-温情范 (40245)", "天才男童-儿童音 (31076)",
    "懒洋洋-0812 (40427)", "F45-青年-甜美女 (40246)", "喜洋洋 (40424)",
    "懒洋洋-兴奋 (40422)", "懒洋洋-正常 (40421)", "xiaoting (40420)",
    "兔子警官 (40418)", "京小朵 (7002)", "活泼少女 (40212)",
    "元气少女 (40210)", "俏皮甜美女生 (40309)", "DB-joydog-happy (31049)",
    "F06-少年-萝莉音 (40229)", "爽朗男大 (40366)", "清澈少年 (40198)",
    "DB-joydog-neutral (31042)", "精品音色-自然童声-十八 (30067)", "F19-少女-淘气型 (40409)",
    "上影哪吒-自然版 (40407)", "自然童声-十八 (40027)", "萌宠音-富贵 (40094)",
    "萌音女童-花花酱 (40030)", "清脆童声-奶芙 (40033)", "上影哪吒-情感丰沛版 (40408)",
    "纯真少女-TTT (40252)", "可爱童声-TTT (40351)", "儒雅上司 (40280)",
    "美声-男声 (40283)", "F08 少年-淘气型 (40230)", "自然对话风格F12 (40001)",
    "撒贝宁 (40318)", "中年磁性男 (40169)", "男童声 (40186)",
    "F14-少年-萝莉可爱型 (40231)", "小犀 (40228)", "男性青年 (40200)", "原神可莉 (40573)",
    "懒洋洋 (40574)", "洛天依 (40575)", "冰雪奇缘-娜娜 (40576)",
    "王建华老师 (40579)", "赛赛猫3 (40594)", "哪吒修复版 (40596)",
    "04-podcast-nan (32052)", "04-podcast-nv (32053)", "F09-Merge-Happy-ZH-EN-EMO (32075)",
    "京造球球 (40614)", "卢卡 (40615)", "绒创音色复刻 (40622)",
    "娇羞女友 (40258)", "摩比-中英文音色 (32086)", "傲娇女声 (40578)",
    "天才儿童 (40577)", "F08 少年-淘气型-英文美式发音优化版 (40665)", "奶凶男童声 (40666)",
    "定制-丧气牛马 (40664)", "床垫-女声-年轻 (40673)", "BABYGO (40674)",
    "liangyucheng-rmsil (32094)", "qsnd_english_teacher (40678)", "saisaimao_english_teacher (40680)",
    "毛哥 (40691)", "xiaohaigui (40682)", "xiaohuli (40683)",
    "xiaotiane (40684)", "shulan (32105)", "xiaozhangyu (40686)",
    "xiongmao (32110)", "huahuajiang_prompt (32099)", "定制-福尔摩斯 (40693)",
    "上影哪吒-自然版-英式英语 (32103)", "球球英文 (32100)", "爽朗男大-VC东东英语 (32095)",
    "WAlulu (40726)", "hls (40730)", "宇树R1 (40775)",
    "TCL复刻音色2.0 (40779)", "上美影孙悟空私 (40795)", "上美影黑猫警长私 (40796)",
    "TCL复刻音色3.0 (40801)", "TCL复刻音色4.0 (40807)", "zdeer女声 (40808)",
    "zdeer男声 (40809)", "32102 (32102)", "F08-少年-淘气型 (32097)",
    "京造娃娃-录制 (32116)", "西高地小狗 (40810)", "xiaoxi_prompt (32104)",
    "云朵兔测试 (40815)", "贝乐虎-原声 (40819)",
];

#[derive(Default, NwgPartial)]
pub struct CloudPage {
    #[nwg_control(flags: "VISIBLE")]
    pub root: nwg::Frame,                              // 页面根容器。
    #[nwg_layout(parent: root, flex_direction: FlexDirection::Column, auto_spacing: Some(6))]
    pub root_layout: nwg::FlexboxLayout,               // 页面纵向布局。

    #[nwg_control(parent: root, flags: "VISIBLE")]
    #[nwg_layout_item(layout: root_layout, flex_grow: 1.0,
        size: Size { width: D::Percent(1.0), height: D::Auto })]
    pub body: nwg::Frame,                              // 左右分栏容器。
    #[nwg_layout(parent: body, flex_direction: FlexDirection::Column, auto_spacing: Some(8))]
    pub body_layout: nwg::FlexboxLayout,               // 左右分栏布局。
    #[nwg_control(parent: body, flags: "VISIBLE")]
    #[nwg_layout_item(layout: body_layout, size: CONTROL_PANEL_SIZE)]
    pub controls_panel: nwg::Frame,                    // 左侧控制区。
    #[nwg_control(parent: controls_panel, flags: "VISIBLE")]
    pub controls_content: nwg::Frame,
    #[nwg_layout(parent: controls_content, flex_direction: FlexDirection::Column, auto_spacing: Some(6))]
    pub controls_layout: nwg::FlexboxLayout,           // 左侧卡片布局。

    #[nwg_control(parent: controls_content, flags: "VISIBLE")]
    #[nwg_layout_item(layout: controls_layout, size: credential_size(false))]
    pub credential_card: nwg::Frame,                   // 凭据卡片。
    #[nwg_layout(parent: credential_card, flex_direction: FlexDirection::Column,
        auto_spacing: Some(4), padding: CARD_PADDING)]
    pub credential_layout: nwg::FlexboxLayout,         // 凭据卡片布局。
    #[nwg_control(parent: credential_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: credential_layout, size: HEADER_SIZE)]
    pub credential_header: nwg::Frame,                 // 凭据标题行。
    #[nwg_layout(parent: credential_header, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub credential_header_layout: nwg::FlexboxLayout,  // 凭据标题行布局。
    #[nwg_control(parent: credential_header, text: "JOYINSIDE 凭据")]
    #[nwg_layout_item(layout: credential_header_layout,
        size: Size { width: D::Points(240.0), height: D::Points(34.0) })]
    pub credential_title: nwg::Label,                  // 凭据标题。
    #[nwg_control(parent: credential_header, text: "")]
    #[nwg_layout_item(layout: credential_header_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(34.0) })]
    pub credential_token_label: nwg::Label,            // 当前 botId 提示。
    #[nwg_control(parent: credential_header, text: "显示凭据")]
    #[nwg_layout_item(layout: credential_header_layout, size: BUTTON_SIZE)]
    pub toggle_credentials_button: nwg::Button,        // 折叠或展开凭据。
    #[nwg_control(parent: credential_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: credential_layout, flex_grow: 1.0,
        size: Size { width: D::Percent(1.0), height: D::Auto })]
    pub credential_body: nwg::Frame,                   // 可折叠凭据内容。
    #[nwg_layout(parent: credential_body, flex_direction: FlexDirection::Row,
        flex_wrap: FlexWrap::Wrap, auto_spacing: Some(0))]
    pub credential_fields_layout: nwg::FlexboxLayout,  // 七项凭据的换行布局。

    #[nwg_control(parent: credential_body, text: "accessKeyID")]
    #[nwg_layout_item(layout: credential_fields_layout, size: CREDENTIAL_LABEL_SIZE)]
    pub access_key_id_label: nwg::Label,               // Access Key ID 标签。
    #[nwg_control(parent: credential_body, text: "")]
    #[nwg_layout_item(layout: credential_fields_layout, size: CREDENTIAL_INPUT_SIZE)]
    pub access_key_id_input: nwg::TextInput,           // Access Key ID 输入。
    #[nwg_control(parent: credential_body, text: "accessKeySecret")]
    #[nwg_layout_item(layout: credential_fields_layout, size: CREDENTIAL_LABEL_SIZE)]
    pub access_key_secret_label: nwg::Label,           // Access Key Secret 标签。
    #[nwg_control(parent: credential_body, text: "")]
    #[nwg_layout_item(layout: credential_fields_layout, size: CREDENTIAL_INPUT_SIZE)]
    pub access_key_secret_input: nwg::TextInput,       // Access Key Secret 输入。
    #[nwg_control(parent: credential_body, text: "appId")]
    #[nwg_layout_item(layout: credential_fields_layout, size: CREDENTIAL_LABEL_SIZE)]
    pub app_id_label: nwg::Label,                      // appId 标签。
    #[nwg_control(parent: credential_body, text: "")]
    #[nwg_layout_item(layout: credential_fields_layout, size: CREDENTIAL_INPUT_SIZE)]
    pub app_id_input: nwg::TextInput,                  // appId 输入。
    #[nwg_control(parent: credential_body, text: "vendorId")]
    #[nwg_layout_item(layout: credential_fields_layout, size: CREDENTIAL_LABEL_SIZE)]
    pub vendor_id_label: nwg::Label,                   // vendorId 标签。
    #[nwg_control(parent: credential_body, text: "")]
    #[nwg_layout_item(layout: credential_fields_layout, size: CREDENTIAL_INPUT_SIZE)]
    pub vendor_id_input: nwg::TextInput,               // vendorId 输入。
    #[nwg_control(parent: credential_body, text: "sn (设备SN/MAC)")]
    #[nwg_layout_item(layout: credential_fields_layout, size: CREDENTIAL_LABEL_SIZE)]
    pub device_id_label: nwg::Label,                   // 设备 SN/MAC 标签。
    #[nwg_control(parent: credential_body, text: "")]
    #[nwg_layout_item(layout: credential_fields_layout, size: CREDENTIAL_INPUT_SIZE)]
    pub device_id_input: nwg::TextInput,               // Python sn/deviceId 输入。
    #[nwg_control(parent: credential_body, text: "botId (自动填)")]
    #[nwg_layout_item(layout: credential_fields_layout, size: CREDENTIAL_LABEL_SIZE)]
    pub bot_id_label: nwg::Label,                      // botId 标签。
    #[nwg_control(parent: credential_body, text: "")]
    #[nwg_layout_item(layout: credential_fields_layout, size: CREDENTIAL_INPUT_SIZE)]
    pub bot_id_input: nwg::TextInput,                  // botId 输入。
    #[nwg_control(parent: credential_body, text: "deviceToken (纯JOYINSIDE无来源,留空)")]
    #[nwg_layout_item(layout: credential_fields_layout, size: CREDENTIAL_LABEL_SIZE)]
    pub device_token_label: nwg::Label,                // deviceToken 标签。
    #[nwg_control(parent: credential_body, text: "")]
    #[nwg_layout_item(layout: credential_fields_layout, size: CREDENTIAL_INPUT_SIZE)]
    pub device_token_input: nwg::TextInput,            // deviceToken 输入。
    #[nwg_control(parent: credential_body, flags: "VISIBLE")]
    #[nwg_layout_item(layout: credential_fields_layout, size: ROW_SIZE)]
    pub credential_actions: nwg::Frame,                // 凭据操作行。
    #[nwg_layout(parent: credential_actions, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub credential_actions_layout: nwg::FlexboxLayout, // 凭据操作行布局。
    #[nwg_control(parent: credential_actions, text: "保存凭据")]
    #[nwg_layout_item(layout: credential_actions_layout, size: BUTTON_SIZE)]
    pub save_credentials_button: nwg::Button,          // 保存凭据按钮。
    #[nwg_control(parent: credential_actions, text: "重新加载")]
    #[nwg_layout_item(layout: credential_actions_layout, size: BUTTON_SIZE)]
    pub reload_credentials_button: nwg::Button,        // 重载凭据按钮。
    #[nwg_control(parent: credential_actions, text: "清除 botId")]
    #[nwg_layout_item(layout: credential_actions_layout, size: BUTTON_SIZE)]
    pub clear_bot_id_button: nwg::Button,              // 清除 botId 按钮。
    #[nwg_control(parent: credential_actions, text: "换产品时需清除旧 botId 重新获取")]
    #[nwg_layout_item(layout: credential_actions_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(34.0) })]
    pub credential_hint: nwg::Label,                   // 更换产品提示。

    #[nwg_control(parent: controls_content, flags: "VISIBLE")]
    #[nwg_layout_item(layout: controls_layout,
        size: Size { width: D::Percent(1.0), height: D::Points(320.0) })]
    pub chat_card: nwg::Frame,                         // 文字对话卡片。
    #[nwg_layout(parent: chat_card, flex_direction: FlexDirection::Column,
        auto_spacing: Some(4), padding: CARD_PADDING)]
    pub chat_layout: nwg::FlexboxLayout,               // 文字对话布局。
    #[nwg_control(parent: chat_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: chat_layout, size: HEADER_SIZE)]
    pub chat_header: nwg::Frame,                       // 对话标题行。
    #[nwg_layout(parent: chat_header, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub chat_header_layout: nwg::FlexboxLayout,        // 对话标题行布局。
    #[nwg_control(parent: chat_header, text: "文字对话")]
    #[nwg_layout_item(layout: chat_header_layout,
        size: Size { width: D::Points(140.0), height: D::Points(34.0) })]
    pub chat_title: nwg::Label,                        // 对话标题。
    #[nwg_control(parent: chat_header, text: "回车发送，Shift+回车换行")]
    #[nwg_layout_item(layout: chat_header_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(34.0) })]
    pub chat_hint: nwg::Label,                         // 输入快捷键提示。
    #[nwg_control(parent: chat_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: chat_layout, size: ROW_SIZE)]
    pub connection_row: nwg::Frame,                    // 连接控制行。
    #[nwg_layout(parent: connection_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub connection_layout: nwg::FlexboxLayout,         // 连接控制行布局。
    #[nwg_control(parent: connection_row, text: "连接")]
    #[nwg_layout_item(layout: connection_layout, size: BUTTON_SIZE)]
    pub connect_button: nwg::Button,                   // 连接云按钮。
    #[nwg_control(parent: connection_row, text: "断开")]
    #[nwg_layout_item(layout: connection_layout, size: BUTTON_SIZE)]
    pub disconnect_button: nwg::Button,                // 断开云按钮。
    #[nwg_control(parent: connection_row, text: "")]
    #[nwg_layout_item(layout: connection_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(34.0) })]
    pub connection_status_label: nwg::Label,           // 连接状态文字。
    #[nwg_control(parent: chat_card, text: "",
        flags: "VSCROLL|AUTOVSCROLL|VISIBLE|TAB_STOP")]
    #[nwg_layout_item(layout: chat_layout, flex_grow: 1.0,
        min_size: Size { width: D::Undefined, height: D::Points(64.0) },
        size: Size { width: D::Percent(1.0), height: D::Auto })]
    pub chat_input: nwg::TextBox,                      // 多行文字对话输入。
    #[nwg_control(parent: chat_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: chat_layout, size: ROW_SIZE)]
    pub chat_actions: nwg::Frame,                      // 对话操作行。
    #[nwg_layout(parent: chat_actions, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub chat_actions_layout: nwg::FlexboxLayout,       // 对话操作行布局。
    #[nwg_control(parent: chat_actions, text: "发送")]
    #[nwg_layout_item(layout: chat_actions_layout, size: BUTTON_SIZE)]
    pub send_button: nwg::Button,                      // 发送文字按钮。
    #[nwg_control(parent: chat_actions, text: "打断")]
    #[nwg_layout_item(layout: chat_actions_layout, size: BUTTON_SIZE)]
    pub interrupt_button: nwg::Button,                 // 打断回复按钮。

    #[nwg_control(parent: controls_content, flags: "VISIBLE")]
    #[nwg_layout_item(layout: controls_layout, size: SYNTH_CARD_SIZE)]
    pub synth_card: nwg::Frame,                        // TTS 合成卡片。
    #[nwg_layout(parent: synth_card, flex_direction: FlexDirection::Column,
        auto_spacing: Some(4), padding: CARD_PADDING)]
    pub synth_layout: nwg::FlexboxLayout,              // TTS 卡片布局。
    #[nwg_control(parent: synth_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: synth_layout, size: HEADER_SIZE)]
    pub synth_header: nwg::Frame,                      // TTS 标题行。
    #[nwg_layout(parent: synth_header, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub synth_header_layout: nwg::FlexboxLayout,       // TTS 标题行布局。
    #[nwg_control(parent: synth_header, text: "TTS 合成")]
    #[nwg_layout_item(layout: synth_header_layout,
        size: Size { width: D::Points(140.0), height: D::Points(34.0) })]
    pub synth_title: nwg::Label,                       // TTS 标题。
    #[nwg_control(parent: synth_header, text: "结果保存到 mp3/ 目录")]
    #[nwg_layout_item(layout: synth_header_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(34.0) })]
    pub synth_hint: nwg::Label,                        // 合成输出目录提示。
    #[nwg_control(parent: synth_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: synth_layout, size: ROW_SIZE)]
    pub synth_actions: nwg::Frame,                     // 合成操作行。
    #[nwg_layout(parent: synth_actions, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub synth_actions_layout: nwg::FlexboxLayout,      // 合成操作行布局。
    #[nwg_control(parent: synth_actions, text: "合成")]
    #[nwg_layout_item(layout: synth_actions_layout, size: BUTTON_SIZE)]
    pub synth_button: nwg::Button,                     // 单条合成按钮。
    #[nwg_control(parent: synth_actions, text: "批量合成")]
    #[nwg_layout_item(layout: synth_actions_layout, size: BUTTON_SIZE)]
    pub batch_synth_button: nwg::Button,               // 批量合成按钮。
    #[nwg_control(parent: synth_actions, text: "试听")]
    #[nwg_layout_item(layout: synth_actions_layout, size: BUTTON_SIZE)]
    pub preview_button: nwg::Button,                   // 试听合成结果按钮。
    #[nwg_control(parent: synth_actions, text: "")]
    #[nwg_layout_item(layout: synth_actions_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(34.0) })]
    pub synth_status_label: nwg::Label,                // 合成进度和结果。
    #[nwg_control(parent: synth_card, text: "",
        flags: "VSCROLL|AUTOVSCROLL|VISIBLE|TAB_STOP")]
    #[nwg_layout_item(layout: synth_layout, size: TEXT_INPUT_SIZE)]
    pub synth_input: nwg::TextBox,                     // 单条或批量合成文本。
    #[nwg_control(parent: synth_card, text: "批量合成: 每行一条文本, 逐条合成保存")]
    #[nwg_layout_item(layout: synth_layout,
        size: Size { width: D::Percent(1.0), height: D::Points(20.0) })]
    pub synth_input_hint: nwg::Label,                  // 批量文本格式提示。
    #[nwg_control(parent: synth_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: synth_layout, size: ROW_SIZE)]
    pub synth_params_top: nwg::Frame,                  // 第一行合成参数。
    #[nwg_layout(parent: synth_params_top, flex_direction: FlexDirection::Row, auto_spacing: Some(4))]
    pub synth_params_top_layout: nwg::FlexboxLayout,   // 第一行参数布局。
    #[nwg_control(parent: synth_params_top, text: "音色")]
    #[nwg_layout_item(layout: synth_params_top_layout,
        size: Size { width: D::Points(60.0), height: D::Points(35.0) })]
    pub voice_label: nwg::Label,                       // 音色标签。
    #[nwg_control(ty: EditableCombo, parent: synth_params_top, collection: voice_labels())]
    #[nwg_layout_item(layout: synth_params_top_layout,
        size: Size { width: D::Points(210.0), height: D::Points(35.0) })]
    pub voice_input: nwg::ComboBox<String>,            // 音色 ID 与中文名。
    #[nwg_control(parent: synth_params_top, text: "音量0.5-10")]
    #[nwg_layout_item(layout: synth_params_top_layout, size: PARAM_LABEL_SIZE)]
    pub volume_label: nwg::Label,                      // 音量标签。
    #[nwg_control(parent: synth_params_top, text: "")]
    #[nwg_layout_item(layout: synth_params_top_layout,
        size: Size { width: D::Points(56.0), height: D::Points(35.0) })]
    pub volume_input: nwg::TextInput,                  // 音量输入。
    #[nwg_control(parent: synth_params_top, text: "语速0.8-1.2")]
    #[nwg_layout_item(layout: synth_params_top_layout,
        size: Size { width: D::Points(110.0), height: D::Points(35.0) })]
    pub speed_label: nwg::Label,                       // 语速标签。
    #[nwg_control(parent: synth_params_top, text: "")]
    #[nwg_layout_item(layout: synth_params_top_layout,
        size: Size { width: D::Points(56.0), height: D::Points(35.0) })]
    pub speed_input: nwg::TextInput,                   // 语速输入。
    #[nwg_control(parent: synth_params_top, text: "采样率")]
    #[nwg_layout_item(layout: synth_params_top_layout,
        size: Size { width: D::Points(64.0), height: D::Points(35.0) })]
    pub sample_rate_label: nwg::Label,                 // 采样率标签。
    #[nwg_control(ty: EditableCombo, parent: synth_params_top,
        collection: vec!["8000".to_string(), "16000".to_string(),
            "24000".to_string(), "32000".to_string()])]
    #[nwg_layout_item(layout: synth_params_top_layout, size: PARAM_INPUT_SIZE)]
    pub sample_rate_input: nwg::ComboBox<String>,      // 采样率选择。
    #[nwg_control(parent: synth_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: synth_layout, size: ROW_SIZE)]
    pub synth_params_bottom: nwg::Frame,               // 第二行合成参数。
    #[nwg_layout(parent: synth_params_bottom, flex_direction: FlexDirection::Row, auto_spacing: Some(4))]
    pub synth_params_bottom_layout: nwg::FlexboxLayout,// 第二行参数布局。
    #[nwg_control(parent: synth_params_bottom, text: "音调-5~5")]
    #[nwg_layout_item(layout: synth_params_bottom_layout, size: PARAM_LABEL_SIZE)]
    pub pitch_label: nwg::Label,                       // 音调标签。
    #[nwg_control(ty: EditableCombo, parent: synth_params_bottom,
        collection: vec!["-5".to_string(), "-4".to_string(), "-3".to_string(),
            "-2".to_string(), "-1".to_string(), "0".to_string(), "1".to_string(),
            "2".to_string(), "3".to_string(), "4".to_string(), "5".to_string()])]
    #[nwg_layout_item(layout: synth_params_bottom_layout, size: PARAM_INPUT_SIZE)]
    pub pitch_input: nwg::ComboBox<String>,            // 音调选择。
    #[nwg_control(parent: synth_params_bottom, text: "情绪")]
    #[nwg_layout_item(layout: synth_params_bottom_layout,
        size: Size { width: D::Points(60.0), height: D::Points(35.0) })]
    pub emotion_label: nwg::Label,                     // 情绪标签。
    #[nwg_control(ty: EditableCombo, parent: synth_params_bottom,
        collection: vec!["中立 (0)".to_string(), "高兴 (1)".to_string(),
            "恐惧 (2)".to_string(), "悲伤 (3)".to_string(), "愤怒 (4)".to_string(),
            "厌恶 (5)".to_string(), "惊讶 (6)".to_string()])]
    #[nwg_layout_item(layout: synth_params_bottom_layout,
        size: Size { width: D::Points(120.0), height: D::Points(35.0) })]
    pub emotion_input: nwg::ComboBox<String>,          // 情绪选择。
    #[nwg_control(parent: synth_params_bottom,
        text: "(音调/情绪为官方引擎参数, WS 协议未公开, 可能不生效)")]
    #[nwg_layout_item(layout: synth_params_bottom_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(35.0) })]
    pub engine_hint: nwg::Label,                       // 引擎参数兼容性提示。
    #[nwg_control(parent: synth_card, flags: "VISIBLE")]
    #[nwg_layout_item(layout: synth_layout, size: ROW_SIZE)]
    pub book_row: nwg::Frame,                          // 有声书状态行。
    #[nwg_layout(parent: book_row, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub book_layout: nwg::FlexboxLayout,               // 有声书状态行布局。
    #[nwg_control(parent: book_row, text: "")]
    #[nwg_layout_item(layout: book_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(34.0) })]
    pub book_status_label: nwg::Label,                 // 当前有声书状态。
    #[nwg_control(parent: book_row, text: "停止有声书")]
    #[nwg_layout_item(layout: book_layout,
        size: Size { width: D::Points(104.0), height: D::Points(34.0) })]
    pub stop_book_button: nwg::Button,                 // 停止有声书按钮。

    /// 控制区垂直滚动条；仅在内容超出视口时显示。
    #[nwg_control(parent: controls_panel, range: Some(0..1), pos: Some(0), flags: "VERTICAL")]
    pub controls_scroll: nwg::ScrollBar,

    /// 控制卡与日志之间的拖动手柄。
    #[nwg_control(parent: body, flags: "VISIBLE")]
    #[nwg_layout_item(layout: body_layout,
        size: Size { width: D::Percent(1.0), height: D::Points(6.0) })]
    pub split_handle: nwg::Frame,
    /// 云页分栏状态。
    pub split: RefCell<Splitter>,

    #[nwg_control(parent: body, flags: "VISIBLE")]
    #[nwg_layout_item(layout: body_layout, size: LOG_PANEL_SIZE)]
    pub log_panel: nwg::Frame,                         // 右侧日志卡片。
    #[nwg_layout(parent: log_panel, flex_direction: FlexDirection::Column,
        auto_spacing: Some(4), padding: CARD_PADDING)]
    pub log_layout: nwg::FlexboxLayout,                // 日志卡片布局。
    #[nwg_control(parent: log_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: log_layout, size: HEADER_SIZE)]
    pub log_header: nwg::Frame,                        // 日志标题行。
    #[nwg_layout(parent: log_header, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub log_header_layout: nwg::FlexboxLayout,         // 日志标题行布局。
    #[nwg_control(parent: log_header, text: "日志")]
    #[nwg_layout_item(layout: log_header_layout,
        size: Size { width: D::Points(80.0), height: D::Points(34.0) })]
    pub log_title: nwg::Label,                         // 日志标题。
    #[nwg_control(parent: log_header, text: "对话=收发摘要，原始帧=报文原文")]
    #[nwg_layout_item(layout: log_header_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(34.0) })]
    pub log_hint: nwg::Label,                          // 两类日志内容提示。
    #[nwg_control(parent: log_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: log_layout, size: ROW_SIZE)]
    pub log_actions: nwg::Frame,                       // 日志操作行。
    #[nwg_layout(parent: log_actions, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub log_actions_layout: nwg::FlexboxLayout,        // 日志操作行布局。
    #[nwg_control(parent: log_actions, text: "清空对话")]
    #[nwg_layout_item(layout: log_actions_layout, size: BUTTON_SIZE)]
    pub clear_chat_log_button: nwg::Button,            // 清空对话日志按钮。
    #[nwg_control(parent: log_actions, text: "复制对话")]
    #[nwg_layout_item(layout: log_actions_layout, size: BUTTON_SIZE)]
    pub copy_chat_log_button: nwg::Button,             // 复制对话日志按钮。
    #[nwg_control(parent: log_actions, text: "清空原始帧")]
    #[nwg_layout_item(layout: log_actions_layout,
        size: Size { width: D::Points(110.0), height: D::Points(34.0) })]
    pub clear_frame_log_button: nwg::Button,           // 清空原始帧按钮。
    #[nwg_control(parent: log_actions, text: "复制原始帧")]
    #[nwg_layout_item(layout: log_actions_layout,
        size: Size { width: D::Points(110.0), height: D::Points(34.0) })]
    pub copy_frame_log_button: nwg::Button,            // 复制原始帧按钮。
    #[nwg_resource(family: "Consolas", size: 16)]
    pub log_font: nwg::Font,                           // 日志等宽字体。
    #[nwg_control(parent: log_panel, flags: "VISIBLE")]
    #[nwg_layout_item(layout: log_layout, size: ROW_SIZE)]
    pub log_tab_bar: nwg::Frame,                       // 对话和原始帧标签行。
    #[nwg_layout(parent: log_tab_bar, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub log_tab_layout: nwg::FlexboxLayout,            // 日志标签行布局。
    #[nwg_control(parent: log_tab_bar, text: "对话")]
    #[nwg_layout_item(layout: log_tab_layout, size: BUTTON_SIZE)]
    pub chat_tab_button: nwg::Button,                  // 显示对话日志标签。
    #[nwg_control(parent: log_tab_bar, text: "原始帧")]
    #[nwg_layout_item(layout: log_tab_layout, size: BUTTON_SIZE)]
    pub frame_tab_button: nwg::Button,                 // 显示原始帧日志标签。
    #[nwg_control(parent: log_panel, font: Some(&data.log_font), readonly: true,
        flags: "VSCROLL|AUTOVSCROLL|VISIBLE|TAB_STOP|SAVE_SELECTION")]
    #[nwg_layout_item(layout: log_layout, flex_grow: 1.0,
        size: Size { width: D::Percent(1.0), height: D::Auto })]
    pub chat_log: nwg::RichTextBox,                    // 只读可选中的对话日志。
    #[nwg_control(parent: log_panel, font: Some(&data.log_font), readonly: true,
        flags: "VSCROLL|AUTOVSCROLL|VISIBLE|TAB_STOP|SAVE_SELECTION")]
    #[nwg_layout_item(layout: log_layout, flex_grow: 1.0,
        size: Size { width: D::Percent(1.0), height: D::Auto })]
    pub frame_log: nwg::RichTextBox,                   // 只读可选中的原始帧日志。

    #[nwg_control(parent: root, flags: "VISIBLE")]
    #[nwg_layout_item(layout: root_layout, size: STATUS_SIZE)]
    pub status_bar: nwg::Frame,                        // 页面底部状态条。
    #[nwg_layout(parent: status_bar, flex_direction: FlexDirection::Row, auto_spacing: Some(1), align_items: nwg::stretch::style::AlignItems::Center)]
    pub status_layout: nwg::FlexboxLayout,             // 状态条布局。
    #[nwg_control(parent: status_bar, text: "")]
    #[nwg_layout_item(layout: status_layout, flex_grow: 1.0,
        size: Size { width: D::Auto, height: D::Points(24.0) })]
    pub status_label: nwg::Label,                      // 页面当前状态文字。
}

impl CloudPage {
    /// 设置初始显示值；根窗口必须在 build_partial 成功后调用。
    pub fn init(&self)
    {
        self.init_credentials();
        *self.split.borrow_mut() = Splitter::new(SplitDirection::Vertical, 0.42, 260.0, 140.0);
        self.init_chat();
        self.init_synth_params();
        self.init_synth_state();
        self.init_logs();
        self.status_label.set_text("就绪");
    }

    fn init_credentials(&self)
    {
        let inputs = [
            &self.access_key_id_input,
            &self.access_key_secret_input,
            &self.app_id_input,
            &self.vendor_id_input,
            &self.device_id_input,
            &self.bot_id_input,
            &self.device_token_input,
        ];
        for input in inputs
        {
            input.set_text("");
        }
        self.credential_token_label.set_text("botId: 未获取");
        self.set_credentials_visible(false);
    }

    fn init_chat(&self)
    {
        self.connection_status_label.set_text("● 未连接");
        self.chat_input.set_text("");
    }

    fn init_synth_params(&self)
    {
        self.volume_input.set_text("5");
        self.speed_input.set_text("1.0");
        self.voice_input.set_selection_string("小犀 (40228)"); // 默认值不改变 Python 音色列表的原始排列。
        self.sample_rate_input.set_selection(Some(1));
        self.pitch_input.set_selection(Some(5));
        self.emotion_input.set_selection(Some(0));
    }

    fn init_synth_state(&self)
    {
        self.synth_input.set_text("");
        self.synth_status_label.set_text("");
        self.book_status_label.set_text("有声书：未播放");
    }

    fn init_logs(&self)
    {
        self.chat_log.set_text("");
        self.frame_log.set_text("");
        self.show_chat_log();
    }

    /// 显示对话日志并隐藏原始帧日志。
    pub fn show_chat_log(&self)
    {
        self.show_log(true);
    }

    /// 显示原始帧日志并隐藏对话日志。
    pub fn show_frame_log(&self)
    {
        self.show_log(false);
    }

    /// 展开或折叠凭据输入区，只改变视图，不处理凭据内容。
    pub fn toggle_credentials(&self)
    {
        self.set_credentials_visible(self.toggle_credentials_button.text() == "显示凭据");
    }

    /// 设置凭据区显隐，并保持凭据卡片位于控制区第一张。
    pub fn set_credentials_visible(&self, visible: bool)
    {
        self.credential_body.set_visible(visible);
        self.toggle_credentials_button.set_text(if visible { "隐藏凭据" } else { "显示凭据" });
        if self.controls_layout.has_child(&self.credential_card)
        {
            self.controls_layout.remove_child(&self.credential_card);
        }

        let style = credential_style(visible);
        let _ = self.controls_layout.add_child(&self.credential_card, style);
        let mut children = self.controls_layout.children_mut();
        let card = children.children().pop();
        if let Some(card) = card
        {
            children.children().insert(0, card);
        }
        drop(children);
        let _ = self.controls_layout.fit();
    }

    /// 返回凭据、对话和合成三卡未被视口压缩的总高度；有声书行已在合成卡内。
    pub fn content_height(&self) -> u32
    {
        let open = self.toggle_credentials_button.text() == "隐藏凭据"; // 折叠状态不依赖父页是否可见。
        credential_height(open) + 190 + 306 + 48
    }

    fn show_log(&self, chat: bool)
    {
        let (shown, hidden) = if chat
        {
            (&self.chat_log, &self.frame_log)
        }
        else
        {
            (&self.frame_log, &self.chat_log)
        };
        shown.set_visible(true);
        hidden.set_visible(false);
        self.chat_tab_button.set_enabled(!chat);
        self.frame_tab_button.set_enabled(chat);

        if self.log_layout.has_child(hidden)
        {
            self.log_layout.remove_child(hidden);
        }
        if !self.log_layout.has_child(shown)
        {
            let style = Style {
                flex_grow: 1.0,
                size: Size {
                    width: D::Percent(1.0),
                    height: D::Auto,
                },
                ..Default::default()
            };
            let _ = self.log_layout.add_child(shown, style);
        }
        let _ = self.log_layout.fit();
    }
}

fn voice_labels() -> Vec<String>
{
    VOICE_LABELS.iter().map(|label| label.to_string()).collect()
}

/// 根据 visible 是否展开凭据，返回完整卡片高度（逻辑像素）。
fn credential_height(visible: bool) -> u32
{
    // 展开时容纳七项凭据和操作行；折叠时只留标题行加卡片内边距。
    if visible { 420 } else { 70 }
}

fn credential_size(visible: bool) -> Size<D>
{
    let height = credential_height(visible) as f32; // 与滚动范围共用卡片高度。
    Size {
        width: D::Percent(1.0),
        height: D::Points(height),
    }
}

fn credential_style(visible: bool) -> Style
{
    Style {
        size: credential_size(visible),
        ..Default::default()
    }
}
