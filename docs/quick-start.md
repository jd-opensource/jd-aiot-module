# 快速开始
> [English](en/quick-start.md) | 简体中文

本手册面向基于本工程（固件版本 **v1.7.19**，见 [`main/version.h`](../main/version.h)）进行二次开发的工程师，介绍开发环境搭建、硬件引脚、构建烧录流程、控制台命令与常见错误处理。

> 完整的函数签名、参数说明与返回值，请参阅 [API 参考文档](api-reference.md)；`main/` 与 `components/` 的模块接口分别见 [Main 应用层 API](main.md) 和 [Components 组件 API](components.md)。

---

## 前置条件

### 环境要求

| 项目 | 要求 |
|------|------|
| 芯片 | ESP32-S3，须外接 **Octal(OPI) PSRAM** |
| 开发框架 | ESP-IDF **v5.5.x**（本仓库 [`sdkconfig.defaults`](../sdkconfig.defaults) 由 **ESP-IDF 5.5.4** 生成，建议使用同版本） |
| Python | **3.9 及以上**（ESP-IDF v5.5 的最低要求，随 IDF 工具链安装） |
| 构建工具 | CMake + Ninja（随 ESP-IDF 安装） |
| Flash | **16MB**，80MHz；开启 Flash 模式自动探测（`CONFIG_ESPTOOLPY_FLASH_MODE_AUTO_DETECT=y`，候选模式 `QIO`） |
| PSRAM | **Octal(OPI) 模式**、80MHz（`CONFIG_SPIRAM_MODE_OCT=y`、`CONFIG_SPIRAM_SPEED_80M=y`） |
| 主机环境 | Windows / Linux / macOS；`build_all.sh`、`merge_all.sh` 需要 bash（Windows 下用 Git Bash 执行） |
| 网络 | 首次编译需能访问 `components.espressif.com` 下载托管组件 |

推荐模组：ESP32-S3-WROOM-1 **N16R8**（16MB Flash + 8MB Octal PSRAM）。

> 工程开启了 `CONFIG_SPIRAM=y` 与 `CONFIG_SPIRAM_BOOT_INIT=y`，**PSRAM 缺失或模式不符会导致启动失败**；不带 PSRAM 或使用 Quad(SPI) PSRAM 的模组需自行调整 `sdkconfig.defaults`（或对应厂商的 `configs/sdkconfig.vendor.*`）。分区表按 16MB Flash 布局，换用 8MB Flash 模组需同步修改 [`partitions.csv`](../partitions.csv)。

环境安装参考乐鑫官方文档（安装后在工程目录打开 ESP-IDF 终端，确认 `idf.py --version` 可正常输出）：

- Windows：https://docs.espressif.com/projects/esp-idf/zh_CN/release-v5.5/esp32s3/get-started/windows-setup.html
- Linux / macOS：https://docs.espressif.com/projects/esp-idf/zh_CN/release-v5.5/esp32s3/get-started/linux-macos-setup.html

代码获取：

```bash
git clone https://github.com/jd-opensource/jd-aiot-module.git
```

### 主机环境差异（Windows / macOS / Linux）

| 项目 | Windows | macOS | Linux |
|------|---------|-------|-------|
| 安装脚本 | `install.bat`（CMD）或 `install.ps1`（PowerShell） | `./install.sh` | `./install.sh` |
| 激活环境 | `export.bat` 或 `. $HOME\esp\esp-idf\export.ps1` | `source $IDF_PATH/export.sh` | `source $IDF_PATH/export.sh` |
| UART 桥串口名 | `COMx`（如 `COM10`） | `/dev/cu.usbserial-*`、`/dev/cu.SLAB_USBtoUART`、`/dev/cu.wchusbserial*` | `/dev/ttyUSB0`、`/dev/ttyUSB1` |
| 原生 USB-JTAG 串口名 | `COMx`（USB 串行设备） | `/dev/cu.usbmodem*` | `/dev/ttyACM0` |
| 串口驱动 | CP210x / CH340 需装厂商驱动 | CP210x 需装 Silicon Labs 驱动，CH34x 需装 WCH 驱动 | 内核自带 `cp210x` / `ch341` |
| 串口访问权限 | 无需额外配置 | 通常无需 `sudo` | 用户须加入 `dialout`（Debian/Ubuntu）或 `uucp`（Arch）组 |
| bash 脚本 | 在 Git Bash 中执行 `build_all.sh` | 直接 `./build_all.sh` | 直接 `./build_all.sh` |

各平台补充说明：

- **Windows**：优先使用安装器生成的“ESP-IDF PowerShell”/“ESP-IDF CMD”快捷方式激活环境；`build_all.sh` 依赖 `zip`、`dd`、`tr`，Git Bash 默认不含 `zip`，需额外安装或改用 WSL。COM 号 ≥10 时用 `-p COM10` 明确指定。
- **macOS**：用 `ls /dev/cu.*` 查看端口，`/dev/cu.*` 与 `/dev/tty.*` 成对出现，**必须选 `cu.*`**；原生 USB-JTAG 免驱，CP210x 在较新 macOS 上需手动安装驱动。
- **Linux**：串口权限不足时执行 `sudo usermod -aG dialout $USER` 后**重新登录**；`ModemManager`、`brltty` 可能抢占 CH34x/CP210x 串口（表现为端口一闪即逝），可临时 `sudo systemctl stop ModemManager` 或在 udev 规则中忽略该设备。

