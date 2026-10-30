# -*- coding: utf-8 -*-
"""配色、字体、间距与系统级外观设置。

约定：
  - 颜色只用语义名（bg/card/border/accent/text/...），界面各处一律通过
    colors()/get() 取色，换配色时不需要改业务代码。
  - 控件创建时用 paint() 登记自己用到的颜色角色，配色变化时 theme.retint()
    按角色重新上色；有状态颜色的控件（按钮/状态点等）实现 on_theme() 自行刷新。
  - 字号只用 FS_* 刻度，间距只用 SP_* 刻度：界面各处取值一致，层级才立得住，
    不再出现「这里 9pt 那里 10pt、这里 3px 那里 4px」的随手写死。

本文件的设计系统搬自 esp32_debug_tool 的 app/theme.py；文件末尾另有一段兼容层，
把旧 JOYTOOL 代码在用的 theme.F / level_colors() / mon_color() / apply_style()
等接口继续供上，避免改造期间成千处调用点一起改。
"""

import ctypes
import sys
import tkinter as tk
from tkinter import font as tkfont
from tkinter import ttk

# 界面字体候选（按优先级），取系统里第一个可用的。
# 避开 Inter/Roboto/Open Sans 这类「一看就是默认值」的字体：优先用系统自带的
# 几何无衬线体，中文回落到雅黑。
UI_FONT_CANDIDATES = ("Microsoft YaHei UI", "Microsoft YaHei", "Segoe UI Variable",
                      "Segoe UI", "Helvetica Neue", "Arial")
# 日志区等宽字体候选，取值时必须等宽，否则列对齐会错乱。
MONO_FONT_CANDIDATES = ("Cascadia Mono", "JetBrains Mono", "Cascadia Code",
                        "Consolas", "Courier New")

# ---------------------------------------------------------------- 字号刻度
# 五级字阶，相邻级别至少差 20%，隔着看也能分出主次。
FS_XS = 8        # 提示、单位、次要说明
FS_SM = 9        # 字段名、按钮文字
FS_BASE = 10     # 正文、输入框
FS_MD = 12       # 卡片标题
FS_LG = 15       # 应用名、空状态主标题

# ---------------------------------------------------------------- 间距刻度
# 4 的倍数递增，所有 padding 只能取这几个值。
SP_XS = 4        # 紧邻元素之间
SP_SM = 8        # 同组控件之间
SP_MD = 12       # 卡片内边距
SP_LG = 16       # 卡片之间
SP_XL = 24       # 页面外边距
SP_XXL = 32      # 空状态等大留白

# ---------------------------------------------------------------- 圆角刻度
RADIUS_SM = 5    # 小标签、状态点
RADIUS_MD = 8    # 按钮、输入框
RADIUS_LG = 12   # 卡片

# 状态色（成功/警告/危险/信息/命令行）按深浅两种模式各定一套。
# 它们表达的是语义而不是风格，所以不在 10 套配色里逐套重复：任何配色下
# 「绿=正常、红=错误」的含义都完全一致，避免同一件事在不同配色里换颜色。
STATUS_COLORS = {
    "dark": {
        "ok": "#6cc48c",
        "ok_soft": "#1b2f22",
        "warn": "#e0b256",
        "warn_soft": "#33290f",
        "danger": "#e8737f",
        "danger_soft": "#36181d",
        "info": "#5fb8c9",
        "info_soft": "#132a2f",
        "shell": "#5fc4a8",        # 命令行交互文字（设备提示符与命令结果）
        # 压在 danger 实心底上的文字色：深色模式的 danger 是浅红，白字只有 2.9:1，
        # 悬停时反而发虚，所以这里用深色字。
        "on_danger": "#2a1216",
    },
    "light": {
        "ok": "#2f7d51",
        "ok_soft": "#e3f1e8",
        "warn": "#8a6100",
        "warn_soft": "#fbf1d8",
        "danger": "#b3374a",
        "danger_soft": "#fbe7ea",
        "info": "#1f6c9f",
        "info_soft": "#e1f0f8",
        "shell": "#1d7a6b",
        "on_danger": "#ffffff",
    },
}

