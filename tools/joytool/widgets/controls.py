# -*- coding: utf-8 -*-
"""通用自绘控件：圆角按钮、小标签、状态点、卡片容器、分隔线、输入框。

这些控件的公开接口（构造参数、set_text/set_enabled/set_active/selected 等）
与改造前保持一致，只把内部实现从「Label 加 1 像素描边」换成「画布自绘圆角」，
所以调用方的代码不需要跟着改。

圆角底由 roundrect 模块绘制：装了 Pillow 就是抗锯齿的平滑弧线。
"""

import tkinter as tk
from tkinter import font as tkfont

import theme

from . import roundrect

ENTRY_PAD_X = 8          # 输入框文字与边框的水平间距（像素）
ENTRY_PAD_Y = 4          # 输入框文字与边框的垂直间距（像素）
BUTTON_MIN_H = 27        # 按钮最小高度（像素），保证有舒适的可点面积
CHIP_MIN_H = 24          # 小标签最小高度（像素）
BAR_W = 3                # 分组标题左侧主色竖条的宽度（像素）
# 自绘背景图元统一挂这个标签：重绘时只删带标签的背景，不碰画布上嵌入的其它控件。
BG_TAG = "bgplate"
PILL_DOT = 8             # 状态点直径（像素）

# 按钮外观表：每种风格给出常规、悬停、按下三种状态的背景、前景与描边角色。
# 取值 None 表示「用父容器的底色」，也就是看不出按钮底色，只有一个可点区域。
BUTTON_KINDS = {
    "primary": {
        "bg": ("accent", "accent_hover", "accent_press"),
        "fg": ("accent_fg", "accent_fg", "accent_fg"),
        "border": (None, None, None),
    },
    "ghost": {
        "bg": ("elevated", "border", "border_soft"),
        "fg": ("text", "text", "text"),
        "border": ("border", "border", "border_soft"),
    },
    "subtle": {
        # 常态前景用正文色而不是 muted：muted 和禁用态的 faint 太像，
        # 一排这样的按钮看着像全被禁用了，实际都能点。
        "bg": (None, "elevated", "elevated"),
        "fg": ("text", "text", "text"),
        "border": (None, None, None),
    },
    "danger": {
        "bg": ("danger_soft", "danger", "danger"),
        # 悬停/按下时底色换成实心 danger，文字必须跟着换成 on_danger：深色配色的
        # danger 是浅红，白字压上去只有 2.9:1，悬停瞬间字反而更糊。
        "fg": ("danger", "on_danger", "on_danger"),
        "border": ("danger_soft", "danger", "danger"),
    },
}

# 状态点名到语义色名的映射。
PILL_COLORS = {
    "idle": "faint",
    "ok": "ok",
    "warn": "warn",
    "danger": "danger",
    "info": "info",
}


def _font_tuple(font):
    """把字体描述统一成 tkfont.Font 实例。

    参数：
        font: 字体元组（如 theme.ui(theme.FS_SM)）或 tkfont.Font 实例。
    返回：
        tkfont.Font 实例，便于测量文字宽高。
    """
    if isinstance(font, tkfont.Font):
        return font
    return tkfont.Font(font=font)


def _parent_bg(widget, fallback="card"):
    """取父容器当前的底色，用作圆角外侧的填充色。

    参数：
        widget: 需要知道自己父容器底色的控件。
        fallback: 取不到时使用的语义色名。
    返回：
        形如 "#1c1c2a" 的颜色字符串。
    """
    parent = widget.master
    if parent is not None:
        try:
            return parent.cget("bg")
        except tk.TclError:
            pass
    return theme.get(fallback)


