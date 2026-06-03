---
name: us673_wav_prompt
description: US673提示音播放 - 0x0218本地语音命令方式
type: project
---

WAV提示音通过0x0218(BYLE_CODEC_PLAY_LOCAL_VOICE)命令让US673本地播放, 不经过ESP32音频通路。

**实现方式:** `cias_play_wav_prompt()` 在 `cias_uart_codec.c:181`
- 从uri提取文件名(去.wav后缀)
- 通过 `cias_message_send(BYLE_CODEC_PLAY_LOCAL_VOICE, ...)` 发文件名给US673
- US673自行匹配本地语音资源播放

**Why:** 旧方案PCM打断opus导致帧不连续→多轮对话杂音, 多种修复方案均失败
**How to apply:** 提示音播放链路: `joyinside_player_play_wav_file` -> `app_audio_play_prompt_wav` -> `cias_play_wav_prompt` -> 0x0218命令