# FAQ 与故障排查

> [English](en/faq.md) | 简体中文

本文按 **构建 / 烧录 / 配网 / 云连接 / 音频 / OTA / 性能 / 合规** 八类整理常见问题。
每一条的“现象”都对应仓库代码里真实存在的日志字符串或错误码，可据此在串口日志中直接
定位；未在代码中出现的报错不会被收录。

---

## 1. 概述

| 分类 | 条目 | 典型入口 |
|------|------|----------|
| 构建 | Q1 ~ Q3 | `main/CMakeLists.txt`、`main/idf_component.yml` |
| 烧录 | Q4 ~ Q6 | `main/main.c`、`partitions.csv` |
| 配网 | Q7 ~ Q11 | `main/ble.c`、`components/wifi_manager/` |
| 云连接 | Q12 ~ Q15 | `main/joyinside/` |
| 音频 | Q16 ~ Q19 | `main/audio/audio.c`、`main/hardware/board.c` |
| OTA | Q20 ~ Q21 | `main/ota/ota.c` |
| 性能 | Q22 ~ Q24 | `main/task_monitor.c`、`main/lat_probe.c` |
| 合规 | Q25 ~ Q27 | `tools/compliance/`、`tools/docs/` |

排查前先做两件事：把日志级别调到 debug（控制台 `log_level 1`），并用
`python3 tools/compliance/check_headers.py` 确认工作树未被篡改。

---

## 2. 架构与目录（问题定位路径）

```text
main/
├── main.c                     # app_main、状态机、SPIFFS 挂载、joyinside> 控制台
├── ble.c                      # BLE 配网（保存 ssid/psk 到 NVS）
├── joyinside/                 # WSS 连接、鉴权参数、云端消息解析
│   ├── ws_params.c            # nonce / HMAC / request id
│   ├── jwt.c                  # botid 注册 JWT
│   └── get_params.c           # 云端 token / botid 请求
├── ota/ota.c                  # 模组自身 OTA（HTTP 下载 + MD5 + A/B 分区）
├── audio/audio.c              # 音频管线
└── hardware/board.c           # ES7210 / ES8311 / I2S
components/
└── wifi_manager/wifi_manager.c # WiFi 事件、失败原因分类、重连
```

日志入口：`joyinside_log_info/warn/err`（`components/joyinside_log/`），级别 0~4 与
控制台 `log_level` 参数一致。

---

## 3. 关键数据结构（排障用枚举）

### 3.1 `joyinside_err_t`（`components/joyinside_util/joyinside_err.h`）

| 值 | 名称 | 含义 |
|----|------|------|
| `-1` | `JOYINSIDE_ERR_FAIL` | 通用失败 |
| `0` | `JOYINSIDE_OK` / `JOYINSIDE_ERR_OK` | 成功 |
| `0x101` | `JOYINSIDE_ERR_NO_MEM` | 内存不足 |
| `0x102` | `JOYINSIDE_ERR_INVALID_ARG` | 参数非法 |
| `0x103` | `JOYINSIDE_ERR_INVALID_STATE` | 状态非法 |
| `0x105` | `JOYINSIDE_ERR_NOT_FOUND` | 资源不存在 |
| `0x106` | `JOYINSIDE_ERR_NOT_SUPPORTED` | 不支持 |
| `0x107` | `JOYINSIDE_ERR_TIMEOUT` | 超时 |
| `0x10E` / `0x10F` | `JOYINSIDE_ERR_BUSY` / `JOYINSIDE_ERR_NOT_INIT` | 忙 / 未初始化 |
| `0x111` | `JOYINSIDE_ERR_STORAGE` | 存储错误 |

### 3.2 WiFi 失败码（`components/wifi_manager/wifi_manager.h`）

