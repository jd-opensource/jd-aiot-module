# AV Processor V2 Guide

This document is the detailed usage guide for the `av_processor_v2` component. The top-level `README.md` is intended to remain a high-level overview, while this guide collects the public APIs, configuration structures, usage flows, and the behavior differences between the supported modes.

## 1. What This Component Provides

`av_processor_v2` wraps the audio and video middleware used on ESP platforms into a smaller application-facing API.

Main areas:

- Audio manager initialization
- Audio recording
- Audio feeder playback for externally received streams
- Normal audio playback from URL or file
- Prompt playback for short blocking sounds
- Optional mixer and focus ramp control
- Video capture with one or more sinks
- Video decoding and render callbacks

The component is built on top of middleware such as:

- GMF
- `esp_audio_simple_player`
- `esp_capture`
- `esp_video_codec`

## 2. Public Headers

Main public headers:

- [audio_processor.h](/home/xutao/workspace-20/av_processor_v2/include/audio_processor.h)
- [video_processor.h](/home/xutao/workspace-20/av_processor_v2/include/video_processor.h)
- [av_processor_type.h](/home/xutao/workspace-20/av_processor_v2/include/av_processor_type.h)

## 3. Common Design Notes

### 3.1 Audio and video are independent modules

You can use:

- only audio APIs
- only video APIs
- both together in the same application

### 3.2 Open and close are explicit

Most modules follow a lifecycle like:

1. configure
2. open
3. start or run
4. use
5. stop
6. close

### 3.3 Default macros are the recommended starting point

The component provides several default macros:

- `DEFAULT_AUDIO_MANAGER_CONFIG()`
- `DEFAULT_AUDIO_RECORDER_CONFIG()`
- `DEFAULT_AUDIO_FEEDER_CONFIG()`
- `DEFAULT_AUDIO_PLAY_CONFIG()`
- `DEFAULT_AV_PROCESSOR_AFE_CONFIG()`
- `DEFAULT_AV_PROCESSOR_CUSTOM_CONFIG()`

Recommended workflow:

1. start from a default macro
2. override only the fields your application really needs

### 3.4 Audio implementation variants

The audio module currently supports two selectable implementations through Kconfig:

- `CONFIG_AUDIO_PROCESSOR_IMPL_GMF`
  The full GMF-based implementation for recorder and feeder.
- `CONFIG_AUDIO_PROCESSOR_IMPL_LIGHT`
  Builds [`src/audio_processor_light.c`](/home/xutao/workspace-20/av_processor_v2/src/audio_processor_light.c), keeps the current audio manager and playback path, and replaces recorder and feeder with a lower-memory single-task queue-based design.

The lightweight path is intended for chips without PSRAM, such as ESP32-C3. The recommended reference example is [examples/audio_wn_play_rec](/home/xutao/workspace-20/av_processor_v2/examples/audio_wn_play_rec).

## 4. Audio Module

### 4.1 Audio manager

The audio manager provides the board-level input and output abstraction. It is the common entry point for recorder, playback, feeder, and prompt usage.

Main config type:

- `audio_manager_config_t`

Important fields:

- `play_io`: output callbacks and output audio format used for playback, prompt, feeder, and mixer
- `rec_io`: input callbacks and input audio format used for recorder
- `mic_layout`: microphone layout string for frontend processing

Typical lifecycle:

1. `audio_manager_init()`
2. open the needed audio sub-modules
3. use them
4. close sub-modules
5. `audio_manager_deinit()`

Example:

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

Audio manager API:

- `audio_manager_init(audio_manager_config_t *config)`
- `audio_manager_deinit(void)`

### 4.2 Audio recorder

The recorder is used to capture audio from the configured input path, optionally pass it through a frontend, optionally encode it, and let the application read the output.

Main config type:

- `audio_recorder_config_t`

Important fields:

- `afe_feed_task_config`
- `afe_config`
- `afe_fetch_task_config`
- `recorder_event_cb`
- `recorder_ctx`
- `recorder_task_config`
- `encoder_cfg`

Recorder API:

