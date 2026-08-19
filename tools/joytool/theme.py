# -*- coding: utf-8 -*-
"""
JOYTOOL 主题系统 —— 全新现代配色 (深色默认 + 浅色可选)。

设计语言参考 Linear / Vercel / ttkbootstrap 的克制配色:
  - 单一主色 (靛蓝 accent) + 语义色 (绿/琥珀/红) + 中性灰阶 5 层。
  - 页面底 / 面板 / 卡片 / 悬浮 / 边框 逐层抬升, 用边框而非阴影分层。
  - 侧边栏深于内容区, 激活项用 accent 指示条。

用法:
  theme.apply_style(root)   # 构建 ttk style (切换主题后需重调)
  theme.colors()            # 当前主题颜色 dict
  theme.get("accent")       # 取单个 token
  theme.level_color("I")    # 日志等级颜色
  theme.set("dark"|"light") # 切换当前主题 (调用方负责 apply_style + 刷新自绘控件)
"""

import ctypes
import sys
import tkinter as tk
from tkinter import ttk

FONT_UI = "Microsoft YaHei UI"
FONT_MONO = "Consolas"

# 字体层级 (≤2 family: UI 无衬线 + 日志等宽)
F = {
    "label":  (FONT_UI, 9),
    "label_b": (FONT_UI, 9, "bold"),
    "body":   (FONT_UI, 10),
    "body_b": (FONT_UI, 10, "bold"),
    "nav":    (FONT_UI, 11),
    "nav_b":  (FONT_UI, 11, "bold"),
    "title":  (FONT_UI, 15, "bold"),
    "big":    (FONT_UI, 18, "bold"),
    "huge":   (FONT_UI, 26, "bold"),
    "mono":   (FONT_MONO, 10),
    "mono_b": (FONT_MONO, 10, "bold"),
    "mono_sm": (FONT_MONO, 9),
}

# 日志等级 (显示字母 -> 语义)
LEVELS = ["V", "D", "I", "W", "E", "RAW"]
LEVEL_LABEL = {
    "V": "VERBOSE", "D": "DEBUG", "I": "INFO",
    "W": "WARN", "E": "ERROR", "RAW": "RAW",
}

THEMES = {
    "dark": {
        "label": "深色",
        # 中性灰阶 (5 层抬升)
        "bg":       "#0d1016",   # 内容区页面底
        "panel":    "#12161f",   # 侧边栏
        "card":     "#161b26",   # 卡片 / 工具区
        "elevated": "#1b2130",   # 输入框 / 悬浮
        "border":   "#252c3b",   # 边框
        "text":     "#e7ecf5",   # 主文字
        "muted":    "#8b96a8",   # 次要文字
        "faint":    "#5a6474",   # 更弱
        # 主色 + 语义色
        "accent":      "#4d7cfe",
        "accent_hover": "#6b92ff",
        "accent_fg":   "#ffffff",
        "accent_soft": "#22315a",
        "ok":          "#31c48d",
        "ok_soft":     "#143a30",
        "warn":        "#f0b53d",
        "warn_soft":   "#423418",
        "danger":      "#f25f5c",
        "danger_soft": "#431f24",
        "info":        "#5ab0ff",
        "on_accent":   "#0d1016",
        "select":      "#253147",
        "status_bg":   "#12161f",
        "nav_active_bg": "#1a2130",
        "nav_active_bar": "#4d7cfe",
    },
    "light": {
        "label": "浅色",
        "bg":       "#f4f5f8",
        "panel":    "#ffffff",
        "card":     "#ffffff",
        "elevated": "#ffffff",
        "border":   "#dde1e8",
        "text":     "#1b2230",
        "muted":    "#6b7484",
        "faint":    "#9aa3b2",
        "accent":      "#3b6ef6",
        "accent_hover": "#5b87ff",
        "accent_fg":   "#ffffff",
        "accent_soft": "#e3ebfe",
        "ok":          "#179e6f",
        "ok_soft":     "#dff3ea",
        "warn":        "#b9791a",
        "warn_soft":   "#f8ecd7",
        "danger":      "#d64541",
        "danger_soft": "#fbe4e3",
        "info":        "#2f7fd0",
        "on_accent":   "#ffffff",
        "select":      "#dbe7fd",
        "status_bg":   "#ffffff",
        "nav_active_bg": "#e9edf6",
        "nav_active_bar": "#3b6ef6",
    },
}

