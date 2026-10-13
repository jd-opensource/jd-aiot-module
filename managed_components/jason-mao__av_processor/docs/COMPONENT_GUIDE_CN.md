# AV Processor V2 指南

本文档是 `av_processor_v2` 组件的详细使用指南。顶级 `README_CN.md` 旨在保持高层概述，而本指南汇集了公共 API、配置结构、使用流程以及支持模式之间的行为差异。

## 1. 本组件提供的内容

`av_processor_v2` 将 ESP 平台上使用的音频和视频中间件封装成一个较小的面向应用程序的 API。

主要领域：

- 音频管理器初始化
- 音频录制
- 用于调试分析的音频数据 dump（可选）
- 为外部接收流提供音频喂数播放 (Audio Feeder)
- 从 URL 或文件进行常规音频播放
- 短促阻塞声音的高优先级播放
- 可选的混音器和焦点渐变控制
- 支持一个或多个 Sink 的视频捕获
- 视频解码和渲染回调

该组件构建在以下中间件之上：

- GMF
- `esp_audio_simple_player`
- `esp_capture`
- `esp_video_codec`

## 2. 公共头文件

主要公共头文件：

- [audio_processor.h](/home/xutao/workspace-20/av_processor_v2/include/audio_processor.h)
- [video_processor.h](/home/xutao/workspace-20/av_processor_v2/include/video_processor.h)
- [av_processor_type.h](/home/xutao/workspace-20/av_processor_v2/include/av_processor_type.h)

## 3. 通用设计说明

### 3.1 音频和视频是独立的模块

你可以只使用：

- 仅音频 API
- 仅视频 API
- 在同一个应用程序中同时使用两者

### 3.2 显式的打开和关闭

大多数模块遵循如下生命周期：

1. 配置 (configure)
2. 打开 (open)
3. 启动或运行 (start or run)
4. 使用 (use)
5. 停止 (stop)
6. 关闭 (close)

### 3.3 默认宏是推荐的起点

组件提供了几个默认配置宏：

- `DEFAULT_AUDIO_MANAGER_CONFIG()`
- `DEFAULT_AUDIO_RECORDER_CONFIG()`
- `DEFAULT_AUDIO_FEEDER_CONFIG()`
- `DEFAULT_AUDIO_PLAY_CONFIG()`
- `DEFAULT_AV_PROCESSOR_AFE_CONFIG()`
- `DEFAULT_AV_PROCESSOR_CUSTOM_CONFIG()`

推荐的工作流程：

1. 从默认宏开始
2. 仅覆盖应用程序真正需要的字段

### 3.4 音频实现变体

当前音频模块可以通过 Kconfig 选择两套实现：

- `CONFIG_AUDIO_PROCESSOR_IMPL_GMF`
  使用完整的 GMF 版 recorder / feeder 实现。
- `CONFIG_AUDIO_PROCESSOR_IMPL_LIGHT`
  编译 [src/audio_processor_light.c](/home/xutao/workspace-20/av_processor_v2/src/audio_processor_light.c)，保留现有 audio manager 和 playback 路径，把 recorder 和 feeder 换成更省内存的单任务队列式实现。

轻量路径主要面向没有 PSRAM 的芯片，例如 ESP32-C3。推荐参考示例 [examples/audio_wn_play_rec](/home/xutao/workspace-20/av_processor_v2/examples/audio_wn_play_rec)。

### 3.5 各模块通过 Handle 管理实例

当前公共 API 已经统一为“`open` 输出 handle，后续接口显式传入 handle”的设计。

音频模块中的公开 handle 类型包括：

- `audio_recorder_handle_t`
- `audio_play_handle_t`
- `audio_feeder_handle_t`

这意味着：

- 可以同时创建多个同类实例，例如多个 recorder
- `open()` 负责创建模块实例，并通过输出参数返回 handle
- `pause()`、`resume()`、`read()`、`feed()`、`play()`、`close()` 等操作都基于具体 handle 进行
- `close(handle)` 会释放对应实例，调用后该 handle 不应继续使用

## 4. 音频模块

### 4.1 音频管理器 (Audio Manager)

音频管理器提供板级输入和输出抽象。它是录音、播放、喂数和提示音使用的公共入口点。

主要配置类型：

- `audio_manager_config_t`

重要字段：

- `play_io`: 用于播放、提示音、feeder 和 mixer 的输出回调与输出音频格式
- `rec_io`: 用于录音器的输入回调与输入音频格式
- `mic_layout`: 前端处理的麦克风布局字符串

典型生命周期：

1. `audio_manager_init()`
2. 打开所需的音频子模块
3. 使用它们
4. 关闭子模块
5. `audio_manager_deinit()`

