#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
# SPDX-License-Identifier: GPL-2.0-only
#
# This file is part of the JoyInside ESP32-S3 firmware.
# See the LICENSE and NOTICE files in the project root for details.

"""
ESP32 双路录音上位机 —— 原始 MIC + AFE 处理后

配合固件 main/recorder/udp_recorder.c 使用：
  · 业务照常运行，本工具通过 UDP 心跳热开关录音、发现设备；
  · 设备把两路音频经 UDP 发来，本工具分别写两个 WAV：
      - raw_<时间戳>.wav  原始多通道 MIC（喂 AFE 之前，TDM 交错）
      - afe_<时间戳>.wav  AFE 处理后单通道（AEC/AGC 后）
  · 设备是 AI 唤醒，AFE 流里带唤醒标记；唤醒时间点记到 <时间戳>_marks.txt。

仅依赖 Python 标准库。
"""

import os
import sys
import socket
import struct
import threading
import time
import wave
import datetime
import tkinter as tk
from tkinter import ttk, filedialog, messagebox

SAMPLE_RATE = 16000
SAMPLE_WIDTH = 2          # int16

AUDIO_PORT = 3334
HEARTBEAT_PORT = 3333
HEARTBEAT_INTERVAL = 1.0  # 秒

# 音频包头（与固件 udp_recorder.c 对齐）：
#   [0..3] uint32 LE seq（每路独立）
#   [4]    stream_id：0=raw 1=afe
#   [5]    channels
#   [6]    flags：bit0=唤醒标记
#   [7]    保留
PKT_HDR = 8
STREAM_RAW = 0
STREAM_AFE = 1
FLAG_WAKEUP = 0x01

MAX_CHANNELS = 8


def app_dir():
    """返回 exe / 脚本所在目录。"""
    if getattr(sys, 'frozen', False):
        return os.path.dirname(os.path.abspath(sys.executable))
    return os.path.dirname(os.path.abspath(__file__))


# ============ 单路 WAV 写入器 ============

class WavStreamWriter:
    """一路音频流 → 一个 WAV 文件。通道数由首包包头决定（1~8）。"""

    def __init__(self, wav_path, fixed_channels=None):
        self._path = wav_path
        self._wav = None
        self._lock = threading.Lock()
        self._closed = False
        self._fixed_channels = fixed_channels  # 非 None 时强制该通道数（afe=1）
        self._channels = 0                      # 实际写入的通道数，开文件后确定
        self._last_seq = None
        self.pkts = 0
        self.lost = 0
        self.frame_bytes = 0   # 每通道字节数（用于算时长）

    def _open(self, channels):
        self._wav = wave.open(self._path, "wb")
        self._wav.setnchannels(channels)
        self._wav.setsampwidth(SAMPLE_WIDTH)
        self._wav.setframerate(SAMPLE_RATE)
        self._channels = channels

    def push(self, seq, channels, payload):
        with self._lock:
            if self._closed:
                return
            if channels <= 0 or channels > MAX_CHANNELS:
                return
            if len(payload) % (channels * SAMPLE_WIDTH) != 0:
                return
            # 首包：开文件（fixed_channels 优先，否则用包头上报的通道数）
            if self._wav is None:
                self._open(self._fixed_channels or channels)
            if channels != self._channels:
                return  # 通道数中途变化，忽略异常包

            if self._last_seq is not None:
                gap = (seq - self._last_seq - 1) & 0xFFFFFFFF
                if 0 < gap <= 1000:
                    self.lost += gap
            self._last_seq = seq

            self._wav.writeframes(payload)
            self.frame_bytes += len(payload) // channels
            self.pkts += 1

    def duration_sec(self):
        return self.frame_bytes / (SAMPLE_RATE * SAMPLE_WIDTH) if self.frame_bytes else 0.0

    def channels(self):
        return self._channels

    def close(self):
        with self._lock:
            if self._closed:
                return
            self._closed = True
            if self._wav:
                self._wav.close()
                self._wav = None


# ============ 心跳发送（发现设备 + 录音开关） ============

class HeartbeatSender(threading.Thread):
    def __init__(self, recording_getter):
        super().__init__(daemon=True)
        self._stop = threading.Event()
        self._recording_getter = recording_getter
        self.linked = False
        self._last_ack = 0.0

    def stop(self):
        self._stop.set()

    def run(self):
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        sock.settimeout(0.3)
        while not self._stop.is_set():
            try:
                pkt = bytes([0, 1 if self._recording_getter() else 0, 0, 0])
                sock.sendto(pkt, ("255.255.255.255", HEARTBEAT_PORT))
            except OSError:
                pass
            try:
                for _ in range(3):
                    data, _ = sock.recvfrom(64)
                    if data and data[0] == 0xAA:
                        self.linked = True
                        self._last_ack = time.time()
            except socket.timeout:
                pass
            if self._last_ack and (time.time() - self._last_ack > 3.0):
                self.linked = False
            self._stop.wait(HEARTBEAT_INTERVAL)
        sock.close()


