---
name: us673_wav_prompt
description: US673适配 - WAV提示音通过CIAS PCM解码播放
type: project
---

WAV提示音播放已适配US673音频芯片。原ADC DAC方式已移除，现通过CIAS串口协议实现。

**实现方式:** `cias_play_wav_prompt()` 在 `cias_uart_codec.c` 中
- 读WAV文件，跳过44字节头，取PCM数据
- SET_DEC_TYPE 切换解码类型为 PCM (0x00000100)
- NET_PLAY_START 通知US673开始播放
- PLAY_DATA_GET 拉取模式下发PCM数据 (fill=WAV_FILL)
- 播完发 PLAY_DATA_END，等 PLAY_TTS_END 或超时
- 最后恢复解码类型为 Opus (0x00100000)

**How to apply:** 提示音播放 `joyinside_player_play_wav_file` -> `app_audio_play_prompt_wav` -> `cias_play_wav_prompt`