示例：

```c
audio_manager_config_t cfg = DEFAULT_AUDIO_MANAGER_CONFIG();
cfg.play_io.write_cb = your_audio_write_cb;
cfg.play_io.write_ctx = your_play_ctx;
cfg.rec_io.read_cb = your_audio_read_cb;
cfg.rec_io.read_ctx = your_rec_ctx;
strcpy(cfg.mic_layout, "RMNM");
audio_manager_config_set_play_io_format(&cfg, 48000, 32, 2);
audio_manager_config_set_rec_io_format(&cfg, 16000, 16, 1);

ESP_ERROR_CHECK(audio_manager_init(&cfg));
```

音频管理器 API：

- `audio_manager_init(audio_manager_config_t *config)`
- `audio_manager_deinit(void)`

### 4.2 音频录制器 (Audio Recorder)

录制器用于从配置的输入路径捕获音频，可选地通过前端处理，可选地进行编码，并让应用程序读取输出。

主要配置类型：

- `audio_recorder_config_t`

重要字段：

- `afe_feed_task_config`
- `afe_config`
- `afe_fetch_task_config`
- `recorder_event_cb`
- `recorder_ctx`
- `recorder_task_config`
- `encoder_cfg`

录制器 API：

- `audio_recorder_open(audio_recorder_config_t *config, audio_recorder_handle_t *handle)`
- `audio_recorder_pause(audio_recorder_handle_t handle)`
- `audio_recorder_resume(audio_recorder_handle_t handle)`
- `audio_recorder_get_afe_manager_handle(audio_recorder_handle_t handle, esp_gmf_afe_manager_handle_t *afe_manager_handle)`
- `audio_recorder_get_afe_element_handle(audio_recorder_handle_t handle, esp_gmf_element_handle_t *afe_element_handle)`
- `audio_recorder_close(audio_recorder_handle_t handle)`
- `audio_recorder_read_data(audio_recorder_handle_t handle, uint8_t *data, int data_size)`

典型用法：

```c
audio_recorder_handle_t recorder = NULL;
audio_recorder_config_t recorder_cfg = DEFAULT_AUDIO_RECORDER_CONFIG();
recorder_cfg.afe_config = DEFAULT_AV_PROCESSOR_CUSTOM_CONFIG();
recorder_cfg.encoder_cfg.format = AV_PROCESSOR_FORMAT_ID_PCM;

ESP_ERROR_CHECK(audio_recorder_open(&recorder_cfg, &recorder));

uint8_t buf[2048];
ESP_ERROR_CHECK(audio_recorder_read_data(recorder, buf, sizeof(buf)));

ESP_ERROR_CHECK(audio_recorder_close(recorder));
```

#### 录制器模式

录制器通过 `av_processor_afe_config_t` 支持不同的前端模式。

前端选择：

- `AV_PROCESSOR_FRONTEND_TYPE_CUSTOM`
- `AV_PROCESSOR_FRONTEND_TYPE_AFE`

##### 模式 A：自定义前端路径

使用：

- `DEFAULT_AV_PROCESSOR_CUSTOM_CONFIG()`

当前内置的自定义功能：

- 通过 `AV_PROCESSOR_CUSTOM_FLAG_WAKENET_ENABLE` 启用的独立 WakeNet

如果 `mode.custom.algo_mask == 0`，录制器工作在原始或旁路 (bypass) 路径。

##### 模式 B：内置 AFE 路径

使用：

- `DEFAULT_AV_PROCESSOR_AFE_CONFIG()`

主要的内置 AFE 标志：

- `AV_PROCESSOR_AFE_FLAG_AI_MODE_WAKEUP`: 唤醒模式
- `AV_PROCESSOR_AFE_FLAG_AEC_ENABLE`: 回声消除
- `AV_PROCESSOR_AFE_FLAG_NS_ENABLE`: 噪声抑制
- `AV_PROCESSOR_AFE_FLAG_VAD_ENABLE`: 语音活动检测
- `AV_PROCESSOR_AFE_FLAG_AGC_ENABLE`: 自动增益控制
- `AV_PROCESSOR_AFE_FLAG_VCMD_DETECT_ENABLE`: 语音命令检测

AFE 特定字段：

- `vad_mode`
- `vad_min_speech_ms`
- `vad_min_noise_ms`
- `afe_type`
- `afe_mode`
- `vcmd_timeout_ms`
- `mn_language`
- `wakeup_end_time_ms`
- `wakeup_time_ms`

##### `av_processor_frontend_mode_union_t` 中 `afe` 和 `custom` 的区别

`av_processor_frontend_mode_union_t` 是一个联合体，本身不决定实际走哪条录音链路；真正的选择开关是 `av_processor_afe_config_t::frontend_type`。