```c
JOYINSIDE_WIFI_FAIL_CONNECTED = 0x0,
JOYINSIDE_WIFI_FAIL_DISCONNECT = 0x1,
JOYINSIDE_WIFI_FAIL_IP_NOT_FOUND = 0x2,
JOYINSIDE_WIFI_FAIL_WEAK_SIGNAL = 0x3,
JOYINSIDE_WIFI_FAIL_AP_NOT_FOUND,
JOYINSIDE_WIFI_FAIL_AUTH_FAILED,
JOYINSIDE_WIFI_FAIL_CONNECT_FAILED,
JOYINSIDE_WIFI_FAIL_INTERNAL = 0xFF
```

### 3.3 设备信息检查状态（`main/dev_info/dev_info.h`）

```c
typedef enum {
    JOYINSIDE_INFO_STATE_SUCCESS = 0,
    JOYINSIDE_INFO_STATE_NOT_DID,
    JOYINSIDE_INFO_STATE_NOT_WIFI,
    JOYINSIDE_INFO_STATE_NOT_JOYINSIDE_INFO,
    JOYINSIDE_INFO_STATE_NOT_BOTID,
    JOYINSIDE_INFO_STATE_UNKONW = 0xFF,
}info_status_t;
```

`devinfo_check()` 返回 `NOT_WIFI` 时进入 BLE 配网，返回 `SUCCESS` 时直接连 WiFi 与云端。

---

## 4. API 与参数（排障所需入口）

| 用途 | 接口 / 命令 | 说明 |
|------|-------------|------|
| 查版本 | 控制台 `version` | 打印 `FIRM_VERSION` |
| 调日志级别 | 控制台 `log_level 0..4` | 同时写入 KV（`JOYINSIDE_KV_LOG_LEVEL` = `"log_l"`） |
| 查内存/任务 | 控制台 `ps` | `print_mem()` + `print_tasks_info()` |
| 查 WiFi | 控制台 `wifi status` | ip / mask / gateway / mac / rssi |
| 连 WiFi | 控制台 `wifi connect <ssid> [password]` | 直接调用 `wifi_manager_connect()` |
| 写设备三元组 | 控制台 `setpid ...` | 失败会回滚并删除 7 个 KV 键 |
| 触发 TTS | 控制台 `tts <text>` | 云端未连时返回 `tts fail (cloud not connected?)` |
| 恢复出厂 | 控制台 `reset` | 清配置后重启 |
| 查 socket | 自动每 10 s | `print_socket_info()` 输出 `lwip sockets: used=...` |

---

## 5. 流程（故障定位决策树）

```mermaid
flowchart TD
    A[设备异常] --> B{日志能出来吗}
    B -- 否 --> C[检查 USB Serial/JTAG 与 monitor 端口]
    B -- 是 --> D{有 Failed to mount ... SPIFFS}
    D -- 是 --> E[检查 partitions.csv 与 voice/mcu 镜像烧录]
    D -- 否 --> F{提示请配网 / BLE configure timeout}
    F -- 是 --> G[配网类问题 Q7-Q11]
    F -- 否 --> H{有 joyinside / SSL / auth 报错}
    H -- 是 --> I[云连接类问题 Q12-Q15]
    H -- 否 --> J{音频相关报错或缺音频}
    J -- 是 --> K[音频类问题 Q16-Q19]
    J -- 否 --> L{OTA 或内存/时延异常}
    L -- 是 --> M[OTA / 性能类问题 Q20-Q24]
    L -- 否 --> N[合规与文档类问题 Q25-Q27]
```

---

## 6. 配置项（真实取值）