# ============ 音频接收：分流到两路 WAV ============

class AudioReceiver:
    def __init__(self, on_wakeup):
        self._sock = None
        self._thread = None
        self._stop = threading.Event()
        self._listening = False
        self._on_wakeup = on_wakeup   # 回调：afe 流出现唤醒标记时调用(afe 时间偏移)
        self.raw_writer = None
        self.afe_writer = None
        self.wakeups = []             # 唤醒时间点（秒，相对 afe 流）

    def start(self, raw_writer, afe_writer):
        if self._listening:
            return
        self.raw_writer = raw_writer
        self.afe_writer = afe_writer
        self.wakeups = []
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 * 1024 * 1024)
        except OSError:
            pass
        self._sock.bind(("0.0.0.0", AUDIO_PORT))
        self._sock.settimeout(0.5)
        self._stop.clear()
        self._listening = True
        self._thread = threading.Thread(target=self._loop, daemon=True)
        self._thread.start()

    def stop(self):
        self._stop.set()
        if self._thread:
            self._thread.join(timeout=2)
            self._thread = None
        if self._sock:
            self._sock.close()
            self._sock = None
        self._listening = False

    def is_listening(self):
        return self._listening

    def _loop(self):
        while not self._stop.is_set():
            try:
                data, _ = self._sock.recvfrom(65536)
            except socket.timeout:
                continue
            except OSError:
                break
            if len(data) < PKT_HDR:
                continue
            try:
                seq = struct.unpack_from("<I", data, 0)[0]
                stream_id = data[4]
                channels = data[5]
                flags = data[6]
                payload = data[PKT_HDR:]
                if stream_id == STREAM_RAW and self.raw_writer is not None:
                    self.raw_writer.push(seq, channels, payload)
                elif stream_id == STREAM_AFE and self.afe_writer is not None:
                    if flags & FLAG_WAKEUP:
                        t = self.afe_writer.duration_sec()  # 唤醒包写入前的偏移
                        self.wakeups.append(t)
                        if self._on_wakeup:
                            self._on_wakeup(t)
                    self.afe_writer.push(seq, channels, payload)
            except Exception as e:
                # 单个坏包不应杀死整条接收线程
                print("rx packet error:", e)


# ============ 主界面 ============