- 当 `frontend_type == AV_PROCESSOR_FRONTEND_TYPE_AFE` 时，只读取 `mode.afe`
- 当 `frontend_type == AV_PROCESSOR_FRONTEND_TYPE_CUSTOM` 时，只读取 `mode.custom`
- 如果选了 `custom` 且 `mode.custom.algo_mask == 0`，最终会退化为原始直通的 `bypass` 路径

可以把它理解成：

- `afe`：直接使用 `esp-sr` 里的整套 `AFE` 能力，也就是把 `ai_afe` 当成一个完整前端来使用
- `custom`：不走整套 `ai_afe`，而是按“单独模块自由组合”的思路使用 `esp-sr` 中的独立能力，例如 `ns`、`wakeup`、`vad` 等

示意图：

```text
av_processor_afe_config_t
|
+-- frontend_type = AV_PROCESSOR_FRONTEND_TYPE_AFE
|   |
|   +-- 读取 mode.afe
|   +-- 构建 ai_afe 前端
|   +-- 可启用 AEC / NS / VAD / AGC / Wakeup / VCMD
|   `-- recorder 运行在 AUDIO_RECORDER_FRONTEND_AFE
|
`-- frontend_type = AV_PROCESSOR_FRONTEND_TYPE_CUSTOM
    |
    +-- 读取 mode.custom
    +-- 按单模块组合思路选择能力
    +-- 当前实现已支持：AV_PROCESSOR_CUSTOM_FLAG_WAKENET_ENABLE
    |   `-- recorder 运行在 AUDIO_RECORDER_FRONTEND_WN（独立 ai_wn）
    |
    `-- algo_mask == 0
        `-- recorder 运行在 AUDIO_RECORDER_FRONTEND_BYPASS
```

从实现上看，这个选择逻辑在 `recorder_select_frontend()` 中完成：

- `AFE` 路径：只要 `frontend_type` 是 `AV_PROCESSOR_FRONTEND_TYPE_AFE`，就会进入内置 `ai_afe`
- `custom` 路径：当前只支持检查 `AV_PROCESSOR_CUSTOM_FLAG_WAKENET_ENABLE`
- `custom` 下如果没有启用 WakeNet，则不是进入另一个“custom AFE”，而是直接走 `bypass`

也就是说，`afe` 和 `custom` 的核心区别不是“谁更高级”，而是它们代表两种不同的前端接入方式：

- `afe` 代表直接接入 `esp-sr` 的整套 `AFE` 处理链，适合需要语音增强、回声消除、VAD、唤醒、命令检测等一整套能力的场景
- `custom` 代表不使用整套 `AFE`，而是以“独立模块拼装”的思路接入前端能力，例如单独启用 `WakeNet`、单独接入 `NS`、`VAD` 等模块，再由应用自己决定如何组合

再具体一点看，两者的配置重点也不同：

- `mode.afe.algo_mask` 使用 `av_processor_afe_flag_t`
  用来打开 `ai_afe` 内部能力，例如 `AV_PROCESSOR_AFE_FLAG_AEC_ENABLE`、`AV_PROCESSOR_AFE_FLAG_NS_ENABLE`、`AV_PROCESSOR_AFE_FLAG_VAD_ENABLE`
- `mode.custom.algo_mask` 使用 `av_processor_custom_flag_t`
  语义上表示“custom 路径下要启用哪些单模块能力”；但就当前实现而言，只有 `AV_PROCESSOR_CUSTOM_FLAG_WAKENET_ENABLE` 一个有效位

两条路径的事件语义也不同：

- `AFE` 路径下，`recorder_event_callback_t` 的 `event` 参数实际是 `esp_gmf_afe_evt_t *`
- `custom + WakeNet` 路径下，`event` 参数实际是 `audio_recorder_wn_event_t *`

对应的处理链也不同：

- `AFE` 路径使用 `recorder_setup_afe_config()` 创建 `ai_afe` 元素，并根据编码格式拼接 `ai_afe -> rate/ch/bit convert -> encoder`
- `custom + WakeNet` 路径使用 `recorder_setup_wn_config()` 创建 `ai_wn` 元素，并拼接 `ai_wn -> rate/ch/bit convert -> encoder`
- `custom + algo_mask == 0` 时，不创建 `ai_afe` 或 `ai_wn`，直接走原始采集路径

如果用一句更直白的话来概括：

- `afe` = 使用 `esp-sr` 中已经打包好的整套 `AFE`
- `custom` = 按需使用 `esp-sr` 中拆开的单独模块，自由决定启用哪些能力、如何组合

不过这里要特别说明当前代码边界：

- 从“设计语义”上，`custom` 可以理解为单模块自由组合入口
- 从“当前实现”上，组件内部真正已经接上的 `custom` 能力只有独立 `WakeNet`
- 也就是说，文档上可以把 `custom` 理解为“面向自由组合的路径”，但这版代码还没有把 `NS`、`VAD` 等单模块都逐个接入 `mode.custom.algo_mask`

选择建议：

- 需要 AEC、NS、VAD、AGC、唤醒、命令词等完整语音前处理时，选 `frontend_type = AV_PROCESSOR_FRONTEND_TYPE_AFE`
- 只想在自定义前端语义下启用独立 WakeNet 时，选 `frontend_type = AV_PROCESSOR_FRONTEND_TYPE_CUSTOM` 并设置 `AV_PROCESSOR_CUSTOM_FLAG_WAKENET_ENABLE`
- 只想保留原始录音数据，不启用任何内置前端时，选 `frontend_type = AV_PROCESSOR_FRONTEND_TYPE_CUSTOM` 且 `mode.custom.algo_mask = 0`

注意事项：

- 不要把 `mode.afe.algo_mask` 和 `frontend_type = AV_PROCESSOR_FRONTEND_TYPE_CUSTOM` 混用；实现会直接报错
- 当前 `custom` 模式在实现上还不是完整的“任意模块组合容器”，除了独立 WakeNet 之外，其余 bit 位都会被视为不支持
- `ai_wn` 当前要求板级输入为 16 kHz / 16-bit，否则会在前端校验阶段返回不支持

示例：

```c
audio_recorder_handle_t recorder = NULL;
audio_recorder_config_t recorder_cfg = DEFAULT_AUDIO_RECORDER_CONFIG();
av_processor_afe_config_t afe_cfg = DEFAULT_AV_PROCESSOR_AFE_CONFIG();