class FlatButton(tk.Canvas):
    """圆角扁平按钮，支持常规、悬停、按下、禁用四种外观。"""

    def __init__(self, parent, text, command=None, kind="ghost",
                 font=None, padx=11, pady=5, anchor="center"):
        """创建按钮。

        参数：
            parent: 父容器。
            text: 按钮文字。
            command: 点击回调，无参数。
            kind: 外观风格，见 BUTTON_KINDS。
            font: 字体，默认界面字号 FS_SM。
            padx: 文字左右内边距（像素）。
            pady: 文字上下内边距（像素）。
            anchor: 文字对齐方式，仅 center 与 w 有意义。
        返回：
            无返回值。
        """
        self._font = _font_tuple(font or theme.ui(theme.FS_SM))
        self._text = text
        self._padx = padx
        self._pady = pady
        self._anchor = anchor
        width, height = self._measure()
        # takefocus=1：画布控件默认不参与 Tab 焦点链，不显式打开的话键盘永远到不了按钮，
        # 等于把「只用键盘也能操作」这个能力弄丢。
        super().__init__(parent, width=width, height=height,
                         highlightthickness=0, bd=0, takefocus=1)
        self._kind = kind
        self._command = command
        self._enabled = True
        self._visual = "normal"     # 当前视觉状态：normal/hover/press
        self._draw()
        self.bind("<Enter>", self._on_enter)
        self.bind("<Leave>", self._on_leave)
        self.bind("<Button-1>", self._on_press)
        self.bind("<ButtonRelease-1>", self._on_release)
        self.bind("<Key-space>", self._on_key)
        self.bind("<Return>", self._on_key)

    def _on_key(self, _event):
        """键盘激活：回车或空格等同点击一次。

        参数：
            _event: 按键事件，未使用。
        返回：
            "break"，避免空格再被别的处理当成滚动。
        """
        if self._enabled and self._command is not None:
            self._command()
        return "break"

    def _measure(self):
        """按文字与内边距算出按钮尺寸。

        返回：
            (宽, 高) 像素二元组；高度不低于 BUTTON_MIN_H。
        """
        width = self._font.measure(self._text) + 2 * self._padx
        height = max(BUTTON_MIN_H, self._font.metrics("linespace") + 2 * self._pady)
        return width, height

    def on_theme(self):
        """主题切换后按当前状态重新取色。"""
        self._draw()

    def set_enabled(self, enabled):
        """启用或禁用按钮。

        参数：
            enabled: True 可点击，False 变灰且不响应点击。
        返回：
            无返回值。
        """
        self._enabled = bool(enabled)
        self._visual = "normal"
        self._draw()

    def set_text(self, text):
        """更新按钮文字，并按新文字重算宽度。

        参数：
            text: 新文字。
        返回：
            无返回值。
        """
        self._text = text
        width, height = self._measure()
        self.configure(width=width, height=height)
        self._draw()

    def _roles(self):
        """按当前状态取出要用的背景、前景与描边颜色。

        返回：
            (填充色, 文字色, 描边色, 光标名) 四元组。
        """
        # 禁用态统一走「无底色 + 弱文字」，和风格无关，避免灰按钮还带主色边框。
        if not self._enabled:
            return _parent_bg(self), theme.get("faint"), None, "arrow"
        table = BUTTON_KINDS.get(self._kind, BUTTON_KINDS["ghost"])
        index = {"normal": 0, "hover": 1, "press": 2}.get(self._visual, 0)
        bg_key = table["bg"][index]
        border_key = table["border"][index]
        fill = _parent_bg(self) if bg_key is None else theme.get(bg_key)
        border = None if border_key is None else theme.get(border_key)
        return fill, theme.get(table["fg"][index]), border, "hand2"

    def _draw(self):
        """重绘画布上的圆角底与文字。"""
        fill, foreground, border, cursor = self._roles()
        width = int(self.cget("width"))
        height = int(self.cget("height"))
        self.delete("all")
        # 直接调 Canvas.configure：子类（如 serial_page.UiButton）会覆盖 configure
        # 来兼容旧代码的样式参数，走 self.configure 会把这里的底色一并丢掉。
        tk.Canvas.configure(self, bg=_parent_bg(self), cursor=cursor)
        roundrect.draw(self, 0, 0, width, height, theme.RADIUS_MD, fill,
                       outline=border, outline_width=1)
        anchor = "w" if self._anchor == "w" else "center"
        x = self._padx if anchor == "w" else width / 2
        self.create_text(x, height / 2, text=self._text, font=self._font,
                         fill=foreground, anchor=anchor)

    def _on_enter(self, _event):
        """鼠标进入：进入悬停态。

        参数：
            _event: 进入事件，未使用。
        返回：
            无返回值。
        """
        if self._enabled:
            self._visual = "hover"
            self._draw()

    def _on_leave(self, _event):
        """鼠标离开：回到常规态。

        参数：
            _event: 离开事件，未使用。
        返回：
            无返回值。
        """
        if self._enabled:
            self._visual = "normal"
            self._draw()

    def _on_press(self, _event):
        """按下：进入按下态。

        参数：
            _event: 按下事件，未使用。
        返回：
            无返回值。
        """
        if self._enabled:
            self._visual = "press"
            self._draw()

    def _on_release(self, _event):
        """抬起：恢复悬停态并触发回调。

        参数：
            _event: 抬起事件，未使用。
        返回：
            无返回值。
        """
        if not self._enabled:
            return
        self._visual = "hover"
        self._draw()
        if self._command is not None:
            self._command()