- `audio_recorder_open(audio_recorder_config_t *config, audio_recorder_handle_t *handle)`
- `audio_recorder_pause(audio_recorder_handle_t handle)`
- `audio_recorder_resume(audio_recorder_handle_t handle)`
- `audio_recorder_get_afe_manager_handle(audio_recorder_handle_t handle, esp_gmf_afe_manager_handle_t *afe_manager_handle)`
- `audio_recorder_get_afe_element_handle(audio_recorder_handle_t handle, esp_gmf_element_handle_t *afe_element_handle)`
- `audio_recorder_close(audio_recorder_handle_t handle)`
- `audio_recorder_read_data(audio_recorder_handle_t handle, uint8_t *data, int data_size)`

Typical usage:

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

#### Recorder modes

The recorder supports different frontend modes through `av_processor_afe_config_t`.

Frontend selection:

- `AV_PROCESSOR_FRONTEND_TYPE_CUSTOM`
- `AV_PROCESSOR_FRONTEND_TYPE_AFE`

##### Mode A: custom frontend path

Use:

- `DEFAULT_AV_PROCESSOR_CUSTOM_CONFIG()`

Current built-in custom feature:

- standalone WakeNet through `AV_PROCESSOR_CUSTOM_FLAG_WAKENET_ENABLE`

If `mode.custom.algo_mask == 0`, the recorder works as a raw or bypass path.

##### Mode B: built-in AFE path

Use:

- `DEFAULT_AV_PROCESSOR_AFE_CONFIG()`

Main built-in AFE flags:

- `AV_PROCESSOR_AFE_FLAG_AI_MODE_WAKEUP`
- `AV_PROCESSOR_AFE_FLAG_AEC_ENABLE`
- `AV_PROCESSOR_AFE_FLAG_NS_ENABLE`
- `AV_PROCESSOR_AFE_FLAG_VAD_ENABLE`
- `AV_PROCESSOR_AFE_FLAG_AGC_ENABLE`
- `AV_PROCESSOR_AFE_FLAG_VCMD_DETECT_ENABLE`

AFE-specific fields:

- `vad_mode`
- `vad_min_speech_ms`
- `vad_min_noise_ms`
- `afe_type`
- `afe_mode`
- `vcmd_timeout_ms`
- `mn_language`
- `wakeup_end_time_ms`
- `wakeup_time_ms`

##### Difference Between `afe` and `custom` in `av_processor_frontend_mode_union_t`

`av_processor_frontend_mode_union_t` is a union. It does not by itself decide which runtime path is used. The real selector is `av_processor_afe_config_t::frontend_type`.

- When `frontend_type == AV_PROCESSOR_FRONTEND_TYPE_AFE`, only `mode.afe` is used
- When `frontend_type == AV_PROCESSOR_FRONTEND_TYPE_CUSTOM`, only `mode.custom` is used
- If `custom` is selected and `mode.custom.algo_mask == 0`, the recorder falls back to the raw `bypass` path

In practical terms:

- `afe` means using the complete `esp-sr` AFE stack as an integrated frontend
- `custom` means using the custom-frontend semantics, which are intended for composing independent `esp-sr` modules such as WakeNet, NS, or VAD

Diagram:

```text
av_processor_afe_config_t
|
+-- frontend_type = AV_PROCESSOR_FRONTEND_TYPE_AFE
|   |
|   +-- read mode.afe
|   +-- build ai_afe frontend
|   +-- enable AEC / NS / VAD / AGC / Wakeup / VCMD as needed
|   `-- recorder runs as AUDIO_RECORDER_FRONTEND_AFE
|
`-- frontend_type = AV_PROCESSOR_FRONTEND_TYPE_CUSTOM
    |
    +-- read mode.custom
    +-- choose independent-module style capabilities
    +-- currently implemented: AV_PROCESSOR_CUSTOM_FLAG_WAKENET_ENABLE
    |   `-- recorder runs as AUDIO_RECORDER_FRONTEND_WN (standalone ai_wn)
    |
    `-- algo_mask == 0
        `-- recorder runs as AUDIO_RECORDER_FRONTEND_BYPASS