afe_cfg.mode.afe.algo_mask = AV_PROCESSOR_AFE_FLAG_AEC_ENABLE |
                             AV_PROCESSOR_AFE_FLAG_NS_ENABLE |
                             AV_PROCESSOR_AFE_FLAG_VAD_ENABLE |
                             AV_PROCESSOR_AFE_FLAG_AGC_ENABLE;

recorder_cfg.afe_config = afe_cfg;
ESP_ERROR_CHECK(audio_recorder_open(&recorder_cfg, &recorder));
```

#### 录制器输出编码

录制器输出编码由以下字段控制：

- `audio_recorder_config_t::encoder_cfg`

支持的音频格式在 [av_processor_type.h](/home/xutao/workspace-20/av_processor_v2/include/av_processor_type.h) 中定义：

- `AV_PROCESSOR_FORMAT_ID_PCM`
- `AV_PROCESSOR_FORMAT_ID_G711A`
- `AV_PROCESSOR_FORMAT_ID_G711U`
- `AV_PROCESSOR_FORMAT_ID_OPUS`
- `AV_PROCESSOR_FORMAT_ID_AAC`
- `AV_PROCESSOR_FORMAT_ID_MP3`

相关配置类型：

- `av_processor_encoder_config_t`
- `av_processor_pcm_config_t`
- `av_processor_g711_config_t`
- `av_processor_opus_encoder_config_t`
- `av_processor_aac_encoder_config_t`

#### 录音链路 Dump（Media Dump）

`media dump` 是一个面向调试和离线分析的能力，用于把录音链路中的原始音频数据导出出来，便于定位啸叫、回声、饱和、格式不匹配以及 AEC 前后处理效果等问题。

当前实现特点：

- 这是一个通过 `menuconfig` 打开的编译期功能，不是运行时公开 API
- 当前代码实际接入的是音频录制链路，不是通用的视频 dump 接口
- 数据会在首次写入时自动打开 dump 会话，达到设定时长后自动停止

配置入口：

- `Component config` -> `Audio/Video Processor Configuration` -> `Media Dump`

主要配置项：

- `MEDIA_DUMP_ENABLE`：使能 dump 功能，默认关闭
- `MEDIA_DUMP_AUDIO_BEFORE_AEC`：保存 AEC 处理前的麦克风原始音频
- `MEDIA_DUMP_AUDIO_AFTER_AEC`：保存 AEC 处理后的音频
- `MEDIA_DUMP_AUDIO_NONE`：不进行音频 dump
- `MEDIA_DUMP_DURATION_SEC`：dump 持续时长，单位秒，默认 20，范围 1 到 3600
- `MEDIA_DUMP_SINK_SDCARD`：输出到 SD 卡文件
- `CONFIG_MEDIA_DUMP_SDCARD_FILENAME`：SD 卡输出文件路径，默认 `/sdcard/media_dump.bin`
- `MEDIA_DUMP_SINK_UDP`：通过 UDP 发送原始数据
- `CONFIG_MEDIA_DUMP_UDP_IP`：UDP 目标 IP
- `CONFIG_MEDIA_DUMP_UDP_PORT`：UDP 目标端口

抓取点位说明：

- `MEDIA_DUMP_AUDIO_BEFORE_AEC` 适合分析原始麦克风输入，例如底噪、反馈音、输入是否削顶
- `MEDIA_DUMP_AUDIO_AFTER_AEC` 适合分析 AEC/前端处理后的效果，例如回声是否被有效抑制

输出行为说明：

- 选择 SD 卡模式时，数据写入 `CONFIG_MEDIA_DUMP_SDCARD_FILENAME` 指定的文件
- 选择 UDP 模式时，数据会发往 `CONFIG_MEDIA_DUMP_UDP_IP:CONFIG_MEDIA_DUMP_UDP_PORT`
- dump 到达 `MEDIA_DUMP_DURATION_SEC` 后会自动停止，后续写入将被忽略

使用建议：

- 排查“设备播出的声音又被麦克风收回去”的自激、回授问题时，优先抓取 `MEDIA_DUMP_AUDIO_BEFORE_AEC`
- 评估 AEC、NS 等前端处理效果时，抓取 `MEDIA_DUMP_AUDIO_AFTER_AEC`
- 导出的原始数据可以用 Audacity 等工具离线查看波形、频谱和削顶情况
- 使用 SD 卡输出前需要确保文件系统已经正确挂载；使用 UDP 输出前需要确保接收端已启动

### 4.3 音频喂数器 (Audio Feeder)

喂数器用于音频数据来自应用程序端的情况，例如：

- RTC 接收路径
- 网络流接收路径
- 自定义传输接收路径

主要配置类型：

- `audio_feeder_config_t`

重要字段：

- `feeder_task_config`
- `decoder_cfg`
- `feeder_mixer_gain`

音频喂数器 API：

- `audio_feeder_open(audio_feeder_config_t *config, audio_feeder_handle_t *handle)`
- `audio_feeder_close(audio_feeder_handle_t handle)`
- `audio_feeder_start(audio_feeder_handle_t handle)`
- `audio_feeder_stop(audio_feeder_handle_t handle)`
- `audio_feeder_feed_data(audio_feeder_handle_t handle, uint8_t *data, int data_size)`

典型生命周期：

1. `audio_feeder_open()`
2. `audio_feeder_start()`
3. 重复调用 `audio_feeder_feed_data()`
4. `audio_feeder_stop()`
5. `audio_feeder_close()`

示例：

```c
audio_feeder_handle_t feeder = NULL;
audio_feeder_config_t feeder_cfg = DEFAULT_AUDIO_FEEDER_CONFIG();
ESP_ERROR_CHECK(audio_feeder_open(&feeder_cfg, &feeder));
ESP_ERROR_CHECK(audio_feeder_start(feeder));