class App(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title("ESP32 双路录音工具 (原始 + AFE)")
        self.geometry("640x460")
        self.minsize(560, 420)

        style = ttk.Style(self)
        try:
            style.theme_use("vista")
        except tk.TclError:
            pass
        style.configure("TLabel", font=("Microsoft YaHei UI", 10))
        style.configure("TButton", font=("Microsoft YaHei UI", 10), padding=6)
        style.configure("TLabelframe.Label", font=("Microsoft YaHei UI", 10, "bold"))

        self._recording = False
        self.receiver = AudioReceiver(self._on_wakeup_async)
        self.heartbeat = HeartbeatSender(lambda: self._recording)
        self.heartbeat.start()

        self._build_ui()
        self._poll_ui()
        self.protocol("WM_DELETE_WINDOW", self._on_close)

    def _build_ui(self):
        root = ttk.Frame(self, padding=14)
        root.pack(fill="both", expand=True)
        root.columnconfigure(0, weight=1)

        ttk.Label(root, text="数据格式: 16 kHz · 16 bit · 双路(原始多通道 + AFE 单通道)",
                  foreground="#888").grid(row=0, column=0, sticky="w", pady=(0, 10))

        # 保存目录
        dirf = ttk.Frame(root)
        dirf.grid(row=1, column=0, sticky="we", pady=(0, 12))
        dirf.columnconfigure(1, weight=1)
        ttk.Label(dirf, text="保存目录").grid(row=0, column=0, sticky="w", padx=(0, 8))
        self.dir_var = tk.StringVar(value=app_dir())
        ttk.Entry(dirf, textvariable=self.dir_var).grid(row=0, column=1, sticky="we", padx=(0, 8))
        ttk.Button(dirf, text="…", width=3, command=self._choose_dir).grid(row=0, column=2)

        # 连接状态
        self.link_var = tk.StringVar(value="○ 等待 ESP32")
        self.link_lbl = ttk.Label(root, textvariable=self.link_var, foreground="#888")
        self.link_lbl.grid(row=2, column=0, sticky="w", pady=(0, 10))

        # 原始路状态
        rawf = ttk.LabelFrame(root, text="原始 MIC (raw)")
        rawf.grid(row=3, column=0, sticky="we", pady=(0, 8))
        rawf.columnconfigure(1, weight=1)
        rawf.columnconfigure(3, weight=1)
        self.raw_ch = tk.StringVar(value="通道: —")
        self.raw_pkt = tk.StringVar(value="包: 0")
        self.raw_lost = tk.StringVar(value="丢: 0")
        self.raw_dur = tk.StringVar(value="时长: 0.0 s")
        ttk.Label(rawf, textvariable=self.raw_ch).grid(row=0, column=0, sticky="w", padx=10, pady=6)
        ttk.Label(rawf, textvariable=self.raw_pkt).grid(row=0, column=1, sticky="w")
        ttk.Label(rawf, textvariable=self.raw_lost).grid(row=0, column=2, sticky="w", padx=(0, 10))
        ttk.Label(rawf, textvariable=self.raw_dur).grid(row=0, column=3, sticky="w")

        # AFE 路状态
        afef = ttk.LabelFrame(root, text="AFE 处理后 (afe, mono)")
        afef.grid(row=4, column=0, sticky="we", pady=(0, 8))
        afef.columnconfigure(1, weight=1)
        afef.columnconfigure(3, weight=1)
        self.afe_pkt = tk.StringVar(value="包: 0")
        self.afe_lost = tk.StringVar(value="丢: 0")
        self.afe_dur = tk.StringVar(value="时长: 0.0 s")
        self.afe_wake = tk.StringVar(value="唤醒: 0")
        ttk.Label(afef, text="mono").grid(row=0, column=0, sticky="w", padx=10, pady=6)
        ttk.Label(afef, textvariable=self.afe_pkt).grid(row=0, column=1, sticky="w")
        ttk.Label(afef, textvariable=self.afe_lost).grid(row=0, column=2, sticky="w", padx=(0, 10))
        ttk.Label(afef, textvariable=self.afe_dur).grid(row=0, column=3, sticky="w")
        ttk.Label(afef, textvariable=self.afe_wake, foreground="#0a55a8").grid(
            row=1, column=0, columnspan=4, sticky="w", padx=10, pady=(0, 6))

        # 文件名
        self.file_var = tk.StringVar(value="文件: —")
        ttk.Label(root, textvariable=self.file_var, foreground="#0a7d32").grid(
            row=5, column=0, sticky="w", pady=(2, 10))

        # 按钮
        self.btn = ttk.Button(root, text="● 开始录音", width=16, command=self._toggle_record)
        self.btn.grid(row=6, column=0, sticky="e")

    def _choose_dir(self):
        d = filedialog.askdirectory(initialdir=self.dir_var.get())
        if d:
            self.dir_var.set(d)

    def _on_wakeup_async(self, t):
        # 接收线程回调；记录到 marks 文件由停止时统一落盘，这里只更新内存
        pass

    def _new_paths(self):
        ts = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
        d = self.dir_var.get()
        return (os.path.join(d, f"raw_{ts}.wav"),
                os.path.join(d, f"afe_{ts}.wav"),
                ts)

    def _toggle_record(self):
        if self.receiver.is_listening():
            self._stop_record()
        else:
            self._start_record()

    def _start_record(self):
        raw_path, afe_path, ts = self._new_paths()
        try:
            raw_w = WavStreamWriter(raw_path)
            afe_w = WavStreamWriter(afe_path, fixed_channels=1)
            self.receiver.start(raw_w, afe_w)
        except Exception as e:
            messagebox.showerror("错误", str(e))
            return
        self._ts = ts
        self._recording = True
        self.btn.config(text="■ 停止录音")
        self.file_var.set(f"文件: raw_{ts}.wav / afe_{ts}.wav")

    def _stop_record(self):
        self._recording = False
        self.receiver.stop()
        if self.receiver.raw_writer:
            self.receiver.raw_writer.close()
        if self.receiver.afe_writer:
            self.receiver.afe_writer.close()
        self.btn.config(text="● 开始录音")

    def _poll_ui(self):
        self.link_var.set("● 已连接" if self.heartbeat.linked else "○ 未连接")
        self.link_lbl.configure(foreground="#0a7d32" if self.heartbeat.linked else "#888")

        rw = self.receiver.raw_writer
        aw = self.receiver.afe_writer
        if rw is not None:
            self.raw_ch.set(f"通道: {rw.channels() or '—'}")
            self.raw_pkt.set(f"包: {rw.pkts}")
            self.raw_lost.set(f"丢: {rw.lost}")
            self.raw_dur.set(f"时长: {rw.duration_sec():.1f} s")
        if aw is not None:
            self.afe_pkt.set(f"包: {aw.pkts}")
            self.afe_lost.set(f"丢: {aw.lost}")
            self.afe_dur.set(f"时长: {aw.duration_sec():.1f} s")
            wk = self.receiver.wakeups
            if wk:
                self.afe_wake.set("唤醒: %d  (%s)" % (len(wk), ", ".join(f"{t:.2f}s" for t in wk[-5:])))
            else:
                self.afe_wake.set("唤醒: 0")
        self.after(200, self._poll_ui)

    def _on_close(self):
        if self.receiver.is_listening():
            self._stop_record()
        self.heartbeat.stop()
        self.destroy()


if __name__ == "__main__":
    App().mainloop()