```

From the current implementation:

- the selection logic is handled in `recorder_select_frontend()`
- the `AFE` path always goes to built-in `ai_afe`
- the `custom` path currently only recognizes `AV_PROCESSOR_CUSTOM_FLAG_WAKENET_ENABLE`
- if `custom` is selected without WakeNet enabled, it does not build another frontend stack and instead goes straight to `bypass`

So the real distinction is not about one mode being "more advanced" than the other. They are two different integration styles:

- `afe` uses the full built-in `esp-sr` AFE processing chain
- `custom` is the entry point for independent-module composition rather than the full AFE bundle

Configuration focus also differs:

- `mode.afe.algo_mask` uses `av_processor_afe_flag_t`
  to enable internal `ai_afe` features such as `AV_PROCESSOR_AFE_FLAG_AEC_ENABLE`, `AV_PROCESSOR_AFE_FLAG_NS_ENABLE`, and `AV_PROCESSOR_AFE_FLAG_VAD_ENABLE`
- `mode.custom.algo_mask` uses `av_processor_custom_flag_t`
  and semantically describes which capabilities should be enabled in the custom path; in the current implementation only `AV_PROCESSOR_CUSTOM_FLAG_WAKENET_ENABLE` is valid

The event payload type also differs:

- on the `AFE` path, `recorder_event_callback_t::event` is actually `esp_gmf_afe_evt_t *`
- on the `custom + WakeNet` path, `event` is actually `audio_recorder_wn_event_t *`

The resulting processing chains differ too:

- `AFE` uses `recorder_setup_afe_config()` and builds `ai_afe -> rate/ch/bit convert -> encoder`
- `custom + WakeNet` uses `recorder_setup_wn_config()` and builds `ai_wn -> rate/ch/bit convert -> encoder`
- `custom + algo_mask == 0` creates neither `ai_afe` nor `ai_wn` and stays on the raw capture path

In one sentence:

- `afe` = use the complete packaged AFE from `esp-sr`
- `custom` = use independent `esp-sr` modules selectively and compose the capabilities you want

Current implementation boundary:

- in design terms, `custom` is the path meant for modular composition
- in the current code, the only custom capability wired through `mode.custom.algo_mask` is standalone WakeNet
- NS, VAD, and similar independent modules are not yet individually implemented through `mode.custom.algo_mask`

Selection guidance:

- choose `frontend_type = AV_PROCESSOR_FRONTEND_TYPE_AFE` when you need the full frontend stack with AEC, NS, VAD, AGC, wakeup, or voice command detection
- choose `frontend_type = AV_PROCESSOR_FRONTEND_TYPE_CUSTOM` with `AV_PROCESSOR_CUSTOM_FLAG_WAKENET_ENABLE` when you only want standalone WakeNet in the custom path
- choose `frontend_type = AV_PROCESSOR_FRONTEND_TYPE_CUSTOM` with `mode.custom.algo_mask = 0` when you want raw recorder data without built-in frontend processing

Notes:

- do not mix `mode.afe.algo_mask` with `frontend_type = AV_PROCESSOR_FRONTEND_TYPE_CUSTOM`; the implementation rejects this
- `custom` is not yet a fully generic algorithm container in the current implementation; bits other than standalone WakeNet are treated as unsupported
- `ai_wn` currently requires 16 kHz / 16-bit board input

Example:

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

#### Recorder output encoding

Recorder output encoding is controlled by:

- `audio_recorder_config_t::encoder_cfg`

Supported audio formats are defined in [av_processor_type.h](/home/xutao/workspace-20/av_processor_v2/include/av_processor_type.h):

- `AV_PROCESSOR_FORMAT_ID_PCM`
- `AV_PROCESSOR_FORMAT_ID_G711A`
- `AV_PROCESSOR_FORMAT_ID_G711U`
- `AV_PROCESSOR_FORMAT_ID_OPUS`
- `AV_PROCESSOR_FORMAT_ID_AAC`
- `AV_PROCESSOR_FORMAT_ID_MP3`

Relevant config types:

- `av_processor_encoder_config_t`
- `av_processor_pcm_config_t`
- `av_processor_g711_config_t`
- `av_processor_opus_encoder_config_t`
- `av_processor_aac_encoder_config_t`

### 4.3 Audio feeder

The feeder is used when audio data comes from the application side, for example:

- RTC receive path
- network stream receive path
- custom transport receive path

Main config type:

- `audio_feeder_config_t`

Important fields:

- `feeder_task_config`
- `decoder_cfg`
- `feeder_mixer_gain`

Audio feeder API:

- `audio_feeder_open(audio_feeder_config_t *config, audio_feeder_handle_t *handle)`
- `audio_feeder_close(audio_feeder_handle_t handle)`
- `audio_feeder_start(audio_feeder_handle_t handle)`
- `audio_feeder_stop(audio_feeder_handle_t handle)`
- `audio_feeder_feed_data(audio_feeder_handle_t handle, uint8_t *data, int data_size)`

Typical lifecycle:

1. `audio_feeder_open()`
2. `audio_feeder_start()`
3. call `audio_feeder_feed_data()` repeatedly
4. `audio_feeder_stop()`
5. `audio_feeder_close()`

Example:

```c
audio_feeder_handle_t feeder = NULL;
audio_feeder_config_t feeder_cfg = DEFAULT_AUDIO_FEEDER_CONFIG();
ESP_ERROR_CHECK(audio_feeder_open(&feeder_cfg, &feeder));
ESP_ERROR_CHECK(audio_feeder_start(feeder));