### USB Serial/JTAG 与串口识别

ESP32-S3 有两类可用的 USB 串口，识别方式不同：

| 通道 | 硬件 | Windows | macOS | Linux |
|------|------|---------|-------|-------|
| UART 桥 | 板载 CP2102/CH340/CH343 等 USB-UART 芯片 | `COMx`（Silicon Labs CP210x / USB-SERIAL CH340） | `/dev/cu.usbserial-*`、`/dev/cu.SLAB_USBtoUART` | `/dev/ttyUSB0` |
| 原生 USB-JTAG | ESP32-S3 内置 USB-Serial-JTAG（GPIO19/GPIO20） | `COMx`（USB 串行设备） | `/dev/cu.usbmodem*` | `/dev/ttyACM0` |

- 本工程控制台配置为 `CONFIG_ESP_CONSOLE_UART_DEFAULT=y`（UART0，115200），并开启第二控制台 `CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG=y`：[`main.c`](../main/main.c) 在 `console_repl_start()` 中安装 USB-Serial-JTAG 驱动并调用 `usb_serial_jtag_vfs_use_driver()`，随后 `esp_console_new_repl_uart()` 把 VFS 控制台切回 UART0。因此 **`joyinside>` 交互式 REPL 只在 UART0**，USB-JTAG 口主要用于观察启动早期的 ROM/bootloader 日志。
- 烧录时两个口都可用（原生 USB-JTAG 无需外部桥接芯片），但同时接入两个 USB 口时 `idf.py` 可能自动选错端口，务必用 `-p` 指定。
- 验证端口是否可通信：

  ```bash
  # 端口已接好、芯片可进入下载模式时执行（子命令随 esptool 版本略有差异，可用 -h 查看）
  esptool.py -p /dev/ttyUSB0 chip_id      # Windows: -p COM10
  ```

### 硬件要求

音频通路（必需）：

| 功能 | 器件 | 引脚 |
|------|------|------|
| 输出 DAC | ES8311 | I2S DOUT=GPIO8，I2S MCLK=GPIO16，BCLK=GPIO9，WS=GPIO45，PA 使能=GPIO48 |
| 输入 ADC | ES7210（TDM 4 通道） | I2S DIN=GPIO10 |
| 编解码器控制 | ES8311 + ES7210 共用 I2C | SDA=GPIO17，SCL=GPIO18 |

引脚定义见 [`board.c`](../main/hardware/board.c)；输入侧使用 TDM 模式并同时选中 `I2S_TDM_SLOT0`–`I2S_TDM_SLOT3`。

通信与调试接口：

| 接口 | 说明 |
|------|------|
| MCU 串口（UART1） | TX=GPIO11，RX=GPIO12，默认 115200（`CONFIG_JOYINSIDE_UART_BAUDRATE`）；GPIO1 为上电采样引脚，低电平则切换到 9600 波特率 |
| 日志/烧录串口（UART0） | 115200，主控制台，`joyinside>` REPL 绑定在此 |
| USB Serial/JTAG | 第二控制台与原生 USB 烧录口，详见上一节 |

可选外设（当前默认配置下均未启用，需按厂商配置或代码开关打开）：

| 外设 | 引脚 | 启用条件 |
|------|------|----------|
| 按键 | GPIO14 | 仅 `CONFIG_VENDOR_DEMO` 参与编译；且 [`main.c`](../main/main.c) 中 `botton_init()` 初始化当前被 `#if 0` 关闭 |
| LCD | NV3002B/NV3022B，SCLK=GPIO1，MOSI=GPIO0，CS=GPIO38，DC=GPIO2，RST=GPIO42，BL=GPIO41，POWER=GPIO40 | 仅 `CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE=y`（目前只有 `configs/sdkconfig.vendor.demo` 打开） |
| 电池监测 | — | `components/battery` 仅保留电压读取，电量/充电状态检测被 `#if 0` 屏蔽；业务侧未调用 `battery_init()`，当前未启用 |

> **strapping 引脚提示**：GPIO0、GPIO45、GPIO46 是 ESP32-S3 的 strapping 引脚，本工程将 GPIO45 用作 I2S WS、GPIO0 用作 LCD MOSI（demo），硬件上电时的电平需评估，避免影响启动与 VDD_SPI 电压选择。

### 软件依赖与配置文件

