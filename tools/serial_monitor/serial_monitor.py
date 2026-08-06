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
from collections import deque

import tkinter as tk
from tkinter import ttk, filedialog, messagebox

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
XMODEM_LOG_MAX_LINES = 1500       # XModem 接收日志框最多保留行数 (大固件长传会刷上千行, 必须裁剪)
# ESP32 端断点续传重连窗口最长 60s (STREAM_GET_TIMEOUT_MS), 本端无数据容忍必须更长,
# 否则 ESP32 还在等重连, PC 端先报"传输中断"放弃 -> 大固件升级必断。120s 留足余量。
XMODEM_IDLE_TIMEOUT_S = 120
# 日志刷新帧率: 活跃时 ~50Hz(每帧只追加少量行, see(END) 步进更小, 滚动更丝滑; flush+重绘<2ms 撑得住);
# 无数据时降到 ~10Hz, 挂机省 CPU(下一批日志最多迟 ~100ms 开始刷, 基本无感)。
REFRESH_MS = 20
IDLE_REFRESH_MS = 100
# 渲染节拍: 脏帧的 idle 绘制(视口在底部时全量折行布局)实测 ~100-150ms, 与批量大小无关 ——
# 每帧都插 = 每帧都付 = 帧率塌到 5-8fps (日志一多就卡)。故跟随模式按 [行数 | 时间] 双阈值
# 攒批: 攒够 FLUSH_MIN_LINES 行且距上次 ≥FLUSH_MIN_S 才刷, 或距上次 ≥FLUSH_MAX_S 强制刷。
# 低速率(≤300行/s)时 ~1.7Hz 刷新, CPU ~20%; 高速率下限频 ~6.7Hz。
# 上滚阅读中降到 ~1Hz: 期间布局保持干净, 滚动事件只花 ~2-7ms; 否则每个滚动事件
# 付一次全量布局 = "滑动困难"的根源。
FLUSH_MIN_LINES = 400
FLUSH_MIN_S = 0.15
FLUSH_MAX_S = 0.6
FLUSH_READ_INTERVAL_S = 1.0
# 状态栏刷新限频: rx 计数每帧都变, 每帧 set 标签会触发整窗重绘 (~100ms/次, 见
# _update_status 注释), 是可见窗口帧率塌陷的元凶之一; 2Hz 刷新感知无差。
STATUS_INTERVAL_S = 0.5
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
MON_COLOR = "#f6e27a"   # 工具自身提示 (连接/断开/等待) - 亮金黄
BG_COLOR = "#242424"    # 主日志区底: 终端暗灰
FG_COLOR = "#d7e8ee"    # 默认前景: 冷白偏青
MUTED_FG = "#9ab2bd"    # 次要文字 (提示/占位)

# TUI 风格配色 (暗灰底 + 青色标题条 + 蓝青边框)
PANEL_BG = "#2b2b2b"    # 工具栏/卡片底
CARD_BG = "#252a2b"     # 卡片内底 (产测/MCU 页分区)
BTN_BG = "#35383a"      # 按钮底: 与面板拉开
BTN_ACTIVE = "#42575c"  # 按钮悬停/按下
BTN_FG = "#d7e8ee"      # 按钮字
ENTRY_BG = "#1f2223"    # 输入框/下拉框底
ENTRY_BORDER = "#6fa8dc"  # 输入框/卡片边框
ENTRY_BORDER_FOCUS = "#63d7d9"  # 输入框聚焦边框 (主题青)
SEL_BG = "#2d6f8f"      # 选中高亮: 深蓝青

# 主界面切换标签栏配色 (调试 / 产测 / 音频 / MCU升级测试 / 升级)
HEADER_BG = "#63d7d9"     # 顶部 TUI 标题条
HEADER_FG = "#1f2526"
TAB_BAR_BG = "#202020"    # 标签栏底
TAB_BG = "#2b2b2b"        # 非激活标签底
TAB_ACTIVE_BG = "#63d7d9"  # 激活标签底
TAB_FG = "#9ab2bd"        # 非激活标签字
TAB_ACTIVE_FG = "#1f2526" # 激活标签字
TAB_ACCENT = "#8fd7ff"    # 激活标签底部高亮条
STATUS_BG = "#6fa8dc"     # 底部状态条
STATUS_FG = "#1f2526"

# 搜索高亮 (背景色, 叠加在等级前景色之上)
SEARCH_BG = "#5a4a00"       # 所有匹配: 暗橄榄底
SEARCH_CUR_BG = "#ffd24d"   # 当前匹配: 亮金底 (跳转定位处)
SEARCH_CUR_FG = "#000000"
# 数字键 1~9 自定义高亮槽的背景色 (前景统一黑, 保证可读)
HL_SLOT_COLORS = {
    1: "#ffd54f", 2: "#4dd0e1", 3: "#81c784", 4: "#ffb74d", 5: "#f48fb1",
    6: "#b39ddb", 7: "#e57373", 8: "#dce775", 9: "#64b5f6",
}
HL_SLOT_FG = "#000000"
SEARCH_DEBOUNCE_MS = 200    # 搜索输入防抖 (键入停顿后才应用, 避免逐键重渲染卡顿)

# 主操作按钮醒目配色 (青色主操作)
SEND_BG = "#63d7d9"      # 发送/启动: 主题青
SEND_ACTIVE = "#7ee7e9"
LOOP_BG = "#caa24a"      # 循环发送: 琥珀, 与主操作区分
LOOP_ACTIVE = "#ddb85c"

# 编译/烧录按钮 & 命令
TOOL_BG = "#6fa8dc"      # 编译/烧录按钮: 蓝青
TOOL_ACTIVE = "#8fd7ff"

# ── 间距系统: 8pt 网格 (garden-skills craft-quality 纪律: 同类元素间距必须同档) ──
SP_1 = 4    # 紧凑: 控件内文字与边、相邻小控件
SP_2 = 8    # 常规: 控件间默认间距
SP_3 = 12   # 区块: 同区组内分块
SP_4 = 16   # 分区: 不同功能区之间
SP_5 = 24   # 大留白: 页面级分区

# ── 字体层级 (≤2 family: 等宽 Consolas 用于日志/数据, 系统无衬线用于标签/按钮) ──
# 档位: 10(次要标注) / 11(正文) / 13(强调值) / 20(占位大标题) / 28(数值显示)
FONT_UI = ""                       # 系统默认无衬线 (标签/按钮/复选框)
FONT_MONO = "Consolas"             # 等宽 (日志/状态栏/端口名)
F_LABEL = (FONT_UI, 10, "bold")     # 次要标注 (端口:/波特率:)
F_BODY = (FONT_UI, 11)              # 正文标签
F_BODY_B = (FONT_UI, 11, "bold")    # 强调标签
F_VALUE = (FONT_UI, 13, "bold")     # 数值 (增益值)
F_BIG = (FONT_UI, 20, "bold")       # 占位页大标题
F_HUGE = (FONT_UI, 28, "bold")      # 音量大数值
F_LOG = (FONT_MONO, 11)             # 日志正文
F_LOG_B = (FONT_MONO, 11, "bold")   # 日志标题/状态栏
F_TAB = (FONT_MONO, 11, "bold")     # 顶部标签
F_TOOL = (FONT_UI, 10, "bold")     # 工具栏小按钮
F_TREE_H = (FONT_UI, 10, "bold")   # 表头

# ── 4 个精品主题 (每个对应一个真实设计流派, 配色纪律: 1 主色 + 1 辅色 + 灰阶 4 层) ──
# linear_noir   — Linear 暖黑:   近黑暖底 + 发丝边框 + 单一紫色强调 (<5% 像素)
# bloomberg     — Bloomberg 终端: 深海军蓝 + 琥珀主色 + 0 圆角 + 多窗格发丝分隔
# tufte_paper   — Tufte 纸感:    暖纸底 + 墨色 + 仅 2 数据色 (浅色护眼)
# raycast_glass — Raycast 玻璃:  炭灰 + 半透面 + 红色强调 + 软圆角
DEFAULT_THEME = "linear_noir"
THEMES = {
    "linear_noir": {
        "label": "Linear 暖黑",
        "colors": {
            # 灰阶 4 层 (暖黑系, 非纯黑)
            "MON_COLOR": "#c9b6ff", "BG_COLOR": "#08090a", "FG_COLOR": "#f7f8f8", "MUTED_FG": "#6b7280",
            "PANEL_BG": "#16171c", "CARD_BG": "#1e1f25", "BTN_BG": "#26272e", "BTN_ACTIVE": "#2e2f37",
            "BTN_FG": "#f7f8f8", "ENTRY_BG": "#16171c", "ENTRY_BORDER": "#26272e", "ENTRY_BORDER_FOCUS": "#5e6ad2",
            "SEL_BG": "#2a2b33",
            # 日志等级色 (深底亮字)
            "LEVEL_COLOR": {"V": "#b5bcc2", "D": "#9cc9ff", "I": "#8ae68a", "W": "#ffc06e", "E": "#ff8585", "RAW": "#ededed"},
            # 标签栏: 暖黑底, 激活用紫色强调 (唯一饱和色)
            "HEADER_BG": "#16171c", "HEADER_FG": "#f7f8f8", "TAB_BAR_BG": "#0d0e10",
            "TAB_BG": "#0d0e10", "TAB_ACTIVE_BG": "#1e1f25", "TAB_FG": "#9ca3af", "TAB_ACTIVE_FG": "#f7f8f8",
            "TAB_ACCENT": "#5e6ad2", "STATUS_BG": "#16171c", "STATUS_FG": "#9ca3af",
            # 操作色: 主操作=紫, 工具=紫浅, 循环=琥珀 (与主色区分)
            "SEND_BG": "#5e6ad2", "SEND_ACTIVE": "#7178de", "LOOP_BG": "#a88f4a", "LOOP_ACTIVE": "#bfa363",
            "TOOL_BG": "#3a3b42", "TOOL_ACTIVE": "#4a4b54",
        },
    },
    "bloomberg": {
        "label": "Bloomberg 终端",
        "colors": {
            # 灰阶: 深海军蓝系
            "MON_COLOR": "#ffa02f", "BG_COLOR": "#0a0e1a", "FG_COLOR": "#e8ecf4", "MUTED_FG": "#5e6680",
            "PANEL_BG": "#11172a", "CARD_BG": "#1a2138", "BTN_BG": "#1a2138", "BTN_ACTIVE": "#243049",
            "BTN_FG": "#e8ecf4", "ENTRY_BG": "#0a0e1a", "ENTRY_BORDER": "#2a3050", "ENTRY_BORDER_FOCUS": "#ffa02f",
            "SEL_BG": "#2a3050",
            # 日志等级色 (深蓝底, 琥珀为签名色)
            "LEVEL_COLOR": {"V": "#8a93b5", "D": "#7fb0e8", "I": "#5fd0a0", "W": "#ffa02f", "E": "#ff6b5e", "RAW": "#e8ecf4"},
            # 标签栏: 海军蓝底, 激活=琥珀 (Bloomberg 签名色)
            "HEADER_BG": "#11172a", "HEADER_FG": "#ffa02f", "TAB_BAR_BG": "#070a13",
            "TAB_BG": "#070a13", "TAB_ACTIVE_BG": "#1a2138", "TAB_FG": "#5e6680", "TAB_ACTIVE_FG": "#ffa02f",
            "TAB_ACCENT": "#ffa02f", "STATUS_BG": "#11172a", "STATUS_FG": "#ffa02f",
            # 操作色: 主操作=琥珀, 工具=琥珀浅, 循环=绿 (Bloomberg 涨色)
            "SEND_BG": "#ffa02f", "SEND_ACTIVE": "#ffb35e", "LOOP_BG": "#00b96b", "LOOP_ACTIVE": "#1dc97f",
            "TOOL_BG": "#2a3050", "TOOL_ACTIVE": "#3a4366",
        },
    },
    "tufte_paper": {
        "label": "Tufte 纸感",
        "colors": {
            # 灰阶: 暖纸系 (浅色主题, 墨色文字)
            "MON_COLOR": "#a6300e", "BG_COLOR": "#fbfaf6", "FG_COLOR": "#1b1b1a", "MUTED_FG": "#5c5550",
            "PANEL_BG": "#f3f0e8", "CARD_BG": "#ede9df", "BTN_BG": "#e3ded1", "BTN_ACTIVE": "#d6d0bf",
            "BTN_FG": "#1b1b1a", "ENTRY_BG": "#ffffff", "ENTRY_BORDER": "#d8d2c2", "ENTRY_BORDER_FOCUS": "#a6300e",
            "SEL_BG": "#d8d2c2",
            # 日志等级色 (浅底深字: 必须用深色系, 亮色在白纸上会看不清)
            "LEVEL_COLOR": {"V": "#8a857d", "D": "#2a5db0", "I": "#1f7a3d", "W": "#9a6b00", "E": "#a6300e", "RAW": "#1b1b1a"},
            # 标签栏: 纸底, 激活=墨色底白字
            "HEADER_BG": "#f3f0e8", "HEADER_FG": "#1b1b1a", "TAB_BAR_BG": "#ede9df",
            "TAB_BG": "#ede9df", "TAB_ACTIVE_BG": "#1b1b1a", "TAB_FG": "#5c5550", "TAB_ACTIVE_FG": "#fbfaf6",
            "TAB_ACCENT": "#a6300e", "STATUS_BG": "#f3f0c8", "STATUS_FG": "#1b1b1a",
            # 操作色: 主操作=暖红 (Tufte 数据色), 工具=冷岩, 循环=暖红浅
            "SEND_BG": "#a6300e", "SEND_ACTIVE": "#c04420", "LOOP_BG": "#3e4a5c", "LOOP_ACTIVE": "#566275",
            "TOOL_BG": "#3e4a5c", "TOOL_ACTIVE": "#566275",
        },
    },
    "raycast_glass": {
        "label": "Raycast 玻璃",
        "colors": {
            # 灰阶: 炭灰带蓝
            "MON_COLOR": "#ff6363", "BG_COLOR": "#0f0f11", "FG_COLOR": "#ffffff", "MUTED_FG": "#b0b3b8",
            "PANEL_BG": "#1a1a1e", "CARD_BG": "#222227", "BTN_BG": "#2a2a30", "BTN_ACTIVE": "#34343c",
            "BTN_FG": "#ffffff", "ENTRY_BG": "#1a1a1e", "ENTRY_BORDER": "#2a2a30", "ENTRY_BORDER_FOCUS": "#ff6363",
            "SEL_BG": "#34343c",
            # 日志等级色 (炭灰底, 红为签名色)
            "LEVEL_COLOR": {"V": "#9a9fa6", "D": "#7fb8e8", "I": "#62d98c", "W": "#ffb35e", "E": "#ff6363", "RAW": "#ffffff"},
            # 标签栏: 炭灰底, 激活=红强调 (Raycast 签名红)
            "HEADER_BG": "#1a1a1e", "HEADER_FG": "#ffffff", "TAB_BAR_BG": "#0c0c0e",
            "TAB_BG": "#0c0c0e", "TAB_ACTIVE_BG": "#222227", "TAB_FG": "#b0b3b8", "TAB_ACTIVE_FG": "#ffffff",
            "TAB_ACCENT": "#ff6363", "STATUS_BG": "#1a1a1e", "STATUS_FG": "#b0b3b8",
            # 操作色: 主操作=红, 工具=红浅, 循环=青 (Raycast 扩展色作小面积强调)
            "SEND_BG": "#ff6a6a", "SEND_ACTIVE": "#ff8585", "LOOP_BG": "#4dd0e1", "LOOP_ACTIVE": "#6dd9e8",
            "TOOL_BG": "#34343c", "TOOL_ACTIVE": "#4a4a54",
        },
    },
}
THEME_LABEL_TO_KEY = {v["label"]: k for k, v in THEMES.items()}
THEME_KEYS = list(THEMES.keys())
# 工程根 = tools/serial_monitor 的上两级
PROJECT_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# ESP-IDF PowerShell profile: dot-source 后一次性设好 IDF_PATH/venv/ninja 并提供 idf.py
IDF_PROFILE = r"C:\Espressif\tools\Microsoft.v5.5.4.PowerShell_profile.ps1"
TOOL_LABEL = {"build": "编译", "flash": "烧录", "buildflash": "编译+烧录"}

# US673 串口透传升级: PC 经 ESP32 原生USB 直连 US673 跑 CIAS OTA(参考 docs/cias_ota_tool_gui.py)。
# ESP32 收到进入命令即桥接(静音日志 + 原生USB<->UART2 裸转发), 之后本工具直接说 CIAS 协议烧 US673。
PT_ENTER_AID = 0x0F0B         # AT/spec 进入透传命令(无payload); 对齐 ESP32 PROTOCOL_CMD_US673_PASSTHROUGH
# ---- CIAS 协议(桥接后直连 US673) ----
CIAS_MAGIC = 0x5A5AA5A5
CIAS_VERSION = 0x0001
CIAS_DEF_FILL = 0x12345678
CIAS_HDR_SZ = 16
CIAS_OTA_START = 0x0501
CIAS_OTA_DATA = 0x0502
CIAS_OTA_SUCESS = 0x0503
CIAS_OTA_FAIL = 0x050F
CIAS_OTA_CHECKSUM_ERR = 0x0513
CIAS_OTA_DATA_OK = 0x0514
CIAS_OTA_DATA_FINISH = 0x0515
PT_PKT_SIZE = 1020            # OTA_DATA 载荷 = seq(4B)+data, 须 ≤ CIAS_MAX_DATA_LEN(1024) → data ≤ 1020
PT_RESP_TIMEOUT = 5.0         # 单帧响应超时
PT_FINISH_TIMEOUT = 120.0     # DATA_FINISH 后等 US673 校验/换bank
PT_MAX_RETRY = 100            # 单帧最大重试
PT_MAX_SIZE = 2 * 1024 * 1024
# "退出桥接"魔术字(8B): OTA 收尾后下发, ESP32 转发路径扫到即重启退出桥接, 两端退出同步(对齐
# ESP32 cias_uart_codec.c BRIDGE_EXIT_MAGIC)。防 US673 升级后自重启的裸字节泄露成乱码。
PT_EXIT_MAGIC = bytes([0x5E, 0x71, 0x3D, 0xB0, 0x0B, 0xE1, 0x17, 0x99])

# ---- 产测 (Factory test) AT 命令 (aid); 回包 aid = 请求 aid | 0x8000 ----
FT_RSP_BIT       = 0x8000
FT_FACTORY_RESET = 0x0203   # 恢复出厂设置 (会触发重启, 无回包) — 独立按钮手动触发
FT_ENTER         = 0x0F01   # 进入产测          -> rsp 1B status(0=OK)
FT_WRITE_WIFI    = 0x0F02   # 下发 WiFi         -> rsp 1B status(0=OK, 仅表示参数合法+已发起连接)
FT_READ_VERSION  = 0x0F03   # 查固件版本        -> rsp payload = ASCII 版本串
FT_READ_WIFI     = 0x0F04   # 查 WiFi 连接状态  -> rsp 1B: 0=已连,1=断开,2=连接中,3=失败
FT_AUDIO         = 0x0F06   # 音频测试          -> rsp 1B status; payload[0]: 0=停,1=播1K,2=静音,3=回环
# WiFi 状态字 (at_factory.c factory_wifi_status_t)
FT_WIFI_CONNECTED = 0
FT_WIFI_FAILED    = 3
# 音频测试 mode (仅用回环: 同时驱动 MIC+SPK; 1K 纯播放已不再走产测流程)
FT_AUDIO_STOP = 0x00
FT_AUDIO_LOOP = 0x03
# 固件限值 (at_factory.c: FACTORY_SSID_MAX / FACTORY_PASSWORD_MAX)
FT_SSID_MAX = 31
FT_PWD_MAX  = 63
# 产测支持的最低固件版本 (低于此版本缺 USB-JTAG 回传镜像等改动, 产测无法跑通)
FT_MIN_VERSION     = (2, 1, 1)
FT_MIN_VERSION_STR = "V2.1.1"
# 时序
FT_RESP_TIMEOUT  = 3.0      # 单条命令回包超时 (s)
FT_WIFI_POLL_SEC = 1.0      # WiFi 状态轮询间隔 (s)
FT_WIFI_TIMEOUT  = 30.0     # WiFi 连接总超时 (s)
FT_MANUAL_TIMEOUT = 120.0   # 人工判定超时 (s)


_ANSI_RE = re.compile(r"\x1b\[[0-9;]*m")
# joyinside(旧): [I][...]  |  joyinside(新): I [07-28 01:54:26.338] tag:  |  ESP_LOG: I (12345) tag:
_JOY_RE = re.compile(r"^\[([VDIWE])\]\[")
_JOY2_RE = re.compile(r"^([VDIWE]) \[")
_ESP_RE = re.compile(r"^([VDIWE]) \(\d+\)")


def _now_hms():
    """当前时间 HH:MM:SS (本地)。高频日志路径用: 比 datetime.now().strftime 少一次
    datetime 对象构造与一次 strftime 解析, 热路径上每行省一点。"""
    t = time.time()
    return time.strftime("%H:%M:%S", time.localtime(t))


def _now_hms_ms():
    """当前时间 HH:MM:SS.mmm (本地, 毫秒)。高频日志路径用: 取代
    datetime.now().strftime('%H:%M:%S.%f')[:-3] —— 后者要算 6 位微秒再切片, 这里只取
    整数毫秒拼尾, 省掉微秒格式化与切片两步。"""
    t = time.time()
    return time.strftime("%H:%M:%S", time.localtime(t)) + ".%03d" % int((t * 1000) % 1000)


