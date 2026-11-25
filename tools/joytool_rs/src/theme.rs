/* ========================== theme 框架卡 ==========================
 * 职责：提供 10 套 RGB 调色板、状态色、日志色与高亮色，不依赖具体 GUI 库。
 *
 *   来源（入口 3）             关键链路（本模块）                         去向（出口 3）
 * ① 主题名 ─► resolve_palette ─► find_palette ─[名称合法]─► &'static Palette
 * ② 调色板 ─► Palette::status / logs / highlights ─► 对应模式色表
 * ③ 日志等级 ─► Palette::log_color ─► V/D/I/W/E/RAW/MON/TX ─► Rgb
 *
 * [前置条件] 非法名称回 graphite；dark/light 分别映射 graphite/ivory。
 * 时序：读取设置主题名 → 解析调色板 → 原生控件读取 Rgb → 日志按等级取色。
 * 文件职责：theme.rs 纯颜色数据与查询 | settings.rs 主题名保存 | paths.rs 文件路径。
 * ================================================================== */

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Mode
{
    Dark,  // 深色模式。
    Light, // 浅色模式。
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Rgb
{
    pub r: u8, // 红色通道，0..=255。
    pub g: u8, // 绿色通道，0..=255。
    pub b: u8, // 蓝色通道，0..=255。
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct StatusColors
{
    pub ok:         Rgb, // 成功前景。
    pub ok_soft:    Rgb, // 成功浅底。
    pub warn:       Rgb, // 警告前景。
    pub warn_soft:  Rgb, // 警告浅底。
    pub danger:     Rgb, // 危险前景。
    pub danger_soft: Rgb, // 危险浅底。
    pub info:       Rgb, // 信息前景。
    pub info_soft:  Rgb, // 信息浅底。
    pub shell:      Rgb, // 工具提示与命令行文字。
    pub on_danger:  Rgb, // 危险实心底上的文字。
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct LogColors
{
    pub verbose: Rgb, // V 详细日志。
    pub debug:   Rgb, // D 调试日志。
    pub info:    Rgb, // I 信息日志。
    pub warning: Rgb, // W 警告日志。
    pub error:   Rgb, // E 错误日志。
    pub raw:     Rgb, // RAW 无等级日志。
    pub monitor: Rgb, // MON 工具自身提示。
    pub tx:      Rgb, // TX 发送提示，与 MON 同源。
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Palette
{
    pub name:          &'static str, // 保存到设置文件的名字。
    pub label:         &'static str, // 菜单显示名。
    pub mode:          Mode,         // 深色或浅色模式。
    pub bg:            Rgb,          // 页面背景。
    pub panel:         Rgb,          // 面板背景。
    pub card:          Rgb,          // 卡片背景。
    pub elevated:      Rgb,          // 输入框等抬高表面。
    pub border:        Rgb,          // 主描边。
    pub border_soft:   Rgb,          // 弱描边。
    pub text:          Rgb,          // 正文。
    pub muted:         Rgb,          // 次要文字。
    pub faint:         Rgb,          // 提示文字。
    pub accent:        Rgb,          // 主强调色。
    pub accent_hover:  Rgb,          // 悬停强调色。
    pub accent_press:  Rgb,          // 按下强调色。
    pub accent_soft:   Rgb,          // 强调浅底。
    pub accent_fg:     Rgb,          // 强调实心底上的文字。
    pub select:        Rgb,          // 选中背景。
    pub terminal_bg:   Rgb,          // 日志背景。
    pub nav_bg:        Rgb,          // 导航背景。
    pub nav_active:    Rgb,          // 导航选中背景。
    pub shadow:        Rgb,          // 卡片落影线。
    pub nav_active_bg: Rgb,          // 旧接口导航选中背景。
    pub nav_active_bar: Rgb,         // 导航选中竖条。
    pub status_bg:     Rgb,          // 状态栏背景。
    pub on_accent:     Rgb,          // 旧接口强调色上文字。
    pub accent_text:   Rgb,          // 强调浅底上的可读文字。
}

pub const DEFAULT_PALETTE: &str = "graphite";

const DARK_STATUS: StatusColors = StatusColors {
    ok:         rgb(0x6cc48c),
    ok_soft:    rgb(0x1b2f22),
    warn:       rgb(0xe0b256),
    warn_soft:  rgb(0x33290f),
    danger:     rgb(0xe8737f),
    danger_soft: rgb(0x36181d),
    info:       rgb(0x5fb8c9),
    info_soft:  rgb(0x132a2f),
    shell:      rgb(0x5fc4a8),
    on_danger:  rgb(0x2a1216),
};

const LIGHT_STATUS: StatusColors = StatusColors {
    ok:         rgb(0x2f7d51),
    ok_soft:    rgb(0xe3f1e8),
    warn:       rgb(0x8a6100),
    warn_soft:  rgb(0xfbf1d8),
    danger:     rgb(0xb3374a),
    danger_soft: rgb(0xfbe7ea),
    info:       rgb(0x1f6c9f),
    info_soft:  rgb(0xe1f0f8),
    shell:      rgb(0x1d7a6b),
    on_danger:  rgb(0xffffff),
};

const DARK_LOGS: LogColors = LogColors {
    verbose: rgb(0x6f6f7b),
    debug:   rgb(0x7d9ff0),
    info:    rgb(0x6cc48c),
    warning: rgb(0xe0b256),
    error:   rgb(0xe8737f),
    raw:     rgb(0xbac2de),
    monitor: rgb(0x5fc4a8),
    tx:      rgb(0x5fc4a8),
};

const LIGHT_LOGS: LogColors = LogColors {
    verbose: rgb(0x8792a0),
    debug:   rgb(0x1f6c9f),
    info:    rgb(0x2f7d51),
    warning: rgb(0x8a6100),
    error:   rgb(0xb3374a),
    raw:     rgb(0x3a4353),
    monitor: rgb(0x1d7a6b),
    tx:      rgb(0x1d7a6b),
};

const DARK_HIGHLIGHTS: [Rgb; 9] = [
    rgb(0x2a6640), rgb(0x6a5913), rgb(0x874318),
    rgb(0x8a2d3a), rgb(0x8f2270), rgb(0x5c34a0),
    rgb(0x26529b), rgb(0x16606b), rgb(0x474f78),
];

const LIGHT_HIGHLIGHTS: [Rgb; 9] = [
    rgb(0x9be6ac), rgb(0xf2dc7e), rgb(0xf7c78f),
    rgb(0xf7adbb), rgb(0xf2a3e6), rgb(0xc2b3f8),
    rgb(0xa9caff), rgb(0x99dfe9), rgb(0xc0c8de),
];

pub static PALETTES: [Palette; 10] = [
    Palette {
        name: "graphite",
        label: "VS Code",
        mode: Mode::Dark,
        bg: rgb(0x1e1e1e),
        panel: rgb(0x252526),
        card: rgb(0x252526),
        elevated: rgb(0x2d2d30),
        border: rgb(0x3c3c3c),
        border_soft: rgb(0x2b2b2b),
        text: rgb(0xd4d4d4),
        muted: rgb(0xa0a0a0),
        faint: rgb(0x6e6e6e),
        accent: rgb(0x0e639c),
        accent_hover: rgb(0x1177bb),
        accent_press: rgb(0x0a4d7a),
        accent_soft: rgb(0x04395e),
        accent_fg: rgb(0xffffff),
        select: rgb(0x264f78),
        terminal_bg: rgb(0x1e1e1e),
        nav_bg: rgb(0x252526),
        nav_active: rgb(0x37373d),
        shadow: rgb(0x171718),
        nav_active_bg: rgb(0x37373d),
        nav_active_bar: rgb(0x0e639c),
        status_bg: rgb(0x252526),
        on_accent: rgb(0xffffff),
        accent_text: rgb(0x1593e7),
    },
    Palette {
        name: "midnight",
        label: "极夜",
        mode: Mode::Dark,
        bg: rgb(0x0e1420),
        panel: rgb(0x121a29),
        card: rgb(0x16202f),
        elevated: rgb(0x1e2a3a),
        border: rgb(0x2b3a4d),
        border_soft: rgb(0x1b2634),
        text: rgb(0xdce6f2),
        muted: rgb(0x93a4b8),
        faint: rgb(0x61748a),
        accent: rgb(0x4fc3d9),
        accent_hover: rgb(0x6fd3e6),
        accent_press: rgb(0x3aa8bd),
        accent_soft: rgb(0x12363f),
        accent_fg: rgb(0x06171b),
        select: rgb(0x1d3a4d),
        terminal_bg: rgb(0x0a1018),
        nav_bg: rgb(0x121a29),
        nav_active: rgb(0x1b3244),
        shadow: rgb(0x0e141d),
        nav_active_bg: rgb(0x1b3244),
        nav_active_bar: rgb(0x4fc3d9),
        status_bg: rgb(0x121a29),
        on_accent: rgb(0x06171b),
        accent_text: rgb(0x4fc3d9),
    },
    Palette {
        name: "forest",
        label: "松林",
        mode: Mode::Dark,
        bg: rgb(0x131a16),
        panel: rgb(0x17201b),
        card: rgb(0x1b261f),
        elevated: rgb(0x223027),
        border: rgb(0x2e3f34),
        border_soft: rgb(0x1d2821),
        text: rgb(0xdfe8e1),
        muted: rgb(0x9aada0),
        faint: rgb(0x6b7d72),
        accent: rgb(0x6fbf8b),
        accent_hover: rgb(0x88cfa1),
        accent_press: rgb(0x57a473),
        accent_soft: rgb(0x1c3a28),
        accent_fg: rgb(0x08170e),
        select: rgb(0x27452f),
        terminal_bg: rgb(0x0f1712),
        nav_bg: rgb(0x17201b),
        nav_active: rgb(0x22392a),
        shadow: rgb(0x111813),
        nav_active_bg: rgb(0x22392a),
        nav_active_bar: rgb(0x6fbf8b),
        status_bg: rgb(0x17201b),
        on_accent: rgb(0x08170e),
        accent_text: rgb(0x6fbf8b),
    },
    Palette {
        name: "espresso",
        label: "咖啡",
        mode: Mode::Dark,
        bg: rgb(0x1a1512),
        panel: rgb(0x201a16),
        card: rgb(0x261f19),
        elevated: rgb(0x302720),
        border: rgb(0x41352b),
        border_soft: rgb(0x2a221b),
        text: rgb(0xece2d8),
        muted: rgb(0xb3a294),
        faint: rgb(0x857567),
        accent: rgb(0xd9a05b),
        accent_hover: rgb(0xe5b478),
        accent_press: rgb(0xc08843),
        accent_soft: rgb(0x3a2b18),
        accent_fg: rgb(0x1d1206),
        select: rgb(0x4a3722),
        terminal_bg: rgb(0x15100d),
        nav_bg: rgb(0x201a16),
        nav_active: rgb(0x3a2c1e),
        shadow: rgb(0x181310),
        nav_active_bg: rgb(0x3a2c1e),
        nav_active_bar: rgb(0xd9a05b),
        status_bg: rgb(0x201a16),
        on_accent: rgb(0x1d1206),
        accent_text: rgb(0xd9a05b),
    },
    Palette {
        name: "plum",
        label: "紫夜",
        mode: Mode::Dark,
        bg: rgb(0x16131c),
        panel: rgb(0x1b1724),
        card: rgb(0x201b2a),
        elevated: rgb(0x292233),
        border: rgb(0x382f46),
        border_soft: rgb(0x241d2e),
        text: rgb(0xe8e2ee),
        muted: rgb(0xa99fb8),
        faint: rgb(0x7a7089),
        accent: rgb(0xb294f0),
        accent_hover: rgb(0xc3a9f5),
        accent_press: rgb(0x9a78dd),
        accent_soft: rgb(0x2f2650),
        accent_fg: rgb(0x140c22),
        select: rgb(0x3a2f5e),
        terminal_bg: rgb(0x120f18),
        nav_bg: rgb(0x1b1724),
        nav_active: rgb(0x2f2748),
        shadow: rgb(0x14111a),
        nav_active_bg: rgb(0x2f2748),
        nav_active_bar: rgb(0xb294f0),
        status_bg: rgb(0x1b1724),
        on_accent: rgb(0x140c22),
        accent_text: rgb(0xb294f0),
    },
    Palette {
        name: "basalt",
        label: "玄武",
        mode: Mode::Dark,
        bg: rgb(0x141414),
        panel: rgb(0x191919),
        card: rgb(0x1e1e1e),
        elevated: rgb(0x272727),
        border: rgb(0x363636),
        border_soft: rgb(0x232323),
        text: rgb(0xececec),
        muted: rgb(0xa8a8a8),
        faint: rgb(0x757575),
        accent: rgb(0xdedede),
        accent_hover: rgb(0xf2f2f2),
        accent_press: rgb(0xc2c2c2),
        accent_soft: rgb(0x333333),
        accent_fg: rgb(0x141414),
        select: rgb(0x3d3d3d),
        terminal_bg: rgb(0x0f0f0f),
        nav_bg: rgb(0x191919),
        nav_active: rgb(0x303030),
        shadow: rgb(0x131313),
        nav_active_bg: rgb(0x303030),
        nav_active_bar: rgb(0xdedede),
        status_bg: rgb(0x191919),
        on_accent: rgb(0x141414),
        accent_text: rgb(0xdedede),
    },
    Palette {
        name: "ivory",
        label: "象牙",
        mode: Mode::Light,
        bg: rgb(0xf4f2ee),
        panel: rgb(0xfbfaf7),
        card: rgb(0xffffff),
        elevated: rgb(0xf6f4f0),
        border: rgb(0xe3ded6),
        border_soft: rgb(0xefece6),
        text: rgb(0x1b1a18),
        muted: rgb(0x5f5b54),
        faint: rgb(0x6f6a61),
        accent: rgb(0x111111),
        accent_hover: rgb(0x333333),
        accent_press: rgb(0x000000),
        accent_soft: rgb(0xeceae4),
        accent_fg: rgb(0xffffff),
        select: rgb(0xdcd8cf),
        terminal_bg: rgb(0xffffff),
        nav_bg: rgb(0xf0ede7),
        nav_active: rgb(0xffffff),
        shadow: rgb(0xe0e0e0),
        nav_active_bg: rgb(0xffffff),
        nav_active_bar: rgb(0x111111),
        status_bg: rgb(0xfbfaf7),
        on_accent: rgb(0xffffff),
        accent_text: rgb(0x111111),
    },
    Palette {
        name: "paper",
        label: "纸白",
        mode: Mode::Light,
        bg: rgb(0xf7f7f6),
        panel: rgb(0xffffff),
        card: rgb(0xffffff),
        elevated: rgb(0xf4f5f6),
        border: rgb(0xdfdfdf),
        border_soft: rgb(0xededed),
        text: rgb(0x121417),
        muted: rgb(0x5d646d),
        faint: rgb(0x6e757d),
        accent: rgb(0x1f6c9f),
        accent_hover: rgb(0x2b83bb),
        accent_press: rgb(0x17567f),
        accent_soft: rgb(0xe1f0f8),
        accent_fg: rgb(0xffffff),
        select: rgb(0xd8e6f0),
        terminal_bg: rgb(0xffffff),
        nav_bg: rgb(0xf0f1f2),
        nav_active: rgb(0xffffff),
        shadow: rgb(0xe0e0e0),
        nav_active_bg: rgb(0xffffff),
        nav_active_bar: rgb(0x1f6c9f),
        status_bg: rgb(0xffffff),
        on_accent: rgb(0xffffff),
        accent_text: rgb(0x1f6c9f),
    },
    Palette {
        name: "mist",
        label: "雾灰",
        mode: Mode::Light,
        bg: rgb(0xeef1f5),
        panel: rgb(0xf8fafc),
        card: rgb(0xffffff),
        elevated: rgb(0xf3f5f9),
        border: rgb(0xdbe1e9),
        border_soft: rgb(0xe9edf2),
        text: rgb(0x161a20),
        muted: rgb(0x59626f),
        faint: rgb(0x6d7885),
        accent: rgb(0x3b5bdb),
        accent_hover: rgb(0x5471e3),
        accent_press: rgb(0x2f49b8),
        accent_soft: rgb(0xe3e9fd),
        accent_fg: rgb(0xffffff),
        select: rgb(0xd3ddf7),
        terminal_bg: rgb(0xffffff),
        nav_bg: rgb(0xe9edf3),
        nav_active: rgb(0xffffff),
        shadow: rgb(0xe0e0e0),
        nav_active_bg: rgb(0xffffff),
        nav_active_bar: rgb(0x3b5bdb),
        status_bg: rgb(0xf8fafc),
        on_accent: rgb(0xffffff),
        accent_text: rgb(0x3b5bdb),
    },
    Palette {
        name: "sand",
        label: "沙丘",
        mode: Mode::Light,
        bg: rgb(0xf5f0e6),
        panel: rgb(0xfdfaf3),
        card: rgb(0xfffdf8),
        elevated: rgb(0xf7f2e8),
        border: rgb(0xe6ddc9),
        border_soft: rgb(0xf0ead9),
        text: rgb(0x211d16),
        muted: rgb(0x665d4c),
        faint: rgb(0x7a7059),
        accent: rgb(0x956400),
        accent_hover: rgb(0xad7807),
        accent_press: rgb(0x7d5300),
        accent_soft: rgb(0xfbf3db),
        accent_fg: rgb(0xffffff),
        select: rgb(0xece0c2),
        terminal_bg: rgb(0xfffdf8),
        nav_bg: rgb(0xf0e9da),
        nav_active: rgb(0xfffdf8),
        shadow: rgb(0xe0dfda),
        nav_active_bg: rgb(0xfffdf8),
        nav_active_bar: rgb(0x956400),
        status_bg: rgb(0xfdfaf3),
        on_accent: rgb(0xffffff),
        accent_text: rgb(0x956400),
    },
];

/// 把 0xRRGGBB 整数拆成原生 GUI 可直接使用的三个颜色通道。
const fn rgb(value: u32) -> Rgb
{
    Rgb {
        r: ((value >> 16) & 0xff) as u8,
        g: ((value >> 8) & 0xff) as u8,
        b: (value & 0xff) as u8,
    }
}

impl Rgb
{
    /** @brief 从 0xRRGGBB 建立颜色。
     *  @param value 低 24 位依次表示红、绿、蓝。
     *  @return 三个独立 8 位通道。
     */
    pub const fn from_hex(value: u32) -> Self
    {
        rgb(value)
    }

    /** @brief 转成 Win32 COLORREF 的 0x00BBGGRR 布局。
     *  @return 可直接交给原生 Windows 绘图 API 的颜色值。
     */
    pub const fn to_colorref(self) -> u32
    {
        self.r as u32 | ((self.g as u32) << 8) | ((self.b as u32) << 16)
    }
}

impl Mode
{
    /** @brief 返回 Python 设置与菜单使用的模式名。 */
    pub const fn as_str(self) -> &'static str
    {
        match self
        {
            Self::Dark => "dark",
            Self::Light => "light",
        }
    }

    /** @brief 判断是否为深色模式。 */
    pub const fn is_dark(self) -> bool
    {
        matches!(self, Self::Dark)
    }
}

impl Palette
{
    /** @brief 返回当前模式的成功、警告、危险与信息色。 */
    pub const fn status(&self) -> &'static StatusColors
    {
        match self.mode
        {
            Mode::Dark => &DARK_STATUS,
            Mode::Light => &LIGHT_STATUS,
        }
    }

    /** @brief 返回当前模式的 V/D/I/W/E/RAW/MON/TX 日志色。 */
    pub const fn logs(&self) -> &'static LogColors
    {
        match self.mode
        {
            Mode::Dark => &DARK_LOGS,
            Mode::Light => &LIGHT_LOGS,
        }
    }

    /** @brief 返回当前模式的九个数字键高亮底色，槽位下标为 0..=8。 */
    pub const fn highlights(&self) -> &'static [Rgb; 9]
    {
        match self.mode
        {
            Mode::Dark => &DARK_HIGHLIGHTS,
            Mode::Light => &LIGHT_HIGHLIGHTS,
        }
    }

    /** @brief 按日志等级取前景色，未知等级与 R 都使用 RAW 色。
     *  @param level V/D/I/W/E/R/RAW/MON/TX 之一。
     *  @return 当前调色板对应等级的 RGB。
     */
    pub const fn log_color(&self, level: &str) -> Rgb
    {
        let colors = self.logs();
        match level.as_bytes()
        {
            b"V" => colors.verbose,
            b"D" => colors.debug,
            b"I" => colors.info,
            b"W" => colors.warning,
            b"E" => colors.error,
            b"MON" => colors.monitor,
            b"TX" => colors.tx,
            _ => colors.raw,
        }
    }
}

/** @brief 按 Python 的深色在前、浅色在后顺序返回全部十套配色。 */
pub const fn palettes() -> &'static [Palette; 10]
{
    &PALETTES
}

/** @brief 按精确主题名查配色。
 *  @param name 区分大小写的主题名，不处理旧别名。
 *  @return 找到时返回静态配色，否则为 None。
 */
pub fn find_palette(name: &str) -> Option<&'static Palette>
{
    PALETTES.iter().find(|palette| palette.name == name)
}

/** @brief 解析主题名并兼容 dark/light，空名或非法名回默认配色。
 *  @param name 设置文件或界面传来的主题名。
 *  @return 始终有效的静态配色。
 */
pub fn resolve_palette(name: &str) -> &'static Palette
{
    // 业务条件：旧 dark/light 设置分别映射到对应模式的第一套配色。
    if name == "dark"
    {
        return &PALETTES[0];
    }
    if name == "light"
    {
        return &PALETTES[6];
    }
    find_palette(name).unwrap_or(&PALETTES[0])
}

#[cfg(test)]
mod tests
{
    use super::*;

    #[test]
    fn palette_order_labels_and_modes_match_python()
    {
        let names = ["graphite", "midnight", "forest", "espresso", "plum", "basalt",
                     "ivory", "paper", "mist", "sand"];
        let labels = ["VS Code", "极夜", "松林", "咖啡", "紫夜", "玄武",
                      "象牙", "纸白", "雾灰", "沙丘"];
        assert_eq!(palettes().len(), 10);
        assert!(palettes().iter().zip(names).all(|(palette, name)| palette.name == name));
        assert!(palettes().iter().zip(labels).all(|(palette, label)| palette.label == label));
        assert_eq!(palettes().iter().filter(|palette| palette.mode.is_dark()).count(), 6);
        assert_eq!(palettes()[6].mode.as_str(), "light");
    }

    #[test]
    fn aliases_and_invalid_names_resolve_like_python()
    {
        assert_eq!(resolve_palette("dark").name, "graphite");
        assert_eq!(resolve_palette("light").name, "ivory");
        assert_eq!(resolve_palette("sand").label, "沙丘");
        assert_eq!(resolve_palette("").name, DEFAULT_PALETTE);
        assert_eq!(resolve_palette("not-a-theme").name, DEFAULT_PALETTE);
    }

    #[test]
    fn graphite_colors_include_derived_values()
    {
        let palette = resolve_palette("graphite");
        assert_eq!(palette.bg, rgb(0x1e1e1e));
        assert_eq!(palette.accent, rgb(0x0e639c));
        assert_eq!(palette.shadow, rgb(0x171718));
        assert_eq!(palette.accent_text, rgb(0x1593e7));
        assert_eq!(palette.nav_active_bg, palette.nav_active);
        assert_eq!(palette.status_bg, palette.panel);
        assert_eq!(palette.on_accent, palette.accent_fg);
    }

    #[test]
    fn light_faint_and_shadow_match_python_fixups()
    {
        let expected = [
            ("ivory", 0x6f6a61, 0xe0e0e0),
            ("paper", 0x6e757d, 0xe0e0e0),
            ("mist", 0x6d7885, 0xe0e0e0),
            ("sand", 0x7a7059, 0xe0dfda),
        ];
        for (name, faint, shadow) in expected
        {
            let palette = resolve_palette(name);
            assert_eq!(palette.faint, rgb(faint));
            assert_eq!(palette.shadow, rgb(shadow));
        }
    }

    #[test]
    fn status_log_and_highlight_colors_match_mode()
    {
        let dark = resolve_palette("forest");
        assert_eq!(dark.status().ok, rgb(0x6cc48c));
        assert_eq!(dark.status().on_danger, rgb(0x2a1216));
        assert_eq!(dark.log_color("V"), rgb(0x6f6f7b));
        assert_eq!(dark.log_color("RAW"), rgb(0xbac2de));
        assert_eq!(dark.log_color("MON"), dark.status().shell);
        assert_eq!(dark.log_color("TX"), dark.log_color("MON"));
        assert_eq!(dark.log_color("unknown"), dark.logs().raw);
        assert_eq!(dark.highlights()[0], rgb(0x2a6640));
        let light = resolve_palette("paper");
        assert_eq!(light.status().ok, rgb(0x2f7d51));
        assert_eq!(light.log_color("E"), rgb(0xb3374a));
        assert_eq!(light.highlights()[8], rgb(0xc0c8de));
    }

    #[test]
    fn rgb_supports_win32_colorref_layout()
    {
        let color = Rgb::from_hex(0x112233);
        assert_eq!(color, Rgb { r: 0x11, g: 0x22, b: 0x33 });
        assert_eq!(color.to_colorref(), 0x00332211);
    }
}