| 配置 | 值 | 位置 |
|------|-----|------|
| BLE 配网超时 | `CONFIG_TIMEOUT_SEC (30*60)` 秒 | `main.c` `ble_config_start()` |
| voice SPIFFS 挂载点 | `/v`，`max_files = 5`，`format_if_mount_failed = false` | `main.c` `flash_mount_init()` |
| mcu SPIFFS 挂载点 | `/mcu`，`max_files = 3`，`format_if_mount_failed = true` | `main.c` `flash_mount_init()` |
| OTA 下载重试 | 最多 4 次，间隔 `4000 ms` | `ota.c` `ota_thread()` |
| 弱信号判定 | `WIFI_REASON_BEACON_TIMEOUT` / `NO_AP_FOUND_IN_RSSI_THRESHOLD` → `wifi rssi <= -75` | `wifi_manager.c` |
| 日志级别默认 | KV `log_l`，未设置时用编译默认 | `main.c` `cmd_log_level` |
| 时延探针 | `CONFIG_TD_ENABLE_DEBUG_LOG`（默认 `n`） | `main/Kconfig.projbuild` |
| 发送阻塞阈值 | `cost > 60000` 微秒 | `audio.c` `recorder_drain_task` |

---

## 7. 典型用法（问题速查）

### 构建类

#### Q1. 编译报 `undefined reference to 'opus_init'` 或 `'udp_recorder_init'`

- **现象**：链接阶段报未定义符号，源码里能看到声明却找不到实现。
- **原因**：`main/CMakeLists.txt` 的 `SRCS` 中 `opus_encodec_decodec.c` 被注释
  （`#"opus_encodec_decodec.c"`），`recorder/udp_recorder.c` 从未列入 `SRCS`；只有
  `INCLUDE_DIRS` 含 `./recorder`，头文件可见 ≠ 参与编译。
- **解决**：不要调用这些接口；确需使用时，把对应 `.c` 加入 `SRCS` 后重新
  `idf.py build`，并为新增路径补充文档与合规头。

#### Q2. 修改 `configs/sdkconfig.vendor.*` 后编译无变化

- **现象**：改了厂商配置，`idf.py build` 后行为不变。
- **原因**：顶层 `CMakeLists.txt` 通过 `SDKCONFIG_DEFAULTS` 叠加
  `sdkconfig.defaults` + `sdkconfig.vendor`；若根目录已有 `sdkconfig`，IDF 不会重新
  叠加 defaults。
- **解决**：删除 `sdkconfig` 后重新构建，或直接使用 `./build_all.sh`（脚本会删除旧
  `sdkconfig` 再编译，并在退出时恢复原始 `sdkconfig.vendor` / `sdkconfig`）。

#### Q3. 编译找不到 `audio_processor.h` 等托管组件头文件

- **现象**：`fatal error: audio_processor.h: No such file or directory`。
- **原因**：`main/idf_component.yml` 声明的 `jason-mao/av_processor: "^0.7.1"` 等依赖
  尚未下载到 `managed_components/`。
- **解决**：联网后执行 `idf.py reconfigure`（或 `idf.py build`）触发组件管理器拉取；
  确认 `managed_components/jason-mao__av_processor/include/` 存在，离线环境需预先
  准备好 `managed_components/`。

### 烧录类

#### Q4. 上电无任何提示音，日志报 `Failed to mount voice SPIFFS`

- **现象**：`Failed to mount voice SPIFFS (<esp_err_to_name 结果>)`，随后所有
  `file://v/d/*.wav` 播放失败。
- **原因**：`voice` 分区镜像未随固件烧入、`CONFIG_VOICE_PATH` 指向的目录为空，或
  分区表中没有 `voice` 标签；注意 voice 分区的 `format_if_mount_failed = false`，
  挂载失败不会自动格式化。
- **解决**：确认 `partitions.csv` 含 `voice, data, spiffs, , 3M`；确认
  `spiffs_create_partition_image(voice ${CONFIG_VOICE_PATH} FLASH_IN_PROJECT)` 已生成
  镜像并执行整片烧录（`idf.py flash` 会一起烧写）；必要时 `idf.py erase-flash` 后重烧。

#### Q5. 日志报 `Failed to mount mcu SPIFFS` 后 MCU 侧文件"消失"

