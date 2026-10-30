# 关于 JoyInside

## 概述

JoyInside 是一个基于 ESP32-S3 的智能物联网设备固件项目，专注于构建具备 AI 语音交互能力的智能硬件产品。项目基于 ESP-IDF 框架开发，集成语音唤醒、云端 AI 对话、音频播放、设备管理等多种能力，支持多厂商定制化配置，为智能家居、智能玩具等场景提供完整的嵌入式解决方案。

### 你可以构建什么

使用 JoyInside，你可以：

- 开发具备语音交互能力的智能设备，支持 `语音唤醒`（Voice Wake-up）、`ASR`（语音识别）、`TTS`（语音合成）等功能
- 集成云端 AI 大模型，实现自然语言对话交互，支持 `全双工`（Full-Duplex）和 `连续对话`（Persistent Dialogue）模式
- 构建支持 `Wi-Fi`、`BLE` 双模连接的智能设备，实现远程控制和 OTA 升级
- 开发兼容多厂商（如 `好太太`、`美菱`、`童视界`、`香山` 等）的定制化固件
- 支持 `UART` 串口协议，实现与 MCU 的通信与协同工作
- 集成 `OPUS` 音频编解码，支持高质量音频上行传输和下行播放
- 支持 `SPIFFS` 文件系统，管理语音资源、模型文件等静态数据
- 受益于 ESP32-S3 强大的 `PSRAM` 和 `Flash` 存储能力，处理复杂的 AI 音频管线

无论您是在开发智能家居产品、儿童玩具、AI 陪伴设备，还是定制化的 IoT 解决方案，JoyInside 都能为您提供快速入门和跨厂商定制的工具与示例。

---

## JoyInside SDK 框架

JoyInside 采用分层模块化架构，主要包括以下五个层级。

### 1. Hardware Layer（硬件抽象层）

- **定位**：架构的最底层，负责硬件平台的基础适配，为上层提供跨硬件的驱动支持。
- **主要内容**：
  - **Board 接口**：统一硬件板级支持，包括 `botton`（按键）、`LCD`（显示屏）、`LED` 等外设驱动
  - **音频硬件**：集成 ES8311 DAC + ES7210 ADC，支持 I2S 音频输入输出
  - **SPI Flash / PSRAM**：利用 ESP32-S3 的大容量存储和外部 RAM 资源
  - **电源管理**：电池电量检测与管理

### 2. System Service Layer（系统服务层）

- **定位**：位于硬件层之上，提供系统级基础服务和通用能力。
- **主要内容**：
  - **Wi-Fi 管理**：`wifi_manager` 组件，负责 Wi-Fi 连接、扫描、重连等网络管理
  - **BLE 服务**：`nimble_app` 组件，基于 NimBLE 协议栈，支持蓝牙配网和通信
  - **NTP 时间同步**：网络时间协议同步，确保设备时间准确
  - **定时调度**：`scheduler` 模块，支持设备定时任务和 `Cron` 表达式定时
  - **任务监控**：`task_monitor` 模块，监控系统各任务运行状态和资源占用
  - **日志系统**：`joyinside_log` 组件，统一日志输出和管理
  - **工具库**：`joyinside_util` 组件，提供 KV 存储、事件总线、定时器、环形缓冲等通用工具
  - **cJSON**：JSON 解析库，用于协议数据解析

### 3. Protocol & Communication Layer（协议与通信层）

- **定位**：负责设备与外部系统的通信协议实现，是连接"设备"与"云端"的桥梁。
- **主要内容**：
  - **UART 协议**：`uart_protocol` 模块，实现与 MCU 的串口通信，支持：
    - 标准协议帧（`protocol`）
    - 物模型控制协议 （`spec_protocol`）
    - XModem OTA 升级协议
    - 工厂测试协议（`uart_factory`）
  - **XCP 客户端**：`xcp_client` 组件，实现设备接入云端的连接协议（Device Connection Protocol）
  - **云连接**：
    - `xiot_cloud` 模块：XIoT 云平台连接，支持设备注册、属性上报、OTA 管理
    - `joyinside_ai_cloud` 模块：AI 云服务连接，支持 WebSocket 实时通信、JWT 鉴权、HMAC 签名

### 4. Audio & AI Pipeline Layer（音频与 AI 管线层）

- **定位**：核心业务层，负责音频采集、处理、编解码和 AI 交互的完整链路。
- **主要内容**：
  - **音频采集与播放**：`audio` 模块，管理音频输入输出、UDP 音频传输
  - **OPUS 编解码**：`opus_encodec_decodec` 模块，支持高质量低延迟音频压缩
  - **语音唤醒**：`prox_wakeup` 模块，支持本地语音唤醒检测（基于 ESP-SR）
  - **AI 云交互**：WebSocket 连接 AI 云端，实现：
    - 实时语音对话（全双工模式）
    - 文本转语音（TTS）
    - 语音识别（ASR）
    - 有声书播放（`joyinside_book`）
  - **录音管理**：`recorder` 模块，支持本地音频录制