# 每套配色的「身份色」：底色、面板、描边、文字与那一个强调色。
# 强调色全局只有 accent 一个（配合 hover/press/soft 三个派生值），
# 不再出现蓝色主色和青色信息色抢注意力的情况。
PALETTE_IDENTITY = {
    # 石墨这套直接照 VS Code 默认深色取色：编辑器 #1e1e1e、侧栏 #252526、
    # 标题栏 #333333、强调蓝 #0e639c / #007acc。用开发工具里出现最多的那套颜色，
    # 上手不用适应，也不容易在长时间看日志时觉得刺眼。
    "graphite": {
        "label": "VS Code",
        "mode": "dark",
        "bg": "#1e1e1e",
        "panel": "#252526",
        "card": "#252526",
        "elevated": "#2d2d30",
        "border": "#3c3c3c",
        "border_soft": "#2b2b2b",
        "text": "#d4d4d4",
        "muted": "#a0a0a0",
        "faint": "#6e6e6e",
        "accent": "#0e639c",
        "accent_hover": "#1177bb",
        "accent_press": "#0a4d7a",
        "accent_soft": "#04395e",
        "accent_fg": "#ffffff",
        "select": "#264f78",
        "terminal_bg": "#1e1e1e",
        "nav_bg": "#252526",
        "nav_active": "#37373d",
    },
    "midnight": {
        "label": "极夜",
        "mode": "dark",
        "bg": "#0e1420",
        "panel": "#121a29",
        "card": "#16202f",
        "elevated": "#1e2a3a",
        "border": "#2b3a4d",
        "border_soft": "#1b2634",
        "text": "#dce6f2",
        "muted": "#93a4b8",
        "faint": "#61748a",
        "accent": "#4fc3d9",
        "accent_hover": "#6fd3e6",
        "accent_press": "#3aa8bd",
        "accent_soft": "#12363f",
        "accent_fg": "#06171b",
        "select": "#1d3a4d",
        "terminal_bg": "#0a1018",
        "nav_bg": "#121a29",
        "nav_active": "#1b3244",
    },
    "forest": {
        "label": "松林",
        "mode": "dark",
        "bg": "#131a16",
        "panel": "#17201b",
        "card": "#1b261f",
        "elevated": "#223027",
        "border": "#2e3f34",
        "border_soft": "#1d2821",
        "text": "#dfe8e1",
        "muted": "#9aada0",
        "faint": "#6b7d72",
        "accent": "#6fbf8b",
        "accent_hover": "#88cfa1",
        "accent_press": "#57a473",
        "accent_soft": "#1c3a28",
        "accent_fg": "#08170e",
        "select": "#27452f",
        "terminal_bg": "#0f1712",
        "nav_bg": "#17201b",
        "nav_active": "#22392a",
    },
    "espresso": {
        "label": "咖啡",
        "mode": "dark",
        "bg": "#1a1512",
        "panel": "#201a16",
        "card": "#261f19",
        "elevated": "#302720",
        "border": "#41352b",
        "border_soft": "#2a221b",
        "text": "#ece2d8",
        "muted": "#b3a294",
        "faint": "#857567",
        "accent": "#d9a05b",
        "accent_hover": "#e5b478",
        "accent_press": "#c08843",
        "accent_soft": "#3a2b18",
        "accent_fg": "#1d1206",
        "select": "#4a3722",
        "terminal_bg": "#15100d",
        "nav_bg": "#201a16",
        "nav_active": "#3a2c1e",
    },
    "plum": {
        "label": "紫夜",
        "mode": "dark",
        "bg": "#16131c",
        "panel": "#1b1724",
        "card": "#201b2a",
        "elevated": "#292233",
        "border": "#382f46",
        "border_soft": "#241d2e",
        "text": "#e8e2ee",
        "muted": "#a99fb8",
        "faint": "#7a7089",
        "accent": "#b294f0",
        "accent_hover": "#c3a9f5",
        "accent_press": "#9a78dd",
        "accent_soft": "#2f2650",
        "accent_fg": "#140c22",
        "select": "#3a2f5e",
        "terminal_bg": "#120f18",
        "nav_bg": "#1b1724",
        "nav_active": "#2f2748",
    },
    "basalt": {
        "label": "玄武",
        "mode": "dark",
        "bg": "#141414",
        "panel": "#191919",
        "card": "#1e1e1e",
        "elevated": "#272727",
        "border": "#363636",
        "border_soft": "#232323",
        "text": "#ececec",
        "muted": "#a8a8a8",
        "faint": "#757575",
        "accent": "#dedede",
        "accent_hover": "#f2f2f2",
        "accent_press": "#c2c2c2",
        "accent_soft": "#333333",
        "accent_fg": "#141414",
        "select": "#3d3d3d",
        "terminal_bg": "#0f0f0f",
        "nav_bg": "#191919",
        "nav_active": "#303030",
    },
    "ivory": {
        "label": "象牙",
        "mode": "light",
        "bg": "#f4f2ee",
        "panel": "#fbfaf7",
        "card": "#ffffff",
        "elevated": "#f6f4f0",
        "border": "#e3ded6",
        "border_soft": "#efece6",
        "text": "#1b1a18",
        "muted": "#5f5b54",
        "faint": "#8d877d",
        "accent": "#111111",
        "accent_hover": "#333333",
        "accent_press": "#000000",
        "accent_soft": "#eceae4",
        "accent_fg": "#ffffff",
        "select": "#dcd8cf",
        "terminal_bg": "#ffffff",
        "nav_bg": "#f0ede7",
        "nav_active": "#ffffff",
    },
    "paper": {
        "label": "纸白",
        "mode": "light",
        "bg": "#f7f7f6",
        "panel": "#ffffff",
        "card": "#ffffff",
        "elevated": "#f4f5f6",
        "border": "#dfdfdf",
        "border_soft": "#ededed",
        "text": "#121417",
        "muted": "#5d646d",
        "faint": "#8b929b",
        "accent": "#1f6c9f",
        "accent_hover": "#2b83bb",
        "accent_press": "#17567f",
        "accent_soft": "#e1f0f8",
        "accent_fg": "#ffffff",
        "select": "#d8e6f0",
        "terminal_bg": "#ffffff",
        "nav_bg": "#f0f1f2",
        "nav_active": "#ffffff",
    },
    "mist": {
        "label": "雾灰",
        "mode": "light",
        "bg": "#eef1f5",
        "panel": "#f8fafc",
        "card": "#ffffff",
        "elevated": "#f3f5f9",
        "border": "#dbe1e9",
        "border_soft": "#e9edf2",
        "text": "#161a20",
        "muted": "#59626f",
        "faint": "#8792a0",
        "accent": "#3b5bdb",
        "accent_hover": "#5471e3",
        "accent_press": "#2f49b8",
        "accent_soft": "#e3e9fd",
        "accent_fg": "#ffffff",
        "select": "#d3ddf7",
        "terminal_bg": "#ffffff",
        "nav_bg": "#e9edf3",
        "nav_active": "#ffffff",
    },
    "sand": {
        "label": "沙丘",
        "mode": "light",
        "bg": "#f5f0e6",
        "panel": "#fdfaf3",
        "card": "#fffdf8",
        "elevated": "#f7f2e8",
        "border": "#e6ddc9",
        "border_soft": "#f0ead9",
        "text": "#211d16",
        "muted": "#665d4c",
        "faint": "#948971",
        "accent": "#956400",
        "accent_hover": "#ad7807",
        "accent_press": "#7d5300",
        "accent_soft": "#fbf3db",
        "accent_fg": "#ffffff",
        "select": "#ece0c2",
        "terminal_bg": "#fffdf8",
        "nav_bg": "#f0e9da",
        "nav_active": "#fffdf8",
    },
}


