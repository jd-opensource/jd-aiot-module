# -*- coding: utf-8 -*-
"""JOYTOOL 录音控制器：复用串口 AT，后台处理 WS/HTTP/WAV。"""

import array
import datetime
import http.server
import json
import os
import queue
import socket
import struct
import tempfile
import threading
import time
import uuid
import wave

_WEBSOCKET = None


def _websocket():
    """按需导入 websocket-client。

    返回：
        websocket 模块。它和依赖有几十毫秒的导入代价，只有真正开始录音（建立
        WebSocket）时才需要，放在模块顶部会白白拖慢工具启动。
    """
    global _WEBSOCKET
    if _WEBSOCKET is None:
        import websocket as module
        _WEBSOCKET = module
    return _WEBSOCKET


# 录音控制使用的AT命令字；响应命令字统一由请求命令字置最高位得到。
# 变量说明：AT_RECORD_ENABLE 表示开关设备录音测试服务的 AT 命令字。
AT_RECORD_ENABLE = 0x0FEE
# 变量说明：RECORD_ENABLE_TIMEOUT_S 表示等 0x0FEE=1 开启应答的单次超时秒数。
RECORD_ENABLE_TIMEOUT_S = 10.0
# 变量说明：RECORD_ENABLE_RETRY_GAP_S 表示开启请求超时后重试前的等待秒数。
RECORD_ENABLE_RETRY_GAP_S = 1.5
# 变量说明：DEVICE_REBOOT_GUARD_S 表示 0x0FEE=0 触发设备重启后的保护等待秒数。
DEVICE_REBOOT_GUARD_S = 3.0

# 变量说明：PCM_QUEUE_MAX 表示 PC 侧 PCM 待处理队列上限（约 8 秒音频）。
PCM_QUEUE_MAX = 512
# 变量说明：AT_RESPONSE_BIT 表示由请求命令字生成响应命令字的最高位。
AT_RESPONSE_BIT = 0x8000
# WebSocket统一接收网站使用的16kHz、16bit、MRNN四通道裸PCM。
# 变量说明：WIRE_CHANNELS 表示设备在线路上发送的交织声道数。
WIRE_CHANNELS = 4
# 变量说明：WIRE_SAMPLE_BYTES 表示每个线路采样点的字节数。
WIRE_SAMPLE_BYTES = 2
# 设备播放和录音均使用16kHz、16bit；JOYTOOL文件继续保存前两个有效声道。
# 变量说明：SAMPLE_RATE 表示录音和播放采样率。
SAMPLE_RATE = 16000
# 变量说明：SAMPLE_WIDTH 表示单个采样点字节数。
SAMPLE_WIDTH = 2
# 变量说明：CHANNELS 表示录音交织声道数。
CHANNELS = 2
# 模式名称同时用作录音文件名，明确每个声道组合。
# 变量说明：MODE_NAMES 表示录音模式对应的文件名后缀。
MODE_NAMES = {
    1: "mic_raw_aec_ref",
    2: "mic_raw_aec_out",
}


class _SelectedWavHandler(http.server.BaseHTTPRequestHandler):
    """仅提供控制器选中的 WAV。"""

    def do_GET(self):
        """仅响应本次随机路径，并从准备后的播放文件流式发送，避免暴露其他文件。

        参数：
            self：当前对象实例。

        返回：
            无返回；响应写入 HTTP 输出流。
        """
        # 变量说明：owner 表示当前 HTTP 服务所属的录音控制器。
        owner = self.server.owner
        # 路径不匹配或尚未准备文件时拒绝请求，避免HTTP服务变成任意文件入口。
        # 条件说明：请求路径与本轮随机路径不一致，或尚未准备播放文件时拒绝请求。
        if self.path != owner.http_path or not owner.playback_wav:
            self.send_error(404)
            return
        try:
            # 变量说明：size 表示待发送 WAV 文件的字节数。
            size = os.path.getsize(owner.playback_wav)
            self.send_response(200)
            self.send_header("Content-Type", "audio/wav")
            self.send_header("Content-Length", str(size))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            # 上下文变量说明：source 表示当前打开的 WAV 输入文件。
            with open(owner.playback_wav, "rb") as source:
                while True:
                    # 变量说明：data 表示当前读取的数据块或解析后的 JSON 对象。
                    data = source.read(64 * 1024)
                    # 条件说明：读取结果为空时结束文件发送。
                    if not data:
                        break
                    self.wfile.write(data)
                    owner.http_bytes += len(data)
        except (OSError, ConnectionError):
            # 设备主动停止下载或网络断开时，请求线程直接结束，由WS事件统一收口状态。
            pass

    def log_message(self, _format, *_args):
        """关闭BaseHTTPRequestHandler默认控制台日志，界面只展示控制器事件。

        参数：
            self：当前对象实例。
            _format：HTTP 日志格式字符串，本实现忽略该回调输入。
            *_args：HTTP 日志格式参数，本实现忽略这些回调输入。

        返回：
            无返回。
        """
        pass