- **`sdkconfig` 由配置文件自动生成**：根目录 [`CMakeLists.txt`](../CMakeLists.txt) 通过 `SDKCONFIG_DEFAULTS` 把 `sdkconfig.defaults` 与 `sdkconfig.vendor` 合并生成 `sdkconfig`。切换厂商时，把 `configs/sdkconfig.vendor.<厂商>` 复制为根目录 `sdkconfig.vendor`，删除旧 `sdkconfig` 后重新编译。
- `managed_components/` 与 `dependencies.lock` 已被 `.gitignore` 忽略，**首次编译需联网**由 IDF Component Manager 从组件仓库拉取；仅 `espressif__esp-sr` 与 `jason-mao__av_processor` 两个组件随仓库提交。
- 分区表固定为 [`partitions.csv`](../partitions.csv)（`CONFIG_PARTITION_TABLE_CUSTOM=y`），按 16MB Flash 布局：

  | 分区 | 类型 | 偏移 | 大小 | 说明 |
  |------|------|------|------|------|
  | nvs | data/nvs | 0x9000 | 80K | KV 存储（设备信息 / Wi-Fi 凭据 / 音量等） |
  | otadata | data/ota | 0x1d000 | 8K | OTA 启动分区记录 |
  | phy_init | data/phy | 0x1f000 | 4K | RF 校准数据 |
  | ota_0 | app/ota_0 | 0x20000 | 4M | 主固件分区 |
  | ota_1 | app/ota_1 | 0x420000 | 4M | 备份固件分区，支持 OTA 回滚 |
  | voice | data/spiffs | 0x820000 | 3M | SPIFFS，语音提示音资源（挂载点 `/v`） |
  | model | data/spiffs | 0xB20000 | 3M | SPIFFS，唤醒词模型 `srmodels.bin` |
  | mcu | data/spiffs | 0xE20000 | 1M | SPIFFS，MCU 固件存放（挂载点 `/mcu`） |

  分区表结束于 `0xF20000`，剩余空间未分配。[`merge_all.sh`](../merge_all.sh) 生成的 16MB 合并固件按上表偏移（bootloader `0x0`、分区表 `0x8000`、otadata `0x1d000`、app `0x20000`、voice `0x820000`、model `0xB20000`）拼接。

- 语音资源由 `CONFIG_VOICE_PATH` 指定（默认 `voice/default`），编译时打包进 voice 分区，各厂商目录见 [`configs/`](../configs) 与 `voice/`。
- 唤醒词模型由 `CONFIG_SR_WN_*` 系列选项选择（由 `CONFIG_VENDOR_*` 自动选中），构建产物为 `build/srmodels/srmodels.bin`；`espressif__esp-sr` 组件已通过 `esptool_py_flash_to_partition()` 把它挂到 `idf.py flash` 上，自动写入 model 分区。

### 环境自检

在 ESP-IDF 终端中依次执行，确认输出正常：

```bash
idf.py --version          # 应输出 ESP-IDF v5.5.x（本仓库以 v5.5.4 验证）
python --version          # 应为 Python 3.9 及以上（仅有 python3 时改用 python3 --version）
git --version

# 首次生成 sdkconfig 后，确认目标芯片、Flash 与 PSRAM 配置符合硬件
grep -E "CONFIG_IDF_TARGET=|CONFIG_ESPTOOLPY_FLASHSIZE=|CONFIG_SPIRAM_MODE_OCT|CONFIG_SPIRAM_SPEED_80M" sdkconfig
```

---

## 构建与烧录

### 1. 设置 ESP-IDF 环境

```bash
# Linux / macOS
source $IDF_PATH/export.sh

# Windows（ESP-IDF CMD 窗口）
export.bat

# Windows（PowerShell）
. $HOME\esp\esp-idf\export.ps1
```

### 2. 确认目标芯片

[`sdkconfig.defaults`](../sdkconfig.defaults) 已包含 `CONFIG_IDF_TARGET="esp32s3"`，干净工作树首次编译会按该值确定目标芯片（[`build_all.sh`](../build_all.sh) 即依赖该行为，脚本中并未调用 `set-target`）。若此前用其他芯片构建过、或报目标芯片不匹配，再显式指定（会清空 `sdkconfig` 与 `build/`，之后需重新应用厂商配置）：

```bash
idf.py set-target esp32s3
```

### 3. 应用厂商覆盖配置（选择厂商时）

工程根目录的 [`CMakeLists.txt`](../CMakeLists.txt) 通过 `SDKCONFIG_DEFAULTS` 合并公共默认配置与厂商覆盖配置：

```cmake
set(SDKCONFIG_DEFAULTS
    "${CMAKE_SOURCE_DIR}/sdkconfig.defaults"
    "${CMAKE_SOURCE_DIR}/sdkconfig.vendor"
)
```

`configs/` 下不再保存完整 `sdkconfig`，只保存厂商差异项 `sdkconfig.vendor.<厂商>`。构建某个厂商时把它复制为根目录 `sdkconfig.vendor`：

```bash
# 使用默认厂商（唤醒词"你好，东东"）
cp configs/sdkconfig.vendor.default sdkconfig.vendor

# 或指定厂商，例如好太太
cp configs/sdkconfig.vendor.haotaitai sdkconfig.vendor

# 删除旧 sdkconfig，确保按 sdkconfig.defaults + sdkconfig.vendor 重新生成
rm -f sdkconfig sdkconfig.old
```

`configs/` 下共 16 套厂商覆盖配置（文件名 `sdkconfig.vendor.` 之后的部分即厂商标识）：