def _shade(value, ratio):
    """把颜色按比例调亮或调暗。

    参数：
        value: 形如 "#1e1e1e" 的颜色。
        ratio: 大于 1 调亮，小于 1 调暗，1 表示不变。
    返回：
        调整后的 "#rrggbb" 颜色。
    """
    text = value.lstrip("#")
    parts = []
    for index in (0, 2, 4):
        channel = int(text[index:index + 2], 16)
        parts.append(max(0, min(255, int(round(channel * ratio)))))
    return "#%02x%02x%02x" % tuple(parts)


def _luminance(value):
    """算颜色的相对亮度（WCAG 公式，去掉 gamma 前的那一步简化）。

    参数：
        value: 形如 "#1e1e1e" 的颜色。
    返回：
        0 到 1 的亮度值。
    """
    text = value.lstrip("#")
    channels = []
    for index in (0, 2, 4):
        raw = int(text[index:index + 2], 16) / 255.0
        channels.append(raw / 12.92 if raw <= 0.03928
                        else ((raw + 0.055) / 1.055) ** 2.4)
    return 0.2126 * channels[0] + 0.7152 * channels[1] + 0.0722 * channels[2]


def _contrast(first, second):
    """算两个颜色的对比度（WCAG 的 1:1 到 21:1）。

    参数：
        first: 前景色。
        second: 背景色。
    返回：
        对比度倍数。
    """
    high = max(_luminance(first), _luminance(second))
    low = min(_luminance(first), _luminance(second))
    return (high + 0.05) / (low + 0.05)