# XMODEM-CRC16 查表 (多项式 0x1021, 初值 0)。预计算 256 项, 运行时每字节 1 次查表+异或,
# 取代逐位 8 次循环 —— 大固件 (几万包×128B) 接收时 CRC 是热点, 查表快约 8 倍。
_CRC16_XMODEM_TABLE = []
for _b in range(256):
    _c = _b << 8
    for _ in range(8):
        _c = ((_c << 1) ^ 0x1021) & 0xFFFF if _c & 0x8000 else (_c << 1) & 0xFFFF
    _CRC16_XMODEM_TABLE.append(_c)
_CRC16_XMODEM_TABLE = tuple(_CRC16_XMODEM_TABLE)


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
    m = _JOY2_RE.match(line)
    if m:
        return m.group(1)
    m = _ESP_RE.match(line)
    if m:
        return m.group(1)
    return "RAW"


# AT 回包解读: payload 的类型由 commands.json 里每条命令的 fmt 字段给出(数据驱动,
# 以后加命令只改 json 不改本文件)。回包命令字 = 请求命令字 | 0x8000(固件约定)。
def _req_aid_of(data_str, is_hex):
    """从一条 TX 命令的 data 取请求命令字(AT 帧字节 [4:6]); 非 AT 帧返回 None。"""
    if not is_hex:
        return None
    try:
        b = bytes.fromhex(re.sub(r"[\s,]+", "", data_str))
    except ValueError:
        return None
    if len(b) < 8 or b[0] != 0x41 or b[1] != 0x54 or b[2] != 0x00 or b[3] != 0x01:
        return None
    return (b[4] << 8) | b[5]


def fmt_at_payload(payload, kind):
    """按类型把 AT 回包 payload 解读成人类可读串。kind: str / u8 / u16 / u32 /
    status / raw; 缺省或未知走 auto(全可打印→文本, 否则 hex[+十进制])。"""
    n = len(payload)
    if kind == "str":
        return '"' + payload.decode("ascii", "replace") + '"'
    if kind == "u8" and n >= 1:
        return str(payload[0])
    if kind == "u16" and n >= 2:
        return str(int.from_bytes(payload[:2], "big"))
    if kind == "u32" and n >= 4:
        return str(int.from_bytes(payload[:4], "big"))
    if kind == "status" and n >= 1:
        return {0x00: "OK", 0xFF: "FAIL", 0x01: "BAD_ARG"}.get(payload[0], f"0x{payload[0]:02X}")
    if kind == "raw":
        return payload.hex(" ").upper()
    # auto 兜底: 全可打印 -> 文本; 1/2/4 字节 -> 十六进制+十进制; 其它 -> hex
    if n and all(32 <= b < 127 for b in payload):
        return '"' + payload.decode("ascii") + '"'
    if n in (1, 2, 4):
        return f"0x{payload.hex().upper()} ({int.from_bytes(payload, 'big')})"
    return payload.hex(" ").upper()


