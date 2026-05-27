---
name: cias_uart_codec_impl
description: US673串口CIAS codec - 纯opus播放+0x0218本地语音命令
type: project
---

cias_uart_codec已重构为纯opus播放: 删除所有PCM播放/SET_DEC_TYPE切换逻辑, 播放状态简化为IDLE/OPUS/OPUS_DRAINING. WAV提示音通过0x0218(BYLE_CODEC_PLAY_LOCAL_VOICE)命令发文件名给US673本地播放. cias_play_wav_prompt从uri提取文件名(去.wav后缀)发送.
**Why:** PCM打断opus导致帧不连续→多轮对话杂音, 多种修复方案均失败
**How to apply:** 提示音播放不再经过ESP32, US673自行匹配本地语音文件播放