def _readable(foreground, background, dark_mode, target=3.6):
    """把前景色朝着看得清的方向逐级推进，直到与背景色的对比度达标。

    参数：
        foreground: 原始前景色（通常是 accent）。
        background: 它实际压着的背景色（通常是 accent_soft）。
        dark_mode: 深色模式往亮推，浅色模式往暗推。
        target: 目标对比度倍数，默认 3.6（正文级 4.5 对小号粗体偏严，3.6 已经能看清）。
    返回：
        达标的前景色；推到极限仍不达标时返回纯白或纯黑。
    """
    if _contrast(foreground, background) >= target:
        return foreground
    for step in range(1, 25):
        candidate = _shade(foreground, 1 + step * 0.08 if dark_mode else 1 - step * 0.04)
        if _contrast(candidate, background) >= target:
            return candidate
    return "#ffffff" if dark_mode else "#000000"


# 完整配色 = 身份色 + 该模式的状态色 + 由底色派生的层次色。
# 卡片的落影线与内高光由底色派生，不逐套手写：10 套配色各写一遍既啰嗦又容易出现
# 漏配。深色底往更暗推、浅色底往更暖的灰推，都能让卡片下沿从背景里分出来。
PALETTES = {}
for _name, _identity in PALETTE_IDENTITY.items():
    PALETTES[_name] = dict(_identity)
    PALETTES[_name].update(STATUS_COLORS[_identity["mode"]])
    # shadow 用在卡片底部的落影线：深色配色压得更暗，浅色配色也略深一点。
    PALETTES[_name]["shadow"] = _shade(_identity["card"],
                                       0.62 if _identity["mode"] == "dark" else 0.88)
    # 下面四个是 JOYTOOL 旧代码直接按名字取的语义色，由身份色派生，保证一套配色里
    # 「导航激活底=导航激活色、状态栏底=面板色、主色竖条=强调色」始终自洽。
    PALETTES[_name]["nav_active_bg"] = _identity["nav_active"]
    PALETTES[_name]["nav_active_bar"] = _identity["accent"]
    PALETTES[_name]["status_bg"] = _identity["panel"]
    PALETTES[_name]["on_accent"] = _identity["accent_fg"]
    # accent_text 是「把强调色当文字色用」的版本（选中标签、选中页签、状态文字）。
    # 直接拿 accent 当字压在 accent_soft 上，深色配色的深蓝（VSCode 的 #0e639c）只有
    # 1.9:1，选中态看不出差别；这里按实际对比度把 accent 往「看得清」的方向推。
    PALETTES[_name]["accent_text"] = _readable(
        _identity["accent"], PALETTES[_name]["accent_soft"],
        _identity["mode"] == "dark")

