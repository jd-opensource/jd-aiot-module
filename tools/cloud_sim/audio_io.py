"""
音频 IO —— PC 麦克风采集(上行) + 扬声器播放(下行 mp3) + 有声书 HTTP 拉流。

对齐固件语义:
  - 上行: 16kHz 单声道 PCM(int16)。固件默认 opus, 本工具默认 pcm(见 protocol.msg_chat_update)。
  - 下行: mp3 分片(云 TTS 走 WS 二进制; 有声书走 HTTP 拉 audioURL)。

播放采样率: 用【输出设备的原生采样率】开流, 让 miniaudio 把 mp3 重采样到该采样率。
  不要强开 16000: SoundWire/蓝牙等桥接设备在非原生低采样率下常不做正确重采样, 会把声音
  拉伸变慢(内容对、速率慢)。这是首版下行"很慢"的根因。

依赖(缺任一则该功能降级, 不影响掉线诊断):
  sounddevice, numpy  -> 采集/播放
  miniaudio           -> mp3 流式解码
  requests            -> 有声书 HTTP 拉流
"""
import threading
import time
import traceback
import queue

MIC_RATE = 16000       # 上行采样率
MIC_FRAME_MS = 60      # 每帧 60ms(对齐固件 OPUS_FRAME_MS)
MIC_FRAME_SAMPLES = MIC_RATE * MIC_FRAME_MS // 1000   # 960
FALLBACK_OUT_RATE = 48000   # 查不到设备原生采样率时的回退值

# 依赖探测
try:
    import numpy as np
    import sounddevice as sd
    _HAVE_SD = True
except Exception as _e:
    _HAVE_SD = False
    _SD_ERR = str(_e)

try:
    import miniaudio
    _HAVE_MA = True
except Exception as _e:
    _HAVE_MA = False
    _MA_ERR = str(_e)

try:
    import requests
    _HAVE_REQ = True
except Exception as _e:
    _HAVE_REQ = False
    _REQ_ERR = str(_e)


def audio_status() -> str:
    parts = []
    parts.append("采集/播放(sounddevice): " + ("OK" if _HAVE_SD else f"缺失 {_SD_ERR}"))
    parts.append("mp3解码(miniaudio): " + ("OK" if _HAVE_MA else f"缺失 {_MA_ERR}"))
    parts.append("HTTP拉流(requests): " + ("OK" if _HAVE_REQ else f"缺失 {_REQ_ERR}"))
    if _HAVE_SD:
        parts.append(f"输出采样率: {default_out_rate()}Hz")
    return " | ".join(parts)


def default_out_rate() -> int:
    """输出设备的原生默认采样率; 查不到用回退值。"""
    return _default_rate("output")


def default_in_rate() -> int:
    """输入设备的原生默认采样率; 查不到用回退值。"""
    return _default_rate("input")


def _default_rate(kind: str) -> int:
    if not _HAVE_SD:
        return FALLBACK_OUT_RATE
    try:
        info = sd.query_devices(kind=kind)
        r = int(round(info["default_samplerate"]))
        return r if r > 0 else FALLBACK_OUT_RATE
    except Exception:
        return FALLBACK_OUT_RATE


class LinearResampler:
    """
    连续线性重采样(src_rate -> dst_rate, 单声道 int16)。跨块保持相位与残留样本连续,
    避免块边界断裂。用于麦克风: SoundWire 等设备在 16k 直接采集常不稳/丢样本, 故按设备
    原生率(如 44100)采集再在此重采样到 16000 上行。
    """

    def __init__(self, src_rate: int, dst_rate: int = 16000):
        self.step = src_rate / float(dst_rate)   # 每个输出样本前进的源样本数
        self._buf = np.zeros(0, dtype=np.float32)
        self._phase = 0.0                         # 下一个输出点在 _buf 中的小数位置

    def process(self, int16_bytes: bytes) -> bytes:
        x = np.frombuffer(int16_bytes, dtype=np.int16).astype(np.float32)
        if len(x):
            self._buf = np.concatenate([self._buf, x])
        n = len(self._buf)
        if n < 2:
            return b""
        pos = np.arange(self._phase, n - 1, self.step)
        if len(pos) == 0:
            return b""
        i = np.floor(pos).astype(np.int64)
        frac = pos - i
        out = self._buf[i] * (1.0 - frac) + self._buf[i + 1] * frac
        keep_from = int(i[-1])                    # 保留最后用到的源样本(供下块插值续接)
        self._buf = self._buf[keep_from:]
        self._phase = (pos[-1] + self.step) - keep_from
        return np.clip(out, -32768, 32767).astype(np.int16).tobytes()