_current = "dark"


def set(name):
    """切换当前主题 (调用方负责 apply_style + 刷新自绘控件)。"""
    global _current
    if name in THEMES:
        _current = name


def colors():
    return THEMES[_current]


def get(key, fallback=None):
    return THEMES[_current].get(key, fallback)


def level_colors():
    """日志等级颜色 (深底亮字 / 浅底深字)。"""
    if _current == "dark":
        return {
            "V": "#8b96a8", "D": "#5ab0ff", "I": "#31c48d",
            "W": "#f0b53d", "E": "#f25f5c", "RAW": "#e7ecf5",
        }
    return {
        "V": "#8b96a8", "D": "#2f7fd0", "I": "#179e6f",
        "W": "#b9791a", "E": "#d64541", "RAW": "#1b2230",
    }


def mon_color():
    return "#c4a6ff" if _current == "dark" else "#7c5cd6"


def level_color(lv):
    c = level_colors()
    return c.get(lv, c.get("RAW"))


def apply_window_chrome(root):
    """让 Windows 原生标题栏跟随当前深浅主题，失败时保留系统样式。"""
    if sys.platform != "win32":
        return
    try:
        root.update_idletasks()
        get_parent = ctypes.windll.user32.GetParent
        get_parent.argtypes = (ctypes.c_void_p,)
        get_parent.restype = ctypes.c_void_p
        hwnd = get_parent(root.winfo_id()) or root.winfo_id()
        enabled = ctypes.c_int(1 if _current == "dark" else 0)
        dwm = ctypes.windll.dwmapi.DwmSetWindowAttribute
        dwm.argtypes = (ctypes.c_void_p, ctypes.c_uint,
                        ctypes.c_void_p, ctypes.c_uint)
        dwm.restype = ctypes.c_long
        for attribute in (20, 19):
            result = dwm(hwnd, attribute, ctypes.byref(enabled),
                         ctypes.sizeof(enabled))
            if result == 0:
                break
    except (AttributeError, OSError, tk.TclError):
        pass