# 浅色配色的 faint 原本只压到「弱一些」，实测在 bg/elevated 上不足 3:1，
# 说明性小字（端口、显示等级、单位）看不清；统一往深推一档，仍是弱色但不糊。
_FAINT_FIX = {
    "ivory": "#6f6a61",
    "paper": "#6e757d",
    "mist": "#6d7885",
    "sand": "#7a7059",
}
for _name, _value in _FAINT_FIX.items():
    PALETTES[_name]["faint"] = _value

# 取色板顺序：深色在前、浅色在后，切换菜单按这个顺序列。
PALETTE_ORDER = ("graphite", "midnight", "forest", "espresso", "plum", "basalt",
                 "ivory", "paper", "mist", "sand")

# 旧版本设置文件里只存了 dark/light，读到时映射到各自模式的第一套配色，
# 这样老用户升级后不会因为认不出配色名而回落到默认值。
PALETTE_ALIASES = {"dark": "graphite", "light": "ivory"}

DEFAULT_PALETTE = "graphite"

# 日志等级颜色：V/D/I/W/E 与 ESP-IDF 控制台习惯一致，R 表示没有等级前缀的裸输出。
# JOYTOOL 侧用 "RAW" 表示裸输出，取值时在 level_color() 里映射，两套名字同时可用。
LEVEL_COLORS = {
    "dark": {
        "V": "#6f6f7b",
        "D": "#7d9ff0",
        "I": "#6cc48c",
        "W": "#e0b256",
        "E": "#e8737f",
        "R": "#bac2de",
    },
    "light": {
        "V": "#8792a0",
        "D": "#1f6c9f",
        "I": "#2f7d51",
        "W": "#8a6100",
        "E": "#b3374a",
        "R": "#3a4353",
    },
}

# 日志高亮底色：数字键 1~9 各对应一种颜色，深浅各一套，色相尽量分散。
# 这两套是功能色（九个槽位必须互相分得开），不跟着配色走，否则换配色会认不出标记。
HIGHLIGHT_COLORS = {
    "dark": (
        "#2a6640",       # 1 绿
        "#6a5913",       # 2 黄
        "#874318",       # 3 橙
        "#8a2d3a",       # 4 红
        "#8f2270",       # 5 紫红
        "#5c34a0",       # 6 紫
        "#26529b",       # 7 蓝
        "#16606b",       # 8 青
        "#474f78",       # 9 灰蓝
    ),
    "light": (
        "#9be6ac",       # 1 绿
        "#f2dc7e",       # 2 黄
        "#f7c78f",       # 3 橙
        "#f7adbb",       # 4 红
        "#f2a3e6",       # 5 紫红
        "#c2b3f8",       # 6 紫
        "#a9caff",       # 7 蓝
        "#99dfe9",       # 8 青
        "#c0c8de",       # 9 灰蓝
    ),
}

_state = {
    "palette": DEFAULT_PALETTE,   # 当前配色名，见 PALETTES
    "mode": "dark",               # 当前配色属于深色还是浅色
    "ui_family": "",              # 探测到的界面字体族
    "mono_family": "",            # 探测到的等宽字体族
    "root": None,                 # Tk 根窗口，供 option_add 与标题栏设置使用
}


