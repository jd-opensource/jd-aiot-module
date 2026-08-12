# -*- coding: utf-8 -*-
"""无头自测: 模拟 client 事件流, 验证 CloudSimApp 的事件处理不抛异常。
注意: 自测会把凭据读写重定向到临时文件, 绝不污染真实 credentials.json。"""
import sys, os, json, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import tkinter as tk
import cloud_sim
import config as cfg_mod

# 隔离凭据文件: 自测期间的 token 事件不会写进真实 credentials.json
cfg_mod.CONFIG_PATH = os.path.join(tempfile.gettempdir(), "cloud_sim_selftest_creds.json")
if os.path.exists(cfg_mod.CONFIG_PATH):
    os.remove(cfg_mod.CONFIG_PATH)

root = tk.Tk()
root.withdraw()
app = cloud_sim.CloudSimApp(root)
root.update()

def ev(**kw):
    try:
        app._handle_event(kw)
    except Exception as e:
        import traceback
        print("!!! EXCEPTION in %s: %s" % (kw.get("summary", kw.get("type")), e))
        traceback.print_exc()

# 连接/会话
ev(type="state", connected=True)
ev(type="token", accessToken="T", botId="BOT123")
ev(type="frame", dir="tx", contentType="EVENT", summary="CLIENT_VOICE_CHAT_UPDATE",
   raw=json.dumps({"contentType": "EVENT", "content": {"eventType": "CLIENT_VOICE_CHAT_UPDATE"}}))
ev(type="frame", dir="rx", contentType="EVENT", summary="SERVER_VOICE_CHAT_UPDATED",
   raw=json.dumps({"code": 200, "contentType": "EVENT",
                   "content": {"eventType": "SERVER_VOICE_CHAT_UPDATED", "eventData": {}}}))
# 发送文字 (模拟 _on_send_text 前半段)
app._reply_inflight = False
app.player.begin()
ev(type="frame", dir="tx", contentType="EVENT", summary="CLIENT_INPUT_TEXT_TO_SPEECH",
   raw=json.dumps({"contentType": "EVENT", "content": {"eventType": "CLIENT_INPUT_TEXT_TO_SPEECH"}}))
# 服务端回执: INTERRUPT (例行) -> AGENT -> TTS_SENTENCE_START -> BINARY -> TTS_COMPLETE -> COMPLETE
ev(type="frame", dir="rx", contentType="EVENT", summary="INTERRUPT",
   raw=json.dumps({"code": 200, "contentType": "EVENT",
                   "content": {"eventType": "INTERRUPT", "eventData": {}}}))
ev(type="frame", dir="rx", contentType="AGENT", summary="AGENT",
   raw=json.dumps({"code": 200, "contentType": "AGENT",
                   "content": {"roundId": "r1", "content": "在吗", "role": None}}))
ev(type="frame", dir="rx", contentType="EVENT", summary="TTS_SENTENCE_START",
   raw=json.dumps({"code": 200, "contentType": "EVENT",
                   "content": {"eventType": "TTS_SENTENCE_START",
                               "eventData": {"text": "在吗", "proactive": False}}}))
ev(type="frame", dir="rx", contentType="BINARY", summary="TTS mp3 3888 bytes",
   raw="<binary 3888 bytes>", data=bytes(range(256)) * 15)
ev(type="frame", dir="rx", contentType="EVENT", summary="TTS_COMPLETE",
   raw=json.dumps({"code": 200, "contentType": "EVENT",
                   "content": {"eventType": "TTS_COMPLETE", "eventData": {}}}))
ev(type="frame", dir="rx", contentType="EVENT", summary="COMPLETE",
   raw=json.dumps({"code": 200, "contentType": "EVENT",
                   "content": {"eventType": "COMPLETE", "eventData": {}}}))
# 退出对话
ev(type="frame", dir="rx", contentType="EVENT", summary="VOICE_CHAT_EXIT_EVENT",
   raw=json.dumps({"code": 200, "contentType": "EVENT",
                   "content": {"eventType": "VOICE_CHAT_EXIT_EVENT", "eventData": {}}}))
# 播书事件流 (url 空 -> 跳过下载, 验证不抛异常)
ev(type="frame", dir="rx", contentType="AUDIO_BOOK", summary="AUDIO_BOOK_PLAY",
   raw=json.dumps({"code": 200, "contentType": "AUDIO_BOOK",
                   "content": {"eventType": "AUDIO_BOOK_PLAY",
                               "eventData": {"bookId": "b1", "chapterId": "c1",
                                             "audioURL": "", "includeTTS": False}}}))
ev(type="frame", dir="rx", contentType="AUDIO_BOOK", summary="AUDIO_BOOK_STOP",
   raw=json.dumps({"code": 200, "contentType": "AUDIO_BOOK",
                   "content": {"eventType": "AUDIO_BOOK_STOP", "eventData": {}}}))
# 断开
try:
    app._on_disconnect()
    print("_on_disconnect OK (joy=None 路径)")
except Exception as e:
    import traceback
    print("!!! EXCEPTION in _on_disconnect:", e)
    traceback.print_exc()

# 合成流程 (模拟: active -> BINARY 收集 -> TTS_COMPLETE 保存 -> 完成)
app._synth_active = True
app._synth_completed = False
app._synth_buf = bytearray()
app._synth_seq = 7
app._synth_queue = []
ev(type="frame", dir="rx", contentType="BINARY", summary="TTS mp3 2048 bytes",
   raw="<binary 2048 bytes>", data=b"\xff" * 2048)
ev(type="frame", dir="rx", contentType="BINARY", summary="TTS mp3 1024 bytes",
   raw="<binary 1024 bytes>", data=b"\xee" * 1024)
ev(type="frame", dir="rx", contentType="EVENT", summary="TTS_COMPLETE",
   raw=json.dumps({"code": 200, "contentType": "EVENT",
                   "content": {"eventType": "TTS_COMPLETE", "eventData": {}}}))
print("合成分流: buf=%d B, active=%s, last_synth=%s"
      % (len(app._synth_buf), app._synth_active, os.path.basename(app._last_synth_path) if app._last_synth_path else "none"))

print("\n===== 对话 Tab =====")
print(app.log_tabs["对话"].get("1.0", "end"))
print("===== 状态 =====")
print("status:", app.status_var.get())
print("chat_ready:", app.chat_ready)
print("player enabled:", app.player.available)
root.destroy()
print("\nSELFTEST DONE")
