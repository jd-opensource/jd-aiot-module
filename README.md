# JoyInside ESP32-S3 + US673 Firmware

<div align="center">

**面向 AI 音箱与有声内容终端的双芯片参考固件**

ESP32-S3 负责联网、云端会话与系统编排，US673 负责本地唤醒、音频编解码与播放。

[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-5.5.4-E7352C?logo=espressif&logoColor=white)](https://github.com/espressif/esp-idf/releases/tag/v5.5.4)
[![Target](https://img.shields.io/badge/target-ESP32--S3-000000?logo=espressif&logoColor=white)](https://www.espressif.com/en/products/socs/esp32-s3)
[![Firmware](https://img.shields.io/badge/firmware-2.1.2-2ea44f)](docs/版本更新说明.md)
![Language](https://img.shields.io/badge/language-C-00599C?logo=c&logoColor=white)

</div>

---

## 项目概览

本项目是基于 **ESP-IDF 5.5.4** 开发的 ESP32-S3 固件，面向搭载 **US673 语音协处理器**的参考硬件。系统采用双芯片分工：

- **ESP32-S3**：Wi-Fi / BLE 配网、云端 WebSocket/TLS 会话、设备状态管理、音频资源拉流、OTA 与业务编排。
- **US673**：本地关键词唤醒、麦克风音频处理、音频编解码与扬声器播放。
- **芯片间通信**：UART2，1 Mbps，使用 CIAS 帧协议传输控制指令、音频数据及升级数据。

> [!IMPORTANT]
> 本固件针对特定参考硬件、云服务和 US673 配套固件开发，并非可直接运行于任意 ESP32-S3 开发板的通用示例。

## 核心能力

| 能力 | 说明 |
| --- | --- |
| 本地语音唤醒 | 由 US673 执行关键词检测，唤醒事件通过 CIAS 协议上报 |
| 云端语音对话 | 通过 WebSocket/TLS 建立会话，支持音频上行、识别结果与 TTS 音频下行 |
| BLE 配网 | 基于 NimBLE 的 GATT 配网流程，完成 Wi-Fi 与设备接入信息配置 |
| 音频播放 | 支持提示音、云端 TTS、有声书及音乐流式播放，并支持唤醒打断与续播 |
| 设备云连接 | 支持设备状态上报、属性控制及远程业务指令 |
| 双芯片 OTA | 支持 ESP32-S3 应用升级及 US673 固件透传升级，可生成组合 OTA 包 |
| 运行监控 | 提供任务、内存和系统运行状态监控能力 |
| 可配置交互 | 支持单轮/多轮对话、唤醒词匹配和音量映射等编译期配置 |

## 系统架构

```mermaid
flowchart LR
    User([用户])
    Cloud[JoyInside / 设备云服务]

    subgraph Device[终端设备]
        ESP["ESP32-S3<br/>网络与业务主控"]
        US["US673<br/>语音协处理器"]
        MIC[麦克风]
        SPK[扬声器]

        MIC --> US
        US --> SPK
        ESP <-->|UART2 · 1 Mbps · CIAS| US
    end

    Phone[手机 / 配网端] <-->|BLE GATT| ESP
    ESP <-->|Wi-Fi · HTTPS · WSS| Cloud
    User --> MIC
    SPK --> User
```

典型语音链路：

1. US673 在本地完成关键词检测并向 ESP32-S3 上报唤醒事件。
2. ESP32-S3 建立或复用云端会话，接收 US673 输出的麦克风音频并上传。
3. 云端完成语义处理并返回文本、控制指令或 TTS 音频。
4. ESP32-S3 将音频流经 CIAS 协议发送至 US673 解码播放。

## 硬件与软件要求

### 参考硬件

| 项目 | 要求 |
| --- | --- |
| 主控 | ESP32-S3 |
| 语音芯片 | US673 |
| Flash | 16 MB |
| PSRAM | 必需，当前配置为 Octal PSRAM 80 MHz |
| 芯片通信 | UART2，1 Mbps |
| 调试接口 | USB Serial/JTAG，串口监视波特率 115200 |

当前参考设计中的 US673 连接如下：

| 信号 | ESP32-S3 GPIO |
| --- | ---: |
| UART2 TX | GPIO17 |
| UART2 RX | GPIO18 |
| US673 电源控制 | GPIO9，低电平开启 |

修改引脚、Flash 容量或存储布局前，请同步检查驱动配置、分区表和硬件原理图。

### 开发环境

- [ESP-IDF v5.5.4](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32s3/get-started/index.html)
- CMake 3.16 或更高版本
- Git
- 支持 ESP32-S3 USB Serial/JTAG 的数据线与驱动
- 与当前 ESP32 固件版本匹配的 US673 固件

## 快速开始

### 1. 获取源码

```bash
git clone https://github.com/jd-opensource/jd-aiot-module.git
cd jd-aiot-module
```

### 2. 激活 ESP-IDF 5.5.4 环境

请先按照 ESP-IDF 官方文档完成安装，再在对应终端中导出环境变量。

Linux / macOS：

```bash
. "$HOME/esp/esp-idf/export.sh"
```

Windows PowerShell：

```powershell
& "$env:IDF_PATH\export.ps1"
```

确认版本：

```bash
idf.py --version
```

预期使用 `ESP-IDF v5.5.4`。

### 3. 配置并构建

```bash
idf.py set-target esp32s3
idf.py menuconfig   # 可选：调整项目配置
idf.py build
```

构建过程会同时：

- 编译 ESP32-S3 应用固件；
- 根据 `partitions.csv` 生成自定义分区表；
- 将 `voice/default_mp3/` 打包为 `voice` SPIFFS 分区镜像。

成功后，终端应显示：

```text
Project build complete.
```

### 4. 烧录并查看日志

```bash
idf.py -p <PORT> flash monitor
```

常见端口示例：

- Windows：`COM5`
- Linux：`/dev/ttyACM0`
- macOS：`/dev/cu.usbmodem*`

退出串口监视器：`Ctrl+]`。

> [!NOTE]
> 首次量产或 US673 救砖需要使用芯片厂商工具单独烧录 US673 整包固件；`idf.py flash` 只负责 ESP32-S3 侧镜像。

## 项目配置

主要配置入口位于 `main/Kconfig.projbuild`，可通过 `idf.py menuconfig` 调整：

| 配置 | 说明 | 默认值 |
| --- | --- | --- |
| `WAKEUP_WORD` | 用于匹配云端识别文本的唤醒词，必须与 US673 KWS 模型一致 | `你好东东` |
| `DIALOGUE_MODE` | 单轮或多轮对话模式 | 单轮 |
| `VOLUME_MODE` | 默认、对数或自定义音量映射 | 默认映射 |
| `NEAR_WAKE_ENABLE_DEFAULT` | 就近唤醒仲裁实验开关 | 关闭 |

> [!WARNING]
> 更换唤醒词不能只修改 ESP32-S3 配置，必须同时更换匹配的 US673 KWS 固件，否则唤醒与云端文本过滤行为会不一致。

## 分区布局

当前分区表面向 16 MB Flash：

| 分区 | 类型 | 偏移 | 大小 | 用途 |
| --- | --- | ---: | ---: | --- |
| `nvs` | Data / NVS | `0x9000` | 80 KB | 设备配置与持久化数据 |
| `otadata` | Data / OTA | `0x1D000` | 8 KB | OTA 启动信息 |
| `phy_init` | Data / PHY | `0x1F000` | 4 KB | 射频初始化数据 |
| `ota_0` | App / OTA | `0x20000` | 4 MB | 应用分区 A |
| `ota_1` | App / OTA | `0x420000` | 4 MB | 应用分区 B |
| `voice` | Data / SPIFFS | 自动 | 3 MB | 提示音资源 |
| `mcu` | Data / SPIFFS | 自动 | 1 MB | MCU 相关资源 |
| `us673_ota` | Data / SPIFFS | 自动 | 2 MB | US673 OTA 镜像暂存区 |

不同板型或分支可能采用不同分区规划。烧录前务必确认固件、分区表与硬件型号一致。

## 双芯片固件与 OTA

ESP32-S3 与 US673 的协议和功能会同步演进，因此两侧固件必须按匹配版本升级。

### US673 镜像类型

| 文件类型 | 用途 | 注意事项 |
| --- | --- | --- |
| `*.fw` | 完整固件，用于首次量产或救砖 | 使用 US673 厂商串口工具直接烧录 |
| `*_byle_ota.bin` | OTA 升级镜像 | 由 ESP32-S3 经 CIAS 协议透传，不能作为完整固件直烧 |

### 生成发布镜像

完成 `idf.py build` 后，可在 Bash 环境中运行：

```bash
./merge_all.sh default
```

脚本会在 `images/<version>/default/` 下生成：

- `jd-iot-s3_<version>_all.bin`：16 MB ESP32-S3 全量镜像；
- `jd-iot-s3_<version>_ota.bin`：ESP32-S3 应用镜像，存在匹配的 US673 OTA 文件时生成双芯片组合 OTA 包。

`merge_all.sh` 属于发布打包工具，不是常规开发构建的必需步骤。脚本会重建对应输出目录，请勿在其中保存手工文件。

## 目录结构

```text
.
├── main/                         # 应用入口与项目级 Kconfig
├── components/
│   ├── core/app_core/            # 事件、状态与应用核心
│   ├── driver/                   # US673、AT UART 等硬件驱动
│   ├── net/                      # Wi-Fi、HTTP、NimBLE、XCP、XMODEM
│   ├── service/                  # AI 云、IoT 云、音频、BLE、监控等服务
│   └── lib/                      # 日志、OTA、通用工具与第三方库
├── voice/default_mp3/            # 提示音资源
├── tools/                        # 串口监视、录音与辅助工具
├── docs/                         # 版本说明
├── CMakeLists.txt                # ESP-IDF 顶层工程配置
├── partitions.csv                # 16 MB Flash 分区表
├── sdkconfig                     # 当前参考配置
└── merge_all.sh                  # 全量镜像与组合 OTA 打包脚本
```

## 版本与更新记录

当前固件版本：**2.1.2**。

版本号由 `components/lib/joyinside_util/version.h` 统一维护，并用于设备版本上报、AT 查询及发布镜像命名。升级版本时应同步更新并验证 US673 配套固件。

完整变更记录见：[docs/版本更新说明.md](docs/版本更新说明.md)。

## 云服务与设备凭据

完整的云端对话和设备控制能力依赖已授权的 JoyInside/设备云服务及设备凭据。源码构建成功并不代表设备能够在未经授权的情况下接入生产服务。

- 不要将设备私钥、Access Key、Wi-Fi 密码或生产令牌提交到 Git；
- 应在生产或烧录阶段通过受控流程注入设备身份；
- 调试日志、Issue 和 Pull Request 中必须移除设备标识及敏感信息；
- 面向量产的配置应单独评审 TLS 校验、Secure Boot、Flash Encryption 和密钥存储策略。

## 开发与提交建议

提交变更前建议至少完成：

```bash
idf.py build
```

涉及协议、音频或升级流程的变更，还应在真实硬件上验证：

- ESP32-S3 与 US673 的启动和版本匹配；
- BLE 配网及 Wi-Fi 重连；
- 唤醒、对话、TTS 和有声书播放；
- OTA 中断恢复及升级后的版本确认。

请保持改动聚焦，并避免提交构建产物、真实设备凭据、供应商固件和未经授权的音频资源。

## 许可证与第三方组件

当前仓库根目录尚未声明统一的项目许可证。在权利人明确授权前，本仓库内容**不代表授予复制、修改、分发或商业使用许可**。

项目引用的 Espressif 组件、uthash 及其他第三方代码分别遵循其所在目录中的许可证文件；第三方许可证不等同于本项目整体许可证。对外发布前应完成源码、二进制固件和音频资源的授权审查。

---

<div align="center">

如需了解版本变化，请查看 [版本更新说明](docs/版本更新说明.md)。

</div>