class Chip(tk.Canvas):
    """可切换的圆角小标签，用于等级过滤和单选分组。"""

    def __init__(self, parent, text, command=None, level=None, font=None):
        """创建小标签。

        参数：
            parent: 父容器。
            text: 标签文字。
            command: 点击回调，无参数。
            level: 日志等级码；给出时激活态用该等级的颜色做前景色。
            font: 字体，默认界面字号 FS_SM。
        返回：
            无返回值。
        """
        self._font = _font_tuple(font or theme.ui(theme.FS_SM))
        self._text = text
        width = self._font.measure(text) + 2 * 9
        height = max(CHIP_MIN_H, self._font.metrics("linespace") + 2 * 3)
        # takefocus=1：小标签也是可点控件，键盘要能 Tab 到（否则等级过滤/开关只能鼠标点）。
        super().__init__(parent, width=width, height=height,
                         highlightthickness=0, bd=0, takefocus=1)
        self._command = command
        self._level = level
        self._active = False
        self._hover = False          # 鼠标是否停在标签上
        self._draw()
        self.bind("<Button-1>", self._on_click)
        self.bind("<Enter>", self._on_enter)
        self.bind("<Leave>", self._on_leave)
        self.bind("<Key-space>", self._on_key)
        self.bind("<Return>", self._on_key)

    def _on_key(self, _event):
        """键盘激活：回车或空格等同点击一次。

        参数：
            _event: 按键事件，未使用。
        返回：
            "break"，避免空格再被别的处理当成滚动。
        """
        if self._command is not None:
            self._command()
        return "break"

    def on_theme(self):
        """主题切换后重新取色。"""
        self._draw()

    def is_active(self):
        """当前是否为激活态。"""
        return self._active

    def set_active(self, active):
        """设置激活态。

        参数：
            active: True 显示为选中样式。
        返回：
            无返回值。
        """
        self._active = bool(active)
        self._draw()

    def set_command(self, command):
        """更换点击回调。

        参数：
            command: 新的回调，无参数。
        返回：
            无返回值。
        """
        self._command = command

    def _draw(self):
        """按激活态与悬停态重绘圆角底与文字。"""
        base = _parent_bg(self)
        width = int(self.cget("width"))
        height = int(self.cget("height"))
        # 激活态：等级色文字配淡色底；未激活：弱文字配输入框底色。
        if self._active:
            # 用 accent_text 而不是 accent：深色配色的 accent 当字压在 accent_soft 上
            # 只有 1.9:1，选中了也看不出。
            foreground = theme.level_color(self._level) if self._level else theme.get("accent_text")
            fill = theme.get("accent_soft")
            border = None
        elif self._hover:
            foreground = theme.get("text")
            fill = theme.get("elevated")
            border = theme.get("border")
        else:
            foreground = theme.get("faint")
            fill = base
            border = theme.get("border_soft")
        self.delete("all")
        self.configure(bg=base, cursor="hand2")
        roundrect.draw(self, 0, 0, width, height, theme.RADIUS_SM, fill,
                       outline=border, outline_width=1)
        self.create_text(width / 2, height / 2, text=self._text, font=self._font,
                         fill=foreground)

    def _on_click(self, _event):
        """点击：交给外层分组决定切换后的状态。

        参数：
            _event: 点击事件，未使用。
        返回：
            无返回值。
        """
        if self._command is not None:
            self._command()

    def _on_enter(self, _event):
        """鼠标进入：未激活时提亮，让标签看起来可点。

        参数：
            _event: 进入事件，未使用。
        返回：
            无返回值。
        """
        self._hover = True
        self._draw()

    def _on_leave(self, _event):
        """鼠标离开：取消悬停提亮。

        参数：
            _event: 离开事件，未使用。
        返回：
            无返回值。
        """
        self._hover = False
        self._draw()


