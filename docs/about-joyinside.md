# 关于 JoyInside
> [English](en/about-joyinside.md) | 简体中文

## 概述

JoyInside 是一个基于 ESP32-S3 的智能物联网设备固件项目，专注于构建具备 AI 语音交互能力的智能硬件产品。项目基于 ESP-IDF 框架开发，集成语音唤醒、云端 AI 对话、音频播放、设备管理等多种能力，支持多厂商定制化配置，为智能家居、智能玩具等场景提供完整的嵌入式解决方案。

当前固件版本为 **v1.7.19**（[`main/version.h`](../main/version.h) 中 `FIRM_VERSION`），硬件标识 `HW_OEM "JD"`、`HW_VERSION "V1"`。

### 你可以构建什么

使用 JoyInside，你可以：

- 开发具备语音交互能力的智能设备，支持 `语音唤醒`（Wake-up）、`ASR`（语音识别）、`TTS`（语音合成）等功能
- 集成云端 AI 大模型，实现自然语言对话交互，支持 `全双工`（Full-Duplex）和 `连续对话`（Persistent Dialogue）模式
- 构建支持 `Wi-Fi`、`BLE` 双模连接的智能设备，实现远程控制与 OTA 升级
- 开发兼容多厂商（好太太、美菱、童视界、香山、惠达、芝华仕、艾力斯特、DOCOX 等 16 套配置）的定制化固件
- 通过 `UART` 串口协议与主控 MCU 协同工作，并支持经串口向 MCU 下发固件（XModem OTA）
- 借助 `SPIFFS` 文件系统管理语音资源、唤醒词模型与 MCU 固件，受益于 ESP32-S3 的 16MB Flash 与 Octal PSRAM

> 完整厂商清单以 `configs/` 与 [`main/Kconfig.projbuild`](../main/Kconfig.projbuild) 为准，差异项对照见 [多厂商定制](vendor-customization.md)。

---

## JoyInside SDK 框架

JoyInside 采用分层模块化架构，分为五个层级。下表给出每层对应的实际目录与关键模块：

| 层级 | 主要目录 / 组件 | 关键模块 |
|------|-----------------|----------|
| 1. Hardware Layer（硬件抽象层） | `main/hardware/`、`components/esp_lcd_nv3022b/`、`components/battery/` | `board.c`、`botton.c`、`lcd_nv3002b.c`、ES8311/ES7210 |
| 2. System Service Layer（系统服务层） | `components/`、`main/scheduler/`、`main/dev_info/`、`main/ota/` | `wifi_manager`、`nimble_app`、`joyinside_util`、`joyinside_log`、`esp_cron` |
| 3. Protocol & Communication Layer（协议与通信层） | `main/uart_protocol/`、`main/xiot_cloud/`、`main/joyinside/`、`components/xcp_client/`、`components/xmodem/` | `protocol`、`spec_protocol`、`xmodem_ota`、`cloud`、`joyinside`（WSS） |
| 4. Audio & AI Pipeline Layer（音频与 AI 管线层） | `main/audio/`、`main/joyinside/`、`main/prox_wakeup/` | `audio.c`、`audio_message`、`joyinside_book`、`prox_wakeup_udp`、`mp3_stream` |
| 5. Application Layer（应用层） | `main/`、`configs/`、根目录脚本 | `main.c`、`state.h`、`joyinside_global.c`、`build_all.sh`、`merge_all.sh` |

### 1. Hardware Layer（硬件抽象层）

- **定位**：架构的最底层，负责硬件平台的基础适配，为上层提供跨硬件的驱动支持。
- **主要内容**：
  - **Board 接口**：[`main/hardware/board.c`](../main/hardware/board.c) / [`board.h`](../main/hardware/board.h) 统一板级初始化，提供输入/输出使能、增益、音量与音量曲线接口
  - **音频硬件**：ES8311 DAC（I2S STD 输出）+ ES7210 ADC（I2S TDM 4 通道输入），经 `espressif/esp_codec_dev` 控制
  - **按键与显示**：`botton.c`（GPIO14，仅 `CONFIG_VENDOR_DEMO` 编译）、`lcd_nv3002b.c`（NV3002B/NV3022B，仅 `CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE=y` 编译），LCD 驱动见 [`components/esp_lcd_nv3022b`](../components/esp_lcd_nv3022b)
  - **SPI Flash / PSRAM**：16MB Flash、Octal PSRAM（80MHz），系统内存优先从 PSRAM 分配
  - **电源管理**：[`components/battery`](../components/battery) 提供 `battery_init()` / `battery_finish()` 与电压读取，电量百分比与充电状态检测被 `#if 0` 屏蔽；业务侧未调用，当前未启用