ESP_ERROR_CHECK(audio_feeder_feed_data(feeder, pkt, pkt_len));

ESP_ERROR_CHECK(audio_feeder_stop(feeder));
ESP_ERROR_CHECK(audio_feeder_close(feeder));
```

### 4.4 音频播放 (Audio Playback)

播放模块统一使用 `audio_play_*` API。提示音不再是独立类型，而是一个更高 `audio_play_config_t::priority` 的普通播放实例。

主要配置类型：

- `audio_play_config_t`

重要字段：

- `priority`
- `event_cb`
- `event_cb_ctx`
- `task_config`
- `mixer_gain`
- `block_until_done`

播放 API：

- `audio_playback_open(audio_play_config_t *config, audio_play_handle_t *handle)`
- `audio_playback_close(audio_play_handle_t handle)`
- `audio_playback_play(audio_play_handle_t handle, const char *url)`
- `audio_playback_pause(audio_play_handle_t handle)`
- `audio_playback_resume(audio_play_handle_t handle)`
- `audio_playback_stop(audio_play_handle_t handle)`

普通播放示例：

```c
audio_play_handle_t playback = NULL;
audio_play_config_t playback_cfg = DEFAULT_AUDIO_PLAY_CONFIG();
ESP_ERROR_CHECK(audio_playback_open(&playback_cfg, &playback));

ESP_ERROR_CHECK(audio_playback_play(playback, "http://<ip>:<port>/audio.mp3"));