| 配置文件 | 厂商 | 产品 | 唤醒词 / 语音资源 |
|----------|------|------|-------------------|
| `sdkconfig.vendor.default` | 默认配置 | — | 你好，东东；`voice/default` |
| `sdkconfig.vendor.haotaitai` | 好太太 | — | 小好小好；`voice/haotaitai` |
| `sdkconfig.vendor.tongshijie` | 童视界 | — | 小童小童 + 你好，东东；`voice/tongshijie` |
| `sdkconfig.vendor.meiling` | 美菱 | — | 你好，东东；`voice/meiling` |
| `sdkconfig.vendor.xiangshan` | 香山 | — | 你好，东东；`voice/default`；对话超时改为 2 分钟 |
| `sdkconfig.vendor.ailishite` | 艾力斯特 | — | 你好，东东；`voice/40309` |
| `sdkconfig.vendor.zhihuashi` | 芝华仕 | — | 你好，东东；`voice/default` |
| `sdkconfig.vendor.huida.toilet` | 惠达 | 马桶 | 你好，东东；`voice/40309` |
| `sdkconfig.vendor.huida.showerhead` | 惠达 | 花洒 | 你好，东东；`voice/default` |
| `sdkconfig.vendor.huipu.desklamp` | 惠浦 | 台灯 | 你好，东东；`voice/default` |
| `sdkconfig.vendor.leshi.floorlamp` | 乐视 | 落地灯 | 你好，东东；`voice/default` |
| `sdkconfig.vendor.mulinsen.tracksocket` | 木林森 | 轨道插座 | 你好，东东；`voice/default` |
| `sdkconfig.vendor.docox.mirror` | DOCOX | 化妆镜 | 魔镜魔镜 + 你好，东东；`voice/default` |
| `sdkconfig.vendor.lufu.mattress` | Lufu | 床垫 | 你好，东东；`voice/40309` |
| `sdkconfig.vendor.tiankang.mattress` | Tiankang | 床垫 | 你好，东东；`voice/default`（Kconfig 默认值为 `voice/40619`，该配置文件显式覆盖为 `voice/default`） |
| `sdkconfig.vendor.demo` | Demo 板 | — | 你好，东东；`voice/demo`；参与编译按键驱动并开启 NV3002B LCD |

> **重要**：只替换 `sdkconfig.vendor` 而不删除 `sdkconfig` 时，ESP-IDF 会继续使用旧 `sdkconfig`，厂商配置不会生效。首次编译或切换厂商后建议 `idf.py fullclean`。

### 4. 自定义配置项

可在 [`main/Kconfig.projbuild`](../main/Kconfig.projbuild) 中增加自定义功能配置，并在 `sdkconfig.defaults`（公共默认）或 `configs/sdkconfig.vendor.<厂商>`（厂商差异）中赋值。现有配置项：

| 配置项 | 说明 |
|-------|------|
| `CONFIG_VENDOR_*`（`VENDOR_CHOICE`） | 选择厂商品牌，联动唤醒词模型与默认语音资源 |
| `CONFIG_VOICE_PATH` | 打包进 voice 分区的提示音目录 |
| `CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE` | NV3002B/NV3022B LCD 使能（Kconfig 默认 `y`，各厂商配置显式关闭，仅 demo 打开） |
| `CONFIG_JOYINSIDE_UART_BAUDRATE` | MCU 串口默认波特率（默认 `"115200"`） |
| `CONFIG_TD_ENABLE_DEBUG_LOG` | 端到端时延探针（`main/lat_probe.c`），产测/调试用，默认 `n` |
| `CONFIG_CODEC_UAC_SUPPORT` | USB Audio 支持，固定关闭；仅为依赖求解提供可求值符号 |

### 5. 生成配置并编译

```bash
# 首次或切换厂商后建议先清理，再由 sdkconfig.defaults + sdkconfig.vendor 生成 sdkconfig
idf.py fullclean
idf.py reconfigure
idf.py build
```

### 6. 烧录

```bash
# 单板调试：自动探测串口
idf.py flash

# 多设备 / 同时接入 UART 与 USB-JTAG 时用 -p 指定
idf.py -p /dev/ttyUSB0 flash       # Linux
idf.py -p /dev/cu.usbserial-0001 flash   # macOS
idf.py -p COM10 flash              # Windows
```

- 需要更快的烧录速度时可加 `-b 921600`；连接不稳定时退回 `-b 115200`。
- 需要彻底清空（会同时擦除 NVS 中的设备信息、Wi-Fi 凭据）时先执行 `idf.py erase-flash`，再重新烧录并下发设备信息。
- 产线可用 `merge_all.sh` 生成的 `images/{版本号}/{厂商}/jd-iot-s3_{版本号}_all.bin`，从 `0x0` 起整片写入：

  ```bash
  python -m esptool --chip esp32s3 -p /dev/ttyUSB0 -b 460800 write_flash 0x0 \
      images/1.7.19/default/jd-iot-s3_1.7.19_all.bin
  ```

### 7. 监控输出

```bash
idf.py monitor                    # 退出：Ctrl+]
idf.py -p COM10 flash monitor     # 烧录后直接进入监控
```

监控串口为 UART0，波特率 115200（`CONFIG_ESPTOOLPY_MONITOR_BAUD=115200`）。启动日志首行会打印固件版本：

```text
Joyinside S3 model version: 1.7.19
```

### 快速出包：`build_all.sh`

批量编译全部厂商配置的脚本入口：

```bash
./build_all.sh
```