### 2. System Service Layer（系统服务层）

- **定位**：位于硬件层之上，提供系统级基础服务和通用能力。
- **主要内容**：
  - **Wi-Fi 管理**：[`components/wifi_manager`](../components/wifi_manager)，负责连接、断开、扫描与重连
  - **BLE 服务**：[`components/nimble_app`](../components/nimble_app)，基于 NimBLE 协议栈，含 GATT TLS 加密配网
  - **NTP 时间同步**：[`main/ntp.c`](../main/ntp.c)，网络就绪后同步时间（业务侧要求时间戳晚于 2025-06-18）
  - **定时调度**：[`main/scheduler`](../main/scheduler)（设备定时器 `device_timer` 与 `timer_scheduler` 倒计时）；Cron 表达式定时由 [`components/esp_cron`](../components/esp_cron) + [`main/cron_alarm.c`](../main/cron_alarm.c) 实现
  - **任务监控**：[`main/task_monitor.c`](../main/task_monitor.c)，统计任务栈水位、优先级与运行核
  - **日志系统**：[`components/joyinside_log`](../components/joyinside_log)，分级日志、hex dump 与自定义输出
  - **工具库**：[`components/joyinside_util`](../components/joyinside_util)，提供 KV 存储、事件总线、软件定时器与互斥量；`sr_ringbuf` 提供语音识别环形缓冲
  - **基础库**：`cJSON`（JSON 解析）、`uthash`（哈希表）
  - **固件升级**：[`main/ota`](../main/ota) 提供模组自身 A/B 分区 OTA（下载、校验、切换分区）

### 3. Protocol & Communication Layer（协议与通信层）

- **定位**：负责设备与外部系统的通信协议实现，是连接“设备”与“云端”的桥梁。
- **主要内容**：
  - **UART 协议**：[`main/uart_protocol`](../main/uart_protocol)，实现与 MCU 的串口通信，支持：
    - 标准协议帧（`protocol.c`）
    - 物模型控制协议（`spec_protocol.c`）
    - XModem OTA 升级协议（`xmodem_ota.c` + [`components/xmodem`](../components/xmodem)）
    - 工厂测试协议（`Factory/uart_factory.c`）
  - **XCP 客户端**：[`components/xcp_client`](../components/xcp_client)，IoT 设备接入长连接协议（含物模型读写与 OTA 指令通道）
  - **云连接**：
    - [`main/xiot_cloud`](../main/xiot_cloud)：XIoT 物模型云，含设备注册、属性上报、配置/证书请求（`public_config.c`）、资源下载与 OTA 消息
    - [`main/joyinside`](../main/joyinside)：JoyInside AI 云，WebSocket/WSS 实时通信、JWT 鉴权、HMAC 签名与音频消息编解码

### 4. Audio & AI Pipeline Layer（音频与 AI 管线层）