ESP_ERROR_CHECK(audio_playback_stop(playback));
ESP_ERROR_CHECK(audio_playback_close(playback));
```

### 4.5 高优先级播放

提示音同样使用 `audio_playback_*` API，通过更高的 priority 表达。

行为注意事项：

- player 优先级由 `audio_play_config_t::priority` 控制
- feeder 优先级由 `audio_feeder_config_t::priority` 控制
- 高优先级 player 活跃时，低优先级 feeder 输入会直接丢弃
- 短提示音可以设置 `block_until_done = true`

示例：

```c
audio_play_handle_t prompt = NULL;
audio_play_config_t prompt_cfg = DEFAULT_AUDIO_PLAY_CONFIG();
prompt_cfg.priority = 100;
prompt_cfg.block_until_done = true;
ESP_ERROR_CHECK(audio_playback_open(&prompt_cfg, &prompt));
ESP_ERROR_CHECK(audio_playback_play(prompt, "spiffs://audio.mp3"));
ESP_ERROR_CHECK(audio_playback_close(prompt));
```

### 4.6 音频混音器和焦点控制

混音器 API：

- `audio_processor_mixer_open(audio_play_handle_t playback, audio_feeder_handle_t feeder)`
- `audio_processor_mixer_close(void)`
- `audio_processor_ramp_control(audio_mixer_focus_mode_t mode)`

焦点模式：

- `AUDIO_MIXER_FOCUS_FEEDER`
- `AUDIO_MIXER_FOCUS_PLAYBACK`
- `AUDIO_MIXER_FOCUS_BALANCED`

重要说明：

- 混音器控制仅在播放和喂数器都已打开后才有意义

## 5. 视频模块

视频模块分为两部分：

- 捕获 (capture)
- 渲染 (render)

### 5.1 视频捕获概述

视频捕获封装了 `esp_capture` 并支持：

- 一个或多个 Sink 输出
- 流模式 (stream mode) 下的回调传递
- 获取模式 (fetch mode) 下的轮询获取和释放
- 可选的固定源格式和分辨率

主要配置类型：

- `video_capture_config_t`

重要字段：

- `camera_config`
- `source_fixed_format_id`
- `source_fixed_width`
- `source_fixed_height`
- `sink_num`
- `sink_cfg[]`
- `capture_frame_cb`
- `capture_frame_cb_ctx`
- `stream_mode`

视频捕获 API：

- `video_capture_open(video_capture_config_t *config)`
- `video_capture_start(video_capture_handle_t handle)`
- `video_capture_stop(video_capture_handle_t handle)`
- `video_capture_close(video_capture_handle_t handle)`
- `video_capture_fetch_frame_acquire(video_capture_handle_t handle, int sink_idx, esp_capture_stream_frame_t *frame)`
- `video_capture_fetch_frame_release(video_capture_handle_t handle, int sink_idx, esp_capture_stream_frame_t *frame)`

#### 源固定字段 (Source fixed fields)

当前的源固定字段仅控制源端的能力选择：

- `source_fixed_format_id`
- `source_fixed_width`
- `source_fixed_height`

当前行为：

- 它们不固定源 FPS
- 源 FPS 留给底层的源或协商路径
- Sink 输出 FPS 由 `sink_cfg[i].video_info.fps` 过滤

#### Sink FPS 行为

Sink `video_info.fps` 字段充当应用程序级别的目标输出 FPS。

重要行为：

- 如果实际的上游 FPS 低于配置的 Sink FPS，帧不会被人为复制
- 如果实际的上游 FPS 高于配置的 Sink FPS，帧将被过滤（丢帧）
- 交付的回调时机是由传入帧事件驱动的，因此平均 FPS 是受控的，但回调间隔不能保证完全均匀

### 5.2 视频捕获模式

#### 模式 A：流模式 (Stream Mode)

设置：

- `stream_mode = true`

行为：

- 帧通过 `capture_frame_cb` 交付
- 应用程序不需要手动获取或释放帧
- 这是预览、统计和回调驱动处理的最简单模式

示例：

```c
static void capture_cb(void *ctx, int sink_idx, esp_capture_stream_frame_t *frame)
{
    ESP_LOGI("app", "sink=%d size=%d pts=%" PRIu32, sink_idx, frame->size, frame->pts);
}

video_capture_config_t cfg = {0};
cfg.camera_config = &your_cam_cfg;
cfg.stream_mode = true;
cfg.capture_frame_cb = capture_cb;
cfg.sink_num = 1;
cfg.sink_cfg[0].video_info.format_id = ESP_CAPTURE_FMT_ID_MJPEG;
cfg.sink_cfg[0].video_info.width = 1024;
cfg.sink_cfg[0].video_info.height = 600;
cfg.sink_cfg[0].video_info.fps = 15;