class SerialMonitor(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title("ESP32 串口日志监视器")
        try:                       # 窗口/任务栏图标 (缺 app.ico 时静默跳过)
            self.iconbitmap(resource_path("app.ico"))
        except Exception:
            pass
        self._center_window(1360, 740)
        # 窗口最小尺寸: 实测窗口 <1000px 时发送面板被压到 408px、数据列仅 156px, 无法操作。
        # 下限 1200x620, 窄屏(<1200 物理宽)时钳制到 屏幕宽-80, 避免最小宽度超出屏幕。
        self.minsize(max(900, min(1200, self.winfo_screenwidth() - 80)), 620)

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

        self.records = deque(maxlen=MEM_MAX_LINES)  # (ts_str, level, text); maxlen 自动丢最旧, 免 O(n) 搬移
        self.pending = []          # 本帧待插入 [(level, text)], drain 末尾一次性刷新
        self.paused = False
        self.rx_count = 0
        self.log_path = None
        self.file_logger = None
        self.file_handler = None   # 当前日志文件 handler, 断开/重连时须 close 释放句柄

        # ── 编译/烧录任务状态 ──
        self._tool_running = False    # 是否有编译/烧录子进程在跑 (互斥)
        self._tool_reconnect = False  # 烧录前主动断开的, 烧完自动重连

        # ── US673 串口透传升级状态 ──
        self._lota_running = False            # 升级进行中 (与编译/烧录/发送互斥)
        self._lota_cancel = threading.Event() # worker 轮询该标志中止
        self._lota_file = None                # 已选固件路径
        self._passthru_active = False         # 桥接激活: reader 改为裸 CIAS 帧解析(而非文本行)
        self._passthru_buf = bytearray()      # reader 线程的 CIAS 帧重组缓冲
        self._ota_resp_queue = queue.Queue()  # reader 解析出的 OTA 响应帧 (cmd,data) 投递给 worker

        # ── 产测状态 ──
        self._factory_running = False              # 产测进行中 (与编译/烧录/发送/OTA 互斥)
        self._factory_cancel = threading.Event()   # worker 轮询该标志中止
        self._factory_resp_queue = queue.Queue()   # reader 投递的 AT 回包 (aid, payload)
        self._factory_manual_evt = threading.Event()  # 人工判定完成信号
        self._factory_manual_result = None            # 人工判定结果 (True/False)
        self.ft_ssid_var = tk.StringVar(value="")
        self.ft_pwd_var = tk.StringVar(value="")
        self._load_factory_cfg()

        # ── 音频页状态 ──
        # reader 解析出音量/gain 回包后投递到此队列, 主线程 _drain_queue 消费 -> 更新右侧状态区。
        # 与 _factory_resp_queue 同模式: 回包统一入口 _emit_at_frame 里按 aid 分发。
        self._audio_state_queue = queue.Queue()

        # ── MCU XModem 升级测试状态 ──
        # 独立于调试页 self.ser 的第二路串口: ESP32 的 UART1 经 USB 转串口单独接到 PC,
        # 与 USB-JTAG 调试口物理不同, 故这里完全独立打开/读取, 不复用主 reader。
        self._xser = None                     # 独立串口对象
        self._xmodem_running = False          # 接收进行中
        self._xmodem_cancel = threading.Event()  # worker 轮询该标志中止
        self._xmodem_gen = 0                  # worker 代际: 启动递增, 退出时只在自己是最新的 gen 才投递 DONE
        self._xmodem_file = None               # 已保存的固件路径 (完成/失败后用于提示)
        self._xmodem_bytes = 0                 # 已接收字节数
        self._xmodem_pkts = 0                  # 已接收成功包数
        self._xmodem_bad = 0                   # CRC/帧错包数
        self._xmodem_last_id = 0              # 上一个成功包序号 (检测跳号/重复)
        self._xmodem_fw_size = 0              # 固件总字节数 (AT 握手解出, 0=未知)
        self._xmodem_total_pkts = 0           # 固件总包数 (由 fw_size 算出, 0=未知)
        self._xmodem_block = 0                # 数据块大小 (首包 SOH=128 / STX=1024 时确定, 0=未知)
        self._xstat_last = ""                 # 上次状态栏文本 (主线程轮询刷新时去重)

        # ── 渲染节流状态 (缩放/最小化更顺滑) ──
        self._visible = True          # 窗口是否可见 (最小化时置 False, 暂停渲染)
        self._last_resize = 0.0       # 最近一次窗口缩放/拖动时刻 (其后 200ms 内暂缓插入)
        self._at_bottom = True        # 视口是否在底部: 上滚置 False 暂停自动跟随, 免每帧强制布局
        self._last_flush_t = 0.0      # 上次真正插入文本的时刻 (渲染节拍限频用)
        self._last_status_t = 0.0     # 上次状态栏刷新时刻 (状态栏限频用)
        # 状态栏分段去重: 各段文本没变就不 set, 免去 20Hz 无谓重绘
        self._last_conn = None        # 上次连接态文本
        self._last_rx = None           # 上次收到行数文本
        self._last_log = None          # 上次日志文件文本
        self._last_pause = None        # 上次暂停标记文本
        self._status_size = 0         # 缓存的日志文件大小
        self._status_size_t = 0.0     # 上次查文件大小的时刻

        self.level_vars = {lv: tk.BooleanVar(value=(lv != "V")) for lv in LEVELS}
        self.autoscroll_var = tk.BooleanVar(value=True)
        self.wrap_var = tk.BooleanVar(value=True)   # 自动换行: 长行折行显示, 免拖横条
        self.reset_on_connect_var = tk.BooleanVar(value=False)  # 默认连接不复位
        self.search_var = tk.StringVar(value="")
        self.only_match_var = tk.BooleanVar(value=False)  # 搜索是否只显示匹配行(旧行为)

        # ── 搜索/高亮状态 ──
        self.hl_terms = {}            # 数字键高亮: slot(1-9) -> term
        self.search_matches = []      # [(start_idx, end_idx)] 当前视图内搜索匹配
        self.search_idx = -1          # 当前定位到第几个匹配
        self._search_after = None     # 搜索防抖 after 句柄

        # ── 发送面板状态 ──
        self.commands = []            # [{label,hex,data,delay_ms,loop}] 命令表数据 = Treeview 数据源
        self.at_rsp_spec = {}         # aid(响应字) -> (名称, fmt类型); 由 commands.json 的 fmt 构建
        self.loop_flag = threading.Event()   # 循环发送运行中
        self.hex_send_var = tk.BooleanVar(value=True)      # 自由发送: HEX
        self.crlf_var = tk.BooleanVar(value=False)         # 自由发送: 文本追加\r\n
        self.free_send_var = tk.StringVar(value="")
        # 命令表编辑区: 选中 Treeview 某行 -> 载入这组变量编辑 -> 改动写回 self.commands + 刷新该行。
        # 表格用单个 Treeview(而非几百个逐行控件), 切窗恢复时整窗重绘从 ~550ms 降到 ~60ms(实测)。
        self.edit_loop_var = tk.BooleanVar(value=False)
        self.edit_hex_var = tk.BooleanVar(value=True)
        self.edit_data_var = tk.StringVar(value="")
        self.edit_label_var = tk.StringVar(value="")
        self.edit_delay_var = tk.StringVar(value="1000")
        self._editing_iid = None      # 当前编辑区对应的行 iid(= commands 索引字符串)
        self._load_commands()

        self.theme_name = self._load_theme_name()
        self.theme_var = tk.StringVar(value=THEMES[self.theme_name]["label"])
        self._apply_theme_globals(self.theme_name)

        self.after(0, self._apply_window_chrome)
        self._build_ui()
        self._refresh_ports(select_esp32=True)
        self.after(REFRESH_MS, self._drain_queue)
        self.after(0, self._enable_double_buffer)   # 开双缓冲, 消除最大化/恢复时"一块块"绘制
        self.protocol("WM_DELETE_WINDOW", self._on_close)
        # 窗口可见性/缩放监听: 最小化暂停渲染, 缩放中暂缓插入 (让主线程优先重绘)
        self.bind("<Unmap>", self._on_visibility)
        self.bind("<Map>", self._on_visibility)
        self.bind("<Configure>", self._on_configure)

    def _enable_double_buffer(self):
        """Windows: 给顶层窗口挂 WS_EX_COMPOSITED, 让整窗及所有子控件双缓冲绘制(先在离屏
        缓冲画好再一次性贴出), 消除最大化/还原/恢复时肉眼可见的"一块一块出现"逐块重绘。
        失败静默(非 Windows / 老系统 / 取不到 HWND)。若真机反而出现不刷新/更卡, 删掉本调用即可。"""
        if os.name != "nt":
            return
        try:
            import ctypes
            u = ctypes.windll.user32
            hwnd = u.GetParent(self.winfo_id()) or self.winfo_id()
            GWL_EXSTYLE, WS_EX_COMPOSITED = -20, 0x02000000
            style = u.GetWindowLongW(hwnd, GWL_EXSTYLE)
            u.SetWindowLongW(hwnd, GWL_EXSTYLE, style | WS_EX_COMPOSITED)
        except Exception:
            pass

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

        # 顶部主界面切换栏
        self._build_view_switcher()

        # 全局状态栏 (四个界面共用, side=BOTTOM 始终在最底)
        self._status_bar = tk.Frame(self, bg=STATUS_BG)
        self._status_bar.pack(fill=tk.X, side=tk.BOTTOM)
        self._status_conn = tk.Label(self._status_bar, text="未连接", bg=STATUS_BG, fg=STATUS_FG,
                                      anchor=tk.W, padx=SP_2, pady=3, font=F_LOG_B)
        self._status_conn.pack(side=tk.LEFT)
        self._status_rx = tk.Label(self._status_bar, text="", bg=STATUS_BG, fg=STATUS_FG,
                                    anchor=tk.W, padx=SP_2, pady=3, font=F_LOG_B)
        self._status_rx.pack(side=tk.LEFT)
        self._status_log = tk.Label(self._status_bar, text="", bg=STATUS_BG, fg=STATUS_FG,
                                     anchor=tk.W, padx=SP_2, pady=3, font=F_LOG_B)
        self._status_log.pack(side=tk.LEFT)
        self._status_pause = tk.Label(self._status_bar, text="", bg=STATUS_BG, fg=STATUS_FG,
                                       anchor=tk.W, padx=SP_2, pady=3, font=F_LOG_B)
        self._status_pause.pack(side=tk.RIGHT)

        # 主界面内容容器: 三页共处一区, 切换时 pack/forget (隐藏页不参与重绘, 省 CPU)
        self.views = tk.Frame(self, bg=BG_COLOR)
        self.views.pack(fill=tk.BOTH, expand=True)
        self.page_debug = tk.Frame(self.views, bg=PANEL_BG)
        self.page_factory = tk.Frame(self.views, bg=BG_COLOR)
        self.page_audio = tk.Frame(self.views, bg=BG_COLOR)
        self.page_mcu = tk.Frame(self.views, bg=BG_COLOR)
        self.page_upgrade = tk.Frame(self.views, bg=BG_COLOR)
        self._pages = {"debug": self.page_debug, "factory": self.page_factory,
                       "audio": self.page_audio, "mcu": self.page_mcu,
                       "upgrade": self.page_upgrade}
        self._build_debug_page(self.page_debug)
        self._build_factory_page(self.page_factory)
        self._build_mcu_page(self.page_mcu)
        self._build_audio_page(self.page_audio)
        self._build_upgrade_page(self.page_upgrade)
        self._show_view("debug")

    def _build_view_switcher(self):
        """顶部主界面切换栏: 调试 / 产测 / 音频 / MCU升级测试 / 升级。"""
        self._tab_bar = tk.Frame(self, bg=TAB_BAR_BG)
        self._tab_bar.pack(fill=tk.X, side=tk.TOP)
        self._tab_cells = []
        self._view_btns = {}
        self._view_accents = {}
        for key, label in (("debug", "调试"), ("factory", "产测"), ("audio", "音频"),
                           ("mcu", "MCU升级测试"), ("upgrade", "升级")):
            cell = tk.Frame(self._tab_bar, bg=TAB_BAR_BG)
            cell.pack(side=tk.LEFT, padx=(0, 2))
            self._tab_cells.append(cell)
            b = tk.Button(cell, text=label, command=lambda k=key: self._show_view(k),
                          bg=TAB_BG, fg=TAB_FG, activebackground=TAB_ACTIVE_BG,
                          activeforeground=TAB_ACTIVE_FG, relief=tk.FLAT, bd=0,
                          highlightthickness=0, cursor="hand2",
                          font=F_TAB, padx=SP_3, pady=6)
            b.pack(fill=tk.X)
            accent = tk.Frame(cell, bg=TAB_BAR_BG, height=2)
            accent.pack(fill=tk.X)
            self._hover_button(b, TAB_BG, TAB_ACTIVE_BG)
            self._view_btns[key] = b
            self._view_accents[key] = accent

        self._theme_box = tk.Frame(self._tab_bar, bg=TAB_BAR_BG)
        self._theme_box.pack(side=tk.RIGHT, padx=SP_2)
        self._theme_label = tk.Label(self._theme_box, text="主题:", bg=TAB_BAR_BG, fg=TAB_FG,
                                     font=F_LABEL)
        self._theme_label.pack(side=tk.LEFT, padx=(0, SP_1), pady=4)
        self.theme_cb = ttk.Combobox(self._theme_box, width=12, state="readonly",
                                     textvariable=self.theme_var, style="Dark.TCombobox",
                                     values=[THEMES[k]["label"] for k in THEME_KEYS])
        self.theme_cb.pack(side=tk.LEFT, pady=4)
        self.theme_cb.bind("<<ComboboxSelected>>", self._on_theme_change)

        # 标签栏底部一条细分隔线, 与内容区拉开层次
        self._tab_sep = tk.Frame(self, bg=ENTRY_BORDER, height=1)
        self._tab_sep.pack(fill=tk.X, side=tk.TOP)

    def _show_view(self, key):
        """切换主界面: 显示目标页, 其余 pack_forget (隐藏页不重绘)。"""
        if key not in self._pages:
            return
        self._current_view = key
        for k, p in self._pages.items():
            if k == key:
                p.pack(fill=tk.BOTH, expand=True)
            else:
                p.pack_forget()
        for k, b in self._view_btns.items():
            active = (k == key)
            base = TAB_ACTIVE_BG if active else TAB_BG
            b.config(bg=base,
                     fg=TAB_ACTIVE_FG if active else TAB_FG,
                     activebackground=TAB_ACTIVE_BG,
                     activeforeground=TAB_ACTIVE_FG,
                     font=F_TAB)
            b._hover_base = base
            b._hover_active = TAB_ACTIVE_BG
        # 激活标签底部高亮条显主题青, 非激活透明融入背景
        for k, acc in self._view_accents.items():
            acc.config(bg=TAB_ACCENT if k == key else TAB_BAR_BG)

    def _build_placeholder(self, parent, title, subtitle):
        """产测/音频页占位: 居中标题 + 副标题 (功能待实现, 先放几个字)。"""
        box = tk.Frame(parent, bg=BG_COLOR)
        box.place(relx=0.5, rely=0.5, anchor="center")
        tk.Label(box, text=title, bg=BG_COLOR, fg=FG_COLOR,
                 font=F_BIG).pack(pady=(0, SP_2))
        tk.Label(box, text=subtitle, bg=BG_COLOR, fg=MUTED_FG,
                 font=F_BODY).pack()

    # ---- 音频页 (控制 + 状态) ----
    # AT 帧格式: 41 54 00 01 <cmd> <plen> <payload...> <cksum>, cksum = sum(bytes) & 0xFF
    # 回包 aid = 请求 cmd | 0x8000 (固件约定)
    VOL_SET_CMD   = 0x0402   # 设置音量: payload[0]=vol(0..100)        -> rsp 0x8402 status
    VOL_GET_CMD   = 0x0401   # 获取音量                              -> rsp 0x8401 u8
    GAIN_SET_CMD  = 0x0410   # 设置增益: payload=[mic,aec](0..19)     -> rsp 0x8410 status
    # 回包 aid
    VOL_RSP   = 0x8401
    GAIN_RSP  = 0x8410

    def _at_frame(self, cmd, payload=b""):
        """组装 AT 帧: 魔数+版本+cmd+plen+payload+校验和。返回 hex 串供 _tx。"""
        b = bytes([0x41, 0x54, 0x00, 0x01,
                   (cmd >> 8) & 0xFF, cmd & 0xFF,
                   (len(payload) >> 8) & 0xFF, len(payload) & 0xFF]) + payload
        return (b + bytes([sum(b) & 0xFF])).hex(" ").upper()

    def _build_audio_page(self, parent):
        """音频页: 左控制(音量/MIC增益/AEC增益) + 右状态(设备回包实时显示)。
        左侧用 LabelFrame 分区, 后续加控件只需加新 Frame, 音量不独占。"""

        # 左右两栏: 左控制(可扩展) 右状态(固定宽)
        left = tk.Frame(parent, bg=BG_COLOR)
        left.pack(side=tk.LEFT, fill=tk.BOTH, expand=True, padx=(SP_2, SP_1), pady=SP_2)
        right = tk.Frame(parent, bg=BG_COLOR)
        right.pack(side=tk.RIGHT, fill=tk.Y, padx=(SP_1, SP_2), pady=SP_2)

        self._build_audio_ctrl(left)
        self._build_audio_state(right)

    def _build_audio_ctrl(self, parent):
        """左栏: 控制区, LabelFrame 分区(音量/增益), 后续可加新区块。"""

        def labelframe(parent, text):
            f = tk.LabelFrame(parent, text=text, bg=PANEL_BG, fg=FG_COLOR,
                              bd=1, relief=tk.GROOVE,
                              highlightbackground=ENTRY_BORDER,
                              highlightthickness=1,
                              font=F_BODY_B,
                              labelanchor="nw", padx=SP_3, pady=SP_2)
            f.pack(fill=tk.X, pady=(0, SP_2))
            return f

        # ── 音量区 ──
        vf = labelframe(parent, "音量")
        self._vol_val_var = tk.IntVar(value=50)
        # 大号数值显示
        self._vol_val_lbl = tk.Label(vf, textvariable=self._vol_val_var,
                                     bg=PANEL_BG, fg=SEND_BG,
                                     font=F_HUGE, width=3)
        self._vol_val_lbl.pack(pady=(0, SP_1))
        # 滑动条: 拖动只更新数字, 松手才发送
        self._vol_scale = ttk.Scale(vf, from_=0, to=100, orient=tk.HORIZONTAL,
                                     variable=self._vol_val_var,
                                     style="Vol.Horizontal.TScale",
                                     command=lambda v: self._vol_val_var.set(int(float(v))))
        self._vol_scale.set(50)
        self._vol_scale.pack(fill=tk.X, pady=(2, 0))
        self._vol_scale.bind("<ButtonRelease-1>", lambda _e: self._vol_apply())

        # ── 增益区 (MIC / AEC, 0..19, level 4 = 0dB) ──
        gf = labelframe(parent, "增益 (MIC / AEC  0~19, 4=0dB)")
        self._mic_var = tk.IntVar(value=4)
        self._aec_var = tk.IntVar(value=4)
        self._gain_scale(gf, "MIC", self._mic_var)
        self._gain_scale(gf, "AEC", self._aec_var)

    def _gain_scale(self, parent, name, var):
        """增益滑条一行: 名称 + 数值 + 滑条(0~19), 松手下发。"""
        row = tk.Frame(parent, bg=PANEL_BG)
        row.pack(fill=tk.X, pady=(0, SP_2))
        tk.Label(row, text=name, bg=PANEL_BG, fg=FG_COLOR,
                 font=F_BODY_B, width=4).pack(side=tk.LEFT)
        lbl = tk.Label(row, textvariable=var, bg=PANEL_BG, fg=SEND_BG,
                       font=F_VALUE, width=3)
        lbl.pack(side=tk.LEFT, padx=(SP_1, SP_2))
        sc = ttk.Scale(row, from_=0, to=19, orient=tk.HORIZONTAL,
                       variable=var, style="Vol.Horizontal.TScale",
                       command=lambda v: var.set(int(float(v))))
        sc.set(var.get())
        sc.pack(side=tk.LEFT, fill=tk.X, expand=True)
        sc.bind("<ButtonRelease-1>", lambda _e: self._gain_apply())

    def _build_audio_state(self, parent):
        """右栏: 设备状态区, 显示回包驱动的音量/gain。"""
        card = tk.LabelFrame(parent, text="设备状态", bg=CARD_BG, fg=FG_COLOR,
                             bd=1, relief=tk.GROOVE,
                             highlightbackground=ENTRY_BORDER,
                             highlightthickness=1,
                             font=F_BODY_B,
                             labelanchor="nw", padx=SP_4, pady=SP_3)
        card.pack(fill=tk.BOTH, expand=True)

        # 刷新按钮: 主动查询音量 (gain 固件无查询命令, 仅音量可主动取)
        self._audio_refresh_btn = tk.Button(
            card, text="刷新", command=self._audio_query_all,
            bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE,
            activeforeground=BTN_FG, relief=tk.FLAT, bd=0,
            highlightthickness=0, cursor="hand2", width=6)
        self._audio_refresh_btn.pack(anchor="e", pady=(0, SP_2))
        self._hover_button(self._audio_refresh_btn, BTN_BG, BTN_ACTIVE)

        # 状态行: 标签 + 值, 用 StringVar 便于回包更新
        self._st_vol_var = tk.StringVar(value="--")
        self._st_mic_var = tk.StringVar(value="--")
        self._st_aec_var = tk.StringVar(value="--")
        for label, var in (("音量", self._st_vol_var),
                           ("MIC 增益", self._st_mic_var),
                           ("AEC 增益", self._st_aec_var)):
            r = tk.Frame(card, bg=CARD_BG)
            r.pack(fill=tk.X, pady=5)
            tk.Label(r, text=label, bg=CARD_BG, fg=MUTED_FG,
                     font=F_BODY, width=8, anchor="w").pack(side=tk.LEFT)
            tk.Label(r, textvariable=var, bg=CARD_BG, fg=FG_COLOR,
                     font=F_VALUE, anchor="w").pack(side=tk.LEFT)

    # ---- 音频页: 下发 ----
    def _vol_apply(self):
        """松手时下发当前音量滑块值。"""
        self._tx(self._at_frame(self.VOL_SET_CMD, bytes([int(self._vol_val_var.get())])), True)

    def _gain_apply(self):
        """松手时下发 MIC/AEC 增益 (payload 2B)。"""
        self._tx(self._at_frame(self.GAIN_SET_CMD,
                               bytes([int(self._mic_var.get()), int(self._aec_var.get())])), True)

    def _audio_query_all(self):
        """主动查询设备状态: 目前固件仅音量支持主动获取。"""
        self._tx(self._at_frame(self.VOL_GET_CMD), True)

    # ---- 音频页: 回包消费 (主线程, 由 _drain_queue 调度) ----
    def _on_audio_state(self, aid, payload):
        """根据回包 aid 更新右侧状态区。"""
        if aid == self.VOL_RSP and payload:
            self._st_vol_var.set(str(payload[0]))
        elif aid == self.GAIN_RSP and payload:
            ok = payload[0] == 0x00
            if ok:
                self._st_mic_var.set(str(int(self._mic_var.get())))
                self._st_aec_var.set(str(int(self._aec_var.get())))
            else:
                self._st_mic_var.set("失败")
                self._st_aec_var.set("失败")

    def _drain_audio_state_queue(self):
        """排空音频状态队列 (在 _drain_queue 主循环里调用)。"""
        try:
            while True:
                aid, payload = self._audio_state_queue.get_nowait()
                self._on_audio_state(aid, payload)
        except queue.Empty:
            pass

    def _build_debug_page(self, parent):
        def mkbtn(parent, text, cmd, width=6):
            b = tk.Button(parent, text=text, command=cmd, width=width,
                          bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE,
                          activeforeground=BTN_FG, relief=tk.FLAT, bd=0,
                          highlightthickness=0, cursor="hand2")
            self._hover_button(b, BTN_BG, BTN_ACTIVE)
            return b

        def mklabel(parent, text):
            return tk.Label(parent, text=text, bg=PANEL_BG, fg=MUTED_FG, font=F_LABEL)

        top = tk.Frame(parent, bg=PANEL_BG, padx=SP_2, pady=SP_2,
                       highlightthickness=1, highlightbackground=ENTRY_BORDER)
        top.pack(fill=tk.X, padx=SP_3, pady=(SP_3, SP_1))

        mklabel(top, "端口:").pack(side=tk.LEFT)
        self.port_cb = ttk.Combobox(top, width=12, state="readonly", style="Dark.TCombobox")
        self.port_cb.pack(side=tk.LEFT, padx=(SP_1, SP_1))
        mkbtn(top, "刷新", lambda: self._refresh_ports(select_esp32=True), width=5).pack(side=tk.LEFT)

        mklabel(top, "波特率:").pack(side=tk.LEFT, padx=(SP_2, 0))
        self.baud_cb = ttk.Combobox(top, width=9, style="Dark.TCombobox", values=[
            "115200", "74880", "230400", "460800", "921600"])
        self.baud_cb.set(str(DEFAULT_BAUD))
        self.baud_cb.pack(side=tk.LEFT, padx=(SP_1, SP_2))

        self.connect_btn = mkbtn(top, "连接", self._toggle_connect)
        self.connect_btn.pack(side=tk.LEFT)

        tk.Checkbutton(top, text="连接时复位", variable=self.reset_on_connect_var,
                       fg=FG_COLOR, bg=PANEL_BG, activebackground=PANEL_BG,
                       activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT, padx=(SP_2, 0))

        # 编译/烧录 按钮 (靠右; 烧录会先自动断开串口, 烧完自动重连看开机 log)
        def mktoolbtn(text, kind, width):
            b = tk.Button(top, text=text, width=width, command=lambda: self._run_tool(kind),
                          bg=TOOL_BG, fg="white", activebackground=TOOL_ACTIVE,
                          activeforeground="white", relief=tk.FLAT, bd=0,
                          highlightthickness=0, cursor="hand2", font=F_TOOL)
            self._hover_button(b, TOOL_BG, TOOL_ACTIVE)
            return b
        self.bf_btn = mktoolbtn("编译+烧录", "buildflash", 9)
        self.bf_btn.pack(side=tk.RIGHT, padx=SP_1)
        self.flash_btn = mktoolbtn("烧录", "flash", 6)
        self.flash_btn.pack(side=tk.RIGHT, padx=SP_1)
        self.build_btn = mktoolbtn("编译", "build", 6)
        self.build_btn.pack(side=tk.RIGHT, padx=SP_1)

        # 等级过滤复选框
        lv_frame = tk.Frame(parent, bg=PANEL_BG, padx=SP_2, pady=SP_1,
                            highlightthickness=1, highlightbackground=ENTRY_BORDER)
        lv_frame.pack(fill=tk.X, padx=SP_3, pady=SP_1)
        mklabel(lv_frame, "显示等级:").pack(side=tk.LEFT)
        for lv in LEVELS:
            cb = tk.Checkbutton(lv_frame, text=LEVEL_LABEL[lv], variable=self.level_vars[lv],
                                command=self._rerender,
                                fg=LEVEL_COLOR[lv], bg=PANEL_BG,
                                activebackground=PANEL_BG, activeforeground=LEVEL_COLOR[lv],
                                selectcolor=BTN_BG, highlightthickness=0, bd=0, padx=SP_1)
            cb.pack(side=tk.LEFT, padx=1)

        mklabel(lv_frame, "  搜索:").pack(side=tk.LEFT, padx=(SP_2, 0))
        se = tk.Entry(lv_frame, textvariable=self.search_var, width=22,
                      bg=ENTRY_BG, fg=FG_COLOR, insertbackground=FG_COLOR,
                      relief=tk.FLAT, highlightthickness=1, highlightbackground=ENTRY_BORDER,
                      highlightcolor=ENTRY_BORDER_FOCUS)
        se.pack(side=tk.LEFT, padx=SP_1, ipady=1)
        se.bind("<KeyRelease>", self._on_search_change)
        se.bind("<Return>", lambda e: self._search_nav(1))
        mkbtn(lv_frame, "▲上", lambda: self._search_nav(-1), width=4).pack(side=tk.LEFT, padx=(SP_1, 0))
        mkbtn(lv_frame, "▼下", lambda: self._search_nav(1), width=4).pack(side=tk.LEFT, padx=(0, SP_1))
        self.match_lbl = mklabel(lv_frame, "0/0")
        self.match_lbl.pack(side=tk.LEFT)
        tk.Checkbutton(lv_frame, text="仅匹配", variable=self.only_match_var,
                       command=self._toggle_only_match,
                       fg=FG_COLOR, bg=PANEL_BG, activebackground=PANEL_BG,
                       activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT, padx=(SP_1, 0))

        tk.Checkbutton(lv_frame, text="自动滚动", variable=self.autoscroll_var,
                       fg=FG_COLOR, bg=PANEL_BG, activebackground=PANEL_BG,
                       activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT, padx=(SP_2, 0))
        tk.Checkbutton(lv_frame, text="自动换行", variable=self.wrap_var,
                       command=self._apply_wrap,
                       fg=FG_COLOR, bg=PANEL_BG, activebackground=PANEL_BG,
                       activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT, padx=(SP_1, 0))
        self.pause_btn = mkbtn(lv_frame, "暂停", self._toggle_pause)
        self.pause_btn.pack(side=tk.LEFT, padx=SP_1)
        mkbtn(lv_frame, "清屏", self._clear_view).pack(side=tk.LEFT)
        self.hl_legend = tk.Label(lv_frame, text="", bg=PANEL_BG, fg=MUTED_FG)
        self.hl_legend.pack(side=tk.LEFT, padx=(SP_2, 0))

        # 左右分栏: 左=log, 右=发送面板 (拖动中间分隔条调整占比)
        paned = tk.PanedWindow(parent, orient=tk.HORIZONTAL, bg=BG_COLOR,
                               sashwidth=6, sashrelief=tk.FLAT, bd=0,
                               sashpad=4)
        paned.pack(fill=tk.BOTH, expand=True, padx=SP_3, pady=(SP_1, SP_3))

        log_frame = tk.Frame(paned, bg=PANEL_BG, highlightthickness=1,
                             highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)
        tk.Label(log_frame, text=" 日志输出 ", bg=PANEL_BG, fg=TAB_ACCENT,
                 font=F_LOG_B, anchor="w").grid(row=0, column=0, columnspan=2,
                                                                    sticky="ew", padx=SP_2, pady=(6, 0))
        # 自建 Text + 竖/横两条滚动条 (ScrolledText 只有竖条, 无法横向滚动看长行)
        # wrap 默认开: 长行折行显示免拖横条; 关闭则恢复横向滚动看完整行结构。
        self.text = tk.Text(log_frame, wrap=tk.WORD if self.wrap_var.get() else tk.NONE,
                            font=F_LOG, bg=BG_COLOR, fg=FG_COLOR,
                            insertbackground=FG_COLOR, relief=tk.FLAT, bd=0,
                            padx=SP_2, pady=6, spacing1=1, spacing3=1,
                            selectbackground=SEL_BG, selectforeground=FG_COLOR,
                            highlightthickness=0)
        vsb = ttk.Scrollbar(log_frame, orient=tk.VERTICAL, command=self.text.yview)
        hsb = ttk.Scrollbar(log_frame, orient=tk.HORIZONTAL, command=self.text.xview)
        self.text.configure(yscrollcommand=vsb.set, xscrollcommand=hsb.set)
        # 滚轮/滚动条/翻页键维护 _at_bottom: 上滚=暂停自动跟随, 下滚=恢复 (见 _on_log_wheel)
        self.text.bind("<MouseWheel>", self._on_log_wheel)
        self.text.bind("<Button-4>", self._on_log_wheel)   # Linux 上滚
        self.text.bind("<Button-5>", self._on_log_wheel)   # Linux 下滚
        self.text.bind("<Prior>", lambda e: setattr(self, "_at_bottom", False))
        self.text.bind("<Next>", lambda e: setattr(self, "_at_bottom", True))
        self.text.bind("<Home>", lambda e: setattr(self, "_at_bottom", False))
        self.text.bind("<End>", lambda e: setattr(self, "_at_bottom", True))
        vsb.bind("<Button-1>", lambda e: setattr(self, "_at_bottom", False))
        vsb.bind("<B1-Motion>", lambda e: setattr(self, "_at_bottom", False))
        self.text.grid(row=1, column=0, sticky="nsew", padx=(SP_2, 0), pady=(6, 0))
        vsb.grid(row=1, column=1, sticky="ns", pady=(6, 0))
        hsb.grid(row=2, column=0, sticky="ew", padx=(SP_2, 0), pady=(0, SP_2))
        log_frame.rowconfigure(1, weight=1)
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
        # 分栏: 日志 700 / 发送面板 630 (默认 1360 窗口下正好铺满; 日志最小 360、发送面板最小 540,
        # 配合窗口 minsize, 保证数据列/编辑框在窗口缩小时仍有可用宽度)
        paned.add(log_frame, minsize=360, stretch="always", width=700)

        send_frame = tk.Frame(paned, bg=PANEL_BG, highlightthickness=1,
                              highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)
        self._build_send_panel(send_frame)
        paned.add(send_frame, minsize=540, stretch="always", width=630)

    def _hover_button(self, btn, base, hover):
        """给 tk.Button 绑悬停动效。主题切换后会更新 _hover_base/_hover_active。"""
        btn._hover_base = base
        btn._hover_active = hover
        def enter(_e):
            try:
                if str(btn["state"]) != "disabled":
                    btn.config(bg=btn._hover_active)
            except Exception:
                pass
        def leave(_e):
            try:
                btn.config(bg=btn._hover_base)
            except Exception:
                pass
        btn.bind("<Enter>", enter)
        btn.bind("<Leave>", leave)
        return btn

    def _ui_cfg_file(self):
        return os.path.join(app_dir(), "serial_monitor_config.json")

    def _load_theme_name(self):
        try:
            with open(self._ui_cfg_file(), encoding="utf-8") as f:
                name = json.load(f).get("theme", DEFAULT_THEME)
        except Exception:
            name = DEFAULT_THEME
        return name if name in THEMES else DEFAULT_THEME

    def _save_theme_name(self):
        try:
            with open(self._ui_cfg_file(), "w", encoding="utf-8") as f:
                json.dump({"theme": self.theme_name}, f, ensure_ascii=False, indent=2)
        except Exception:
            pass

    def _apply_theme_globals(self, name):
        colors = THEMES.get(name, THEMES[DEFAULT_THEME])["colors"]
        for key, val in colors.items():
            if key == "LEVEL_COLOR":
                # 日志等级色是全局 dict, 合并更新 (不能 globals()[key] = val 覆盖)
                LEVEL_COLOR.update(val)
            else:
                globals()[key] = val

    def _on_theme_change(self, _evt=None):
        name = THEME_LABEL_TO_KEY.get(self.theme_var.get(), DEFAULT_THEME)
        old_colors = THEMES[self.theme_name]["colors"]
        self.theme_name = name
        self._apply_theme_globals(name)
        self._save_theme_name()
        self._apply_theme_runtime(old_colors)

    def _apply_theme_runtime(self, old_colors=None):
        self._init_dark_style()
        self._theme_walk(self, old_colors)
        self.configure(bg=PANEL_BG)
        self._apply_window_chrome()
        if hasattr(self, "_tab_bar"):
            self._tab_bar.config(bg=TAB_BAR_BG)
        for cell in getattr(self, "_tab_cells", []):
            try:
                cell.config(bg=TAB_BAR_BG)
            except Exception:
                pass
        if hasattr(self, "_theme_box"):
            self._theme_box.config(bg=TAB_BAR_BG)
        if hasattr(self, "_theme_label"):
            self._theme_label.config(bg=TAB_BAR_BG, fg=TAB_FG)
        if hasattr(self, "_tab_sep"):
            self._tab_sep.config(bg=ENTRY_BORDER)
        if hasattr(self, "_status_bar"):
            self._paint_tree(self._status_bar, STATUS_BG, STATUS_FG)
        if hasattr(self, "views"):
            self.views.config(bg=BG_COLOR)
        for page in ("page_debug", "page_factory", "page_audio", "page_mcu", "page_upgrade"):
            if hasattr(self, page):
                getattr(self, page).config(bg=BG_COLOR if page != "page_debug" else PANEL_BG)
        self._apply_text_theme()
        self._show_view(getattr(self, "_current_view", "debug"))
        # 升级页工具导航选中态会被 _theme_walk 重置, 主题切换后重画一遍
        if hasattr(self, "_upgrade_pages"):
            self._show_upgrade_tool(getattr(self, "_current_upgrade", "us673"))
        self._last_conn = self._last_rx = self._last_log = self._last_pause = None
        self._update_status()

    def _apply_window_chrome(self):
        """Windows 11: 让原生标题栏颜色跟随当前主题。"""
        if os.name != "nt":
            return
        try:
            import ctypes
            user32 = ctypes.windll.user32
            user32.GetParent.argtypes = [ctypes.c_void_p]
            user32.GetParent.restype = ctypes.c_void_p
            hwnd = user32.GetParent(ctypes.c_void_p(self.winfo_id())) or self.winfo_id()
            dwm = ctypes.windll.dwmapi
            dwm.DwmSetWindowAttribute.argtypes = [ctypes.c_void_p, ctypes.c_uint,
                                                   ctypes.c_void_p, ctypes.c_uint]
            dwm.DwmSetWindowAttribute.restype = ctypes.c_long
            dark = ctypes.c_int(1)
            caption = ctypes.c_int(self._colorref(HEADER_BG))
            text = ctypes.c_int(self._colorref(HEADER_FG))
            border = ctypes.c_int(self._colorref(ENTRY_BORDER))
            dwm.DwmSetWindowAttribute(hwnd, 20, ctypes.byref(dark), ctypes.sizeof(dark))
            dwm.DwmSetWindowAttribute(hwnd, 35, ctypes.byref(caption), ctypes.sizeof(caption))
            dwm.DwmSetWindowAttribute(hwnd, 36, ctypes.byref(text), ctypes.sizeof(text))
            dwm.DwmSetWindowAttribute(hwnd, 34, ctypes.byref(border), ctypes.sizeof(border))
        except Exception:
            pass

    @staticmethod
    def _colorref(hex_color):
        c = hex_color.lstrip("#")
        r, g, b = int(c[0:2], 16), int(c[2:4], 16), int(c[4:6], 16)
        return r | (g << 8) | (b << 16)

    def _paint_tree(self, root, bg, fg):
        try:
            root.config(bg=bg)
        except Exception:
            pass
        for w in root.winfo_children():
            try:
                if w.winfo_class() in ("Frame", "Label"):
                    w.config(bg=bg)
                if w.winfo_class() == "Label":
                    w.config(fg=fg)
            except Exception:
                pass
            self._paint_tree(w, bg, fg)

    def _theme_walk(self, root, old_colors=None):
        old_colors = old_colors or {}
        replacements = {
            old_colors.get("BG_COLOR"): BG_COLOR,
            old_colors.get("PANEL_BG"): PANEL_BG,
            old_colors.get("CARD_BG"): CARD_BG,
            old_colors.get("FG_COLOR"): FG_COLOR,
            old_colors.get("MUTED_FG"): MUTED_FG,
            old_colors.get("BTN_BG"): BTN_BG,
            old_colors.get("BTN_FG"): BTN_FG,
            old_colors.get("ENTRY_BG"): ENTRY_BG,
            old_colors.get("ENTRY_BORDER"): ENTRY_BORDER,
            old_colors.get("ENTRY_BORDER_FOCUS"): ENTRY_BORDER_FOCUS,
            old_colors.get("SEL_BG"): SEL_BG,
            old_colors.get("TAB_BAR_BG"): TAB_BAR_BG,
            old_colors.get("TAB_BG"): TAB_BG,
            old_colors.get("TAB_FG"): TAB_FG,
            old_colors.get("TAB_ACCENT"): TAB_ACCENT,
            old_colors.get("STATUS_BG"): STATUS_BG,
            old_colors.get("STATUS_FG"): STATUS_FG,
            old_colors.get("SEND_BG"): SEND_BG,
            old_colors.get("TOOL_BG"): TOOL_BG,
            old_colors.get("LOOP_BG"): LOOP_BG,
        }
        # 日志等级色: 旧主题值 -> 新主题值。已创建的控件 (等级复选框/状态/按钮) 的字色
        # 是创建时写死的, 必须映射替换, 否则切浅色主题后深色主题的亮字会看不清。
        old_levels = old_colors.get("LEVEL_COLOR", {})
        for lv in LEVELS:
            if lv in old_levels and old_levels[lv] != LEVEL_COLOR.get(lv):
                replacements[old_levels[lv]] = LEVEL_COLOR[lv]
        replacements.pop(None, None)
        for w in root.winfo_children():
            cls = w.winfo_class()
            try:
                for opt in ("background", "foreground", "activebackground", "activeforeground",
                            "selectcolor", "highlightbackground", "highlightcolor"):
                    try:
                        current = str(w.cget(opt)).lower()
                    except tk.TclError:
                        continue
                    new = replacements.get(current)
                    if new:
                        w.config(**{opt: new})
                if cls == "Button":
                    self._theme_button(w)
                elif cls == "Entry":
                    w.config(bg=ENTRY_BG, fg=FG_COLOR, insertbackground=FG_COLOR,
                             highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)
                elif cls == "Text":
                    w.config(bg=BG_COLOR, fg=FG_COLOR, insertbackground=FG_COLOR,
                             selectbackground=SEL_BG, selectforeground=FG_COLOR)
            except Exception:
                pass
            self._theme_walk(w, old_colors)


    def _theme_button(self, b):
        text = str(b.cget("text"))
        if text in ("发 送", "发送本行", "启动产测", "打开串口", "✓ 正常"):
            base, hover, fg = SEND_BG, SEND_ACTIVE, HEADER_FG
        elif text in ("编译", "烧录", "编译+烧录", "开始升级"):
            base, hover, fg = TOOL_BG, TOOL_ACTIVE, STATUS_FG
        elif text in ("循环发送", "恢复出厂设置"):
            base, hover, fg = LOOP_BG, LOOP_ACTIVE, STATUS_FG
        elif "异常" in text or "删除" in text:
            base, hover, fg = BTN_BG, BTN_ACTIVE, LEVEL_COLOR["E"]
        else:
            base, hover, fg = BTN_BG, BTN_ACTIVE, BTN_FG
        try:
            b.config(bg=base, fg=fg, activebackground=hover, activeforeground=fg)
            b._hover_base = base
            b._hover_active = hover
        except Exception:
            pass

    def _apply_text_theme(self):
        if hasattr(self, "text"):
            self.text.config(bg=BG_COLOR, fg=FG_COLOR, insertbackground=FG_COLOR,
                             selectbackground=SEL_BG, selectforeground=FG_COLOR)
            for lv in LEVELS:
                self.text.tag_config(lv, foreground=LEVEL_COLOR[lv])
            self.text.tag_config("MON", foreground=MON_COLOR)
            for slot, color in HL_SLOT_COLORS.items():
                self.text.tag_config(f"hl{slot}", background=color, foreground=HL_SLOT_FG)
            self.text.tag_config("search", background=SEARCH_BG)
            self.text.tag_config("search_cur", background=SEARCH_CUR_BG, foreground=SEARCH_CUR_FG)
        if hasattr(self, "_xlog"):
            self._xlog.config(bg=BG_COLOR, fg=FG_COLOR, insertbackground=FG_COLOR,
                              selectbackground=SEL_BG, selectforeground=FG_COLOR)
            self._xlog.tag_config("ok", foreground=LEVEL_COLOR["I"])
            self._xlog.tag_config("warn", foreground=LEVEL_COLOR["W"])
            self._xlog.tag_config("err", foreground=LEVEL_COLOR["E"])
            self._xlog.tag_config("mon", foreground=MON_COLOR)
        if hasattr(self, "_ft_log"):
            self._ft_log.config(bg=BG_COLOR, fg=FG_COLOR, insertbackground=FG_COLOR,
                                selectbackground=SEL_BG, selectforeground=FG_COLOR)

    def _init_dark_style(self):
        """深色 ttk 样式 (仅下拉框还是 ttk 控件)。"""
        style = ttk.Style()
        try:
            style.theme_use("clam")
        except tk.TclError:
            pass
        style.configure("Dark.TCombobox", fieldbackground=ENTRY_BG, background=BTN_BG,
                        foreground=FG_COLOR, arrowcolor=FG_COLOR, bordercolor=ENTRY_BORDER,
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
        # 进度条 (深色槽 + 青绿填充, 与发送按钮主操作色一致)
        style.configure("LOTA.Horizontal.TProgressbar", troughcolor=ENTRY_BG,
                        background=SEND_BG, bordercolor=ENTRY_BORDER,
                        lightcolor=SEND_BG, darkcolor=SEND_BG)
        # 音量滑动条 (深色槽 + 主题青滑块)
        style.configure("Vol.Horizontal.TScale", troughcolor=ENTRY_BG,
                        background=SEND_BG, bordercolor=ENTRY_BORDER,
                        lightcolor=SEND_BG, darkcolor=SEND_BG,
                        arrowcolor=FG_COLOR, sliderlength=18)
        style.map("Vol.Horizontal.TScale",
                  background=[("active", SEND_ACTIVE), ("!disabled", SEND_BG)])
        # 命令表 Treeview 深色样式 (单控件替代逐行控件, 大幅降低切窗恢复重绘)
        style.configure("Dark.Treeview", background=BG_COLOR, fieldbackground=BG_COLOR,
                        foreground=FG_COLOR, rowheight=24, bordercolor=ENTRY_BORDER)
        style.configure("Dark.Treeview.Heading", background=PANEL_BG, foreground=FG_COLOR,
                        relief="flat", font=F_TREE_H)
        style.map("Dark.Treeview",
                  background=[("selected", SEL_BG), ("!selected", BG_COLOR)],
                  foreground=[("selected", FG_COLOR)])
        style.map("Dark.Treeview.Heading", background=[("active", BTN_ACTIVE)])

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
            self._status_conn.config(text="!! 未选择端口", fg=LEVEL_COLOR["E"])
            self._last_conn = "!! 未选择端口"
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
        if self._factory_running:
            self._factory_cancel.set()   # 断开时主动中止产测, 否则要耗完各步超时才经 finally 退出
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
                # timeout(0.2s), 小帧永远读不满 4096 → 每次都白等满 0.2s。用 in_waiting 立即取走已到字节,
                # 空闲时才 read(1) 短阻塞等第一个字节 (US673 透传逐帧 ack 定速时低延迟要紧)。
                n = self.ser.in_waiting
                data = self.ser.read(n if n else 1)
            except Exception:
                # 掉线: 关口, 置空, 下轮重连。透传期若因 ESP32 重启掉线, 顺势切回文本模式(见 _pt_finish)。
                try:
                    self.ser.close()
                except Exception:
                    pass
                self.ser = None
                self._passthru_active = False
                self._passthru_buf.clear()
                self.q.put(("EVT", "disconnected"))
                continue
            if not data:
                continue
            # US673 透传升级期: 进来的是裸 CIAS 帧(二进制), 不按行处理, 喂给帧解析器抽 OTA 响应给 worker。
            if self._passthru_active:
                self._pt_feed_cias(data)
                continue
            # 3) 解复用同一条 USB 流: 文本 log 行(\n 分隔) + 二进制 AT 回包帧
            #    (41 54 00 01 | aid | len | payload | cksum)。AT 回包不带换行, 若只按
            #    \n 拆行会卡在行缓冲里显示不出来(表现为"发命令没回应"), 故按帧签名+校验
            #    和把回包抽出来单独显示成 DEV-RX> 行。
            buf += data
            while True:
                fi, ftotal, complete = self._find_at_frame(buf)
                if fi < 0:
                    buf = self._flush_text_lines(buf)
                    break
                # 帧前的文本按 \n 吐出整行, 但残行(被帧腰斩的半行)不 force 吐出——留住
                # 等帧后字节拼回。否则一条长 log 行被穿插的 AT 回包帧腰斩时, 帧之后到达的
                # 尾部字节会断成独立一行(如 "...lrg=4718592" 被断出孤零零的 "92")。
                residual = self._flush_text_lines(buf[:fi])
                if not complete:
                    buf = residual + buf[fi:]          # 残行 + 帧头(未收全), 留到下轮
                    break
                self._emit_at_frame(buf[fi:fi + ftotal])
                buf = residual + buf[fi + ftotal:]     # 抠掉帧, 残行与帧后文本重组回同一行

    @staticmethod
    def _find_at_frame(buf):
        """在混合流里定位第一个 AT 回包帧(41 54 00 01 | aid2 | len2 | payload | cksum)。
        返回 (index, total_len, complete):
          index < 0        -> 没有可信帧;
          complete=False   -> 帧头可信但整帧未收全, 调用方应留住等后续字节。
        用版本(00 01)+ payload 长度上限 + 校验和三重判定, 避免把文本里的 'AT' 误判成帧。
        性能: 用 bytes.find 一次跳到候选帧头, 取代逐字节 Python 循环——混合流里文本字节
        远多于帧, 逐字节扫是高吞吐时的热点; find 走 C 层 Boyer-Moore, 命中前零 Python 开销。"""
        AT_SIG = b"\x41\x54\x00\x01"
        n = len(buf)
        i = buf.find(AT_SIG)
        while i >= 0 and i + 8 <= n:
            plen = (buf[i + 6] << 8) | buf[i + 7]
            if plen <= 512:
                total = 9 + plen
                if i + total <= n:
                    if (sum(buf[i:i + total - 1]) & 0xFF) == buf[i + total - 1]:
                        return i, total, True
                    # 校验和不符 -> 非帧, 从下一字节继续找候选帧头
                else:
                    return i, total, False   # 帧头可信、字节不够, 等下一轮
            i = buf.find(AT_SIG, i + 1)
        return -1, 0, False

    def _flush_text_lines(self, chunk, force=False):
        """把 chunk 里以 \\n 分隔的整行落盘+入队; 默认保留末尾残行留待续拼,
        force=True(其后紧跟一帧)时把残行也作为一整行吐出并返回空。
        性能: 一次 split 切出所有整行, 取代循环里逐行 split(b'\\n',1)+b'\\n' in 的
        双重扫描——大块文本(几百行/批)时省掉每行一次子串查找。"""
        if not chunk:
            return chunk
        parts = chunk.split(b"\n")
        # 末段是无 \n 结尾的残行: force 时作为整行吐出并清空, 否则保留等续拼
        last = parts.pop()
        for raw in parts:
            self._emit_text_line(raw)
        if force and last:
            self._emit_text_line(last)
            return b""
        return last

    def _emit_text_line(self, raw):
        line = raw.decode("utf-8", errors="replace").rstrip("\r")
        line = _ANSI_RE.sub("", line)
        ts = _now_hms_ms()
        if self.file_logger:
            self.file_logger.info(f"[{ts}] {line}")
        self.q.put(("LINE", ts, line))

    def _emit_at_frame(self, frame):
        """把一整帧 AT 回包渲染成 DEV-RX> 行(始终显示, 不受等级过滤), 落盘+入队。
        payload 类型取自 commands.json(见 _build_rsp_spec): 文本类显示成字符串, 数值/
        状态类显示成数字/状态词, 避免把二进制时间戳等当 ASCII 显示成乱码; 未登记的走 auto。"""
        aid = (frame[4] << 8) | frame[5]
        plen = (frame[6] << 8) | frame[7]
        payload = frame[8:8 + plen]
        spec = getattr(self, "at_rsp_spec", {}).get(aid)
        name = spec[0] if spec else None
        kind = spec[1] if spec else "auto"
        detail = fmt_at_payload(payload, kind)
        head = f"0x{aid:04X}" + (f" {name}" if name else "")
        msg = f"DEV-RX> {frame.hex(' ').upper()}  | {head} len={plen}"
        if plen:
            msg += f" = {detail}"
        self.q.put(("MONMSG", msg))
        # 产测运行时: 额外把结构化 (aid, payload) 投递给产测 worker 消费 (显示逻辑不变)
        if self._factory_running:
            self._factory_resp_queue.put((aid, bytes(payload)))
        # 音频页状态: 音量/gain 回包投递给主线程更新右侧状态区 (无需进入产测模式)
        if aid in (0x8401, 0x8410):
            self._audio_state_queue.put((aid, bytes(payload)))

    # ---------------------------------------------------------------- 主线程消费
    def _xmodem_tick(self):
        """XModem 接收页实时进度: 主线程每帧轮询 worker 的计数器刷新状态栏/进度条。

        worker 每收一块只更新普通 int 变量 (GIL 下读写原子), 不再逐块投递 UI 消息;
        否则大固件上千块 = 上千条队列消息, 主线程逐条改控件必然卡。
        按帧率合并刷新后, 传输再快 UI 更新频率也封顶在刷新帧率。"""
        if not self._xmodem_running:
            return
        pkts = self._xmodem_pkts
        tot = self._xmodem_total_pkts
        if tot > 0:
            pct = min(100, pkts * 100 // tot)
            txt = f"接收中 {pkts}/{tot} 包 ({pct}%) / {self._xmodem_bytes} 字节"
        else:
            pct = 0
            txt = f"接收中 {pkts} 包 / {self._xmodem_bytes} 字节"
        if txt != self._xstat_last:
            self._xstat_last = txt
            self._xstat_lbl.config(text=txt)
            if tot > 0:
                self._xbar["value"] = pct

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
                elif kind == "FACTORY":      # 产测: worker 线程更新步骤/状态/日志/收尾
                    self._on_factory_ui(item[1])
                elif kind == "XMSG":        # MCU XModem 接收: worker 线程更新日志/状态/收尾
                    self._on_xmodem_ui(item[1])
                elif kind == "AUDIOSTATE":  # 音频页: reader 投递的音量/gain 回包
                    self._on_audio_state(item[1], item[2])
                n += 1
        except queue.Empty:
            pass

        self._drain_audio_state_queue()   # 音频页状态回包 -> 更新右侧状态区
        self._flush_pending()      # 一帧内一次性插入, 滚动更流畅

        # 已连接但长时间无输出 -> 提示等待
        if self.connected and not self.idle_notified:
            if time.monotonic() - self.last_activity > IDLE_SEC:
                self._emit_monitor("… 等待日志打印 (设备已连接, 暂无输出)")
                self.idle_notified = True

        self._update_status()
        self._xmodem_tick()   # XModem 接收页进度: 轮询刷新, 不走消息队列 (大固件不卡)
        # 调度下一帧: 缩放/最大化/恢复的瞬间(_last_resize 很近)拉大间隔, 把主线程让给整窗重绘一次
        # 画完, 避免高频渲染循环打断重绘导致"界面一块块出来"; 否则活跃高频求丝滑, 空闲降频省 CPU。
        if time.monotonic() - self._last_resize < 0.3:
            interval = 250
        elif (n > 0) or self.pending:
            interval = REFRESH_MS
        else:
            interval = IDLE_REFRESH_MS
        self.after(interval, self._drain_queue)

    def _on_line(self, ts, line):
        level = parse_level(line)
        self.records.append((ts, level, line))   # deque(maxlen) 自动丢最旧, 免 O(n) 列表搬移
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
        ts = _now_hms_ms()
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
        now = time.monotonic()
        # 渲染节拍: 跟随模式按 [行数|时间] 双阈值攒批 (见 FLUSH_MIN_LINES 注释),
        # 阅读中降到 ~1Hz。积压超上限时强制立即插入, 防极端洪峰下 pending 无限增长。
        if self._at_bottom:
            flush_ok = (len(self.pending) >= FLUSH_MIN_LINES
                        and now - self._last_flush_t >= FLUSH_MIN_S) \
                       or now - self._last_flush_t >= FLUSH_MAX_S
        else:
            flush_ok = now - self._last_flush_t >= FLUSH_READ_INTERVAL_S
        if not flush_ok and len(self.pending) <= MAX_VIEW_LINES:
            return
        self._last_flush_t = now
        self.text.configure(state=tk.NORMAL)
        has_overlays = self._has_overlays()
        # 记录新增区块起点, 便于只对新行做高亮叠加 (增量, 不扫全屏); 无高亮时省两次 mark 操作
        if has_overlays:
            self.text.mark_set("ins_start", "end-1c")
            self.text.mark_gravity("ins_start", "left")
        # 批量插入: 拼成 [文本, tag, 文本, tag, ...] 一次性交给 Tk, 单次 Tcl 调用插完整帧待显行,
        # 取代逐行 insert 的上百次 Python↔Tcl 跨界 (高频刷屏时这是主要卡顿源)。
        args = []
        for level, line in self.pending:
            args.append(line + "\n")
            args.append(level)
        self.text.insert(tk.END, *args)
        self.pending.clear()
        # 限制文本框行数, 删掉最旧的, 避免长时间运行越滚越卡
        total = int(self.text.index("end-1c").split(".")[0])
        if total > MAX_VIEW_LINES:
            self.text.delete("1.0", f"{total - MAX_VIEW_LINES + 1}.0")
        if has_overlays:
            self._apply_overlays("ins_start", "end-1c")
            self.text.mark_unset("ins_start")
        self.text.configure(state=tk.DISABLED)
        # 插入后立即结算布局: 跟随模式 see(END) 滚底 (与插入同拍 ~6Hz);
        # 阅读中/不跟随 yview_scroll(0) 原地清布局, 让用户的滚动事件落在干净布局上。
        if self.autoscroll_var.get() and self._at_bottom:
            self.text.see(tk.END)
        else:
            self.text.yview_scroll(0, "units")

    def _rerender(self):
        self.pending.clear()
        self.text.configure(state=tk.NORMAL)
        self.text.delete("1.0", tk.END)
        # 文本框最多只显 MAX_VIEW_LINES 行, 故从最新端往左逆序扫, 攒够即停——
        # 长时间运行 records 满 5 万行时, 全量过滤是 O(5万); 这里降到 O(显示行数)。
        # 逆序收集后再反转回正序插入 (insert 从上到下)。
        acc = []
        for ts, lv, ln in reversed(self.records):
            if self._pass_filter(lv, ln):
                acc.append((lv, ln))
                if len(acc) >= MAX_VIEW_LINES:
                    break
        acc.reverse()
        args = []
        for level, line in acc:
            args.append(line + "\n")
            args.append(level)
        if args:
            self.text.insert(tk.END, *args)   # 批量单次插入, 整屏重建从上千次 insert 降到 1 次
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
        self._at_bottom = False          # 搜索跳转后不再自动跟随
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
    def _apply_wrap(self):
        """切换长行折行/不折行。wrap=NONE 时长行只走横滚(看完整行结构), wrap=WORD 折行免拖横条。
        Text 的 wrap 配置改动后, 已有内容会自动按新模式重排, 无需重渲染。"""
        self.text.configure(wrap=tk.WORD if self.wrap_var.get() else tk.NONE)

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
        self._at_bottom = True

    def _on_log_wheel(self, e):
        """滚轮方向维护 _at_bottom: 上滚=离开底部(暂停自动跟随, 读历史不被拽走),
        下滚=回到底部(恢复跟随)。默认 Text 滚动行为不受影响 (不返回 break)。"""
        if e.num == 4 or (e.delta or 0) > 0:
            self._at_bottom = False
        elif e.num == 5 or (e.delta or 0) < 0:
            self._at_bottom = True

    def _update_status(self):
        # 状态栏限频 (~2Hz): rx 计数每帧都变, 若每帧都 set 会触发整窗重绘 —— 实测含大文本
        # 控件的整窗重绘 ~100ms/次, 帧率直接被拖到 ~8fps。限频后计数标签 2Hz 刷新,
        # 连接态等低频信息最多延迟 0.5s 显示, 感知无差。
        now = time.monotonic()
        if now - self._last_status_t < STATUS_INTERVAL_S:
            return
        self._last_status_t = now
        # 连接态段: 颜色随状态变 (已连接=绿/等待=琥珀/未连接=灰), 文本不变也重设 fg 以反映状态切换
        if not self.active:
            conn_txt, conn_fg = "未连接", MUTED_FG
        elif self.connected:
            conn_txt, conn_fg = f"● 已连接 {self.port}@{self.baud}", LEVEL_COLOR["I"]
        else:
            conn_txt, conn_fg = f"◐ 等待 {self.port} 重连…", LEVEL_COLOR["W"]
        # 收到行数段
        rx_txt = f"↓ {self.rx_count} 行"
        # 日志文件段 (文件大小最多 1 秒查一次, 原来每 50ms 一次 getsize 缩放时挤占主线程)
        log_txt = ""
        if self.log_path:
            now = time.monotonic()
            if now - self._status_size_t > 1.0:
                self._status_size = os.path.getsize(self.log_path) if os.path.exists(self.log_path) else 0
                self._status_size_t = now
            log_txt = f"▤ {os.path.basename(self.log_path)} ({self._status_size/1024:.0f}KB)"
        # 暂停段
        pause_txt = "⏸ 已暂停" if self.paused else ""
        # 各段独立去重: 文本没变就不 set, 免去 20Hz 无谓重绘
        if conn_txt != self._last_conn:
            self._status_conn.config(text=conn_txt, fg=STATUS_FG)
            self._last_conn = conn_txt
        if rx_txt != self._last_rx:
            self._status_rx.config(text=rx_txt)
            self._last_rx = rx_txt
        if log_txt != self._last_log:
            self._status_log.config(text=log_txt)
            self._last_log = log_txt
        if pause_txt != self._last_pause:
            self._status_pause.config(text=pause_txt)
            self._last_pause = pause_txt

    def _on_visibility(self, e):
        """最小化(iconic)时暂停文本渲染; 恢复时一次性重建 (数据一直在 records)。"""
        if e.widget is not self:
            return
        vis = self.state() != "iconic"
        if vis and not self._visible:
            self._visible = True
            self._last_resize = time.monotonic()   # 恢复瞬间给整窗重绘让路(随后 drain 暂缓)
            self._rerender()
        else:
            self._visible = vis

    def _on_configure(self, e):
        """记录窗口缩放/拖动时刻; _flush_pending 在其后 200ms 内暂缓插入。"""
        if e.widget is self:
            self._last_resize = time.monotonic()

    def _on_close(self):
        self.loop_flag.clear()
        self._xmodem_cancel.set()        # 先让 XModem worker 退出, 避免关串口时它还在读
        if self._xser:
            try:
                self._xser.close()
            except Exception:
                pass
            self._xser = None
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
        if self._factory_running:
            self._emit_monitor("!! 产测进行中, 请稍候")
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
        self._build_rsp_spec()

    def _build_rsp_spec(self):
        """从命令表构建"回包解读表" aid -> (名称, 类型): 取每条 TX 命令的 fmt 字段(如
        "u32"/"str"/"status"), 响应命令字 = 请求命令字 | 0x8000。加新命令只需在
        commands.json 里给该条加 fmt, 不必改本文件。同一响应字多条命中取最后一条。"""
        spec = {}
        for c in self.commands:
            fmt = c.get("fmt")
            if not fmt:
                continue
            req = _req_aid_of(c.get("data", ""), c.get("hex", True))
            if req is not None:
                spec[req | 0x8000] = (c.get("label", ""), fmt)
        self.at_rsp_spec = spec

    def _save_commands(self):
        self._apply_edit()
        try:
            with open(self._cmd_file(), "w", encoding="utf-8") as f:
                json.dump(self.commands, f, ensure_ascii=False, indent=2)
            self._build_rsp_spec()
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
        if self._factory_running:
            self._log_tx("!! 产测进行中, 暂停其它发送")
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
            b = tk.Button(parent, text=text, command=cmd, width=width,
                          bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE,
                          activeforeground=BTN_FG, relief=tk.FLAT, bd=0,
                          highlightthickness=0, cursor="hand2")
            self._hover_button(b, BTN_BG, BTN_ACTIVE)
            return b

        # 自由发送
        free = tk.Frame(container, bg=PANEL_BG, padx=SP_2, pady=SP_2)
        free.pack(fill=tk.X)
        tk.Label(free, text=" 串口发送 ", bg=PANEL_BG, fg=TAB_ACCENT,
                 font=F_LOG_B).pack(side=tk.LEFT, padx=(0, SP_2))
        ent = tk.Entry(free, textvariable=self.free_send_var, bg=ENTRY_BG, fg=FG_COLOR,
                       insertbackground=FG_COLOR, relief=tk.FLAT, highlightthickness=1,
                       highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)
        ent.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=SP_1, ipady=2)
        ent.bind("<Return>", lambda e: self._send_free())
        tk.Checkbutton(free, text="HEX", variable=self.hex_send_var, fg=FG_COLOR, bg=PANEL_BG,
                       activebackground=PANEL_BG, activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT, padx=(SP_1, 0))
        tk.Checkbutton(free, text="加\\r\\n", variable=self.crlf_var, fg=FG_COLOR, bg=PANEL_BG,
                       activebackground=PANEL_BG, activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT)
        send_btn = tk.Button(free, text="发 送", command=self._send_free, width=8,
                  bg=SEND_BG, fg="white", activebackground=SEND_ACTIVE, activeforeground="white",
                  relief=tk.FLAT, bd=0, highlightthickness=0, cursor="hand2",
                  font=F_BODY_B)
        self._hover_button(send_btn, SEND_BG, SEND_ACTIVE)
        send_btn.pack(side=tk.LEFT, padx=SP_1, ipady=2)

        # 底部控制 + 编辑区先以 side=BOTTOM 锚到底部(从下往上: bottom -> edit),
        # 命令表(Treeview) 最后 expand 吃中间剩余空间。否则 expand 的表格会把底部面板挤出可视区。

        # 底部控制 (side=BOTTOM)
        bottom = tk.Frame(container, bg=PANEL_BG, padx=SP_1, pady=SP_1)
        bottom.pack(fill=tk.X, side=tk.BOTTOM)
        mkbtn(bottom, "＋添加", self._add_cmd_row, width=6).pack(side=tk.LEFT)
        mkbtn(bottom, "保存", self._save_commands, width=6).pack(side=tk.LEFT, padx=SP_1)
        mkbtn(bottom, "导入ini", self._import_ini, width=7).pack(side=tk.LEFT)
        self.loop_btn = tk.Button(bottom, text="循环发送", command=self._toggle_loop, width=10,
                                  bg=LOOP_BG, fg="white", activebackground=LOOP_ACTIVE,
                                  activeforeground="white", relief=tk.FLAT, bd=0,
                                  highlightthickness=0, cursor="hand2", font=F_TOOL)
        self._hover_button(self.loop_btn, LOOP_BG, LOOP_ACTIVE)
        self.loop_btn.pack(side=tk.RIGHT)
        tk.Label(bottom, text="(勾选'循环'列的命令按序反复发)", bg=PANEL_BG,
                 fg=MUTED_FG).pack(side=tk.RIGHT, padx=SP_1)

        # 编辑区 (side=BOTTOM, 在 bottom 之上): 数据列弹性伸缩, 右侧固定列不被挤压
        edit = tk.Frame(container, bg=PANEL_BG, padx=SP_1, pady=SP_1)
        edit.pack(fill=tk.X, side=tk.BOTTOM)
        # 数据/备注列一起弹性伸缩 (数据 2 : 备注 1): 窗口缩小时数据编辑框不会被固定列挤成 ~70px
        edit.grid_columnconfigure(4, weight=2, minsize=100)
        edit.grid_columnconfigure(6, weight=1, minsize=40)
        tk.Label(edit, text="选中行:", bg=PANEL_BG, fg=MUTED_FG).grid(row=0, column=0, sticky="w")
        tk.Checkbutton(edit, text="循环", variable=self.edit_loop_var, command=self._apply_edit,
                       fg=FG_COLOR, bg=PANEL_BG, activebackground=PANEL_BG, activeforeground=FG_COLOR,
                       selectcolor=BTN_BG, highlightthickness=0, bd=0).grid(row=0, column=1)
        tk.Checkbutton(edit, text="HEX", variable=self.edit_hex_var, command=self._apply_edit,
                       fg=FG_COLOR, bg=PANEL_BG, activebackground=PANEL_BG, activeforeground=FG_COLOR,
                       selectcolor=BTN_BG, highlightthickness=0, bd=0).grid(row=0, column=2, padx=(0, 4))
        tk.Label(edit, text="数据", bg=PANEL_BG, fg=MUTED_FG).grid(row=0, column=3)
        dat = tk.Entry(edit, textvariable=self.edit_data_var, bg=ENTRY_BG, fg=FG_COLOR,
                       insertbackground=FG_COLOR, relief=tk.FLAT, highlightthickness=1,
                       highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)
        dat.grid(row=0, column=4, sticky="ew", padx=(2, 6), ipady=1)
        self._edit_bind(dat)
        tk.Label(edit, text="备注", bg=PANEL_BG, fg=MUTED_FG).grid(row=0, column=5)
        le = tk.Entry(edit, textvariable=self.edit_label_var, width=8, bg=ENTRY_BG, fg=FG_COLOR,
                      insertbackground=FG_COLOR, relief=tk.FLAT, highlightthickness=1,
                      highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)
        le.grid(row=0, column=6, padx=2)
        self._edit_bind(le)
        tk.Label(edit, text="延时", bg=PANEL_BG, fg=MUTED_FG).grid(row=0, column=7)
        de = tk.Entry(edit, textvariable=self.edit_delay_var, width=5, bg=ENTRY_BG, fg=FG_COLOR,
                      insertbackground=FG_COLOR, relief=tk.FLAT, highlightthickness=1,
                      highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)
        de.grid(row=0, column=8, padx=2)
        self._edit_bind(de)
        send_row_btn = tk.Button(edit, text="发送本行", width=8, bg=SEND_BG, fg="white", relief=tk.FLAT, bd=0,
                  activebackground=SEND_ACTIVE, activeforeground="white", cursor="hand2",
                  font=F_TOOL, command=self._send_selected)
        self._hover_button(send_row_btn, SEND_BG, SEND_ACTIVE)
        send_row_btn.grid(row=0, column=9, padx=(6, 2))
        del_btn = tk.Button(edit, text="✕删除", width=5, bg=BTN_BG, fg=LEVEL_COLOR["E"], relief=tk.FLAT, bd=0,
                  activebackground=BTN_ACTIVE, activeforeground=LEVEL_COLOR["E"], cursor="hand2",
                  command=self._delete_selected)
        self._hover_button(del_btn, BTN_BG, BTN_ACTIVE)
        del_btn.grid(row=0, column=10)

        # 命令表: 单个 Treeview 替代几百个逐行控件(切窗恢复重绘 ~550ms -> ~60ms)。最后 pack+expand 吃中间。
        mid = tk.Frame(container, bg=BG_COLOR)
        cols = ("loop", "hex", "data", "label", "delay")
        self.tree = ttk.Treeview(mid, columns=cols, show="headings", selectmode="browse",
                                 style="Dark.Treeview")
        self.tree.heading("loop", text="循环")
        self.tree.column("loop", width=44, anchor="center", stretch=False)
        self.tree.heading("hex", text="HEX")
        self.tree.column("hex", width=44, anchor="center", stretch=False)
        self.tree.heading("data", text="数据")
        # minwidth: 数据列缩到 240 即触发横向滚动, 不随面板宽度被压成几十 px
        self.tree.column("data", width=280, minwidth=240, anchor="w")
        self.tree.heading("label", text="备注")
        self.tree.column("label", width=90, anchor="w", stretch=False)
        self.tree.heading("delay", text="延时ms")
        self.tree.column("delay", width=56, anchor="center", stretch=False)
        tvsb = ttk.Scrollbar(mid, orient="vertical", command=self.tree.yview)
        thsb = ttk.Scrollbar(mid, orient="horizontal", command=self.tree.xview)
        self.tree.configure(yscrollcommand=tvsb.set, xscrollcommand=thsb.set)
        self.tree.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        tvsb.pack(side=tk.RIGHT, fill=tk.Y)
        thsb.pack(side=tk.BOTTOM, fill=tk.X)
        self.tree.bind("<<TreeviewSelect>>", self._on_tree_select)
        self.tree.bind("<Button-1>", self._on_tree_click)   # 点"循环"/"HEX"列直接勾选(免进编辑区)
        mid.pack(fill=tk.BOTH, expand=True, padx=6, pady=2)

        self._refresh_tree()

    def _build_upgrade_page(self, parent):
        """升级页: 左侧升级工具导航 + 右侧工具详情。后续新增升级只往 _upgrade_tools 追加一项。"""
        parent.configure(bg=BG_COLOR)
        parent.grid_rowconfigure(0, weight=1)
        parent.grid_columnconfigure(0, weight=0, minsize=210)
        parent.grid_columnconfigure(1, weight=1)

        def mkbtn(parent, text, cmd, width=6):
            b = tk.Button(parent, text=text, command=cmd, width=width,
                          bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE,
                          activeforeground=BTN_FG, relief=tk.FLAT, bd=0,
                          highlightthickness=0, cursor="hand2")
            self._hover_button(b, BTN_BG, BTN_ACTIVE)
            return b

        # ── 左侧: 升级工具导航 ──
        nav = tk.Frame(parent, bg=PANEL_BG, highlightthickness=1,
                       highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)
        nav.grid(row=0, column=0, sticky="nsw", padx=(SP_3, SP_1), pady=SP_3)
        tk.Label(nav, text="升级工具", bg=PANEL_BG, fg=FG_COLOR,
                 font=("", 13, "bold")).pack(anchor="w", padx=SP_4, pady=(SP_4, SP_2))

        def mknavbtn(text, key):
            b = tk.Button(nav, text=text, command=lambda: self._show_upgrade_tool(key),
                          bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE,
                          activeforeground=BTN_FG, relief=tk.FLAT, bd=0,
                          highlightthickness=0, cursor="hand2", anchor="w",
                          padx=SP_3, pady=6, font=F_BODY_B)
            self._hover_button(b, BTN_BG, BTN_ACTIVE)
            return b

        # (key, 名称, 说明) — 后续新升级工具在此追加一项即可
        self._upgrade_tools = [
            ("us673", "US673 固件升级", "经 ESP32 原生USB 透传直连 US673 跑 CIAS OTA"),
        ]
        self._upgrade_btns = {}
        self._upgrade_pages = {}
        for key, label, desc in self._upgrade_tools:
            cell = tk.Frame(nav, bg=PANEL_BG)
            cell.pack(fill=tk.X, padx=SP_2, pady=2)
            b = mknavbtn(label, key)
            b.pack(fill=tk.X)
            tk.Label(cell, text=desc, bg=PANEL_BG, fg=MUTED_FG, font=F_LABEL,
                     anchor="w", justify="left", wraplength=170).pack(
                fill=tk.X, padx=(SP_3, 0), pady=(0, 4))
            self._upgrade_btns[key] = b

        # ── 右侧: 工具详情区 ──
        content = tk.Frame(parent, bg=BG_COLOR)
        content.grid(row=0, column=1, sticky="nsew", padx=(SP_1, SP_3), pady=SP_3)
        for key, label, _desc in self._upgrade_tools:
            page = tk.Frame(content, bg=PANEL_BG, highlightthickness=1,
                            highlightbackground=ENTRY_BORDER,
                            highlightcolor=ENTRY_BORDER_FOCUS)
            self._upgrade_pages[key] = page
        self._build_lota_panel(self._upgrade_pages["us673"], mkbtn)
        self._show_upgrade_tool("us673")

    def _show_upgrade_tool(self, key):
        """升级页: 切换左侧工具 -> 右侧详情 (pack/forget, 隐藏页不参与重绘)。"""
        if key not in self._upgrade_pages:
            return
        self._current_upgrade = key
        for k, p in self._upgrade_pages.items():
            if k == key:
                p.pack(fill=tk.BOTH, expand=True)
            else:
                p.pack_forget()
        for k, b in self._upgrade_btns.items():
            active = (k == key)
            b.config(bg=SEL_BG if active else BTN_BG,
                     fg=FG_COLOR if active else BTN_FG,
                     activebackground=TAB_ACTIVE_BG if active else BTN_ACTIVE,
                     activeforeground=FG_COLOR if active else BTN_FG)
            b._hover_base = SEL_BG if active else BTN_BG
            b._hover_active = TAB_ACTIVE_BG if active else BTN_ACTIVE

    def _build_lota_panel(self, container, mkbtn):
        """US673 串口透传升级面板 (升级页右侧详情区): 固件选择 + 进度 + 状态。"""
        lota = tk.Frame(container, bg=PANEL_BG, padx=SP_4, pady=SP_4)
        lota.pack(fill=tk.BOTH, expand=True)

        # 标题行
        head = tk.Frame(lota, bg=PANEL_BG)
        head.pack(fill=tk.X)
        tk.Label(head, text="US673 固件升级", bg=PANEL_BG, fg=FG_COLOR,
                 font=("", 15, "bold")).pack(side=tk.LEFT, pady=6)
        tk.Label(head, text="选 *_ota.bin, 经 ESP32 原生USB 透传直连 US673 烧录 (CIAS OTA)",
                 bg=PANEL_BG, fg=MUTED_FG, font=F_BODY).pack(side=tk.LEFT, padx=(SP_4, 0), pady=6)
        tk.Label(head, text="需先在『调试』页连接 ESP32", bg=PANEL_BG, fg=LEVEL_COLOR["W"],
                 font=F_LABEL).pack(side=tk.RIGHT, pady=6)

        sep = tk.Frame(lota, bg=ENTRY_BORDER, height=1)
        sep.pack(fill=tk.X, pady=(4, SP_2))

        # 固件选择行 (按钮先 side=RIGHT 锚右占位, 文件名 Label 最后 side=LEFT+expand 填中间,
        # 长名自动裁切; 否则长文件名把 Label 请求宽度撑大, 按钮会被挤出右边看不见)
        frow = tk.Frame(lota, bg=PANEL_BG)
        frow.pack(fill=tk.X, pady=(SP_2, 0))
        mkbtn(frow, "选择固件", self._lota_choose_file, width=10).pack(side=tk.LEFT)
        self._lota_cancel_btn = mkbtn(frow, "取消", self._lota_on_cancel, width=6)
        self._lota_cancel_btn.config(state=tk.DISABLED)
        self._lota_cancel_btn.pack(side=tk.RIGHT)
        self._lota_start_btn = tk.Button(
            frow, text="开始升级", command=self._lota_start, width=10,
            bg=TOOL_BG, fg="white", activebackground=TOOL_ACTIVE, activeforeground="white",
            relief=tk.FLAT, bd=0, highlightthickness=0, cursor="hand2", font=F_TOOL)
        self._hover_button(self._lota_start_btn, TOOL_BG, TOOL_ACTIVE)
        self._lota_start_btn.pack(side=tk.RIGHT, padx=SP_2)
        self._lota_file_lbl = tk.Label(frow, text="(未选择 *_ota.bin)", bg=PANEL_BG,
                                       fg=MUTED_FG, anchor="w", font=F_BODY)
        self._lota_file_lbl.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=SP_3)

        # 进度
        b1 = tk.Frame(lota, bg=PANEL_BG)
        b1.pack(fill=tk.X, pady=(SP_4, 0))
        tk.Label(b1, text="PC→US673", bg=PANEL_BG, fg=MUTED_FG, width=11,
                 anchor="w", font=F_BODY).pack(side=tk.LEFT)
        self._lota_bar = ttk.Progressbar(b1, style="LOTA.Horizontal.TProgressbar",
                                         maximum=100, length=280)
        self._lota_bar.pack(side=tk.LEFT, fill=tk.X, expand=True)

        self._lota_status = tk.Label(lota, text="就绪", bg=PANEL_BG, fg=MUTED_FG,
                                     anchor="w", font=F_BODY)
        self._lota_status.pack(fill=tk.X, pady=(SP_3, 0))

    # ---- US673 串口透传升级: 帧构造 / 线程安全 UI / worker ----
    def _lota_frame(self, aid, payload=b""):
        """AT/spec 帧: 41 54 00 01 <aid BE> <len BE> <payload> <cksum>。仅用于发"进入透传"命令。
        cksum = 除校验字节外所有字节求和 & 0xFF (与 ESP32 calculate_checksum 一致)。"""
        n = len(payload)
        body = bytes([0x41, 0x54, 0x00, 0x01,
                      (aid >> 8) & 0xFF, aid & 0xFF,
                      (n >> 8) & 0xFF, n & 0xFF]) + payload
        return body + bytes([sum(body) & 0xFF])

    def _cias_frame(self, cmd, payload=b""):
        """CIAS 帧(桥接后直连 US673): magic + checksum(仅数据) + cmd + len + version + fill + data。"""
        cs = (sum(payload) & 0xFFFF) if payload else 0
        return struct.pack("<IHHHHI", CIAS_MAGIC, cs, cmd, len(payload),
                           CIAS_VERSION, CIAS_DEF_FILL) + payload

    def _pt_feed_cias(self, data):
        """reader 线程: 累积裸字节, 按 CIAS magic 抽帧, OTA 响应帧投递给 worker。"""
        buf = self._passthru_buf
        buf.extend(data)
        magic = struct.pack("<I", CIAS_MAGIC)
        while True:
            idx = buf.find(magic)
            if idx < 0:
                if len(buf) > 3:      # 留末尾3字节, 防 magic 跨读被切断
                    del buf[:-3]
                return
            if idx > 0:
                del buf[:idx]         # 丢弃 magic 前的杂字节(可能是静音前漏出的日志尾)
            if len(buf) < CIAS_HDR_SZ:
                return
            _, _, cmd, dl, _, _ = struct.unpack("<IHHHHI", bytes(buf[:CIAS_HDR_SZ]))
            if dl > 2048:             # 合法载荷 ≤1024; 过大 = 假 magic, 跳1字节重找, 防卡死
                del buf[:1]
                continue
            fl = CIAS_HDR_SZ + dl
            if len(buf) < fl:
                return
            payload = bytes(buf[CIAS_HDR_SZ:fl])
            del buf[:fl]
            if cmd in (CIAS_OTA_START, CIAS_OTA_DATA_OK, CIAS_OTA_SUCESS,
                       CIAS_OTA_FAIL, CIAS_OTA_CHECKSUM_ERR, CIAS_OTA_DATA_FINISH):
                self._ota_resp_queue.put((cmd, payload))

    def _lota_ui(self, item):
        """worker 线程 -> 主线程: 更新进度条/状态/收尾 (勿在工作线程碰 tk 控件)。"""
        self.q.put(("LOTA", item))

    def _on_lota_ui(self, item):
        key, val = item
        if key == "bar":
            self._lota_bar["value"] = val
        elif key == "status":
            self._lota_status.config(text=val)
            self._emit_monitor(f">> US673: {val}")
        elif key == "done":
            self._lota_running = False
            self._lota_start_btn.config(state=tk.NORMAL)
            self._lota_cancel_btn.config(state=tk.DISABLED)
            self._set_tool_buttons(True)
            self.connect_btn.config(state=tk.NORMAL)
            self._emit_monitor("=== US673 串口透传升级结束 (%s) ===" % ("成功" if val else "失败/中止"))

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
            self._lota_ui(("status", "!! 有编译/烧录任务在运行, 请稍候"))
            return
        if self._factory_running:
            self._lota_ui(("status", "!! 产测进行中, 请稍候"))
            return
        if not (self.ser and self.connected):
            self._lota_ui(("status", "!! 未连接, 无法升级 US673"))
            return
        if not self._lota_file or not os.path.exists(self._lota_file):
            self._lota_ui(("status", "!! 请先选择 US673 固件 (*_ota.bin)"))
            return
        self._lota_running = True
        self._lota_cancel.clear()
        self._lota_start_btn.config(state=tk.DISABLED)
        self._lota_cancel_btn.config(state=tk.NORMAL)
        self._set_tool_buttons(False)
        self.connect_btn.config(state=tk.DISABLED)
        self._lota_bar["value"] = 0
        threading.Thread(target=self._lota_worker, args=(self._lota_file,), daemon=True).start()

    def _lota_on_cancel(self):
        if self._lota_running:
            self._lota_cancel.set()
            self._emit_monitor("=== 请求取消 US673 升级 ===")

    def _pt_send_cias(self, cmd, payload=b""):
        try:
            self.ser.write(self._cias_frame(cmd, payload))
        except Exception as e:
            self._lota_ui(("status", f"!! 发送失败: {e}"))

    def _pt_wait_resp(self, timeout):
        """等 reader 解析出的 OTA 响应帧 (cmd, data); 超时/取消返回 None。"""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if self._lota_cancel.is_set():
                return None
            try:
                return self._ota_resp_queue.get(timeout=0.1)
            except queue.Empty:
                continue
        return None

    def _pt_finish(self, ok, msg):
        """收尾: 发退出魔术字令 ESP32 重启退出桥接。ESP32-S3 的 USB-JTAG 软重启后端口常**不掉线**,
        没有掉线事件来切回文本模式, 故这里等几秒(仍 discard 吞掉 US673/ESP32 重启过渡期裸字节)后
        主动切回文本模式, 让重启后的 ESP32 日志能正常显示。端口若真掉线, reader 掉线分支也会切回。"""
        try:
            if self.ser and self.connected:
                self.ser.write(PT_EXIT_MAGIC)
        except Exception:
            pass
        self._lota_ui(("status", msg))
        if self._passthru_active:
            time.sleep(3.0)                 # 等 ESP32 重启; 期间裸字节继续被 discard, 不显示成乱码
            self._passthru_active = False
            self._passthru_buf.clear()
        self._lota_ui(("done", ok))

    def _lota_worker(self, path):
        try:
            with open(path, "rb") as f:
                fw = f.read()
        except Exception as e:
            self._pt_finish(False, f"读文件失败: {e}")
            return
        size = len(fw)
        if size == 0:
            self._pt_finish(False, "固件为空")
            return
        if size > PT_MAX_SIZE:
            self._pt_finish(False, f"固件 {size}B 超上限 {PT_MAX_SIZE}B")
            return

        # 1) 发 AT 进入命令 → reader 切 CIAS 帧模式。ESP32 收到即静音日志+裸转发, 给它一点时间切换。
        self._lota_ui(("status", "进入 US673 透传桥接…"))
        try:
            self.ser.write(self._lota_frame(PT_ENTER_AID, b""))
        except Exception as e:
            self._pt_finish(False, f"进入桥接失败: {e}")
            return
        while not self._ota_resp_queue.empty():
            self._ota_resp_queue.get_nowait()
        self._passthru_buf.clear()   # 清上次中止残留(此刻 active 仍 False, reader 不会并发碰它)
        self._passthru_active = True
        time.sleep(0.3)

        try:
            # 2) OTA_START + size(4B小端)。桥接切换有竞态, START 多试几次。
            self._lota_ui(("status", f"OTA_START size={size}"))
            started = False
            for _ in range(3):
                if self._lota_cancel.is_set():
                    self._pt_finish(False, "已取消")
                    return
                self._pt_send_cias(CIAS_OTA_START, struct.pack("<I", size))
                r = self._pt_wait_resp(PT_RESP_TIMEOUT)
                if r and r[0] == CIAS_OTA_START:
                    started = True
                    break
            if not started:
                self._pt_finish(False, "OTA_START 无响应 (桥接/US673 未就绪)")
                return
            self._lota_ui(("status", "US673 确认 OTA_START, 传输中…"))

            # 3) OTA_DATA: seq(4B小端)+data(≤1020), 逐帧 ack
            total = (size + PT_PKT_SIZE - 1) // PT_PKT_SIZE
            seq = 0
            while seq < total:
                if self._lota_cancel.is_set():
                    self._pt_finish(False, "已取消")
                    return
                chunk = fw[seq * PT_PKT_SIZE: seq * PT_PKT_SIZE + PT_PKT_SIZE]
                payload = struct.pack("<I", seq) + chunk
                ok = False
                for _ in range(PT_MAX_RETRY):
                    if self._lota_cancel.is_set():
                        self._pt_finish(False, "已取消")
                        return
                    self._pt_send_cias(CIAS_OTA_DATA, payload)
                    r = self._pt_wait_resp(PT_RESP_TIMEOUT)
                    if r is None:
                        continue                       # 超时重试
                    if r[0] == CIAS_OTA_DATA_OK:
                        if len(r[1]) >= 4:
                            ack = struct.unpack("<I", r[1][:4])[0]
                            if ack != seq:
                                seq = ack               # 按设备确认的 seq 对齐
                        ok = True
                        break
                    if r[0] == CIAS_OTA_CHECKSUM_ERR:
                        continue                       # 校验错重试
                    if r[0] == CIAS_OTA_FAIL:
                        self._pt_finish(False, "US673 报告 FAIL")
                        return
                if not ok:
                    self._pt_finish(False, f"seq={seq} 重试 {PT_MAX_RETRY} 次失败")
                    return
                seq += 1
                self._lota_ui(("bar", int(min(seq * PT_PKT_SIZE, size) * 100 / size)))

            # 4) DATA_FINISH → 等 SUCESS
            self._lota_ui(("status", "发送 DATA_FINISH, 等待 US673 校验…"))
            self._pt_send_cias(CIAS_OTA_DATA_FINISH, b"")
            r = self._pt_wait_resp(PT_FINISH_TIMEOUT)
            if r and r[0] == CIAS_OTA_SUCESS:
                self._lota_ui(("bar", 100))
                self._pt_finish(True, "US673 升级成功! 设备将重启")
            else:
                self._pt_finish(False, f"升级失败/超时 (resp={hex(r[0]) if r else None})")
        except Exception as e:
            self._pt_finish(False, f"透传异常: {e}")

    def _edit_bind(self, entry):
        """编辑区 Entry: 失焦/回车即把改动写回 self.commands + 刷新对应表格行。"""
        entry.bind("<FocusOut>", lambda e: self._apply_edit())
        entry.bind("<Return>", lambda e: self._apply_edit())

    def _row_values(self, c):
        return ("✓" if c.get("loop") else "", "✓" if c.get("hex") else "",
                c.get("data", ""), c.get("label", ""), c.get("delay_ms", 1000))

    def _refresh_tree(self):
        """按 self.commands 全量重建 Treeview 行(iid = 索引字符串)。增/删/导入后调用。"""
        self.tree.delete(*self.tree.get_children())
        for i, c in enumerate(self.commands):
            self.tree.insert("", "end", iid=str(i), values=self._row_values(c))

    def _edit_load(self, idx):
        """把 commands[idx] 载入编辑区。"""
        c = self.commands[idx]
        self.edit_loop_var.set(bool(c.get("loop")))
        self.edit_hex_var.set(bool(c.get("hex", True)))
        self.edit_data_var.set(c.get("data", ""))
        self.edit_label_var.set(c.get("label", ""))
        self.edit_delay_var.set(str(c.get("delay_ms", 1000)))
        self._editing_iid = str(idx)

    def _clear_edit(self):
        self._editing_iid = None
        self.edit_data_var.set("")
        self.edit_label_var.set("")
        self.edit_delay_var.set("1000")
        self.edit_loop_var.set(False)
        self.edit_hex_var.set(True)

    def _apply_edit(self):
        """把编辑区当前值写回 commands[编辑行] 并刷新该行显示。发送/保存/循环/切行前调用。"""
        iid = self._editing_iid
        if iid is None:
            return
        idx = int(iid)
        if idx >= len(self.commands):
            self._editing_iid = None
            return
        try:
            delay = int(self.edit_delay_var.get())
        except ValueError:
            delay = 1000
        self.commands[idx] = {
            "label": self.edit_label_var.get(),
            "hex": bool(self.edit_hex_var.get()),
            "data": self.edit_data_var.get().strip(),
            "delay_ms": delay,
            "loop": bool(self.edit_loop_var.get()),
        }
        if self.tree.exists(iid):
            self.tree.item(iid, values=self._row_values(self.commands[idx]))

    def _on_tree_select(self, _evt=None):
        sel = self.tree.selection()
        if sel:
            self._edit_load(int(sel[0]))

    def _on_tree_click(self, e):
        """点"循环"(#1)/"HEX"(#2)列直接切换该行布尔值, 免去进编辑区; 其它列走正常选中。"""
        if self.tree.identify_region(e.x, e.y) != "cell":
            return
        col = self.tree.identify_column(e.x)
        row = self.tree.identify_row(e.y)
        if not row or col not in ("#1", "#2"):
            return
        idx = int(row)
        key = "loop" if col == "#1" else "hex"
        self.commands[idx][key] = not self.commands[idx].get(key, False)
        self.tree.item(row, values=self._row_values(self.commands[idx]))
        if self._editing_iid == row:   # 该行正在编辑区 -> 同步复选框
            (self.edit_loop_var if key == "loop" else self.edit_hex_var).set(self.commands[idx][key])

    def _add_cmd_row(self):
        self._apply_edit()
        self.commands.append({"label": "", "hex": True, "data": "", "delay_ms": 1000, "loop": False})
        self._refresh_tree()
        iid = str(len(self.commands) - 1)
        self.tree.selection_set(iid)
        self.tree.see(iid)
        self._edit_load(int(iid))

    def _delete_selected(self):
        sel = self.tree.selection()
        if not sel:
            self._emit_monitor("!! 未选中要删除的命令行")
            return
        del self.commands[int(sel[0])]
        self._clear_edit()
        self._refresh_tree()

    def _send_free(self):
        self._tx(self.free_send_var.get(), self.hex_send_var.get(), self.crlf_var.get())

    def _send_selected(self):
        """发送 Treeview 当前选中行(先把编辑区改动写回)。"""
        self._apply_edit()
        sel = self.tree.selection()
        if not sel:
            self._emit_monitor("!! 未选中要发送的命令行")
            return
        c = self.commands[int(sel[0])]
        self._tx(c.get("data", ""), bool(c.get("hex", True)))

    def _toggle_loop(self):
        if self.loop_flag.is_set():
            self.loop_flag.clear()
            self.loop_btn.config(text="循环发送")
        else:
            self._apply_edit()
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
                self.commands.append({"label": label, "hex": is_hex, "data": payload,
                                      "delay_ms": int(delay) if delay.isdigit() else 1000, "loop": True})
                n_new += 1
            if n_new:
                self._refresh_tree()
            self._emit_monitor(f"从 ini 导入 {n_new} 条命令 (记得点'保存')")
        except Exception as e:
            self._emit_monitor(f"!! 导入 ini 失败: {e}")

    # ================================================================ 产测
    # ---- 配置持久化 (factory_config.json, 独立于 commands.json) ----
    def _factory_cfg_file(self):
        return os.path.join(app_dir(), "factory_config.json")

    def _load_factory_cfg(self):
        try:
            with open(self._factory_cfg_file(), encoding="utf-8") as f:
                cfg = json.load(f)
            self.ft_ssid_var.set(str(cfg.get("wifi_ssid", "")))
            self.ft_pwd_var.set(str(cfg.get("wifi_password", "")))
        except Exception:
            pass   # 首次运行无配置文件, 忽略

    def _save_factory_cfg(self):
        try:
            with open(self._factory_cfg_file(), "w", encoding="utf-8") as f:
                json.dump({"wifi_ssid": self.ft_ssid_var.get().strip(),
                           "wifi_password": self.ft_pwd_var.get()},
                          f, ensure_ascii=False, indent=2)
        except Exception as e:
            self._emit_monitor(f"!! 保存产测配置失败: {e}")

    # ---- UI ----
    # ================================================================ MCU XModem 升级测试
    # 独立第二路串口 + XMODEM-CRC 接收状态机, 模拟外部 MCU 把 ESP32 发来的固件收下存盘。
    # 协议对端 = components/net/xmodem/xmodem_transmitter.c (XMODEM-CRC: 收方发 C 启动,
    #   每包 SOH|id|~id|128B data|crc_hi|crc_lo (128B 块) 或 STX|id|~id|1024B data|crc_hi|crc_lo
    #   (XMODEM-1K, >1M 固件用), 收方 ACK/NACK, 发方 EOT 结束)。
    def _build_mcu_page(self, parent):
        parent.configure(bg=BG_COLOR)

        # ── 顶部: 独立串口选择 + 打开/关闭 ──
        top = tk.Frame(parent, bg=PANEL_BG, padx=10, pady=8)
        top.pack(fill=tk.X)
        tk.Label(top, text="端口:", bg=PANEL_BG, fg=MUTED_FG).pack(side=tk.LEFT)
        self._xport_cb = ttk.Combobox(top, width=14, state="readonly", style="Dark.TCombobox")
        self._xport_cb.pack(side=tk.LEFT, padx=(2, 4))
        xrefresh_btn = tk.Button(top, text="刷新", command=self._xrefresh_ports, width=5,
                  bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE, activeforeground=BTN_FG,
                  relief=tk.FLAT, bd=0, highlightthickness=0, cursor="hand2")
        self._hover_button(xrefresh_btn, BTN_BG, BTN_ACTIVE)
        xrefresh_btn.pack(side=tk.LEFT)
        tk.Label(top, text="波特率:", bg=PANEL_BG, fg=MUTED_FG).pack(side=tk.LEFT, padx=(10, 0))
        self._xbaud_cb = ttk.Combobox(top, width=9, style="Dark.TCombobox",
                                       values=["115200", "230400", "460800", "921600", "1000000"])
        self._xbaud_cb.set("115200")
        self._xbaud_cb.pack(side=tk.LEFT, padx=(2, 8))
        self._xopen_btn = tk.Button(top, text="打开串口", command=self._xtoggle_port, width=9,
                                    bg=SEND_BG, fg="white", activebackground=SEND_ACTIVE,
                                    activeforeground="white", relief=tk.FLAT, bd=0,
                                    highlightthickness=0, cursor="hand2", font=F_TOOL)
        self._hover_button(self._xopen_btn, SEND_BG, SEND_ACTIVE)
        self._xopen_btn.pack(side=tk.LEFT)
        self._xport_state = tk.Label(top, text="未打开", bg=PANEL_BG, fg=MUTED_FG)
        self._xport_state.pack(side=tk.LEFT, padx=(10, 0))

        # ── 控制条: 停止接收 / 打开 logs 目录 ──
        # 打开串口即自动进入接收 (XModem 协议由接收方发 C 主导, 必须自动启动, 否则 ESP32 等不到 C 超时),
        # 故无"开始接收"按钮; "停止"会同时关闭串口。
        ctrl = tk.Frame(parent, bg=PANEL_BG, padx=10, pady=4)
        ctrl.pack(fill=tk.X)
        self._xstop_btn = tk.Button(ctrl, text="停止接收", command=self._xmodem_stop, width=12,
                                    bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE,
                                    activeforeground=BTN_FG, relief=tk.FLAT, bd=0,
                                    highlightthickness=0, cursor="hand2", state=tk.DISABLED)
        self._hover_button(self._xstop_btn, BTN_BG, BTN_ACTIVE)
        self._xstop_btn.pack(side=tk.LEFT)
        xlogs_btn = tk.Button(ctrl, text="打开 logs 目录", command=self._xopen_logs_dir, width=14,
                  bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE, activeforeground=BTN_FG,
                  relief=tk.FLAT, bd=0, highlightthickness=0, cursor="hand2")
        self._hover_button(xlogs_btn, BTN_BG, BTN_ACTIVE)
        xlogs_btn.pack(side=tk.LEFT, padx=6)

        # ── 进度 + 统计 ──
        stat = tk.Frame(parent, bg=PANEL_BG, padx=10, pady=6)
        stat.pack(fill=tk.X)
        self._xbar = ttk.Progressbar(stat, style="LOTA.Horizontal.TProgressbar",
                                     maximum=100, length=420)
        self._xbar.pack(side=tk.LEFT, fill=tk.X, expand=True)
        self._xstat_lbl = tk.Label(stat, text="就绪  (0 包 / 0 字节)", bg=PANEL_BG, fg=FG_COLOR,
                                   anchor=tk.W, font=F_LABEL)
        self._xstat_lbl.pack(side=tk.LEFT, padx=(10, 0))

        # ── 接收日志 (只读 Text + 竖滚动条) ──
        logf = tk.Frame(parent, bg=BG_COLOR)
        logf.pack(fill=tk.BOTH, expand=True, padx=8, pady=(4, 8))
        self._xlog = tk.Text(logf, wrap=tk.WORD, font=("Consolas", 10),
                             bg=BG_COLOR, fg=FG_COLOR, insertbackground=FG_COLOR,
                             relief=tk.FLAT, bd=0, state=tk.DISABLED,
                             padx=6, pady=4, spacing1=1, spacing3=1,
                             selectbackground=SEL_BG, selectforeground=FG_COLOR,
                             highlightthickness=1, highlightbackground=ENTRY_BORDER,
                             highlightcolor=ENTRY_BORDER)
        xsb = ttk.Scrollbar(logf, orient=tk.VERTICAL, command=self._xlog.yview)
        self._xlog.configure(yscrollcommand=xsb.set)
        self._xlog.pack(side=tk.LEFT, fill=tk.BOTH, expand=True, padx=(4, 0), pady=2)
        xsb.pack(side=tk.LEFT, fill=tk.Y, pady=2)
        self._xlog.tag_config("ok", foreground=LEVEL_COLOR["I"])
        self._xlog.tag_config("warn", foreground=LEVEL_COLOR["W"])
        self._xlog.tag_config("err", foreground=LEVEL_COLOR["E"])
        self._xlog.tag_config("mon", foreground=MON_COLOR)

        self._xrefresh_ports()

    # ---- 独立串口 ----
    def _xrefresh_ports(self):
        ports = list_ports()
        self._xport_cb["values"] = ports
        if ports and not self._xport_cb.get():
            self._xport_cb.set(ports[0])

    def _xtoggle_port(self):
        if self._xser and self._xser.is_open:
            self._xclose_port()
        else:
            self._xopen_port()

    def _xopen_port(self):
        port = self._xport_cb.get().strip()
        if not port:
            self._xlog_put("!! 未选择端口", "err")
            return
        try:
            baud = int(self._xbaud_cb.get())
        except ValueError:
            baud = 115200
        try:
            ser = serial.Serial()
            ser.port = port
            ser.baudrate = baud
            ser.timeout = 0.2
            ser.dtr = False
            ser.rts = False
            ser.open()
        except Exception as e:
            self._xlog_put(f"!! 打开 {port} 失败: {e}", "err")
            return
        self._xser = ser
        self._xopen_btn.config(text="关闭串口", bg=BTN_BG)
        self._xport_state.config(text=f"已打开 {port} @ {baud}", fg="#8ae68a")
        self._xlog_put(f"=== 已打开 {port} @ {baud}, 自动进入接收 ===", "mon")
        # 打开即接收: XModem 协议由接收方发 C 主导, 必须立刻启动 worker, 否则 ESP32 等不到 C 超时。
        self._xmodem_start()

    def _xclose_port(self):
        # 先停接收 worker (置 cancel, worker 会在下一轮退出), 再关串口。
        if self._xmodem_running:
            self._xmodem_cancel.set()
            self._xlog_put("=== 停止接收并关闭串口 ===", "warn")
        if self._xser:
            try:
                self._xser.close()
            except Exception:
                pass
            self._xser = None
        self._xmodem_running = False
        self._xopen_btn.config(text="打开串口", bg=SEND_BG)
        self._xport_state.config(text="未打开", fg=MUTED_FG)
        self._xstop_btn.config(state=tk.DISABLED)

    def _xopen_logs_dir(self):
        logs_dir = os.path.join(app_dir(), "logs")
        os.makedirs(logs_dir, exist_ok=True)
        try:
            os.startfile(logs_dir)      # Windows: 资源管理器打开
        except Exception as e:
            self._xlog_put(f"!! 打开目录失败: {e}", "err")

    # ---- 接收日志输出 (主线程安全) ----
    def _xlog_put(self, msg, tag=""):
        """向接收日志框追加一行。仅主线程调用 (worker 经 self.q 投递 XMSG 事件)。

        行数超 XMODEM_LOG_MAX_LINES 时删头部旧行 —— Tk Text 的 insert/see 是 O(行数),
        大固件一次升级上千行日志不裁剪会越插越卡。"""
        ts = _now_hms()
        self._xlog.configure(state=tk.NORMAL)
        self._xlog.insert(tk.END, f"[{ts}] {msg}\n", tag or ())
        lines = int(self._xlog.index("end-1c").split(".")[0])
        if lines > XMODEM_LOG_MAX_LINES:
            self._xlog.delete("1.0", f"{lines - XMODEM_LOG_MAX_LINES + 1}.0")
        self._xlog.see(tk.END)
        self._xlog.configure(state=tk.DISABLED)

    # ---- 开始 / 停止 ----
    def _xmodem_start(self):
        if self._xmodem_running:
            return
        if not (self._xser and self._xser.is_open):
            self._xlog_put("!! 串口未打开", "err")
            return
        # 起一个带时间戳的输出文件; 即便中途失败也保留已收到的部分便于排查
        logs_dir = os.path.join(app_dir(), "logs")
        os.makedirs(logs_dir, exist_ok=True)
        ts = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
        self._xmodem_file = os.path.join(logs_dir, f"mcu_fw_{ts}.bin")
        self._xmodem_bytes = 0
        self._xmodem_pkts = 0
        self._xmodem_bad = 0
        self._xmodem_last_id = 0
        self._xmodem_fw_size = 0
        self._xmodem_total_pkts = 0
        self._xmodem_block = 0
        self._xmodem_cancel.clear()
        self._xmodem_gen += 1            # 新一代 worker; 旧 worker 退出时若发现自己过代则不投递 DONE
        my_gen = self._xmodem_gen
        self._xmodem_running = True
        self._xstop_btn.config(state=tk.NORMAL)
        self._xbar["value"] = 0
        self._xstat_last = ""
        self._xstat_lbl.config(text="等待 ESP32 发起 OTA…  (0 包 / 0 字节)")
        self._xlog_put(f"=== 接收就绪 → {os.path.basename(self._xmodem_file)} ===", "mon")
        self._xlog_put("等待 ESP32 发 WRITE_OTA_START(0x0801)…", "mon")
        threading.Thread(target=self._xmodem_worker, args=(my_gen,), daemon=True).start()

    def _xmodem_stop(self):
        # 停止 = 停接收 + 关串口 (打开即接收的对称收尾)。
        if self._xser and self._xser.is_open:
            self._xclose_port()

    def _xmodem_ui(self, msg, tag=""):
        """worker 线程 -> 主线程: 投递日志/状态/收尾 (勿在工作线程碰 tk 控件)。"""
        self.q.put(("XMSG", (msg, tag)))

    def _on_xmodem_ui(self, item):
        msg, tag = item
        # 约定: "STAT:" 开头的是里程碑/事件 -> 进日志框 (tag ok); 高频的实时进度
        # 由主线程 _xmodem_tick 轮询计数器刷新, 不再经消息队列, 大固件不刷屏。
        if msg.startswith("STAT:"):
            self._xlog_put(msg[5:], "ok")
        elif msg == "DONE:ok":
            self._xmodem_finish(True)
        elif msg == "DONE:fail":
            self._xmodem_finish(False)
        else:
            self._xlog_put(msg, tag)

    def _xmodem_finish(self, ok):
        self._xmodem_running = False
        self._xstop_btn.config(state=tk.DISABLED)
        if ok:
            self._xbar["value"] = 100
            self._xstat_lbl.config(text=f"接收完成 {self._xmodem_pkts} 包 / {self._xmodem_bytes} 字节")
            self._xlog_put(
                f"=== 接收完成: {self._xmodem_pkts} 包 / {self._xmodem_bytes} 字节, "
                f"坏包 {self._xmodem_bad} → {os.path.basename(self._xmodem_file)} ===", "ok")
            self._xlog_put("用外部工具和原始下发固件对比 (certutil -hashfile <file> SHA256)", "mon")
        else:
            self._xstat_lbl.config(text=f"接收中止 {self._xmodem_pkts} 包 / {self._xmodem_bytes} 字节")
            self._xlog_put(
                f"=== 接收中止: 已收 {self._xmodem_pkts} 包 / {self._xmodem_bytes} 字节 ===", "err")

    # ---- XMODEM-CRC 接收状态机 (worker 线程) ----
    def _xmodem_worker(self, my_gen):
        """独立 reader: AT 握手 → XMODEM-CRC 接收。

        两阶段协议 (对端 iot_xmodem_ota.c + xmodem_transmitter.c):
          阶段1 AT 握手 (帧 = 41 54 00 01 | aid2 | len2 | payload | cksum1, cksum=和&0xFF):
            a) 等 ESP32 发 WRITE_OTA_START(0x0801): payload = size(4B BE)+ver_len+ver+crc32(4B BE)+md5
               (流式透传 >1M 固件时 crc32 字段为 0 = 下载未完成尚不可知, 以 md5 校验为准)
            b) 回 WRITE_OTA_START_RSP(0x8801): payload[0]=0 (接受)
            c) 发 READ_OTA_START(0x0802): payload 空 (ESP32 不校验内容, 只看来没来)
            d) 等 READ_OTA_START_RSP(0x8802): payload[0]=1 + size + ver_len + ver + crc32 + md5
          阶段2 XMODEM-CRC (对端 xmodem_transmitter.c):
            收方发 C 启动 → 数据帧 SOH|id|~id|128B|crc_hi|crc_lo (133B, ≤1M 固件) 或
            STX|id|~id|1024B|crc_hi|crc_lo (1029B, XMODEM-1K, >1M 固件) → ACK/NACK → EOT 收尾。
            块大小由首包帧头决定, 收到首包后按实际块大小修正总包数。

        代际守卫: 用户快速"关闭→打开"会起第二个 worker, 旧 worker 退出时若直接投递 DONE
        会污染新 worker 的 UI 状态 (_xmodem_running/按钮)。故退出前比对 my_gen 与
        self._xmodem_gen, 仅当自己是最新一代时才投递 DONE。"""
        SOH, STX, EOT, ACK, NACK, CAN, C = 0x01, 0x02, 0x04, 0x06, 0x15, 0x18, 0x43
        PKT = 128                          # 握手阶段先按 128B 估总包数; 首包到达后按实际块大小修正
        # SOH+id+~id+128B data+crc_hi+crc_lo = 133; STX+id+~id+1024B data+crc_hi+crc_lo = 1029
        FRAME_BY_HEAD = {SOH: 133, STX: 1029}
        # AT 帧的固定头 (41 54 00 01) + 校验和 = 9 字节开销
        AT_HDR = bytes([0x41, 0x54, 0x00, 0x01])

        def at_frame(aid, payload=b""):
            """构造 AT 帧: 41 54 00 01 | aid(2 BE) | len(2 BE) | payload | cksum(和&0xFF)。"""
            n = len(payload)
            body = AT_HDR + bytes([(aid >> 8) & 0xFF, aid & 0xFF,
                                  (n >> 8) & 0xFF, n & 0xFF]) + payload
            return body + bytes([sum(body) & 0xFF])

        def done(ok):
            """代际守卫的收尾: 仅当自己是最新 worker 时才投递 DONE, 避免污染新 worker。"""
            if my_gen == self._xmodem_gen:
                self._xmodem_ui("DONE:ok" if ok else "DONE:fail")

        # 打开输出文件 (二进制); 失败直接收尾
        try:
            fout = open(self._xmodem_file, "wb")
        except Exception as e:
            self._xmodem_ui(f"!! 创建文件失败: {e}", "err")
            done(False)
            return

        ser = self._xser
        buf = bytearray()
        phase = "at"                        # "at" = AT 握手, "xm" = XMODEM 接收
        started = False                     # XMODEM 是否已收到首包
        c_timer = time.monotonic()
        idle_deadline = time.monotonic() + 60.0   # 握手阶段总等待上限
        last_rx = time.monotonic()
        last_preview = 0.0                  # RX 原始字节预览节流: 传输开始后 1s 最多 1 条
        last_pct = -1                       # 进度日志节流: 百分比变化才投一条 (1% 粒度)
        eot_acked = False
        # 握手状态: 0=等 WRITE_OTA_START, 1=已回 8801 待发 0802, 2=已发 0802 等 8802, 3=握手完成
        hs = 0

        def send(b):
            try:
                ser.write(bytes([b]))
            except Exception as e:
                self._xmodem_ui(f"!! 发送失败: {e}", "err")

        def send_frame(frame):
            try:
                ser.write(frame)
            except Exception as e:
                self._xmodem_ui(f"!! 发送失败: {e}", "err")

        try:
            while not self._xmodem_cancel.is_set():
                # ── 启动/空闲节拍 ──
                now = time.monotonic()
                if phase == "xm" and not started:
                    # XMODEM 启动: 每 1s 发 C, 直到收到第一个 SOH
                    if now - c_timer >= 1.0:
                        send(C)
                        c_timer = now
                    if now > idle_deadline:
                        self._xmodem_ui("!! 等待 ESP32 超时 (未收到 XMODEM 首包)", "err")
                        break
                elif phase == "at" and hs == 1:
                    # 已回 8801, 主动发 READ_OTA_START(0x0802) 请求固件; ESP32 收到才进 XMODEM 发送
                    if now - c_timer >= 0.5:
                        send_frame(at_frame(0x0802, b""))
                        c_timer = now
                if now > idle_deadline and not started:
                    self._xmodem_ui("!! 等待 ESP32 超时 (无 OTA 请求)", "err")
                    break

                # ── 读字节 (短阻塞) ──
                try:
                    n = ser.in_waiting
                    data = ser.read(n if n else 1)
                except Exception as e:
                    self._xmodem_ui(f"!! 串口读失败: {e}", "err")
                    break
                if not data:
                    # 无数据容忍: 必须覆盖 ESP32 断点续传重连窗口 (60s), 详见
                    # XMODEM_IDLE_TIMEOUT_S 注释。期间进度不动是正常的, 不要误报中断。
                    if started and time.monotonic() - last_rx > XMODEM_IDLE_TIMEOUT_S:
                        self._xmodem_ui(f"!! 传输中断 ({XMODEM_IDLE_TIMEOUT_S}s 无数据)", "err")
                        break
                    continue
                last_rx = time.monotonic()
                buf.extend(data)
                # 原始 RX 字节流展示: 让用户能直接看到这路串口收到了什么 (排查接线/端口是否选对)。
                # 只显示前 16 字节 hex + 总字节数。握手阶段每条都显示 (确认数据在走);
                # XMODEM 传输开始后降频到 1s 最多 1 条, 否则每块一条会把 UI 队列灌满。
                preview = " ".join("%02X" % b for b in data[:16])
                more = "…" if len(data) > 16 else ""
                t_now = time.monotonic()
                if not started or t_now - last_preview >= 1.0:
                    last_preview = t_now
                    self._xmodem_ui(f"RX<{len(data)}B> {preview}{more}", "mon")

                # ── 阶段1: AT 握手 ──
                if phase == "at":
                    while True:
                        fi, ftotal, complete = self._find_at_frame(buf)
                        if fi < 0:
                            # 无可信 AT 帧头。OTA 期间 UART1 只有 AT 帧, 字节要么是
                            # 分片到达的帧头前缀(如先到 1 字节 41), 要么是帧间杂散。
                            # 关键: 不能逐字节丢——分片帧头(41 / 41 54 / 41 54 00)会被
                            # 当杂字节丢掉, 后续字节再也拼不回 41 54 00 01, 整帧重组
                            # 失败, 表现为"收到数据但握手超时"。保留末尾最多 4 字节
                            # (完整 AT 帧头 41 54 00 01)等下一轮拼回。
                            if hs >= 2:
                                # 已发 READ_OTA_START, 对端可能直接进 XMODEM 发数据帧;
                                # SOH=128B 块 (≤1M 固件), STX=1024B 块 (XMODEM-1K, >1M 固件)。
                                # 防误判: 大固件握手帧 payload 可能含 0x01/0x02 (如 16MB
                                # size=0x01000000 首字节就是 0x01)。若该字节前面有 AT 帧头
                                # 41 54, 说明它是 AT 帧的一部分, 不能切阶段。
                                idx_soh = buf.find(SOH) if SOH in buf else -1
                                idx_stx = buf.find(STX) if STX in buf else -1
                                if idx_soh >= 0 or idx_stx >= 0:
                                    k = (idx_soh if (idx_soh >= 0 and
                                                     (idx_stx < 0 or idx_soh < idx_stx))
                                         else idx_stx)
                                    if b"\x41\x54" not in buf[:k]:
                                        del buf[:k]
                                        phase = "xm"
                                        idle_deadline = time.monotonic() + 60.0
                                        c_timer = time.monotonic()
                                        self._xmodem_ui("ESP32 进入 XMODEM 发送, 启动接收", "mon")
                                        break
                            if len(buf) > 4:
                                del buf[:-4]   # 丢前段杂字节, 留末尾 ≤4 字节作帧头前缀
                            break             # 等下一轮 read 拼回
                        if not complete:
                            break            # 帧未收全, 等下一轮
                        aid = (buf[fi + 4] << 8) | buf[fi + 5]
                        plen = (buf[fi + 6] << 8) | buf[fi + 7]
                        payload = bytes(buf[fi + 8:fi + 8 + plen])
                        del buf[:fi + ftotal]

                        if aid == 0x0801 and hs == 0:
                            # WRITE_OTA_START: 解出 size/version/crc32, 回 8801 接受
                            fw_size = struct.unpack(">I", payload[:4])[0] if len(payload) >= 4 else 0
                            self._xmodem_fw_size = fw_size
                            # 总包数 = ceil(fw_size / 128); 0 字节时记 0, UI 显示成 "0 包"
                            self._xmodem_total_pkts = (fw_size + PKT - 1) // PKT if fw_size > 0 else 0
                            self._xmodem_ui(
                                f"STAT:收到 WRITE_OTA_START, 固件 {fw_size} 字节 "
                                f"({self._xmodem_total_pkts} 包), 回复接受")
                            send_frame(at_frame(0x8801, bytes([0x00])))
                            hs = 1
                            c_timer = time.monotonic()
                            idle_deadline = time.monotonic() + 60.0
                        elif aid == 0x8802 and hs >= 1:
                            # READ_OTA_START_RSP: 握手完成, 切 XMODEM
                            self._xmodem_ui("收到 READ_OTA_START_RSP, 握手完成", "mon")
                            hs = 3
                            phase = "xm"
                            idle_deadline = time.monotonic() + 60.0
                            c_timer = time.monotonic()
                            self._xmodem_ui("等待 XMODEM 首包… (每 1s 发 C)", "mon")
                            break
                        else:
                            self._xmodem_ui(f"!! 握手阶段收到未预期 aid=0x{aid:04X}", "warn")
                    continue

                # ── 阶段2: XMODEM-CRC 接收 ──
                # 循环条件用 while buf: 而非 len(buf)>=FRAME —— EOT/CAN 是单字节
                # 控制符, 最后一个数据包后 buf 里只剩 0x04, 若要求满 133 字节才进循环,
                # EOT 永远得不到处理, 表现为"收完全部数据却 30s 后报传输中断"。
                while buf:
                    head = buf[0]
                    if head == EOT:
                        del buf[:1]
                        send(ACK)             # EOT 回 ACK, 发方据此进入 COMPLETE
                        eot_acked = True
                        self._xmodem_ui(
                            f"STAT:完成 {self._xmodem_pkts} 包 / {self._xmodem_bytes} 字节")
                        done(True)
                        fout.close()
                        return
                    if head == CAN:
                        del buf[:1]
                        self._xmodem_ui("!! 对端 CAN 中止", "err")
                        fout.close()
                        done(False)
                        return
                    if head not in FRAME_BY_HEAD:
                        # 帧头错位: 丢1字节重新对齐 (可能是线路噪声)
                        del buf[:1]
                        continue
                    frame_len = FRAME_BY_HEAD[head]
                    if len(buf) < frame_len:
                        break               # 数据帧未收全, 等下一轮
                    # 已确认首字节是 SOH/STX 且收满一帧 -> XMODEM 传输已开始。置 started 并
                    # 刷新 idle_deadline, 否则启动节拍的 "未收到首包" 30s 超时会误杀
                    # 正在进行的传输 (分片慢/重发都会让首包校验晚于切阶段后 30s)。
                    if not started:
                        started = True
                        idle_deadline = time.monotonic() + 60.0
                    # 块大小由帧头定: SOH=128B / STX=1024B (XMODEM-1K, >1M 固件)。
                    # 首包确定后修正总包数 (握手时是按 128B 估的, 进度百分比才准)。
                    pkt_len = 128 if head == SOH else 1024
                    if pkt_len != self._xmodem_block:
                        self._xmodem_block = pkt_len
                        if self._xmodem_fw_size > 0:
                            self._xmodem_total_pkts = (self._xmodem_fw_size + pkt_len - 1) // pkt_len
                        self._xmodem_ui(
                            f"XMODEM-{'1K' if pkt_len == 1024 else '128'} 模式 "
                            f"(块 {pkt_len}B, 共 {self._xmodem_total_pkts} 包)", "mon")
                    pkt = bytes(buf[:frame_len])
                    pid = pkt[1]
                    pid_inv = pkt[2]
                    payload = pkt[3:3 + pkt_len]
                    crc_hi = pkt[3 + pkt_len]
                    crc_lo = pkt[3 + pkt_len + 1]
                    del buf[:frame_len]

                    # 校验: id 互补 + CRC16 (多项式 0x1021, 初值 0, 高字节在前)
                    if pid_inv != (0xFF - pid) & 0xFF:
                        self._xmodem_bad += 1
                        self._xmodem_ui(f"!! 包 {pid}: id 互补校验错, NACK", "err")
                        send(NACK)
                        continue
                    crc = (crc_hi << 8) | crc_lo
                    calc = self._crc16_xmodem(payload)
                    if crc != calc:
                        self._xmodem_bad += 1
                        self._xmodem_ui(
                            f"!! 包 {pid}: CRC 错 (收 {crc:04X} 算 {calc:04X}), NACK", "err")
                        send(NACK)
                        continue

                    # 序号处理: 首包以收到的 id 为基准; 之后只接受"下一个期望 id",
                    # 重复则只 ACK 不写。回绕规则必须与发送方 xmodem_transmitter.c:192-196
                    # 一致: 0xFF -> 0x01 (跳过 0x00), 不是模 256 到 0x00。否则 >255 包
                    # (>32KB) 的固件在第 256 包处必然 NACK 死循环到发送方 CAN 中止。
                    if self._xmodem_pkts == 0:
                        # 发送方首包 id 恒为 1; 若因噪声丢首包而从重发包开始, pid 仍会是 1。
                        # 若收到 pid!=1 的首包(异常), 记 warn 但仍以其为基准, 避免整体失败。
                        if pid != 1:
                            self._xmodem_ui(f"!! 首包 id={pid} (期望 1), 仍以其为基准", "warn")
                        self._xmodem_last_id = pid
                        is_dup = False
                    elif pid == self._xmodem_last_id:
                        is_dup = True
                    else:
                        expect = 0x01 if self._xmodem_last_id == 0xFF else self._xmodem_last_id + 1
                        if pid == expect:
                            self._xmodem_last_id = pid
                            is_dup = False
                        else:
                            self._xmodem_bad += 1
                            self._xmodem_ui(
                                f"!! 包 {pid}: 序号跳变 (期望 {expect}), NACK", "err")
                            send(NACK)
                            continue

                    if not is_dup:
                        # 末包不足 128 字节时, 发方用 0x1A 填充补齐 (XMODEM 标准行为)。
                        # 按固件实际大小截断写入, 避免把填充字节写盘导致文件比原始
                        # 固件多出尾部填充 (实测末包会多 0x1A 0x1A)。fw_size 未知(=0)
                        # 时退化为全量写。
                        if self._xmodem_fw_size > 0:
                            remain = self._xmodem_fw_size - self._xmodem_bytes
                            if remain <= 0:
                                send(ACK)
                                continue
                            payload = payload[:remain]
                        fout.write(payload)
                        self._xmodem_bytes += len(payload)
                        self._xmodem_pkts += 1
                        # 进度里程碑: 只投百分比变化的条目 (最多 ~101 条/次升级)。
                        # 状态栏/进度条的实时刷新由主线程 _xmodem_tick 轮询计数器,
                        # 不占消息队列, 大固件不会把 UI 线程拖卡。
                        tot = self._xmodem_total_pkts
                        if tot > 0:
                            pct = min(100, self._xmodem_pkts * 100 // tot)
                            if pct != last_pct:
                                last_pct = pct
                                self._xmodem_ui(
                                    f"STAT:接收中 {self._xmodem_pkts}/{tot} 包 "
                                    f"({pct}%) / {self._xmodem_bytes} 字节")
                        else:
                            self._xmodem_ui(
                                f"STAT:接收中 {self._xmodem_pkts} 包 / {self._xmodem_bytes} 字节")
                    send(ACK)

            # 取消或异常退出
            if not eot_acked:
                fout.close()
                done(False)
        except Exception as e:
            try:
                fout.close()
            except Exception:
                pass
            self._xmodem_ui(f"!! 接收异常: {e}", "err")
            done(False)

    @staticmethod
    def _crc16_xmodem(data):
        """XMODEM-CRC16: 多项式 0x1021, 初值 0x0000, 无翻转/无异或输出 (高字节先发)。
        对齐 xmodem.c xmodem_calculate_crc。查表实现: 每字节 1 次查表+异或, 取代逐位 8 次循环。"""
        crc = 0
        tbl = _CRC16_XMODEM_TABLE
        for b in data:
            crc = ((crc << 8) & 0xFFFF) ^ tbl[(crc >> 8) ^ b]
        return crc

    def _build_factory_page(self, parent):
        parent.configure(bg=BG_COLOR)
        parent.grid_rowconfigure(1, weight=1)
        parent.grid_columnconfigure(0, weight=0, minsize=360)
        parent.grid_columnconfigure(1, weight=1)

        def card(par):
            return tk.Frame(par, bg=PANEL_BG, highlightthickness=1,
                            highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)

        # ── 顶部卡片: 标题 + WiFi 配置 + 启动 + 总判定徽章 ──
        header = card(parent)
        header.grid(row=0, column=0, columnspan=2, sticky="ew", padx=12, pady=(12, 6))
        header.grid_columnconfigure(3, weight=1)   # 中间留白, 把判定徽章推到最右

        tk.Label(header, text="产测", bg=PANEL_BG, fg=FG_COLOR, font=("", 15, "bold")
                 ).grid(row=0, column=0, rowspan=2, sticky="w", padx=(16, 22), pady=14)

        wifi = tk.Frame(header, bg=PANEL_BG)
        wifi.grid(row=0, column=1, rowspan=2, sticky="w", pady=12)
        tk.Label(wifi, text="WiFi名", bg=PANEL_BG, fg=MUTED_FG, font=("", 10)
                 ).grid(row=0, column=0, sticky="e", padx=(0, 8), pady=3)
        tk.Entry(wifi, textvariable=self.ft_ssid_var, width=22, bg=ENTRY_BG, fg=FG_COLOR,
                 insertbackground=FG_COLOR, relief=tk.FLAT, highlightthickness=1,
                 highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS, font=("", 11)
                 ).grid(row=0, column=1, sticky="w", ipady=3)
        tk.Label(wifi, text="密码", bg=PANEL_BG, fg=MUTED_FG, font=("", 10)
                 ).grid(row=1, column=0, sticky="e", padx=(0, 8), pady=3)
        tk.Entry(wifi, textvariable=self.ft_pwd_var, width=22, bg=ENTRY_BG, fg=FG_COLOR,
                 insertbackground=FG_COLOR, relief=tk.FLAT, highlightthickness=1,
                 highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS, font=("", 11)
                 ).grid(row=1, column=1, sticky="w", ipady=3)

        self._ft_start_btn = tk.Button(header, text="启动产测", command=self._factory_start,
                                       bg=SEND_BG, fg="white", activebackground=SEND_ACTIVE,
                                       activeforeground="white", relief=tk.FLAT, bd=0,
                                       highlightthickness=0, cursor="hand2",
                                       font=("", 13, "bold"), width=10)
        self._hover_button(self._ft_start_btn, SEND_BG, SEND_ACTIVE)
        self._ft_start_btn.grid(row=0, column=2, rowspan=2, padx=24, ipady=10)

        badge = tk.Frame(header, bg=BG_COLOR, highlightthickness=2, highlightbackground=ENTRY_BORDER)
        badge.grid(row=0, column=4, rowspan=2, sticky="e", padx=(0, 16), pady=12)
        self._ft_verdict = tk.Label(badge, text="未测试", bg=BG_COLOR, fg=MUTED_FG,
                                    font=("", 22, "bold"), width=8, pady=10)
        self._ft_verdict.pack(padx=4)

        # ── 左列卡片: 步骤 + 人工判定 ──
        left = card(parent)
        left.grid(row=1, column=0, sticky="nsew", padx=(12, 6), pady=6)
        tk.Label(left, text="产测步骤", bg=PANEL_BG, fg=FG_COLOR, font=("", 12, "bold")
                 ).pack(anchor="w", padx=16, pady=(14, 8))

        steps = tk.Frame(left, bg=PANEL_BG)
        steps.pack(fill=tk.X, padx=16)
        steps.grid_columnconfigure(2, weight=1)
        self._ft_step_lbls = {}
        self._ft_step_dots = {}
        step_defs = [("version", "① 固件版本"), ("enter", "② 进入产测"),
                     ("wifi_send", "③ 下发 WiFi"), ("wifi_conn", "④ WiFi 连接"),
                     ("loop", "⑤ 回环 (MIC+SPK)")]
        for i, (key, name) in enumerate(step_defs):
            dot = tk.Label(steps, text="●", bg=PANEL_BG, fg=MUTED_FG, font=("", 11))
            dot.grid(row=i, column=0, sticky="w", pady=5)
            tk.Label(steps, text=name, bg=PANEL_BG, fg=FG_COLOR, anchor="w", font=("", 11)
                     ).grid(row=i, column=1, sticky="w", padx=(8, 16))
            lbl = tk.Label(steps, text="—", bg=PANEL_BG, fg=MUTED_FG, anchor="w", font=("", 11))
            lbl.grid(row=i, column=2, sticky="w")
            self._ft_step_lbls[key] = lbl
            self._ft_step_dots[key] = dot

        tk.Frame(left, bg=ENTRY_BORDER, height=1).pack(fill=tk.X, padx=16, pady=(14, 10))

        tk.Label(left, text="人工判定", bg=PANEL_BG, fg=FG_COLOR, font=("", 12, "bold")
                 ).pack(anchor="w", padx=16)
        self._ft_manual_hint = tk.Label(left, text="(回环步骤时启用)", bg=PANEL_BG,
                                        fg=MUTED_FG, font=("", 10), wraplength=320, justify="left")
        self._ft_manual_hint.pack(anchor="w", padx=16, pady=(4, 10))
        mbtns = tk.Frame(left, bg=PANEL_BG)
        mbtns.pack(anchor="w", padx=16, pady=(0, 16))
        self._ft_ok_btn = tk.Button(mbtns, text="✓ 正常", command=lambda: self._factory_manual(True),
                                    width=11, bg=SEND_BG, fg="white", relief=tk.FLAT, bd=0,
                                    activebackground=SEND_ACTIVE, activeforeground="white",
                                    cursor="hand2", font=("", 11, "bold"), state=tk.DISABLED)
        self._hover_button(self._ft_ok_btn, SEND_BG, SEND_ACTIVE)
        self._ft_ok_btn.pack(side=tk.LEFT, padx=(0, 10), ipady=6)
        self._ft_ng_btn = tk.Button(mbtns, text="✗ 异常", command=lambda: self._factory_manual(False),
                                    width=11, bg=LEVEL_COLOR["E"], fg="white", relief=tk.FLAT, bd=0,
                                    activebackground="#c94040", activeforeground="white",
                                    cursor="hand2", font=("", 11, "bold"), state=tk.DISABLED)
        self._hover_button(self._ft_ng_btn, LEVEL_COLOR["E"], "#c94040")
        self._ft_ng_btn.pack(side=tk.LEFT, ipady=6)

        # ── 维护: 独立的恢复出厂设置 (随时手动触发, 发完即走不等重启) ──
        tk.Frame(left, bg=ENTRY_BORDER, height=1).pack(fill=tk.X, padx=16, pady=(4, 10))
        tk.Label(left, text="维护", bg=PANEL_BG, fg=FG_COLOR, font=("", 12, "bold")
                 ).pack(anchor="w", padx=16)
        self._ft_reset_btn = tk.Button(left, text="恢复出厂设置", command=self._factory_reset_now,
                                       bg=LOOP_BG, fg="white", relief=tk.FLAT, bd=0,
                                       activebackground=LOOP_ACTIVE, activeforeground="white",
                                       cursor="hand2", font=("", 11, "bold"))
        self._hover_button(self._ft_reset_btn, LOOP_BG, LOOP_ACTIVE)
        self._ft_reset_btn.pack(anchor="w", padx=16, pady=(6, 16), ipady=6, ipadx=18)

        # ── 右列卡片: 进度日志 ──
        right = card(parent)
        right.grid(row=1, column=1, sticky="nsew", padx=(6, 12), pady=6)
        tk.Label(right, text="产测进度", bg=PANEL_BG, fg=FG_COLOR, font=("", 12, "bold")
                 ).pack(anchor="w", padx=16, pady=(14, 8))
        logwrap = tk.Frame(right, bg=PANEL_BG)
        logwrap.pack(fill=tk.BOTH, expand=True, padx=16, pady=(0, 16))
        self._ft_log = tk.Text(logwrap, bg=BG_COLOR, fg=FG_COLOR, relief=tk.FLAT,
                               font=("Consolas", 10), state=tk.DISABLED, wrap=tk.WORD,
                               highlightthickness=1, highlightbackground=ENTRY_BORDER,
                               highlightcolor=ENTRY_BORDER_FOCUS,
                               padx=8, pady=6, spacing1=1, spacing3=1,
                               selectbackground=SEL_BG, selectforeground=FG_COLOR)
        self._ft_log.pack(fill=tk.BOTH, expand=True)

    def _factory_manual(self, result):
        """SPK/MIC 人工判定按钮回调 (主线程): 唤醒等待中的 worker。"""
        self._factory_manual_result = result
        self._factory_manual_evt.set()

    # ---- 主线程: 消费 worker 投递的 UI 更新 ----
    def _on_factory_ui(self, item):
        kind = item[0]
        if kind == "step":
            _, key, state, text = item
            color = {"run": "#ffc06e", "ok": "#8ae68a",
                     "ng": "#ff8585", "idle": "#888888"}.get(state, "#888888")
            lbl = self._ft_step_lbls.get(key)
            if lbl:
                lbl.config(text=text, fg=color)
            dot = self._ft_step_dots.get(key)
            if dot:
                dot.config(fg=color)
        elif kind == "verdict":
            m = {"testing": ("测试中…", "#ffc06e"), "PASS": ("PASS", "#8ae68a"),
                 "FAIL": ("FAIL", "#ff8585"), "idle": ("未测试", "#888888")}
            t, c = m.get(item[1], ("?", "#888888"))
            self._ft_verdict.config(text=t, fg=c)
        elif kind == "log":
            ts = _now_hms()
            self._ft_log.configure(state=tk.NORMAL)
            self._ft_log.insert(tk.END, f"[{ts}] {item[1]}\n")
            self._ft_log.see(tk.END)
            self._ft_log.configure(state=tk.DISABLED)
        elif kind == "manual":
            self._ft_manual_hint.config(text=item[1])
            self._ft_ok_btn.config(state=tk.NORMAL)
            self._ft_ng_btn.config(state=tk.NORMAL)
        elif kind == "manual_done":
            self._ft_manual_hint.config(text="")
            self._ft_ok_btn.config(state=tk.DISABLED)
            self._ft_ng_btn.config(state=tk.DISABLED)
        elif kind == "finish":
            self._factory_running = False
            self._ft_start_btn.config(text="启动产测", state=tk.NORMAL,
                                      bg=SEND_BG, activebackground=SEND_ACTIVE)

    def _factory_ui(self, item):
        """worker 线程 -> 主线程: 所有 UI 更新经队列, worker 不碰 tk 控件。"""
        self.q.put(("FACTORY", item))

    # ---- 启动 / 停止 (主线程) ----
    def _factory_start(self):
        if self._factory_running:      # 运行中再点 = 请求停止
            self._factory_cancel.set()
            self._emit_monitor("=== 请求停止产测 ===")
            return
        ssid = self.ft_ssid_var.get().strip()
        pwd = self.ft_pwd_var.get()
        if not ssid or not pwd:
            messagebox.showerror("产测", "请先填写 WiFi 名和密码")
            return
        if len(ssid.encode("utf-8")) > FT_SSID_MAX:
            messagebox.showerror("产测", f"WiFi 名超长 (UTF-8 最多 {FT_SSID_MAX} 字节)")
            return
        if len(pwd.encode("utf-8")) > FT_PWD_MAX:
            messagebox.showerror("产测", f"WiFi 密码超长 (最多 {FT_PWD_MAX} 字节)")
            return
        if self._tool_running or self._lota_running:
            messagebox.showwarning("产测", "有编译/烧录/US673 升级任务在运行, 请稍候")
            return
        if not (self.ser and self.connected):
            messagebox.showwarning("产测", "串口未连接, 请先在调试界面连接设备")
            return
        if self.loop_flag.is_set():        # 停掉循环发送, 独占串口
            self.loop_flag.clear()
            self.loop_btn.config(text="循环发送")
        self._save_factory_cfg()
        # 重置 UI (主线程内直接操作)
        for lbl in self._ft_step_lbls.values():
            lbl.config(text="—", fg="#888888")
        for dot in self._ft_step_dots.values():
            dot.config(fg="#666666")
        self._ft_verdict.config(text="测试中…", fg="#ffc06e")
        self._ft_log.configure(state=tk.NORMAL)
        self._ft_log.delete("1.0", tk.END)
        self._ft_log.configure(state=tk.DISABLED)
        self._ft_ok_btn.config(state=tk.DISABLED)
        self._ft_ng_btn.config(state=tk.DISABLED)
        self._ft_manual_hint.config(text="")
        self._factory_running = True
        self._factory_cancel.clear()
        self._ft_start_btn.config(text="停止产测", bg=LOOP_BG, activebackground=LOOP_ACTIVE)
        threading.Thread(target=self._factory_worker, args=(ssid, pwd), daemon=True).start()

    # ---- worker 辅助 ----
    @staticmethod
    def _factory_wifi_payload(ssid, pwd):
        """0F02 payload: [ssid_len][ssid utf-8][pwd_len][pwd utf-8]。"""
        s = ssid.encode("utf-8")
        p = pwd.encode("utf-8")
        return bytes([len(s)]) + s + bytes([len(p)]) + p

    @staticmethod
    def _parse_version(s):
        """'2.1.1' / 'V2.1.1-dirty' -> (2,1,1); 解析不出三段版本号返回 None。"""
        if not s:
            return None
        m = re.search(r"(\d+)\.(\d+)\.(\d+)", s)
        return tuple(int(g) for g in m.groups()) if m else None

    def _factory_send_at(self, aid, payload=b""):
        try:
            self.ser.write(self._lota_frame(aid, payload))
            return True
        except Exception as e:
            self._factory_ui(("log", f"!! 发送失败: {e}"))
            return False

    def _factory_wait_resp(self, expect_aid, timeout):
        """从回包队列等匹配 expect_aid 的帧, 返回 payload(bytes); 超时/取消返回 None。"""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if self._factory_cancel.is_set():
                return None
            try:
                aid, payload = self._factory_resp_queue.get(timeout=0.1)
            except queue.Empty:
                continue
            if aid == expect_aid:
                return payload
            # 非期望回包(其它命令/乱序): 忽略, 继续等
        return None

    def _factory_query(self, req_aid, timeout, payload=b""):
        """drain 陈旧回帧 -> 发命令 -> 等对应 rsp。发送失败或超时返回 None。
        每次查询前清空队列, 避免同 aid 命令(如音频 0F06 播/停)串用上一条的回帧。"""
        while not self._factory_resp_queue.empty():
            try:
                self._factory_resp_queue.get_nowait()
            except queue.Empty:
                break
        if not self._factory_send_at(req_aid, payload):
            return None
        return self._factory_wait_resp(req_aid | FT_RSP_BIT, timeout)

    def _factory_wait_manual(self, hint, timeout=FT_MANUAL_TIMEOUT):
        """启用人工判定按钮并阻塞等待; 返回 True/False, 超时或取消返回 None。"""
        self._factory_manual_evt.clear()
        self._factory_manual_result = None
        self._factory_ui(("manual", hint))
        end = time.monotonic() + timeout
        result = None
        while time.monotonic() < end:
            if self._factory_cancel.is_set():
                break
            if self._factory_manual_evt.wait(0.1):
                result = self._factory_manual_result
                break
        self._factory_ui(("manual_done",))
        return result

    def _factory_sleep(self, sec):
        """可被取消打断的 sleep。"""
        end = time.monotonic() + sec
        while time.monotonic() < end:
            if self._factory_cancel.is_set():
                return
            time.sleep(0.05)

    def _factory_reset_now(self):
        """独立按钮 (主线程): 手动发一次恢复出厂 (0x0203)。无回包、触发重启,
        发完即走——不等重启回连 (等重启太慢)。设备会自行重启, reader 线程按需重连。"""
        if not (self.ser and self.connected):
            messagebox.showwarning("恢复出厂", "串口未连接, 请先在调试界面连接设备")
            return
        if self._factory_running:
            messagebox.showwarning("恢复出厂", "产测进行中, 请先停止产测再操作")
            return
        if not messagebox.askyesno("恢复出厂设置",
                                   "将向设备下发恢复出厂 (0x0203), 设备会立即重启并清除配置。\n确认执行?"):
            return
        try:
            self.ser.write(self._lota_frame(FT_FACTORY_RESET))
            self._emit_monitor("=== 已下发恢复出厂设置 (0203), 设备将重启 ===")
        except Exception as e:
            messagebox.showerror("恢复出厂", f"发送失败: {e}")

    def _factory_finish(self, results):
        passed = results["wifi"] and results["loop"]
        self._factory_ui(("verdict", "PASS" if passed else "FAIL"))
        self._factory_ui(("log", f"=== 产测结束: {'PASS' if passed else 'FAIL'}"
                                 f"  (wifi={results['wifi']} loop={results['loop']}) ==="))
        self._factory_ui(("finish", passed))

    # ---- 产测流程状态机 (worker 线程) ----
    def _factory_worker(self, ssid, pwd):
        F = self._factory_ui
        results = {"wifi": False, "loop": False}
        try:
            # ① 读固件版本 + 版本门槛 (低于 FT_MIN_VERSION 不支持, 直接终止)
            F(("step", "version", "run", "查询中…"))
            F(("log", "→ 0F03 读固件版本"))
            r = self._factory_query(FT_READ_VERSION, FT_RESP_TIMEOUT)
            ver = r.decode("utf-8", "replace").strip() if r is not None else ""
            v = self._parse_version(ver)
            if v is None:
                F(("step", "version", "ng", "无响应/无法解析"))
                F(("log", f"✗ 未读到有效版本 (需 ≥{FT_MIN_VERSION_STR}), 终止"))
                return
            if v < FT_MIN_VERSION:
                F(("step", "version", "ng", f"{ver} 不支持"))
                F(("log", f"✗ 固件 {ver} 低于 {FT_MIN_VERSION_STR}, 不支持, 终止"))
                return
            F(("step", "version", "ok", ver))
            F(("log", f"固件版本: {ver}  (≥{FT_MIN_VERSION_STR} OK)"))
            if self._factory_cancel.is_set():
                return

            # ② 进入产测
            F(("step", "enter", "run", "发送中…"))
            F(("log", "→ 0F01 进入产测"))
            r = self._factory_query(FT_ENTER, FT_RESP_TIMEOUT)
            if r is None or len(r) < 1 or r[0] != 0:
                F(("step", "enter", "ng", "无响应/失败"))
                F(("log", "✗ 进入产测失败, 终止"))
                return
            F(("step", "enter", "ok", "OK"))
            if self._factory_cancel.is_set():
                return

            # ③ 下发 WiFi
            F(("step", "wifi_send", "run", "发送中…"))
            F(("log", f"→ 0F02 下发 WiFi  ssid={ssid}"))
            r = self._factory_query(FT_WRITE_WIFI, FT_RESP_TIMEOUT,
                                    self._factory_wifi_payload(ssid, pwd))
            if r is None or len(r) < 1 or r[0] != 0:
                F(("step", "wifi_send", "ng", "参数错/无响应"))
                F(("log", "✗ 下发 WiFi 失败, 终止"))
                return
            F(("step", "wifi_send", "ok", "OK"))

            # ④ 轮询 WiFi 连接状态 (由设备验证密码是否正确)
            F(("step", "wifi_conn", "run", "连接中…"))
            F(("log", f"→ 0F04 轮询 WiFi 状态 (最长 {int(FT_WIFI_TIMEOUT)}s)"))
            end = time.monotonic() + FT_WIFI_TIMEOUT
            connected = False
            while time.monotonic() < end and not self._factory_cancel.is_set():
                r = self._factory_query(FT_READ_WIFI, FT_RESP_TIMEOUT)
                st = r[0] if (r and len(r) >= 1) else None
                if st == FT_WIFI_CONNECTED:
                    connected = True
                    break
                if st == FT_WIFI_FAILED:
                    F(("log", "✗ WiFi 连接失败 (密码或 SSID 错误?)"))
                    break
                self._factory_sleep(FT_WIFI_POLL_SEC)   # 2=连接中 / 1=断开 / None: 继续轮询
            results["wifi"] = connected
            F(("step", "wifi_conn", "ok" if connected else "ng",
               "已连接" if connected else "失败/超时"))
            F(("log", "✓ WiFi 已连接" if connected else "✗ WiFi 未连接"))
            if self._factory_cancel.is_set():
                return

            # ⑤ 回环 (MIC+SPK): 直接进回环 (不再先播 1K), 人工确认
            if not self._factory_cancel.is_set():
                F(("step", "loop", "run", "回环, 请对 MIC 说话"))
                F(("log", "→ 0F06 回环, 对 MIC 说话, 听扬声器是否有回放"))
                self._factory_query(FT_AUDIO, FT_RESP_TIMEOUT, bytes([FT_AUDIO_LOOP]))
                ok = self._factory_wait_manual("对 MIC 说话是否有回放? 点 正常 / 异常")
                self._factory_send_at(FT_AUDIO, bytes([FT_AUDIO_STOP]))   # 停回环
                results["loop"] = bool(ok)
                F(("step", "loop", "ok" if ok else "ng", "正常" if ok else "异常/未确认"))
                F(("log", "✓ 回环正常" if ok else "✗ 回环异常/未确认"))
        except Exception as e:
            F(("log", f"!! 产测异常: {e}"))
        finally:
            # 兜底停播 (中途取消时设备可能仍在播)
            try:
                if self.ser and self.connected:
                    self.ser.write(self._lota_frame(FT_AUDIO, bytes([FT_AUDIO_STOP])))
            except Exception:
                pass
            self._factory_finish(results)


if __name__ == "__main__":
    SerialMonitor().mainloop()