- **定位**：核心业务层，负责音频采集、处理、编解码和 AI 交互的完整链路。
- **主要内容**：
  - **音频采集与播放**：[`main/audio/audio.c`](../main/audio/audio.c)，管理麦克风采集、AFE 处理、播放与音量；`udp_sender.c` 提供把上行音频镜像到指定 IP:Port 的调试发送接口（默认未初始化，需自行调用 `udp_sender_open()` / `udp_sender_open_to()`）
  - **语音唤醒**：AFE 前端由 `jason-mao/av_processor` 提供（`AFE_MODE_HIGH_PERF`、`AFE_TYPE_FD`，开启 AEC、NS 与 `AI_MODE_WAKEUP`；VAD 仅在 `CONFIG_TD_ENABLE_DEBUG_LOG=y` 时启用），唤醒词模型由 `CONFIG_SR_WN_*` 选择、随 `espressif__esp-sr` 打包进 `model` 分区
  - **就近唤醒**：[`main/prox_wakeup`](../main/prox_wakeup)，多设备 UDP 组播（`239.0.0.100:10086`，300ms 仲裁窗口）+ RMS 能量阈值（`rms_config`）决定由哪台设备应答；`prox_wakeup/ble` 变体当前未加入编译
  - **AI 云交互**：WebSocket 连接 AI 云端，实现实时语音对话（全双工）、TTS、ASR 与有声书播放（`joyinside_book.c`）
  - **本地音频**：[`main/mp3_stream.c`](../main/mp3_stream.c) 提供 MP3 流式播放；`main/opus_encodec_decodec.c` 保留 OPUS 编解码实现，但当前**未加入编译**（[`main/CMakeLists.txt`](../main/CMakeLists.txt) 中已注释），实际音频处理由 AV Processor/GMF 组件承担
  - **调试旁路**：[`main/recorder`](../main/recorder) 提供双路 UDP 录音（MIC 原始 + AFE 后），当前未加入编译；[`main/lat_probe.c`](../main/lat_probe.c) 在 `CONFIG_TD_ENABLE_DEBUG_LOG=y` 时启用端到端时延探针

### 5. Application Layer（应用层）

- **定位**：作为架构的最上层，整合所有下层能力，面向具体业务场景。
- **主要内容**：
  - **事件驱动主循环**：[`main/main.c`](../main/main.c) 的 `app_main()` 完成初始化、事件注册并运行 `joyinside_event_run()`；事件 ID 定义于 [`main/state.h`](../main/state.h)
  - **全局状态**：[`main/joyinside_global.c`](../main/joyinside_global.c) 维护对话状态、全双工、连续对话超时、音量与各使能开关
  - **典型场景**：
    - **智能家居**：语音控制、远程管理、场景联动
    - **AI 陪伴**：全双工语音对话、有声内容播放、智能问答
    - **儿童玩具**：语音交互、故事播放、定时提醒
    - **多厂商定制**：通过 `configs/` 目录实现多品牌差异化配置
  - **构建与发布**：[`build_all.sh`](../build_all.sh) 批量编译全部厂商配置，[`merge_all.sh`](../merge_all.sh) 生成 16MB 合并固件

> **分层设计的核心优势**：底层灵活适配硬件，中间层能力可复用，上层应用能快速基于标准化服务开发，实现“一次开发，多端部署”，加速物联网与 AI 应用的落地。

---

## 支持 Platform

| Platform | 设备端运行 | 作为开发主机 |
|---------|-----------|-------------|
| ESP32-S3 | ✅ 已支持（唯一目标芯片） | — |
| ESP32 / ESP32-S2 / ESP32-C3 等 | ➖ 不支持（分区表、音频硬件与 `sdkconfig.defaults` 均按 S3 适配） | — |
| Linux | ➖ 不支持 | ✅ 支持（构建、烧录、监控） |
| macOS | ➖ 不支持 | ✅ 支持（构建、烧录、监控） |
| Windows | ➖ 不支持 | ✅ 支持（构建、烧录、监控；`build_all.sh` 需 Git Bash 或 WSL） |

- ✅：支持
- ➖：不支持

主机侧环境搭建、串口识别与平台差异详见 [快速开始](quick-start.md)。

---

## 项目结构