def init(root, name=DEFAULT_PALETTE):
    """初始化配色：探测可用字体、登记根窗口、配置 ttk 外观。

    参数：
        root: Tk 根窗口，必须已创建。
        name: 配色名；旧设置里的 dark/light 按别名映射，认不出的取值回落到默认配色。
    返回：
        无返回值。
    """
    _state["root"] = root
    _state["palette"] = resolve(name)
    _state["mode"] = PALETTES[_state["palette"]]["mode"]
    # 必须用 builtins.set：本模块兼容层有一个同名函数 set(name)（旧接口），
    # 直接写 set(...) 会调成它，拿到字符串当字体族集合，字体探测全军覆没。
    families = frozenset(tkfont.families(root))
    _state["ui_family"] = _pick(UI_FONT_CANDIDATES, families, "TkDefaultFont")
    _state["mono_family"] = _pick(MONO_FONT_CANDIDATES, families, "Courier New")
    _refresh_font_aliases()
    apply_ttk(root)
    # 这里不设标题栏深浅：DWM 要求窗口已真正映射，设置前必须 update_idletasks，
    # 而页面还没建时这一步会先白画一遍空窗口（本机实测约 220ms）。改由主窗口在
    # 页面建好、窗口映射之后调一次 apply_dark_titlebar()。


def resolve(name):
    """把外部传来的配色名收敛成合法配色名。

    参数：
        name: 配色名，或旧版本的 dark/light，或任意非法值。
    返回：
        合法配色名；空值/非法值返回默认配色，dark/light 返回对应模式的默认配色。
    """
    if not name:
        return DEFAULT_PALETTE
    key = str(name)
    if key in PALETTES:
        return key
    return PALETTE_ALIASES.get(key, DEFAULT_PALETTE)


def palettes():
    """全部配色，供切换菜单按顺序列出。

    返回：
        列表，每项是 (配色名, 显示名, 模式) 三元组；模式取值 dark/light。
    """
    return [(key, PALETTES[key]["label"], PALETTES[key]["mode"])
            for key in PALETTE_ORDER]


def palette():
    """当前配色名。"""
    return _state["palette"]


def palette_label(name=None):
    """取配色的中文显示名。

    参数：
        name: 配色名；None 表示当前配色。
    返回：
        显示名字符串。
    """
    key = _state["palette"] if name is None else resolve(name)
    return PALETTES[key]["label"]


def set_palette(name):
    """切换配色名并刷新 ttk 外观（不重绘控件，重绘由调用方的 retint 负责）。

    参数：
        name: 目标配色名。
    返回：
        切换后实际生效的配色名。
    @note 标题栏深浅只在「深色与浅色之间」变化时才去改：那是 Win32 调用，
          同一色系内换配色（如石墨换极夜）深浅没变，重复调用是白花的开销。
    """
    previous_mode = _state["mode"]
    _state["palette"] = resolve(name)
    _state["mode"] = PALETTES[_state["palette"]]["mode"]
    if _state["root"] is not None:
        apply_ttk(_state["root"])
        if _state["mode"] != previous_mode:
            apply_dark_titlebar(_state["root"], _state["mode"] == "dark")
    return _state["palette"]


def _pick(candidates, families, fallback):
    """从候选字体族里取第一个系统可用的名字。

    参数：
        candidates: 候选字体名元组，按优先级排列。
        families: 系统字体族集合。
        fallback: 全部不可用时的兜底字体名。
    返回：
        选中的字体族名。
    """
    for name in candidates:
        if name in families:
            return name
    return fallback


def get(key):
    """取当前配色下的单个颜色值。

    参数：
        key: 语义色名（见 PALETTES），或形如 "#1c1c2a" 的直接颜色值。
    返回：
        形如 "#16161a" 的颜色字符串；语义色名不存在时返回洋红色，便于一眼看出用错色名。
    """
    # 直接写的颜色值（等级色、按状态算出来的颜色）原样返回，不再当成色名去查表。
    if key.startswith("#"):
        return key
    return colors().get(key, "#ff00ff")


def colors():
    """当前配色的完整颜色字典。"""
    return PALETTES[_state["palette"]]


def mode():
    """当前配色属于深色还是浅色（dark/light）。"""
    return _state["mode"]


def level_color(level):
    """取日志等级对应的前景色。

    参数：
        level: 单字符等级码（V/D/I/W/E/R）或 JOYTOOL 用的 "RAW"。
    返回：
        颜色字符串；未识别的等级按裸输出（R）配色。
    """
    table = LEVEL_COLORS[_state["mode"]]
    # JOYTOOL 用 "RAW" 表示没有等级前缀的裸输出，与设计系统的 "R" 是同一个语义。
    if level == "RAW":
        return table["R"]
    return table.get(level, table["R"])


