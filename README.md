# JoyInside ESP32-S3

[![MCU](https://img.shields.io/badge/MCU-ESP32--S3-red)](https://www.espressif.com/en/products/socs/esp32-s3)
[![Framework](https://img.shields.io/badge/ESP--IDF-v5.5-blue)](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/get-started/index.html)
[![Language](https://img.shields.io/badge/Language-C-informational)]()
[![License](https://img.shields.io/badge/License-GPL--2.0--only-blue)](LICENSE)
[![Docs](https://img.shields.io/badge/Docs-中文%20%7C%20English-green)](docs/index.md)

> [English](README.en.md) | 简体中文

基于 ESP32-S3 的 AI 语音交互固件。集成语音唤醒、云端 AI 对话、音频播放、Wi-Fi/BLE
双模连接、UART 与 MCU 协同、OTA 升级、定时闹钟与就近唤醒等能力，通过 `configs/`
下的多套厂商配置支持 16 种产品形态的定制。

当前版本：**v1.7.19**（见 [`main/version.h`](main/version.h)）

---

## 特性

- **AI 语音交互** — 本地唤醒词检测（ESP-SR）+ 云端 ASR/TTS，支持全双工与连续对话
- **双模连接** — Wi-Fi（2.4G 802.11b/g/n）与 BLE（NimBLE，GATT TLS 加密配网）
- **音频管线** — ES7210 采集 + ES8311 输出，AFE/AEC/VAD、OPUS 编解码、弹性 PCM 缓冲
- **UART 协议** — 与主控 MCU 的状态查询、物模型读写、事件上报、产测与 XModem OTA
- **双云接入** — XIoT 物模型云（XCP 协议）+ JoyInside AI 云（WebSocket/WSS）
- **OTA 升级** — 模组自身 A/B 双分区升级，以及 MCU 固件透传升级
- **定时闹钟** — 基于 `esp_cron` 的 7 字段 cron 表达式，支持云端下发与本地持久化
- **就近唤醒** — UDP 组播仲裁 + RMS 阈值，多设备同时唤醒时只响应最近的一台
- **可观测性** — 分级日志、端到端时延探针、UDP 录音调试、任务栈监控
- **多厂商定制** — 16 套 `sdkconfig.vendor.*`，差异化唤醒词、语音资源、音量曲线、RMS 阈值

---

## 快速开始

编译前先选择一份厂商配置（v1.7 起配置由 `sdkconfig.defaults` + `sdkconfig.vendor`
共同生成，见 [`docs/build-and-release.md`](docs/build-and-release.md)）：

```bash
# 1. 进入 ESP-IDF 环境（v5.5.x）
. $IDF_PATH/export.sh

# 2. 选择目标芯片
idf.py set-target esp32s3

# 3. 复制厂商配置（以默认配置为例）
cp configs/sdkconfig.vendor.default sdkconfig.vendor

# 4. 编译、烧录、监控
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor     # Windows 示例：-p COM10；退出：Ctrl+]
```

批量编译全部厂商并打包：

```bash
python3 build_all.py                 # 推荐：编译 + 合并 + 打包 ZIP
python3 build_all.py --vendor haotaitai   # 只编译指定厂商
./build_all.sh                       # 等价的老脚本
```

环境要求、硬件引脚、分区表与自检步骤详见 **[快速开始](docs/quick-start.md)**。

---

## 目录结构

```text
joyinside-esp32s3-tk/
├── main/                     应用层
│   ├── main.c                入口：初始化、事件循环、控制台命令
│   ├── state.h               事件 ID 枚举
│   ├── joyinside_global.c    全局状态（对话/音量/使能开关）
│   ├── audio/                音频采集播放、UDP 镜像发送
│   ├── joyinside/            JoyInside AI 云（WSS/JWT/HMAC/有声书）
│   ├── xiot_cloud/           XIoT 物模型云、物模型定义、配置与证书请求
│   ├── uart_protocol/        UART 协议栈（协议帧/物模型/产测/XModem OTA）
│   ├── prox_wakeup/          就近唤醒（UDP 仲裁 + RMS 阈值）
│   ├── scheduler/            设备定时器与倒计时
│   ├── ota/                  模组自身 OTA（HTTP 下载 + A/B 分区）
│   ├── recorder/             UDP 录音调试
│   ├── dev_info/             设备信息 KV 读写
│   └── hardware/             板级抽象（音频编解码器/按键/LCD）
├── components/               可复用组件（12 个）
├── configs/                  16 套厂商 sdkconfig.vendor.*
├── voice/                    语音提示音资源（按厂商分目录）
├── managed_components/       IDF 包管理器依赖（仅 esp-sr、av_processor 随仓库提交）
├── third_party/images/       Demo 板 LCD 图片资源
├── tools/compliance/         开源合规检查脚本
├── tools/recorder_tool/      PC 侧录音分析工具
├── docs/                     中文文档（英文镜像在 docs/en/）
├── LICENSES/                 第三方许可证全文
├── NOTICE                    第三方组件声明
├── partitions.csv            分区表（16MB Flash）
├── build_all.py              批量编译所有厂商配置并打包
├── merge_all.sh              生成 16MB 合并固件
└── CMakeLists.txt            顶层构建配置
```

---

## 文档目录

完整导航见 **[docs/index.md](docs/index.md)**，英文镜像见 **[docs/en/](docs/en/index.md)**。

### 入门与总览

| 文档 | 内容 |
|------|------|
| [快速开始](docs/quick-start.md) | 前置条件、环境搭建、硬件要求、构建烧录、控制台命令、常见问题 |
| [关于 JoyInside](docs/about-joyinside.md) | 项目定位、分层架构、核心特性、版本历史 |
| [启动与配网流程](docs/boot-and-provisioning.md) | 从上电到云端就绪的完整流程、状态机、BLE 配网时序、失败排查 |
| [开发指南](docs/development.md) | 开发环境、代码规范、新增模块步骤、分支与版本流程 |
| [FAQ](docs/faq.md) | 构建/烧录/配网/音频/OTA/合规常见问题 |

### 接口参考

| 文档 | 内容 |
|------|------|
| [API 参考](docs/api-reference.md) | 全项目公开接口速查与覆盖统计 |
| [Main 应用层 API](docs/main.md) | `main/` 全部模块的接口说明与示例 |
| [Components 组件 API](docs/components.md) | `components/` 全部模块的接口说明与示例 |
| [AI 云连接指南](docs/Joyinside.md) | `main/joyinside/` 各文件职责与完整使用流程 |

### 架构与协议

| 文档 | 内容 |
|------|------|
| [音频管线](docs/audio-pipeline.md) | 采集 → AFE → 编码 → 上行，下行 TTS → 解码 → 播放 |
| [UART 协议规范](docs/uart-protocol.md) | 帧格式、全部命令字、载荷布局、物模型 TLV、产测指令 |
| [XCP 协议详解](components/xcp_client/README.md) | WebSocket 长连接、XIoT JSON 报文、鉴权模式 |
| [定时器与调度](docs/scheduler.md) | 设备定时器、倒计时、调度器任务模型 |
| [定时闹钟](docs/cron-alarm.md) | cron 表达式、闹钟持久化与播放流程 |
| [就近唤醒](docs/prox-wakeup.md) | UDP 仲裁、RMS 阈值、多设备竞争处理 |

### 升级与运维

| 文档 | 内容 |
|------|------|
| [模组 OTA](docs/OTA.md) | `main/ota/` 的 HTTP 下载与 A/B 分区升级 |
| [MCU 固件升级](docs/MCU_OTA.md) | 模组经 UART 向 MCU 下发固件的协商与 XModem 传输 |
| [日志模块](docs/log.md) | 分级日志、hex dump、自定义输出 |
| [工具库](docs/util.md) | KV、事件总线、定时器、环形缓冲 |
| [调试工具](docs/debug-tools.md) | UDP 录音、时延探针、任务监控、上位机工具 |

### 定制、构建与合规

| 文档 | 内容 |
|------|------|
| [多厂商定制](docs/vendor-customization.md) | 厂商差异对照、新增厂商步骤、语音资源与唤醒词、音量曲线 |
| [构建与发布](docs/build-and-release.md) | 版本号、批量构建、合并固件、产线烧录 |
| [开源合规说明](docs/compliance.md) | 许可证、义务、风险与发布检查单 |
| [第三方组件清单](docs/third-party.md) | SBOM：组件、版本、许可证与上游地址 |
| [贡献指南](CONTRIBUTING.md) | 提交规范、DCO、PR 流程 |
| [安全策略](SECURITY.md) | 漏洞报告与响应流程 |
| [更新日志](CHANGELOG.md) | 版本变更记录（历史中文日志见 [change.md](change.md)） |

---

## 控制台命令

设备启动后提供 `joyinside>` 交互式控制台（UART0，115200）。输入 `help` 查看全部命令。

| 命令 | 参数 | 说明 |
|------|------|------|
| `version` | — | 打印固件版本 |
| `ps` | — | 内存与任务列表 |
| `log_level` | `<0-4>` | 设置日志等级（0 verbose … 4 error） |
| `vol` | `[0-100]` | 设置/查询音量 |
| `tts` | `<text>` | 云端文本转语音 |
| `wifi` | `connect <ssid> [password]` / `disconnect` / `status` | Wi-Fi 操作 |
| `pid` | — | 查看设备 PID/AppID/AccessKey 信息 |
| `setpid` | `<pid> <appid> <accesskey_id> <accesskey_secret> <vendorid> [feature_version] [model_id]` | 写入设备信息 |
| `ls` / `pwd` / `rm` | `<path>` | 文件系统操作 |
| `download` / `wget` | `<url> ...` | 文件下载（支持大小/MD5 校验） |
| `wake_up` | — | 唤醒测试 |
| `reboot` / `reset` | — | 重启 / 恢复出厂 |

完整参数说明见 [快速开始 · 控制台命令](docs/quick-start.md#控制台命令)。

---

## 开源合规

- 项目原创代码采用 **GPL-2.0-only**（见 [LICENSE](LICENSE)），版权归 `JD.com, Inc.`；
- 第三方组件按各自许可证分发，完整清单见 [NOTICE](NOTICE) 与 [docs/third-party.md](docs/third-party.md)，
  许可证全文位于 [LICENSES/](LICENSES/)；
- 发布前请执行合规检查：

```bash
python3 tools/compliance/check_headers.py
```

许可证兼容性风险（Apache-2.0 依赖、Espressif 限制性许可证）与分发义务详见
[开源合规说明](docs/compliance.md)。

---

## 参与贡献

- 提交 Issue / PR 前请阅读 [贡献指南](CONTRIBUTING.md) 与 [行为准则](CODE_OF_CONDUCT.md)；
- 安全问题请勿公开披露，按 [安全策略](SECURITY.md) 私下报告；
- 文档变更请同时更新 `docs/` 与 `docs/en/`。

---

## 相关文档

| 位置 | 内容 |
|------|------|
| [`components/xcp_client/README.md`](components/xcp_client/README.md) | XCP 协议详解（WebSocket 长连接、XIOT JSON 报文） |
| [`components/xmodem/README.md`](components/xmodem/README.md) | XMODEM 发送端状态机实现 |
| [`components/esp_cron/README.md`](components/esp_cron/README.md) | cron 组件用法与相对上游的修改说明 |
| [`tools/recorder_tool/README.md`](tools/recorder_tool/README.md) | PC 侧双路录音分析工具 |
| [`voice/README.md`](voice/README.md) | 提示音资源与授权说明 |
| [`change.md`](change.md) | v1.5.10 及更早版本的中文更新日志 |