```text
joyinside-esp32s3/
├── main/                    # 应用层
│   ├── main.c               # 入口：初始化、事件注册、控制台命令
│   ├── state.h              # 事件 ID 枚举
│   ├── joyinside_global.c   # 全局状态
│   ├── cron_alarm.c         # 闹钟（esp_cron）
│   ├── task_monitor.c       # 任务统计
│   ├── lat_probe.c          # 端到端时延探针
│   ├── mp3_stream.c         # MP3 流式播放
│   ├── ntp.c                # NTP 时间同步
│   ├── audio/               # 音频采集/播放、UDP 音频发送
│   ├── joyinside/           # JoyInside AI 云（WSS/JWT/HMAC、有声书）
│   ├── xiot_cloud/          # XIoT 物模型云、配置/证书、资源下载、OTA 消息
│   ├── uart_protocol/       # UART 协议（协议帧/物模型/产测/XModem OTA）
│   ├── prox_wakeup/         # 就近唤醒（UDP 仲裁 + RMS 阈值）
│   ├── scheduler/           # 设备定时器与倒计时
│   ├── recorder/            # UDP 双路录音旁路（未加入编译）
│   ├── dev_info/            # 设备信息 KV 读写
│   ├── ota/                 # 模组自身 A/B 分区 OTA
│   └── hardware/            # 板级抽象（音频编解码器/按键/LCD）
├── components/              # 可复用组件（12 个）
│   ├── battery/             # 电池监测（业务侧未启用）
│   ├── cJSON/               # JSON 解析
│   ├── esp_cron/            # Cron 表达式调度
│   ├── esp_lcd_nv3022b/     # NV3022B LCD 驱动
│   ├── joyinside_log/       # 日志系统
│   ├── joyinside_util/      # KV、事件总线、定时器、互斥量
│   ├── nimble_app/          # BLE（NimBLE、GATT TLS）
│   ├── sr_ringbuf/          # 语音识别环形缓冲
│   ├── uthash/              # 哈希表
│   ├── wifi_manager/        # Wi-Fi 管理
│   ├── xcp_client/          # IoT 长连接协议（XCP）
│   └── xmodem/              # XModem 文件传输
├── configs/                 # 厂商覆盖配置（sdkconfig.vendor.*，16 套）
├── voice/                   # 语音资源（按厂商分目录）
├── managed_components/      # IDF 组件管理器依赖（仅 2 个随仓库提交）
├── third_party/images/      # Demo 板 LCD 图片资源
├── tools/recorder_tool/     # PC 侧录音分析工具
├── docs/                    # 文档
├── partitions.csv           # 分区表（16MB Flash）
├── sdkconfig.defaults       # 公共默认配置
├── sdkconfig.vendor         # 当前厂商覆盖配置（构建前替换）
├── build_all.sh             # 批量编译并打包
├── merge_all.sh             # 生成 16MB 合并固件
└── CMakeLists.txt           # 顶层构建配置
```

---

## 核心特性

### 1. 多厂商定制支持

通过根目录 `sdkconfig.defaults` 与 `configs/` 下的 `sdkconfig.vendor.*` 合并生成 `sdkconfig`，支持为不同厂商编译定制化固件。当前仓库提供 **16 套**覆盖配置，例如：

- 好太太（haotaitai）、美菱（meiling）、童视界（tongshijie）、香山（xiangshan）
- 艾力斯特（ailishite）、惠达马桶/花洒（huida.toilet / huida.showerhead）、芝华仕（zhihuashi）
- 惠浦台灯（huipu.desklamp）、乐视落地灯（leshi.floorlamp）、木林森轨道插座（mulinsen.tracksocket）
- DOCOX 化妆镜（docox.mirror）、Lufu 床垫（lufu.mattress）、Tiankang 床垫（tiankang.mattress）
- 默认配置（default）与 Demo 板（demo）

每个厂商可独立配置唤醒词、语音资源目录（`CONFIG_VOICE_PATH`）、UART 波特率与功能开关；差异项对照与新增厂商步骤见 [多厂商定制](vendor-customization.md)。

### 2. 双模网络连接

- **Wi-Fi**：支持 2.4GHz 802.11b/g/n，由 `wifi_manager` 统一管理连接、扫描与重连
- **BLE**：基于 NimBLE 协议栈，支持 GATT TLS 加密配网与设备发现

### 3. AI 语音交互

- **全双工对话**：同时上行音频与下行播放，实现自然流畅的对话体验
- **连续对话**：可配置的连续对话超时（默认 15 秒，香山配置为 2 分钟），无需反复唤醒
- **语音唤醒**：本地离线唤醒词检测（ESP-SR），唤醒词随厂商配置自动选择
- **就近唤醒**：多设备场景下通过 UDP 仲裁 + RMS 阈值只让最合适的设备应答
- **云端 ASR/TTS**：集成云端语音识别与语音合成服务
- **有声书播放**：支持在线流式播放有声内容（`joyinside_book`）

### 4. 音频处理能力