# MPEG 音频帧头采样率表(按版本 + 采样率索引)
_MP3_SR = {3: [44100, 48000, 32000],   # MPEG1
           2: [22050, 24000, 16000],   # MPEG2
           0: [11025, 12000, 8000]}    # MPEG2.5


def sniff_mp3_rate(buf: bytes):
    """
    从 mp3 字节流解析采样率(和声道模式)。下行 MP3 采样率随内容变化(对话 16k / 有声书 48k),
    必须按包头设置播放采样率, 不能假定。
    返回 (sample_rate, nchannels) 或 None(数据还不够/没找到帧头)。
    """
    n = len(buf)
    i = 0
    # 跳过 ID3v2 标签(可能很大, 含封面/XMP)
    if n > 10 and buf[:3] == b"ID3":
        size = ((buf[6] & 0x7F) << 21) | ((buf[7] & 0x7F) << 14) | \
               ((buf[8] & 0x7F) << 7) | (buf[9] & 0x7F)
        i = 10 + size
    while i + 4 <= n:
        if buf[i] == 0xFF and (buf[i + 1] & 0xE0) == 0xE0:
            ver = (buf[i + 1] >> 3) & 0x03    # 11=MPEG1 10=MPEG2 00=MPEG2.5 01=保留
            layer = (buf[i + 1] >> 1) & 0x03  # 00=保留
            sri = (buf[i + 2] >> 2) & 0x03    # 采样率索引, 3=保留
            chmode = (buf[i + 3] >> 6) & 0x03  # 11=单声道
            if ver != 1 and layer != 0 and sri != 3 and ver in _MP3_SR:
                rate = _MP3_SR[ver][sri]
                nch = 1 if chmode == 3 else 2
                return rate, nch
        i += 1
    return None


