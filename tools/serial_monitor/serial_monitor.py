#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
ESP32 串口日志 GUI 监视器 (类串口助手)

- 自动识别 ESP32 原生 USB-Serial 口 (VID 0x303A), 可手选/刷新
- 固件全量打印, 本工具:
    * 全量落盘到 logs/serial-<时间>.log (每行带 PC 接收时间, 20M×滚动, 共 ~220M/约2天)
    * 终端只显示勾选等级的行 (V/D/I/W/E/RAW), 实时增删, 不改固件不复现
- 断线自动重连 (仿 VSCode): 断开/等待重连/已重连/等待日志 都有提示, 掉电重上电不卡顿
- 同时解析两套日志格式:
    joyinside : [I][07-02 15:05:36.125]: msg
    ESP_LOG   : I (33463) wifi: msg
    其余无标记的裸 printf -> RAW 桶

纯标准库 + pyserial, 无需额外安装 (Python 3.8+)。
"""

import os
import re
import sys
import time
import json
import queue
import struct
import shutil
import hashlib
import threading
import datetime
import logging
import logging.handlers
import subprocess

import tkinter as tk
from tkinter import ttk, filedialog

import serial
import serial.tools.list_ports


# ---------------------------------------------------------------------------
# 常量
# ---------------------------------------------------------------------------
ESP32_VID = 0x303A            # Espressif 官方 VID, 精确锁定原生 USB-Serial/JTAG 口
DEFAULT_BAUD = 115200
LOG_MAX_BYTES = 20 * 1024 * 1024  # 单文件 20M 上限
LOG_BACKUP = 10                   # 额外保留 10 个备份 → 共 ~220M, 够挂机 ~2 天全程留存 (按 ~1KB/s 估)
MEM_MAX_LINES = 50000             # 内存缓冲上限 (磁盘为全量, 内存仅供重渲染)
MAX_VIEW_LINES = 6000             # 文本框最多保留行数 (超出删旧行, 保证长时间滚动不卡)
MAX_PER_TICK = 800                # 每次刷新最多消费的行数 (防爆刷卡顿, 余量下一帧继续)
IDLE_SEC = 30.0                   # 已连接但静默超过该秒数 -> 提示"等待日志输出"
RECONNECT_SEC = 1.0               # 断线后重连尝试间隔

# 等级: 显示字母 -> 颜色 (高亮色, 深底护眼)
LEVELS = ["V", "D", "I", "W", "E", "RAW"]
LEVEL_LABEL = {   # 复选框显示全称 (内部仍用单字母做解析)
    "V": "VERBOSE", "D": "DEBUG", "I": "INFO",
    "W": "WARN", "E": "ERROR", "RAW": "RAW",
}
LEVEL_COLOR = {
    "V":   "#b5bcc2",   # 柔灰(提亮)
    "D":   "#9cc9ff",   # 亮蓝
    "I":   "#8ae68a",   # 亮绿
    "W":   "#ffc06e",   # 亮琥珀
    "E":   "#ff8585",   # 亮红
    "RAW": "#ededed",   # 近白中性 (无标记裸打印)
}
MON_COLOR = "#ffe066"   # 工具自身提示 (连接/断开/等待) - 亮金黄
BG_COLOR = "#1e1e1e"
FG_COLOR = "#f5f5f5"    # 默认前景, 整体提亮

# 深色模式配色 (工具栏/按钮/下拉/输入框/状态栏)
PANEL_BG = "#2b2b2b"    # 工具栏底
BTN_BG = "#3c3c3c"      # 按钮底
BTN_ACTIVE = "#4a4a4a"  # 按钮悬停/按下
ENTRY_BG = "#333333"    # 输入框/下拉框底
SEL_BG = "#4a5a7a"      # 选中高亮

# 搜索高亮 (背景色, 叠加在等级前景色之上)
SEARCH_BG = "#665c00"       # 所有匹配: 暗橄榄底
SEARCH_CUR_BG = "#d4a800"   # 当前匹配: 亮金底 (跳转定位处)
SEARCH_CUR_FG = "#000000"
# 数字键 1~9 自定义高亮槽的背景色 (前景统一黑, 保证可读)
HL_SLOT_COLORS = {
    1: "#ffd54f", 2: "#4dd0e1", 3: "#81c784", 4: "#ffb74d", 5: "#f48fb1",
    6: "#b39ddb", 7: "#e57373", 8: "#dce775", 9: "#64b5f6",
}
HL_SLOT_FG = "#000000"
SEARCH_DEBOUNCE_MS = 200    # 搜索输入防抖 (键入停顿后才应用, 避免逐键重渲染卡顿)

# 发送按钮醒目配色
SEND_BG = "#2e9e4f"      # 发送: 醒目绿
SEND_ACTIVE = "#37bd5e"
LOOP_BG = "#c0791f"      # 循环发送: 琥珀
LOOP_ACTIVE = "#d98a24"

# 编译/烧录按钮 & 命令
TOOL_BG = "#2f6fb0"      # 编译/烧录按钮: 蓝
TOOL_ACTIVE = "#3a86d4"
# 工程根 = tools/serial_monitor 的上两级
PROJECT_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# ESP-IDF PowerShell profile: dot-source 后一次性设好 IDF_PATH/venv/ninja 并提供 idf.py
IDF_PROFILE = r"C:\Espressif\tools\Microsoft.v5.5.4.PowerShell_profile.ps1"
TOOL_LABEL = {"build": "编译", "flash": "烧录", "buildflash": "编译+烧录"}

# US673 本地串口烧录(LOTA): AT 命令号(产测段)与分块参数, 与 ESP32 protocol.h 对齐
LOTA_AID_BEGIN = 0x0F08       # payload = size(4B小端)+md5(16B); 等设备日志 [LOTA] begin ok
LOTA_AID_DATA = 0x0F09        # payload = seq(4B小端)+data(<=480B); 等 [LOTA] ack=<seq>
LOTA_AID_END = 0x0F0A         # payload 空; 等 [LOTA] verify ok
LOTA_CHUNK = 480              # 分块字节: 500上限内且能被4整除 (末包由 ESP32 按4字节对齐写)
LOTA_MAX_SIZE = 2 * 1024 * 1024   # us673_ota 分区容量上限(2M)


_ANSI_RE = re.compile(r"\x1b\[[0-9;]*m")
# joyinside: [I][...]  |  ESP_LOG: I (12345) tag:
_JOY_RE = re.compile(r"^\[([VDIWE])\]\[")
_ESP_RE = re.compile(r"^([VDIWE]) \(\d+\)")


def app_dir():
    """程序所在目录: 源码运行=脚本目录; PyInstaller 打包后=exe 所在目录。
    这样打包成 exe 后, logs/ 与 commands.json 都落在 exe 旁边(可编辑、持久),
    而不是 onefile 的临时解包目录(退出即丢)。"""
    if getattr(sys, "frozen", False):
        return os.path.dirname(sys.executable)
    return os.path.dirname(os.path.abspath(__file__))


def resource_path(name):
    """打包进 exe 的只读资源(如 app.ico)路径: onefile 运行时解到 sys._MEIPASS,
    源码模式则取脚本目录。与 app_dir() 不同——资源不在 exe 旁边。"""
    base = getattr(sys, "_MEIPASS", os.path.dirname(os.path.abspath(__file__)))
    return os.path.join(base, name)


def detect_esp32_port():
    """返回第一个 VID=0x303A 的串口设备名, 找不到返回 None。"""
    for p in serial.tools.list_ports.comports():
        if p.vid == ESP32_VID:
            return p.device
    return None


def list_ports():
    return [p.device for p in serial.tools.list_ports.comports()]


def parse_level(line):
    """从一行日志解析等级字母, 无法识别归 RAW。"""
    m = _JOY_RE.match(line)
    if m:
        return m.group(1)
    m = _ESP_RE.match(line)
    if m:
        return m.group(1)
    return "RAW"


class SerialMonitor(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title("ESP32 串口日志监视器")
        try:                       # 窗口/任务栏图标 (缺 app.ico 时静默跳过)
            self.iconbitmap(resource_path("app.ico"))
        except Exception:
            pass
        self._center_window(1360, 740)

        self.ser = None
        self.reader_thread = None
        self.stop_flag = threading.Event()
        self.q = queue.Queue()

        self.port = None
        self.baud = DEFAULT_BAUD
        self.active = False        # 用户是否处于"已启动监视"状态 (含重连等待)
        self.connected = False     # 串口当前是否真正打开
        self.last_activity = time.monotonic()
        self.idle_notified = False

        self.records = []          # [(ts_str, level, text)] 内存(受 MEM_MAX_LINES 限)
        self.pending = []          # 本帧待插入 [(level, text)], drain 末尾一次性刷新
        self.paused = False
        self.rx_count = 0
        self.log_path = None
        self.file_logger = None
        self.file_handler = None   # 当前日志文件 handler, 断开/重连时须 close 释放句柄

        # ── 编译/烧录任务状态 ──
        self._tool_running = False    # 是否有编译/烧录子进程在跑 (互斥)
        self._tool_reconnect = False  # 烧录前主动断开的, 烧完自动重连

        # ── US673 串口烧录(LOTA)状态 ──
        self._lota_running = False            # 烧录进行中 (与编译/烧录/发送互斥)
        self._lota_cancel = threading.Event() # worker 轮询该标志中止
        self._lota_q = None                   # 运行期由 reader 线程灌入日志行, worker 等待特定行
        self._lota_file = None                # 已选固件路径

        # ── 渲染节流状态 (缩放/最小化更顺滑) ──
        self._visible = True          # 窗口是否可见 (最小化时置 False, 暂停渲染)
        self._last_resize = 0.0       # 最近一次窗口缩放/拖动时刻 (其后 200ms 内暂缓插入)
        self._last_status = None      # 上次状态栏文本 (没变则不重绘)
        self._status_size = 0         # 缓存的日志文件大小
        self._status_size_t = 0.0     # 上次查文件大小的时刻

        self.level_vars = {lv: tk.BooleanVar(value=(lv != "V")) for lv in LEVELS}
        self.autoscroll_var = tk.BooleanVar(value=True)
        self.reset_on_connect_var = tk.BooleanVar(value=False)  # 默认连接不复位
        self.search_var = tk.StringVar(value="")
        self.only_match_var = tk.BooleanVar(value=False)  # 搜索是否只显示匹配行(旧行为)

        # ── 搜索/高亮状态 ──
        self.hl_terms = {}            # 数字键高亮: slot(1-9) -> term
        self.search_matches = []      # [(start_idx, end_idx)] 当前视图内搜索匹配
        self.search_idx = -1          # 当前定位到第几个匹配
        self._search_after = None     # 搜索防抖 after 句柄

        # ── 发送面板状态 ──
        self.commands = []            # [{label,hex,data,delay_ms,loop}]
        self.cmd_rows = []            # 面板内每行的控件/变量
        self.loop_flag = threading.Event()   # 循环发送运行中
        self.hex_send_var = tk.BooleanVar(value=True)      # 自由发送: HEX
        self.crlf_var = tk.BooleanVar(value=False)         # 自由发送: 文本追加\r\n
        self.free_send_var = tk.StringVar(value="")
        self._load_commands()

        self._build_ui()
        self._refresh_ports(select_esp32=True)
        self.after(50, self._drain_queue)
        self.protocol("WM_DELETE_WINDOW", self._on_close)
        # 窗口可见性/缩放监听: 最小化暂停渲染, 缩放中暂缓插入 (让主线程优先重绘)
        self.bind("<Unmap>", self._on_visibility)
        self.bind("<Map>", self._on_visibility)
        self.bind("<Configure>", self._on_configure)

    # ---------------------------------------------------------------- UI
    def _center_window(self, w, h):
        """窗口在屏幕居中显示。"""
        sw = self.winfo_screenwidth()
        sh = self.winfo_screenheight()
        x = max(0, (sw - w) // 2)
        y = max(0, (sh - h) // 2)
        self.geometry(f"{w}x{h}+{x}+{y}")

    def _build_ui(self):
        self.configure(bg=PANEL_BG)
        self._init_dark_style()

        def mkbtn(parent, text, cmd, width=6):
            return tk.Button(parent, text=text, command=cmd, width=width,
                             bg=BTN_BG, fg=FG_COLOR, activebackground=BTN_ACTIVE,
                             activeforeground=FG_COLOR, relief=tk.FLAT, bd=0,
                             highlightthickness=0, cursor="hand2")

        def mklabel(parent, text):
            return tk.Label(parent, text=text, bg=PANEL_BG, fg=FG_COLOR)

        top = tk.Frame(self, bg=PANEL_BG, padx=6, pady=6)
        top.pack(fill=tk.X)

        mklabel(top, "端口:").pack(side=tk.LEFT)
        self.port_cb = ttk.Combobox(top, width=12, state="readonly", style="Dark.TCombobox")
        self.port_cb.pack(side=tk.LEFT, padx=(2, 4))
        mkbtn(top, "刷新", lambda: self._refresh_ports(select_esp32=True), width=5).pack(side=tk.LEFT)

        mklabel(top, "波特率:").pack(side=tk.LEFT, padx=(10, 0))
        self.baud_cb = ttk.Combobox(top, width=9, style="Dark.TCombobox", values=[
            "115200", "74880", "230400", "460800", "921600"])
        self.baud_cb.set(str(DEFAULT_BAUD))
        self.baud_cb.pack(side=tk.LEFT, padx=(2, 8))

        self.connect_btn = mkbtn(top, "连接", self._toggle_connect)
        self.connect_btn.pack(side=tk.LEFT)

        tk.Checkbutton(top, text="连接时复位", variable=self.reset_on_connect_var,
                       fg=FG_COLOR, bg=PANEL_BG, activebackground=PANEL_BG,
                       activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT, padx=(10, 0))

        # 编译/烧录 按钮 (靠右; 烧录会先自动断开串口, 烧完自动重连看开机 log)
        def mktoolbtn(text, kind, width):
            return tk.Button(top, text=text, width=width, command=lambda: self._run_tool(kind),
                             bg=TOOL_BG, fg="white", activebackground=TOOL_ACTIVE,
                             activeforeground="white", relief=tk.FLAT, bd=0,
                             highlightthickness=0, cursor="hand2", font=("", 10, "bold"))
        self.bf_btn = mktoolbtn("编译+烧录", "buildflash", 9)
        self.bf_btn.pack(side=tk.RIGHT, padx=2)
        self.flash_btn = mktoolbtn("烧录", "flash", 6)
        self.flash_btn.pack(side=tk.RIGHT, padx=2)
        self.build_btn = mktoolbtn("编译", "build", 6)
        self.build_btn.pack(side=tk.RIGHT, padx=2)

        # 等级过滤复选框
        lv_frame = tk.Frame(self, bg=PANEL_BG, padx=6, pady=2)
        lv_frame.pack(fill=tk.X)
        mklabel(lv_frame, "显示等级:").pack(side=tk.LEFT)
        for lv in LEVELS:
            cb = tk.Checkbutton(lv_frame, text=LEVEL_LABEL[lv], variable=self.level_vars[lv],
                                command=self._rerender,
                                fg=LEVEL_COLOR[lv], bg=PANEL_BG,
                                activebackground=PANEL_BG, activeforeground=LEVEL_COLOR[lv],
                                selectcolor=BTN_BG, highlightthickness=0, bd=0, padx=5)
            cb.pack(side=tk.LEFT, padx=1)

        mklabel(lv_frame, "  搜索:").pack(side=tk.LEFT, padx=(10, 0))
        se = tk.Entry(lv_frame, textvariable=self.search_var, width=22,
                      bg=ENTRY_BG, fg=FG_COLOR, insertbackground=FG_COLOR,
                      relief=tk.FLAT, highlightthickness=1, highlightbackground="#555",
                      highlightcolor=SEL_BG)
        se.pack(side=tk.LEFT, padx=2, ipady=1)
        se.bind("<KeyRelease>", self._on_search_change)
        se.bind("<Return>", lambda e: self._search_nav(1))
        mkbtn(lv_frame, "▲上", lambda: self._search_nav(-1), width=4).pack(side=tk.LEFT, padx=(2, 0))
        mkbtn(lv_frame, "▼下", lambda: self._search_nav(1), width=4).pack(side=tk.LEFT, padx=(0, 2))
        self.match_lbl = mklabel(lv_frame, "0/0")
        self.match_lbl.pack(side=tk.LEFT)
        tk.Checkbutton(lv_frame, text="仅匹配", variable=self.only_match_var,
                       command=self._toggle_only_match,
                       fg=FG_COLOR, bg=PANEL_BG, activebackground=PANEL_BG,
                       activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT, padx=(4, 0))

        tk.Checkbutton(lv_frame, text="自动滚动", variable=self.autoscroll_var,
                       fg=FG_COLOR, bg=PANEL_BG, activebackground=PANEL_BG,
                       activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT, padx=(10, 0))
        self.pause_btn = mkbtn(lv_frame, "暂停", self._toggle_pause)
        self.pause_btn.pack(side=tk.LEFT, padx=2)
        mkbtn(lv_frame, "清屏", self._clear_view).pack(side=tk.LEFT)
        self.hl_legend = tk.Label(lv_frame, text="", bg=PANEL_BG, fg="#888888")
        self.hl_legend.pack(side=tk.LEFT, padx=(10, 0))

        # 状态栏(先pack到底部, 保证始终在最下)
        self.status = tk.StringVar(value="未连接")
        tk.Label(self, textvariable=self.status, bg="#252525", fg="#bdbdbd",
                 anchor=tk.W, padx=8, pady=3).pack(fill=tk.X, side=tk.BOTTOM)

        # 左右分栏: 左=log, 右=发送面板 (拖动中间分隔条调整占比)
        paned = tk.PanedWindow(self, orient=tk.HORIZONTAL, bg=PANEL_BG,
                               sashwidth=6, sashrelief=tk.RAISED, bd=0)
        paned.pack(fill=tk.BOTH, expand=True)

        log_frame = tk.Frame(paned, bg=BG_COLOR)
        # 自建 Text + 竖/横两条滚动条 (ScrolledText 只有竖条, 无法横向滚动看长行)
        self.text = tk.Text(log_frame, wrap=tk.NONE, font=("Consolas", 11),
                            bg=BG_COLOR, fg=FG_COLOR, insertbackground=FG_COLOR,
                            relief=tk.FLAT, bd=0)
        vsb = ttk.Scrollbar(log_frame, orient=tk.VERTICAL, command=self.text.yview)
        hsb = ttk.Scrollbar(log_frame, orient=tk.HORIZONTAL, command=self.text.xview)
        self.text.configure(yscrollcommand=vsb.set, xscrollcommand=hsb.set)
        self.text.grid(row=0, column=0, sticky="nsew", padx=(6, 0), pady=(4, 0))
        vsb.grid(row=0, column=1, sticky="ns", pady=(4, 0))
        hsb.grid(row=1, column=0, sticky="ew", padx=(6, 0))
        log_frame.rowconfigure(0, weight=1)
        log_frame.columnconfigure(0, weight=1)
        for lv in LEVELS:
            self.text.tag_config(lv, foreground=LEVEL_COLOR[lv])
        self.text.tag_config("MON", foreground=MON_COLOR)
        # 高亮/搜索叠加标签 (背景色, 叠在等级前景之上); 顺序=优先级, 后配的更高
        for slot, color in HL_SLOT_COLORS.items():
            self.text.tag_config(f"hl{slot}", background=color, foreground=HL_SLOT_FG)
        self.text.tag_config("search", background=SEARCH_BG)
        self.text.tag_config("search_cur", background=SEARCH_CUR_BG, foreground=SEARCH_CUR_FG)
        # 数字键 1~9: 选中文字后按键高亮全部出现; 0 清空所有自定义高亮
        for slot in HL_SLOT_COLORS:
            self.text.bind(f"<Key-{slot}>", lambda e, s=slot: self._on_hl_key(s))
        self.text.bind("<Key-0>", lambda e: self._clear_highlights())
        self.text.configure(state=tk.DISABLED)
        paned.add(log_frame, minsize=420, stretch="always", width=760)

        send_frame = tk.Frame(paned, bg=PANEL_BG)
        self._build_send_panel(send_frame)
        paned.add(send_frame, minsize=460, stretch="always", width=560)

    def _init_dark_style(self):
        """深色 ttk 样式 (仅下拉框还是 ttk 控件)。"""
        style = ttk.Style()
        try:
            style.theme_use("clam")
        except tk.TclError:
            pass
        style.configure("Dark.TCombobox", fieldbackground=ENTRY_BG, background=BTN_BG,
                        foreground=FG_COLOR, arrowcolor=FG_COLOR, bordercolor="#555",
                        lightcolor=BTN_BG, darkcolor=BTN_BG, selectbackground=SEL_BG,
                        selectforeground=FG_COLOR)
        style.map("Dark.TCombobox",
                  fieldbackground=[("readonly", ENTRY_BG), ("disabled", ENTRY_BG)],
                  foreground=[("readonly", FG_COLOR)],
                  selectbackground=[("readonly", ENTRY_BG)],
                  selectforeground=[("readonly", FG_COLOR)])
        # 下拉弹出列表 (Listbox) 也改深色
        self.option_add("*TCombobox*Listbox.background", ENTRY_BG)
        self.option_add("*TCombobox*Listbox.foreground", FG_COLOR)
        self.option_add("*TCombobox*Listbox.selectBackground", SEL_BG)
        self.option_add("*TCombobox*Listbox.selectForeground", FG_COLOR)
        # US673 烧录进度条 (深色槽 + 醒目绿填充)
        style.configure("LOTA.Horizontal.TProgressbar", troughcolor=ENTRY_BG,
                        background=SEND_BG, bordercolor="#555",
                        lightcolor=SEND_BG, darkcolor=SEND_BG)

    def _refresh_ports(self, select_esp32=False):
        ports = list_ports()
        self.port_cb["values"] = ports
        if select_esp32:
            esp = detect_esp32_port()
            if esp and esp in ports:
                self.port_cb.set(esp)
                return
        if ports and not self.port_cb.get():
            self.port_cb.set(ports[0])

    # ---------------------------------------------------------------- 连接
    def _toggle_connect(self):
        if self.active:
            self._stop()
        else:
            self._start()

    def _start(self):
        port = self.port_cb.get().strip()
        if not port:
            self.status.set("!! 未选择端口")
            return
        try:
            self.baud = int(self.baud_cb.get())
        except ValueError:
            self.baud = DEFAULT_BAUD
        self.port = port

        self._open_logfile()
        self.active = True
        self.stop_flag.clear()
        self.reader_thread = threading.Thread(target=self._reader, daemon=True)
        self.reader_thread.start()
        self.connect_btn.config(text="断开")

    def _stop(self):
        self.active = False
        self.stop_flag.set()
        if self.reader_thread:
            self.reader_thread.join(timeout=1.5)
            self.reader_thread = None
        if self.ser:
            try:
                self.ser.close()
            except Exception:
                pass
            self.ser = None
        self.connected = False
        self.connect_btn.config(text="连接")
        self._emit_monitor("=== 已停止监视 ===")
        self._close_logfile()   # 释放日志文件句柄, 断开后旧 .log 可被删除
        self._update_status()

    def _open_logfile(self):
        self._close_logfile()   # 先关掉上一份, 释放文件句柄 (否则旧 .log 在 Windows 下删不掉)
        logs_dir = os.path.join(app_dir(), "logs")
        os.makedirs(logs_dir, exist_ok=True)
        ts = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
        self.log_path = os.path.join(logs_dir, f"serial-{ts}.log")
        # 固定 logger 名, 避免每次连接都往 logging 注册表里泄漏一个带打开句柄的 logger 对象
        lg = logging.getLogger("serial-monitor")
        lg.setLevel(logging.INFO)
        lg.handlers.clear()
        h = logging.handlers.RotatingFileHandler(
            self.log_path, maxBytes=LOG_MAX_BYTES, backupCount=LOG_BACKUP, encoding="utf-8")
        h.setFormatter(logging.Formatter("%(message)s"))
        lg.addHandler(h)
        lg.propagate = False
        self.file_logger = lg
        self.file_handler = h

    def _close_logfile(self):
        """关闭当前日志文件 handler, 释放 Windows 文件句柄。"""
        if self.file_handler is not None:
            try:
                self.file_handler.close()
            except Exception:
                pass
            if self.file_logger is not None:
                try:
                    self.file_logger.removeHandler(self.file_handler)
                except Exception:
                    pass
            self.file_handler = None
        self.file_logger = None

    def _open_serial(self):
        """打开串口。默认不触发芯片复位。
        ESP32(尤其 S3 原生 USB-Serial/JTAG) 的 RTS 接 EN(复位)、DTR 接 IO0(boot);
        pyserial 默认开口会拉高 DTR/RTS -> 芯片复位, 关口释放又复位一次。
        默认把两根线置 False, 做到"连接/断开都不复位"; 勾选"连接时复位"则主动发一次
        复位脉冲(IO0 保持高 -> 正常启动, 可看开机 log)。"""
        ser = serial.Serial()
        ser.port = self.port
        ser.baudrate = self.baud
        ser.timeout = 0.2
        ser.dtr = False
        ser.rts = False
        ser.open()
        if self.reset_on_connect_var.get():
            self._reset_chip(ser)
        return ser

    def _reset_chip(self, ser):
        """连接时复位到运行模式(可看开机 log)。
        原生 USB-Serial/JTAG(VID 303A) 与普通 USB-UART 桥的复位时序不同, 按 VID 选择:
        原生口用 esptool 的 USBJTAGSerialReset 序列, 普通桥用经典自动复位。"""
        vid = None
        for p in serial.tools.list_ports.comports():
            if p.device == self.port:
                vid = p.vid
                break
        if vid == ESP32_VID:
            # 原生 USB-Serial/JTAG: 复位到"运行模式"。
            # 关键: IO0(DTR) 全程保持高(dtr=False), 只脉冲 EN(RTS), 否则会进下载模式。
            ser.rts = False
            ser.dtr = False   # idle, IO0 高
            time.sleep(0.1)
            ser.rts = True    # 请求复位: EN 低; DTR 保持 False => IO0 高 => 正常启动
            ser.dtr = False
            ser.rts = True    # Windows 仅在设 RTS 时才传播 DTR, 再设一次确保生效
            time.sleep(0.1)
            ser.rts = False   # 释放 EN => 启动到运行模式
            ser.dtr = False
        else:
            # 经典 USB-UART 桥自动复位: IO0 保持高 -> 正常启动
            ser.dtr = False
            ser.rts = True    # EN = LOW  (复位)
            time.sleep(0.1)
            ser.dtr = False
            ser.rts = False   # EN = HIGH (释放, 重启)
            time.sleep(0.05)

    def _sleep_responsive(self, sec):
        """可被 stop_flag 打断的等待。"""
        end = time.monotonic() + sec
        while time.monotonic() < end:
            if self.stop_flag.is_set():
                return
            time.sleep(0.1)

    # ---------------------------------------------------------------- 读串口 / 重连线程
    def _reader(self):
        buf = b""
        waiting_notified = False
        while not self.stop_flag.is_set():
            # 1) 确保端口已打开, 否则不断重试 (掉电/拔插后自动恢复)
            if self.ser is None:
                try:
                    self.ser = self._open_serial()
                    buf = b""
                    waiting_notified = False
                    self.q.put(("EVT", "connected"))
                except Exception:
                    if not waiting_notified:
                        self.q.put(("EVT", "waiting_port"))
                        waiting_notified = True
                    self._sleep_responsive(RECONNECT_SEC)
                    continue
            # 2) 读数据
            try:
                # 取"当前可用字节", 不要 read(4096) 死等读满/超时: pyserial 的 read(N) 会阻塞到读满 N 或
                # timeout(0.2s), 小小的 [LOTA] ack 行永远读不满 4096 → 每次都白等满 0.2s, 把 US673 烧录
                # 拖到 ~200ms/帧。用 in_waiting 立即取走已到字节, 空闲时才 read(1) 短阻塞等第一个字节。
                n = self.ser.in_waiting
                data = self.ser.read(n if n else 1)
            except Exception:
                # 掉线: 关口, 置空, 下轮重连
                try:
                    self.ser.close()
                except Exception:
                    pass
                self.ser = None
                self.q.put(("EVT", "disconnected"))
                continue
            if not data:
                continue
            # 3) 拆行 -> 落盘 + 入队
            buf += data
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                line = raw.decode("utf-8", errors="replace").rstrip("\r")
                line = _ANSI_RE.sub("", line)
                # US673 烧录期: 把设备日志行同步喂给 worker (等待 [LOTA]/进度 行)
                lq = self._lota_q
                if lq is not None:
                    lq.put(line)
                ts = datetime.datetime.now().strftime("%H:%M:%S.%f")[:-3]
                if self.file_logger:
                    self.file_logger.info(f"[{ts}] {line}")
                self.q.put(("LINE", ts, line))

    # ---------------------------------------------------------------- 主线程消费
    def _drain_queue(self):
        n = 0
        try:
            while n < MAX_PER_TICK:      # 节流: 一次最多处理 MAX_PER_TICK 行, 防爆刷卡顿
                item = self.q.get_nowait()
                kind = item[0]
                if kind == "LINE":
                    _, ts, line = item
                    self._on_line(ts, line)
                elif kind == "EVT":
                    self._on_event(item[1])
                elif kind == "MONMSG":       # 线程安全的工具提示(供发送线程用)
                    self._emit_monitor(item[1])
                elif kind == "LOOPSTOP":     # 循环发送结束, 主线程复位按钮
                    self._emit_monitor("=== 循环发送已停止 ===")
                    try:
                        self.loop_btn.config(text="循环发送")
                    except Exception:
                        pass
                elif kind == "TOOLDONE":     # 编译/烧录子进程结束, 主线程收尾
                    self._on_tool_done()
                elif kind == "LOTA":         # US673 烧录: worker 线程更新进度/状态/收尾
                    self._on_lota_ui(item[1])
                n += 1
        except queue.Empty:
            pass

        self._flush_pending()      # 一帧内一次性插入, 滚动更流畅

        # 已连接但长时间无输出 -> 提示等待
        if self.connected and not self.idle_notified:
            if time.monotonic() - self.last_activity > IDLE_SEC:
                self._emit_monitor("… 等待日志打印 (设备已连接, 暂无输出)")
                self.idle_notified = True

        self._update_status()
        self.after(50, self._drain_queue)

    def _on_line(self, ts, line):
        level = parse_level(line)
        self.records.append((ts, level, line))
        if len(self.records) > MEM_MAX_LINES:
            del self.records[:len(self.records) - MEM_MAX_LINES]
        self.rx_count += 1
        self.last_activity = time.monotonic()
        self.idle_notified = False
        if not self.paused and self._pass_filter(level, line):
            self.pending.append((level, line))

    def _on_event(self, evt):
        if evt == "connected":
            self.connected = True
            self.last_activity = time.monotonic()
            self.idle_notified = False
            self._emit_monitor(f"=== 已连接 {self.port} @ {self.baud} ===")
        elif evt == "disconnected":
            self.connected = False
            self._emit_monitor("=== 工具已断开连接 (设备掉线/拔出), 正在等待重连… ===")
        elif evt == "waiting_port":
            self.connected = False
            self._emit_monitor(f"… 等待设备 {self.port} 上线 (插入/上电即自动连接)")

    def _emit_monitor(self, msg):
        """工具自身提示: 落盘 + 始终显示 (不受等级/搜索过滤)。"""
        ts = datetime.datetime.now().strftime("%H:%M:%S.%f")[:-3]
        if self.file_logger:
            self.file_logger.info(f"[{ts}] >>> {msg}")
        self.records.append((ts, "MON", msg))
        if not self.paused:
            self.pending.append(("MON", msg))

    def _pass_filter(self, level, line):
        if level == "MON":
            return True
        if not self.level_vars.get(level, self.level_vars["RAW"]).get():
            return False
        # 搜索默认不再过滤 (改为就地高亮+跳转); 仅当勾选"仅匹配"时才过滤掉不含搜索词的行
        if self.only_match_var.get():
            s = self.search_var.get().strip()
            if s and s.lower() not in line.lower():
                return False
        return True

    def _flush_pending(self):
        if not self.pending:
            return
        # 最小化时不渲染(数据仍在 records, 恢复时 _rerender 一次性补上);
        # 缩放/拖动窗口的 200ms 内暂缓插入, 把主线程让给窗口重绘, 稳定后再补刷。
        if (not self._visible) or (time.monotonic() - self._last_resize < 0.2):
            if not self._visible:
                self.pending.clear()
            elif len(self.pending) > MAX_VIEW_LINES:
                del self.pending[:len(self.pending) - MAX_VIEW_LINES]
            return
        self.text.configure(state=tk.NORMAL)
        # 记录新增区块起点, 便于只对新行做高亮叠加 (增量, 不扫全屏)
        self.text.mark_set("ins_start", "end-1c")
        self.text.mark_gravity("ins_start", "left")
        for level, line in self.pending:
            self.text.insert(tk.END, line + "\n", level)
        self.pending.clear()
        # 限制文本框行数, 删掉最旧的, 避免长时间运行越滚越卡
        total = int(self.text.index("end-1c").split(".")[0])
        if total > MAX_VIEW_LINES:
            self.text.delete("1.0", f"{total - MAX_VIEW_LINES + 1}.0")
        # 只对新增区块叠加搜索/自定义高亮 (无激活项时零开销)
        if self._has_overlays():
            self._apply_overlays("ins_start", "end-1c")
        self.text.mark_unset("ins_start")
        self.text.configure(state=tk.DISABLED)
        if self.autoscroll_var.get():
            self.text.see(tk.END)

    def _rerender(self):
        self.pending.clear()
        self.text.configure(state=tk.NORMAL)
        self.text.delete("1.0", tk.END)
        shown = [(lv, ln) for ts, lv, ln in self.records if self._pass_filter(lv, ln)]
        shown = shown[-MAX_VIEW_LINES:]
        for level, line in shown:
            self.text.insert(tk.END, line + "\n", level)
        self.text.configure(state=tk.DISABLED)
        self._reapply_overlays_full()
        if self.autoscroll_var.get():
            self.text.see(tk.END)

    # ---------------------------------------------------------------- 搜索/高亮
    def _has_overlays(self):
        return bool(self.hl_terms) or bool(self.search_var.get().strip())

    def _tag_all(self, tag, term, start, end, nocase):
        """在 [start,end) 内给 term 的每一处出现打上 tag。"""
        if not term:
            return
        n = len(term)
        idx = start
        while True:
            pos = self.text.search(term, idx, stopindex=end, nocase=nocase)
            if not pos:
                break
            endpos = f"{pos}+{n}c"
            self.text.tag_add(tag, pos, endpos)
            idx = endpos

    def _apply_overlays(self, start, end):
        """对指定区间叠加自定义高亮 + 搜索高亮 (增量调用)。"""
        for slot, term in self.hl_terms.items():
            self._tag_all(f"hl{slot}", term, start, end, nocase=False)
        s = self.search_var.get().strip()
        if s:
            self._tag_all("search", s, start, end, nocase=True)

    def _reapply_overlays_full(self):
        """清掉全部叠加标签后对整屏重打 (搜索词/高亮词变化时用)。"""
        for slot in HL_SLOT_COLORS:
            self.text.tag_remove(f"hl{slot}", "1.0", tk.END)
        self.text.tag_remove("search", "1.0", tk.END)
        self.text.tag_remove("search_cur", "1.0", tk.END)
        self._apply_overlays("1.0", tk.END)
        self._rebuild_search_matches()

    def _rebuild_search_matches(self):
        """从 search 标签范围重建匹配列表, 更新计数。"""
        r = self.text.tag_ranges("search")
        self.search_matches = [(str(r[i]), str(r[i + 1])) for i in range(0, len(r), 2)]
        cnt = len(self.search_matches)
        if self.search_idx >= cnt:
            self.search_idx = -1
        cur = self.search_idx + 1 if 0 <= self.search_idx < cnt else 0
        self.match_lbl.config(text=f"{cur}/{cnt}")

    def _on_search_change(self, _evt=None):
        """搜索输入防抖: 键入停顿后才应用, 避免逐键重渲染卡顿。"""
        if self._search_after is not None:
            self.after_cancel(self._search_after)
        self._search_after = self.after(SEARCH_DEBOUNCE_MS, self._do_search_apply)

    def _do_search_apply(self):
        self._search_after = None
        self.search_idx = -1
        if self.only_match_var.get():
            self._rerender()          # 仅匹配模式: 过滤视图 (内部已重打叠加)
        else:
            self._reapply_overlays_full()

    def _toggle_only_match(self):
        self.search_idx = -1
        self._rerender()

    def _search_nav(self, direction):
        """跳到上/下一个搜索匹配, 高亮定位并滚动过去。"""
        self._rebuild_search_matches()
        cnt = len(self.search_matches)
        if cnt == 0:
            self.match_lbl.config(text="0/0")
            return
        self.search_idx = (self.search_idx + direction) % cnt
        self.text.tag_remove("search_cur", "1.0", tk.END)
        s, e = self.search_matches[self.search_idx]
        self.text.tag_add("search_cur", s, e)
        self.text.tag_raise("search_cur")
        self.autoscroll_var.set(False)   # 停止自动滚动, 否则新日志会把视图拽走
        self.text.see(s)
        self.match_lbl.config(text=f"{self.search_idx + 1}/{cnt}")

    def _on_hl_key(self, slot):
        """选中一段文字后按 1~9: 该词全部出现处固定色高亮。
        开关语义: 若选中的正是该槽已高亮的词, 再按同键则取消; 无选中按键也清该槽。"""
        try:
            sel = self.text.get("sel.first", "sel.last")
        except tk.TclError:
            sel = ""
        if sel.strip():
            if self.hl_terms.get(slot) == sel:
                self.hl_terms.pop(slot, None)   # 同词同槽再按 -> 取消高亮
            else:
                self.hl_terms[slot] = sel
        else:
            self.hl_terms.pop(slot, None)       # 无选中按 N -> 清该槽
        self._reapply_overlays_full()
        self._update_hl_legend()
        return "break"

    def _clear_highlights(self):
        self.hl_terms.clear()
        self._reapply_overlays_full()
        self._update_hl_legend()
        return "break"

    def _update_hl_legend(self):
        if not self.hl_terms:
            self.hl_legend.config(text="")
            return
        def short(t):
            t = t.replace("\n", " ")
            return t if len(t) <= 10 else t[:10] + "…"
        parts = [f"{s}={short(self.hl_terms[s])}" for s in sorted(self.hl_terms)]
        self.hl_legend.config(text="高亮 " + "  ".join(parts))

    # ---------------------------------------------------------------- 按钮
    def _toggle_pause(self):
        self.paused = not self.paused
        self.pause_btn.config(text="继续" if self.paused else "暂停")
        if not self.paused:
            self._rerender()

    def _clear_view(self):
        self.records.clear()
        self.pending.clear()
        self.text.configure(state=tk.NORMAL)
        self.text.delete("1.0", tk.END)
        self.text.configure(state=tk.DISABLED)
        self.search_matches = []
        self.search_idx = -1
        self.match_lbl.config(text="0/0")

    def _update_status(self):
        parts = []
        if not self.active:
            parts.append("未连接")
        elif self.connected:
            parts.append(f"已连接 {self.port}@{self.baud}")
        else:
            parts.append(f"等待 {self.port} 重连…")
        parts.append(f"收到 {self.rx_count} 行")
        if self.log_path:
            # 文件大小最多 1 秒查一次 (原来每 50ms 一次 getsize, 缩放时挤占主线程)
            now = time.monotonic()
            if now - self._status_size_t > 1.0:
                self._status_size = os.path.getsize(self.log_path) if os.path.exists(self.log_path) else 0
                self._status_size_t = now
            parts.append(f"日志: {os.path.basename(self.log_path)} ({self._status_size/1024:.0f}KB)")
        if self.paused:
            parts.append("[已暂停显示]")
        s = "   |   ".join(parts)
        if s != self._last_status:      # 内容没变就不 set, 免去 20Hz 无谓重绘
            self.status.set(s)
            self._last_status = s

    def _on_visibility(self, e):
        """最小化(iconic)时暂停文本渲染; 恢复时一次性重建 (数据一直在 records)。"""
        if e.widget is not self:
            return
        vis = self.state() != "iconic"
        if vis and not self._visible:
            self._visible = True
            self._rerender()
        else:
            self._visible = vis

    def _on_configure(self, e):
        """记录窗口缩放/拖动时刻; _flush_pending 在其后 200ms 内暂缓插入。"""
        if e.widget is self:
            self._last_resize = time.monotonic()

    def _on_close(self):
        self.loop_flag.clear()
        self._stop()
        self.destroy()

    # ================================================================ 编译/烧录
    def _run_tool(self, kind):
        """启动 编译/烧录/编译+烧录 子进程 (后台线程, 输出流式进日志)。
        烧录类任务需要串口, 而监视器正占着口 -> 先自动断开, 烧完再自动重连。"""
        if self._tool_running:
            self._emit_monitor("!! 已有编译/烧录任务在运行, 请稍候")
            return
        if self._lota_running:
            self._emit_monitor("!! US673 串口烧录进行中, 请稍候")
            return
        need_port = kind in ("flash", "buildflash")
        port = self.port_cb.get().strip() or (detect_esp32_port() or "")
        if need_port and not port:
            self._emit_monitor("!! 未选择/检测到端口, 无法烧录")
            return

        self._tool_running = True
        self._set_tool_buttons(False)
        self._tool_reconnect = False
        if need_port and self.active:
            self._emit_monitor("=== 烧录前断开串口, 释放端口给 esptool ===")
            self._stop()
            self._tool_reconnect = True
            self.connect_btn.config(state=tk.DISABLED)

        cmd = self._tool_cmd(kind, port)
        threading.Thread(target=self._tool_worker, args=(kind, cmd), daemon=True).start()

    def _tool_cmd(self, kind, port):
        prof = f". '{IDF_PROFILE}'; "
        if kind == "build":
            return prof + "idf.py build"
        if kind == "flash":
            return prof + f"idf.py -p {port} flash"
        return prof + f"idf.py -p {port} build flash"   # buildflash: 显式先编译再烧

    def _tool_worker(self, kind, cmd):
        label = TOOL_LABEL[kind]
        self.q.put(("MONMSG", f"=== 开始{label}  (cwd={PROJECT_ROOT}) ==="))
        try:
            flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
            proc = subprocess.Popen(
                ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", cmd],
                cwd=PROJECT_ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                text=True, encoding="utf-8", errors="replace", bufsize=1, creationflags=flags)
            for line in proc.stdout:
                self.q.put(("MONMSG", line.rstrip("\r\n")))
            proc.wait()
            rc = proc.returncode
            self.q.put(("MONMSG", f"=== {label}{'成功' if rc == 0 else '失败'} (退出码 {rc}) ==="))
        except Exception as e:
            self.q.put(("MONMSG", f"!! {label} 启动失败: {e}"))
        self.q.put(("TOOLDONE", None))

    def _on_tool_done(self):
        self._tool_running = False
        self._set_tool_buttons(True)
        self.connect_btn.config(state=tk.NORMAL)
        if self._tool_reconnect:
            self._tool_reconnect = False
            self._emit_monitor("=== 烧录结束, 重新连接串口 ===")
            self._start()

    def _set_tool_buttons(self, enabled):
        st = tk.NORMAL if enabled else tk.DISABLED
        for name in ("build_btn", "flash_btn", "bf_btn"):
            b = getattr(self, name, None)
            if b is not None:
                try:
                    b.config(state=st)
                except Exception:
                    pass

    # ================================================================ 发送面板
    def _cmd_file(self):
        return os.path.join(app_dir(), "commands.json")

    def _seed_default_commands(self, path):
        """首次运行(exe 旁无 commands.json)时, 用打包进 exe 的初始版本创建一份。
        这样只需分发单个 exe: 运行后自动在 exe 旁生成可编辑的 commands.json。"""
        src = resource_path("commands.json")
        try:
            if os.path.abspath(src) == os.path.abspath(path):
                return   # 源码模式下二者同一文件, 无需 seed
            if os.path.exists(src):
                shutil.copyfile(src, path)
        except Exception:
            pass

    def _load_commands(self):
        path = self._cmd_file()
        if not os.path.exists(path):
            self._seed_default_commands(path)
        try:
            with open(path, encoding="utf-8") as f:
                self.commands = json.load(f)
        except Exception:
            self.commands = []
        for c in self.commands:
            c.setdefault("label", "")
            c.setdefault("hex", True)
            c.setdefault("data", "")
            c.setdefault("delay_ms", 1000)
            c.setdefault("loop", True)

    def _save_commands(self):
        self._sync_rows_to_commands()
        try:
            with open(self._cmd_file(), "w", encoding="utf-8") as f:
                json.dump(self.commands, f, ensure_ascii=False, indent=2)
            self._emit_monitor(f"命令已保存 ({len(self.commands)} 条) -> commands.json")
        except Exception as e:
            self._emit_monitor(f"!! 保存命令失败: {e}")

    # --- 发送 (可被主线程或循环线程调用; 日志经队列回主线程, 保证线程安全) ---
    def _log_tx(self, msg):
        self.q.put(("MONMSG", msg))

    def _parse_tx(self, data_str, is_hex, append_crlf=False):
        if is_hex:
            hexs = re.sub(r"[\s,]+", "", data_str)
            if len(hexs) == 0:
                raise ValueError("空数据")
            if len(hexs) % 2 != 0:
                raise ValueError("HEX 位数为奇数")
            return bytes.fromhex(hexs)
        b = data_str.encode("utf-8")
        if append_crlf:
            b += b"\r\n"
        return b

    def _tx(self, data_str, is_hex, append_crlf=False):
        if self._lota_running:
            self._log_tx("!! US673 串口烧录进行中, 暂停其它发送")
            return False
        if not (self.ser and self.connected):
            self._log_tx("!! 未连接, 无法发送")
            return False
        try:
            payload = self._parse_tx(data_str, is_hex, append_crlf)
        except Exception as e:
            self._log_tx(f"!! 数据解析失败: {e}  [{data_str}]")
            return False
        try:
            self.ser.write(payload)
        except Exception as e:
            self._log_tx(f"!! 发送失败: {e}")
            return False
        self._log_tx("PC-TX> " + (payload.hex(" ").upper() if is_hex else data_str))
        return True

    def _build_send_panel(self, container):
        def mkbtn(parent, text, cmd, width=6):
            return tk.Button(parent, text=text, command=cmd, width=width,
                             bg=BTN_BG, fg=FG_COLOR, activebackground=BTN_ACTIVE,
                             activeforeground=FG_COLOR, relief=tk.FLAT, bd=0,
                             highlightthickness=0, cursor="hand2")

        # 自由发送
        free = tk.Frame(container, bg=PANEL_BG, padx=6, pady=6)
        free.pack(fill=tk.X)
        tk.Label(free, text="自由发送:", bg=PANEL_BG, fg=FG_COLOR).pack(side=tk.LEFT)
        ent = tk.Entry(free, textvariable=self.free_send_var, bg=ENTRY_BG, fg=FG_COLOR,
                       insertbackground=FG_COLOR, relief=tk.FLAT, highlightthickness=1,
                       highlightbackground="#555", highlightcolor=SEL_BG)
        ent.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=4, ipady=2)
        ent.bind("<Return>", lambda e: self._send_free())
        tk.Checkbutton(free, text="HEX", variable=self.hex_send_var, fg=FG_COLOR, bg=PANEL_BG,
                       activebackground=PANEL_BG, activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT, padx=(6, 0))
        tk.Checkbutton(free, text="加\\r\\n", variable=self.crlf_var, fg=FG_COLOR, bg=PANEL_BG,
                       activebackground=PANEL_BG, activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT)
        tk.Button(free, text="发 送", command=self._send_free, width=8,
                  bg=SEND_BG, fg="white", activebackground=SEND_ACTIVE, activeforeground="white",
                  relief=tk.FLAT, bd=0, highlightthickness=0, cursor="hand2",
                  font=("", 11, "bold")).pack(side=tk.LEFT, padx=4, ipady=2)

        # 表头
        hdr = tk.Frame(container, bg=PANEL_BG, padx=6)
        hdr.pack(fill=tk.X)
        for text, w in (("循环", 4), ("HEX", 4), ("数据", 34), ("备注", 14), ("延时ms", 7), ("", 8)):
            tk.Label(hdr, text=text, bg=PANEL_BG, fg="#aaaaaa", width=w, anchor=tk.W).pack(side=tk.LEFT, padx=1)

        # US673 串口烧录面板 + 底部控制行: 先以 side=BOTTOM 锚到底部, 命令表(mid)最后 expand 吃中间剩余空间。
        # 否则 expand 的命令表会抢占空间, 窗口一矮就把底部烧录面板/"开始烧录"按钮挤出可视区(同状态栏"先pack到底"套路)。
        self._build_lota_panel(container, mkbtn)

        # 可滚动命令表 (frame 先建好, 最后再 pack, 见上方顺序说明)
        mid = tk.Frame(container, bg=BG_COLOR)
        canvas = tk.Canvas(mid, bg=BG_COLOR, highlightthickness=0)
        vsb = ttk.Scrollbar(mid, orient="vertical", command=canvas.yview)
        self.cmd_inner = tk.Frame(canvas, bg=BG_COLOR)
        self.cmd_inner.bind("<Configure>", lambda e: canvas.configure(scrollregion=canvas.bbox("all")))
        canvas.create_window((0, 0), window=self.cmd_inner, anchor="nw")
        canvas.configure(yscrollcommand=vsb.set)
        canvas.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        vsb.pack(side=tk.RIGHT, fill=tk.Y)
        self._cmd_canvas = canvas
        canvas.bind_all("<MouseWheel>", self._on_cmd_wheel)

        # 底部控制 (side=BOTTOM 锚在 US673 烧录面板之上)
        bottom = tk.Frame(container, bg=PANEL_BG, padx=6, pady=6)
        bottom.pack(fill=tk.X, side=tk.BOTTOM)
        mkbtn(bottom, "＋添加", self._add_cmd_row, width=6).pack(side=tk.LEFT)
        mkbtn(bottom, "保存", self._save_commands, width=6).pack(side=tk.LEFT, padx=4)
        mkbtn(bottom, "导入ini", self._import_ini, width=7).pack(side=tk.LEFT)
        self.loop_btn = tk.Button(bottom, text="循环发送", command=self._toggle_loop, width=10,
                                  bg=LOOP_BG, fg="white", activebackground=LOOP_ACTIVE,
                                  activeforeground="white", relief=tk.FLAT, bd=0,
                                  highlightthickness=0, cursor="hand2", font=("", 10, "bold"))
        self.loop_btn.pack(side=tk.RIGHT)
        tk.Label(bottom, text="(循环: 按勾选顺序+各自延时反复发)", bg=PANEL_BG,
                 fg="#888888").pack(side=tk.RIGHT, padx=6)

        # 命令表最后 pack: free/hdr 占顶、lota/bottom 已占底, mid 用 expand 吃掉中间剩余空间
        mid.pack(fill=tk.BOTH, expand=True, padx=6, pady=2)

        # 填充行
        self.cmd_rows = []
        for c in self.commands:
            self._make_row(c)

    def _build_lota_panel(self, container, mkbtn):
        lota = tk.Frame(container, bg=PANEL_BG, padx=6, pady=6)
        lota.pack(fill=tk.X, side=tk.BOTTOM)

        title = tk.Frame(lota, bg=PANEL_BG)
        title.pack(fill=tk.X)
        tk.Label(title, text="US673 串口烧录", bg=PANEL_BG, fg="#ffc06e",
                 font=("", 10, "bold")).pack(side=tk.LEFT)
        tk.Label(title, text="(选 *_ota.bin, 经原生USB推给ESP32写分区再升级US673)",
                 bg=PANEL_BG, fg="#888888").pack(side=tk.LEFT, padx=6)

        frow = tk.Frame(lota, bg=PANEL_BG)
        frow.pack(fill=tk.X, pady=(4, 0))
        mkbtn(frow, "选择固件", self._lota_choose_file, width=8).pack(side=tk.LEFT)
        # 按钮先 side=RIGHT 锚右占位, 文件名 Label 最后 side=LEFT+expand 填中间(长名自动裁切);
        # 否则长文件名把 Label 请求宽度撑大, 排在其后的按钮会被挤出右边看不见。
        self._lota_cancel_btn = mkbtn(frow, "取消", self._lota_on_cancel, width=5)
        self._lota_cancel_btn.config(state=tk.DISABLED)
        self._lota_cancel_btn.pack(side=tk.RIGHT)
        self._lota_start_btn = tk.Button(
            frow, text="开始烧录", command=self._lota_start, width=8,
            bg=TOOL_BG, fg="white", activebackground=TOOL_ACTIVE, activeforeground="white",
            relief=tk.FLAT, bd=0, highlightthickness=0, cursor="hand2", font=("", 10, "bold"))
        self._lota_start_btn.pack(side=tk.RIGHT, padx=2)
        self._lota_file_lbl = tk.Label(frow, text="(未选择 *_ota.bin)", bg=PANEL_BG,
                                       fg="#888888", anchor="w")
        self._lota_file_lbl.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=6)

        b1 = tk.Frame(lota, bg=PANEL_BG)
        b1.pack(fill=tk.X, pady=(4, 0))
        tk.Label(b1, text="PC→ESP32", bg=PANEL_BG, fg=FG_COLOR, width=11,
                 anchor="w").pack(side=tk.LEFT)
        self._lota_bar1 = ttk.Progressbar(b1, style="LOTA.Horizontal.TProgressbar",
                                          maximum=100, length=280)
        self._lota_bar1.pack(side=tk.LEFT, fill=tk.X, expand=True)

        b2 = tk.Frame(lota, bg=PANEL_BG)
        b2.pack(fill=tk.X, pady=(2, 0))
        tk.Label(b2, text="ESP32→US673", bg=PANEL_BG, fg=FG_COLOR, width=11,
                 anchor="w").pack(side=tk.LEFT)
        self._lota_bar2 = ttk.Progressbar(b2, style="LOTA.Horizontal.TProgressbar",
                                          maximum=100, length=280)
        self._lota_bar2.pack(side=tk.LEFT, fill=tk.X, expand=True)

        self._lota_status = tk.Label(lota, text="就绪", bg=PANEL_BG, fg="#aaaaaa", anchor="w")
        self._lota_status.pack(fill=tk.X, pady=(4, 0))

    # ---- US673 串口烧录: 帧构造 / 线程安全 UI / worker ----
    def _lota_frame(self, aid, payload=b""):
        """按 AT 帧格式拼帧: 41 54 00 01 <aid BE> <len BE> <payload> <cksum>。
        cksum = 除校验字节外所有字节求和 & 0xFF (与 ESP32 calculate_checksum 一致)。"""
        n = len(payload)
        body = bytes([0x41, 0x54, 0x00, 0x01,
                      (aid >> 8) & 0xFF, aid & 0xFF,
                      (n >> 8) & 0xFF, n & 0xFF]) + payload
        return body + bytes([sum(body) & 0xFF])

    def _lota_ui(self, item):
        """worker 线程 -> 主线程: 更新进度条/状态/收尾 (勿在工作线程碰 tk 控件)。"""
        self.q.put(("LOTA", item))

    def _on_lota_ui(self, item):
        key, val = item
        if key == "bar1":
            self._lota_bar1["value"] = val
        elif key == "bar2":
            self._lota_bar2["value"] = val
        elif key == "status":
            self._lota_status.config(text=val)
            self._emit_monitor(f">> LOTA: {val}")
        elif key == "done":
            self._lota_running = False
            self._lota_q = None
            self._lota_start_btn.config(state=tk.NORMAL)
            self._lota_cancel_btn.config(state=tk.DISABLED)
            self._set_tool_buttons(True)
            self.connect_btn.config(state=tk.NORMAL)
            self._emit_monitor("=== US673 串口烧录结束 (%s) ===" % ("成功" if val else "失败/中止"))

    def _lota_choose_file(self):
        path = filedialog.askopenfilename(
            title="选择 US673 固件 (*_ota.bin)",
            filetypes=[("US673 OTA bin", "*_ota.bin"), ("bin", "*.bin"), ("all", "*.*")])
        if path:
            self._lota_file = path
            self._lota_file_lbl.config(text=os.path.basename(path), fg=FG_COLOR)

    def _lota_start(self):
        if self._lota_running:
            return
        if self._tool_running:
            self._emit_monitor("!! 有编译/烧录任务在运行, 请稍候")
            return
        if not (self.ser and self.connected):
            self._emit_monitor("!! 未连接, 无法烧录 US673")
            return
        if not self._lota_file or not os.path.exists(self._lota_file):
            self._emit_monitor("!! 请先选择 US673 固件 (*_ota.bin)")
            return
        self._lota_running = True
        self._lota_cancel.clear()
        self._lota_q = queue.Queue()
        self._lota_start_btn.config(state=tk.DISABLED)
        self._lota_cancel_btn.config(state=tk.NORMAL)
        self._set_tool_buttons(False)
        self.connect_btn.config(state=tk.DISABLED)
        self._lota_bar1["value"] = 0
        self._lota_bar2["value"] = 0
        threading.Thread(target=self._lota_worker, args=(self._lota_file,), daemon=True).start()

    def _lota_on_cancel(self):
        if self._lota_running:
            self._lota_cancel.set()
            self._emit_monitor("=== 请求取消 US673 烧录 ===")

    def _lota_send(self, aid, payload):
        if not (self.ser and self.connected):
            self._lota_ui(("status", "!! 未连接, 无法发送"))
            return False
        try:
            self.ser.write(self._lota_frame(aid, payload))
        except Exception as e:
            self._lota_ui(("status", f"!! 发送失败: {e}"))
            return False
        return True

    def _lota_wait(self, pred, timeout):
        """从 _lota_q 等到满足 pred 的日志行, 返回该行; 超时/取消返回 None。"""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if self._lota_cancel.is_set():
                return None
            try:
                line = self._lota_q.get(timeout=0.1)
            except queue.Empty:
                continue
            if pred(line):
                return line
        return None

    def _lota_worker(self, path):
        try:
            with open(path, "rb") as f:
                fw = f.read()
        except Exception as e:
            self._lota_ui(("status", f"读文件失败: {e}"))
            self._lota_ui(("done", False))
            return
        size = len(fw)
        if size == 0:
            self._lota_ui(("status", "固件为空"))
            self._lota_ui(("done", False))
            return
        if size > LOTA_MAX_SIZE:
            self._lota_ui(("status", f"固件 {size}B 超过分区上限 {LOTA_MAX_SIZE}B"))
            self._lota_ui(("done", False))
            return
        md5 = hashlib.md5(fw).digest()

        # 1) BEGIN: size(4B小端) + md5(16B原始)
        #    首次可能因"上次烧录中途退出"留下的半截帧卡在 ESP32 接收器里而无响应; ESP32 ~1.5s 内会
        #    冲刷残帧自愈, 故首次超时后自动重发一次 BEGIN(此时其缓冲已干净)。
        self._lota_ui(("status", f"BEGIN size={size} md5={md5.hex()}"))
        begin_ok = False
        line = None
        for attempt in range(2):
            if self._lota_cancel.is_set():
                self._lota_ui(("status", "已取消"))
                self._lota_ui(("done", False))
                return
            if not self._lota_send(LOTA_AID_BEGIN, struct.pack("<I", size) + md5):
                self._lota_ui(("done", False))
                return
            line = self._lota_wait(lambda l: "[LOTA] begin" in l, 5.0)
            if line is not None and "begin ok" in line:
                begin_ok = True
                break
            if attempt == 0:
                self._lota_ui(("status", "BEGIN 无响应, 重试(可能上次中断残留, 等设备自愈)…"))
        if not begin_ok:
            self._lota_ui(("status", f"BEGIN 失败: {line or '超时'}"))
            self._lota_ui(("done", False))
            return

        # 2) DATA: 480B 分块, 严格逐帧 ack 定速 (USB-JTAG RX 缓冲小, 不能猛灌)
        #    末包直接发原始不足字节 (不补齐), 与 ESP32 md5 只覆盖固件字节一致; 4字节对齐由 ESP32 处理
        self._lota_ui(("status", "传输中 (PC→ESP32)…"))
        seq = 0
        off = 0
        while off < size:
            if self._lota_cancel.is_set():
                self._lota_ui(("status", "已取消"))
                self._lota_ui(("done", False))
                return
            chunk = fw[off:off + LOTA_CHUNK]
            if not self._lota_send(LOTA_AID_DATA, struct.pack("<I", seq) + chunk):
                self._lota_ui(("done", False))
                return
            line = self._lota_wait(
                lambda l, s=seq: (f"[LOTA] ack={s}" in l) or ("[LOTA] data err" in l), 5.0)
            if line is None or "data err" in line:
                self._lota_ui(("status", f"DATA seq={seq} 失败: {line or '超时'}"))
                self._lota_ui(("done", False))
                return
            off += len(chunk)
            seq += 1
            self._lota_ui(("bar1", int(off * 100 / size)))

        # 3) END: 空 payload, 等设备校验
        self._lota_ui(("status", "发送 END, 等待校验…"))
        if not self._lota_send(LOTA_AID_END, b""):
            self._lota_ui(("done", False))
            return
        line = self._lota_wait(lambda l: "[LOTA] verify" in l, 10.0)
        if line is None or "verify ok" not in line:
            self._lota_ui(("status", f"校验失败: {line or '超时'}"))
            self._lota_ui(("done", False))
            return
        self._lota_ui(("bar1", 100))
        self._lota_ui(("status", "校验通过, US673 升级中 (ESP32→US673)…"))

        # 4) 阶段2: 复用设备日志 "US673 OTA: N% (x/y)" 更新条2, 直到 success/fail
        pct_re = re.compile(r"US673 OTA:\s*(\d+)%\s*\((\d+)/(\d+)\)")
        end2 = time.monotonic() + 300.0
        while time.monotonic() < end2:
            if self._lota_cancel.is_set():
                self._lota_ui(("status", "US673 升级阶段不可中断, 已停止跟踪"))
                self._lota_ui(("done", False))
                return
            try:
                l = self._lota_q.get(timeout=0.2)
            except queue.Empty:
                continue
            m = pct_re.search(l)
            if m:
                self._lota_ui(("bar2", int(m.group(1))))
                continue
            if "US673 OTA: success!" in l:
                self._lota_ui(("bar2", 100))
                self._lota_ui(("status", "US673 升级成功! 设备即将重启"))
                self._lota_ui(("done", True))
                return
            if ("US673 OTA" in l) and ("fail" in l):
                self._lota_ui(("status", f"US673 升级失败: {l}"))
                self._lota_ui(("done", False))
                return
        self._lota_ui(("status", "US673 升级阶段超时"))
        self._lota_ui(("done", False))

    def _on_cmd_wheel(self, e):
        cv = getattr(self, "_cmd_canvas", None)
        if cv is None or not cv.winfo_exists():
            return
        # 仅当指针在命令表区域内才滚动命令表, 否则让日志区正常滚动
        x, y = cv.winfo_rootx(), cv.winfo_rooty()
        if x <= e.x_root <= x + cv.winfo_width() and y <= e.y_root <= y + cv.winfo_height():
            cv.yview_scroll(int(-e.delta / 120), "units")
            return "break"

    def _make_row(self, c):
        row = tk.Frame(self.cmd_inner, bg=BG_COLOR)
        row.pack(fill=tk.X, pady=1)
        loop_v = tk.BooleanVar(value=bool(c.get("loop", True)))
        hex_v = tk.BooleanVar(value=bool(c.get("hex", True)))
        tk.Checkbutton(row, variable=loop_v, bg=BG_COLOR, activebackground=BG_COLOR,
                       selectcolor=BTN_BG, highlightthickness=0, bd=0, width=3).pack(side=tk.LEFT, padx=1)
        tk.Checkbutton(row, variable=hex_v, bg=BG_COLOR, activebackground=BG_COLOR,
                       selectcolor=BTN_BG, highlightthickness=0, bd=0, width=3).pack(side=tk.LEFT, padx=1)
        data_e = tk.Entry(row, width=34, bg=ENTRY_BG, fg=FG_COLOR, insertbackground=FG_COLOR,
                          relief=tk.FLAT, highlightthickness=1, highlightbackground="#444")
        data_e.insert(0, c.get("data", ""))
        data_e.pack(side=tk.LEFT, padx=1)
        label_e = tk.Entry(row, width=14, bg=ENTRY_BG, fg=FG_COLOR, insertbackground=FG_COLOR,
                           relief=tk.FLAT, highlightthickness=1, highlightbackground="#444")
        label_e.insert(0, c.get("label", ""))
        label_e.pack(side=tk.LEFT, padx=1)
        delay_e = tk.Entry(row, width=7, bg=ENTRY_BG, fg=FG_COLOR, insertbackground=FG_COLOR,
                           relief=tk.FLAT, highlightthickness=1, highlightbackground="#444")
        delay_e.insert(0, str(c.get("delay_ms", 1000)))
        delay_e.pack(side=tk.LEFT, padx=1)
        rd = {"loop": loop_v, "hex": hex_v, "data": data_e, "label": label_e,
              "delay": delay_e, "frame": row}
        tk.Button(row, text="发送", width=6, bg=SEND_BG, fg="white", relief=tk.FLAT, bd=0,
                  activebackground=SEND_ACTIVE, activeforeground="white", cursor="hand2",
                  font=("", 10, "bold"), command=lambda r=rd: self._send_row(r)).pack(side=tk.LEFT, padx=2)
        tk.Button(row, text="✕", width=2, bg=BTN_BG, fg="#ff8585", relief=tk.FLAT, bd=0,
                  activebackground=BTN_ACTIVE, cursor="hand2",
                  command=lambda r=rd: self._delete_row(r)).pack(side=tk.LEFT)
        self.cmd_rows.append(rd)
        return rd

    def _add_cmd_row(self):
        self._make_row({"label": "", "hex": True, "data": "", "delay_ms": 1000, "loop": False})

    def _delete_row(self, rd):
        rd["frame"].destroy()
        if rd in self.cmd_rows:
            self.cmd_rows.remove(rd)

    def _sync_rows_to_commands(self):
        if not self.cmd_rows:
            return
        cmds = []
        for r in self.cmd_rows:
            try:
                delay = int(r["delay"].get())
            except ValueError:
                delay = 1000
            cmds.append({
                "label": r["label"].get(),
                "hex": bool(r["hex"].get()),
                "data": r["data"].get().strip(),
                "delay_ms": delay,
                "loop": bool(r["loop"].get()),
            })
        self.commands = cmds

    def _send_free(self):
        self._tx(self.free_send_var.get(), self.hex_send_var.get(), self.crlf_var.get())

    def _send_row(self, rd):
        self._tx(rd["data"].get().strip(), bool(rd["hex"].get()))

    def _toggle_loop(self):
        if self.loop_flag.is_set():
            self.loop_flag.clear()
            self.loop_btn.config(text="循环发送")
        else:
            self._sync_rows_to_commands()
            if not (self.ser and self.connected):
                self._emit_monitor("!! 未连接, 无法循环发送")
                return
            self.loop_flag.set()
            self.loop_btn.config(text="停止循环")
            threading.Thread(target=self._loop_worker, daemon=True).start()

    def _loop_worker(self):
        while self.loop_flag.is_set():
            sent_any = False
            for c in self.commands:
                if not self.loop_flag.is_set():
                    break
                if not c.get("loop", False) or not c.get("data", "").strip():
                    continue
                sent_any = True
                self._tx(c["data"], c.get("hex", True))
                end = time.monotonic() + max(0, c.get("delay_ms", 1000)) / 1000.0
                while time.monotonic() < end and self.loop_flag.is_set():
                    time.sleep(0.02)
            if not sent_any:      # 没有勾选任何循环项, 避免空转
                self._log_tx("!! 无勾选'循环'的命令, 已停止")
                self.loop_flag.clear()
                break
        # 通知主线程复位按钮(勿在工作线程碰tk控件)
        self.q.put(("LOOPSTOP", None))

    def _import_ini(self):
        path = filedialog.askopenfilename(
            title="选择 sscom ini", filetypes=[("ini", "*.ini"), ("all", "*.*")])
        if not path:
            return
        try:
            raw = open(path, "rb").read()
            txt = raw.decode("gbk", "replace")
            meta, data = {}, {}
            for line in txt.splitlines():
                m = re.match(r"^N(\d+)=(.*)$", line.strip())
                if not m:
                    continue
                n = int(m.group(1)); rest = m.group(2)
                if n > 100:
                    p = rest.split(",", 2)
                    if len(p) >= 3:
                        meta[n - 100] = (p[1].strip(), p[2].strip())
                else:
                    p = rest.split(",", 1)
                    if len(p) >= 2:
                        data[n] = (p[0].strip().upper() == "H", p[1].strip())
            n_new = 0
            for idx in sorted(set(meta) & set(data)):
                label, delay = meta[idx]
                is_hex, payload = data[idx]
                if not payload.strip():
                    continue
                self._make_row({"label": label, "hex": is_hex, "data": payload,
                                "delay_ms": int(delay) if delay.isdigit() else 1000, "loop": True})
                n_new += 1
            self._emit_monitor(f"从 ini 导入 {n_new} 条命令 (记得点'保存')")
        except Exception as e:
            self._emit_monitor(f"!! 导入 ini 失败: {e}")


if __name__ == "__main__":
    SerialMonitor().mainloop()