def highlight_color(slot):
    """取数字键高亮槽位对应的底色。

    参数：
        slot: 高亮编号，取值 1~9。
    返回：
        颜色字符串。
    """
    return HIGHLIGHT_COLORS[_state["mode"]][slot - 1]


def ui_family():
    """当前界面字体族名。"""
    return _state["ui_family"] or "TkDefaultFont"


def mono_family():
    """当前等宽字体族名。"""
    return _state["mono_family"] or "Courier New"


def ui(size=FS_BASE, bold=False):
    """界面字体描述元组。

    参数：
        size: 字号（磅），取值见 FS_* 刻度。
        bold: 是否加粗。
    返回：
        (字体族, 字号[, "bold"]) 元组，可直接传给 Tk 控件的 font 选项。
    """
    return (ui_family(), size, "bold") if bold else (ui_family(), size)


def mono(size=FS_BASE, bold=False):
    """等宽字体描述元组，参数与返回值同 ui()。"""
    return (mono_family(), size, "bold") if bold else (mono_family(), size)


def paint(widget, **roles):
    """给控件设置颜色并登记颜色角色，供配色切换时重新上色。

    参数：
        widget: 目标控件。
        **roles: 形如 bg="card", fg="text" 的角色映射，键是 Tk 选项名，值是语义色名。
    返回：
        传入的控件本身，便于链式书写。
    """
    table = dict(getattr(widget, "_roles", {}))
    table.update(roles)
    widget._roles = table
    widget.configure(**{opt: get(key) for opt, key in roles.items()})
    return widget


def retint(widget):
    """按当前配色递归刷新整棵控件树的颜色。

    参数：
        widget: 子树根控件。
    返回：
        无返回值。控件若有 on_theme() 方法（状态相关颜色），优先调用它；
        否则按 _roles 登记的静态角色重新上色。
    """
    handler = getattr(widget, "on_theme", None)
    if callable(handler):
        try:
            handler()
        except tk.TclError:
            pass
    else:
        roles = getattr(widget, "_roles", None)
        if roles:
            try:
                widget.configure(**{opt: get(key) for opt, key in roles.items()})
            except tk.TclError:
                pass
    for child in widget.winfo_children():
        retint(child)


def apply_ttk(root):
    """把 ttk 控件（下拉框等）整成与当前配色一致的扁平外观。

    参数：
        root: Tk 根窗口。
    返回：
        无返回值。下拉列表的弹出部分是普通 Tk listbox，只能通过 option_add 上色。
    """
    c = colors()
    style = ttk.Style(root)
    try:
        style.theme_use("clam")
    except tk.TclError:
        pass
    style.configure(
        "TCombobox",
        fieldbackground=c["elevated"],
        background=c["elevated"],
        foreground=c["text"],
        arrowcolor=c["muted"],
        bordercolor=c["border_soft"],
        lightcolor=c["elevated"],
        darkcolor=c["elevated"],
        selectbackground=c["elevated"],
        selectforeground=c["text"],
        padding=(8, 4),
    )
    style.map(
        "TCombobox",
        fieldbackground=[("readonly", c["elevated"]), ("disabled", c["panel"])],
        foreground=[("disabled", c["faint"])],
        bordercolor=[("focus", c["accent"])],
    )
    root.option_add("*TCombobox*Listbox.background", c["elevated"])
    root.option_add("*TCombobox*Listbox.foreground", c["text"])
    root.option_add("*TCombobox*Listbox.selectBackground", c["accent"])
    root.option_add("*TCombobox*Listbox.selectForeground", c["accent_fg"])
    root.option_add("*TCombobox*Listbox.borderWidth", 0)