脚本行为（见 [`build_all.sh`](../build_all.sh)）：

1. 若 `IDF_PATH` 未设置且找不到 `idf.py`，尝试 `git clone` ESP-IDF 到 `tools/esp-idf` 并安装 `esp32s3` 工具链（需要网络，耗时较长）；已安装则直接 `source $IDF_PATH/export.sh`。
2. 备份根目录现有 `sdkconfig.vendor` / `sdkconfig`（后缀 `.build_all.bak`），并注册 `trap`，脚本结束（含异常退出）时自动恢复。
3. 遍历 `configs/sdkconfig.vendor.*`（当前 16 套），逐个复制为 `sdkconfig.vendor`、删除旧 `sdkconfig`、`idf.py fullclean` → `idf.py reconfigure` → `idf.py build`，并打印生效的 `CONFIG_VENDOR_*` 与 `CONFIG_VOICE_PATH`。
4. 每套配置调用 [`merge_all.sh`](../merge_all.sh) 生成 16MB 合并固件，产物输出到 `images/{版本号}/{厂商}/`（厂商标识中的 `.` 替换为 `_`），并打包为 `jd-iot-s3_{版本号}_{厂商}.zip`。
5. 最后汇总成功/失败数量，有失败配置时以非 0 退出。

> 依赖：bash、`zip`、`dd`、`tr`、`awk`/`sed`（Windows 请在 Git Bash 或 WSL 中执行）。版本号从 `main/version.h` 的 `FIRM_VERSION` 读取，无需手工填写。`merge_all.sh` 也可单独使用：`./merge_all.sh <厂商>`（参数缺省为 `default`）。

---

## 项目结构

```text
joyinside-esp32s3/
├── main/                    # 应用层
│   ├── main.c               # 入口：初始化、事件注册、控制台命令
│   ├── state.h              # 事件 ID 枚举
│   ├── joyinside_global.c   # 全局状态（对话/音量/使能开关）
│   ├── cron_alarm.c         # 闹钟（基于 esp_cron）
│   ├── task_monitor.c       # 任务栈/优先级统计
│   ├── lat_probe.c          # 端到端时延探针（CONFIG_TD_ENABLE_DEBUG_LOG）
│   ├── mp3_stream.c         # MP3 流式解码播放
│   ├── ntp.c                # NTP 时间同步
│   ├── audio/               # 音频采集/播放、UDP 音频发送
│   ├── joyinside/           # JoyInside AI 云（WSS/JWT/HMAC、有声书、音频消息）
│   ├── xiot_cloud/          # XIoT 物模型云、配置/证书请求、资源下载、物模型
│   ├── uart_protocol/       # UART 协议（协议帧/物模型/产测/XModem OTA）
│   ├── prox_wakeup/         # 就近唤醒（UDP 仲裁 + RMS 阈值）
│   ├── scheduler/           # 设备定时器与倒计时
│   ├── recorder/            # UDP 双路录音旁路（当前未加入编译）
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
├── voice/                   # 语音资源目录（按厂商分目录）
├── third_party/images/      # Demo 板 LCD 图片资源
├── tools/recorder_tool/     # PC 侧录音分析工具
├── docs/                    # 文档
├── managed_components/      # IDF 组件管理器依赖（仅 2 个随仓库提交）
├── partitions.csv           # 分区表（16MB Flash）
├── sdkconfig.defaults       # 公共默认配置（由 IDF 5.5.4 生成）
├── sdkconfig.vendor         # 当前厂商覆盖配置（构建前替换）
├── build_all.sh             # 批量编译全部厂商配置并打包
├── merge_all.sh             # 生成 16MB 合并固件
└── CMakeLists.txt           # 顶层构建配置
```

---

## 系统初始化流程

主入口位于 [`main.c`](../main/main.c) 的 `app_main()`（以下为省略错误处理与次要步骤后的主干，主要调用顺序与源码一致）：

```c
void app_main(void)
{
    // 1. 分配全局状态、设置 cJSON 使用 PSRAM
    _global = malloc(sizeof(joyinside_global_t));
    memset(_global, 0x00, sizeof(joyinside_global_t));
    cJSON_Hooks hooks = { .malloc_fn = psram_malloc, .free_fn = heap_caps_free };
    cJSON_InitHooks(&hooks);

    // 2. KV 存储、SPIFFS（/v 语音分区、/mcu 分区）、事件系统
    joyinside_kv_init();
    flash_mount_init();
    joyinside_event_init(0);

    // 3. UART1 与 MCU 协议、软件定时器、板级音频（ES8311/ES7210/I2S）
    uart_init();
    uart_handler();
    joyinside_timer_init();
    board_init();

    // 4. 从 KV 恢复音量、全双工、连续对话、日志等级等运行配置
    read_init_info();

    // 5. 正常运行模式（run_mode == 0）：音频、Wi-Fi、定时器、闹钟、有声书
    audio_init(0);
    wifi_manager_init();
    device_timer_init();
    cron_alarm_init();
    joyinside_book_init();
    set_default_vol();
    joyinside_set_event(JOYINSIDE_EVENT_INFO_CHECK);
    console_repl_start();              // 启动 joyinside> REPL（UART0）

    // 6. 注册 events[] 事件回调表，进入事件循环
    for (i = 0; i < sizeof(events) / sizeof(events[0]); i++) {
        joyinside_event_register(events[i].event, events[i].event_cb, _global);
    }
    xTaskCreatePinnedToCoreWithCaps(sys_monitor_task, "sys_mon", 128 * 1024, ...);

    while (1) {
        joyinside_event_run();
    }
}
```