ESP_ERROR_CHECK(audio_feeder_feed_data(feeder, pkt, pkt_len));

ESP_ERROR_CHECK(audio_feeder_stop(feeder));
ESP_ERROR_CHECK(audio_feeder_close(feeder));
```

### 4.4 Audio playback

The playback module uses a unified `audio_play_*` API. Short prompt sounds are regular play instances with a higher `audio_play_config_t::priority`.

Main config type:

- `audio_play_config_t`

Important fields:

- `priority`
- `event_cb`
- `event_cb_ctx`
- `task_config`
- `mixer_gain`
- `block_until_done`

Playback API:

- `audio_playback_open(audio_play_config_t *config, audio_play_handle_t *handle)`
- `audio_playback_close(audio_play_handle_t handle)`
- `audio_playback_play(audio_play_handle_t handle, const char *url)`
- `audio_playback_pause(audio_play_handle_t handle)`
- `audio_playback_resume(audio_play_handle_t handle)`
- `audio_playback_stop(audio_play_handle_t handle)`

Normal playback example:

```c
audio_play_handle_t playback = NULL;
audio_play_config_t playback_cfg = DEFAULT_AUDIO_PLAY_CONFIG();
ESP_ERROR_CHECK(audio_playback_open(&playback_cfg, &playback));

ESP_ERROR_CHECK(audio_playback_play(playback, "http://<ip>:<port>/audio.mp3"));

ESP_ERROR_CHECK(audio_playback_stop(playback));
ESP_ERROR_CHECK(audio_playback_close(playback));
```

### 4.5 High-priority playback

Prompt-like sounds use the same `audio_play_*` API and should be configured as high-priority playback.

Behavior notes:

- player priority is controlled by `audio_play_config_t::priority`
- feeder priority is controlled by `audio_feeder_config_t::priority`
- while a higher-priority player is active, lower-priority feeder input is dropped
- `block_until_done` can be set for short synchronous sounds

Example:

```c
audio_play_handle_t prompt = NULL;
audio_play_config_t prompt_cfg = DEFAULT_AUDIO_PLAY_CONFIG();
prompt_cfg.priority = 100;
prompt_cfg.block_until_done = true;
ESP_ERROR_CHECK(audio_playback_open(&prompt_cfg, &prompt));
ESP_ERROR_CHECK(audio_playback_play(prompt, "spiffs://audio.mp3"));
ESP_ERROR_CHECK(audio_playback_close(prompt));
```

### 4.6 Audio mixer and focus control

Mixer APIs:

- `audio_processor_mixer_open(audio_play_handle_t playback, audio_feeder_handle_t feeder)`
- `audio_processor_mixer_close(void)`
- `audio_processor_ramp_control(audio_mixer_focus_mode_t mode)`

Focus modes:

- `AUDIO_MIXER_FOCUS_FEEDER`
- `AUDIO_MIXER_FOCUS_PLAYBACK`
- `AUDIO_MIXER_FOCUS_BALANCED`

Important note:

- mixer control is meaningful only after playback and feeder are both opened

## 5. Video Module

The video module is split into two parts:

- capture
- render

### 5.1 Video capture overview

Video capture wraps `esp_capture` and supports:

- one or more sink outputs
- callback delivery in stream mode
- polling acquire and release in fetch mode
- optional fixed source format and resolution

Main config type:

- `video_capture_config_t`

Important fields:

- `camera_config`
- `source_fixed_format_id`
- `source_fixed_width`
- `source_fixed_height`
- `sink_num`
- `sink_cfg[]`
- `capture_frame_cb`
- `capture_frame_cb_ctx`
- `stream_mode`

Video capture API:

- `video_capture_open(video_capture_config_t *config)`
- `video_capture_start(video_capture_handle_t handle)`
- `video_capture_stop(video_capture_handle_t handle)`
- `video_capture_close(video_capture_handle_t handle)`
- `video_capture_fetch_frame_acquire(video_capture_handle_t handle, int sink_idx, esp_capture_stream_frame_t *frame)`
- `video_capture_fetch_frame_release(video_capture_handle_t handle, int sink_idx, esp_capture_stream_frame_t *frame)`

#### Source fixed fields

Current source fixed fields only control source-side capability selection:

- `source_fixed_format_id`
- `source_fixed_width`
- `source_fixed_height`

Current behavior:

- they do not fix source fps
- source fps is left to the underlying source or negotiation path
- sink output fps is filtered by `sink_cfg[i].video_info.fps`

#### Sink fps behavior

The sink `video_info.fps` field acts as the application-level target output fps.

Important behavior:

- if actual upstream fps is lower than the configured sink fps, frames are not artificially duplicated
- if actual upstream fps is higher than the configured sink fps, frames are filtered down
- the delivered callback timing is event-driven by incoming frames, so the average fps is controlled but the callback intervals are not guaranteed to be perfectly uniform

### 5.2 Video capture modes

#### Mode A: stream mode

Set:

- `stream_mode = true`

Behavior:

- frames are delivered from `capture_frame_cb`
- the application does not manually acquire or release frames
- this is the simplest mode for preview, statistics, and callback-driven processing

Example:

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

#### Mode B: fetch mode

Set:

- `stream_mode = false`

Behavior:

- the application manually acquires frames
- every acquired frame must later be released
- suitable for pull-based processing

Example:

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
/* use frame */
ESP_ERROR_CHECK(video_capture_fetch_frame_release(h, 0, &frame));
```