### 5. Application Layer（应用层）

- **定位**：作为架构的最上层，整合所有下层能力，面向具体业务场景。
- **典型场景**：
  - **智能家居**：语音控制、远程管理、场景联动
  - **AI 陪伴**：全双工语音对话、有声内容播放、智能问答
  - **儿童玩具**：语音交互、故事播放、定时提醒
  - **工业 IoT**：设备监控、数据采集、远程升级
  - **多厂商定制**：通过 `configs/` 目录支持多品牌差异化配置

> **分层设计的核心优势**：底层灵活适配硬件，中间层能力可复用，上层应用能快速基于标准化服务开发，实现"一次开发，多端部署"，加速物联网与 AI 应用的落地。

---

## 支持 Platform

| Platform | 状态 |
|---------|------|
| ESP32-S3 | ✅ 已支持 |
| ESP32 | ✅ 已支持（理论兼容） |
| Linux | ➖ 不支持 |
| macOS | ➖ 不支持 |
| Windows | ➖ 不支持 |

- ✅：已支持
- ⌛️：暂未支持
- ➖：不支持

---

## 项目结构

```
joyinside-esp32s3/
├── main/                    # 主程序代码
│   ├── audio/               # 音频输入输出管理
│   ├── dev_info/            # 设备信息管理
│   ├── hardware/             # 硬件驱动（按键、LCD、LED）
│   ├── joyinside_ai_cloud/  # AI 云服务连接（WebSocket、JWT、HMAC）
│   ├── prox_wakeup/         # 语音唤醒模块
│   ├── recorder/             # 录音模块
│   ├── scheduler/            # 定时任务调度
│   ├── uart_protocol/      # UART 串口协议（含 XModem OTA）
│   ├── xiot_cloud/         # XIoT 云平台连接
│   ├── main.c               # 主入口
│   └── CMakeLists.txt       # 构建配置
├── components/               # 可复用组件库
│   ├── battery/             # 电池管理
│   ├── cJSON/               # JSON 解析
│   ├── esp_lcd_nv3022b/    # LCD 驱动
│   ├── joyinside_log/       # 日志系统
│   ├── joyinside_ota/       # OTA 升级
│   ├── joyinside_util/     # 通用工具（KV、事件、定时器、环形缓冲）
│   ├── nimble_app/         # BLE 应用（NimBLE）
│   ├── sr_ringbuf/         # 语音识别环形缓冲
│   ├── uthash/             # 哈希表
│   ├── wifi_manager/         # Wi-Fi 管理
│   ├── xcp_client/         # XIoT 接入连接协议
│   └── xmodem/             # XModem 文件传输协议
├── configs/                 # 厂商覆盖配置（sdkconfig.vendor.*）
│   ├── sdkconfig.vendor.default     # 默认厂商
│   ├── sdkconfig.vendor.haotaitai   # 好太太配置
│   ├── sdkconfig.vendor.meiling     # 美菱配置
│   ├── sdkconfig.vendor.tongshijie  # 童视界配置
│   └── sdkconfig.vendor.xiangshan   # 香山配置
├── sdkconfig.defaults       # 公共默认配置
├── sdkconfig.vendor         # 当前厂商覆盖配置（构建时替换）
├── managed_components/       # IDF 包管理器依赖
├── image/                  # 基础固件镜像
├── images/                 # 构建输出（按版本号组织）
├── voice/                  # 语音资源文件
├── docs/                   # 文档
├── tools/                  # 工具脚本
└── CMakeLists.txt          # 顶层 CMake 构建文件
```

---

## 核心特性

### 1. 多厂商定制支持

通过根目录 `sdkconfig.defaults` 与 `configs/` 下的 `sdkconfig.vendor.*` 厂商覆盖配置合并生成 `sdkconfig`，支持为不同厂商编译定制化固件：
- 好太太（HaoTaitai）
- 美菱（MeiLing）
- 童视界（TongShiJie）
- 香山（XiangShan）
- 艾力斯特（AiLiShiTe）
- 惠达（HuiDa）
- 芝华仕（ZhiHuaShi）

每个厂商可独立配置 Wi-Fi 参数、音频参数、唤醒词、功能开关等。

### 2. 双模网络连接

- **Wi-Fi**：支持 2.4GHz 802.11b/g/n，提供稳定的网络连接
- **BLE**：基于 NimBLE 协议栈，支持蓝牙配网和设备发现

### 3. AI 语音交互