- `run_mode != 0`（产测/测试模式）走 `audio_init(1)` 分支，不启动配网与业务逻辑。
- 系统采用**事件驱动**架构，各模块通过 [`state.h`](../main/state.h) 中的事件 ID 解耦协作。
- 上电到云端就绪的完整流程、状态机与 BLE 配网时序见 [启动与配网流程](boot-and-provisioning.md)。

### 事件系统

核心事件定义于 [`state.h`](../main/state.h)，`main.c` 中注册的常用事件：

| 事件 | 含义 |
|------|------|
| `JOYINSIDE_EVENT_INFO_CHECK` | 校验设备信息，决定后续分支 |
| `JOYINSIDE_EVENT_START_WIFI_CONNECT` | 开始连接 Wi-Fi |
| `JOYINSIDE_EVENT_WIFI_NET_READY` | 获取 IP、网络可用 |
| `JOYINSIDE_EVENT_PROPARE_INIT` | 设备初始化准备（请求配置/证书/BotID） |
| `JOYINSIDE_EVENT_NTP_SYNC_SUCCESS` | NTP 时间同步成功 |
| `JOYINSIDE_EVENT_CONNECT_CLOUD` | 连接 XIoT 与 AI 云 |
| `JOYINSIDE_EVENT_START_BLE` / `JOYINSIDE_EVENT_STOP_BLE` | 启停 BLE 配网 |
| `JOYINSIDE_EVENT_AI_CLOUD_CONNECTED` / `JOYINSIDE_EVENT_AI_CLOUD_DISCONNECT` | AI 云连接/断开 |
| `JOYINSIDE_EVENT_CHAT_EXIT` | 对话退出 |
| `JOYINSIDE_EVENT_REBOOT` / `JOYINSIDE_EVENT_RESET` | 重启 / 恢复出厂 |

```c
#include "joyinside_event.h"

// 注册事件回调（返回 joyinside_err_t）
joyinside_event_register(JOYINSIDE_EVENT_AI_CLOUD_CONNECTED, my_callback, NULL);

// 触发事件
joyinside_set_event(JOYINSIDE_EVENT_AI_CLOUD_CONNECTED);

// 事件循环（在 app_main 主循环中运行）
joyinside_event_run();
```

---

## 模块速览

以下仅列出启动与联调最常用的接口；完整签名与返回值见 [API 参考](api-reference.md)、[Main 应用层 API](main.md)、[云连接模块指南](Joyinside.md)。

### 音频（[`audio.h`](../main/audio/audio.h)）

```c
int audio_init(int run_level);   // 0：正常模式；1：产测/测试模式
void audio_finish();

// 提示音（SPIFFS 路径形式 file://v/d/xxx.wav）与 MP3
app_audio_play_prompt_wav("file://v/d/wifi_connecting.wav");
app_audio_play_mp3("file://v/d/music.mp3");
app_audio_stop_mp3();
audio_play_state_t state = app_audio_mp3_state();
app_audio_play_reset();          // 停止当前播放
app_audio_record_reset();        // 清空录音缓冲

// 播放内存中的 PCM
app_audio_play(pcm_data, len);
```

### AI 云（[`joyinside.h`](../main/joyinside/joyinside.h)）

```c
joyinside_cloud_init();                       // 初始化
int ret = joyinside_cloud_connect();          // 连接 AI 云
if (joyinside_cloud_is_connected()) { /* 已连接 */ }
joyinside_cloud_disconnect();

joyinside_cloud_chat_update();                // 更新对话
joyinside_cloud_chat_interrupt();             // 打断当前对话
joyinside_cloud_chat_audio_finish();          // 结束本轮音频
joyinside_cloud_chat_reset();                 // 重置对话

joyinside_cloud_text_to_speech("你好，我是 JoyInside");   // 需已连接
joyinside_cloud_text_input("今天天气怎么样");
```

云端事件（ASR 结果、TTS 完成、有声书起停）通过 `joyinside_event` 事件总线分发，处理方式见 [云连接模块指南](Joyinside.md)。

### 有声书（[`joyinside_book.h`](../main/joyinside/joyinside_book.h)）

```c
joyinside_book_init();
audio_book_play(msg, id, chapter_id, audio_url, total_length, progress);
audio_book_stop();
if (joyinside_book_is_playing()) { /* 正在播放 */ }
if (joyinside_book_is_download()) { /* 正在下载 */ }
joyinside_book_ping();                        // 心跳保活
```

### 全局状态（[`joyinside_global.h`](../main/joyinside_global.h)）

```c
chat_full_duplex_set(true);        bool fd = chat_full_duplex_get();
chat_persistent_dialogue_set(15);  int t = chat_persistent_dialogue_get();
chat_status_set(true);             chat_status_get();
chat_capture_set(true);            chat_capture_get();
audio_enable_set(true);            mic_enable_set(true);  speaker_enable_set(true);
joyinside_set_vol(80);             // 0-100
```

