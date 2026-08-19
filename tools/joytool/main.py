# -*- coding: utf-8 -*-
"""
JOYTOOL —— 串口助手 + JOYINSIDE 连云模拟器 二合一工具。

主窗口: 左侧边栏导航 (串口助手 / JOYINSIDE) + 右侧内容区 + 底部状态栏。
现代深色主题 (默认) / 浅色主题可切换。
"""

import os
import sys
import tkinter as tk
from tkinter import ttk

import theme
from serial_page import SerialPage
from cloud_page import CloudPage

NAV_ITEMS = [
    ("serial", "串口助手", "⇄"),
    ("cloud", "JOYINSIDE", "☁"),
]


class JoyToolApp(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title("JOYTOOL · 设备调试中心")
        self._center_window(1420, 880)
        self.minsize(1100, 700)
        try:
            self.iconbitmap(self._res("app.ico"))
        except Exception:
            pass
        theme.apply_style(self)
        self.after_idle(lambda: theme.apply_window_chrome(self))

        self._current_page = None
        self._nav_btns = {}
        self._nav_accents = {}
        self._sidebar_visible = False

        self._build_sidebar()
        self._build_sidebar_toggle()
        self._build_content()
        self._build_statusbar()

        self._pages = {
            "serial": SerialPage(self, self.content),
            "cloud": CloudPage(self, self.content),
        }
        self._show_page("serial")

        self.protocol("WM_DELETE_WINDOW", self._on_close)

    # ------------------------------------------------------------------ 工具
    def _res(self, name):
        return os.path.join(os.path.dirname(os.path.abspath(__file__)), name)

    def _center_window(self, w, h):
        sw = self.winfo_screenwidth()
        sh = self.winfo_screenheight()
        x = max(0, (sw - w) // 2)
        y = max(0, (sh - h) // 2)
        self.geometry(f"{w}x{h}+{x}+{y}")

    def set_status(self, text):
        """页面共用的全局状态栏。"""
        self._status_var.set(text)

    # ------------------------------------------------------------------ 布局
    def _build_sidebar(self):
        c = theme.colors()
        self.sidebar = tk.Frame(self, bg=c["panel"], width=196)
        self.sidebar.pack_propagate(False)

        # Logo
        self._logo_box = tk.Frame(self.sidebar, bg=c["panel"])
        self._logo_box.pack(fill=tk.X, padx=16, pady=(20, 24))
        self._logo_title = tk.Label(self._logo_box, text="JOYTOOL", bg=c["panel"],
                                    fg=c["text"], font=("Segoe UI", 15, "bold"), anchor="w")
        self._logo_title.pack(fill=tk.X)
        self._logo_subtitle = tk.Label(self._logo_box, text="设备调试中心", bg=c["panel"],
                                       fg=c["faint"], font=theme.F["label"], anchor="w")
        self._logo_subtitle.pack(fill=tk.X)

        # 导航项
        for key, label, icon in NAV_ITEMS:
            self._make_nav_item(key, label, icon)

        # 底部: 主题切换
        self._theme_box = tk.Frame(self.sidebar, bg=c["panel"])
        self._theme_box.pack(side=tk.BOTTOM, fill=tk.X, padx=10, pady=14)
        self.theme_btn = tk.Label(self._theme_box, text="◐ 浅色模式" if theme._current == "dark" else "◑ 深色模式",
                                  bg=c["elevated"], fg=c["muted"], padx=12, pady=8,
                                  font=theme.F["label_b"], cursor="hand2")
        self.theme_btn.pack(fill=tk.X)
        self.theme_btn.bind("<Button-1>", lambda e: self._toggle_theme())

    def _build_sidebar_toggle(self):
        """保留一条窄边栏，用于随时展开或收起主导航。"""
        c = theme.colors()
        self._sidebar_toggle_rail = tk.Frame(self, bg=c["panel"], width=34)
        self._sidebar_toggle_rail.pack(side=tk.LEFT, fill=tk.Y)
        self._sidebar_toggle_rail.pack_propagate(False)
        self._sidebar_toggle_btn = tk.Button(
            self._sidebar_toggle_rail, text="☰", command=self._toggle_sidebar,
            bg=c["panel"], fg=c["muted"], activebackground=c["nav_active_bg"],
            activeforeground=c["text"], relief=tk.FLAT, bd=0,
            highlightthickness=0, cursor="hand2", font=("Segoe UI Symbol", 13))
        self._sidebar_toggle_btn.pack(fill=tk.X, pady=8)

    def _toggle_sidebar(self):
        self._set_sidebar_visible(not self._sidebar_visible)

    def _set_sidebar_visible(self, visible):
        """幂等切换导航；窄窗口下与发送面板互斥。"""
        visible = bool(visible)
        if visible == self._sidebar_visible:
            return True
        if visible and hasattr(self, "_pages"):
            serial = self._pages.get("serial")
            if (serial and serial._send_panel_visible and
                    not serial._can_share_with_sidebar() and
                    not serial._set_send_panel_visible(False)):
                return False
        self._sidebar_visible = visible
        if visible:
            self.sidebar.pack(side=tk.LEFT, fill=tk.Y, before=self._sidebar_toggle_rail)
            self._sidebar_toggle_btn.config(text="◀")
        else:
            self.sidebar.pack_forget()
            self._sidebar_toggle_btn.config(text="☰")
        return True

    def _make_nav_item(self, key, label, icon):
        c = theme.colors()
        cell = tk.Frame(self.sidebar, bg=c["panel"], cursor="hand2")
        cell.pack(fill=tk.X, padx=8, pady=1)
        accent = tk.Frame(cell, bg=c["panel"], width=3)
        accent.pack(side=tk.LEFT, fill=tk.Y)
        item = tk.Frame(cell, bg=c["panel"])
        item.pack(side=tk.LEFT, fill=tk.X, expand=True)
        icon_lbl = tk.Label(item, text=icon, bg=c["panel"], fg=c["muted"],
                            font=("Segoe UI Symbol", 13))
        icon_lbl.pack(side=tk.LEFT, padx=(10, 8), pady=9)
        lbl = tk.Label(item, text=label, bg=c["panel"], fg=c["muted"],
                       font=theme.F["nav"], anchor="w")
        lbl.pack(side=tk.LEFT, fill=tk.X, expand=True, pady=9)
        # 保存引用以便 hover/激活态统一刷新
        self._nav_btns[key] = (cell, item, icon_lbl, lbl, accent)
        cell.bind("<Enter>", lambda e, k=key: self._nav_hover(k, True))
        cell.bind("<Leave>", lambda e, k=key: self._nav_hover(k, False))
        for w in (cell, accent, item, icon_lbl, lbl):
            w.bind("<Button-1>", lambda e, k=key: self._show_page(k))

    def _nav_hover(self, key, on):
        if key == self._current_page:
            return
        c = theme.colors()
        cell, item, icon_lbl, lbl, accent = self._nav_btns[key]
        bg = c["nav_active_bg"] if on else c["panel"]
        cell.config(bg=bg)
        item.config(bg=bg)
        icon_lbl.config(bg=bg)
        lbl.config(bg=bg, fg=c["text"] if on else c["muted"])
        accent.config(bg=bg)

    def _build_content(self):
        self.content = tk.Frame(self, bg=theme.get("bg"))
        self.content.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)

    def _build_statusbar(self):
        c = theme.colors()
        self._status_bar = tk.Frame(self, bg=c["status_bg"], height=26)
        self._status_bar.pack(side=tk.BOTTOM, fill=tk.X)
        self._status_bar.pack_propagate(False)
        self._status_var = tk.StringVar(value="就绪")
        tk.Label(self._status_bar, textvariable=self._status_var, bg=c["status_bg"],
                 fg=c["muted"], anchor="w", padx=12, font=theme.F["label"]).pack(fill=tk.X, pady=4)

    # ------------------------------------------------------------------ 页面切换
    def _show_page(self, key):
        c = theme.colors()
        for k, p in self._pages.items():
            if k == key:
                p.pack(fill=tk.BOTH, expand=True)
            else:
                p.pack_forget()
        self._current_page = key
        # 刷新导航高亮
        for k, (cell, item, icon_lbl, lbl, accent) in self._nav_btns.items():
            active = (k == key)
            bg = c["nav_active_bg"] if active else c["panel"]
            cell.config(bg=bg)
            item.config(bg=bg)
            icon_lbl.config(bg=bg)
            lbl.config(bg=bg, fg=c["text"] if active else c["muted"])
            accent.config(bg=c["nav_active_bar"] if active else c["panel"])

    # ------------------------------------------------------------------ 主题
    def _toggle_theme(self):
        new = "light" if theme._current == "dark" else "dark"
        serial_old = self._pages["serial"].snapshot_palette()
        theme.set(new)
        theme.apply_style(self)
        theme.apply_window_chrome(self)
        self._pages["serial"].apply_theme(serial_old)
        self._pages["cloud"].apply_theme()
        self._refresh_sidebar()
        self._refresh_statusbar()
        self._show_page(self._current_page)

    def _refresh_sidebar(self):
        c = theme.colors()
        self.sidebar.config(bg=c["panel"])
        self._logo_box.config(bg=c["panel"])
        self._logo_title.config(bg=c["panel"], fg=c["text"])
        self._logo_subtitle.config(bg=c["panel"], fg=c["faint"])
        self._theme_box.config(bg=c["panel"])
        self.theme_btn.config(bg=c["elevated"], fg=c["muted"],
                              text="◐ 浅色模式" if theme._current == "dark" else "◑ 深色模式")
        self._sidebar_toggle_rail.config(bg=c["panel"])
        self._sidebar_toggle_btn.config(
            bg=c["panel"], fg=c["muted"],
            activebackground=c["nav_active_bg"], activeforeground=c["text"])
        self._show_page(self._current_page)

    def _refresh_statusbar(self):
        c = theme.colors()
        self._status_bar.config(bg=c["status_bg"])
        for w in self._status_bar.winfo_children():
            try:
                w.config(bg=c["status_bg"], fg=c["muted"])
            except Exception:
                pass

    # ------------------------------------------------------------------ 关闭
    def _on_close(self):
        for p in self._pages.values():
            try:
                p.shutdown()
            except Exception:
                pass
        self.destroy()


def main():
    if sys.stdout is None:
        sys.stdout = open(os.devnull, "w", encoding="utf-8")
    if sys.stderr is None:
        sys.stderr = open(os.devnull, "w", encoding="utf-8")
    app = JoyToolApp()
    app.mainloop()


if __name__ == "__main__":
    main()
