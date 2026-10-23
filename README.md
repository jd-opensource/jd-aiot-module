# JoyInside ESP32-S3

[![Chip](https://img.shields.io/badge/MCU-ESP32--S3-red)](https://www.espressif.com/en/products/socs/esp32-c3)
[![Framework](https://img.shields.io/badge/ESP--IDF-v5.5-blue)](https://docs.espressif.com/projects/esp-idf/en/v5.2.5/esp32c3/get-started/index.html)
[![Language](https://img.shields.io/badge/Language-C-informational)]()

基于 ESP32-S3 的 AI 语音交互固件。集成语音唤醒、云端 AI 对话、音频播放、Wi-Fi/BLE 双模连接、UART 与 MCU 协同、OTA 升级等能力，通过 `configs/` 下的多套配置支持多厂商定制。

当前版本：**v1.7.13**（见 [`main/version.h`](main/version.h)）

---

## 特性

- **AI 语音交互** — 本地唤醒词检测（ESP-SR）+ 云端 ASR/TTS，支持全双工与连续对话
- **双模连接** — Wi-Fi（2.4G 802.11b/g/n）与 BLE（NimBLE，GATT TLS 加密配网）
- **音频管线** — ES8311 DAC 输出 + ES7210 ADC 输入，OPUS 编解码，AV Processor 播放管线
- **UART 协议** — 与主控 MCU 的状态查询、物模型读写、事件上报、产测与 XModem OTA
- **双云接入** — XIoT 物模型云（XCP 协议）+ JoyInside AI 云（WebSocket/WSS）
- **OTA 升级** — 模组自身 A/B 双分区升级，以及 MCU 固件透传升级
- **多厂商定制** — 13 套 `sdkconfig`，差异化唤醒词、语音资源、音量曲线、RMS 阈值

---

## 快速开始

编译前必须先从 `configs/` 复制一份：

```bash
# 1. 进入 ESP-IDF 环境（v5.5.x）
source $IDF_PATH/export.sh

# 2. 选择目标芯片
idf.py set-target esp32s3

# 3. 复制厂商配置（以默认配置为例）
cp configs/sdkconfig.default sdkconfig

# 4. 编译、烧录、监控
idf.py build
idf.py -p COM10 flash monitor    # 退出：Ctrl+]
```

环境要求、硬件引脚、分区表与自检步骤详见 **[快速开始](docs/quick-start.md)**。

---

## 目录结构

```text
joyinside-esp32s3-tk/
├── main/                     应用层
│   ├── main.c                入口：初始化、事件注册、控制台命令
│   ├── state.h               事件 ID 枚举
│   ├── joyinside_global.c    全局状态（对话/音量/使能开关）
│   ├── audio/                音频采集播放、UDP 发送
│   ├── joyinside/            JoyInside AI 云（WSS/JWT/HMAC/有声书）
│   ├── xiot_cloud/           XIoT 物模型云、物模型定义、配置与证书请求
│   ├── uart_protocol/        UART 协议栈（协议帧/物模型/产测/XModem OTA）
│   ├── prox_wakeup/          就近唤醒（UDP 仲裁 + RMS 阈值）
│   ├── scheduler/            设备定时器与倒计时
│   ├── recorder/             UDP 录音调试
│   ├── dev_info/             设备信息 KV 读写
│   └── hardware/             板级抽象（音频编解码器/按键/LCD）
├── components/               可复用组件（12 个）
├── configs/                  多厂商 sdkconfig
├── voice/                    语音提示音资源（按厂商分目录）
├── managed_components/       IDF 包管理器依赖（仅 2 个随仓库提交）
├── third_party/images/       Demo 板 LCD 图片资源
├── tools/recorder_tool/      PC 侧录音分析工具
├── docs/                     文档
├── partitions.csv            分区表（16MB Flash）
├── build_all.sh              批量编译所有厂商配置并打包
├── merge_all.sh              生成 16MB 合并固件
└── CMakeLists.txt            顶层构建配置
```

---

## 文档目录

文档位于 [`docs/`](docs/) 目录：

### 入门与总览

| 文档 | 内容 |
|------|------|
| [快速开始](docs/quick-start.md) | 前置条件、环境搭建、硬件要求、构建烧录、项目结构、控制台命令、常见问题 |
| [关于 JoyInside](docs/about-joyinside.md) | 项目定位、五层架构、核心特性、版本历史 |
| [启动与配网流程](docs/boot-and-provisioning.md) | 从上电到云端就绪的完整流程、状态机、BLE 配网时序、失败排查 |

### 接口参考

| 文档 | 内容 |
|------|------|
| [API 参考](docs/api-reference.md) | 全项目公开接口的函数签名、参数与返回值速查 |
| [Main 应用层 API](docs/main.md) | `main/` 目录下全部模块的接口说明与使用示例 |
| [Components 组件 API](docs/components.md) | `components/` 目录下全部模块的接口说明与使用示例 |
| [云连接模块指南](docs/Joyinside.md) | `main/joyinside/` 各文件职责与完整使用流程 |

### 功能模块

| 文档 | 内容 |
|------|------|
| [IoT连接协议](components/xcp_client/README.md) | IoT长连接协议、报文总览 | 
| [UART 协议规范](docs/uart-protocol.md) | 协议帧格式、全部命令字、载荷布局、物模型 TLV 编码、产测指令 |
| [MCU 固件升级（OTA）](docs/MCU_OTA.md) | 模组经 UART 向 MCU 下发固件的 AT 协商与 XModem 传输对接说明 |
| [模组 OTA](docs/OTA.md) | `components/joyinside_ota/` 的 HTTP 下载与 A/B 分区升级接口 |
| [日志模块](docs/log.md) | `components/joyinside_log/` 分级日志、hex dump、自定义输出 |
| [工具库](docs/util.md) | `components/joyinside_util/` 的 KV、事件总线、定时器、环形缓冲 |

### 定制与运维

| 文档 | 内容 |
|------|------|
| [多厂商定制](docs/vendor-customization.md) | 厂商配置差异对照、新增厂商步骤、语音资源与唤醒词、音量曲线、RMS 阈值 |
| [构建与发布](docs/build-and-release.md) | 版本号管理、批量构建、合并固件与分区偏移、产线烧录 |

---

## 控制台命令

设备启动后提供 `joyinside>` 交互式控制台（UART0，115200）。输入 `help` 查看全部命令。

| 命令 | 说明 |
|------|------|
| `version` | 打印固件版本 |
| `ps` | 内存与任务列表 |
| `log_level <0-4>` | 设置日志等级并持久化 |
| `vol [0-100]` | 设置/查询音量 |
| `tts <text>` | 云端文本转语音 |
| `wifi connect/status/disconnect` | Wi-Fi 操作 |
| `pid` / `setpid ...` | 查看/写入设备 PID 信息 |
| `ls` / `pwd` / `rm` / `download` / `wget` | 文件系统操作 |
| `wake_up` / `reboot` / `reset` | 唤醒测试 / 重启 / 恢复出厂 |

完整的参数说明见 [快速开始 · 控制台命令](docs/quick-start.md#控制台命令)。

---

## 相关仓库文档

部分组件自带独立文档：

| 位置 | 内容 |
|------|------|
| [`components/xcp_client/README.md`](components/xcp_client/README.md) | XCP 协议详解（WebSocket 长连接、XIOT JSON 报文） |
| [`components/xmodem/README.md`](components/xmodem/README.md) | XMODEM 发送端状态机实现 |
| [`tools/recorder_tool/README.md`](tools/recorder_tool/README.md) | PC 侧双路录音分析工具使用说明 |
| [`change.md`](change.md) | 版本更新日志 |

---

## 许可

本项目采用 GPL-2.0 许可，详见 [LICENSE](LICENSE)。第三方组件的许可信息见 [NOTICE](NOTICE)。