### Wi-Fi（[`wifi_manager`](../components/wifi_manager)）

```c
wifi_manager_init();
wifi_manager_connect(ssid, psk);   // psk 为 NULL 表示开放网络
wifi_manager_disconnect();
wifi_manager_is_connected();
wifi_manager_is_connecting();
wifi_manager_get_ip();
wifi_manager_get_rssi();
```

### 设备信息与 KV（[`dev_info.h`](../main/dev_info/dev_info.h)、[`joyinside_kv.h`](../components/joyinside_util/joyinside_kv.h)）

```c
char ssid[32] = {0};
get_info_by_key(JOYINSIDE_KV_SSID, ssid, sizeof(ssid));
set_info_by_key(JOYINSIDE_KV_SSID, ssid, strlen(ssid));
joyinside_kv_del(JOYINSIDE_KV_SSID);
```

常用键：`JOYINSIDE_KV_SSID`、`JOYINSIDE_KV_PSK`、`JOYINSIDE_KV_DEV_PID`、`JOYINSIDE_KV_DEV_VOL`、`JOYINSIDE_KV_DEV_DID`、`JOYINSIDE_KV_LOG_LEVEL`（定义见 [`dev_info.h`](../main/dev_info/dev_info.h)）。

---

## 控制台命令

设备启动后提供交互式控制台，提示符为 `joyinside>`，命令在 [`main.c`](../main/main.c) 的 `console_register_commands()` 中注册。REPL 绑定在 **UART0**（115200），命令行最大长度 512、控制台任务栈 8192。

输入 `help` 列出全部命令，`help <命令>` 查看单条命令用法。下表按 `console_register_commands()` 的注册顺序排列：

| 命令 | 参数 | 说明 |
|------|------|------|
| `version` | — | 打印固件版本（`FIRM_VERSION`） |
| `ps` | — | 打印内存统计与任务列表 |
| `log_level` | `<0-4>` | 设置日志等级：`0` verbose、`1` debug、`2` info、`3` warning、`4` error；同时持久化到 KV；不带参数打印用法 |
| `ls` | `[path]` | 列出目录内容，缺省为当前目录 |
| `pwd` | — | 显示当前目录（默认 `/v`，即 voice 分区） |
| `download` | `<url> <file_path> <file_size> [md5]` | 按指定大小下载并校验；`md5` 为 32 位十六进制串时启用校验，长度不符则跳过校验 |
| `wget` | `<url> [file_path]` | 简单下载；省略路径时取 URL 最后一段作为文件名（无文件名时用 `download.bin`） |
| `rm` | `<file_path> [file_path ...]` | 删除一个或多个文件 |
| `wifi` | `connect <ssid> [password]` / `disconnect` / `status` | 连接（`password` 省略表示开放网络）/断开/查询；`status` 已连接时额外打印 IP、掩码、网关、MAC、RSSI |
| `reboot` | — | 重启设备 |
| `reset` | — | 恢复出厂设置：清除 KV 配置、播放提示音后重启 |
| `vol` | `[0-100]` | 设置音量；不带参数时打印当前音量与用法 |
| `wake_up` | — | 唤醒词测试，直接打印 `wake up!` |
| `tts` | `<text>`（可多段，空格拼接） | 文本转语音，需云端已连接；未连接时返回失败 |
| `pid` | — | 查看设备 pid / appid / accesskey_id / accesskey_sec / vendorid / feature_version / model_id |
| `setpid` | `<pid> <appid> <accesskey_id> <accesskey_secret> <vendorid> [feature_version] [model_id]` | 写入设备 PID 信息并触发 `JOYINSIDE_EVENT_INFO_CHECK`；任一项写入失败会整体回滚 |

> `setpid` 是产测/调试阶段替代 UART 下发设备信息的常用手段；写入后用 `pid` 确认。`tts` 的文本缓冲为 256 字节，超长内容会被截断。

---

## 多厂商定制

通过 `sdkconfig.defaults` 与 `configs/sdkconfig.vendor.*` 合并生成的 `sdkconfig`，结合 `main/` 中的 `#ifdef CONFIG_VENDOR_XXX` 条件编译实现厂商差异化：

```c
#ifdef CONFIG_VENDOR_MEILING
    // 美菱专属逻辑（如开机写入 voice_exit_0.wav 提示音）
#endif

#ifdef CONFIG_VENDOR_XIANGSHAN
    // 香山专属逻辑（对话超时 2 分钟）
#endif
```

新增厂商、差异项对照、语音资源与唤醒词、音量曲线与 RMS 阈值见 [多厂商定制](vendor-customization.md)。

---

## 常见错误与排查

### 编译相关