- **现象**：`Failed to mount mcu SPIFFS (...)`，之后 `/mcu` 下内容被清空。
- **原因**：mcu 分区配置为 `format_if_mount_failed = true`，挂载失败会直接格式化该分区。
- **解决**：先确认分区表与镜像正常再上电；若 `/mcu` 内有 MCU 固件或配置，务必先备份，
  不要把 mcu 分区当作可随意重建的临时存储。

#### Q6. 控制台没有任何输出，输入的字符无回显

- **现象**：`idf.py monitor` 看不到 `joyinside>` 提示符。
- **原因**：控制台跑在 USB Serial/JTAG 上（`usb_serial_jtag_driver_install()` +
  `usb_serial_jtag_vfs_use_driver()`），并非 UART0；`console_repl_start()` 也只在
  `run_mode == 0` 时创建。
- **解决**：改用 USB 口连接并选择对应的 `/dev/cu.usbmodem*` 端口；确认设备不是
  `run_mode != 0` 的产测/非工作模式（该模式下 `audio_init(1)` 且不启动 REPL）。

### 配网类

#### Q7. 设备一直提示配网，日志出现 `BLE configure timeout.`

- **现象**：`joyinside_log_err(" BLE configure timeout.")`（注意行首有空格），并播放
  `wifi_connect_failed.wav`。
- **原因**：`ble_config_start()` 创建了 `CONFIG_TIMEOUT_SEC (30*60)` 秒的超时定时器，
  30 分钟内没有完成配网；同时 `system_status_set(JOYINSIDE_SYSYTEM_STATUES_UNKONW)`。
- **解决**：重新触发配网（`reset` 后重启最稳），检查手机/小程序与设备 BLE 广播；
  可用控制台 `wifi connect <ssid> [password]` 手工注入凭据验证 WiFi 本身是否可用。

#### Q8. WiFi 连不上，日志分别出现 `AP not found` / `password error` / `wifi rssi <= -75`

- **现象**：`Wifi disconnect , reason: %d` 之后紧跟上述分类日志。
- **原因**：`wifi_classify_reason()` 按 reason 分类——`WIFI_REASON_NO_AP_FOUND` →
  `AP not found`（`JOYINSIDE_WIFI_FAIL_AP_NOT_FOUND`）；`AUTH_FAIL` /
  `HANDSHAKE_TIMEOUT` / `4WAY_HANDSHAKE_TIMEOUT` → `password error`
  （`JOYINSIDE_WIFI_FAIL_AUTH_FAILED`）；`BEACON_TIMEOUT` /
  `NO_AP_FOUND_IN_RSSI_THRESHOLD` → `wifi rssi <= -75`
  （`JOYINSIDE_WIFI_FAIL_WEAK_SIGNAL`）；其余归 `wifi connect failed`。
- **解决**：`AP not found` 检查 SSID 与 2.4 GHz 频段；`password error` 重输密码；
  弱信号则靠近路由器或改用外置天线方案；需要看原始 reason 时打开 debug 级别。

#### Q9. 已连上 WiFi 但反复断开，日志报 `WIFI timer Can't find the ip, disconnect and retry connect wifi.`

- **现象**：上述错误周期性出现，设备在"已连 / 重连"之间循环。
- **原因**：`wifi_manager` 的定时器在连接超时后仍取不到 IP，主动断开重连。
- **解决**：检查 DHCP 是否可用（路由器地址池耗尽、静态 IP 冲突）；用
  `wifi status` 观察是否拿到 `ip`；必要时重启路由器后重试。

#### Q10. 日志报 `save ssid to nvs failed` 或 `save psk to nvs failed`

- **现象**：配网流程结束但重启后仍是未配网状态。
- **原因**：`main/ble.c` 写 NVS 失败（键 `ssid` / `psk`），常见于 NVS 分区满或键值
  长度超限。
- **解决**：`idf.py erase-flash` 后整片重烧并重新配网；排查是否频繁读写大 key。

#### Q11. 日志出现 `Get device pid in start ble configure.`