class ChipGroup(tk.Frame):
    """一组小标签，支持单选或多选。"""

    def __init__(self, parent, options, multiple=True, on_change=None,
                 level_colors=False, gap=theme.SP_XS, active=()):
        """创建分组。

        参数：
            parent: 父容器。
            options: 选项列表，每项是 (键, 显示文字)。
            multiple: True 可多选（再次点击取消），False 单选。
            on_change: 选中集合变化后的回调，参数是当前选中的键集合。
            level_colors: True 时把选项键当日志等级码取激活态颜色。
            gap: 标签之间的水平间距（像素）。
            active: 初始选中的键集合。
        返回：
            无返回值。
        """
        super().__init__(parent)
        theme.paint(self, bg="card")
        self._bg_key = "card"
        self._multiple = multiple
        self._on_change = on_change
        self._chips = {}
        for index, (key, label) in enumerate(options):
            chip = Chip(self, label, command=lambda item=key: self._on_click(item),
                        level=key if level_colors else None)
            chip.pack(side=tk.LEFT, padx=(0 if index == 0 else gap, 0))
            self._chips[key] = chip
        self.set_selected(active, notify=False)

    def on_theme(self):
        """主题切换后刷新底板颜色。"""
        theme.paint(self, bg=self._bg_key)

    def set_background(self, key):
        """设置分组底板颜色角色，例如放进卡片里时用卡片色。

        参数：
            key: 语义色名。
        返回：
            无返回值。
        """
        self._bg_key = key
        self.on_theme()

    def selected(self):
        """当前选中的键集合（副本）。"""
        return {key for key, chip in self._chips.items() if chip.is_active()}

    def chips(self):
        """键到标签控件的映射（副本），供调用方挂悬停提示等外用。

        返回：
            {键: Chip} 字典副本。直接给内部字典会让调用方改坏分组状态。
        """
        return dict(self._chips)

    def set_selected(self, keys, notify=True):
        """设置选中项。

        参数：
            keys: 需要选中的键集合。
            notify: 是否触发 on_change 回调。
        返回：
            无返回值。
        """
        wanted = set(keys)
        for key, chip in self._chips.items():
            chip.set_active(key in wanted)
        if notify and self._on_change is not None:
            self._on_change(self.selected())

    def _on_click(self, key):
        """点击某个标签时切换选中状态。

        参数：
            key: 被点击标签的键。
        返回：
            无返回值。
        """
        chip = self._chips[key]
        if self._multiple:
            chip.set_active(not chip.is_active())
        elif not chip.is_active():
            for other in self._chips.values():
                other.set_active(False)
            chip.set_active(True)
        if self._on_change is not None:
            self._on_change(self.selected())