### 5.3 Multi-sink capture

`video_capture_config_t::sink_num` can be greater than 1, up to `DEFAULT_VID_MAX_PATH`.

Typical multi-sink use cases:

- one MJPEG sink for transport or storage
- one raw sink for local processing
- one high-resolution sink and one lower-bandwidth sink

Important note:

- multiple sinks share the same upstream source path
- total throughput depends on the whole negotiated pipeline
- adding a heavy raw sink and a compressed sink together can reduce the real fps of both

### 5.4 Video render overview

Video render is the decode and callback part of the video module.

Main config type:

- `video_render_config_t`

Important fields:

- `decode_cfg`
- `resolution`
- `decode_cb`
- `decode_cb_ctx`
- `frame_mode`

Video render API:

- `video_render_open(video_render_config_t *config)`
- `video_render_start(video_render_handle_t handle)`
- `video_render_stop(video_render_handle_t handle)`
- `video_render_close(video_render_handle_t handle)`
- `video_render_set_mode(video_render_handle_t handle, bool mode)`
- `video_render_get_image_resolution(video_render_handle_t handle, esp_video_codec_resolution_t *res)`
- `video_render_feed_frame(video_render_handle_t handle, video_frame_t *frame)`

Typical usage:

```c
static void decoded_cb(void *ctx, const uint8_t *data, size_t size)
{
    /* display or post-process decoded frame */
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

#### Render frame mode

`video_render_set_mode()` controls whether the decoder is reopened frame by frame.

Practical meaning:

- `frame_mode = false`: normal stream-style decode flow
- `frame_mode = true`: decode one frame and reset, useful for some frame-based cases

## 6. Audio Format and Codec Types

Public audio format identifiers are defined in [av_processor_type.h](/home/xutao/workspace-20/av_processor_v2/include/av_processor_type.h).

Main enum:

- `av_processor_format_id_t`

Supported values:

- `AV_PROCESSOR_FORMAT_ID_PCM`
- `AV_PROCESSOR_FORMAT_ID_G711A`
- `AV_PROCESSOR_FORMAT_ID_G711U`
- `AV_PROCESSOR_FORMAT_ID_OPUS`
- `AV_PROCESSOR_FORMAT_ID_AAC`
- `AV_PROCESSOR_FORMAT_ID_MP3`

Useful helper macros:

- `AV_PROCESSOR_FOURCC()`
- `AV_PROCESSOR_FOURCC_FMT`
- `AV_PROCESSOR_FOURCC_ARGS()`

## 7. Typical Usage Recipes

### 7.1 Recorder only

Use when you need:

- microphone capture
- frontend processing
- encoded output for upload or storage

Minimal flow:

1. `audio_manager_init()`
2. `audio_recorder_open(..., &recorder)`
3. `audio_recorder_read_data(recorder, ...)`
4. `audio_recorder_close(recorder)`
5. `audio_manager_deinit()`

### 7.2 Playback only

Use when you need:

- local media playback
- HTTP or file playback

Minimal flow:

1. `audio_manager_init()`
2. `audio_playback_open(..., &playback)`
3. `audio_playback_play(playback, ...)`
4. `audio_playback_stop(playback)`
5. `audio_playback_close(playback)`
6. `audio_manager_deinit()`

### 7.3 Receive stream and play it

Use:

- `audio_feeder`

Minimal flow:

1. `audio_manager_init()`
2. `audio_feeder_open(..., &feeder)`
3. `audio_feeder_start(feeder)`
4. feed network data through `audio_feeder_feed_data(feeder, ...)`
5. `audio_feeder_stop(feeder)`
6. `audio_feeder_close(feeder)`
7. `audio_manager_deinit()`

### 7.4 Video preview

Use:

- `video_capture` in stream mode
- optional `video_render` if encoded frames need to be decoded for display

Minimal flow:

1. configure source and sink
2. `video_capture_open()`
3. `video_capture_start()`
4. consume frames in callback
5. `video_capture_stop()`
6. `video_capture_close()`

### 7.5 Encoded video capture plus raw video capture

Use:

- multi-sink video capture

Typical caution:

- a compressed sink plus a large raw sink can reduce actual throughput
- measure the real delivered fps under final configuration

## 8. Example Applications

Relevant examples in this repository:

- [examples/audio_afe](/home/xutao/workspace-20/av_processor_v2/examples/audio_afe)
- [examples/audio_wn](/home/xutao/workspace-20/av_processor_v2/examples/audio_wn)
- [examples/audio_wn_play_rec](/home/xutao/workspace-20/av_processor_v2/examples/audio_wn_play_rec)
  Lightweight wake word + record + feeder playback example for no-PSRAM targets such as ESP32-C3.
- [examples/audio_echo](/home/xutao/workspace-20/av_processor_v2/examples/audio_echo)
- [examples/video_preview](/home/xutao/workspace-20/av_processor_v2/examples/video_preview)
- [examples/video_test](/home/xutao/workspace-20/av_processor_v2/examples/video_test)

## 9. Notes and Pitfalls

### 9.1 OPUS stack size

When using OPUS encoder or decoder, the recorder and feeder task stacks may need to be larger than the basic defaults.

### 9.2 Video fps interpretation

For video capture:

- source fps and sink output fps are not the same concept
- the sink `fps` acts as an application-level output limit
- callback timing follows incoming frames, so average fps is meaningful, but callback intervals may still jitter

### 9.3 Fetch mode frame lifetime

In fetch mode:

- every successful `video_capture_fetch_frame_acquire()` must be paired with `video_capture_fetch_frame_release()`

### 9.4 Prompt priority

Prompt playback is intended for short and responsive sounds. It takes priority over playback and feeder output.

## 10. Quick API Index

### Audio

- `audio_manager_init()`
- `audio_manager_deinit()`
- `audio_recorder_open()`
- `audio_recorder_pause()`
- `audio_recorder_resume()`
- `audio_recorder_get_afe_manager_handle()`
- `audio_recorder_get_afe_element_handle()`
- `audio_recorder_close()`
- `audio_recorder_read_data()`
- `audio_feeder_open()`
- `audio_feeder_close()`
- `audio_feeder_start()`
- `audio_feeder_stop()`
- `audio_feeder_feed_data()`
- `audio_playback_open()`
- `audio_playback_close()`
- `audio_playback_play()`
- `audio_playback_pause()`
- `audio_playback_resume()`
- `audio_playback_stop()`
- `audio_processor_mixer_open()`
- `audio_processor_mixer_close()`
- `audio_processor_ramp_control()`

### Video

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