# ─────────────────────────── 麦克风采集 ───────────────────────────
class MicCapture:
    """
    开始后每 ~60ms 通过 on_frame(pcm_bytes) 回吐一帧 16k 单声道 int16 PCM。

    关键: 音频回调只把帧塞进队列(绝不阻塞), WS 发送在独立发送线程里做。
    否则把可能阻塞的 TLS 发送放在 sounddevice 回调里, 一旦某次发送 >一帧(60ms),
    输入流就溢出丢样本 → 上行断续 → 云端 ASR 收不全并被提前截断。
    """

    def __init__(self, on_frame, log=print, on_ready=None):
        self.on_frame = on_frame
        self.on_ready = on_ready         # 预热完成(设备真正稳定出音)后回调一次 → 上层亮绿灯
        self.log = log
        self._stream = None
        self._running = False
        self._q = queue.Queue(maxsize=200)   # ~12s 兜底, 正常远达不到
        self._sender = None
        self._overflow = 0
        self._resampler = None
        # 预热: stream.start() 返回时设备(尤其 SoundWire)还没稳定出音, 头几帧空白/抖动。
        # 预热期丢弃这些帧、不上行, 稳定后才 on_ready + 开始上行, 避免首句识别不全。
        self._ready = False
        self._t_first_cb = None
        self._warm_frames = 0

    WARMUP_FRAMES = 2      # 至少收到这么多帧回调
    WARMUP_MS = 200        # 且距首帧至少这么久, 才判定设备稳定就绪

    def start(self) -> bool:
        if not _HAVE_SD:
            self.log("err", "无法采集: sounddevice/numpy 未安装")
            return False
        if self._running:
            return True
        while not self._q.empty():
            try:
                self._q.get_nowait()
            except queue.Empty:
                break
        self._overflow = 0
        self._ready = False
        self._t_first_cb = None
        self._warm_frames = 0
        # 按设备原生采样率采集, 再重采样到 16000 上行(绕开 SoundWire 等设备在 16k 采集不稳)
        cap_rate = default_in_rate()
        self._resampler = None if cap_rate == MIC_RATE else LinearResampler(cap_rate, MIC_RATE)
        blocksize = int(cap_rate * MIC_FRAME_MS / 1000)
        self._running = True
        self._sender = threading.Thread(target=self._send_loop, daemon=True)
        self._sender.start()
        try:
            self._stream = sd.InputStream(
                samplerate=cap_rate, channels=1, dtype="int16",
                blocksize=blocksize, callback=self._cb)
            self._stream.start()
            if self._resampler:
                self.log("info", f"麦克风采集开始 (原生{cap_rate}Hz→重采样16k/mono, 采集与发送解耦)")
            else:
                self.log("info", "麦克风采集开始 (16k/mono/int16, 采集与发送解耦)")
            return True
        except Exception:
            self._running = False
            self.log("err", f"打开麦克风失败:\n{traceback.format_exc()}")
            return False

    def _cb(self, indata, frames, time_info, status):
        # 预热期: 丢弃头几帧(设备刚开、空白/抖动), 稳定后才 on_ready + 开始上行
        if not self._ready:
            if self._t_first_cb is None:
                self._t_first_cb = time.time()
            self._warm_frames += 1
            if (self._warm_frames >= self.WARMUP_FRAMES and
                    (time.time() - self._t_first_cb) * 1000 >= self.WARMUP_MS):
                self._ready = True
                self.log("info", "麦克风就绪(预热完成), 可以说话")
                if self.on_ready:
                    try:
                        self.on_ready()
                    except Exception:
                        pass
            return   # 预热帧一律丢弃, 不上行
        if status:   # 溢出/欠载: 记数, 说明丢了样本
            self._overflow += 1
            if self._overflow <= 5 or self._overflow % 20 == 0:
                self.log("warn", f"麦克风采集异常(丢样本?): {status} x{self._overflow}")
        pcm = bytes(indata)
        if self._resampler is not None:
            pcm = self._resampler.process(pcm)   # 重采样到 16000
            if not pcm:
                return
        try:
            self._q.put_nowait(pcm)
        except queue.Full:
            self.log("warn", "上行发送跟不上, 丢弃一帧麦克风数据")

    def _send_loop(self):
        # _running 期间持续发; stop 后把队列里剩余帧发完再退出, 保住尾音
        while self._running or not self._q.empty():
            try:
                pcm = self._q.get(timeout=0.1)
            except queue.Empty:
                continue
            try:
                self.on_frame(pcm)
            except Exception:
                pass

    def stop(self):
        # 先停采集(不再进新帧), 置位让发送线程把剩余帧发完再退, 然后 join
        if self._stream:
            try:
                self._stream.stop()
                self._stream.close()
            except Exception:
                pass
            self._stream = None
        self._running = False
        if self._sender:
            self._sender.join(timeout=1.5)
            self._sender = None
        self.log("info", "麦克风采集停止")


# ─────────────────────────── 流式 mp3 播放 ───────────────────────────
if _HAVE_MA:
    class _StreamSource(miniaudio.StreamableSource):
        """给 miniaudio 的阻塞式字节源: 从内部缓冲拿数据, 无数据则阻塞等待。"""

        def __init__(self):
            self._buf = bytearray()
            self._lock = threading.Lock()
            self._cv = threading.Condition(self._lock)
            self._eof = False

        def feed(self, data: bytes):
            with self._cv:
                self._buf.extend(data)
                self._cv.notify_all()

        def set_eof(self):
            with self._cv:
                self._eof = True
                self._cv.notify_all()

        def read(self, num_bytes: int) -> bytes:
            with self._cv:
                while len(self._buf) == 0 and not self._eof:
                    self._cv.wait(timeout=0.3)
                if len(self._buf) == 0 and self._eof:
                    return b""   # 结束流
                take = self._buf[:num_bytes]
                del self._buf[:num_bytes]
                return bytes(take)