class StatusPill(tk.Canvas):
    """圆点加文字的状态标签，例如串口连接状态。"""

    def __init__(self, parent, text="", state="idle", bg="card"):
        """创建状态标签。

        参数：
            parent: 父容器。
            text: 初始文字。
            state: 初始状态，见 PILL_COLORS。
            bg: 底板颜色角色；None 表示跟随父容器底色。
        返回：
            无返回值。
        """
        self._bg_key = bg
        self._font = _font_tuple(theme.ui(theme.FS_SM))
        self._state = state
        self._text = text
        width, height = self._measure()
        super().__init__(parent, width=width, height=height,
                         highlightthickness=0, bd=0, takefocus=0)
        self._draw()

    def _measure(self):
        """按圆点与文字算出标签尺寸。

        返回：
            (宽, 高) 像素二元组。
        """
        width = PILL_DOT + theme.SP_XS + self._font.measure(self._text)
        height = max(PILL_DOT + 2, self._font.metrics("linespace"))
        return width, height

    def on_theme(self):
        """按当前状态刷新圆点与文字颜色。"""
        self._draw()

    def set(self, text, state):
        """更新文字和状态色。

        参数：
            text: 新文字。
            state: 新状态，见 PILL_COLORS。
        返回：
            无返回值。
        """
        self._state = state
        self._text = text
        width, height = self._measure()
        self.configure(width=width, height=height)
        self._draw()

    def _draw(self):
        """重绘圆点与文字。"""
        base = _parent_bg(self) if self._bg_key is None else theme.get(self._bg_key)
        width = int(self.cget("width"))
        height = int(self.cget("height"))
        self.delete("all")
        self.configure(bg=base)
        middle = height / 2
        self.create_oval(0, middle - PILL_DOT / 2, PILL_DOT, middle + PILL_DOT / 2,
                         fill=theme.get(PILL_COLORS.get(self._state, "faint")),
                         width=0)
        self.create_text(PILL_DOT + theme.SP_XS, middle, text=self._text,
                         font=self._font, fill=theme.get("muted"), anchor="w")


class Card(tk.Frame):
    """圆角卡片容器。

    圆角底画在一个 place 到底层的画布上，卡片内容仍然直接 pack 进来，
    所以调用方的写法（`header = tk.Frame(card); header.pack(...)`）不需要改。

    视觉上做了三层处理，让卡片从背景里「浮」起来而不是平贴在上面：
    顶部一道比底色更亮的内高光、四周一圈描边、底部一道更深的落影线。
    """

    def __init__(self, parent, bg="card", border="border_soft", radius=theme.RADIUS_LG):
        """创建卡片。

        参数：
            parent: 父容器。
            bg: 卡片底色语义名。
            border: 描边语义名；None 表示不描边。
            radius: 圆角半径（像素）。
        返回：
            无返回值。
        """
        super().__init__(parent)
        self._bg_key = bg
        self._border_key = border
        self._radius = radius
        # 先建底图画布并压到底层；之后创建的子控件都排在它上面。
        self._plate = tk.Canvas(self, highlightthickness=0, bd=0, takefocus=0)
        self._plate.place(x=0, y=0, relwidth=1, relheight=1)
        # Canvas.lower 是「把图元压到下层」，不是控件层级操作；这里要用 Tk 的窗口命令
        # 把底图画布放到同级控件的最下面，后面 pack 进来的内容才会盖在它上面。
        self._plate.tk.call("lower", self._plate._w)
        self._plate.bind("<Configure>", lambda _event: self._draw_plate())
        theme.paint(self, bg=bg)
        self._draw_plate()

    def on_theme(self):
        """主题切换后重画圆角底。"""
        theme.paint(self, bg=self._bg_key)
        self._draw_plate()

    def _draw_plate(self):
        """按当前尺寸重画圆角底、内高光与落影。

        返回：
            无返回值。三样都画在同一张底板画布上，顺序是「底 → 高光 → 落影」。
        """
        width = self._plate.winfo_width()
        height = self._plate.winfo_height()
        if width <= 1 or height <= 1:
            return
        self._plate.delete("all")
        self._plate.configure(bg=_parent_bg(self, self._bg_key))
        border = None if self._border_key is None else theme.get(self._border_key)
        roundrect.draw(self._plate, 0, 0, width, height, self._radius,
                       theme.get(self._bg_key), outline=border, outline_width=1)
        # 顶部内高光：贴着上边缘的一道亮线，两端各留出圆角，做出受光面。
        inset = self._radius
        if width > 2 * inset + 8 and height > 24:
            self._plate.create_line(inset, 1.5, width - inset, 1.5,
                                    fill=theme.get("elevated"), width=1)
        # 底部落影：贴着下边缘的一道深线，让卡片下沿和背景分开。
        if self._border_key is not None and width > 2 * inset + 8 and height > 24:
            self._plate.create_line(inset, height - 1.5, width - inset, height - 1.5,
                                    fill=theme.get("shadow"), width=1)