- **AFE 前端**：基于 AV Processor 的 AFE（高性能、全双工类型），开启 AEC、NS 与唤醒检测；VAD 由 `CONFIG_TD_ENABLE_DEBUG_LOG` 控制
- **I2S 音频接口**：ES8311 DAC 输出（STD 模式）+ ES7210 ADC 输入（TDM 4 通道）
- **播放管线**：AV Processor 播放管线支持 WAV 提示音、PCM、MP3 流式播放与变速播放
- **端到端时延探针**：`CONFIG_TD_ENABLE_DEBUG_LOG=y` 时统计唤醒→ASR→首帧 TTS 时延

### 5. 设备管理与 OTA

- **XCP 协议**：IoT 设备接入长连接协议
- **模组 OTA**：[`main/ota`](../main/ota) 通过 HTTP 下载固件，写入 A/B 分区并切换启动分区，支持回滚
- **XModem OTA**：通过串口向 MCU 透传固件升级
- **分区管理**：`ota_0` / `ota_1` 双分区设计，`otadata` 记录启动分区

### 6. 存储与文件系统

| 分区 | 类型 | 偏移 | 大小 | 用途 |
|------|------|------|------|------|
| nvs | data/nvs | 0x9000 | 80K | 非易失性存储（设备信息、Wi-Fi 凭据、音量等） |
| otadata | data/ota | 0x1d000 | 8K | OTA 启动分区记录 |
| phy_init | data/phy | 0x1f000 | 4K | RF 校准数据 |
| ota_0 | app/ota_0 | 0x20000 | 4M | 主固件分区 |
| ota_1 | app/ota_1 | 0x420000 | 4M | 备份固件分区 |
| voice | data/spiffs | 0x820000 | 3M | 语音资源（挂载点 `/v`） |
| model | data/spiffs | 0xB20000 | 3M | 唤醒词模型 `srmodels.bin` |
| mcu | data/spiffs | 0xE20000 | 1M | MCU 固件（挂载点 `/mcu`） |

分区定义见 [`partitions.csv`](../partitions.csv)，分区表结束于 `0xF20000`（16MB Flash 内）。

### 7. 调试与运维能力

