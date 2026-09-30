# 乐鑫平台接入模组二次开发手册

本手册面向基于本工程进行二次开发的工程师，介绍开发环境搭建、工程结构、构建烧录流程与关键配置。代码架构与模块细节见 [ARCHITECTURE.md](ARCHITECTURE.md)，二次开发操作步骤见 [Development.md](Development.md)。

## 1. 开发准备

开发使用 ESP-IDF v5.2 版本进行编译（本工程在 v5.2.5 上验证通过），其他版本需自行修改适配。

| 项目 | 要求 |
| --- | --- |
| 芯片 | ESP32-C3（最低 REV3） |
| 开发框架 | ESP-IDF v5.2.x |
| 构建工具 | CMake + Ninja（随 ESP-IDF 安装） |
| Flash | 4MB，DIO 模式，80MHz |
| 编译环境 | Windows / Linux / macOS（工程自带脚本兼容 Windows 下 `python`/`python3`） |

### 1.1 搭建开发环境

开发环境安装可参考乐鑫官方文档：

- Windows: https://docs.espressif.com/projects/esp-idf/zh_CN/v5.2.5/esp32c3/get-started/windows-setup.html
- Linux / macOS: https://docs.espressif.com/projects/esp-idf/zh_CN/v5.2.5/esp32c3/get-started/linux-macos-setup.html

安装完成后，在工程目录打开 ESP-IDF 终端（Windows 下可用 VS Code 的 ESP-IDF 扩展，或运行 ESP-IDF 自带的命令行工具），确认 `idf.py --version` 可正常输出。

### 1.2 代码获取

```bash
# 主仓库（需内网 git 权限）
git clone --recursive git@coding.jd.com:IoT_devices/AIRC_esp32c3.git

# 若已克隆主仓库但未带子模块，补齐：
git submodule update --init --recursive
```

工程包含以下 git 子模块，克隆时必须一起获取，否则编译失败：

| 子模块 | 路径 | 说明 |
| --- | --- | --- |
| xcp_client | `components/xcp_client` | XIOT 云连接协议栈（分支 dev_tls） |
| cJSON | `components/xcp_client/thirdparty/cJSON` | JSON 库 |
| mbedtls | `components/xcp_client/thirdparty/mbedtls` | TLS 库（分支 aciga） |

### 1.3 目录总览

```
AIRC_esp32c3/
├── CMakeLists.txt              顶层工程配置
├── partitions.csv              分区表
├── sdkconfig                   IDF 配置
├── merge.py / file_merge_to_bin.py  固件合并脚本（产出版本化整包 bin）
├── main/                       应用层
│   ├── main.c                  app_main 启动入口
│   ├── global.c / include/     全局状态与公共头
│   ├── state_machine/          事件定义 + 事件循环 + 业务事件处理
│   ├── uart_protocol/          与 MCU 的 UART 协议栈
│   ├── xiot_cloud/             云端业务（物模型、属性上报、OTA 上报）
│   ├── http_auth/              HTTP 签名鉴权与配置/证书拉取
│   ├── ota/                    模组固件 OTA
│   ├── scheduler/              定时器调度与本地定时器业务
│   └── timestamp_calc.c        时间戳换算
└── components/                 组件层
    ├── hal_log/                日志 / 事件循环 / 时间 / OS 抽象
    ├── hal_kv_db/              基于 NVS 的 KV 存储
    ├── dev_info/               设备信息 KV 键定义与读写
    ├── wifi_manager/           WiFi 连接管理器
    ├── nimble_app/             BLE 服务端 + GATT TLS 安全通道
    ├── xcp_client/             XIOT 云连接协议栈（含 cJSON，git 子模块）
    ├── littlefs/               littlefs 文件系统移植
    └── xmodem/                 XMODEM 传输实现
```

各模块职责、启动流程、数据流详见 [ARCHITECTURE.md](ARCHITECTURE.md)。

## 2. 构建与烧录

### 2.1 命令行编译烧录

```bash
# 首次编译需设置目标芯片（仓库已带 sdkconfig，可跳过）
idf.py set-target esp32c3

# 编译
idf.py build

# 烧录并打开日志串口（COM 口按实际修改）
idf.py -p COM10 flash monitor

# 退出 monitor: Ctrl+]
```