- **现象**：进入 BLE 配网时打印该错误，配网广播中的 pid/model 为 0。
- **原因**：KV 中没有 `pid`（`JOYINSIDE_KV_DEV_PID`），`get_info_by_key` 返回失败。
- **解决**：用 `setpid <pid> <appid> <accesskey_id> <accesskey_secret> <vendorid>
  [feature_version] [model_id]` 写入后 `reboot`；写入失败时命令会回滚并打印
  `setpid fail, rolling back`。

### 云连接类

#### Q12. 日志出现 `Invalid authentication configuration`

- **现象**：WSS 建链前打印该错误，无法连接云端。
- **原因**：`ws_params.c` 生成鉴权参数失败——accessKey/secret 缺失，或
  `Unsupported auth version`（仅支持 V2）。
- **解决**：用控制台 `pid` 检查 `accesskey_id` / `accesskey_sec` 是否为空，缺失则用
  `setpid` 补齐；确认产品配置的鉴权版本为 V2。

#### Q13. 日志出现 `Get accesskey_id failed.` / `Get accesskey_secert failed.` / `Get botid failed.`

- **现象**：`joyinside_init()` 阶段连续报错，随后 `The joyinside infomation not init.`
- **原因**：KV 中缺少 `accessKeyID` / `accessKeySecert` / `botid` 等键；注意源码里
  secret 的键名拼写为 `accessKeySecert`。
- **解决**：`setpid` 写入三元组后重启；`botid` 由云端注册流程写入，若一直失败需检查
  `jwt.c`（`did or device_token is null`）与设备证书是否已下发。

#### Q14. 日志出现 `WebSocket error event` 与 `SSL err:` / `SSL mbedtls err:`

- **现象**：`SSL err: %d`、`SSL mbedtls err: %d`、`SSL mbedtls flags: 0x%x` 后连接断开。
- **原因**：TLS 层失败——系统时间未校准导致证书有效期校验失败（`ntp_init()` 未完成）、
  证书链不完整或网络被中间设备阻断。
- **解决**：确认已联网且 NTP 成功拿到时间后再重试；检查设备证书是否写入；用
  `wifi status` 确认 DNS/网关可达。

#### Q15. 日志出现 `The joyinside infomation not init.`

- **现象**：调用云端接口（如控制台 `tts`）时报该错误并返回失败。
- **原因**：`joyinside_init()` 未成功（前置 KV 缺失、`joyinside` 句柄申请失败、WSS
  客户端创建失败），后续接口全部短路。
- **解决**：按 Q13 补齐配置；若日志同时出现 `Create joyinside websocket error.` 或
  `OOM at alloc joyinside handler.`，先解决内存问题再重试。

### 音频类

#### Q16. 说唤醒词完全没反应，日志里没有 `AFE event: WAKEUP_START`

- **现象**：无声、无事件，串口无 AFE 事件日志。
- **原因**：AFE 的唤醒能力由 `algo_mask` 的 `AV_PROCESSOR_AFE_FLAG_AI_MODE_WAKEUP`
  控制；唤醒词由 `main/Kconfig.projbuild` 中厂商 `config` 的 `select SR_WN_*` 决定，
  模型与唤醒词不匹配时永远检不出。
- **解决**：确认当前厂商配置与预期唤醒词一致（如 `VENDOR_DEFAULT` 使用
  `SR_WN_WN9_NIHAODONGDONG_TTS2`、`VENDOR_HAOTAITAI` 使用
  `SR_WN_WN9L_XIAO3HAO3XIAO3HAO3V1`）；确认 `voice_wakeup_get()` 未被关闭
  （KV `vw`）。

#### Q17. 日志报 `audio_recorder_open failed` 或 `audio_manager_init failed`

- **现象**：`audio init success.` 之前中断，`audio_finish()` 被调用。
- **原因**：AFE 模型未打包、PSRAM 不足，或 I2S/编解码器未就绪；`afe_feed_task_config`
  栈已开到 `128*1024` 且位于 PSRAM。