- **全双工对话**：支持同时上行音频和下行播放，实现自然流畅的对话体验
- **连续对话**：支持可配置的连续对话超时时间，无需反复唤醒
- **语音唤醒**：本地离线唤醒词检测，支持自定义唤醒词
- **云端 ASR/TTS**：集成云端语音识别和语音合成服务
- **有声书播放**：支持在线流式播放有声内容

### 4. 音频处理能力

- **OPUS 编解码**：高质量低延迟音频压缩，适合实时语音传输
- **ESP-SR 集成**：乐鑫官方语音识别框架
- **I2S 音频接口**：支持 ES8311 DAC 输出 + ES7210 ADC 输入
- **AV Processor**：基于 `jason-mao/av_processor` 的音频处理管线

### 5. 设备管理与 OTA

- **XCP 协议**：IoT设备接入连接协议
- **XModem OTA**：通过串口实现固件升级
- **HTTP OTA**：通过 Wi-Fi 网络下载固件更新
- **分区管理**：双 OTA 分区设计，支持回滚和安全升级

### 6. 存储与文件系统

| 分区 | 类型 | 大小 | 用途 |
|------|------|------|------|
| NVS | 数据 | 80K | 非易失性存储（设备配置） |
| OTA Data | 数据 | 8K | OTA 升级信息 |
| OTA_0 | 应用 | 4M | 主固件分区 |
| OTA_1 | 应用 | 4M | 备用固件分区 |
| Voice | SPIFFS | 3M | 语音资源文件 |
| Model | SPIFFS | 3M | AI 模型文件 |
| MCU | SPIFFS | 1M | MCU 固件存放 |

---

## 版本历史

当前版本：**v1.7.0**

主要版本里程碑：

| 版本 | 主要更新 |
|------|----------|
| v1.7.0 | 最新版本 |
| v1.5.0 | 新增 WSS 连接，支持 UART TTS 接口 |
| v1.4.0 | 移除 submodule，集成 xcp_client 源码 |
| v1.3.0 | 引入 AV Processor 音频播放管线 |
| v1.2.1 | 启用 PSRAM，替换 WebSocket 客户端 |
| v1.1.0 | 新 I2S 驱动，双管线音频处理 |
| v1.0.11 | 新增童视界配置，更新 ESP-SR |
| v1.0.4 | 首个版本，集成 ESP-SR、Wi-Fi、BLE、XCP |

完整更新日志请参见 [change.md](../change.md)。

---

## 快速开始

### 环境要求

- **ESP-IDF** v5.5+ 开发环境
- **Python** 3.6+
- **Git**
- **ESP32-S3** 开发板

### 构建项目

```bash
# 1. 设置 ESP-IDF 环境
source $IDF_PATH/export.sh

# 2. 应用厂商覆盖配置（示例为好太太；不带厂商定制时改用 configs/sdkconfig.vendor.default）
cp configs/sdkconfig.vendor.haotaitai sdkconfig.vendor

# 3. 删除旧 sdkconfig，强制按 sdkconfig.defaults + sdkconfig.vendor 重新生成
rm -f sdkconfig sdkconfig.old

# 4. 清理并生成新配置（切换厂商后建议先 fullclean）
idf.py fullclean
idf.py reconfigure

# 5. 编译
idf.py build

# 6. 烧录
idf.py flash

# 7. 监控输出
idf.py monitor
```

> 目标芯片已在 `sdkconfig.defaults` 中指定为 `esp32s3`，通常不需要再执行 `idf.py set-target`。只替换 `sdkconfig.vendor` 而不删除 `sdkconfig` 时，新厂商配置不会生效。

### 批量构建

使用 `build_all.sh` 脚本一次性编译所有厂商配置：

```bash
./build_all.sh
```

构建输出位于 `images/{版本号}/{厂商}/` 目录下，并自动打包为 `jd-iot-s3_{版本号}_{厂商}.zip`。

---

## 贡献代码

如果您对 JoyInside 感兴趣，并希望参与开发，请参阅项目内部的代码规范和提交指南。

---

## 相关链接

- 项目仓库：内部 Git 仓库
- ESP-IDF 文档：[https://docs.espressif.com/projects/esp-idf/](https://docs.espressif.com/projects/esp-idf/)
- ESP-SR 文档：[https://github.com/espressif/esp-sr](https://github.com/espressif/esp-sr)

---

## 更新与发布

### 版本分支说明

- **master**：主分支，稳定版本
- **feature/**：功能开发分支

### 发布周期

- **稳定版本**：按需发布，跟随产品迭代
- **测试版本**：通过 `configs/` 目录管理不同阶段的配置

### 版本选择建议

- **生产环境**：使用最新稳定版本
- **开发测试**：使用对应厂商的 `configs/sdkconfig.vendor.*` 覆盖配置
- **功能尝鲜**：关注 `change.md` 中的最新更新

---

> **提示**：本文档会随项目发展持续更新，请关注最新版本信息。