日志串口为 U0TXD/U0RXD，波特率 115200。

### 2.2 版本号管理

固件版本定义在 `main/version.h` 的 `FIRM_VERSION`（当前 1.1.15）。发布固件请修改此宏后再编译；使用 `merge.py` 打包时会自动写入版本号（见 2.3）。

### 2.3 出包（版本化合并固件）

`merge.py` 用于产出量产烧录文件：把传入的版本号写回 `main/version.h`、执行 `idf.py build`、把 bootloader/分区表/应用合并成单个 bin。

```bash
# 在 ESP-IDF 终端中执行（需已 export IDF_PATH）
python merge.py 1.1.16
```

产物输出到 `AppBuild/firmware/`：

| 文件 | 用途 |
| --- | --- |
| `JDIoT_ModuleC3_<版本>.bin` | bootloader+分区表+应用 合并整包，用于全新烧录 |
| `JDIoT_ModuleC3_<版本>_ota.bin` | 仅应用，用于 OTA 升级包 |
| `JDIoT_ModuleC3_<版本>.elf` | 调试符号 |

`merge.py` 不带参数时会沿用 `version.h` 中当前版本号。脚本内部使用 `IDF_PATH` 环境变量调用 `idf.py build`，因此必须在 ESP-IDF 环境中运行。

### 2.4 烧录测试

单台调试直接用 `idf.py flash`。多台/产线烧录建议使用合并 bin 配合乐鑫批量烧录工具（flash_download_tool），按分区表偏移烧录；`_ota.bin` 烧录到当前运行分区之外的 OTA 分区即可模拟升级流程。

## 3. 分区表

默认分区表（esp32c3 4MB flash），定义在 `partitions.csv`：

| Name | Type | SubType | Offset | Size | 说明 |
| --- | --- | --- | --- | --- | --- |
| nvs | data | nvs | 0x9000 | 80K | KV 存储（设备信息/WiFi/证书/定时器） |
| otadata | data | ota | 0x1d000 | 8K | OTA 启动分区记录 |
| phy_init | data | phy | 0x1f000 | 4K | RF 校准数据 |
| ota_0 | app | ota_0 | 0x20000 | 1728K | 固件分区 A，可按需调整，地址需对齐 0x10000 |
| ota_1 | app | ota_1 | 0x1D0000 | 1728K | 固件分区 B，可按需调整，地址需对齐 0x10000 |
| littlefs | data | nvs | 0x380000 | 512K | 文件系统，挂载为 /data（MCU 固件缓存、资源文件） |

调整分区注意事项：

- 修改后需重新 `idf.py build` 并全新烧录（合并 bin 烧录会一并写入新分区表）。
- `ota_0`/`ota_1` 大小决定单固件上限，两者之和不可超过 flash 减去数据分区的余量。
- `littlefs` 分区存放下发的 MCU OTA 固件（上限约 1MB，见 `XMODEM_MCU_FIRMWARE_MAX_SIZE`）与资源文件，压缩该分区前请确认 MCU 固件尺寸需求。

## 4. GPIO 分配表

建议开发者规划 UART1 用于产测通信。

JD-AIoT-C3-WROOM-02 模组：

| 引脚序号 PIN | 芯片 IO | 功能 |
| --- | --- | --- |
| 2 | EN | 复位引脚，低电平复位 |
| 3 | GPIO4 | MCU 串口通信 TX1 |
| 4 | GPIO5 | MCU 串口通信 RX1 |
| 8 | GPIO9 | BOOT 引脚 |
| 11 | GPIO20, U0RXD | debug/串口烧录固件 RX0 |
| 12 | GPIO21, U0TXD | debug/串口烧录固件 TX0 |
| 16 | GPIO10 | MCU 通信串口 9600 波特率使能引脚 |

引脚在代码中的定义位置：

- MCU 串口（UART1）: `main/uart_protocol/uart_handler.c` 中 `UART_TX_PIN`(GPIO4)、`UART_RX_PIN`(GPIO5)、`UART_PORT_NUM`(UART_NUM_1)、`UART_BAUD_RATE`(115200)
- 9600 波特率选择: 上电采样 `UART_STANDBY_BAUD_ENABLE_IO`(GPIO10)，低电平时 UART1 使用 9600，高电平（默认上拉）使用 115200