- **解决**：先确认 `board_init()` 没有报 `i2s_new_channel error` /
  `es8311_codec_new return nullptr.`；再检查 PSRAM 余量与 `model` 分区挂载情况。

#### Q18. 唤醒后能听到应答音，但随后没有声音（TTS 不播）

- **现象**：`app_audio_play_prompt_wav()` 正常，云端 TTS 无输出。
- **原因**：输出被开关关闭——`tts_play_task` 与 `pcm_output_cb` 都以
  `audio_enable_get() && speaker_enable_get()` 作为打开条件；对应 KV 为 `ae` / `se`。
  另外 `prompt_play_event_cb` 在提示音结束时主动 `board_enable_output(false)`。
- **解决**：检查 KV `ae`/`se` 是否为 true；确认 `board_enable_output(true)` 在首包
  下行数据到达时被执行；必要时看 `lwip sockets` 与 `rb_bytes_filled` 判断是播放侧
  还是下行侧问题。

#### Q19. 播放提示音后喇叭静音

- **现象**：提示音播完就没有声音，直到下一次 TTS 才恢复。
- **原因**：`prompt_play_event_cb` 在 `AUDIO_PLAY_STATE_FINISHED` / `STOPPED` /
  `ERROR` 时执行 `board_enable_output(false)`，属于预期行为。
- **解决**：若播放链路本身正常，等待下一次 TTS 自动恢复；若始终不恢复，检查
  `tts_play_task` 是否在取到数据后调用了 `board_enable_output(true)`。

### OTA 类

#### Q20. OTA 失败，日志报 `MD5 verification failed`

- **现象**：下载完成但校验失败，日志同时打印 `Expected MD5:` 与 `Calculated MD5:`。
- **原因**：云端下发的 MD5 与实际镜像不一致（传输损坏、镜像本身就是别的版本）。
- **解决**：核对云端下发的镜像大小与 MD5；重试仍失败则更换升级包。日志随后会打印
  `MD5 verification failed, aborting OTA` 并 `esp_ota_abort()`。

#### Q21. 日志报 `ota retry_cnt(4) max, fail`

- **现象**：`ota fail, retry(%d) next 4000 ms interval` 连续出现 3 次后放弃。
- **原因**：HTTP 断点续传重试次数达上限（`retry_cnt >= 4`），多为网络不稳或服务端
  不支持 Range 续传。
- **解决**：改善网络后重试；检查服务端是否支持按 `_download_size` 偏移续传；同时
  关注 `esp_ota_end err(%d)` 与 `esp_ota_set_boot_partition fail, ret(%d)`
  （写 flash 或切换启动分区失败，需检查分区表与剩余空间）。

### 性能类

#### Q22. 日志频繁出现 `OOM at alloc ...`

- **现象**：如 `OOM at alloc audio message handler`、`OOM at alloc get info`、
  `OOM at alloc joyinside handler.`、`OOM at alloc decode buffer int PSRAM.`。
- **原因**：对应结构体申请失败，通常是内部 RAM 或 PSRAM 余量不足；音频/云端模块多数
  申请已放在 PSRAM，内部 RAM 紧张时更容易在 WiFi/BLE/AFE 相关路径上爆。
- **解决**：用控制台 `ps` 观察内部 RAM 与最大连续块；关闭非必需特性（如调试构建的
  `AV_PROCESSOR_AFE_FLAG_VAD_ENABLE` 会在内部 DRAM 额外实例化 WebRTC VAD 并与 BLE
  controller 争用）；减少同时打开的 socket 与文件。

#### Q23. 运行一段时间后网络异常，`print_socket_info()` 的 `used` 持续增长

- **现象**：`lwip sockets: used=%d/%d (tcp=%d udp=%d other=%d)` 中 `used` 单调上升。
- **原因**：socket/fd 泄漏；上限为 `CONFIG_LWIP_MAX_SOCKETS`（32）。
- **解决**：用 `used_fds=[...]` 对照业务模块（WSS、UDP 邻近唤醒、HTTP 下载）是否成对
  调用 open/close；`wifi_manager_stop()` 会调用 `udp_sender_close()`，注意重连路径
  是否重复 open。