class AudioPlayer:
    """
    单一播放器: 云 TTS(WS 二进制) 与 有声书(HTTP) 都往这里 feed() mp3 字节。
    reset() 丢弃当前流并重开(对应 INTERRUPT / 换书 / 唤醒打断)。

    采样率: 下行 MP3 采样率随内容变化(对话 16k / 有声书 48k), 必须【按 MP3 包头】设置。
    每条流先从头几 KB 嗅探出真实采样率, 再按该采样率开输出流并解码(不重采样, 匀速)。
    原生率打不开设备时才回退到设备默认率 + 重采样兜底。
    播放模型: 回调式 OutputStream 从解码好的 PCM 缓冲取数, 缓冲空补静音(欠载=无声, 不变速);
    统一解码成立体声(单声道源上混, 不改时长), 免猜声道。
    """
    PCM_HIGH_WATER_S = 20   # PCM 缓冲上限(秒), 超过则解码线程反压, 界内存
    PREBUFFER_S = 0.3       # 预缓冲: 攒够这么多秒再开始出声, 减少起播卡顿
    OUT_CH = 2              # 固定立体声输出(mono 源上混, 不影响速率)
    SNIFF_MAX = 64 * 1024   # 嗅探采样率最多累积这么多字节

    def __init__(self, log=print):
        self.log = log
        self._out = None
        self._out_rate = None            # 当前输出流采样率
        self._src = None
        self._decode_thread = None
        self._lock = threading.Lock()      # 保护 _pcm
        self._pcm = bytearray()            # 已解码待播的交织 int16 立体声字节
        self._gen_id = 0
        self._priming = True               # 预缓冲阶段(未攒够先静音)
        self._rate = None                  # 本条流嗅探到的 MP3 采样率
        self._sniff = bytearray()          # 嗅探缓冲
        self._last_feed = 0.0              # 最近一次收到下行 mp3 字节的时刻(判 TTS 是否真结束)

    def available(self) -> bool:
        return _HAVE_SD and _HAVE_MA

    def pending_bytes(self) -> int:
        """当前待播 PCM 字节数(0=已排空)。用于等串场词 TTS 播完再开书。"""
        with self._lock:
            return len(self._pcm)

    def buffered_seconds(self) -> float:
        """当前 PCM 缓冲对应的秒数(用于面板显示播放缓冲余量)。"""
        rate = self._out_rate or 48000
        with self._lock:
            return len(self._pcm) / (2.0 * self.OUT_CH * rate)

    def idle_ms(self) -> float:
        """距最近一次收到下行 mp3 字节的毫秒数。配合 pending_bytes 判断 TTS 是否真播完
        (跨过分句间隙: 云端在 AUDIO_BOOK_PLAY 后仍会续发串场词分句)。"""
        if self._last_feed == 0.0:
            return 1e9
        return (time.time() - self._last_feed) * 1000.0

    def _ensure_out(self, rate: int):
        """按给定采样率(重新)打开输出流; 已是该采样率则复用。返回实际采样率。"""
        if self._out is not None and self._out_rate == rate:
            return rate
        if self._out is not None:
            try:
                self._out.stop(); self._out.close()
            except Exception:
                pass
            self._out = None
        try:
            self._out = sd.OutputStream(samplerate=rate, channels=self.OUT_CH,
                                        dtype="int16", callback=self._out_cb, blocksize=0)
            self._out.start()
            self._out_rate = rate
            return rate
        except Exception as e:
            # 原生采样率打不开: 退回设备默认采样率(解码时重采样兜底)
            dev = default_out_rate()
            self.log("warn", f"输出流 {rate}Hz 打不开({e}), 回退 {dev}Hz + 重采样")
            self._out = sd.OutputStream(samplerate=dev, channels=self.OUT_CH,
                                        dtype="int16", callback=self._out_cb, blocksize=0)
            self._out.start()
            self._out_rate = dev
            return dev

    def _out_cb(self, outdata, frames, time_info, status):
        bpf = 2 * self.OUT_CH   # 每帧字节数(int16 * 声道)
        need = frames * bpf
        with self._lock:
            have = len(self._pcm)
            prebuf = int(self.PREBUFFER_S * (self._out_rate or 48000)) * bpf
            if self._priming and have < prebuf:
                outdata.fill(0)   # 预缓冲未满: 静音
                return
            self._priming = False
            take = bytes(self._pcm[:need])
            del self._pcm[:need]
        if len(take) < need:
            take = take + b"\x00" * (need - len(take))   # 欠载补静音(不变速)
        outdata[:] = np.frombuffer(take, dtype="int16").reshape(-1, self.OUT_CH)

    def feed(self, mp3_bytes: bytes):
        if not self.available():
            return
        self._last_feed = time.time()
        with self._lock:
            if self._src is None:
                self._start_stream()
            # 按包头嗅探采样率(每条流一次)
            if self._rate is None and len(self._sniff) < self.SNIFF_MAX:
                self._sniff.extend(mp3_bytes)
                r = sniff_mp3_rate(self._sniff)
                if r:
                    self._rate = r[0]
                    self.log("info", f"下行MP3采样率(包头)= {r[0]}Hz ch={r[1]}")
            self._src.feed(mp3_bytes)

    def _start_stream(self):
        self._src = _StreamSource()
        self._gen_id += 1
        self._priming = True
        self._rate = None
        self._sniff = bytearray()
        self._pcm.clear()
        gid = self._gen_id
        self._decode_thread = threading.Thread(
            target=self._decode_loop, args=(self._src, gid), daemon=True)
        self._decode_thread.start()

    def _decode_loop(self, src, gid):
        # 等嗅探出采样率(最多 ~4s); 嗅探不到用设备默认率兜底
        rate = None
        for _ in range(200):
            if gid != self._gen_id:
                return
            with self._lock:
                rate = self._rate
            if rate:
                break
            time.sleep(0.02)
        if not rate:
            rate = default_out_rate()
        try:
            out_rate = self._ensure_out(rate)   # 按包头采样率开流(打不开则回退)
        except Exception:
            return
        try:
            gen = miniaudio.stream_any(
                src, source_format=miniaudio.FileFormat.MP3,
                output_format=miniaudio.SampleFormat.SIGNED16,
                nchannels=self.OUT_CH, sample_rate=out_rate, frames_to_read=2048)
            high_water = int(self.PCM_HIGH_WATER_S * out_rate) * 2 * self.OUT_CH
            for chunk in gen:
                if gid != self._gen_id:      # 已被 reset, 停止本代
                    break
                b = bytes(chunk)
                with self._lock:
                    self._pcm.extend(b)
                # PCM 反压: 缓冲过高则等播放消耗(界内存)
                while gid == self._gen_id:
                    with self._lock:
                        if len(self._pcm) <= high_water:
                            break
                    time.sleep(0.05)
        except Exception:
            pass   # mp3 起始数据不足/坏帧等, 静默(诊断为主)

    def book_eof(self):
        """有声书 HTTP 下完: 通知解码器把剩余缓冲播尽后结束(不清 PCM)。"""
        with self._lock:
            if self._src:
                self._src.set_eof()

    def reset(self):
        """丢弃当前播放流(打断/换书): 停解码 + 清 PCM。"""
        with self._lock:
            self._gen_id += 1
            if self._src:
                self._src.set_eof()
            self._src = None
            self._pcm.clear()
            self._priming = True
            self._rate = None
            self._sniff = bytearray()

    def close(self):
        self.reset()
        if self._out:
            try:
                self._out.stop()
                self._out.close()
            except Exception:
                pass
            self._out = None