修改引脚后需同步评估硬件连接与模组原理图；注意 GPIO2/GPIO8/GPIO9 属 ESP32-C3 的 strapping 引脚（本工程 GPIO9 用作 BOOT），外设电平需避免影响启动。

## 5. 关键配置项

| 配置 | 位置 | 默认值 | 说明 |
| --- | --- | --- | --- |
| 固件版本 | `main/version.h` `FIRM_VERSION` | 1.1.15 | OTA 与 UART 0x0103 上报的版本来源 |
| MCU 串口波特率 | `main/uart_protocol/uart_handler.c` `UART_BAUD_RATE` | 115200 | 与 MCU 对接的主波特率 |
| BLE 配网超时 | `main/state_machine/app_event_handlers.c` `NET_CONFIG_TIMEOUT` | 30 分钟 | 超时后停止广播并复位状态 |
| UART keepalive 周期 | `main/main.c` `UART_KEEPLIVE_TIME_SEC` | 60 秒 | 周期向 MCU 发 0x0108 保活 |
| 定时器条数 | `main/scheduler/air_conditioner_timer.h` `TIMER_PROP_MAX_NUM` | 25 | 本地定时器/倒计时上限 |
| MCU 固件 OTA 上限 | `main/uart_protocol/xmodem_ota.h` `XMODEM_MCU_FIRMWARE_MAX_SIZE` | 500*1024 | 超过则拒绝 MCU OTA |
| NTP 服务器 | `main/state_machine/app_event_handlers.c` `init_ntp()` | 9 个国内 NTP | 时区 TZ=CST-8 |
| 日志等级 | `main/main.c` `hal_log_set_level()` | INFO | 调试 UART 协议可临时改为 DEBUG |
| 公有配置默认地址 | `components/dev_info/dev_info.h` `PUBLIC_CONFIG_REQUEST_DEFAULT_URL` | 京东 API | BLE 配网未下发 server_url 时的兜底 |

`idf.py menuconfig` 可调整 sdkconfig 项目（Flash 模式、串口、日志口等）；仓库随附 `sdkconfig` 已按 4MB/DIO/80MHz 配好，一般无需改动。

## 6. 首次启动与验证

1. 烧录后上电，日志口（UART0, 115200）应看到 `JD IoT Module App Version: 1.1.15` 与 `UART initialized`。
2. 模组未配网时状态机停在 `SYSTEM_STATUS_WAIT_UART_INFO`（等待 MCU 通过 UART 0x0201 写入 PID 等信息）；若信息完整但无 WiFi 凭据，则进入 BLE 配网广播（设备名 `JD.IoT.<BT MAC>`）。
3. 用京东配套 App 扫描绑定后，模组依次完成：连 WiFi → NTP 对时 → 拉取配置/证书 → 连接 XIOT 云。日志中依次出现 `WIFI_MGR_EVENT_GOT_IP`、`NTP time sync success`、`xcp connect(1)`。
4. 云端连接成功后每 10 秒打印一次堆内存信息与固件版本心跳。

若卡在某一步，排查顺序：WiFi 凭据（NVS KV `ssid`/`passwd`）→ 证书是否申请成功（`config_login` 日志）→ 云地址（KV `access_url`）。

## 7. 二次开发指引（速览）

详细步骤、代码位置与示例见 [Development.md](Development.md)：

- 新增/修改云端物模型属性: `main/xiot_cloud/object_model.h` + `main/uart_protocol/spec_protocol.c`
- 新增业务事件与状态迁移: `main/state_machine/event_definitions.h` + `app_event_handlers.c`
- 新增 UART 命令: `main/uart_protocol/protocol.h` + `protocol.c`
- 新增 KV 存储键: `components/dev_info/dev_info.h`
- 新增组件: `components/` 下建目录并注册 CMakeLists

提交代码时遵循 `rules/git-commit-message.mdc` 的格式（`type(scope): subject`，type 取 feat/fix/docs 等）。