video_capture_handle_t h = video_capture_open(&cfg);
ESP_ERROR_CHECK(video_capture_start(h));
```

#### 模式 B：获取模式 (Fetch Mode)

设置：

- `stream_mode = false`

行为：

- 应用程序手动获取帧
- 每个获取的帧稍后都必须释放
- 适用于拉取驱动 (pull-based) 的处理

示例：

```c
video_capture_config_t cfg = {0};
cfg.camera_config = &your_cam_cfg;
cfg.stream_mode = false;
cfg.sink_num = 1;
cfg.sink_cfg[0].video_info.format_id = ESP_CAPTURE_FMT_ID_MJPEG;
cfg.sink_cfg[0].video_info.width = 1024;
cfg.sink_cfg[0].video_info.height = 600;
cfg.sink_cfg[0].video_info.fps = 15;

video_capture_handle_t h = video_capture_open(&cfg);
ESP_ERROR_CHECK(video_capture_start(h));

esp_capture_stream_frame_t frame = {
    .stream_type = ESP_CAPTURE_STREAM_TYPE_VIDEO,
};
ESP_ERROR_CHECK(video_capture_fetch_frame_acquire(h, 0, &frame));
/* 使用帧 */
ESP_ERROR_CHECK(video_capture_fetch_frame_release(h, 0, &frame));
```

### 5.3 多 Sink 捕获

`video_capture_config_t::sink_num` 可以大于 1，最高可达 `DEFAULT_VID_MAX_PATH`。

典型的多 Sink 使用场景：

- 一个 MJPEG Sink 用于传输或存储
- 一个原始 Sink 用于本地处理
- 一个高分辨率 Sink 和一个低带宽 Sink

重要说明：

- 多个 Sink 共享同一个上游源路径
- 总吞吐量取决于整个协商好的流水线
- 同时添加一个沉重的原始 Sink 和一个压缩 Sink 可能会降低两者的实际 FPS

### 5.4 视频渲染概述

视频渲染是视频模块的解码和回调部分。

主要配置类型：

- `video_render_config_t`

重要字段：

- `decode_cfg`
- `resolution`
- `decode_cb`
- `decode_cb_ctx`
- `frame_mode`

视频渲染 API：

- `video_render_open(video_render_config_t *config)`
- `video_render_start(video_render_handle_t handle)`
- `video_render_stop(video_render_handle_t handle)`
- `video_render_close(video_render_handle_t handle)`
- `video_render_set_mode(video_render_handle_t handle, bool mode)`
- `video_render_get_image_resolution(video_render_handle_t handle, esp_video_codec_resolution_t *res)`
- `video_render_feed_frame(video_render_handle_t handle, video_frame_t *frame)`

典型用法：

```c
static void decoded_cb(void *ctx, const uint8_t *data, size_t size)
{
    /* 显示或后处理解码后的帧 */
}

video_render_config_t render_cfg = {
    .decode_cb = decoded_cb,
    .resolution = {
        .width = 1024,
        .height = 600,
    },
    .decode_cfg = your_decoder_cfg,
};

video_render_handle_t render = video_render_open(&render_cfg);
ESP_ERROR_CHECK(video_render_start(render));

