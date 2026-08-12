#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
JOYINSIDE 模拟器上位机

模拟 ESP32 连接 JOYINSIDE AI 对话云, 用于无真机时验证云端协议/排查掉线/调试对话。
**只连 JOYINSIDE** —— deviceId 用设备 SN (空片场景填 MAC)。

一键连接: 有 botId 直接连+自动开始会话; 没有则先 getToken 拿 botId 再连。
连上后文字框输入回车即发 (CLIENT_INPUT_TEXT_TO_SPEECH)。

依赖: pip install requests websocket-client
"""

import os
import sys
import json
import queue
import threading
import datetime
import tempfile
import time

import tkinter as tk
from tkinter import ttk, messagebox

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import config as cfg_mod
from joyinside_client import JoyinsideClient

REFRESH_MS = 50
LOG_MAX_LINES = 8000
MAX_VIEW_LINES = 6000

# 边收边播预缓冲: 收集到该字节数 (约 2.5s mp3) 才开始播放。
# 太小 -> SDL 读到文件 EOF 提前停, 重启会重复开头; 太大 -> 首字延迟升高。
TTS_START_THRESHOLD = 8192

# 已知音色表: voiceId -> 中文名 (来源: vocal.jd.com/tts-tools-fszn 正式环境音色列表,
# 2026-08 抓取)。连接时从 CFG_BOT_EVENT 自动学习补充。
TIMBRES = {
    '40566': '老年',
    '40565': '萌音女童-花花酱-fast',
    '40502': '元萝卜专用-童声',
    '40503': '青年-甜美型',
    '32010': 'F09-Merge-Happy-ZH-EN',
    '40261': '童趣机械',
    '40491': '张仲景',
    '40490': '猪小弟',
    '40489': '猪二哥',
    '40488': '猪大哥',
    '40487': '猪八戒-学而思专用',
    '40486': '唐僧',
    '40485': '孙悟空-学而思专用',
    '40484': '沙和尚',
    '40483': '哪吒-粗声-学而思专用',
    '40482': '哪吒-细声-学而思专用',
    '40481': '摩比豆-学而思专用',
    '40480': '白雪公主-学而思专用',
    '40470': '砹客慧销',
    '40469': '喜洋洋-阴暗版',
    '40468': 'F14 青年-温柔型',
    '40245': 'F25 青年-温情范',
    '31076': '天才男童-儿童音',
    '40427': '懒洋洋-0812',
    '40246': 'F45-青年-甜美女',
    '40424': '喜洋洋',
    '40422': '懒洋洋-兴奋',
    '40421': '懒洋洋-正常',
    '40420': 'xiaoting',
    '40418': '兔子警官',
    '7002': '京小朵',
    '40212': '活泼少女',
    '40210': '元气少女',
    '40309': '俏皮甜美女生',
    '31049': 'DB-joydog-happy',
    '40229': 'F06-少年-萝莉音',
    '40366': '爽朗男大',
    '40198': '清澈少年',
    '31042': 'DB-joydog-neutral',
    '30067': '精品音色-自然童声-十八',
    '40409': 'F19-少女-淘气型',
    '40407': '上影哪吒-自然版',
    '40027': '自然童声-十八',
    '40094': '萌宠音-富贵',
    '40030': '萌音女童-花花酱',
    '40033': '清脆童声-奶芙',
    '40408': '上影哪吒-情感丰沛版',
    '40252': '纯真少女-TTT',
    '40351': '可爱童声-TTT',
    '40280': '儒雅上司',
    '40283': '美声-男声',
    '40230': 'F08 少年-淘气型',
    '40001': '自然对话风格F12',
    '40318': '撒贝宁',
    '40169': '中年磁性男',
    '40186': '男童声',
    '40231': 'F14-少年-萝莉可爱型',
    '40228': '小犀',
    '40200': '男性青年',
    '40573': '原神可莉',
    '40574': '懒洋洋',
    '40575': '洛天依',
    '40576': '冰雪奇缘-娜娜',
    '40579': '王建华老师',
    '40594': '赛赛猫3',
    '40596': '哪吒修复版',
    '32052': '04-podcast-nan',
    '32053': '04-podcast-nv',
    '32075': 'F09-Merge-Happy-ZH-EN-EMO',
    '40614': '京造球球',
    '40615': '卢卡',
    '40622': '绒创音色复刻',
    '40258': '娇羞女友',
    '32086': '摩比-中英文音色',
    '40578': '傲娇女声',
    '40577': '天才儿童',
    '40665': 'F08 少年-淘气型-英文美式发音优化版',
    '40666': '奶凶男童声',
    '40664': '定制-丧气牛马',
    '40673': '床垫-女声-年轻',
    '40674': 'BABYGO',
    '32094': 'liangyucheng-rmsil',
    '40678': 'qsnd_english_teacher',
    '40680': 'saisaimao_english_teacher',
    '40691': '毛哥',
    '40682': 'xiaohaigui',
    '40683': 'xiaohuli',
    '40684': 'xiaotiane',
    '32105': 'shulan',
    '40686': 'xiaozhangyu',
    '32110': 'xiongmao',
    '32099': 'huahuajiang_prompt',
    '40693': '定制-福尔摩斯',
    '32103': '上影哪吒-自然版-英式英语',
    '32100': '球球英文',
    '32095': '爽朗男大-VC东东英语',
    '40726': 'WAlulu',
    '40730': 'hls',
    '40775': '宇树R1',
    '40779': 'TCL复刻音色2.0',
    '40795': '上美影孙悟空私',
    '40796': '上美影黑猫警长私',
    '40801': 'TCL复刻音色3.0',
    '40807': 'TCL复刻音色4.0',
    '40808': 'zdeer女声',
    '40809': 'zdeer男声',
    '32102': '32102',
    '32097': 'F08-少年-淘气型',
    '32116': '京造娃娃-录制',
    '40810': '西高地小狗',
    '32104': 'xiaoxi_prompt',
    '40815': '云朵兔测试',
    '40819': '贝乐虎-原声',
}

# 情绪 (官方 TTS 工具 emo 参数): 0=中立 1=高兴 2=恐惧 3=悲伤 4=愤怒 5=厌恶 6=惊讶
EMOTIONS = {"0": "中立", "1": "高兴", "2": "恐惧", "3": "悲伤",
            "4": "愤怒", "5": "厌恶", "6": "惊讶"}
PITCH_RANGE = [str(i) for i in range(-5, 6)]


def _voice_label(voice_id, voice_name):
    """"小犀 (40228)" 格式。"""
    if voice_name:
        return "%s (%s)" % (voice_name, voice_id)
    return voice_id


class TtsPlayer:
    """流式 TTS mp3 收集 + PC 喇叭播放 (pygame)。无 pygame 时静默降级。"""

    def __init__(self):
        self._pygame = None
        self._enabled = False
        self._error = ""
        self._buf = bytearray()
        self._tmp = None
        self._started = False          # 本轮是否已开始播放 (防 EOF 重启重复)
        self._tts_played = False       # 本轮 TTS 是否触发过播放 (书播放被顶替的判别)
        try:
            import pygame
            pygame.mixer.init()
            self._pygame = pygame
            self._enabled = True
        except Exception as e:
            self._error = str(e)

    def begin(self):
        """新一轮 TTS 开始: 清空收集缓冲与临时文件。
        若旧文件被播放器占用 (Windows), 换新文件名, 绝不复用旧内容。
        注意: 不主动 stop() 播放 —— 有声书在播时发文字不能停书
        (暂停由云端 AUDIO_BOOK_STOP 控制); TTS 在播时由新 TTS 帧 load 自然顶替。"""
        self._buf = bytearray()
        self._started = False
        if self._enabled:
            self._tmp = os.path.join(tempfile.gettempdir(), "joyinside_tts_tmp.mp3")
            try:
                with open(self._tmp, "wb"):
                    pass
            except OSError:
                # 旧文件句柄未释放: 换时间戳文件名, 避免旧内容混入本轮
                self._tmp = os.path.join(
                    tempfile.gettempdir(),
                    "joyinside_tts_%d.mp3" % int(time.time() * 1000))
                try:
                    with open(self._tmp, "wb"):
                        pass
                except Exception:
                    pass

    def feed(self, data):
        """BINARY 帧 -> 追加写本轮 mp3 文件; 缓冲达到阈值才开始播放。
        播放开始后绝不重启 (SDL 读到 EOF 提前停也不重启, 避免开头重复);
        短回复由 TTS_COMPLETE/COMPLETE 的 play() 兜底。"""
        if not self._enabled:
            return
        if self._tmp is None:
            self.begin()
        self._buf += data
        try:
            with open(self._tmp, "ab") as f:
                f.write(data)
        except Exception:
            pass
        if not self._started and len(self._buf) >= TTS_START_THRESHOLD:
            try:
                self._pygame.mixer.music.load(self._tmp)
                self._pygame.mixer.music.play()
                self._started = True
                self._tts_played = True
            except Exception:
                pass

    def play(self):
        """TTS_COMPLETE/COMPLETE 兜底: 已在播则跳过; 未播过且有数据则播;
        播过但 EOF 提前停 (接收慢于播放) 不重启, 避免重复开头。"""
        if not self._enabled or self._tmp is None:
            return False
        try:
            if self._pygame.mixer.music.get_busy():
                return True
            if self._started or not self._buf:
                return False
            self._pygame.mixer.music.load(self._tmp)
            self._pygame.mixer.music.play()
            self._started = True
            self._tts_played = True
            return True
        except Exception as e:
            self._error = "play: %s" % e
            return False

    def stop(self):
        if self._enabled:
            try:
                self._pygame.mixer.music.stop()
            except Exception:
                pass

    @property
    def available(self):
        return self._enabled

    @property
    def error(self):
        return self._error

    def buffered_kb(self):
        """本轮已收集的音频大小 (KB), 用于日志诊断。"""
        return len(self._buf) // 1024

    def tts_was_playing(self):
        """本轮 TTS 是否触发过播放 (书播放被 TTS 顶替的判别)。"""
        return self._tts_played

    def reset_tts_flag(self):
        self._tts_played = False


# 凭据字段 (key, 显示名)
JOYINSIDE_FIELDS = [
    ("accessKeyID", "accessKeyID"),
    ("accessKeySecret", "accessKeySecret"),
    ("appId", "appId"),
    ("vendorId", "vendorId"),
    ("sn", "sn (设备SN/MAC)"),
    ("botId", "botId (自动填)"),
    ("deviceToken", "deviceToken (纯JOYINSIDE无来源,留空)"),
]


class CloudSimApp:
    def __init__(self, root):
        self.root = root
        root.title("JOYINSIDE 模拟器")
        root.geometry("960x740")
        root.minsize(860, 640)
        root.configure(bg="#f5f6fa")
        _here = os.path.dirname(os.path.abspath(__file__))
        _icon = os.path.join(_here, "app.ico")
        if os.path.exists(_icon):
            try:
                root.iconbitmap(_icon)
            except Exception:
                pass

        self.cfg = cfg_mod.load()
        self.event_q = queue.Queue()
        self.joy = None
        self.joy_connected = False
        self.chat_ready = False        # 收到 SERVER_VOICE_CHAT_UPDATED 才 True
        self._connecting = False        # 一键连接流程进行中 (防重入)
        self._last_conn_key = None      # 上次成功连接的凭证指纹 (AK/appId/vendorId/sn)
        self._reply_inflight = False    # 有在途 TTS 回复 (打断提示用)
        self._last_ai_text = ""         # AI 文本去重: AGENT 与 TTS_SENTENCE_START 同文只显一次
        self._book = None               # 当前有声书参数 {bookId, chapterId, url, includeTTS, started}
        self._book_pinging = False      # 播书 keepalive 循环开关
        # TTS 合成状态机
        self._synth_active = False      # 合成模式中 (BINARY 帧写入文件而非播放)
        self._synth_queue = []          # 批量队列
        self._synth_buf = bytearray()   # 当前条音频
        self._synth_seq = 0             # 当前条序号
        self._synth_completed = False   # 当前条是否已收尾 (防 TTS_COMPLETE/COMPLETE 双触发)
        self._synth_last_ts = 0.0       # 最近一帧时间 (超时兜底)
        self._last_synth_path = ""      # 试听用
        self._mp3_dir = os.path.join(cfg_mod.app_dir(), "mp3")

        self._setup_style()
        self._build_ui()
        self.player = TtsPlayer()
        if not self.player.available:
            self._log("对话", "sys",
                      "TTS 播放不可用: %s (pip install pygame 后 AI 声音可播放)" % self.player.error)
        self.root.after(REFRESH_MS, self._pump_queue)

    # =====================================================================
    # UI
    # =====================================================================
    def _setup_style(self):
        """分区配色主题: 连接区=青, 对话区=绿, 合成区=紫, 日志区=橙, 背景=浅灰。"""
        try:
            style = ttk.Style()
            style.theme_use("clam")
            # 全局字体 + 浅灰背景
            style.configure(".", font=("Microsoft YaHei UI", 9))
            style.configure("TFrame", background="#f5f6fa")
            style.configure("TLabel", background="#f5f6fa")
            style.configure("TEntry", padding=(4, 3))
            style.configure("TCombobox", padding=(4, 3))
            style.configure("TLabelframe", background="#f5f6fa", bordercolor="#d5dae3")
            style.configure("TLabelframe.Label", background="#f5f6fa",
                            font=("Microsoft YaHei UI", 9, "bold"))
            # 通用按钮
            style.configure("TButton", padding=(10, 4),
                            background="#eef1f6", foreground="#333333")
            style.map("TButton", background=[("active", "#dde3ee")])
            # ---- 连接区: 青 (teal) ----
            style.configure("Teal.TButton", background="#0f9d8e", foreground="white",
                            font=("Microsoft YaHei UI", 9, "bold"), padding=(14, 5))
            style.map("Teal.TButton",
                      background=[("active", "#0c8578"), ("disabled", "#8fd0c8")],
                      foreground=[("disabled", "#eafaf8")])
            style.configure("Con.TLabelframe", bordercolor="#7fc4bd")
            style.configure("Con.TLabelframe.Label", foreground="#0f9d8e")
            # ---- 对话区: 绿 ----
            style.configure("Green.TButton", background="#2e9e4f", foreground="white",
                            font=("Microsoft YaHei UI", 9, "bold"), padding=(14, 5))
            style.map("Green.TButton",
                      background=[("active", "#268a45"), ("disabled", "#9ccfb0")],
                      foreground=[("disabled", "#ecf7f0")])
            style.configure("Chat.TLabelframe", bordercolor="#9ccfb0")
            style.configure("Chat.TLabelframe.Label", foreground="#2e9e4f")
            # ---- 合成区: 紫 ----
            style.configure("Purple.TButton", background="#7c4dff", foreground="white",
                            font=("Microsoft YaHei UI", 9, "bold"), padding=(12, 5))
            style.map("Purple.TButton",
                      background=[("active", "#6a3ef0"), ("disabled", "#b9a4f5")],
                      foreground=[("disabled", "#f2edfe")])
            style.configure("Synth.TLabelframe", bordercolor="#b9a4f5")
            style.configure("Synth.TLabelframe.Label", foreground="#7c4dff")
            # ---- 日志区: 橙 ----
            style.configure("Log.TLabelframe", bordercolor="#f0c08a")
            style.configure("Log.TLabelframe.Label", foreground="#e67e22")
            # ---- 日志区: 橙 (Notebook 选中 tab) ----
            style.configure("TNotebook", tabmargins=(4, 4, 4, 0), background="#f5f6fa")
            style.configure("TNotebook.Tab", padding=(14, 5),
                            font=("Microsoft YaHei UI", 9), background="#e8ebf2")
            style.map("TNotebook.Tab",
                      background=[("selected", "#e67e22")],
                      foreground=[("selected", "white")])
        except Exception:
            pass

    def _build_ui(self):
        # 顶部: 凭据区 (可折叠) + 连接控制
        top = ttk.Frame(self.root)
        top.pack(side=tk.TOP, fill=tk.X, padx=6, pady=4)
        self._build_credential_area(top)

        # 中部: 文字对话框
        mid = ttk.Frame(self.root)
        mid.pack(side=tk.TOP, fill=tk.X, padx=6, pady=4)
        self._build_chat_area(mid)

        # 中部偏下: TTS 合成区
        syn = ttk.Frame(self.root)
        syn.pack(side=tk.TOP, fill=tk.X, padx=6, pady=4)
        self._build_synth_area(syn)

        # 底部: 日志区 (占大头, 橙色标签)
        log = ttk.Labelframe(self.root, text="日志", style="Log.TLabelframe")
        log.pack(side=tk.TOP, fill=tk.BOTH, expand=True, padx=6, pady=(2, 4))
        self._build_log_area(log)

        # 状态栏 (背景色表示连接状态: 绿=已连接/就绪, 黄=连接中, 红=错误)
        self.status_var = tk.StringVar(value="就绪")
        self.status_label = tk.Label(self.root, textvariable=self.status_var,
                                     relief=tk.SUNKEN, anchor=tk.W,
                                     bg="#f5f6fa", fg="#333333",
                                     font=("Microsoft YaHei UI", 9))
        self.status_label.pack(side=tk.BOTTOM, fill=tk.X)

    # ---- 凭据区 (折叠) + 连接按钮 ---------------------------------------
    def _build_credential_area(self, parent):
        # 第一行: 连接控制 (青色主题)
        ctrl = ttk.Frame(parent)
        ctrl.pack(fill=tk.X)
        self.connect_btn = ttk.Button(ctrl, text="连接", style="Teal.TButton",
                                      command=self._on_connect)
        self.connect_btn.pack(side=tk.LEFT, padx=(0, 4))
        ttk.Button(ctrl, text="断开", command=self._on_disconnect).pack(side=tk.LEFT, padx=4)
        self.joy_state_var = tk.StringVar(value="🔴")
        ttk.Label(ctrl, textvariable=self.joy_state_var, width=3,
                  font=("Microsoft YaHei UI", 12)).pack(side=tk.LEFT, padx=(6, 2))
        self.joy_token_var = tk.StringVar(value="botId: 未获取")
        ttk.Label(ctrl, textvariable=self.joy_token_var,
                  foreground="#555555").pack(side=tk.LEFT, padx=6)
        # 凭据折叠开关
        self._cred_visible = tk.BooleanVar(value=False)
        ttk.Checkbutton(ctrl, text="显示凭据", variable=self._cred_visible,
                        command=self._toggle_creds).pack(side=tk.RIGHT, padx=6)

        # 凭据面板 (默认隐藏, 青色边框)
        self.cred_frame = ttk.LabelFrame(parent, text="JOYINSIDE 凭据",
                                         style="Con.TLabelframe")
        self.joy_entries = {}
        for i, (key, label) in enumerate(JOYINSIDE_FIELDS):
            ttk.Label(self.cred_frame, text=label, width=28, anchor=tk.W).grid(
                row=i, column=0, sticky=tk.W, padx=4, pady=2)
            e = ttk.Entry(self.cred_frame, width=56)
            e.insert(0, str(self.cfg["joyinside"].get(key, "")))
            e.grid(row=i, column=1, sticky=tk.W, padx=4, pady=2)
            self.joy_entries[key] = e
        btns = ttk.Frame(self.cred_frame)
        btns.grid(row=len(JOYINSIDE_FIELDS), column=0, columnspan=2, pady=4)
        ttk.Button(btns, text="保存凭据", command=self._save_creds).pack(side=tk.LEFT)
        ttk.Button(btns, text="重新加载", command=self._reload_creds).pack(side=tk.LEFT, padx=4)
        ttk.Button(btns, text="清除 botId", command=self._clear_botid).pack(side=tk.LEFT, padx=4)
        ttk.Label(btns, text="换产品时需清除旧 botId 重新获取",
                  foreground="#999999").pack(side=tk.LEFT, padx=8)

    def _toggle_creds(self):
        if self._cred_visible.get():
            self.cred_frame.pack(fill=tk.X, padx=4, pady=4)
        else:
            self.cred_frame.pack_forget()

    def _collect_creds(self):
        for key, _ in JOYINSIDE_FIELDS:
            self.cfg["joyinside"][key] = self.joy_entries[key].get().strip()

    def _save_creds(self):
        self._collect_creds()
        try:
            cfg_mod.save(self.cfg)
            self._set_status("凭据已保存")
        except Exception as e:
            messagebox.showerror("保存失败", str(e))

    def _reload_creds(self):
        self.cfg = cfg_mod.load()
        for key, _ in JOYINSIDE_FIELDS:
            self._set_entry(self.joy_entries[key], self.cfg["joyinside"].get(key, ""))
        self._set_status("凭据已重新加载")

    def _clear_botid(self):
        """手动清除 botId: 换产品凭证后旧 botId 失效, 需重新获取。"""
        self.cfg["joyinside"]["botId"] = ""
        self._set_entry(self.joy_entries["botId"], "")
        self.joy_token_var.set("botId: 未获取")
        try:
            cfg_mod.save(self.cfg)
        except Exception:
            pass
        self._set_status("botId 已清除, 下次连接自动重新获取")

    @staticmethod
    def _set_entry(widget, value):
        widget.delete(0, tk.END)
        widget.insert(0, value)

    # ---- 文字对话框 ------------------------------------------------------
    def _build_chat_area(self, parent):
        # 绿色主题: 对话区
        f = ttk.LabelFrame(parent, text="💬 文字对话 (回车发送, Shift+回车换行)",
                           style="Chat.TLabelframe")
        f.pack(fill=tk.X)
        row = ttk.Frame(f)
        row.pack(fill=tk.X, padx=6, pady=6)
        self.text_input = tk.Text(row, height=3, wrap=tk.WORD,
                                  font=("Microsoft YaHei UI", 10),
                                  relief=tk.FLAT, bd=1, highlightthickness=1,
                                  highlightbackground="#d5dae3", highlightcolor="#9ccfb0")
        self.text_input.pack(side=tk.LEFT, fill=tk.X, expand=True)
        # 回车发送 (Shift+回车换行)
        self.text_input.bind("<Return>", self._on_text_return)
        self.text_input.bind("<Shift-Return>", lambda e: None)
        btn_col = ttk.Frame(f)
        btn_col.pack(side=tk.LEFT, padx=(6, 6), pady=6)
        ttk.Button(btn_col, text="发送", style="Green.TButton",
                   command=self._on_send_text).pack(pady=(0, 6))
        ttk.Button(btn_col, text="打断", command=self._on_interrupt).pack()

    def _on_text_return(self, event):
        # 回车发送, Shift+回车走默认换行
        if event.state & 0x1:  # Shift
            return None
        self._on_send_text()
        return "break"  # 阻止默认换行

    # ---- TTS 合成区 (请求音频合成) ---------------------------------------
    def _build_synth_area(self, parent):
        # 紫色主题: TTS 合成区
        f = ttk.LabelFrame(parent, text="🎙 TTS 合成 (结果保存到 mp3/ 目录)",
                           style="Synth.TLabelframe")
        f.pack(fill=tk.X)
        self.synth_text = tk.Text(f, height=3, wrap=tk.WORD,
                                  font=("Microsoft YaHei UI", 10),
                                  relief=tk.FLAT, bd=1, highlightthickness=1,
                                  highlightbackground="#d5dae3", highlightcolor="#b9a4f5")
        self.synth_text.pack(fill=tk.X, padx=6, pady=(6, 2))
        ttk.Label(f, text="批量合成: 每行一条文本, 逐条合成保存",
                  foreground="#888888").pack(anchor=tk.W, padx=6)
        p = ttk.Frame(f)
        p.pack(fill=tk.X, padx=6, pady=2)
        # 行 0: 音色下拉 (中文名) / 音量 / 语速 / 采样率
        ttk.Label(p, text="音色").grid(row=0, column=0, padx=(0, 2), sticky=tk.W)
        self.synth_voice_var = tk.StringVar()
        self.synth_voice_cb = ttk.Combobox(p, textvariable=self.synth_voice_var, width=14)
        self.synth_voice_cb["values"] = tuple("%s (%s)" % (n, i) for i, n in TIMBRES.items())
        self.synth_voice_cb.set("小犀 (40228)" if "40228" in TIMBRES else "")
        self.synth_voice_cb.grid(row=0, column=1, padx=(0, 10), sticky=tk.W)
        ttk.Label(p, text="音量0.5-10").grid(row=0, column=2, padx=(0, 2), sticky=tk.W)
        self.synth_vol_entry = ttk.Entry(p, width=8)
        self.synth_vol_entry.insert(0, "5")
        self.synth_vol_entry.grid(row=0, column=3, padx=(0, 10), sticky=tk.W)
        ttk.Label(p, text="语速0.8-1.2").grid(row=0, column=4, padx=(0, 2), sticky=tk.W)
        self.synth_speed_entry = ttk.Entry(p, width=8)
        self.synth_speed_entry.insert(0, "1.0")
        self.synth_speed_entry.grid(row=0, column=5, padx=(0, 10), sticky=tk.W)
        ttk.Label(p, text="采样率").grid(row=0, column=6, padx=(0, 2))
        self.synth_sr_var = tk.StringVar(value="16000")
        ttk.Combobox(p, textvariable=self.synth_sr_var,
                     values=("8000", "16000", "24000", "32000"),
                     width=7).grid(row=0, column=7)
        # 行 1: 音调 (-5~5) / 情绪 (0-6)
        ttk.Label(p, text="音调-5~5").grid(row=1, column=0, padx=(0, 2), sticky=tk.W, pady=(4, 0))
        self.synth_pitch_var = tk.StringVar(value="0")
        ttk.Combobox(p, textvariable=self.synth_pitch_var, values=tuple(PITCH_RANGE),
                     width=8).grid(row=1, column=1, padx=(0, 10), sticky=tk.W, pady=(4, 0))
        ttk.Label(p, text="情绪").grid(row=1, column=2, padx=(0, 2), sticky=tk.W, pady=(4, 0))
        self.synth_emo_var = tk.StringVar(value="0")
        ttk.Combobox(p, textvariable=self.synth_emo_var,
                     values=tuple("%s (%s)" % (n, i) for i, n in EMOTIONS.items()),
                     width=12).grid(row=1, column=3, padx=(0, 10), sticky=tk.W, pady=(4, 0))
        ttk.Label(p, text="(音调/情绪为官方引擎参数, WS 协议未公开, 可能不生效)",
                  foreground="#999").grid(row=1, column=4, columnspan=4, sticky=tk.W, pady=(4, 0))
        btns = ttk.Frame(f)
        btns.pack(fill=tk.X, padx=6, pady=(2, 6))
        ttk.Button(btns, text="合成", style="Purple.TButton",
                   command=lambda: self._on_synth(False)).pack(side=tk.LEFT)
        ttk.Button(btns, text="批量合成", style="Purple.TButton",
                   command=lambda: self._on_synth(True)).pack(side=tk.LEFT, padx=6)
        ttk.Button(btns, text="试听", command=self._on_synth_preview).pack(side=tk.LEFT)
        self.synth_status_var = tk.StringVar(value="")
        ttk.Label(btns, textvariable=self.synth_status_var,
                  foreground="#7c4dff").pack(side=tk.LEFT, padx=8)

    def _synth_read_params(self):
        import re as _re
        # 音色: 从 "小犀 (40228)" 提取 ID; 纯数字则直接使用
        voice_val = self.synth_voice_var.get().strip()
        m = _re.search(r"\((\d+)\)", voice_val)
        voice_id = m.group(1) if m else voice_val or "40228"
        # 情绪: 从 "高兴 (1)" 提取数字
        emo_val = self.synth_emo_var.get().strip()
        m2 = _re.search(r"\((\d)\)", emo_val)
        emotion = m2.group(1) if m2 else (emo_val if emo_val.isdigit() else "0")
        return {
            "voice_id": voice_id,
            "volume": self.synth_vol_entry.get().strip() or "5",
            "pitch": self.synth_pitch_var.get().strip() or "0",
            "speed": self.synth_speed_entry.get().strip() or "1.0",
            "emotion": emotion,
            "sample_rate": self.synth_sr_var.get(),
        }

    def _on_synth(self, batch):
        if self._synth_active:
            messagebox.showinfo("提示", "合成进行中, 请等待完成")
            return
        if not self._require_connected():
            return
        text = self.synth_text.get("1.0", tk.END).strip()
        if not text:
            messagebox.showinfo("提示", "请输入要合成的文本")
            return
        if batch:
            lines = [l.strip() for l in text.splitlines() if l.strip()]
            if not lines:
                messagebox.showinfo("提示", "批量合成: 每行一条文本")
                return
            self._synth_queue = list(lines)
            self._log("对话", "sys", "批量合成 %d 条 ..." % len(lines))
        else:
            self._synth_queue = [text.replace("\n", "，")]
        self._synth_seq = 0
        self._synth_next()

    def _synth_next(self):
        if not self._synth_queue:
            self._synth_active = False
            self.synth_status_var.set("完成")
            self._log("对话", "sys", "合成完成, 文件目录: %s" % self._mp3_dir)
            return
        text = self._synth_queue.pop(0)
        self._synth_seq += 1
        self._synth_active = True
        self._synth_completed = False
        self._synth_buf = bytearray()
        self._synth_last_ts = time.time()
        p = self._synth_read_params()
        # 1) 更新会话配置: 音色/音量/语速/采样率 (文档: 更新语音对话配置)
        self.joy.update_voice_config(sample_rate=p["sample_rate"],
                                     voice_speed=p["speed"],
                                     voice_volume=p["volume"],
                                     voice_id=p["voice_id"])
        # 2) 请求音频合成 (pitch/emotion 为扩展字段, 服务端可能忽略)
        self.joy.send_tts_synthesis(text, pitch=p["pitch"] or None,
                                    emotion=p["emotion"] or None)
        self._log("对话", "sys", "合成[%d]: %s" % (self._synth_seq, text[:24]))
        self.synth_status_var.set("合成中 %d: %s ..." % (self._synth_seq, text[:18]))

    def _synth_finish_current(self):
        """当前条收尾: 保存 mp3 -> 下一条。TTS_COMPLETE/COMPLETE/超时都会调,
        _synth_completed 防重复。"""
        if not self._synth_active or self._synth_completed:
            return
        self._synth_completed = True
        if not self._synth_buf:
            self._log("对话", "sys", "合成[%d] 无音频返回 (检查参数/服务端)" % self._synth_seq)
            self._synth_next()
            return
        try:
            os.makedirs(self._mp3_dir, exist_ok=True)
        except Exception:
            pass
        name = "tts_%s_%03d.mp3" % (datetime.datetime.now().strftime("%Y%m%d_%H%M%S"), self._synth_seq)
        path = os.path.join(self._mp3_dir, name)
        try:
            with open(path, "wb") as f:
                f.write(bytes(self._synth_buf))
        except Exception as e:
            self._log("对话", "sys", "保存失败: %s" % e)
            self._synth_next()
            return
        self._last_synth_path = path
        self._log("对话", "sys", "合成[%d] 已保存: %s (%d KB)"
                  % (self._synth_seq, path, len(self._synth_buf) // 1024))
        self.synth_status_var.set("已保存: %s" % name)
        self._synth_next()

    def _on_synth_preview(self):
        if not self._last_synth_path or not os.path.exists(self._last_synth_path):
            messagebox.showinfo("提示", "还没有合成结果, 先点「合成」")
            return
        try:
            pg = self.player._pygame
            if not pg:
                messagebox.showinfo("提示", "pygame 不可用, 无法试听")
                return
            pg.mixer.music.load(self._last_synth_path)
            pg.mixer.music.play()
            self._log("对话", "sys", "试听: %s" % self._last_synth_path)
        except Exception as e:
            self._log("对话", "sys", "试听失败: %s" % e)

    # ---- 日志区 ----------------------------------------------------------
    def _build_log_area(self, parent):
        nb = ttk.Notebook(parent)
        nb.pack(fill=tk.BOTH, expand=True)
        self.log_tabs = {}
        for name in ("对话", "原始帧"):
            f = ttk.Frame(nb)
            nb.add(f, text=name)
            txt = tk.Text(f, wrap=tk.WORD, state=tk.DISABLED)
            sb_y = ttk.Scrollbar(f, orient=tk.VERTICAL, command=txt.yview)
            txt.configure(yscrollcommand=sb_y.set)
            txt.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
            sb_y.pack(side=tk.RIGHT, fill=tk.Y)
            self.log_tabs[name] = txt
        # 对话 Tab 用颜色区分: 我=蓝, AI=绿
        self.log_tabs["对话"].tag_config("me", foreground="#0066cc")
        self.log_tabs["对话"].tag_config("ai", foreground="#008800")
        self.log_tabs["对话"].tag_config("sys", foreground="#888888")

    # =====================================================================
    # 一键连接
    # =====================================================================
    def _on_connect(self):
        if self._connecting:
            return
        if self.joy and self.joy.connected:
            return
        self._collect_creds()
        if not self.cfg["joyinside"].get("sn"):
            messagebox.showwarning("提示", "请先填 sn (在「显示凭据」里填设备 SN/MAC)")
            return
        self._connecting = True
        self.connect_btn.config(state=tk.DISABLED)
        self._set_status("连接中 ...")

        def worker():
            try:
                joy = self._ensure_joy_client()
                # 凭证指纹: AK/appId/vendorId/sn 任一变更 -> 旧 botId 大概率失效, 清除重取
                key = (self.cfg["joyinside"].get("accessKeyID"),
                       self.cfg["joyinside"].get("appId"),
                       self.cfg["joyinside"].get("vendorId"),
                       self.cfg["joyinside"].get("sn"))
                if self._last_conn_key is not None and self._last_conn_key != key:
                    self._log("对话", "sys", "检测到凭证变更, 清除旧 botId 重新获取 ...")
                    self.cfg["joyinside"]["botId"] = ""
                    self.event_q.put({"type": "token_clear"})
                self._last_conn_key = key
                # 没 botId 先 getToken (一次点击完成: fetch_token 直接写回 cfg)
                if not self.cfg["joyinside"].get("botId"):
                    self._log("对话", "sys", "无 botId, 先获取 Token ...")
                    _, bot_id = joy.fetch_token()
                    self.cfg["joyinside"]["botId"] = bot_id
                joy.connect()
                self._set_status("WSS 连接中, 等待会话就绪 ...", "busy")
            except Exception as e:
                self.event_q.put({"type": "log", "level": "E",
                                  "msg": "连接失败: %s" % e})
                self.event_q.put({"type": "connect_done"})
        threading.Thread(target=worker, daemon=True).start()

    def _on_disconnect(self):
        if self.joy:
            self.joy.disconnect()
        self.joy = None          # 丢弃旧 client: 下次连接全新对象, 不受旧线程状态干扰
        self.chat_ready = False
        self.player.stop()
        self.connect_btn.config(state=tk.NORMAL, text="连接")
        self._set_status("已断开", "idle")

    def _ensure_joy_client(self):
        self._collect_creds()
        if self.joy is None:
            # 直接引用 cfg 的同一 dict: fetch_token 写入的 botId 必须对 GUI 立即可见
            self.joy = JoyinsideClient(self.cfg["joyinside"], self.event_q.put)
        else:
            self.joy.creds = self.cfg["joyinside"]
        return self.joy

    # =====================================================================
    # 文字对话动作
    # =====================================================================
    def _on_send_text(self):
        if not self._require_connected():
            return
        text = self.text_input.get("1.0", tk.END).strip()
        if not text:
            return
        # 对齐固件 ai_dialogue.c:139 —— 发文字前先打断在途回复
        self.joy.send_interrupt()
        # 对齐设备行为: 每次唤醒/新一轮对话都重新 CLIENT_VOICE_CHAT_UPDATE
        # (设备日志 ai_outbound: Session begin 每次唤醒出现; 服务端可能要求新轮次重新建会话)
        self.joy.session_begin()
        self.joy.send_text_chat(text)   # TEXT 对话: AI 会真正回复 (不是 TTS 朗读)
        self.text_input.delete("1.0", tk.END)
        self._reply_inflight = False
        self.player.begin()          # 新一轮 TTS 收集
        self._log("对话", "me", "[TX] 我: %s" % text)
        self._set_status("已发送, 等待 AI 回复 ...", "busy")

    def _on_interrupt(self):
        if not self._require_connected():
            return
        self.joy.send_interrupt()
        self.player.stop()           # 停掉正在播放的 TTS
        self._reply_inflight = False
        self._log("对话", "sys", "-- 已打断 --")
        self._set_status("已打断", "idle")

    def _require_connected(self):
        if not (self.joy and self.joy.connected):
            messagebox.showwarning("提示", "未连接, 请先点「连接」")
            return False
        return True

    # =====================================================================
    # 事件队列轮询
    # =====================================================================
    def _pump_queue(self):
        """事件泵: 单个事件异常不得杀死泵 (否则后续帧/状态全无反应)。"""
        try:
            while True:
                evt = self.event_q.get_nowait()
                try:
                    self._handle_event(evt)
                except Exception as e:
                    import traceback
                    traceback.print_exc()
                    self._log("原始帧", "E", "事件处理异常: %s" % e)
        except queue.Empty:
            pass
        # 合成超时兜底: 5s 无音频帧则结束本条 (服务端异常时防卡死)
        if self._synth_active and time.time() - self._synth_last_ts > 5:
            self._log("对话", "sys", "合成[%d] 超时(5s 无音频), 结束本条" % self._synth_seq)
            self._synth_finish_current()
        self.root.after(REFRESH_MS, self._pump_queue)

    def _handle_event(self, evt):
        t = evt.get("type")
        if t == "log":
            # client 日志 -> 原始帧 Tab (调试细节)
            self._log("原始帧", evt.get("level", "I"), evt.get("msg", ""))
        elif t == "state":
            self.joy_connected = evt.get("connected", False)
            self.joy_state_var.set("🟢" if self.joy_connected else "🔴")
            if self.joy_connected:
                self.connect_btn.config(state=tk.DISABLED, text="已连接")
                self._set_status("🟢 已连接 JOYINSIDE, 等待会话就绪 ...", "ok")
                self._log("对话", "sys", "JOYINSIDE 已连接")
            else:
                self.chat_ready = False
                self.connect_btn.config(state=tk.NORMAL, text="连接")
                self._set_status("已断开", "idle")
            self._log("原始帧", "I", "state: connected=%s" % self.joy_connected)
        elif t == "token_clear":
            # 凭证变更: 清 UI 里的旧 botId (cfg 已在 worker 线程清除)
            self._set_entry(self.joy_entries["botId"], "")
            self.joy_token_var.set("botId: 未获取")
            try:
                cfg_mod.save(self.cfg)
            except Exception:
                pass
        elif t == "token":
            bot_id = evt.get("botId", "")
            # 合法性校验: 真实 botId 为 32 位 hex。异常值 (如测试脚本的占位符)
            # 只显示不落盘, 避免污染 credentials.json 导致下次连不上。
            valid = isinstance(bot_id, str) and len(bot_id) == 32 and all(c in "0123456789abcdef" for c in bot_id)
            if valid:
                self.cfg["joyinside"]["botId"] = bot_id
                self._set_entry(self.joy_entries["botId"], bot_id)
                self.joy_token_var.set("botId: %s" % bot_id)
                try:
                    cfg_mod.save(self.cfg)
                except Exception:
                    pass
            else:
                self._log("对话", "sys", "botId 异常 (%r), 不保存" % bot_id)
            self._log("对话", "sys", "获取 botId 成功: %s" % bot_id)
        elif t == "connect_done":
            self._connecting = False
            self.connect_btn.config(state=tk.NORMAL)
        elif t == "frame":
            self._on_frame(evt)

    def _on_frame(self, evt):
        """上下行帧: 原始帧 Tab 全量; 对话 Tab 提取关键字段 (对齐固件 ai_session.c 事件表)。"""
        self._log_frame(evt)
        if evt.get("dir") != "rx":
            return
        if evt.get("contentType") == "BINARY":
            # 流式 TTS mp3: 合成模式下写入文件, 否则收集播放
            data = evt.get("data")
            if not isinstance(data, (bytes, bytearray)):
                return
            if self._synth_active:
                self._synth_buf += bytes(data)
                self._synth_last_ts = time.time()
            else:
                self.player.feed(bytes(data))
            return
        try:
            root = json.loads(evt.get("raw", "{}"))
        except Exception:
            return
        ct = root.get("contentType", "")
        content = root.get("content", {})
        et = content.get("eventType", "") if isinstance(content, dict) else ""
        ed = content.get("eventData", {}) if isinstance(content, dict) else {}

        if ct == "EVENT" and et == "SERVER_VOICE_CHAT_UPDATED":
            self.chat_ready = True
            self._set_status("🟢 会话就绪, 可以发文字了", "ok")
        elif ct == "EVENT" and et == "CFG_BOT_EVENT":
            # 学习服务端默认音色名 -> 加入合成音色下拉
            ed = content.get("eventData", {}) if isinstance(content, dict) else {}
            t = ed.get("timbre", {}) if isinstance(ed, dict) else {}
            vid = t.get("voiceId", "") if isinstance(t, dict) else ""
            vname = t.get("voiceName", "") if isinstance(t, dict) else ""
            if vid and vname:
                label = _voice_label(vid, vname)
                vals = list(self.synth_voice_cb["values"])
                if label not in vals:
                    vals.append(label)
                    self.synth_voice_cb["values"] = tuple(vals)
                if not self.synth_voice_var.get():
                    self.synth_voice_var.set(label)
        elif ct == "EVENT" and et == "CALL_AGENT_START_EVENT":
            self._log("对话", "sys", "AI 开始处理 ...")
        elif ct == "EVENT" and et == "TTS_SENTENCE_START":
            self._reply_inflight = True
            self._show_ai_text(ed.get("text", "") if isinstance(ed, dict) else "")
        elif ct == "EVENT" and et == "TTS_COMPLETE":
            if self._synth_active:
                self._synth_finish_current()   # 合成模式: 本条收尾
            else:
                self._reply_inflight = False
                if self.player.play():
                    self._log("对话", "sys", "(TTS 音频播放中 ... %d KB)" % self.player.buffered_kb())
                else:
                    self._log("对话", "sys", "(本轮无 TTS 音频, 跳过播放)")
                self._set_status("AI 回复播放中 ...", "ok")
                # 播书场景: 前导 TTS 已收完, 启动章节下载 (对齐固件 ai_book.c WAIT_TTS -> STREAMING)
                if self._book and not self._book.get("started"):
                    self._start_book()
        elif ct == "EVENT" and et == "COMPLETE":
            self._reply_inflight = False
            if self._synth_active:
                self._synth_finish_current()   # 合成模式兜底 (TTS_COMPLETE 未触发时)
            else:
                # 兜底: 音频晚到 (TTS_COMPLETE 时还没收完) 的情况在此补播
                if self.player.play():
                    self._log("对话", "sys", "(TTS 音频播放中 ...)")
                self._set_status("🟢 会话就绪, 可以发文字了", "ok")
        elif ct == "EVENT" and et == "CALL_AGENT_INTERRUPTED":
            self._log("对话", "sys", "-- AI 回复被打断 (服务端) --")
        elif ct == "EVENT" and et == "INTERRUPT":
            # 服务端对 CLIENT_INTERRUPT 的例行回执: 仅在有在途回复时提示
            if self._reply_inflight:
                self._log("对话", "sys", "-- 打断上轮回复 --")
            self._reply_inflight = False
        elif ct == "EVENT" and et == "VOICE_CHAT_EXIT_EVENT":
            self.chat_ready = False
            self.player.stop()
            self._log("对话", "sys", "-- 对话结束 --")
            self._set_status("已连接, 会话已结束", "ok")
        elif ct == "EVENT" and et == "EMPTY_CONTENT":
            self._log("对话", "sys", "(空回复, 无内容)")
        elif ct == "EXCEPTION":
            msg = root.get("msg", "")
            self._log("对话", "sys", "服务端异常: code=%s %s" % (root.get("code"), msg))
        elif ct == "ASR":
            text = content.get("text", "") if isinstance(content, dict) else ""
            if text:
                self._log("对话", "ai", "[RX] AI(ASR): %s" % text)
        elif ct == "AGENT":
            # AGENT 帧可能带 eventType (事件) 或 content 文本; 文本与 TTS 字幕去重
            if et:
                self._log("对话", "sys", "AGENT: %s" % et)
            else:
                self._show_ai_text(content.get("content", "") if isinstance(content, dict) else "")
        elif ct == "AUDIO_BOOK":
            self._on_book_event(et, ed)

    def _show_ai_text(self, text):
        """AI 文本统一入口: AGENT 与 TTS_SENTENCE_START 同文本只显示一次。"""
        if not text:
            return
        if text != self._last_ai_text:
            self._last_ai_text = text
            self._log("对话", "ai", "[RX] AI: %s" % text)

    def _on_book_event(self, et, ed):
        """有声书下行事件 (对齐固件 ai_session.c d_book_func + ai_book.c)。"""
        if et == "AUDIO_BOOK_PLAY":
            bid = ed.get("bookId", "") if isinstance(ed, dict) else ""
            cid = ed.get("chapterId", "") if isinstance(ed, dict) else ""
            url = ed.get("audioURL", "") if isinstance(ed, dict) else ""
            inc_tts = ed.get("includeTTS", True) if isinstance(ed, dict) else True
            self._log("对话", "sys",
                      "云端下发播书: book=%s chapter=%s includeTTS=%s"
                      % (bid, cid, inc_tts))
            self._book = {"bookId": bid, "chapterId": cid, "url": url,
                          "includeTTS": inc_tts, "started": False}
            if not inc_tts:
                # 无前导 TTS: 直接开始 (固件: includeTTS=false 时不等 TTS)
                self._start_book()
        elif et == "AUDIO_BOOK_STOP":
            self._log("对话", "sys", "云端下发停止播书")
            self._stop_book()
        elif et == "AUDIO_BOOK_PANG":
            pass  # 服务端 keepalive ack, 忽略

    def _start_book(self):
        """开始播书: 上行 book_play + 后台下载章节音频 (对齐固件 ai_book.c)。"""
        b = self._book
        if not b or not b.get("url") or b.get("started"):
            return
        b["started"] = True
        self._log("对话", "sys", "开始播书: 上行 AUDIO_BOOK_PLAY, 下载章节音频 ...")
        if self.joy:
            self.joy.book_play(b["bookId"], b["chapterId"])
        threading.Thread(target=self._book_download_worker, args=(b,), daemon=True).start()

    def _book_download_worker(self, b):
        """下载 audioURL -> pygame 播放 -> 播完上行 book_stop(finish)。
        播书期间 1s 一次 AUDIO_BOOK_PING keepalive (固件 BOOK_PING_INTERVAL_MS=1000)。"""
        tmp = os.path.join(tempfile.gettempdir(), "joyinside_book_tmp.mp3")
        try:
            import requests
            with requests.get(b["url"], stream=True, timeout=30) as r:
                r.raise_for_status()
                with open(tmp, "wb") as f:
                    for chunk in r.iter_content(chunk_size=16384):
                        if chunk:
                            f.write(chunk)
            pg = self.player._pygame
            if not pg:
                self._log("对话", "sys", "pygame 不可用, 无法播放有声书")
                return
            # 等前导 TTS 播完再开始书 (固件: book_wait_inactive)
            for _ in range(150):
                if not pg.mixer.music.get_busy():
                    break
                time.sleep(0.1)
            pg.mixer.music.load(tmp)
            pg.mixer.music.play()
            self._log("对话", "sys", "🎵 有声书开始播放")
            # keepalive + 播完检测
            self._book_pinging = True
            while self._book_pinging and self.joy and self.joy.connected:
                try:
                    self.joy.book_ping()
                except Exception:
                    pass
                time.sleep(1)
                if pg.mixer.music.get_busy():
                    continue
                # 播放停止: 区分「被 TTS 顶掉 (barge-in)」与「自然播完」。
                # 书播放中 AI 回复的 TTS 会 load 顶掉书; 等 TTS 播完再从头恢复书
                # (设备是断点恢复, GUI 简化从头), 且不误报 finish 切下一集。
                if self.player.tts_was_playing():
                    self.player.reset_tts_flag()
                    for _ in range(600):
                        if not pg.mixer.music.get_busy():
                            break
                        time.sleep(0.1)
                    if self._book_pinging and self._book is b:
                        try:
                            pg.mixer.music.load(tmp)
                            pg.mixer.music.play()
                        except Exception:
                            pass
                    continue
                break
            if self.joy and self.joy.connected and self._book is b:
                # 自然播完: 上报 finish (固件 book_send_stop finish=true)
                self.joy.book_stop(b["bookId"], b["chapterId"], progress=0, finish=True)
            self._log("对话", "sys", "有声书播放结束")
        except Exception as e:
            self.event_q.put({"type": "log", "level": "E", "msg": "播书失败: %s" % e})
        finally:
            self._book_pinging = False
            if self._book is b:
                self._book = None

    def _stop_book(self):
        """停止播书: 停播放 + 上行 book_stop (对齐固件 ai_book_stop)。\n        置 self._book=None 防止下载线程误判"自然播完"补发 finish=True 切下一集。"""
        self._book_pinging = False
        try:
            if self.player._pygame:
                self.player._pygame.mixer.music.stop()
        except Exception:
            pass
        b = self._book
        self._book = None
        if b and self.joy and self.joy.connected:
            self.joy.book_stop(b["bookId"], b["chapterId"], progress=0, finish=False)
        self._log("对话", "sys", "有声书已停止")

    # =====================================================================
    # 日志
    # =====================================================================
    def _log(self, tab, level, msg):
        txt = self.log_tabs.get(tab)
        if txt is None:
            return
        ts = datetime.datetime.now().strftime("%H:%M:%S.%f")[:-3]
        tag = {"me": "me", "ai": "ai", "sys": "sys"}.get(level)
        if tag:
            txt.configure(state=tk.NORMAL)
            txt.insert(tk.END, "[%s] %s\n" % (ts, msg), tag)
        else:
            prefix = {"I": "I", "W": "W", "E": "E", "D": "D"}.get(level, "I")
            txt.configure(state=tk.NORMAL)
            txt.insert(tk.END, "[%s] %s %s\n" % (ts, prefix, msg))
        if int(txt.index("end-1c").split(".")[0]) > LOG_MAX_LINES:
            txt.delete("1.0", "%d.0" % (int(txt.index("end-1c").split(".")[0]) - MAX_VIEW_LINES))
        txt.configure(state=tk.DISABLED)
        txt.see(tk.END)

    def _log_frame(self, evt):
        txt = self.log_tabs["原始帧"]
        ts = datetime.datetime.now().strftime("%H:%M:%S.%f")[:-3]
        d = "↑ TX" if evt.get("dir") == "tx" else "↓ RX"
        ct = evt.get("contentType", "")
        summary = evt.get("summary", "")
        raw = evt.get("raw", "")
        line = "[%s] %s [%s] %s\n%s\n" % (ts, d, ct, summary, raw)
        txt.configure(state=tk.NORMAL)
        txt.insert(tk.END, line + "-" * 60 + "\n")
        if int(txt.index("end-1c").split(".")[0]) > LOG_MAX_LINES:
            txt.delete("1.0", "%d.0" % (int(txt.index("end-1c").split(".")[0]) - MAX_VIEW_LINES))
        txt.configure(state=tk.DISABLED)
        txt.see(tk.END)

    _STATUS_BG = {"ok": "#d4edda", "busy": "#fff3cd", "err": "#f8d7da", "idle": "#f0f0f0"}

    def _set_status(self, msg, tone=None):
        self.status_var.set(msg)
        bg = self._STATUS_BG.get(tone)
        try:
            self.status_label.config(bg=bg)
        except Exception:
            pass


def main():
    # pythonw (无窗口) 运行时 stdout/stderr 为 None: 重定向到 devnull,
    # 否则 pygame banner 等 print 会抛 AttributeError 静默闪退
    if sys.stdout is None:
        sys.stdout = open(os.devnull, "w", encoding="utf-8")
    if sys.stderr is None:
        sys.stderr = open(os.devnull, "w", encoding="utf-8")
    try:
        root = tk.Tk()
        app = CloudSimApp(root)
        root.mainloop()
    except Exception:
        # 任何未捕获异常写入日志文件 (pythonw 下无控制台, 靠这个排查)
        import traceback
        try:
            log_path = os.path.join(cfg_mod.app_dir(), "cloud_sim.log")
            with open(log_path, "a", encoding="utf-8") as f:
                f.write("\n=== %s ===\n" % datetime.datetime.now())
                traceback.print_exc(file=f)
        except Exception:
            pass
        raise


if __name__ == "__main__":
    main()
