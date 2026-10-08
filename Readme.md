# AIRC_esp32c3

[![Chip](https://img.shields.io/badge/MCU-ESP32--C3-red)](https://www.espressif.com/en/products/socs/esp32-c3)
[![Framework](https://img.shields.io/badge/ESP--IDF-v5.2-blue)](https://docs.espressif.com/projects/esp-idf/en/v5.2.5/esp32c3/get-started/index.html)
[![Language](https://img.shields.io/badge/Language-C-informational)]()

基于 ESP32-C3 的通用 WiFi/BLE 物联网模组固件。模组通过 UART 私有协议与主控 MCU 通信，向上接入京东 XIOT 云平台，配合京东 IoT App 提供 BLE 配网、物模型属性/事件/动作、双路 OTA 与本地定时器等能力。

> 完整业务链路依赖京东 XIOT 云平台侧的产品定义（PID / 物模型）与配套 App，本仓库提供模组侧固件实现。

## 功能特性

- **云端接入** — [xcp_client](components/xcp_client) 协议栈，WSS + TLS 设备证书双向认证，支持物模型属性读写、事件上报、动作调用
- **BLE 配网** — NimBLE 服务端 + GATT TLS 双层安全通道，广播名 `JD.IoT.<BT MAC>`，配网结果含 server_url / token / WiFi 凭据
- **WiFi 管理** — 独立连接状态机，断线指数退避重连（上限 30s），周期扫描与产测定向扫描
- **UART 私有协议** — 与 MCU 交互的完整协议栈：模组状态/控制、物模型读写转发、事件上报、动作执行、产测指令
- **双路 OTA** — 模组固件 OTA（ota_0/ota_1 双分区，进度上报云端）；MCU 固件经 littlefs 缓存后通过 XMODEM 分发升级
- **本地定时器** — 最多 25 条定时/倒计时任务，NVS 持久化，断电保持
- **事件驱动架构** — 基于 esp_event 的多事件循环（耗时任务与短任务分离），应用层 / 组件层 / ESP-IDF 分层解耦

## 系统拓扑

```mermaid
graph LR
    APP[京东 IoT App] <-->|BLE 配网 · GATT TLS| MOD
    MOD[ESP32-C3 通用模组<br/>（本固件）] <-->|UART 私有协议 · XMODEM| MCU[主控 MCU]
    MOD <-->|WiFi · WSS + TLS| CLOUD[京东 XIOT 云平台]
```

## 环境要求

| 项目 | 要求 |
| --- | --- |
| 芯片 | ESP32-C3（最低 REV3） |
| 开发框架 | ESP-IDF v5.2.x（在 v5.2.6 上验证通过） |
| Flash | 4MB，DIO 模式，80MHz |
| 构建工具 | CMake + Ninja（随 ESP-IDF 安装） |
| 宿主机 | Windows / Linux / macOS |

## 目录结构

```
AIRC_esp32c3/
├── CMakeLists.txt                  # 顶层工程配置
├── partitions.csv                  # 分区表
├── sdkconfig                       # IDF 配置（4MB Flash · DIO · 80MHz）
├── merge.py / file_merge_to_bin.py # 量产合并打包脚本
├── doc/                            # 文档
├── main/                           # 应用层
│   ├── main.c                      # app_main 启动入口
│   ├── state_machine/              # 事件定义 + 事件循环 + 业务事件处理
│   ├── uart_protocol/              # 与 MCU 的 UART 协议栈
│   ├── xiot_cloud/                 # 云端业务（物模型、属性上报、OTA 上报）
│   ├── http_auth/                  # HTTP 签名鉴权与配置/证书拉取
│   ├── ota/                        # 模组固件 OTA
│   └── scheduler/                  # 定时器调度与本地定时器业务
└── components/                     # 组件层
    ├── hal_log/                    # 日志 / 事件循环 / 时间 / OS 抽象
    ├── hal_kv_db/                  # 基于 NVS 的 KV 存储
    ├── dev_info/                   # 设备信息 KV 键定义与读写
    ├── wifi_manager/               # WiFi 连接管理器
    ├── nimble_app/                 # BLE 服务端 + GATT TLS 安全通道
    ├── xcp_client/                 # XIOT 云连接协议栈
    ├── littlefs/                   # littlefs 文件系统移植
    └── xmodem/                     # XMODEM 传输实现
```

各模块职责、启动流程与数据流详见 [代码架构说明](doc/ARCHITECTURE.md)。

## 快速开始

### 获取代码

```bash
# 仓库地址按实际发布地址替换
git clone -b esp32c3 https://github.com/jd-opensource/jd-aiot-module.git
cd jd-aiot-module
```

### 编译烧录

在 ESP-IDF 终端（v5.2.x）中执行：

```bash
idf.py build                     # 仓库自带 sdkconfig，无需 set-target
idf.py -p COM10 flash monitor    # COM 口按实际修改；退出 monitor：Ctrl+]
```

量产/批量烧录可用 `merge.py` 产出合并整包 bin（bootloader + 分区表 + 应用），详见 [二次开发手册](doc/User.md)。

### 首次启动验证

1. 日志口（UART0 · GPIO20/21 · 115200）输出固件版本与 `UART initialized`
2. 未配网时模组等待 MCU 通过 UART 0x0201 写入 PID 等信息；信息完整但无 WiFi 凭据时开启 BLE 配网广播
3. App 扫描绑定后依次完成：连 WiFi → NTP 对时 → 拉取配置/证书 → 连接 XIOT 云

排查思路与关键配置项见 [二次开发手册](doc/User.md)。

## 硬件资源

以 JD-AIoT-C3-WROOM-02 模组为例：

| 引脚 | 芯片 IO | 功能 |
| --- | --- | --- |
| 2 | EN | 复位引脚，低电平复位 |
| 3 | GPIO4 | MCU 串口 TX（UART1） |
| 4 | GPIO5 | MCU 串口 RX（UART1） |
| 8 | GPIO9 | BOOT 引脚 |
| 11 | GPIO20 / U0RXD | 日志/烧录串口 RX（UART0） |
| 12 | GPIO21 / U0TXD | 日志/烧录串口 TX（UART0） |
| 16 | GPIO10 | MCU 串口波特率选择：低电平 9600，默认上拉 115200 |

注意 GPIO2 / GPIO8 / GPIO9 为 strapping 引脚（GPIO9 用作 BOOT），外设电平需避免影响启动。引脚宏定义位于 `main/uart_protocol/uart_handler.c`。

### Flash 分区

| 分区 | 类型 | 偏移 | 大小 | 用途 |
| --- | --- | --- | --- | --- |
| nvs | data / nvs | 0x9000 | 80K | KV 存储（设备信息 / WiFi / 证书 / 定时器） |
| otadata | data / ota | 0x1D000 | 8K | OTA 启动分区记录 |
| phy_init | data / phy | 0x1F000 | 4K | RF 校准数据 |
| ota_0 | app / ota_0 | 0x20000 | 1728K | 应用分区 A |
| ota_1 | app / ota_1 | 0x1D0000 | 1728K | 应用分区 B |
| littlefs | data / nvs | 0x380000 | 512K | 文件系统，挂载为 `/data` |

分区定义在 [partitions.csv](partitions.csv)，调整说明见 [二次开发手册](doc/User.md)。

## 文档

| 文档 | 内容 |
| --- | --- |
| [二次开发手册](doc/User.md) | 环境搭建、构建烧录、出包、分区表、GPIO、关键配置 |
| [代码架构说明](doc/ARCHITECTURE.md) | 分层架构、启动流程、事件驱动模型、模块职责与数据流 |
| [二次开发指南](doc/Development.md) | 常见开发任务的代码位置、步骤与示例 |
| [xcp_client](components/xcp_client/README.md) | XIOT 云连接协议栈 |
| [xmodem](components/xmodem/README.md) | XMODEM 传输组件 |

## 二次开发

常见任务入口速览，详细步骤与示例见 [二次开发指南](doc/Development.md)：

| 任务 | 主要改动位置 |
| --- | --- |
| 新增云端物模型属性 | `main/xiot_cloud/object_model.h` + `main/uart_protocol/spec_protocol.c` |
| 新增业务事件 / 状态迁移 | `main/state_machine/event_definitions.h` + `app_event_handlers.c` |
| 新增 UART 命令 | `main/uart_protocol/protocol.h` + `protocol.c` |
| 新增 KV 持久化键 | `components/dev_info/dev_info.h` |
| 新增组件 | `components/` 下新建目录并注册 CMakeLists |

## 贡献

欢迎通过 Issue 与 Pull Request 参与贡献。提交信息遵循 `type(scope): subject` 格式（type 取 `feat` / `fix` / `docs` / `refactor` / `build` / `chore` 等）；较大改动建议先开 Issue 讨论。

## License

待定：正式开源发布前需确定许可证并补充 LICENSE 文件，随后更新本节。