class AudioRecordController:
    """状态所有者；外部只负责 AT 发送、AT 回包投递和消费事件队列。"""

    def __init__(self, app_dir, serial_send, event_queue):
        """保存外部依赖并初始化AT、WS、录音文件、统计和HTTP服务的唯一状态。

        参数：
            self：当前对象实例。
            app_dir：应用目录，用于存放录音文件。
            serial_send：串口 AT 发送回调，依次接收命令字和负载并返回是否发送成功。
            event_queue：供主线程消费控制器事件的队列。

        返回：
            无返回。
        """
        # app_dir决定录音文件目录；serial_send由唯一串口reader配对发送；events供主线程刷新UI。
        # 变量说明：self.app_dir 表示录音文件所属的应用目录。
        self.app_dir = app_dir
        # 变量说明：self.serial_send 表示串口 AT 发送回调。
        self.serial_send = serial_send
        # 变量说明：self.events 表示控制器事件输出队列。
        self.events = event_queue
        # AT等待表按响应命令字关联阻塞请求；锁防止按钮线程同时注册同一响应。
        # 变量说明：self._at_waiters 表示按响应命令字保存的 AT 等待队列。
        self._at_waiters = {}
        # 变量说明：self._at_lock 表示保护 AT 等待表的互斥锁。
        self._at_lock = threading.Lock()
        # 所有按钮动作共用非阻塞动作锁，避免进入、退出、录音和播放流程交叉。
        # 变量说明：self._action_lock 表示串行化完整按钮动作的互斥锁。
        self._action_lock = threading.Lock()
        # WebSocket对象由按钮线程创建，reader线程读取；发送锁保护多线程JSON发送。
        # 变量说明：self._ws 表示当前 WebSocket 连接。
        self._ws = None
        # 变量说明：self._ws_thread 表示当前 WebSocket 接收线程。
        self._ws_thread = None
        # 变量说明：self._ws_send_lock 表示保护 WebSocket 多线程发送的互斥锁。
        self._ws_send_lock = threading.Lock()
        # pending按request_id保存WS请求，关闭连接时可一次唤醒全部等待者。
        # 变量说明：self._pending 表示按请求编号保存的 RPC 等待项。
        self._pending = {}
        # 变量说明：self._pending_lock 表示保护 RPC 等待表的互斥锁。
        self._pending_lock = threading.Lock()
        # 变量说明：self._closing 表示标记连接正在关闭的线程事件。
        self._closing = threading.Event()
        # WAV writer只由录音数据路径写入，关闭时用锁避免与最后一个数据包竞争。
        # 变量说明：self._wav_lock 表示保护 WAV 写入器生命周期的互斥锁。
        self._wav_lock = threading.Lock()
        # 变量说明：self._wav 表示当前 WAV 写入器。
        self._wav = None
        # 变量说明：self._wav_path 表示当前录音文件路径。
        self._wav_path = ""
        # PCM 落盘和统计放到独立线程，WS 接收线程只入队，避免反压设备。
        # 变量说明：self._pcm_queue 表示待写盘和统计的 PCM 帧队列。
        self._pcm_queue = queue.Queue(maxsize=PCM_QUEUE_MAX)
        # 变量说明：self._pcm_thread 表示 PCM 消费线程。
        self._pcm_thread = None
        # 变量说明：self._pcm_stop 表示要求 PCM 消费线程退出的事件。
        self._pcm_stop = threading.Event()
        # 录音模式及本轮统计均归控制器所有，UI只能读取事件快照。
        # 变量说明：self._recording 表示设备 PCM 是否应写入当前录音。
        self._recording = False
        # 变量说明：self._record_aborted 表示本轮录音是否因异常断线中止。
        self._record_aborted = False
        # 变量说明：self._mode 表示当前双通道录音模式。
        self._mode = 1
        # 变量说明：self._started_at 表示本轮录音的单调时钟起点。
        self._started_at = 0.0
        # 变量说明：self._last_metrics_emit 表示上次指标事件的单调时钟时间。
        self._last_metrics_emit = 0.0
        # 变量说明：self.frames 表示已写入的完整 PCM 包数。
        self.frames = 0
        # 变量说明：self.pcm_bytes 表示已写入的 PCM 总字节数。
        self.pcm_bytes = 0
        # 变量说明：self.sequence_gaps 表示检测到的缺失序号总数。
        self.sequence_gaps = 0
        # 变量说明：self.incomplete_packets 表示不完整或无法写入的包数。
        self.incomplete_packets = 0
        # 变量说明：self.last_sequence 表示最近收到的设备包序号。
        self.last_sequence = None
        # 变量说明：self.channel_peaks 表示各声道绝对峰值。
        self.channel_peaks = [
            0,
            0,
        ]
        # 变量说明：self.channel_square_sums 表示各声道样本平方和。
        self.channel_square_sums = [
            0,
            0,
        ]
        # 变量说明：self.channel_samples 表示每个声道累计样本数。
        self.channel_samples = 0
        # 变量说明：self.clip_counts 表示各声道削波样本数。
        self.clip_counts = [
            0,
            0,
        ]
        # 变量说明：self.device_stats 表示设备上报的队列和发送错误统计。
        self.device_stats = {
            "upFrames": 0,
            "sequenceGaps": 0,
            "queueDrops": 0,
            "wsErrors": 0,
        }
        # selected_wav保留用户原文件，playback_wav指向实际HTTP文件；非16k时后者是临时转换文件。
        # 变量说明：self.selected_wav 表示用户选择的原始 WAV 路径。
        self.selected_wav = ""
        # 变量说明：self.playback_wav 表示HTTP 实际提供的 WAV 路径。
        self.playback_wav = ""
        # 变量说明：self._converted_wav 表示控制器生成的临时 WAV 路径。
        self._converted_wav = ""
        # HTTP服务只公开当前随机路径，并累计设备实际下载字节。
        # 变量说明：self.http_path 表示本轮播放专用的随机 HTTP 路径。
        self.http_path = ""
        # 变量说明：self.http_bytes 表示设备已下载的 HTTP 字节数。
        self.http_bytes = 0
        # 变量说明：self._httpd 表示当前 HTTP 服务实例。
        self._httpd = None
        # 变量说明：self._http_thread 表示当前 HTTP 服务线程。
        self._http_thread = None
        # endpoint仅保存0x8FEE确认开启后返回的设备IPv4和端口。
        # 变量说明：self.endpoint 表示设备录音服务的 IP 和端口。
        self.endpoint = None
        # 变量说明：self._device_enabled 表示本轮是否确实用 0x0FEE=1 开启了设备服务。
        # 固件对 0x0FEE=0 的语义是"应答后重启设备"，未开启过就下发会把"关工具"变成一次设备重启。
        self._device_enabled = False
        # 0x0FEE=0 会让设备重启；记下保护期结束时刻，避免重启窗口内发 0x0FEE=1 丢包。
        # 变量说明：self._reboot_guard_until 表示设备重启保护期结束的单调时钟时刻。
        self._reboot_guard_until = 0.0
        # 变量说明：self._current_action 表示当前正在执行的按钮动作名，用于冲突提示。
        self._current_action = ""

    @property
    def connected(self):
        """返回本地是否持有可用WS对象；对象清理由_close_ws统一完成。

        参数：
            self：当前对象实例。

        返回：
            本地是否持有 WebSocket 对象。
        """
        return self._ws is not None

    def _emit(self, kind, **values):
        """从后台线程投递结构化事件，Tk主线程负责消费并更新控件。

        参数：
            self：当前对象实例。
            kind：事件类型。
            **values：事件附加字段。

        返回：
            无返回。
        """
        # 字段说明：kind 保存当前事件类型。
        values["kind"] = kind
        self.events.put(values)

    def run(self, name, function, *args):
        """串行执行按钮动作，避免控制命令交叉。

        参数：
            self：当前对象实例。
            name：按钮动作名称。
            function：要在线程中执行的动作回调。
            *args：依次传给动作回调的位置参数。

        返回：
            无返回；动作在线程中执行。
        """
        def worker():
            """在独立线程执行单个按钮动作，并确保busy事件和动作锁成对释放。

            参数：
                无。
            返回：
                无返回。
            """
            # 动作锁获取失败说明已有完整控制流程运行，拒绝排队可避免状态过期。
            # 条件说明：非阻塞获取动作锁失败时拒绝并发动作。
            if not self._action_lock.acquire(False):
                # 变量说明：running 表示当前占用动作锁的动作名。
                running = self._current_action or "上一个动作"
                self._emit("error", message=f"上一个录音操作（{running}）还没结束，请稍候")
                return
            self._current_action = name
            try:
                self._emit("busy", action=name, active=True)
                function(*args)
            # 异常变量说明：exc 表示当前捕获的异常对象。
            except Exception as exc:
                self._emit("error", message=str(exc))
            finally:
                self._current_action = ""
                self._emit("busy", action=name, active=False)
                self._action_lock.release()
        threading.Thread(
            target=worker,
            name=f"joytool-audio-{name}",
            daemon=True,
        ).start()

    # ---- AT 控制面 ----
    def on_at_response(self, aid, payload):
        """由唯一串口reader投递AT回包；只唤醒当前命令字对应的等待线程。

        参数：
            self：当前对象实例。
            aid：AT 命令字或响应命令字。
            payload：AT 响应或请求负载。

        返回：
            无返回。
        """
        with self._at_lock:
            # 变量说明：waiter 表示单个 AT 或 RPC 请求的响应队列。
            waiter = self._at_waiters.get(aid)
        # 条件说明：找到对应 AT 等待队列时才投递响应。
        if waiter:
            try:
                waiter.put_nowait(bytes(payload))
            except queue.Full:
                # 重复回包不覆盖首个结果，也不能阻塞串口reader。
                pass

    def _at_request(self, aid, payload=b"", timeout=3.0):
        """注册响应等待者后发送AT；超时或发送失败时必定移除等待表项。

        参数：
            self：当前对象实例。
            aid：AT 命令字或响应命令字。
            payload：AT 响应或请求负载；默认值为 b''。
            timeout：等待响应的超时秒数；默认值为 3.0。

        返回：
            设备返回的 AT 响应负载。
        """
        # 变量说明：response_aid 表示请求命令对应的 AT 响应命令字。
        response_aid = aid | AT_RESPONSE_BIT
        # 变量说明：waiter 表示单个 AT 或 RPC 请求的响应队列。
        waiter = queue.Queue(maxsize=1)
        with self._at_lock:
            # 条件说明：同一响应命令字已有等待者时拒绝重复请求。
            if response_aid in self._at_waiters:
                raise RuntimeError(f"AT 0x{aid:04X} 正在等待响应")
            # 字段说明：response_aid 对应当前 AT 请求的响应等待队列。
            self._at_waiters[response_aid] = waiter
        try:
            # 条件说明：串口发送回调返回失败时终止请求。
            if not self.serial_send(aid, payload):
                raise RuntimeError(f"AT 0x{aid:04X} 发送失败")
            try:
                return waiter.get(timeout=timeout)
            # 异常变量说明：exc 表示当前捕获的异常对象。
            except queue.Empty as exc:
                raise TimeoutError(f"AT 0x{response_aid:04X} 响应超时") from exc
        finally:
            with self._at_lock:
                self._at_waiters.pop(response_aid, None)

    def _wait_device_reboot_done(self):
        """0x0FEE=0 会让设备重启；保护期内先等，避免重启窗口内发 0x0FEE=1 丢包。

        参数：
            self：当前对象实例。

        返回：
            无返回。
        """
        # 变量说明：remain_s 表示重启保护期还要等待的秒数。
        remain_s = self._reboot_guard_until - time.monotonic()
        # 条件说明：保护期已过时无需等待。
        if remain_s <= 0:
            return
        self._emit("wifi", text="设备正在重启，请稍候…", ip="--")
        # 条件说明：保护期内按剩余时间等待，确保设备串口和 AT 服务已经起来。
        time.sleep(remain_s)
        self._reboot_guard_until = 0.0

    def connect_device(self):
        """请求设备连接固定测试热点，取得IPv4后开启服务并连接WebSocket。

        参数：
            self：当前对象实例。

        返回：
            无返回。
        """
        self._emit("wifi", text="正在连接 test1…", ip="--")
        try:
            # 0x0FEE=1 可能赶上设备重启窗口，超时后重试一次；最多两轮。
            for attempt in range(2):
                self._wait_device_reboot_done()
                try:
                    # 变量说明：result 表示本轮 0x0FEE 返回的八字节服务状态。
                    result = self._at_request(
                        AT_RECORD_ENABLE,
                        b"\x01",
                        timeout=RECORD_ENABLE_TIMEOUT_S,
                    )
                # 异常变量说明：exc 表示本轮 0x0FEE 开启请求的超时异常。
                except TimeoutError as exc:
                    # 条件说明：第一次超时可能是重启窗口丢包，等设备稳定后重试。
                    if attempt == 0:
                        time.sleep(RECORD_ENABLE_RETRY_GAP_S)
                        continue
                    raise TimeoutError(
                        "设备未响应录音服务开启请求：可能仍在重启，请等 3 秒后重试"
                    ) from exc
                # 设备一旦回应开启就记为已开启，后续任何失败路径都要负责把它关掉。
                self._device_enabled = True
                # 变量说明：endpoint 表示解析得到的设备服务端点。
                endpoint = self._parse_endpoint(result)
                break
            # 变量说明：self.endpoint 表示设备录音服务的 IP 和端口。
            self.endpoint = endpoint
            self._emit("wifi", text=f"test1 已连接 {endpoint[0]}", ip=endpoint[0])
            self._connect_ws(*endpoint)
        except Exception:
            # 服务开启或WS建链任一步失败，都尝试关闭0x0FEE并清空本地端点，避免半连接状态。
            try:
                self._disable_device_service(1.0)
            except Exception:
                # 原始异常优先返回；清理失败由设备侧超时恢复，不覆盖根因。
                pass
            self._close_ws()
            # 变量说明：self.endpoint 表示设备录音服务的 IP 和端口。
            self.endpoint = None
            self._emit("connection", state="disconnected", text="连接失败")
            raise

    @staticmethod
    def _parse_server_status(payload):
        """解析8FEE固定8字节：result、enabled、IPv4网络字节序和大端端口。

        参数：
            payload：AT 响应或请求负载。

        返回：
            result、enabled、IPv4 和端口组成的元组。
        """
        # 条件说明：服务响应不是固定 8 字节时拒绝解析。
        if len(payload) != 8:
            raise RuntimeError(f"8FEE 长度错误：{len(payload)}，应为8")
        return (
            payload[0],
            payload[1],
            socket.inet_ntoa(payload[2:6]),
            int.from_bytes(payload[6:8], "big"),
        )

    @staticmethod
    def _parse_endpoint(payload):
        """仅接受服务已开启且地址完整的8FEE响应，返回可直接建链的(host, port)。

        参数：
            payload：AT 响应或请求负载。

        返回：
            可直接建立连接的 IP 和端口元组。
        """
        # 变量说明：result, enabled, ip, port 表示服务结果码、使能状态、IPv4 和端口。
        result, enabled, ip, port = AudioRecordController._parse_server_status(payload)
        # 条件说明：结果码非零、服务未启用、IP 未分配或端口为零时拒绝端点。
        if result != 0 or enabled != 1 or ip == "0.0.0.0" or port == 0:
            raise RuntimeError(
                f"录音服务未开启：result={result}, enabled={enabled}, {ip}:{port}"
            )
        return ip, port

    def _disable_device_service(self, timeout=1.0):
        """按需以 0x0FEE=0 关闭设备服务，仅本轮确实开启过时才下发。

        固件对 0x0FEE=0 的语义是"应答后重启设备"（见 at_factory.c handle_audio_test_server），
        因此未开启过服务时无条件下发，会把一次普通的退出动作变成设备重启。

        参数：
            self：当前对象实例。
            timeout：等待设备应答的秒数，默认 1.0。

        返回：
            无返回；设备应答不是"已关闭"时抛出 RuntimeError。
        """
        # 条件说明：本轮没有开启过设备服务时无需关闭，直接返回。
        if not self._device_enabled:
            return
        # 先清标志：无论这次关闭是否成功，都不再重复下发关闭。
        self._device_enabled = False
        # 固件收到 0x0FEE=0 后会在应答发完时重启，先记下保护期，避免紧接着进入时丢 0x0FEE=1。
        self._reboot_guard_until = time.monotonic() + DEVICE_REBOOT_GUARD_S
        # 变量说明：result 表示 AT 响应负载或设备结果码。
        result = self._at_request(AT_RECORD_ENABLE, b"\x00", timeout=timeout)
        # 条件说明：响应不是 8 字节、结果码非零或启用位非零时判定关闭失败。
        if len(result) != 8 or result[0] != 0 or result[1] != 0:
            raise RuntimeError("录音测试服务关闭失败")

    def disable_service(self, require_confirm=False):
        """先尽力结束WS业务，再以0x0FEE关闭设备服务；严格模式下把关闭失败返回给配网流程。

        参数：
            self：当前对象实例。
            require_confirm：是否要求设备确认服务已关闭；默认值为 False。

        返回：
            无返回。
        """
        self._orderly_ws_cleanup()
        # 变量说明：at_error 表示关闭设备服务时捕获的异常。
        at_error = None
        try:
            self._disable_device_service(2.0)
        # 异常变量说明：exc 表示当前捕获的异常对象。
        except Exception as exc:
            # 变量说明：at_error 表示关闭设备服务时捕获的异常。
            at_error = exc
        finally:
            # 无论设备是否确认，都释放本地WS/HTTP资源；require_confirm决定是否继续抛错。
            self._close_ws()
            self._stop_http()
            # 变量说明：self.endpoint 表示设备录音服务的 IP 和端口。
            self.endpoint = None
            self._emit("connection", state="disconnected", text="已断开")
        # 条件说明：要求严格确认且已捕获关闭异常时重新抛出异常。
        if require_confirm and at_error:
            raise at_error

    # ---- WebSocket RPC ----
    def _connect_ws(self, host, port):
        """关闭旧连接后同步建立新WS，并启动唯一后台接收线程。

        参数：
            self：当前对象实例。
            host：设备 WebSocket 主机地址。
            port：设备 WebSocket 端口。

        返回：
            无返回。
        """
        self._close_ws()
        # 变量说明：url 表示WebSocket 或 HTTP 访问地址。
        url = f"ws://{host}:{port}/ws"
        self._emit("connection", state="connecting", text=url)
        # 变量说明：self._ws 表示当前 WebSocket 连接。
        self._ws = _websocket().create_connection(
            url,
            timeout=5,
            enable_multithread=True,
        )
        self._ws.settimeout(0.5)
        self._closing.clear()
        # 变量说明：self._ws_thread 表示当前 WebSocket 接收线程。
        self._ws_thread = threading.Thread(
            target=self._ws_reader,
            name="joytool-audio-ws",
            daemon=True,
        )
        self._ws_thread.start()
        self._start_pcm_worker()
        self._emit("connection", state="connected", text=url)

    def _fail_pending(self, reason):
        """连接结束时立即唤醒所有等待中的WS命令。

        参数：
            self：当前对象实例。
            reason：等待失败或文件关闭原因。

        返回：
            无返回。
        """
        with self._pending_lock:
            # 变量说明：waiters 表示当前全部 RPC 等待项快照。
            waiters = list(self._pending.values())
        # 循环变量说明：command, waiter 表示等待项中的 RPC 命令和响应队列。
        for command, waiter in waiters:
            try:
                waiter.put_nowait(
                    {
                        "ok": False,
                        "error": reason,
                        "command": command,
                    }
                )
            except queue.Full:
                pass

    def _enqueue_pcm(self, packet):
        """WS 接收线程只把 PCM 入队，落盘和统计交给独立线程，避免阻塞 recv 造成设备端反压。

        参数：
            self：当前对象实例。
            packet：设备发送的一帧原始 PCM。

        返回：
            无返回。
        """
        try:
            self._pcm_queue.put_nowait(packet)
        # 异常变量说明：queue.Full 表示 PC 侧待处理队列已满。
        except queue.Full:
            self.incomplete_packets += 1

    def _pcm_worker(self):
        """独立消费 PCM 队列：写 WAV、算 RMS/削波；积压时不会阻塞 WS 接收。

        参数：
            self：当前对象实例。

        返回：
            无返回。
        """
        while True:
            # 条件说明：收到停止请求且队列已空时退出消费线程。
            if self._pcm_stop.is_set() and self._pcm_queue.empty():
                break
            try:
                packet = self._pcm_queue.get(timeout=0.1)
            # 异常变量说明：queue.Empty 表示当前没有新帧。
            except queue.Empty:
                continue
            self._consume_pcm(packet)

    def _start_pcm_worker(self):
        """建立新的 PCM 消费线程，旧线程先收干净。

        参数：
            self：当前对象实例。

        返回：
            无返回。
        """
        self._stop_pcm_worker(flush=False)
        # 变量说明：self._pcm_stop 表示要求 PCM 消费线程退出的事件。
        self._pcm_stop = threading.Event()
        # 变量说明：self._pcm_thread 表示 PCM 消费线程。
        self._pcm_thread = threading.Thread(
            target=self._pcm_worker,
            name="joytool-audio-pcm",
            daemon=True,
        )
        self._pcm_thread.start()

    def _clear_pcm_queue(self):
        """丢弃队列里尚未消费的 PCM 帧。

        参数：
            self：当前对象实例。

        返回：
            无返回。
        """
        while True:
            try:
                self._pcm_queue.get_nowait()
            # 异常变量说明：queue.Empty 表示队列已清空。
            except queue.Empty:
                break

    def _stop_pcm_worker(self, flush=True):
        """停止 PCM 消费线程；flush 为真时先把已入队的帧处理完再停。

        参数：
            self：当前对象实例。
            flush：是否先把已入队的帧处理完。

        返回：
            无返回。
        """
        # 变量说明：thread 表示当前 PCM 消费线程。
        thread = self._pcm_thread
        # 条件说明：没有消费线程时不会再有写入者，直接清掉遗留帧。
        if thread is None:
            self._clear_pcm_queue()
            return
        # 条件说明：不要求处理积压时先清空队列，避免关闭文件后还在写。
        if not flush:
            self._clear_pcm_queue()
        self._pcm_stop.set()
        # 条件说明：不是当前线程时等待消费线程退出，保证队列先处理完。
        if thread is not threading.current_thread():
            thread.join(timeout=5.0)
        self._pcm_thread = None
        self._clear_pcm_queue()

    def _ws_reader(self):
        """后台持续接收WS消息；文本走RPC状态，二进制走PCM，退出时只清理自己持有的连接代次。

        参数：
            self：当前对象实例。

        返回：
            无返回。
        """
        # 变量说明：ws 表示当前接收线程持有的 WebSocket 代次。
        ws = self._ws
        try:
            while not self._closing.is_set() and self._ws is ws:
                try:
                    # 变量说明：message 表示WebSocket 接收到的消息。
                    message = ws.recv()
                except _websocket().WebSocketTimeoutException:
                    continue
                # 异常变量说明：exc 表示当前捕获的异常对象。
                except Exception as exc:
                    # 条件说明：控制器未主动关闭连接时才报告接收异常。
                    if not self._closing.is_set():
                        self._emit("error", message=f"WebSocket 断开：{exc}")
                    break
                # 条件说明：消息为 None 或空字符串时结束接收循环。
                if message is None or message == "":
                    break
                # 条件说明：消息为字节串时按 PCM 包处理，否则按文本处理。
                if isinstance(message, bytes):
                    self._enqueue_pcm(message)
                else:
                    self._consume_text(message)
        finally:
            # 旧reader不得清理后来建立的新WS；用对象身份判断当前连接代次。
            # 变量说明：current 表示接收线程是否仍对应当前连接。
            current = self._ws is ws
            # 变量说明：unexpected 表示当前连接是否在非主动关闭时断开。
            unexpected = current and not self._closing.is_set()
            # 条件说明：接收线程仍属于当前连接时才收口共享状态。
            if current:
                self._fail_pending("WebSocket 已断开")
                # 异常断线发生在录音期间时锁存中止状态，禁止把截断WAV标为完整。
                if unexpected and self._recording:
                    # 变量说明：self._record_aborted 表示本轮录音未收到正常停止确认。
                    self._record_aborted = True
                # 变量说明：self._ws 表示当前 WebSocket 连接。
                self._ws = None
                # 变量说明：self._ws_thread 表示当前 WebSocket 接收线程。
                self._ws_thread = None
                self._stop_pcm_worker(flush=True)
                # 变量说明：self._recording 表示设备 PCM 是否应写入当前录音。
                self._recording = False
                self._close_wav("连接断开")
                self._stop_http()
            try:
                ws.close()
            except Exception:
                # 连接可能已由对端关闭，重复close失败不影响本地状态收口。
                pass
            # 条件说明：当前连接发生非主动断开时通知界面。
            if unexpected:
                self._emit("connection", state="disconnected", text="WebSocket 已断开")

    def _consume_text(self, message):
        """校验设备JSON，更新统计事件，并按request_id和command匹配RPC响应。

        参数：
            self：当前对象实例。
            message：WebSocket 收到的文本消息。

        返回：
            无返回。
        """
        try:
            # 变量说明：data 表示当前读取的数据块或解析后的 JSON 对象。
            data = json.loads(message)
        except (TypeError, json.JSONDecodeError):
            self._emit("error", message="收到无效 WebSocket JSON")
            return
        # 变量说明：state 表示设备消息携带的状态字典。
        state = data.get("state", {})
        # 消息必须是event类型且事件名为stats，才把整个消息作为统计数据。
        if data.get("type") == "event" and data.get("event") == "stats":
            # stats表示设备消息携带的统计字典。
            stats = data
        else:
            stats = data.get("stats")
        # 条件说明：统计字段是字典时才读取设备指标。
        if isinstance(stats, dict):
            # 循环变量说明：key 表示正在处理的设备统计字段名。
            for key in ("upFrames", "sequenceGaps", "queueDrops", "wsErrors"):
                # 条件说明：设备统计包含当前字段时才更新该字段。
                if key in stats:
                    # 字段说明：key 对应设备最新上报的统计值。
                    self.device_stats[key] = stats[key]
            # 设备侧序号缺失是统一裸PCM协议的丢帧真值源。
            if "sequenceGaps" in stats:
                # 变量说明：self.sequence_gaps 表示设备检测到的源录音帧缺失数。
                self.sequence_gaps = int(stats["sequenceGaps"])
            # 设备已上传帧数用于替代旧RPCM包内序号显示。
            if "upFrames" in stats:
                # 变量说明：self.last_sequence 表示设备最近成功上传帧的零基序号。
                self.last_sequence = max(0, int(stats["upFrames"]) - 1)
            # 条件说明：当前处于录音状态时刷新指标或先停止录音。
            if self._recording:
                self._emit_metrics()
        # 条件说明：消息类型不是 RPC 响应时按事件处理。
        if data.get("type") != "response":
            # completed/stopped及通用error都可能意味着设备不再读取播放文件；保守释放HTTP监听。
            # 条件说明：消息类型为事件，且事件是完成、停止或错误时关闭 HTTP 服务。
            if (
                data.get("type") == "event"
                and data.get("event") in (
                    "completed",
                    "stopped",
                    "error",
                )
            ):
                self._stop_http()
            self._emit("state", state=state, response=data)
            return
        # 变量说明：required 表示RPC 响应必须包含的字段名集合。
        required = (
            "request_id",
            "command",
            "ok",
            "state",
            "error",
        )
        # 推导变量说明：key 表示正在处理的统计字段名或必需字段名。
        # 条件说明：任一必需字段缺失，或 ok 字段不是布尔值时拒绝响应。
        if (
            any(key not in data for key in required)
            or not isinstance(data.get("ok"), bool)
        ):
            self._emit("error", message="收到不完整的 WebSocket response")
            return
        # 变量说明：request_id 表示RPC 请求的唯一标识。
        request_id = data.get("request_id")
        with self._pending_lock:
            # 变量说明：pending 表示请求编号对应的 RPC 等待项。
            pending = self._pending.get(request_id)
        # 条件说明：存在对应等待项且响应命令与等待命令一致时投递响应。
        if pending and data.get("command") == pending[0]:
            pending[1].put(data)
        self._emit("state", state=data.get("state", {}), response=data)

    def request(self, command, params=None, timeout=5.0):
        """发送带唯一request_id的WS命令，只接受command一致的响应并在超时后删除等待项。

        参数：
            self：当前对象实例。
            command：WebSocket RPC 命令名称。
            params：RPC 参数字典；默认值为 None。
            timeout：等待响应的超时秒数；默认值为 5.0。

        返回：
            设备返回的 RPC 响应字典。
        """
        # 条件说明：未持有 WebSocket 连接时拒绝 RPC 请求或跳过有序清理。
        if not self._ws:
            raise RuntimeError("WebSocket 未连接")
        # 变量说明：request_id 表示RPC 请求的唯一标识。
        request_id = uuid.uuid4().hex
        # 变量说明：waiter 表示单个 AT 或 RPC 请求的响应队列。
        waiter = queue.Queue(maxsize=1)
        with self._pending_lock:
            # 字段说明：request_id 对应当前 RPC 命令及其响应队列。
            self._pending[request_id] = (command, waiter)
        # 变量说明：payload 表示AT 或 RPC 发送负载。
        payload = {
            "request_id": request_id,
            "command": command,
            "params": params or {},
        }
        try:
            with self._ws_send_lock:
                self._ws.send(
                    json.dumps(
                        payload,
                        ensure_ascii=False,
                        separators=(",", ":"),
                    )
                )
            try:
                # 变量说明：response 表示设备返回的 RPC 响应。
                response = waiter.get(timeout=timeout)
            # 异常变量说明：exc 表示当前捕获的异常对象。
            except queue.Empty as exc:
                raise TimeoutError(f"{command} 响应超时") from exc
        finally:
            with self._pending_lock:
                self._pending.pop(request_id, None)
        # 条件说明：响应未明确成功时抛出设备错误。
        if not response.get("ok"):
            raise RuntimeError(response.get("error") or f"{command} 失败")
        return response

    @staticmethod
    def _configure_params(mode):
        """生成网站与JOYTOOL共用的固定MRNN配置。

        参数：
            mode：JOYTOOL选择的底层双通道来源，1为原声加AEC参考，2为原声加AEC输出。

        返回：
            可直接作为configure.params发送的字典。
        """
        return {
            "sample_rate": SAMPLE_RATE,
            "bits_per_sample": SAMPLE_WIDTH * 8,
            "channels": WIRE_CHANNELS,
            "mic_gain": 34,
            "channel_type": "MRNN",
            "joytool_mode": int(mode),
        }

    def enter(self):
        """一键完成固定热点联网、服务开启、WS建链和设备录音态进入。

        参数：
            self：当前对象实例。

        返回：
            无返回。
        """
        # 已连接表示本控制器已经完成进入流程，重复点击直接按成功反馈，避免重复推进设备状态机。
        # 条件说明：本地已持有 WebSocket 连接时按已连接流程处理。
        if self.connected:
            self._emit(
                "state",
                state={},
                response={
                    "ok": True,
                    "command": "configure",
                },
            )
            return
        try:
            self.connect_device()
            self.request("configure", self._configure_params(self._mode))
        except Exception:
            # 进入失败时清理可能已经开启的服务；清理异常不覆盖原始失败原因。
            try:
                self.disable_service()
            except Exception:
                pass
            raise

    def start_recording(self, mode):
        """配置设备双通道模式，先创建本地WAV，再请求设备开始发送PCM。

        参数：
            self：当前对象实例。
            mode：录音双通道模式编号。

        返回：
            无返回。
        """
        # 变量说明：mode 表示规范化后的录音模式编号。
        mode = int(mode)
        # 条件说明：模式编号不在受支持映射中时拒绝录音。
        if mode not in MODE_NAMES:
            raise ValueError("录音模式仅支持1或2")
        # 变量说明：self._mode 表示当前双通道录音模式。
        self._mode = mode
        self.request("configure", self._configure_params(mode))
        self._open_wav(mode)
        # 变量说明：self._recording 表示设备 PCM 是否应写入当前录音。
        self._recording = True
        # 上一轮 stop_recording 会停掉 PCM 消费线程，这里必须重启，否则帧只在队列里堆着。
        self._start_pcm_worker()
        try:
            self.request("start_recording")
        except Exception:
            # 设备未确认启动时关闭刚创建的WAV，避免留下看似成功的空文件。
            # 变量说明：self._recording 表示设备 PCM 是否应写入当前录音。
            self._recording = False
            self._stop_pcm_worker(flush=False)
            self._close_wav("启动失败")
            raise
        self._emit("record", active=True)

    def stop_recording(self):
        """等待设备确认停止后输出最终统计并关闭WAV，返回完整性状态给UI。

        参数：
            self：当前对象实例。

        返回：
            无返回。
        """
        # 变量说明：response 表示设备返回的 RPC 响应。
        response = self.request("stop_recording")
        self._emit_metrics(force=True)
        self._stop_pcm_worker(flush=True)
        # 变量说明：self._recording 表示设备 PCM 是否应写入当前录音。
        self._recording = False
        self._close_wav("停止")
        self._emit(
            "record",
            active=False,
            complete=self._is_complete(),
            state=response.get("state", {}),
        )

    def exit(self):
        """依次停止录音、退出WS模式并关闭0x0FEE服务；本地资源始终释放，设备关闭错误最终上抛。

        参数：
            self：当前对象实例。

        返回：
            无返回。
        """
        # 变量说明：ws_errors 表示退出流程中收集的 WebSocket 异常。
        ws_errors = []
        # 条件说明：当前处于录音状态时刷新指标或先停止录音。
        if self._recording:
            try:
                self.stop_recording()
            # 异常变量说明：exc 表示当前捕获的异常对象。
            except Exception as exc:
                ws_errors.append(exc)
        # 条件说明：持有 WebSocket 连接时执行退出请求或有序清理。
        if self._ws:
            try:
                self.request("exit_recording")
            # 异常变量说明：exc 表示当前捕获的异常对象。
            except Exception as exc:
                ws_errors.append(exc)
        # 变量说明：at_error 表示关闭设备服务时捕获的异常。
        at_error = None
        try:
            self._disable_device_service(2.0)
        # 异常变量说明：exc 表示当前捕获的异常对象。
        except Exception as exc:
            # 变量说明：at_error 表示关闭设备服务时捕获的异常。
            at_error = exc
        finally:
            self._close_ws()
            self._stop_http()
            # 变量说明：self.endpoint 表示设备录音服务的 IP 和端口。
            self.endpoint = None
            self._emit("connection", state="disconnected", text="已断开")
        # 条件说明：已捕获设备服务关闭异常时优先抛出该异常。
        if at_error:
            raise at_error
        # 条件说明：退出期间收集到 WebSocket 异常时抛出最后一个异常。
        if ws_errors:
            raise ws_errors[-1]

    # ---- WAV 录制与序号质量 ----
    def _open_wav(self, mode):
        """创建本轮双通道录音文件并清零全部质量统计；旧文件先安全关闭。

        参数：
            self：当前对象实例。
            mode：录音双通道模式编号。

        返回：
            无返回。
        """
        self._close_wav("切换")
        # 变量说明：wav_dir 表示录音文件保存目录。
        wav_dir = os.path.join(self.app_dir, "wav")
        os.makedirs(wav_dir, exist_ok=True)
        # 变量说明：stamp 表示录音文件名使用的毫秒时间戳。
        stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S_%f")[:-3]
        # 变量说明：self._wav_path 表示当前录音文件路径。
        self._wav_path = os.path.join(wav_dir, f"{stamp}_{MODE_NAMES[mode]}.wav")
        # 变量说明：writer 表示当前创建或摘除的 WAV 写入器。
        writer = wave.open(self._wav_path, "wb")
        writer.setnchannels(CHANNELS)
        writer.setsampwidth(SAMPLE_WIDTH)
        writer.setframerate(SAMPLE_RATE)
        with self._wav_lock:
            # 变量说明：self._wav 表示当前 WAV 写入器。
            self._wav = writer
        # 变量说明：self._record_aborted 表示新录音尚未发生异常中止。
        self._record_aborted = False
        # 变量说明：self._started_at 表示本轮录音的单调时钟起点。
        self._started_at = time.monotonic()
        # 变量说明：self._last_metrics_emit 表示上次指标事件的单调时钟时间。
        self._last_metrics_emit = 0.0
        # 变量说明：self.frames 表示已写入的完整 PCM 包数；self.pcm_bytes 表示 PCM 总字节数。
        # 变量说明：self.sequence_gaps 表示缺失序号总数；self.incomplete_packets 表示不完整包数。
        self.frames = self.pcm_bytes = self.sequence_gaps = self.incomplete_packets = 0
        # 变量说明：self.last_sequence 表示最近收到的设备包序号。
        self.last_sequence = None
        # 变量说明：self.channel_peaks 表示各声道绝对峰值。
        self.channel_peaks = [
            0,
            0,
        ]
        # 变量说明：self.channel_square_sums 表示各声道样本平方和。
        self.channel_square_sums = [
            0,
            0,
        ]
        # 变量说明：self.channel_samples 表示每个声道累计样本数。
        self.channel_samples = 0
        # 变量说明：self.clip_counts 表示各声道削波样本数。
        self.clip_counts = [
            0,
            0,
        ]
        # 变量说明：self.device_stats 表示设备上报的队列和发送错误统计。
        self.device_stats = {
            "upFrames": 0,
            "sequenceGaps": 0,
            "queueDrops": 0,
            "wsErrors": 0,
        }
        self._emit("file", path=self._wav_path)

    def _consume_pcm(self, packet):
        """校验MRNN四通道裸PCM，提取前两个有效声道写入JOYTOOL双通道WAV。

        参数：
            self：当前对象实例。
            packet：设备发送的16kHz、16bit、四通道交织裸PCM。

        返回：
            无返回。
        """
        # 空帧或长度不满足一个MRNN采样组时不写文件并计入不完整帧。
        # 条件说明：包为空，或字节数不能被四通道16位采样组整除时判定不完整。
        if not packet or len(packet) % (WIRE_CHANNELS * WIRE_SAMPLE_BYTES) != 0:
            self.incomplete_packets += 1
            self._emit_metrics()
            return
        # 当前未录音或WAV写入器不存在时拒绝写入收到的PCM。
        # 条件说明：录音标记未开启，或文件已被停止流程关闭时判定帧无效。
        if not self._recording or self._wav is None:
            self.incomplete_packets += 1
            self._emit_metrics()
            return
        # 变量说明：pcm 保存从MRNN每组CH0/CH1提取出的双通道小端PCM。
        pcm = bytearray(len(packet) * CHANNELS // WIRE_CHANNELS)
        # 每个线路采样组依次复制MIC原声和AEC参考/输出，丢弃两个补零声道。
        for source_offset, output_offset in zip(
            range(0, len(packet), WIRE_CHANNELS * WIRE_SAMPLE_BYTES),
            range(0, len(pcm), CHANNELS * SAMPLE_WIDTH),
        ):
            pcm[output_offset:output_offset + CHANNELS * SAMPLE_WIDTH] = packet[
                source_offset:source_offset + CHANNELS * SAMPLE_WIDTH
            ]
        try:
            with self._wav_lock:
                # 条件说明：持锁后写入器已被关闭时停止写入。
                if self._wav is None:
                    self.incomplete_packets += 1
                    return
                self._wav.writeframesraw(pcm)
        # 异常变量说明：exc 表示当前捕获的WAV写入异常。
        except (OSError, wave.Error) as exc:
            self.incomplete_packets += 1
            self._emit("error", message=f"WAV 写入失败：{exc}")
            return
        # 变量说明：samples 表示按有符号16位解析的双通道PCM样本数组。
        samples = array.array("h")
        samples.frombytes(pcm)
        # 条件说明：主机本机字节序不是小端序时交换样本字节序，仅用于数值统计。
        if struct.pack("=H", 1) != struct.pack("<H", 1):
            samples.byteswap()
        # 循环变量说明：channel 表示正在统计的JOYTOOL双通道索引。
        for channel in (0, 1):
            # 变量说明：values 表示当前声道的样本切片。
            values = samples[channel::CHANNELS]
            # 条件说明：当前声道存在样本时才更新电平统计。
            if values:
                # 推导变量说明：value 表示参与峰值、平方和及削波计算的采样值。
                self.channel_peaks[channel] = max(
                    self.channel_peaks[channel],
                    max(abs(value) for value in values),
                )
                # 推导变量说明：value 表示参与当前声道平方和计算的采样值。
                self.channel_square_sums[channel] += sum(value * value for value in values)
                # 推导变量说明：value 表示参与当前声道削波计数的采样值。
                self.clip_counts[channel] += sum(abs(value) >= 32767 for value in values)
        self.channel_samples += len(samples) // CHANNELS
        self.frames += 1
        self.pcm_bytes += len(pcm)
        self._emit_metrics()

    def _emit_metrics(self, force=False):
        """按250ms节流发布PC与设备质量统计；force用于停止时发送最终快照。

        参数：
            self：当前对象实例。
            force：是否忽略节流并立即发布指标；默认值为 False。

        返回：
            无返回。
        """
        # 变量说明：now 表示当前单调时钟时间。
        now = time.monotonic()
        # 条件说明：未要求强制发布，且距上次发布不足 250 毫秒时执行节流。
        if not force and now - self._last_metrics_emit < 0.25:
            return
        # 变量说明：self._last_metrics_emit 表示上次指标事件的单调时钟时间。
        self._last_metrics_emit = now
        # 已记录启动时间时计算有效时长，否则时长为零。
        if self._started_at:
            # elapsed表示本轮指标统计的有效时长。
            elapsed = max(0.001, now - self._started_at)
        else:
            elapsed = 0.0
        # rms保存各声道均方根电平。
        rms = []
        # total表示当前声道累计的样本平方和。
        for total in self.channel_square_sums:
            # 累计样本数非零时计算当前声道均方根，否则电平为零。
            if self.channel_samples:
                # rms_value表示当前声道的均方根电平。
                rms_value = (total / self.channel_samples) ** 0.5
            else:
                rms_value = 0.0
            rms.append(rms_value)
        # 有效时长非零时计算字节速率，否则速率为零。
        if elapsed:
            # byte_rate表示本轮录音的平均PCM字节速率。
            byte_rate = self.pcm_bytes / elapsed
        else:
            byte_rate = 0
        self._emit(
            "metrics",
            frames=self.frames,
            pcm_bytes=self.pcm_bytes,
            seconds=self.pcm_bytes / (SAMPLE_RATE * SAMPLE_WIDTH * CHANNELS),
            rate=byte_rate,
            sequence=self.last_sequence,
            gaps=self.sequence_gaps,
            incomplete=self.incomplete_packets,
            http_bytes=self.http_bytes,
            peaks=list(self.channel_peaks),
            rms=rms,
            clips=list(self.clip_counts),
            queue_drops=self.device_stats.get("queueDrops", 0),
            ws_errors=self.device_stats.get("wsErrors", 0),
            complete=self._is_complete(),
        )

    def _is_complete(self):
        """只有收到数据且设备源序号、包长度、队列和WS发送均无丢失时判定完整。

        参数：
            self：当前对象实例。

        返回：
            本轮录音是否完整。
        """
        return (
            self.frames > 0
            and not self._record_aborted
            and self.sequence_gaps == 0
            and self.incomplete_packets == 0
            and int(self.device_stats.get("queueDrops", 0)) == 0
            and int(self.device_stats.get("wsErrors", 0)) == 0
        )

    def _close_wav(self, reason):
        """在WAV锁内摘除并关闭writer，随后向UI报告文件路径和完整性。

        参数：
            self：当前对象实例。
            reason：等待失败或文件关闭原因。

        返回：
            无返回。
        """
        with self._wav_lock:
            # 解包变量说明：writer 表示摘除的 WAV 写入器；path 表示对应录音路径。
            writer, path = self._wav, self._wav_path
            # 变量说明：self._wav 表示当前 WAV 写入器。
            self._wav = None
            # 变量说明：self._wav_path 表示当前录音文件路径。
            self._wav_path = ""
            # 条件说明：已摘除有效 WAV 写入器时执行关闭或发送关闭事件。
            if writer:
                try:
                    writer.close()
                except (OSError, wave.Error):
                    self.incomplete_packets += 1
        # 条件说明：已摘除有效 WAV 写入器时执行关闭或发送关闭事件。
        if writer:
            self._emit("file_closed", path=path, reason=reason, complete=self._is_complete())

    # ---- HTTP WAV 播放 ----
    @staticmethod
    def validate_wav(path):
        """读取WAV头并接受未压缩16bit单声道PCM；采样率由后续转换统一到16kHz。

        参数：
            path：WAV 文件路径。

        返回：
            包含 WAV 格式和时长信息的字典。
        """
        # 上下文变量说明：source 表示当前打开的 WAV 输入文件。
        with wave.open(path, "rb") as source:
            # 变量说明：info 表示WAV 格式和时长信息字典。
            info = {
                "channels": source.getnchannels(),
                "sample_width": source.getsampwidth(),
                "sample_rate": source.getframerate(),
                "frames": source.getnframes(),
                "compression": source.getcomptype(),
            }
        # 条件说明：WAV 声道数不是 1 时拒绝播放。
        if info["channels"] != 1:
            raise ValueError(
                f"播放仅支持单声道 WAV；当前文件为 {info['channels']} 声道，请先转换为单声道"
            )
        # 条件说明：WAV 压缩类型不是未压缩 PCM 时拒绝播放。
        if info["compression"] != "NONE":
            raise ValueError("播放仅支持未压缩 PCM WAV")
        # 条件说明：WAV 采样宽度不是 16 位时拒绝播放。
        if info["sample_width"] != SAMPLE_WIDTH:
            raise ValueError(
                f"播放仅支持16bit PCM WAV；当前文件为 {info['sample_width'] * 8}bit"
            )
        # 条件说明：WAV 采样率不为正数时拒绝播放。
        if info["sample_rate"] <= 0:
            raise ValueError("WAV 采样率无效")
        # 字段说明：seconds 保存按帧数和采样率计算的播放时长。
        info["seconds"] = info["frames"] / info["sample_rate"]
        return info

    def _cleanup_converted_wav(self):
        """删除控制器创建的临时16kHz文件；原始用户文件永不删除。

        参数：
            self：当前对象实例。

        返回：
            无返回。
        """
        # 变量说明：path 表示当前录音、播放或临时文件路径。
        path = self._converted_wav
        # 变量说明：self._converted_wav 表示控制器生成的临时 WAV 路径。
        self._converted_wav = ""
        # 条件说明：存在临时转换文件路径时尝试删除文件。
        if path:
            try:
                os.remove(path)
            except OSError:
                pass

    @staticmethod
    def _convert_wav_to_16k(path):
        """用线性插值把已校验的16bit单声道PCM转换成设备要求的16kHz临时WAV。

        参数：
            path：WAV 文件路径。

        返回：
            生成的临时 16 kHz WAV 路径。
        """
        # 上下文变量说明：source 表示当前打开的 WAV 输入文件。
        with wave.open(path, "rb") as source:
            # 变量说明：source_rate 表示源 WAV 采样率。
            source_rate = source.getframerate()
            # 变量说明：samples 表示按有符号 16 位解析的 PCM 样本数组。
            samples = array.array("h")
            samples.frombytes(source.readframes(source.getnframes()))
        # 条件说明：主机本机字节序不是小端序时交换样本字节序。
        if struct.pack("=H", 1) != struct.pack("<H", 1):
            samples.byteswap()
        # 变量说明：output_count 表示重采样后的目标样本数。
        output_count = round(len(samples) * SAMPLE_RATE / source_rate)
        # 变量说明：converted 表示重采样后的有符号 16 位样本数组。
        converted = array.array("h")
        # 变量说明：last 表示源样本最后一个有效索引。
        last = len(samples) - 1
        # 以目标采样点映射源位置，在相邻样本间线性插值，保持时长不变。
        # 循环变量说明：index 表示当前目标样本索引。
        for index in range(output_count):
            # 变量说明：position 表示目标样本映射到源采样轴的整数位置。
            position = index * source_rate
            # 变量说明：left 表示线性插值左侧源样本索引。
            left = min(position // SAMPLE_RATE, last)
            # 变量说明：fraction 表示线性插值的余数权重。
            fraction = position % SAMPLE_RATE
            # 变量说明：right 表示线性插值右侧源样本索引。
            right = min(left + 1, last)
            # 变量说明：value 表示当前参与峰值、平方和或插值计算的样本值。
            value = (
                samples[left] * (SAMPLE_RATE - fraction)
                + samples[right] * fraction
            ) // SAMPLE_RATE
            converted.append(value)
        # 条件说明：主机本机字节序不是小端序时交换样本字节序。
        if struct.pack("=H", 1) != struct.pack("<H", 1):
            converted.byteswap()
        # 变量说明：fd, output_path 表示临时文件描述符和路径。
        fd, output_path = tempfile.mkstemp(prefix="joytool_play_", suffix=".wav")
        os.close(fd)
        try:
            # 上下文变量说明：target 表示当前打开的临时 WAV 输出文件。
            with wave.open(output_path, "wb") as target:
                target.setnchannels(1)
                target.setsampwidth(SAMPLE_WIDTH)
                target.setframerate(SAMPLE_RATE)
                target.writeframes(converted.tobytes())
        except Exception:
            try:
                os.remove(output_path)
            except OSError:
                pass
            raise
        return output_path

    def select_wav(self, path):
        """校验用户文件，必要时生成临时16k副本，并把源文件信息通知UI。

        参数：
            self：当前对象实例。
            path：WAV 文件路径。

        返回：
            无返回。
        """
        # HTTP服务存在表示设备可能仍在读取旧文件；先拒绝切换，避免截断播放并泄漏临时文件。
        # 条件说明：HTTP 服务存在时拒绝切换文件或重复播放。
        if self._httpd:
            raise RuntimeError("播放中请先停止，再选择新的 WAV")
        # 变量说明：info 表示WAV 格式和时长信息字典。
        info = self.validate_wav(path)
        self._cleanup_converted_wav()
        # 变量说明：self.selected_wav 表示用户选择的原始 WAV 路径。
        self.selected_wav = os.path.abspath(path)
        # 变量说明：self.playback_wav 表示HTTP 实际提供的 WAV 路径。
        self.playback_wav = self.selected_wav
        # 条件说明：源 WAV 采样率不是 16 kHz 时生成转换文件。
        if info["sample_rate"] != SAMPLE_RATE:
            # 变量说明：self.playback_wav 表示HTTP 实际提供的 WAV 路径。
            self.playback_wav = self._convert_wav_to_16k(self.selected_wav)
            # 变量说明：self._converted_wav 表示控制器生成的临时 WAV 路径。
            self._converted_wav = self.playback_wav
            # 字段说明：converted_rate 保存临时文件的目标采样率。
            info["converted_rate"] = SAMPLE_RATE
        self._emit("play_file", path=self.selected_wav, info=info)

    def play(self, loop):
        """启动仅服务当前WAV的临时HTTP站点，并通过WS把局域网URL交给设备播放。

        参数：
            self：当前对象实例。
            loop：是否循环播放。

        返回：
            无返回。
        """
        # 同一时刻只允许一个HTTP播放源；重复播放会截断设备当前下载并制造旧完成事件。
        # 条件说明：HTTP 服务存在时拒绝切换文件或重复播放。
        if self._httpd:
            raise RuntimeError("正在播放，请先停止")
        # 条件说明：尚未选择 WAV 时拒绝播放。
        if not self.selected_wav:
            raise RuntimeError("请先选择 WAV")
        # 条件说明：设备服务端点未知时拒绝播放。
        if not self.endpoint:
            raise RuntimeError("设备端点未知")
        self._start_http(self.endpoint[0])
        try:
            # 变量说明：lan_ip 表示设备路由对应的本机局域网地址。
            lan_ip = self._lan_ip_for(self.endpoint[0])
            # 变量说明：url 表示WebSocket 或 HTTP 访问地址。
            url = f"http://{lan_ip}:{self._httpd.server_port}{self.http_path}"
            self.request(
                "start_playback",
                {
                    "url": url,
                    "loop": bool(loop),
                },
                timeout=10.0,
            )
        except Exception:
            self._stop_http()
            raise
        self._emit("play", active=True, url=url, loop=bool(loop))

    def stop_playback(self):
        """请求设备停止播放，并在成功或失败后都关闭本地HTTP监听。

        参数：
            self：当前对象实例。

        返回：
            无返回。
        """
        try:
            self.request("stop_playback")
            self._emit("play", active=False)
        finally:
            self._stop_http()

    def _start_http(self, device_ip):
        """在随机端口启动守护HTTP线程，并生成本次播放独占的随机URL路径。

        参数：
            self：当前对象实例。
            device_ip：设备 IPv4 地址。

        返回：
            无返回。
        """
        self._stop_http()
        # 变量说明：self.http_path 表示本轮播放专用的随机 HTTP 路径。
        self.http_path = "/" + uuid.uuid4().hex + ".wav"
        # 变量说明：self.http_bytes 表示设备已下载的 HTTP 字节数。
        self.http_bytes = 0
        # 变量说明：self._httpd 表示当前 HTTP 服务实例。
        self._httpd = http.server.ThreadingHTTPServer(("0.0.0.0", 0), _SelectedWavHandler)
        # 变量说明：self._httpd.daemon_threads 表示请求处理线程随主进程退出。
        self._httpd.daemon_threads = True
        # 变量说明：self._httpd.owner 表示处理请求时使用的控制器实例。
        self._httpd.owner = self
        # 变量说明：self._http_thread 表示当前 HTTP 服务线程。
        self._http_thread = threading.Thread(
            target=self._httpd.serve_forever,
            name="joytool-audio-http",
            daemon=True,
        )
        self._http_thread.start()
        self._emit("http", text=f"0.0.0.0:{self._httpd.server_port}", device_ip=device_ip)

    @staticmethod
    def _lan_ip_for(device_ip):
        """用UDP路由探测获得访问指定设备时采用的本机IPv4，不实际发送数据。

        参数：
            device_ip：设备 IPv4 地址。

        返回：
            设备可访问的本机局域网 IPv4。
        """
        # 变量说明：probe 表示用于路由探测的 UDP 套接字。
        probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            probe.connect((device_ip, 9))
            # 变量说明：address 表示路由探测得到的本机 IPv4。
            address = probe.getsockname()[0]
        finally:
            probe.close()
        # 条件说明：探测地址为空，或属于回环地址时拒绝作为局域网地址。
        if not address or address.startswith("127."):
            raise RuntimeError("无法确定设备可访问的电脑局域网 IPv4")
        return address

    def _stop_http(self):
        """先摘除共享引用再停止HTTP服务并等待线程退出，允许重复调用。

        参数：
            self：当前对象实例。

        返回：
            无返回。
        """
        # 变量说明：server, thread 表示摘除的 HTTP 服务及其线程。
        server, thread = self._httpd, self._http_thread
        # 变量说明：self._httpd 表示当前 HTTP 服务实例；self._http_thread 表示当前 HTTP 服务线程。
        self._httpd = self._http_thread = None
        # 条件说明：已摘除有效 HTTP 服务时执行关闭。
        if server:
            server.shutdown()
            server.server_close()
        # 条件说明：后台线程存在且不是当前线程时等待其退出。
        if thread and thread is not threading.current_thread():
            thread.join(timeout=1.0)

    # ---- 关闭恢复 ----
    def _orderly_ws_cleanup(self):
        """连接正常时逐项等待确认，单项失败仍继续后续恢复。

        参数：
            self：当前对象实例。

        返回：
            无返回。
        """
        # 条件说明：未持有 WebSocket 连接时拒绝 RPC 请求或跳过有序清理。
        if not self._ws:
            return
        # 循环变量说明：command 表示当前执行的清理 RPC 命令。
        for command in ("stop_playback", "stop_recording", "exit_recording"):
            try:
                self.request(command, timeout=1.5)
            except Exception:
                pass
        self._stop_pcm_worker(flush=True)
        # 变量说明：self._recording 表示设备 PCM 是否应写入当前录音。
        self._recording = False
        self._close_wav("连接关闭")

    def _close_ws(self):
        """原子摘除WS及reader引用，关闭连接并唤醒所有等待中的RPC调用。

        参数：
            self：当前对象实例。

        返回：
            无返回。
        """
        self._closing.set()
        # 直接关闭发生在录音期间时锁存异常中止；正常清理已提前清除录音标记。
        if self._recording:
            # 变量说明：self._record_aborted 表示本轮录音未收到正常停止确认。
            self._record_aborted = True
        # 变量说明：ws, thread 表示摘除的 WebSocket 及其接收线程。
        ws, thread = self._ws, self._ws_thread
        # 变量说明：self._ws 表示当前 WebSocket 连接；self._ws_thread 表示当前 WebSocket 接收线程。
        self._ws = self._ws_thread = None
        # 条件说明：已摘除有效 WebSocket 时尝试关闭连接。
        if ws:
            try:
                ws.close()
            except Exception:
                pass
        # 条件说明：后台线程存在且不是当前线程时等待其退出。
        if thread and thread is not threading.current_thread():
            thread.join(timeout=1.0)
        self._stop_pcm_worker(flush=True)
        # 变量说明：self._recording 表示设备 PCM 是否应写入当前录音。
        self._recording = False
        self._close_wav("连接关闭")
        self._fail_pending("WebSocket 已关闭")
        with self._pending_lock:
            self._pending.clear()

    def handle_device_disconnect(self):
        """在 ESP32 串口掉线时立即释放连接并发布离线状态。

        参数：
            self：当前对象实例。
        返回：
            无返回。
        """
        self._close_ws()
        # 变量说明：self.endpoint 表示设备录音服务的 IP 和端口。
        self.endpoint = None
        self._emit("wifi", text="ESP32 已离线", ip="--")
        self._emit("connection", state="disconnected", text="已断开")

    def shutdown(self):
        """程序退出时尽力停止业务并关闭设备服务，最终释放WS、HTTP和临时WAV。

        参数：
            self：当前对象实例。

        返回：
            无返回。
        """
        # 条件说明：持有 WebSocket 连接时执行退出请求或有序清理。
        if self._ws:
            self._orderly_ws_cleanup()
        self._closing.set()
        try:
            # 只在本轮确实开启过设备服务时关闭，避免"关上位机"被固件当成关闭服务而重启设备。
            self._disable_device_service(1.0)
        except Exception:
            # 进程退出不能因设备无响应而阻塞，后续仍释放全部本地资源。
            pass
        self._close_ws()
        self._stop_http()
        self._cleanup_converted_wav()