def apply_dark_titlebar(window, dark):
    """把 Windows 原生标题栏切成深色或浅色（非 Windows 或老系统直接跳过）。

    参数：
        window: 顶层窗口。
        dark: True 用深色标题栏，False 用浅色。
    返回：
        无返回值。
    """
    if sys.platform != "win32":
        return
    try:
        window.update_idletasks()
        hwnd = ctypes.windll.user32.GetParent(window.winfo_id())
        value = ctypes.c_int(1 if dark else 0)
        # 20 是 Win10 1809+ 的属性号，19 用于更早的预览版。
        for attribute in (20, 19):
            if ctypes.windll.dwmapi.DwmSetWindowAttribute(
                    hwnd, attribute, ctypes.byref(value), ctypes.sizeof(value)) == 0:
                break
    except (AttributeError, OSError, tk.TclError):
        pass


def enable_dpi_awareness():
    """开启进程级 DPI 感知，避免高分屏下界面文字发虚。

    参数：
        无。
    返回：
        无返回值。必须在创建 Tk 根窗口之前调用；非 Windows 平台直接跳过。
    """
    if sys.platform != "win32":
        return
    try:
        ctypes.windll.shcore.SetProcessDpiAwareness(1)
    except (AttributeError, OSError):
        pass


# ---------------------------------------------------------------- 兼容层
# 旧的 JOYTOOL 代码按 theme.F["body_b"] 取字体、按 theme.level_colors() 取一整套
# 等级色。下面这些名字只为改造期间不打断既有调用点而保留，新代码请直接用
# ui()/mono() 与 level_color()。
F = {}

# 旧字体记号到「字号 + 是否等宽」的映射：键是旧名字，值给出字号刻度与字体族。
_FONT_ALIASES = {
    "label": (FS_SM, False),
    "label_b": (FS_SM, False),
    "body": (FS_BASE, False),
    "body_b": (FS_BASE, False),
    "nav": (FS_BASE, False),
    "nav_b": (FS_BASE, False),
    "title": (FS_LG, False),
    "big": (18, False),
    "huge": (26, False),
    "mono": (FS_BASE, True),
    "mono_b": (FS_BASE, True),
    "mono_sm": (FS_SM, True),
}
# 旧记号里需要加粗的那几个：它们原本就是粗体，沿用以免标题层级突然变细。
_FONT_BOLD = {"label_b", "body_b", "nav_b", "title", "big", "huge", "mono_b"}


def _refresh_font_aliases():
    """按当前字体族重建 F 兼容字典（字体族在 init 里才探测出来）。

    返回：
        无返回值。就地更新 F，已有引用不会失效。
    """
    for key, (size, is_mono) in _FONT_ALIASES.items():
        bold = key in _FONT_BOLD
        F[key] = mono(size, bold) if is_mono else ui(size, bold)


def level_colors():
    """一整套日志等级色，键与 JOYTOOL 的等级字母一致。

    返回：
        {"V":色, "D":色, "I":色, "W":色, "E":色, "RAW":色} 字典。
    """
    table = LEVEL_COLORS[_state["mode"]]
    return {"V": table["V"], "D": table["D"], "I": table["I"],
            "W": table["W"], "E": table["E"], "RAW": table["R"]}


def mon_color():
    """工具自身提示文字（连接/断开/等待等）的颜色。

    返回：
        颜色字符串，取当前模式下的 shell 语义色。
    """
    return STATUS_COLORS[_state["mode"]]["shell"]


def set(name):
    """切换配色（旧接口名，等同 set_palette，但不刷新 ttk 与标题栏）。

    参数：
        name: 配色名，或旧版本的 dark/light。
    返回：
        切换后实际生效的配色名。
    """
    _state["palette"] = resolve(name)
    _state["mode"] = PALETTES[_state["palette"]]["mode"]
    return _state["palette"]


def apply_style(root):
    """旧接口名，等同 apply_ttk()。

    参数：
        root: Tk 根窗口。
    返回：
        无返回值。
    """
    apply_ttk(root)


def apply_window_chrome(root):
    """旧接口名：按当前深浅模式设置原生标题栏。

    参数：
        root: 顶层窗口。
    返回：
        无返回值。
    """
    apply_dark_titlebar(root, _state["mode"] == "dark")
