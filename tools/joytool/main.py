# -*- coding: utf-8 -*-
"""JOYTOOL 主窗口：左侧可拖动宽度的导航栏 + 右侧页面区 + 底部全局状态栏。

窗口本体就是 Tk 根窗口（JoyToolApp 继承 tk.Tk）：SerialPage / CloudPage 都把根当 app
传进来，用 set_status() 写状态栏、用 _sidebar_visible / _set_sidebar_visible() 做窄窗口联动，
所以这里不能改成 Frame 套壳，否则页面契约全部要跟着改。

界面的设计系统来自 theme.py（语义色、字阶、间距、圆角）与 widgets/（圆角按钮、分隔线、
可拖动分栏、圆角绘制），本文件只负责把它们拼成窗口外壳。
"""

import json
import os
import sys
import tkinter as tk
from tkinter import font as tkfont

import theme
from cloud_page import CloudPage
from serial_page import SerialPage
from widgets import controls, roundrect
from widgets.splitter import Splitter

APP_NAME = "JOYTOOL"           # 品牌标题文字，BrandMark 里逐字排成疏排艺术字
APP_TAGLINE = "设备调试中心"    # 品牌副标题，在标题下方用弱化小字显示

MIN_WIDTH = 1180               # 窗口最小宽度（像素）
MIN_HEIGHT = 740               # 窗口最小高度（像素）
NORMAL_WIDTH_RATIO = 0.72      # 还原态窗口占屏幕宽度的比例
NORMAL_HEIGHT_RATIO = 0.70     # 还原态窗口占屏幕高度的比例
NORMAL_WIDTH_MAX = 1500        # 还原态窗口宽度上限（像素），再宽没有信息增益
NORMAL_HEIGHT_MAX = 960        # 还原态窗口高度上限（像素）

NAV_RATIO = 0.16               # 导航栏默认占分栏可用宽度的比例
NAV_MIN = 208                  # 导航栏最小宽度（像素）：再窄品牌标题会缩到最小字号仍被切
PAGE_MIN = 620                 # 右侧页面区最小宽度（像素）
RAIL_WIDTH = 34                # 左侧切换细轨宽度（像素）

INDICATOR_W = 3                # 导航选中项左侧高亮竖条的宽度（像素）
BRAND_TITLE_SIZE = 15          # 品牌标题的起始字号（磅）：放不下时自动逐级缩小
BRAND_TITLE_MIN = 10           # 品牌标题的最小字号（磅）
BRAND_TRACKING = 2             # 品牌标题的额外字距（像素），逐字排出疏排效果
MARK_SIZE = 26                 # 品牌标记方块的边长（像素）
PULSE_PAD = 6                  # 标记方块内折线的内边距（像素）
PULSE_WIDTH = 2                # 标记方块内折线的线宽（像素）
# 标记里的信号跳变折线，坐标是 0~1 的相对值，按方块尺寸等比放大。
PULSE_SHAPE = (0.0, 0.62, 0.22, 0.62, 0.34, 0.26, 0.5, 0.78,
               0.64, 0.42, 0.78, 0.42, 1.0, 0.42)

# ☰ 与 ◀ 不在界面主字体的覆盖范围里，单给符号字体，否则会显示成方框。
RAIL_GLYPH_FONT = ("Segoe UI Symbol", theme.FS_MD)

# 配色名保存在与 main.py 同目录的 settings.json 里，启动读、切换写。
SETTINGS_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "settings.json")

# 导航项：(页面键, 显示文字, 旧图标字段)。导航项现在只用文字，第三项统一留空；
# 保留三元组结构是为了 tools_uitest/smoke.py 里对 NAV_ITEMS 的结构检查。
NAV_ITEMS = (("serial", "串口助手", ""), ("cloud", "JOYINSIDE", ""))


def _read_theme():
    """从 settings.json 读取上次使用的配色名。

    返回：
        配色名；文件不存在、读不动或内容坏掉时返回 theme.DEFAULT_PALETTE，
        猜不出的名字交给 theme.init 里的 resolve() 再收敛一次。
    """
    try:
        with open(SETTINGS_PATH, "r", encoding="utf-8") as handle:
            data = json.load(handle)
    except (OSError, ValueError):
        return theme.DEFAULT_PALETTE
    # 业务条件：文件内容必须是 JSON 对象，裸列表/字符串之类一律当作坏文件丢弃。
    if not isinstance(data, dict):
        return theme.DEFAULT_PALETTE
    name = data.get("theme")
    # 业务条件：theme 项必须是有效字符串；缺键、空串或类型不对时回落到默认配色。
    if isinstance(name, str) and name:
        return name
    return theme.DEFAULT_PALETTE