def separator(parent, orient="horizontal"):
    """创建 1 像素分隔线。

    参数：
        parent: 父容器。
        orient: "horizontal" 横线，"vertical" 竖线。
    返回：
        已上色的 Frame，调用方自行 pack 到目标位置。
    """
    if orient == "vertical":
        line = tk.Frame(parent, width=1)
    else:
        line = tk.Frame(parent, height=1)
    theme.paint(line, bg="border_soft")
    return line


class RoundEntry(tk.Frame):
    """圆角单行输入框。

    外观是一个 Frame（圆角底画在内部画布上），真正的输入仍然是 tk.Entry：
    对外的 configure/bind/get/icursor 等调用会被转发给内部的 Entry，
    所以调用方拿到的对象用起来和普通 Entry 一样。
    """

    def __init__(self, parent, textvariable=None, width=12, font=None):
        """创建输入框。

        参数：
            parent: 父容器。
            textvariable: 绑定的 StringVar；None 表示不绑定。
            width: 宽度（字符数）。
            font: 字体，默认界面字号 FS_BASE。
        返回：
            无返回值。
        """
        super().__init__(parent, highlightthickness=0, bd=0)
        self._focused = False        # 内部输入框是否获得焦点，用来画聚焦描边
        self._canvas = tk.Canvas(self, highlightthickness=0, bd=0, takefocus=0)
        self._canvas.pack(fill=tk.BOTH, expand=True)
        # 输入框的父控件必须是画布，不能是外层 Frame：create_window 只负责显示，
        # 改变不了控件层级。父控件若写成 Frame，输入框在层级上就成了画布的兄弟，
        # 而画布铺满整个区域，鼠标落点会被画布抢走，表现为输入框点不进去、打不了字。
        self._entry = tk.Entry(self._canvas, textvariable=textvariable, width=width,
                               font=font or theme.ui(theme.FS_BASE), bd=0,
                               relief=tk.FLAT, highlightthickness=0)
        self._window = self._canvas.create_window(ENTRY_PAD_X, ENTRY_PAD_Y,
                                                  window=self._entry, anchor="nw")
        self._canvas.configure(width=self._entry.winfo_reqwidth() + 2 * ENTRY_PAD_X,
                               height=self._entry.winfo_reqheight() + 2 * ENTRY_PAD_Y)
        self._canvas.bind("<Configure>", self._on_configure)
        self._entry.bind("<FocusIn>", self._on_focus_in)
        self._entry.bind("<FocusOut>", self._on_focus_out)
        self._apply_entry_colors()
        self._draw()

    # -------------------------------------------------------------- 对外转发
    def configure(self, **options):
        """转发 configure 给内部的 Entry，其余选项交给 Frame 自己处理。

        参数：
            **options: Tk 控件选项；bg/fg/highlightbackground/readonlybackground
                       等外观选项转给内部 Entry，别的转给 Frame。
        返回：
            无返回值。
        """
        entry_options = {}
        frame_options = {}
        for key, value in options.items():
            if key in ("bg", "fg", "highlightbackground", "highlightcolor",
                       "readonlybackground", "insertbackground", "state",
                       "selectbackground", "selectforeground", "font", "width",
                       "textvariable", "justify"):
                entry_options[key] = value
            else:
                frame_options[key] = value
        if entry_options:
            self._entry.configure(**entry_options)
        if frame_options:
            super().configure(**frame_options)
        self._draw()

    config = configure

    def bind(self, sequence=None, func=None, add=None):
        """把事件绑定转给内部的 Entry。

        参数：
            sequence: 事件描述串。
            func: 回调。
            add: 是否追加绑定。
        返回：
            内部 Entry 的绑定 id。
        """
        return self._entry.bind(sequence, func, add)

    def __getattr__(self, name):
        """把未定义的属性访问转发给内部 Entry。

        参数：
            name: 属性名。
        返回：
            内部 Entry 上同名属性的值。
        """
        # __init__ 还没建好 _entry 时不能转发，否则会无限递归。
        entry = self.__dict__.get("_entry")
        if entry is None:
            raise AttributeError(name)
        return getattr(entry, name)

    def on_theme(self):
        """主题切换后重绘圆角底并重新取色。"""
        self._apply_entry_colors()
        self._draw()

    # -------------------------------------------------------------- 内部实现
    def _apply_entry_colors(self):
        """按当前配色给内部输入框上色。

        返回：
            无返回值。只读态单独给 readonlybackground：Tk 在只读时用的是这个选项，
            不设的话会退回系统默认的白底，深色配色下就是一块刺眼的白斑。
        @note 必须先给外层 Frame 上底色、再设输入框颜色：theme.paint 会走本类的
              configure 转发，把 bg 透给内部输入框。顺序反了的话，输入框刚设好的
              elevated 底色会被外层卡片色覆盖，输入框和卡片糊成一片看不出边界。
        """
        theme.paint(self, bg=_parent_bg(self))
        self._entry.configure(bg=theme.get("elevated"), fg=theme.get("text"),
                              highlightthickness=0, relief=tk.FLAT,
                              insertbackground=theme.get("text"),
                              readonlybackground=theme.get("elevated"),
                              selectbackground=theme.get("accent"),
                              selectforeground=theme.get("accent_fg"))

    def _on_configure(self, event):
        """画布尺寸变化时把内部输入框拉满，并按新尺寸重画背景。

        参数：
            event: Configure 事件，提供新尺寸。
        返回：
            无返回值。
        """
        self._canvas.itemconfigure(self._window,
                                   width=max(1, event.width - 2 * ENTRY_PAD_X),
                                   height=max(1, event.height - 2 * ENTRY_PAD_Y))
        self._draw(size=(event.width, event.height))

    def _draw(self, size=None):
        """重画圆角底与描边。

        参数：
            size: (宽, 高) 二元组，指定时直接采用；None 表示按画布当前尺寸取。
        返回：
            无返回值。只删自己画的背景图元，不能用 delete("all")：内部的输入框是用
            create_window 嵌在画布上的，delete("all") 会连它一起删掉，输入框就再也
            点不到、也看不见了（表现为输入框整体失效）。
        @note 尺寸必须取实际宽度，不能用 winfo_reqwidth()（请求宽度）。输入框被
              fill=tk.X + expand 拉伸时，实际宽度远大于按 width 字符数算出的请求宽度，
              用请求宽度画就会只画到一半，右侧留空、焦点框也断在中间。
        """
        if size is not None:
            width, height = size
        else:
            width = self._canvas.winfo_width()
            height = self._canvas.winfo_height()
            # 控件还没上屏时实际尺寸是 1，此时退回请求尺寸，避免画出 1x1 的碎片。
            if width <= 1 or height <= 1:
                width = self._canvas.winfo_reqwidth()
                height = self._canvas.winfo_reqheight()
        if width <= 1 or height <= 1:
            return
        self._canvas.delete(BG_TAG)
        self._canvas.configure(bg=_parent_bg(self))
        border = theme.get("accent") if self._focused else theme.get("border")
        roundrect.draw(self._canvas, 0, 0, width, height, theme.RADIUS_MD,
                       theme.get("elevated"), outline=border, outline_width=1,
                       tags=(BG_TAG,))
        # 背景后画也要压在输入框下面，否则圆角底会盖住文字。
        self._canvas.tag_lower(BG_TAG, self._window)

    def _on_configure(self, event):
        """画布尺寸变化时把内部输入框拉满。

        参数：
            event: Configure 事件，提供新尺寸。
        返回：
            无返回值。
        """
        self._canvas.itemconfigure(self._window,
                                   width=max(1, event.width - 2 * ENTRY_PAD_X),
                                   height=max(1, event.height - 2 * ENTRY_PAD_Y))
        self._draw()

    def _on_focus_in(self, _event):
        """获得焦点：描边换成主色，形成可见的焦点环。

        参数：
            _event: 焦点事件，未使用。
        返回：
            无返回值。
        """
        self._focused = True
        self._draw()

    def _on_focus_out(self, _event):
        """失去焦点：描边恢复常规色。

        参数：
            _event: 焦点事件，未使用。
        返回：
            无返回值。
        """
        self._focused = False
        self._draw()