- **交互式控制台**：`joyinside>` REPL（UART0），提供 `version`、`ps`、`log_level`、`vol`、`wifi`、`tts`、`pid`/`setpid`、文件下载与重启/恢复出厂等命令，详见 [快速开始 · 控制台命令](quick-start.md#控制台命令)
- **任务与内存监控**：`ps` 命令与独立的 `sys_mon` 任务周期打印堆内存与 socket 信息
- **录音分析**：PC 侧 [`tools/recorder_tool`](../tools/recorder_tool) 与固件 [`main/recorder/udp_recorder.c`](../main/recorder/udp_recorder.c) 协议对齐（心跳 UDP 3333、音频 UDP 3334）；该固件源文件当前未加入编译，需要时手动加入 [`main/CMakeLists.txt`](../main/CMakeLists.txt) 并在 `app_main()` 调用 `udp_recorder_init()`

---

## 版本历史

当前版本：**v1.7.19**（[`main/version.h`](../main/version.h)）。

主要版本里程碑（均取自仓库中的 [`change.md`](../change.md) 与版本定义，未在仓库中记录的版本不列出）：

| 版本 | 主要更新 |
|------|----------|
| v1.7.19 | 当前版本（`FIRM_VERSION "1.7.19"`） |
| v1.5.10 | 修复物模型 double 类型处理；新增好太太语音；移除 `CALL_INTENT_END_EVENT` |
| v1.5.8 | 美菱新增 NS；香山对话超时改为 2 分钟；支持 9600 波特率 |
| v1.5.6 | 修复 JSON 释放内存错误 |
| v1.5.3 | 弱网下的音频变速播放；修复产测若干问题 |
| v1.5.2 | 对话起停通知 MCU；修复 Wi-Fi 产测扫描与 ASR 串口命令 |
| v1.5.0 | WSS 连接改造；新增 UART 文本转语音接口 |
| v1.4.8 | 构建脚本支持 `configs/*`；Demo 板按键与 LCD；音频变速播放 |
| v1.4.1 | SPI 频率改为 80MHz（120MHz 在温变下会重启）；以默认配置作为 `sdkconfig` 基线 |
| v1.4.0 | 移除 submodule，内置 `xcp_client` 源码；物模型默认版本置 1 |
| v1.3.0 | 引入 AV Processor 播放管线；新增 MCU OTA 完成事件与物模型全量上报 |
| v1.2.4 | 新增音频 TTS 与静音 UART 命令、复位通知命令、音量曲线 |
| v1.2.1 | 全面使用 PSRAM；用 `esp_websocket_client` 替换旧 WebSocket 客户端；AFE 数据改用 SPI Flash |
| v1.1.0 | 新 I2S 驱动；SR/VOIP 双管线音频处理；更新 `xcp_client` |
| v1.0.11 | 新增童视界配置；升级 ESP-SR；新增 ASR 提示音 |
| v1.0.7 | 新增 XModem OTA 与产测串口命令 |
| v1.0.4 | 首个版本：ESP-SR、Wi-Fi、BLE、XCP、AI 云 WebSocket 客户端、util/OTA/播放器 |

> `change.md` 的记录止于 1.5.10；仓库中未提供 1.5.11–1.7.18 区间的变更说明，故不臆测列出。完整更新日志以 [`change.md`](../change.md) 为准。

---

## 许可证与合规

- **许可证**：本项目以 **GPL-2.0-only** 发布，版权主体 `JD.com, Inc.`，全文见 [`LICENSE`](../LICENSE)。
- **第三方组件**：随仓库分发的 `cJSON`（MIT）、`uthash`（BSD）等第三方代码的版权与许可声明汇总在 [`NOTICE`](../NOTICE)，完整清单与许可证矩阵见 [第三方组件清单](third-party.md)。
- **合规义务**：二次分发（含固件烧录出货）时须随附许可证与版权声明、提供对应源码获取方式，具体发布检查单与 SBOM 说明见 [开源合规说明](compliance.md)。
- **源码与修改**：修改后分发须以 GPL-2.0-only 公开相应源码；请保留源文件头部的 SPDX 标识。

---

## 相关链接

- ESP-IDF 文档：https://docs.espressif.com/projects/esp-idf/
- ESP-IDF v5.5 ESP32-S3 入门：https://docs.espressif.com/projects/esp-idf/zh_CN/release-v5.5/esp32s3/get-started/index.html
- ESP-SR（语音识别框架）：https://github.com/espressif/esp-sr
- ESP-IDF Component Registry：https://components.espressif.com/
- GNU GPL-2.0 许可证全文：https://www.gnu.org/licenses/old-licenses/gpl-2.0.html
- 项目仓库：https://github.com/jd-opensource/jd-aiot-module

---

## 快速开始

只需三步即可完成首次编译（完整环境搭建与排错见 [快速开始](quick-start.md)）：

```bash
# 1. 激活 ESP-IDF v5.5.x 环境
source $IDF_PATH/export.sh

# 2. 应用厂商覆盖配置（示例为默认配置，会覆盖根目录 sdkconfig.vendor）
cp configs/sdkconfig.vendor.default sdkconfig.vendor
rm -f sdkconfig sdkconfig.old

# 3. 编译、烧录、监控
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor    # Windows: -p COM10；退出 monitor：Ctrl+]
```

批量出包使用 [`build_all.sh`](../build_all.sh)，逐套配置编译并生成 `images/{版本号}/{厂商}/` 与 `jd-iot-s3_{版本号}_{厂商}.zip`。

---

## 相关文档

- [快速开始](quick-start.md) — 环境要求、硬件引脚、构建烧录与控制台命令
- [启动与配网流程](boot-and-provisioning.md) — 从上电到云端就绪的完整流程
- [API 参考](api-reference.md) — 全项目公开接口速查
- [云连接模块指南](Joyinside.md) — AI 云连接、鉴权与音频消息
- [UART 协议规范](uart-protocol.md) — 与 MCU 的通信协议
- [多厂商定制](vendor-customization.md) — 厂商差异与新增厂商步骤
- [构建与发布](build-and-release.md) — 版本号管理、合并固件与产线烧录
- [开源合规说明](compliance.md) — 许可证义务、SBOM 与发布检查单
- [第三方组件清单](third-party.md) — 组件与许可证矩阵
- [版本更新日志](../change.md) — 历史中文更新记录

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