# ─────────────────────────── 有声书 HTTP 拉流 ───────────────────────────
class BookDownloader:
    """
    复刻 joyinside_book.c: 从 audioURL 流式拉 mp3 喂 player。
    支持断开后按 Range 断点续拉(BOOK_DL_MAX_STALL 次无进展则放弃)。
    这段"WS 近乎空闲、只有心跳"的窗口正是掉线高发期。
    """
    MAX_STALL = 3
    RESUME_DELAY = 0.3

    def __init__(self, player: AudioPlayer, log=print, on_finish=None):
        self.player = player
        self.log = log
        self.on_finish = on_finish   # 本章正文播放真正排空后回调 → 上层上报 finish=true 让服务端续下一章
        self._thread = None
        self._stop = False
        # 进度(供状态面板显示): 下载百分比 / 是否下载完
        self.pos = 0
        self.content_len = -1
        self.downloading = False

    def progress_pct(self) -> int:
        if self.content_len > 0:
            return min(100, int(self.pos * 100 / self.content_len))
        return -1

    def start(self, url: str):
        if not _HAVE_REQ:
            self.log("err", "无法拉有声书: requests 未安装")
            return
        self.stop()
        self._stop = False
        self.pos = 0
        self.content_len = -1
        self.downloading = True
        self._thread = threading.Thread(target=self._run, args=(url,), daemon=True)
        self._thread.start()

    def stop(self):
        self._stop = True
        self.downloading = False
        self.player.reset()

    def _run(self, url: str):
        self.player.reset()      # 换书: 丢弃旧流
        self.pos = 0
        self.content_len = -1
        attempts = 0
        drops = 0
        stall = 0
        finished_ok = False
        t0 = time.time()
        while not self._stop:
            attempts += 1
            headers = {} if self.pos == 0 else {"Range": f"bytes={self.pos}-"}
            before = self.pos
            seg_t0 = time.time()
            self.log("info", f"<BOOK-NET> GET#{attempts} start from={before}/{self.content_len}")
            try:
                with requests.get(url, headers=headers, stream=True, timeout=15) as r:
                    if self.content_len < 0:
                        cl = r.headers.get("Content-Length")
                        if cl:
                            self.content_len = int(cl)
                    for chunk in r.iter_content(chunk_size=8192):
                        if self._stop:
                            break
                        if chunk:
                            self.player.feed(chunk)
                            self.pos += len(chunk)
                            self._health_log(self.pos, self.content_len, seg_t0, before)
                ret_ok = True
            except Exception as e:
                ret_ok = False
                self.log("warn", f"<BOOK-NET> GET#{attempts} 断开: {e}")

            seg_ms = (time.time() - seg_t0) * 1000
            self.log("info", f"<BOOK-NET> GET#{attempts} end +{self.pos-before}B in {seg_ms:.0f}ms pos={self.pos}/{self.content_len}")

            if self._stop:
                break
            if ret_ok and (self.content_len < 0 or self.pos >= self.content_len):
                self.log("info", "<BOOK> download EOF")
                self.player.book_eof()
                finished_ok = True
                break
            # 断开重连
            if self.pos > before:
                stall = 0
            else:
                stall += 1
            drops += 1
            if stall >= self.MAX_STALL:
                self.log("warn", f"<BOOK> resume stalled at {self.pos}/{self.content_len}, give up (drops={drops})")
                break
            self.log("warn", f"<BOOK> stream dropped at {self.pos}/{self.content_len}, resume by Range (drop#{drops})")
            time.sleep(self.RESUME_DELAY)

        self.downloading = False
        dl_ms = (time.time() - t0) * 1000
        self.log("info", f"<BOOK-NET> chapter summary: {self.pos}/{self.content_len}B attempts={attempts} "
                         f"drops={drops} in {dl_ms:.0f}ms")

        # 自然下完(非用户中止): 等正文在扬声器上真正播空, 再回调 on_finish → 上报 finish=true 让服务端续下一章
        if finished_ok and not self._stop:
            empty_since = None
            while not self._stop:
                if self.player.pending_bytes() == 0:
                    if empty_since is None:
                        empty_since = time.time()
                    elif time.time() - empty_since > 1.0:   # 连续排空 1s = 确实播完
                        break
                else:
                    empty_since = None
                time.sleep(0.2)
            if not self._stop:
                self.log("info", "<BOOK> 本章播放完毕, 上报 finish=true 请求下一章")
                if self.on_finish:
                    try:
                        self.on_finish()
                    except Exception:
                        pass

    def _health_log(self, pos, content_len, seg_t0, before):
        now = time.time()
        if not hasattr(self, "_last_log"):
            self._last_log = 0
            self._last_pos = before
        if now - self._last_log < 2.0:
            return
        dt = now - self._last_log if self._last_log else 1
        kbps = int((pos - self._last_pos) / 1024 / dt) if dt > 0 else 0
        prog = int(pos * 100 / content_len) if content_len > 0 else -1
        self._last_log = now
        self._last_pos = pos
        self.log("info", f"<BOOK-NET> 进度 {prog}% ({pos//1024}/{content_len//1024 if content_len>0 else '?'}KB) | 下载 {kbps}KB/s")