def entry(parent, textvariable=None, width=12, font=None):
    """创建统一样式的圆角单行输入框。

    参数：
        parent: 父容器。
        textvariable: 绑定的 StringVar；None 表示不绑定。
        width: 宽度（字符数）。
        font: 字体，默认界面字号 FS_BASE。
    返回：
        已上色的 RoundEntry，用法与 tk.Entry 一致。
    """
    return RoundEntry(parent, textvariable=textvariable, width=width, font=font)


class SectionTitle(tk.Frame):
    """分组标题：左侧一条主色竖条加标题文字，下方一道细线收口。

    原来只是一行灰色小字，和下面的字段混在一起分不出层级。
    加了竖条与收口线之后，一眼能看出设置面板分了几段。
    """

    def __init__(self, parent, text, bg="card"):
        """创建分组标题。

        参数：
            parent: 父容器。
            text: 标题文字。
            bg: 底板颜色角色。
        返回：
            无返回值。
        """
        super().__init__(parent)
        self._bg_key = bg
        self._label = tk.Label(self, text=text, font=theme.ui(theme.FS_SM, bold=True),
                               anchor="w", bd=0)
        # 竖条高度跟着标题文字的实际高度走，不能用 fill=tk.Y：
        # 标题这一行在滚动容器里高度是弹性的，竖条会被撑成一整屏。
        self._bar_h = self._label.winfo_reqheight() - 4
        self._bar = tk.Canvas(self, width=BAR_W, height=self._bar_h,
                              highlightthickness=0, bd=0, takefocus=0)
        self._bar.pack(side=tk.LEFT, pady=2)
        self._label.pack(side=tk.LEFT, padx=(theme.SP_SM, 0))
        theme.paint(self, bg=bg)
        theme.paint(self._label, bg=bg, fg="text")
        self._bar.bind("<Configure>", lambda _event: self._draw_bar())
        self._draw_bar()

    def on_theme(self):
        """按当前配色重绘竖条。

        返回：
            无返回值。
        """
        theme.paint(self, bg=self._bg_key)
        theme.paint(self._label, bg=self._bg_key, fg="text")
        self._draw_bar()

    def _draw_bar(self):
        """画左侧的主色圆角竖条。

        返回：
            无返回值。高度固定，不随容器拉伸。
        """
        width = self._bar.winfo_reqwidth()
        height = self._bar_h
        if width <= 1 or height <= 1:
            return
        self._bar.delete("all")
        self._bar.configure(bg=theme.get(self._bg_key))
        roundrect.draw(self._bar, 0, 0, width, height, width / 2, theme.get("accent"))


def section_title(parent, text, bg="card"):
    """创建分组小标题。

    参数：
        parent: 父容器。
        text: 标题文字。
        bg: 底板颜色角色。
    返回：
        SectionTitle 控件，调用方自行 pack。
    """
    return SectionTitle(parent, text, bg)


def toggle_chip(parent, text, active, on_change):
    """创建开关式小标签：点击在开与关之间切换。

    参数：
        parent: 父容器。
        text: 标签文字。
        active: 初始是否打开。
        on_change: 状态变化后的回调，参数是新的布尔状态。
    返回：
        创建好的 Chip，调用方可以自行 pack。
    """
    state = {"value": bool(active)}
    chip = Chip(parent, text)
    chip.set_active(state["value"])

    def _on_click():
        """在开与关之间翻转，并把新状态交给回调。"""
        state["value"] = not state["value"]
        chip.set_active(state["value"])
        on_change(state["value"])

    chip.set_command(_on_click)
    return chip
