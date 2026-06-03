---
name: cias_uart_codec_impl
description: US673串口CIAS codec - 纯opus播放架构
type: project
---

cias_uart_codec为纯opus播放模块, 通过CIAS串口协议(UART2/1Mbps)与US673通信。
播放使用PSRAM环形缓冲区(500KB) + US673拉取模式(PLAY_DATA_GET)下发opus帧。
WAV提示音走0x0218命令, 见us673_wav_prompt记忆。
SET_DEC_TYPE(0x011E)仅用于opus解码类型设置, 不再切换PCM。
**Why:** PCM打断opus导致帧不连续→多轮对话杂音, 已彻底移除PCM通路
**How to apply:** 云端opus播放: `joyinside_cloud_init` -> ws连接 -> `audio_tts_process` -> `cias_play_data_send` -> 环形缓冲 -> PLAY_DATA_GET拉取