| 现象 | 原因与处理 |
|------|-----------|
| `Failed to download component` / 卡在拉取组件 | 首次编译需访问 `components.espressif.com`；检查网络/代理，删除 `dependencies.lock` 后重试（`managed_components/` 中 `espressif__esp-sr`、`jason-mao__av_processor` 随仓库提交，不要误删） |
| `Missing required kconfig option after retry` | 依赖求解缺少可求值符号；本工程已在 `main/Kconfig.projbuild` 中为 `CODEC_UAC_SUPPORT` 提供默认值，若仍出现请 `idf.py fullclean` 后重试 |
| 切换厂商后行为没变 | 只替换了 `sdkconfig.vendor` 而未删除旧 `sdkconfig`；执行 `rm -f sdkconfig sdkconfig.old && idf.py fullclean` 后重新 `reconfigure` |
| `app partition is too small for binary` | Flash 容量或分区表与 16MB 布局不符；确认 `CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y` 且使用的是本仓库 [`partitions.csv`](../partitions.csv) |
| 更换 ESP-IDF 版本后编译异常 | 旧 `sdkconfig` 与当前 IDF 的 Kconfig 不匹配；删除 `sdkconfig`、`sdkconfig.old`，用 v5.5.x 重新生成 |
| `idf.py: command not found` | 未激活环境，先 `source $IDF_PATH/export.sh`（Windows 用 `export.bat` / `export.ps1`） |
| Windows 上编译脚本报错 | 工程路径含中文/空格或过长时 CMake 易失败，建议使用较短的纯 ASCII 路径；`build_all.sh` 在 Git Bash 中执行 |

### 烧录相关

| 现象 | 原因与处理 |
|------|-----------|
| `Failed to connect to ESP32-S3: No serial data received` | 按住 **BOOT** 再按 **EN** 进入下载模式后重试；或用 `-b 115200` 降速；换用数据线（部分线仅供电） |
| `The port is busy or doesn't exist` | 端口被其他 monitor/串口工具占用；关闭后重试 |
| 自动探测到错误端口 | 同时接入 UART 与 USB-JTAG 时用 `-p` 明确指定；macOS 选 `/dev/cu.*` 而非 `/dev/tty.*`，并避开蓝牙串口 |
| `could not open port ... Permission denied` | Linux 下用户不在 `dialout`/`uucp` 组，见下节“串口权限与端口” |
| 写入后设备反复重启或卡在 bootloader | 分区偏移与分区表不符；用 `idf.py erase-flash` 后重新 `idf.py flash`，或整片写入 `images/..._all.bin`（偏移 `0x0`） |
| `Failed to init external RAM` / 启动即重启 | 模组无 Octal PSRAM 或 PSRAM 模式不符，核对 `CONFIG_SPIRAM_MODE_OCT`、供电与模组型号（推荐 N16R8） |
| 擦除 Flash 后云连接失败 | `erase-flash` 会清除 NVS 中的设备信息，需重新通过 UART 或 `setpid` 下发 |

### 串口权限与端口

- **Linux**：`sudo usermod -aG dialout $USER` 后重新登录（Arch 为 `uucp` 组）；`ModemManager`、`brltty` 可能抢占 CH34x/CP210x，可临时停止或写 udev 规则忽略。
- **macOS**：使用 `/dev/cu.*`；CP210x 需安装 Silicon Labs 驱动，CH34x 需安装 WCH 驱动；`ls /dev/cu.*` 无新设备时检查 `system_profiler SPUSBDataType` 是否识别到 USB 设备。
- **Windows**：设备管理器中出现黄色感叹号说明驱动缺失（CP210x / CH340）；COM 号冲突可在设备管理器 → 端口属性中修改。
- **通用**：`idf.py monitor` 退出用 `Ctrl+]`；若日志乱码，检查监控波特率（115200）与所用端口是否为 UART0。

### 运行时排查

1. **Wi-Fi 连接失败** — 检查 `JOYINSIDE_KV_SSID`/`JOYINSIDE_KV_PSK`，或用 `wifi connect`、BLE 配网重新配置。
2. **云端连接失败** — 检查 PID/accesskey/vendorid 是否已通过 UART 或 `setpid` 下发（`pid` 命令确认）。
3. **音频无输出** — 检查 `speaker_enable_get()`、音量（`vol` 命令）与 ES8311 初始化日志。
4. **内存不足** — 用 `ps` 查看堆内存；大缓冲区应使用 PSRAM（`heap_caps_malloc(size, MALLOC_CAP_SPIRAM)`）。

---

## API 参考

完整的函数签名、参数说明与返回值：

- [API 参考文档](api-reference.md) — 全项目公开接口速查
- [Main 应用层 API](main.md) — `main/` 下各模块
- [Components 组件 API](components.md) — `components/` 下各组件
- [云连接模块指南](Joyinside.md) — AI 云连接、鉴权与音频消息
- [UART 协议规范](uart-protocol.md) — 与 MCU 的协议帧、命令字与物模型

---

## 相关文档

- [关于 JoyInside](about-joyinside.md) — 项目定位、五层架构与版本历史
- [启动与配网流程](boot-and-provisioning.md) — 从上电到云端就绪
- [构建与发布](build-and-release.md) — 版本号管理、批量构建与产线烧录
- [多厂商定制](vendor-customization.md) — 厂商配置差异与新增步骤
- [UART 协议规范](uart-protocol.md) — 与 MCU 的通信协议
- [模组 OTA](OTA.md) — `main/ota/` 的 A/B 分区升级
- [MCU 固件升级](MCU_OTA.md) — 经 UART 向 MCU 下发固件

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