# ---------------------------------------------------------------------------
# ttk style
# ---------------------------------------------------------------------------
def apply_style(root):
    """构建 ttk style (clam 为基础, 全部 token 化)。切换主题后重调即可全局生效。"""
    c = colors()
    s = ttk.Style(root)
    try:
        s.theme_use("clam")
    except Exception:
        pass

    s.configure(".", font=F["body"], background=c["bg"],
                foreground=c["text"], bordercolor=c["border"],
                darkcolor=c["bg"], lightcolor=c["bg"], troughcolor=c["card"])
    s.configure("TFrame", background=c["bg"])
    s.configure("TLabel", background=c["bg"], foreground=c["text"])
    s.configure("Card.TFrame", background=c["card"])
    s.configure("Panel.TFrame", background=c["panel"])

    # 输入框 / 下拉
    s.configure("TEntry", fieldbackground=c["elevated"], foreground=c["text"],
                insertcolor=c["text"], bordercolor=c["border"],
                lightcolor=c["border"], darkcolor=c["border"], padding=(6, 4))
    s.map("TEntry", bordercolor=[("focus", c["accent"])], lightcolor=[("focus", c["accent"])])
    s.configure("TCombobox", fieldbackground=c["elevated"], foreground=c["text"],
                background=c["card"], arrowcolor=c["muted"], bordercolor=c["border"],
                lightcolor=c["border"], darkcolor=c["border"], padding=(6, 4))
    s.map("TCombobox",
          fieldbackground=[("readonly", c["elevated"])],
          selectbackground=[("readonly", c["elevated"])],
          selectforeground=[("readonly", c["text"])],
          bordercolor=[("focus", c["accent"])], lightcolor=[("focus", c["accent"])])

    # 按钮 (通用)
    s.configure("TButton", background=c["card"], foreground=c["text"],
                bordercolor=c["border"], lightcolor=c["card"], darkcolor=c["card"],
                padding=(12, 6), focusthickness=0, focuscolor=c["card"])
    s.map("TButton",
          background=[("active", c["elevated"]), ("pressed", c["elevated"]),
                      ("disabled", c["card"])],
          foreground=[("disabled", c["faint"])],
          bordercolor=[("active", c["accent"])])
    # 主操作 (accent)
    s.configure("Accent.TButton", background=c["accent"], foreground=c["accent_fg"],
                bordercolor=c["accent"], lightcolor=c["accent"], darkcolor=c["accent"],
                padding=(14, 6), font=F["body_b"])
    s.map("Accent.TButton",
          background=[("active", c["accent_hover"]), ("pressed", c["accent_hover"]),
                      ("disabled", c["accent_soft"])],
          foreground=[("disabled", c["muted"])])
    s.configure("Danger.TButton", background=c["danger"], foreground="#ffffff",
                bordercolor=c["danger"], lightcolor=c["danger"], darkcolor=c["danger"],
                padding=(12, 6))
    s.map("Danger.TButton",
          background=[("active", "#ff7a77"), ("disabled", c["danger_soft"])],
          foreground=[("disabled", c["muted"])])
    s.configure("Ghost.TButton", background=c["card"], foreground=c["muted"],
                bordercolor=c["border"], lightcolor=c["card"], darkcolor=c["card"],
                padding=(12, 6))

    # 复选框 / 单选
    s.configure("TCheckbutton", background=c["bg"], foreground=c["text"],
                focuscolor=c["bg"])
    s.map("TCheckbutton",
          background=[("active", c["bg"])],
          indicatorcolor=[("selected", c["accent"]), ("!selected", c["elevated"])])

    # 分隔线
    s.configure("TSeparator", background=c["border"])

    # 滚动条
    s.configure("Vertical.TScrollbar", background=c["elevated"], troughcolor=c["card"],
                bordercolor=c["card"], arrowcolor=c["muted"], relief="flat")
    s.map("Vertical.TScrollbar", background=[("active", c["border"])])
    s.configure("Horizontal.TScrollbar", background=c["elevated"], troughcolor=c["card"],
                bordercolor=c["card"], arrowcolor=c["muted"], relief="flat")
    s.map("Horizontal.TScrollbar", background=[("active", c["border"])])
    # 日志区使用更亮的滑块，避免在深色终端背景中难以定位。
    s.configure("Log.Vertical.TScrollbar", background=c["faint"], troughcolor=c["bg"],
                bordercolor=c["bg"], arrowcolor=c["muted"], relief="flat")
    s.map("Log.Vertical.TScrollbar",
          background=[("pressed", c["accent"]), ("active", c["muted"])])

    # 表格
    s.configure("Treeview", background=c["card"], fieldbackground=c["card"],
                foreground=c["text"], bordercolor=c["border"],
                lightcolor=c["card"], darkcolor=c["card"], rowheight=26)
    s.map("Treeview",
          background=[("selected", c["select"])],
          foreground=[("selected", c["text"])])
    s.configure("Treeview.Heading", background=c["elevated"], foreground=c["muted"],
                bordercolor=c["border"], relief="flat", font=F["label_b"], padding=(6, 5))
    s.map("Treeview.Heading", background=[("active", c["border"])])

    # Notebook (JOYINSIDE 日志两栏)
    s.configure("TNotebook", background=c["bg"], bordercolor=c["border"],
                tabmargins=(4, 4, 4, 0))
    s.configure("TNotebook.Tab", background=c["card"], foreground=c["muted"],
                bordercolor=c["card"], padding=(14, 6), font=F["body"])
    s.map("TNotebook.Tab",
          background=[("selected", c["card"])],
          foreground=[("selected", c["accent"])],
          bordercolor=[("selected", c["accent"])])

    # 分组框
    s.configure("TLabelframe", background=c["card"], bordercolor=c["border"],
                relief="solid")
    s.configure("TLabelframe.Label", background=c["card"], foreground=c["muted"],
                font=F["label_b"])

    # 分栏
    s.configure("TPanedwindow", background=c["bg"])
    s.configure("Sash", sashthickness=6, background=c["border"])