video_frame_t frame = {
    .data = encoded_data,
    .size = encoded_size,
};
ESP_ERROR_CHECK(video_render_feed_frame(render, &frame));
```

#### 渲染帧模式 (Render frame mode)

`video_render_set_mode()` 控制解码器是否逐帧重新打开。

实际意义：

- `frame_mode = false`: 正常的流式解码流程
- `frame_mode = true`: 解码一帧并重置，对某些基于帧的场景很有用

## 6. 音频格式和编解码类型

公共音频格式标识符在 [av_processor_type.h](/home/xutao/workspace-20/av_processor_v2/include/av_processor_type.h) 中定义。

主要枚举：

- `av_processor_format_id_t`

支持的值：

- `AV_PROCESSOR_FORMAT_ID_PCM`
- `AV_PROCESSOR_FORMAT_ID_G711A`
- `AV_PROCESSOR_FORMAT_ID_G711U`
- `AV_PROCESSOR_FORMAT_ID_OPUS`
- `AV_PROCESSOR_FORMAT_ID_AAC`
- `AV_PROCESSOR_FORMAT_ID_MP3`

有用的辅助宏：

- `AV_PROCESSOR_FOURCC()`
- `AV_PROCESSOR_FOURCC_FMT`
- `AV_PROCESSOR_FOURCC_ARGS()`

## 7. 典型使用方案 (Recipes)

### 7.1 仅录音器

适用于：

- 麦克风捕获
- 前端处理
- 用于上传或存储的编码输出

最小化流程：

1. `audio_manager_init()`
2. `audio_recorder_open(..., &recorder)`
3. `audio_recorder_read_data(recorder, ...)`
4. `audio_recorder_close(recorder)`
5. `audio_manager_deinit()`

### 7.2 仅播放

适用于：

- 本地媒体播放
- HTTP 或文件播放

最小化流程：

1. `audio_manager_init()`
2. `audio_playback_open(..., &playback)`
3. `audio_playback_play(playback, ...)`
4. `audio_playback_stop(playback)`
5. `audio_playback_close(playback)`
6. `audio_manager_deinit()`

### 7.3 接收流并播放

使用：

- `audio_feeder`

最小化流程：

1. `audio_manager_init()`
2. `audio_feeder_open(..., &feeder)`
3. `audio_feeder_start(feeder)`
4. 通过 `audio_feeder_feed_data(feeder, ...)` 输入网络数据
5. `audio_feeder_stop(feeder)`
6. `audio_feeder_close(feeder)`
7. `audio_manager_deinit()`

### 7.4 视频预览

使用：

- 流模式下的 `video_capture`
- 如果需要解码编码帧以供显示，可选 `video_render`

最小化流程：

1. 配置源和 Sink
2. `video_capture_open()`
3. `video_capture_start()`
4. 在回调中消费帧
5. `video_capture_stop()`
6. `video_capture_close()`

### 7.5 编码视频捕获加原始视频捕获

使用：

- 多 Sink 视频捕获

典型注意事项：

- 一个压缩 Sink 加一个大型原始 Sink 可能会降低实际吞吐量
- 在最终配置下衡量真实交付的 FPS

## 8. 示例应用程序

本仓库中的相关示例：

- [examples/audio_afe](/home/xutao/workspace-20/av_processor_v2/examples/audio_afe)
- [examples/audio_wn](/home/xutao/workspace-20/av_processor_v2/examples/audio_wn)
- [examples/audio_wn_play_rec](/home/xutao/workspace-20/av_processor_v2/examples/audio_wn_play_rec)
  轻量级的“唤醒 + 录音 + feeder 播放”示例，适合没有 PSRAM 的芯片，例如 ESP32-C3。
- [examples/audio_echo](/home/xutao/workspace-20/av_processor_v2/examples/audio_echo)
- [examples/video_preview](/home/xutao/workspace-20/av_processor_v2/examples/video_preview)
- [examples/video_test](/home/xutao/workspace-20/av_processor_v2/examples/video_test)

## 9. 注意事项和坑 (Pitfalls)

### 9.1 OPUS 栈大小

使用 OPUS 编码器或解码器时，录音器和喂数器任务栈可能需要比基本默认值更大。

### 9.2 视频 FPS 解释

对于视频捕获：

- 源 FPS 和 Sink 输出 FPS 不是同一个概念
- Sink `fps` 充当应用程序级别的输出限制
- 回调时机跟随传入帧，因此平均 FPS 是有意义的，但回调间隔仍可能有抖动

### 9.3 获取模式下的帧生命周期

在获取模式下：

- 每一个成功的 `video_capture_fetch_frame_acquire()` 必须与 `video_capture_fetch_frame_release()` 配对

### 9.4 提示音优先级

提示音播放旨在用于短促且响应迅速的声音。它的优先级高于播放和喂数器输出。

## 10. 快速 API 索引

### 音频

- `audio_manager_init()`
- `audio_manager_deinit()`
- `audio_recorder_open(..., &handle)`
- `audio_recorder_pause(handle)`
- `audio_recorder_resume(handle)`
- `audio_recorder_get_afe_manager_handle(handle, ...)`
- `audio_recorder_get_afe_element_handle(handle, ...)`
- `audio_recorder_close(handle)`
- `audio_recorder_read_data(handle, ...)`
- `audio_feeder_open(..., &handle)`
- `audio_feeder_close(handle)`
- `audio_feeder_start(handle)`
- `audio_feeder_stop(handle)`
- `audio_feeder_feed_data(handle, ...)`
- `audio_playback_open(..., &handle)`
- `audio_playback_close(handle)`
- `audio_playback_play(handle, ...)`
- `audio_playback_pause(handle)`
- `audio_playback_resume(handle)`
- `audio_playback_stop(handle)`
- `audio_processor_mixer_open(playback, feeder)`
- `audio_processor_mixer_close()`
- `audio_processor_ramp_control()`

### 视频

- `video_capture_open()`
- `video_capture_start()`
- `video_capture_stop()`
- `video_capture_close()`
- `video_capture_fetch_frame_acquire()`
- `video_capture_fetch_frame_release()`
- `video_render_open()`
- `video_render_set_mode()`
- `video_render_close()`
- `video_render_start()`
- `video_render_stop()`
- `video_render_get_image_resolution()`
- `video_render_feed_frame()`