#### Q24. 时延探针报 `[LAT] t%u SEND_SLOW cost=%dms`

- **现象**：调试构建下该告警出现，本轮 X 明显偏大。
- **原因**：`joyinside_ws_write_bin()` 写入耗时 `> 60000` 微秒，说明 TCP 发送缓冲
  积压（bufferbloat），阻塞在发送侧而非云端。
- **解决**：该轮数据不可归因于云端；检查上行带宽、AP 负载与 RSSI，必要时降低并发
  或提高网络质量后重测。

### 合规类

#### Q25. 合规检查脚本报缺 SPDX 头或敏感内容

- **现象**：`python3 tools/compliance/check_headers.py` 输出
  `[SPDX 版权头] n 项失败` 或 `[敏感/禁用内容] n 项失败`，退出码 1。
- **原因**：新增文件未带 `SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.` 与
  `SPDX-License-Identifier: GPL-2.0-only`；或文件里出现内网域名/地址、
  "All rights reserved"。
- **解决**：执行 `python3 tools/compliance/add_license_headers.py` 自动补齐（可用
  `--dry-run` 预演）；把敏感地址替换为公开地址或删除；第三方代码应位于脚本的
  `THIRD_PARTY_DIRS` 内。

#### Q26. 合规检查报 `NOTICE 未列明第三方组件`

- **现象**：`[NOTICE 覆盖] n 项失败`，指出某个组件未在 `NOTICE` 中出现。
- **原因**：新增或升级了第三方组件，未同步 `NOTICE`。
- **解决**：在 `NOTICE` 中补充组件名、版本、许可证与上游地址，并同步
  `docs/third-party.md`、`docs/en/third-party.md` 与 `LICENSES/`。

#### Q27. 文档检查报死链或缺少英文镜像

- **现象**：`check_links.py` 输出 `xxx.md: 死链 -> target`；
  `check_bilingual.py` 输出 `缺少英文镜像: docs/en/xxx.md`。
- **原因**：链接目标文件不存在（常见于提前链接了尚未生成的 `docs/en/` 文件），或中文
  文档缺乏同名英文镜像、代码块数量不一致、英文镜像中残留中文正文。
- **解决**：链接只指向仓库内真实存在的文件；补齐英文镜像并保持代码块数量一致；
  中英文文首的语言切换行必须存在。改完重新运行两个脚本至通过。

---

## 8. 排查与注意事项

- **先看分类日志再动手**：`Failed to mount`、`WiFi disconnect , reason:`、
  `WebSocket error event`、`AFE event`、`ota` 五类关键字足以覆盖绝大多数现场问题。
- **不要为了排查而长期开 debug**：`log_level 0/1` 会显著增加串口与中断开销，实时
  音频任务对 `printf` 十分敏感。
- **`reset` 与 `erase-flash` 的取舍**：`reset` 只清 KV 配置；分区镜像损坏必须
  `idf.py erase-flash` 后整片重烧，否则 SPIFFS 相关问题会反复出现。
- **报告问题请附**：`version` 输出、厂商配置文件名（`configs/sdkconfig.vendor.*`）、
  ESP-IDF 版本、复现步骤与完整串口日志（代码块包裹），并说明是否使用调试构建。
- **安全漏洞不要开公开 Issue**，按 [安全策略](../SECURITY.md) 私下报告。

---

## 相关文档

- [快速开始](quick-start.md)
- [启动与配网流程](boot-and-provisioning.md)
- [AI 云连接指南](Joyinside.md)
- [音频管线](audio-pipeline.md)
- [调试工具](debug-tools.md)
- [模组 OTA](OTA.md)
- [开发指南](development.md)
- [开源合规说明](compliance.md)
- [文档导航](index.md)

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