def _write_theme(name):
    """把当前配色名写入 settings.json。

    参数：
        name: 已经生效的配色名。
    返回：
        无返回值；写盘失败（目录只读等）只放弃保存，不影响界面切换。
    """
    try:
        with open(SETTINGS_PATH, "w", encoding="utf-8") as handle:
            json.dump({"theme": name}, handle, ensure_ascii=False, indent=2)
    except OSError:
        pass


def _normal_size(window):
    """算出还原态窗口应占的宽高。

    参数：
        window: Tk 根窗口，用来读屏幕尺寸。
    返回：
        (宽, 高) 二元组，单位像素：按屏幕比例给，并夹在最小尺寸与上限之间。
    """
    screen_w = window.winfo_screenwidth()
    screen_h = window.winfo_screenheight()
    width = max(MIN_WIDTH, min(NORMAL_WIDTH_MAX, int(screen_w * NORMAL_WIDTH_RATIO)))
    height = max(MIN_HEIGHT, min(NORMAL_HEIGHT_MAX, int(screen_h * NORMAL_HEIGHT_RATIO)))
    return width, height


def _fill_screen(window):
    """给窗口一个正常的还原尺寸，然后铺满屏幕可用区域。

    参数：
        window: Tk 根窗口。
    返回：
        无返回值。

    必须先摆好「还原尺寸」再最大化：窗口若在 200x200 的默认尺寸上直接最大化，
    用户点还原时 Windows 会把那个畸形的初始矩形还回来，画面又窄又高、位置也偏。
    """
    width, height = _normal_size(window)
    screen_w = window.winfo_screenwidth()
    screen_h = window.winfo_screenheight()
    x = max(0, (screen_w - width) // 2)
    y = max(0, (screen_h - height) // 3)
    window.geometry(f"{width}x{height}+{x}+{y}")
    try:
        window.state("zoomed")
    except tk.TclError:
        # 非 Windows 的窗口管理器没有 zoomed 状态，就保持刚摆好的居中尺寸。
        pass


class NavButton(tk.Canvas):
    """左侧导航按钮：选中时高亮圆角底并在左侧带一条竖条，悬停时只有浅底。"""

    def __init__(self, parent, text, command):
        """创建导航按钮。

        参数：
            parent: 父容器。
            text: 按钮文字。
            command: 点击回调，无参数。
        返回：
            无返回值。
        """
        # 字体只建一次并一直复用：拖动导航栏宽度会让 <Configure> 连续触发，
        # 每次 _draw 都新建 tkfont.Font 会在 Tcl 里不断登记新字体，越拖越慢。
        self._font = tkfont.Font(font=theme.ui(theme.FS_BASE))
        self._text = text
        height = self._font.metrics("linespace") + 2 * theme.SP_SM
        # 宽度给 1 让父容器决定：Canvas 有几百像素的默认请求宽度，
        # 留着会把它塞进父容器的「自然宽度」，窄导航里整行被裁掉。
        super().__init__(parent, width=1, height=height, highlightthickness=0, bd=0,
                         takefocus=0)
        self._command = command
        self._active = False       # 是否当前选中页
        self._hover = False        # 鼠标是否停在按钮上
        self._draw()
        self.bind("<Enter>", self._on_enter)
        self.bind("<Leave>", self._on_leave)
        self.bind("<Button-1>", self._on_click)
        self.bind("<Configure>", lambda _event: self._draw())

    def on_theme(self):
        """按当前配色与选中/悬停状态重绘（theme.retint 会调用）。

        返回：
            无返回值。
        """
        self._draw()

    def set_active(self, active):
        """设置选中状态。

        参数：
            active: True 表示这个按钮对应的页面正在显示。
        返回：
            无返回值。
        """
        self._active = bool(active)
        self._draw()

    def _draw(self):
        """重绘圆角底、左侧竖条与文字。

        返回：
            无返回值。只在 <Configure>、选中态与悬停态变化时调用，不挂 <Motion>。
        """
        width = self.winfo_width()
        height = self.winfo_height()
        if width <= 1 or height <= 1:
            return
        base = theme.get("nav_bg")
        self.delete("all")
        self.configure(bg=base, cursor="hand2")
        # 选中项用高亮底色加竖条；悬停项只用一层浅底、不做竖条，避免和选中态混淆。
        if self._active:
            fill = theme.get("nav_active")
            foreground = theme.get("text")
        elif self._hover:
            fill = theme.get("elevated")
            foreground = theme.get("text")
        else:
            fill = None
            foreground = theme.get("muted")
        if fill is not None:
            roundrect.draw(self, 0, 0, width, height, theme.RADIUS_MD, fill)
        if self._active:
            # 竖条贴着左边缘、上下各留一点，视觉上像是一枚书签。
            inset = max(3, (height - self._font.metrics("linespace")) // 2)
            roundrect.draw(self, 0, inset, INDICATOR_W, height - inset,
                           INDICATOR_W / 2, theme.get("accent"))
        self.create_text(theme.SP_MD, height / 2, text=self._text, font=self._font,
                         fill=foreground, anchor="w")

    def _on_enter(self, _event):
        """鼠标进入按钮范围。

        参数：
            _event: 进入事件，未使用。
        返回：
            无返回值。
        """
        self._hover = True
        self._draw()

    def _on_leave(self, _event):
        """鼠标离开按钮范围。

        参数：
            _event: 离开事件，未使用。
        返回：
            无返回值。
        """
        self._hover = False
        self._draw()

    def _on_click(self, _event):
        """点击按钮时通知主窗口切换页面。

        参数：
            _event: 点击事件，未使用。
        返回：
            无返回值。
        """
        self._command()


class PaletteButton(tk.Canvas):
    """配色切换按钮：显示当前配色的小色块与名称，点击弹出配色菜单。"""

    def __init__(self, parent, on_pick):
        """创建按钮。

        参数：
            parent: 父容器。
            on_pick: 选中某个配色时的回调，参数是配色名。
        返回：
            无返回值。
        """
        self._font = tkfont.Font(font=theme.ui(theme.FS_SM))
        self._on_pick = on_pick
        self._hover = False
        self._menu = None              # 首次点击时才建菜单，菜单颜色是建的时候取
        height = self._font.metrics("linespace") + 2 * theme.SP_SM
        # 宽度交给父容器决定，理由同 NavButton：默认请求宽度会在窄导航里裁掉内容。
        super().__init__(parent, width=1, height=height, highlightthickness=0, bd=0,
                         takefocus=0)
        self._draw()
        self.bind("<Enter>", self._on_enter)
        self.bind("<Leave>", self._on_leave)
        self.bind("<Button-1>", self._on_click)
        self.bind("<Configure>", lambda _event: self._draw())

    def on_theme(self):
        """配色变化后丢弃旧菜单并重绘（菜单颜色在建立时就固定了）。

        返回：
            无返回值。
        """
        self._menu = None
        self._draw()

    def _draw(self):
        """重绘色块、配色名与右侧的小箭头。

        返回：
            无返回值。
        """
        width = self.winfo_width()
        height = self.winfo_height()
        if width <= 1 or height <= 1:
            return
        base = theme.get("nav_bg")
        colors = theme.colors()
        self.delete("all")
        self.configure(bg=base, cursor="hand2")
        if self._hover:
            roundrect.draw(self, 0, 0, width, height, theme.RADIUS_MD,
                           theme.get("elevated"))
        # 色块用当前配色的主色，一眼看出这套配色长什么样。
        swatch = theme.SP_MD
        top = (height - swatch) / 2
        roundrect.draw(self, theme.SP_MD, top, theme.SP_MD + swatch, top + swatch,
                       theme.RADIUS_SM, colors["accent"])
        self.create_text(theme.SP_MD + swatch + theme.SP_SM, height / 2,
                         text=theme.palette_label(), font=self._font,
                         fill=theme.get("muted"), anchor="w")
        self.create_text(width - theme.SP_MD, height / 2, text="▾", font=self._font,
                         fill=theme.get("faint"), anchor="e")

    def _build_menu(self):
        """按当前配色建立配色菜单。

        返回：
            建好的 tk.Menu；菜单颜色在建的时候取，所以配色一变就要重建。
        """
        colors = theme.colors()
        menu = tk.Menu(self, tearoff=0, bd=0, relief=tk.FLAT,
                       bg=colors["card"], fg=colors["text"],
                       activebackground=colors["accent"],
                       activeforeground=colors["accent_fg"],
                       disabledforeground=colors["faint"],
                       font=theme.ui(theme.FS_SM))
        for name, label, mode in theme.palettes():
            # 菜单里同时标出深浅，选的时候不用一套套试。
            suffix = "深" if mode == "dark" else "浅"
            menu.add_command(label=f"{label} · {suffix}",
                             command=lambda item=name: self._pick(item))
        return menu

    def _pick(self, name):
        """选中某个配色。

        参数：
            name: 配色名。
        返回：
            无返回值。
        """
        self._on_pick(name)

    def _on_click(self, _event):
        """点击：在按钮上方弹出配色菜单。

        参数：
            _event: 点击事件，未使用。
        返回：
            无返回值。菜单往上弹，避免贴底按钮弹出后超出窗口底部。
        """
        if self._menu is None:
            self._menu = self._build_menu()
        self._menu.tk_popup(self.winfo_rootx(),
                            self.winfo_rooty() - self._menu.winfo_reqheight())

    def _on_enter(self, _event):
        """鼠标进入：加一层浅底表示可点。

        参数：
            _event: 进入事件，未使用。
        返回：
            无返回值。
        """
        self._hover = True
        self._draw()

    def _on_leave(self, _event):
        """鼠标离开：取消浅底。

        参数：
            _event: 离开事件，未使用。
        返回：
            无返回值。
        """
        self._hover = False
        self._draw()


class BrandMark(tk.Canvas):
    """左上角品牌区：一枚自绘标记加疏排艺术字标题。

    标记是一个圆角主色方块，里面画一条「信号跳变」折线，示意这是一个看波形的调试工具。
    标题用界面字体的粗体加大字号，配合加宽字距做出艺术字效果；副标题用弱化小字交代用途。
    整体随配色与导航栏宽度重绘。
    """

    def __init__(self, parent):
        """创建品牌区。

        参数：
            parent: 父容器。
        返回：
            无返回值。
        """
        self._title_font = tkfont.Font(font=theme.ui(BRAND_TITLE_SIZE, bold=True))
        self._tag_font = tkfont.Font(font=theme.ui(theme.FS_XS))
        # 高度按「标记方块」与「标题+间距+副标题」取高的那一个算，再加内边距，
        # 避免写死数字后换字体或缩字号就被裁掉（间距取 2 个 SP_XS：副标题要整体
        # 落在标题正文下沿之下，只留 1 个会把两行字叠在一起）。
        height = (max(MARK_SIZE, self._title_font.metrics("linespace")
                      + 2 * theme.SP_XS + self._tag_font.metrics("linespace"))
                  + 2 * theme.SP_SM)
        # 宽度交给父容器决定，理由同 NavButton：默认请求宽度会在窄导航里裁掉标题。
        super().__init__(parent, width=1, height=height, highlightthickness=0, bd=0,
                         takefocus=0)
        self._title_size = BRAND_TITLE_SIZE    # 当前标题字号，窄导航栏里会逐级调小
        self._size_fonts = {}                  # 字号到试排字体的缓存，避免每次重算都新建字体
        self.bind("<Configure>", lambda _event: self._draw())
        self._draw()

    def on_theme(self):
        """按当前配色重绘标记与文字（theme.retint 会调用）。

        返回：
            无返回值。
        """
        # 换配色时字体族可能变，字号缓存与当前标题字体一起作废。
        self._size_fonts.clear()
        self._title_size = 0
        self._draw()

    def _probe_font(self, size):
        """取用于试排的字号字体。

        参数：
            size: 字号（磅）。
        返回：
            该字号的粗体界面字体。按字号缓存：拖窗口时 <Configure> 连续触发，
            每次新建 tkfont.Font 都会在 Tcl 里登记一个新字体，越拖越慢。
        """
        font = self._size_fonts.get(size)
        if font is None:
            font = tkfont.Font(font=theme.ui(size, bold=True))
            self._size_fonts[size] = font
        return font

    def _fit_title(self, width):
        """按可用宽度选出能放下标题的最大字号。

        参数：
            width: 本控件宽度（像素）。
        返回：
            可用的字号（磅）。导航栏可以拖窄，字号要跟着缩，否则标题会被裁掉。
        """
        room = width - 2 * theme.SP_SM - MARK_SIZE - theme.SP_SM
        text = APP_NAME.upper()
        for size in range(BRAND_TITLE_SIZE, BRAND_TITLE_MIN - 1, -1):
            probe = self._probe_font(size)
            need = sum(probe.measure(char) for char in text) + BRAND_TRACKING * len(text)
            # 业务条件：当前字号排得下就采用，放不下继续试更小的字号。
            if need <= room:
                return size
        return BRAND_TITLE_MIN

    def _draw(self):
        """画标记方块、疏排标题与副标题。

        返回：
            无返回值。
        """
        width = self.winfo_width()
        height = self.winfo_height()
        if width <= 1 or height <= 1:
            return
        self.delete("all")
        self.configure(bg=theme.get("nav_bg"))
        # 标题字号跟着导航栏宽度走：拖窄时自动缩小，不会出现半个字母被切掉。
        size = self._fit_title(width)
        if size != self._title_size:
            self._title_size = size
            self._title_font = self._probe_font(size)
        pad = theme.SP_SM
        top = theme.SP_SM
        roundrect.draw(self, pad, top, pad + MARK_SIZE, top + MARK_SIZE,
                       theme.RADIUS_MD, theme.get("accent"))
        self._draw_pulse(pad, top)
        text_x = pad + MARK_SIZE + theme.SP_SM
        # 标题与副标题在方块的高度范围内垂直居中。
        title_y = top + MARK_SIZE / 2 - theme.SP_XS / 2
        self._draw_tracked_text(text_x, title_y, APP_NAME.upper(),
                                self._title_font, theme.get("text"))
        # 副标题的垂直中心排在标题正文下沿再留 SP_XS，避免字形与标题挤在一起。
        tag_y = (title_y + self._title_font.metrics("linespace") / 2 + theme.SP_XS
                 + self._tag_font.metrics("linespace") / 2)
        self.create_text(text_x, tag_y, text=APP_TAGLINE, font=self._tag_font,
                         fill=theme.get("faint"), anchor="w")

    def _draw_pulse(self, mark_x, mark_y):
        """在标记方块里画一条信号跳变折线。

        参数：
            mark_x: 方块左上角 x 坐标。
            mark_y: 方块左上角 y 坐标。
        返回：
            无返回值。折线按方块尺寸等比取点，用 accent_fg 画在色块上，对比度足够。
        """
        points = PULSE_SHAPE
        coords = []
        inner = MARK_SIZE - 2 * PULSE_PAD
        for index in range(0, len(points), 2):
            coords.append(mark_x + PULSE_PAD + points[index] * inner)
            coords.append(mark_y + PULSE_PAD + points[index + 1] * inner)
        self.create_line(coords, fill=theme.get("accent_fg"),
                         width=PULSE_WIDTH, capstyle=tk.ROUND, joinstyle=tk.ROUND)

    def _draw_tracked_text(self, x, y, text, font, color):
        """逐字绘制并加宽字距，做出艺术字的疏排效果。

        参数：
            x: 起始 x 坐标。
            y: 文字垂直中心。
            text: 要绘制的文字。
            font: 字体。
            color: 文字颜色。
        返回：
            无返回值。Tk 不支持字距，只能逐字算位置自己排。
        """
        cursor = x
        for char in text:
            self.create_text(cursor, y, text=char, font=font, fill=color, anchor="w")
            cursor += font.measure(char) + BRAND_TRACKING


class PageMap(dict):
    """页面键到页面控件的映射：取到还没建好的页面时现场把它建出来。

    按需构建对调用方完全透明——``app._pages["cloud"]``、``app._pages.get("cloud")``
    和以前一样直接拿到页面对象。只有遍历（values/items/keys）时只看到已经建好的
    页面，这样「换配色」「关窗」这类遍历路径不会被顺带把所有页面都建出来。
    """

    def __init__(self, owner):
        """创建映射。

        参数：
            owner: 主窗口，需要提供 _build_page(key)。
        返回：
            无返回值。
        """
        super().__init__()
        self._owner = owner

    def __missing__(self, key):
        """键不存在时先触发按需构建，再取值。

        参数：
            key: 页面键。
        返回：
            建好的页面对象；没有对应构建器时抛 KeyError（与原 dict 行为一致）。
        """
        self._owner._build_page(key)
        # 业务条件：刚建出来了就返回；没有对应构建器（键非法）仍按 dict 语义报错。
        if dict.__contains__(self, key):
            return dict.__getitem__(self, key)
        raise KeyError(key)

    def get(self, key, default=None):
        """取值，必要时按需构建页面。

        参数：
            key: 页面键。
            default: 建不出来时返回的默认值。
        返回：
            页面对象或 default。dict.get 不会走 __missing__，这里显式补上，
            否则外部代码的 _pages.get("cloud") 会在页面没建时拿到 None。
        """
        try:
            return self[key]
        except KeyError:
            return default


class JoyToolApp(tk.Tk):
    """JOYTOOL 主窗口（Tk 根窗口）。

    窗口结构：左侧细轨（导航展开/收起按钮）+ 可拖动宽度的导航栏 + 右侧页面区，
    底部是一条全局状态栏。导航栏内自上而下是品牌区、分隔线、页面导航项，
    配色切换按钮贴在导航栏底部。

    页面把本对象当 app 使用，必须继续提供 set_status()、_sidebar_visible、
    _set_sidebar_visible()、_pages、_show_page()、_on_close() 这些接口。
    """

    def __init__(self):
        """创建主窗口：读配色 → 建根窗口 → 建外壳 → 建页面 → 显示首页。

        返回：
            无返回值。
        """
        # DPI 感知必须在 tk.Tk() 建根窗口之前开启：根建好之后再设，已有窗口不会变清晰。
        theme.enable_dpi_awareness()
        palette_name = _read_theme()
        super().__init__()
        theme.init(self, palette_name)
        self.title(f"{APP_NAME} · {APP_TAGLINE}")
        self.minsize(MIN_WIDTH, MIN_HEIGHT)
        _fill_screen(self)
        try:
            self.iconbitmap(self._res("app.ico"))
        except Exception:
            # 业务条件：资源缺失或不是 Windows 图标格式时不带图标启动，界面照常可用。
            pass
        theme.paint(self, bg="bg")

        self._current_page = None       # 当前显示的页面键，见 NAV_ITEMS
        self._sidebar_visible = True    # 导航栏是否展开：串口页据此决定发送面板能否共存
        self._nav_buttons = {}          # 页面键到导航按钮的映射

        self._build_statusbar()
        self._build_body()

        # 串口页是首屏，必须立刻建；JOYINSIDE 页建一次约 350ms，延到第一次切过去
        # 或空闲时再建，启动就少等这一段（用户不点它等于完全省下来）。
        self._pages = PageMap(self)
        self._pages["serial"] = SerialPage(self, self._host)
        self._pending_pages = {"cloud": lambda: CloudPage(self, self._host)}
        self._show_page("serial")
        # 标题栏深浅要等窗口映射后才能设（DWM 需要有效 HWND）；放在页面建好之后，
        # 顺带省掉「先画一遍空窗口」的那次重绘。
        self.after_idle(lambda: theme.apply_dark_titlebar(self, theme.mode() == "dark"))
        # 空闲时把剩余页面逐个预建，用户第一次切过去就是瞬时。延迟 1.2s 是为了避开
        # 首次绘制：建页要 300ms 左右，紧接着首帧做会让人看到一次启动卡顿。
        self._prefetch_after = self.after(1200, self._prefetch_pages)
        self.protocol("WM_DELETE_WINDOW", self._on_close)

    # ------------------------------------------------------------------ 对外接口
    def set_status(self, text):
        """写窗口底部的全局状态栏（页面共用的唯一出口）。

        参数：
            text: 状态栏文字，页面自己负责拼好。
        返回：
            无返回值。
        """
        self._status_var.set(text)

    def apply_theme(self, name):
        """切换配色：换调色板、写入文件，再刷新外壳与各页面。

        参数：
            name: 配色名，取自 theme.palettes() 的键（旧设置的 dark/light 由随后的
                  set_palette 内部映射到对应配色）。
        返回：
            无返回值。页面不重建：重建会丢掉串口连接、录音等运行状态。

        @note 外壳与页面各刷一遍，不做整棵树的两遍扫描。页面自己的 apply_theme
              除了按颜色角色上色，还要重配 ttk 全局样式（下拉框/表格/进度条/滑块）
              并刷新自绘日志控件的等级色——这两样都不在颜色角色表里，theme.retint
              管不到，所以必须交给页面自己刷；这里再对页面子树 retint 一遍就是白扫。
        """
        palette = theme.set_palette(name)
        _write_theme(palette)
        theme.paint(self, bg="bg")
        theme.paint(self._body, bg="bg")
        theme.paint(self._split, bg="bg")
        # 外壳子树：状态栏、左侧细轨、导航栏、分隔条。页面挂在分栏右栏（self._host）里，
        # 不是根窗口的直接子控件，所以不能按「遍历根的子控件、跳过 _host」来分家——
        # 那条路会顺着 body -> split -> second 把页面也扫一遍。这里直接列出外壳这几块。
        for widget in (self._status_bar, self._toggle_rail, self._split.first,
                       self._split.handle):
            theme.retint(widget)
        theme.paint(self._host, bg="bg")
        for page in self._pages.values():
            handler = getattr(page, "apply_theme", None)
            # 业务条件：页面给了 apply_theme 就交给它自己刷；没给时退化成按颜色角色
            # retint 一遍，页面还没改造完也不会漏掉静态配色。
            if callable(handler):
                handler()
            else:
                theme.retint(page)

    def _toggle_sidebar(self):
        """在展开与收起之间翻转导航栏。

        返回：
            无返回值。
        """
        self._set_sidebar_visible(not self._sidebar_visible)

    def _set_sidebar_visible(self, visible):
        """展开或收起左侧导航栏（幂等）。

        参数：
            visible: True 展开、False 收起。
        返回：
            True 表示已经是目标状态；False 表示串口发送面板正在循环发送、不让位，
            本次展开被放弃。
        """
        visible = bool(visible)
        # 业务条件：状态没变就直接返回，避免重复 pack 把「导航-分隔条-页面」的顺序打乱。
        if visible == self._sidebar_visible:
            return True
        # 业务条件：展开导航会挤窄页面区，串口页发送面板若已展开且两边放不下，
        # 先收起发送面板；它拒绝收起（仍在循环发送）时放弃本次展开。
        if visible and hasattr(self, "_pages"):
            serial = self._pages.get("serial")
            if serial is not None and getattr(serial, "_send_panel_visible", False):
                share = getattr(serial, "_can_share_with_sidebar", None)
                collapse = getattr(serial, "_set_send_panel_visible", None)
                # 业务条件：串口页提供联动入口且当前放不下时，尝试收起发送面板。
                if callable(share) and callable(collapse) and not share():
                    # 业务条件：收起失败说明循环发送在跑，保留发送面板与唯一停止入口。
                    if not collapse(False):
                        return False
        self._sidebar_visible = visible
        if visible:
            # 恢复原始顺序：分隔条先插回页面区之前，导航栏再插到分隔条之前。
            self._split.handle.pack(side=tk.LEFT, fill=tk.Y, before=self._split.second)
            self._split.first.pack(side=tk.LEFT, fill=tk.Y, before=self._split.handle)
            self._toggle_btn.config(text="◀")
        else:
            # 收起时两栏都拿掉，页面区自动占满窗口宽度。
            self._split.first.pack_forget()
            self._split.handle.pack_forget()
            self._toggle_btn.config(text="☰")
        return True

    def _show_page(self, key):
        """切换到指定页面并同步导航高亮。

        参数：
            key: 页面键，取值为 NAV_ITEMS 里的键（serial / cloud）。
        返回：
            无返回值。键不存在时什么都不做。
        """
        # 业务条件：这个页面还没建过（延后构建），先按需建出来再切。
        if key not in self._pages:
            self._build_page(key)
        if key not in self._pages:
            return
        for item, page in self._pages.items():
            if item == key:
                page.pack(fill=tk.BOTH, expand=True)
            else:
                page.pack_forget()
        self._current_page = key
        for item, button in self._nav_buttons.items():
            button.set_active(item == key)

    def _build_page(self, key):
        """按需构建一个延后构建的页面。

        参数：
            key: 页面键；已建过、或没有对应构建器时什么都不做。
        返回：
            无返回值。
        """
        builder = self._pending_pages.pop(key, None)
        # 业务条件：没有对应构建器说明键非法或已经建过，直接返回。
        if builder is None:
            return
        self._pages[key] = builder()

    def _prefetch_pages(self):
        """空闲时把还没建的页面按顺序补建，用户切页时就不必等构建。

        返回：
            无返回值。每拍只建一个，不长时间占住主线程。
        """
        self._prefetch_after = None
        # 业务条件：全部建完就不再排下一拍。
        if not self._pending_pages:
            return
        self._build_page(next(iter(self._pending_pages)))
        self._prefetch_after = self.after(50, self._prefetch_pages)

    def _on_close(self):
        """窗口关闭：让各页面释放串口、线程与子进程，然后销毁窗口。

        返回：
            无返回值。各页面释放出错时继续关其它页面，不阻塞关闭流程。
        """
        # 先取消空闲预建，避免关窗过程中又建出一个页面来。
        if getattr(self, "_prefetch_after", None) is not None:
            try:
                self.after_cancel(self._prefetch_after)
            except tk.TclError:
                pass
            self._prefetch_after = None
        for page in self._pages.values():
            shutdown = getattr(page, "shutdown", None)
            # 业务条件：页面没有 shutdown 方法（例如占位页）时跳过，不当作错误。
            if not callable(shutdown):
                continue
            try:
                shutdown()
            except Exception:
                pass
        self.destroy()

    # ------------------------------------------------------------------ 内部工具
    def _res(self, name):
        """取与 main.py 同目录的资源文件路径。

        参数：
            name: 资源文件名，例如 "app.ico"。
        返回：
            绝对路径字符串。
        """
        return os.path.join(os.path.dirname(os.path.abspath(__file__)), name)

    # ------------------------------------------------------------------ 布局
    def _build_statusbar(self):
        """搭建窗口底部的全局状态栏（不占导航栏空间）。

        返回：
            无返回值。
        """
        bar = tk.Frame(self, height=26)
        theme.paint(bar, bg="status_bg")
        # 先 pack 状态栏，让它固定占住窗口底部那一条，主体再吃满剩余空间。
        bar.pack(side=tk.BOTTOM, fill=tk.X)
        bar.pack_propagate(False)
        self._status_bar = bar
        self._status_var = tk.StringVar(value="就绪")
        label = tk.Label(bar, textvariable=self._status_var, anchor="w",
                         font=theme.ui(theme.FS_SM))
        theme.paint(label, bg="status_bg", fg="muted")
        label.pack(fill=tk.X, padx=theme.SP_MD, pady=5)

    def _build_body(self):
        """搭建主体：左侧切换细轨 + 可拖动分栏（导航栏 / 页面区）。

        返回：
            无返回值。页面区容器挂在 self._host 上，页面统一 pack 进去。
        """
        body = tk.Frame(self)
        theme.paint(body, bg="bg")
        body.pack(fill=tk.BOTH, expand=True)
        self._body = body
        self._build_toggle_rail(body)
        self._split = Splitter(body, orient="horizontal", ratio=NAV_RATIO,
                               min_first=NAV_MIN, min_second=PAGE_MIN, live=False)
        self._split.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        self._build_nav(self._split.first)
        # 页面都 pack 进分栏右栏：导航收起时右栏自动占满整个窗口宽度。
        self._host = self._split.second

    def _build_toggle_rail(self, parent):
        """搭建左侧细轨，只放展开/收起导航的按钮。

        参数：
            parent: 主体容器。
        返回：
            无返回值。导航收起后细轨仍在，是重新展开导航的唯一入口。
        """
        rail = tk.Frame(parent, width=RAIL_WIDTH)
        theme.paint(rail, bg="nav_bg")
        rail.pack(side=tk.LEFT, fill=tk.Y)
        # 关掉尺寸传播，细轨才会保持 34 像素宽，而不是被按钮的字宽撑开。
        rail.pack_propagate(False)
        self._toggle_rail = rail
        button = tk.Button(rail, text="◀", command=self._toggle_sidebar, bd=0,
                           relief=tk.FLAT, highlightthickness=0, cursor="hand2",
                           font=RAIL_GLYPH_FONT)
        theme.paint(button, bg="nav_bg", fg="muted",
                    activebackground="nav_active", activeforeground="text")
        button.pack(fill=tk.X, pady=theme.SP_SM)
        self._toggle_btn = button

    def _build_nav(self, parent):
        """搭建导航栏：品牌区、分隔线、导航项，底部放配色切换。

        参数：
            parent: 分栏的左栏容器。
        返回：
            无返回值。配色按钮贴底，正好用掉导航栏下半部分的空白。
        """
        theme.paint(parent, bg="nav_bg")
        self._brand = BrandMark(parent)
        self._brand.pack(fill=tk.X, pady=(theme.SP_MD, theme.SP_SM))

        controls.separator(parent, "horizontal").pack(fill=tk.X, padx=theme.SP_MD,
                                                     pady=(0, theme.SP_SM))

        for key, label, _icon in NAV_ITEMS:
            button = NavButton(parent, label,
                               command=lambda item=key: self._show_page(item))
            button.pack(fill=tk.X, padx=theme.SP_SM, pady=1)
            self._nav_buttons[key] = button

        self._palette_button = PaletteButton(parent, self.apply_theme)
        self._palette_button.pack(side=tk.BOTTOM, fill=tk.X, padx=theme.SP_SM,
                                  pady=(0, theme.SP_SM))


def main():
    """启动图形界面并进入事件循环。

    返回：
        无返回值。窗口关闭后函数返回。
    """
    # 用 pythonw 启动时标准流是 None，写日志会抛异常；这里换成空设备。
    if sys.stdout is None:
        sys.stdout = open(os.devnull, "w", encoding="utf-8")
    if sys.stderr is None:
        sys.stderr = open(os.devnull, "w", encoding="utf-8")
    app = JoyToolApp()
    app.mainloop()


if __name__ == "__main__":
    main()
