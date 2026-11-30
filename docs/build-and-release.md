# 构建与发布

> [English](en/build-and-release.md) | 简体中文

本文说明固件版本号管理、配置合成、单配置构建、批量构建、合并整包、产线烧录、签名加密现状与发布物清单，供出包与量产使用。文中数值均取自本仓库的 `build_all.sh`、`build_all.py`、`merge_all.sh`、`CMakeLists.txt`、`partitions.csv` 与 `sdkconfig.defaults`。

---

## 1. 版本号管理

固件版本定义在 [`main/version.h`](../main/version.h)，当前为：

```c
#undef FIRM_VERSION
#define FIRM_VERSION "1.7.19"

#define HW_OEM "JD"
#define HW_VERSION "V1"
```

| 宏 | 用途 |
|----|------|
| `FIRM_VERSION` | 固件版本。经 UART `0x0103`（`PROTOCOL_CMD_READ_VERSION_REQ`）上报、工厂指令读取、控制台 `version` 打印、物模型属性上报，并在 OTA 时用于版本比对 |
| `HW_OEM` | OEM 标识，作为物模型设备信息属性上报 |
| `HW_VERSION` | 硬件版本，同样作为物模型设备信息属性上报 |

版本号之所以关键，是因为 OTA 下发时会先做字符串比较（[`ota_message.c`](../main/xiot_cloud/ota_message.c) 的 `ac_check_ota()`）：云端 `SRV_OTA_PROP_FIRE_VERSION_ID` 与 `FIRM_VERSION` 完全相同时直接丢弃该升级任务并打印 `ota firm version is the same, ignored!`。因此**每次出 OTA 包都必须先改 `FIRM_VERSION`**，否则升级包不会生效。

### 1.1 脚本如何取版本号

`build_all.sh` 与 `merge_all.sh` 用同一行 shell 解析：

```bash
# build_all.sh / merge_all.sh 中的取版本方式
cat main/version.h | grep "define FIRM_VERSION" | awk '{print $3}' | tr -d '"'
```

`build_all.py` 用正则解析，等价但更严格（找不到就报错退出）：

```python
r'^\s*#\s*define\s+FIRM_VERSION\s+"([^"]+)"'
```

解析结果用于：`images/<版本号>/<厂商>/` 目录、`jd-iot-s3_<版本号>_all.bin`、`jd-iot-s3_<版本号>_ota.bin` 与 `jd-iot-s3_<版本号>_<厂商>.zip` 的命名。

### 1.2 版本号 bump 流程

1. 修改 `main/version.h` 的 `FIRM_VERSION`（`HW_OEM` / `HW_VERSION` 仅在硬件或 OEM 变更时改动）。
2. 更新变更记录：`CHANGELOG.md`（英文，Keep a Changelog 格式）与 `change.md`（仓库保留的历史中文日志）。
3. 重新构建（切换厂商或怀疑缓存残留时，先删除根目录 `sdkconfig` 再编译，见 §2.1）。`sdkconfig` 本身不保存版本号，版本号直接来自 `main/version.h` 的编译结果。
4. 运行 `build_all.sh` 或 `python build_all.py` 生成全部厂商产物（§3）。
5. 抽查烧录后的版本：控制台执行 `version`，或由 MCU 发 UART `0x0103`。
6. 确认 ZIP 名与目录名中的版本号一致（脚本自动带出，无需手改）。

---

## 2. 配置合成与单配置构建

工程根目录的 [`CMakeLists.txt`](../CMakeLists.txt) 通过 `SDKCONFIG_DEFAULTS` 指定两份配置输入：

```cmake
set(SDKCONFIG_DEFAULTS
    "${CMAKE_SOURCE_DIR}/sdkconfig.defaults"
    "${CMAKE_SOURCE_DIR}/sdkconfig.vendor"
)

project(joyinside-demo)

spiffs_create_partition_image(voice ${CONFIG_VOICE_PATH} FLASH_IN_PROJECT)
```

- `sdkconfig.defaults`：公共默认配置（本仓库 3265 行，由 ESP-IDF 5.5.4 生成），包含芯片、Flash、PSRAM、分区表等默认项。
- `sdkconfig.vendor`：当前厂商的覆盖配置，由 `configs/sdkconfig.vendor.<厂商标识>` 复制而来。
- ESP-IDF 按顺序合并两份文件生成根目录 `sdkconfig`；同名选项以 `sdkconfig.vendor` 为准。
- `spiffs_create_partition_image(voice ...)` 把 `CONFIG_VOICE_PATH` 指向的目录打成 `build/voice.bin`，因此**语音资源目录由 Kconfig 决定，不靠脚本切软链**。

`sdkconfig.defaults` 中与出包相关的主要取值：

| 配置项 | 值 | 说明 |
|--------|-----|------|
| `CONFIG_IDF_TARGET` | `esp32s3` | 目标芯片，无需 `idf.py set-target` |
| `CONFIG_ESPTOOLPY_FLASHSIZE` | `16MB` | 整包大小依据 |
| `CONFIG_ESPTOOLPY_FLASHMODE` | `dio`（Kconfig 勾选 QIO，实际模式串为 `dio`） | 烧录时的 flash 模式 |
| `CONFIG_ESPTOOLPY_FLASHFREQ` | `80m` | 烧录时的 flash 频率 |
| `CONFIG_PARTITION_TABLE_CUSTOM_FILENAME` | `partitions.csv` | 使用仓库内分区表 |
| `CONFIG_PARTITION_TABLE_OFFSET` | `0x8000` | 分区表偏移 |
| `CONFIG_BOOTLOADER_OFFSET_IN_FLASH` | `0x0` | bootloader 偏移 |
| `CONFIG_ESP_CONSOLE_UART_NUM` / `CONSOLE_UART_BAUDRATE` | `0` / `115200` | 主控制台为 UART0 |
| `CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG` | `y` | 同时输出到 USB-Serial/JTAG |
| `# CONFIG_SECURE_BOOT is not set` | 未启用 | 见 §6 |
| `# CONFIG_SECURE_FLASH_ENC_ENABLED is not set` | 未启用 | 见 §6 |

### 2.1 单配置构建

以好太太为例：

```bash
# 1. 进入 ESP-IDF 5.5.x 环境
. $IDF_PATH/export.sh

# 2. 应用厂商覆盖配置（必需）
cp configs/sdkconfig.vendor.haotaitai sdkconfig.vendor

# 3. 删除旧 sdkconfig，强制按 defaults + vendor 重新生成
rm -f sdkconfig sdkconfig.old

# 4. 清理并生成新配置（首次构建可跳过 fullclean）
idf.py fullclean
idf.py reconfigure

# 5. 编译
idf.py build

# 6. 烧录并监控
idf.py -p /dev/ttyUSB0 flash monitor
```

> **关键**：只替换 `sdkconfig.vendor` 而不删除 `sdkconfig` 时，ESP-IDF 会继续使用已有的 `sdkconfig`，新的厂商配置不会生效。切换厂商后务必删除 `sdkconfig`；仍怀疑缓存残留时再执行 `idf.py fullclean`。
>
> 目标芯片已在 `sdkconfig.defaults` 中指定为 `esp32s3`，正常不需要 `idf.py set-target`。若执行过 `set-target`，它生成的 `sdkconfig` 同样应在编译前删除。

### 2.2 构建产物

| 产物 | 说明 |
|------|------|
| `build/bootloader/bootloader.bin` | 二级引导程序，烧录到 `0x0` |
| `build/partition_table/partition-table.bin` | 分区表，烧录到 `0x8000` |
| `build/ota_data_initial.bin` | OTA 数据初始值（两分区均为空），烧录到 `0x1D000` |
| `build/joyinside-demo.bin` | 应用固件，烧录到 `0x20000` |
| `build/joyinside-demo.elf` | 带符号的可执行文件，用于 addr2line/GDB 定位崩溃 |
| `build/joyinside-demo.map` | 链接映射表，用于查符号、段大小与内存占用 |
| `build/voice.bin` | 语音资源 SPIFFS 镜像（源目录为 `CONFIG_VOICE_PATH`） |
| `build/srmodels/srmodels.bin` | 唤醒词模型镜像（ESP-SR 构建产物） |

`.elf` 与 `.map` 是排障必需文件，但**不会**被打进 ZIP 或合并整包（脚本只复制 6 个 `.bin`），发布时请单独归档。

---

## 3. 批量构建

仓库提供两套等价的批量构建实现：bash 版 `build_all.sh` + `merge_all.sh`，以及仅依赖 Python 标准库的 `build_all.py`。

### 3.1 `build_all.sh`

```bash
./build_all.sh          # 无参数，遍历 configs/sdkconfig.vendor.*
```

流程：

1. `check_and_install_idf()`：未检测到 `IDF_PATH` 时，若 `idf.py` 也不在 PATH 中，会尝试 `git clone --recursive` ESP-IDF 到 `tools/esp-idf` 并执行 `install.sh esp32s3`；检测到 `$IDF_PATH/export.sh` 时自动 `source`。**该自动安装未锁定版本**，量产环境请预先安装并导出 ESP-IDF 5.5.x，避免取到 master 分支导致编译失败。
2. 检查根目录 `sdkconfig.defaults` 与 `sdkconfig.vendor` 是否存在（缺失直接退出）。
3. 备份根目录现有配置：`sdkconfig.vendor` → `sdkconfig.vendor.build_all.bak`，`sdkconfig` → `sdkconfig.build_all.bak`；若上次运行被强杀留下 `.build_all.bak`，先恢复再备份。随后 `trap cleanup_build_env EXIT` 注册退出恢复。
4. 对每个 `configs/sdkconfig.vendor.*`：
   - 从文件名解析厂商标识（`sdkconfig.vendor.` 前缀之后的部分；若无该前缀则兼容 `configs/sdkconfig.<厂商>` 旧命名，并去掉可能的前导 `-`/`.`），再把 `.` 替换为 `_` 得到产物目录名；
   - 复制为根目录 `sdkconfig.vendor`；
   - 删除 `sdkconfig` / `sdkconfig.old`；
   - 存在 `build/` 时执行 `idf.py fullclean`，失败则直接 `rm -rf build`；
   - `idf.py reconfigure` 由 `sdkconfig.defaults + sdkconfig.vendor` 生成 `sdkconfig`，并校验文件已生成；
   - 打印当前 `CONFIG_VENDOR_*` 与 `CONFIG_VOICE_PATH`，执行 `idf.py build`；
   - 调用 `./merge_all.sh <产物名>` 生成合并整包与 OTA 包；
   - 在 `images/<版本号>/` 下打包 `jd-iot-s3_<版本号>_<产物名>.zip`（先删旧包）。
5. 汇总：打印成功数/总数，任一配置失败则列出失败清单并以非零码退出（其余配置仍会继续编译）。

脚本退出（正常或异常）时删除本次生成的 `sdkconfig` / `sdkconfig.old`，并恢复原始的 `sdkconfig.vendor` / `sdkconfig`。

实现细节与注意点：

- 脚本开头是 `set -e`；步骤中的 `idf.py fullclean/reconfigure/build` 都在 `if !` 中调用，失败会被记录为该配置失败而非直接中断。
- 脚本内定义了 `setup_voice_directory()`，但**主流程并未调用**；且该函数用 `-d "$config_name"` 判断的是当前目录下的相对路径，而非 `voice/<厂商>`。实际语音目录完全由 `CONFIG_VOICE_PATH` 决定，新增厂商只需改 Kconfig，无需切软链。
- 依赖 `bash`（Windows 下用 Git Bash）、`zip`、`dd`、`tr` 与 `awk`、`sed`。
- 含多个点的厂商名（如 `mulinsen.tracksocket`、`docox.mirror`、`huida.toilet`）在产物目录与 ZIP 名中把 `.` 替换为 `_`，得到 `mulinsen_tracksocket`、`docox_mirror`、`huida_toilet`。
- `images/` 与 `build/` 均在 `.gitignore` 中，不会误提交。

### 3.2 `build_all.py`

跨平台替代实现（只依赖 Python 标准库，不需要 bash/zip/dd/tr），并额外做了两件事：校验生成的 `sdkconfig` 中确实包含该厂商的 `CONFIG_VENDOR_*=y`，以及校验每个 bin 未超出分区预留空间。

```bash
python build_all.py                        # 编译全部厂商并打包
python build_all.py --vendor haotaitai     # 只编译指定厂商，可重复指定
python build_all.py --list                 # 列出厂商配置
python build_all.py --show-version         # 打印版本号
python build_all.py --merge-only haotaitai # 只合并已有 build/ 产物，不编译
python build_all.py --no-zip               # 编译但不打 ZIP
python build_all.py --idf-py /path/to/idf.py
```

| 参数 | 说明 |
|------|------|
| `--vendor` / `-v` | 只编译指定厂商，可重复；可写 `haotaitai`、`sdkconfig.vendor.haotaitai` 或 `configs/sdkconfig.vendor.haotaitai` |
| `--merge-only [NAME]` | 仅用现有 `build/` 产物合并打包，不调用 `idf.py`；NAME 缺省 `default`，与 `--vendor` 互斥 |
| `--list` | 列出所有 `configs/sdkconfig.vendor.*` 后退出 |
| `--show-version` | 打印版本号后退出 |
| `--no-zip` | 跳过 ZIP 打包 |
| `--idf-py PATH` | 显式指定 `idf.py`；默认从 PATH / `IDF_PATH/tools/idf.py` 查找 |

与 bash 版的行为差异：缺少构建产物时 Python 版会报错退出（bash 版的 `merge_all.sh` 缺失产物时是 `exit 0`，见 §4）；`--merge-only` 不做编译因此不做 `CONFIG_VENDOR_*` 校验；产物目录会被整个删除重建，避免残留上一次的文件。

### 3.3 产物目录结构

```text
images/
└── 1.7.19/
    ├── haotaitai/
    │   ├── bootloader.bin
    │   ├── partition_table.bin
    │   ├── ota_data.bin
    │   ├── app.bin
    │   ├── voice.bin
    │   ├── models.bin
    │   ├── jd-iot-s3_1.7.19_all.bin    # 16MB 合并整包
    │   └── jd-iot-s3_1.7.19_ota.bin    # 仅应用固件，用于 OTA
    ├── meiling/
    ├── mulinsen_tracksocket/
    └── ...
```

---

## 4. 合并固件

[`merge_all.sh`](../merge_all.sh) 把各分区镜像合并成一个 16MB 整包，用于产线一次性烧录：

```bash
./merge_all.sh haotaitai     # 参数为产物子目录名，缺省为 default
```

脚本先检查 6 个输入产物（`bootloader.bin`、`partition-table.bin`、`ota_data_initial.bin`、`joyinside-demo.bin`、`voice.bin`、`srmodels/srmodels.bin`），任一缺失打印 `Not the build xxx bin file.` 后 `exit 0`（注意：退出码为 0，`build_all.sh` 会继续往下打包，需人工确认日志）。

### 4.1 合并偏移

合并使用 `dd ... conv=notrunc` 直接写入，偏移与 [`partitions.csv`](../partitions.csv) 一致：

| 写入偏移 | 内容 | 来源 | 分区 |
|----------|------|------|------|
| `0x000000` | `bootloader.bin` | `build/bootloader/bootloader.bin` | — |
| `0x008000` | `partition_table.bin` | `build/partition_table/partition-table.bin` | — |
| `0x01D000` | `ota_data.bin` | `build/ota_data_initial.bin` | `otadata` |
| `0x020000` | `app.bin` | `build/joyinside-demo.bin` | `ota_0` |
| `0x820000` | `voice.bin` | `build/voice.bin` | `voice` |
| `0xB20000` | `models.bin` | `build/srmodels/srmodels.bin` | `model` |

> `merge_all.sh` 的部分 `echo` 文案与实际写入偏移不一致：写完分区表后打印的是 `write app.bin success (offset 0x20000)`，写 `ota_data` 后打印 `offset 0x20000`，写 voice/model 后打印 `0x822000`/`0xB22000`。**以 `dd` 的 `seek=` 参数为准**（上表），不要按文案核对地址。

单镜像允许的地址上限（`build_all.py` 的 `IMAGE_LIMITS`，超出即判定失败）：

| 镜像 | 起始 | 结束上限 |
|------|------|----------|
| `bootloader.bin` | `0x0` | `0x8000` |
| `partition_table.bin` | `0x8000` | `0x9000` |
| `ota_data.bin` | `0x1D000` | `0x1F000` |
| `app.bin` | `0x20000` | `0x420000`（即 `ota_1` 起点，应用不得超过 4MB） |
| `voice.bin` | `0x820000` | `0xB20000`（3MB） |
| `models.bin` | `0xB20000` | `0xE20000`（3MB） |

### 4.2 分区表

| 分区 | 类型 | 偏移 | 大小 |
|------|------|------|------|
| `nvs` | data/nvs | `0x009000` | 80K |
| `otadata` | data/ota | `0x01D000` | 8K |
| `phy_init` | data/phy | `0x01F000` | 4K |
| `ota_0` | app/ota_0 | `0x020000` | 4M |
| `ota_1` | app/ota_1 | `0x420000` | 4M |
| `voice` | data/spiffs | `0x820000`（自动接续） | 3M |
| `model` | data/spiffs | `0xB20000`（自动接续） | 3M |
| `mcu` | data/spiffs | `0xE20000`（自动接续） | 1M |

`partitions.csv` 中 `voice`、`model`、`mcu` 的 Offset 列留空，由生成工具按上一分区末端自动接续；表中偏移即由此推算，与合并脚本一致。分区表总占用到 `0xF20000`，其余空间保留未用。

> 调整分区后需重新编译并**全新烧录**（合并整包会一并写入新分区表）。`ota_0`/`ota_1` 地址需按 `0x10000` 对齐，且 `ota_1` 终点不得超过后续分区起点。

### 4.3 16MB 填充与两种整包

整包先被填充为 16MB 的 `0xFF`，再逐段写入（脚本注释还给出了 `dd if=/dev/zero bs=1 count=0 seek=16M` 的等价方案）：

```bash
FLASH_SIZE=16M
tr '\000' '\377' < /dev/zero | dd of=$OUTPUT_FILE bs=1k count=16384 2>/dev/null
```

`build_all.py` 用 `b"\xFF" * 1MB` 循环写 16 次，并断言最终大小恰为 `16 * 1024 * 1024`。

| 文件 | 用途 |
|------|------|
| `jd-iot-s3_{版本}_all.bin` | bootloader + 分区表 + OTA 数据 + 应用 + 语音 + 模型，16MB 定长，全新烧录 |
| `jd-iot-s3_{版本}_ota.bin` | 仅应用固件（与 `app.bin` 内容相同），用于 OTA 升级包 |

---

## 5. 烧录

### 5.1 整包一次烧录（产线推荐）

`_all.bin` 从偏移 `0x0` 整片写入即可，乐鑫 `flash_download_tool` 只需在 `0x0` 填一个文件。

也可以直接用 esptool：

```bash
esptool.py --chip esp32s3 -p /dev/ttyUSB0 -b 921600 \
  --before default_reset --after hard_reset \
  write_flash --flash_mode dio --flash_freq 80m --flash_size 16MB \
  0x0 jd-iot-s3_1.7.19_all.bin
```

- `--chip esp32s3`：与 `CONFIG_IDF_TARGET` 对应。
- `-b 921600`：串口波特率；16MB 整包建议 921600，避免低速口耗时过长。
- `--before default_reset --after hard_reset`：进下载模式前复位，烧完硬复位运行。
- `--flash_mode/--flash_freq/--flash_size`：必须与 `sdkconfig.defaults` 一致（`dio` / `80m` / `16MB`）。
- `0x0`：整包起始偏移。

> ESP-IDF 5.5 自带的工具在当前版本可能以 `esptool`（新版）或 `esptool.py`（兼容入口）提供，两者子命令与参数一致，下文统一写 `esptool.py`。

### 5.2 用 `esptool merge_bin` 复现整包

`merge_all.sh` 用 `dd` + `tr` 拼包；若希望用官方工具生成同一份整包（或校验合并脚本输出），可按相同偏移调用 `merge_bin`：

```bash
esptool.py --chip esp32s3 merge_bin \
  --flash_mode dio --flash_freq 80m --flash_size 16MB \
  --fill-flash-size 16MB \
  -o jd-iot-s3_1.7.19_all.bin \
  0x0      bootloader.bin \
  0x8000   partition_table.bin \
  0x1d000  ota_data.bin \
  0x20000  app.bin \
  0x820000 voice.bin \
  0xb20000 models.bin
```

| 参数 | 作用 | 本工程取值依据 |
|------|------|----------------|
| `--chip esp32s3` | 目标芯片，决定镜像格式与 stub | `CONFIG_IDF_TARGET="esp32s3"` |
| `merge_bin` | 子命令：离线合并多个镜像，不连接设备 | — |
| `--flash_mode dio` | 覆盖镜像头中的 flash 模式 | `CONFIG_ESPTOOLPY_FLASHMODE="dio"` |
| `--flash_freq 80m` | 覆盖镜像头中的 flash 频率 | `CONFIG_ESPTOOLPY_FLASHFREQ="80m"` |
| `--flash_size 16MB` | 覆盖镜像头中的 flash 容量字段 | `CONFIG_ESPTOOLPY_FLASHSIZE="16MB"` |
| `--fill-flash-size 16MB` | 用 `0xFF` 把输出补齐到 16MB，等价于 `merge_all.sh` 的 `tr`/`dd` 预填充 | 整包定长 16MB |
| `-o <file>` | 输出文件名 | `jd-iot-s3_<版本>_all.bin` |
| `0x<偏移> <文件>` | 成对参数，偏移与 §4.1 完全一致 | `partitions.csv` + `merge_all.sh` |

注意：

- `--flash_*` 三项会写入镜像头，与 `sdkconfig.defaults` 不一致会导致烧录后启动异常；本工程 flash 模式串是 `dio`（虽然 Kconfig 勾选了 `QIO`）。
- 偏移必须写十六进制并以 `0x` 开头；`merge_bin` 不会自动读取 `partitions.csv`。
- 生成的整包大小应为 16777216 字节，可用 `ls -l` 或 `shasum -a 256` 与 `_all.bin` 对比。

### 5.3 手工按分区烧录（调试/返修）

```bash
esptool.py --chip esp32s3 -p /dev/ttyUSB0 -b 921600 write_flash \
  --flash_mode dio --flash_freq 80m --flash_size 16MB \
  0x0      bootloader.bin \
  0x8000   partition_table.bin \
  0x1d000  ota_data.bin \
  0x20000  app.bin \
  0x820000 voice.bin \
  0xb20000 models.bin
```

只更新应用（保留 NVS 与语音资源）时，仅烧 `0x20000 app.bin`。

### 5.4 单板调试

```bash
idf.py -p /dev/ttyUSB0 flash monitor
```

日志口为 UART0，波特率 115200；USB-Serial/JTAG 作为第二控制台同时输出。控制台 REPL 由 `console_repl_start()` 启动（提示符 `joyinside>`，命令行上限 512 字节，任务栈 8192），退出 `idf.py monitor` 用 `Ctrl+]`。

### 5.5 模拟 OTA 升级

把 `_ota.bin` 烧录到当前运行分区之外的 OTA 分区：

| 当前运行 | 目标分区 | 偏移 |
|----------|----------|------|
| `ota_0` | `ota_1` | `0x420000` |
| `ota_1` | `ota_0` | `0x020000` |

---

## 6. 签名与加密

当前构建脚本**不做**签名、加密，也不生成 `.pem`/`.bin` 密钥：

- `sdkconfig.defaults` 中 `# CONFIG_SECURE_BOOT is not set`、`# CONFIG_SECURE_FLASH_ENC_ENABLED is not set`，即镜像未签名、Flash 未加密。
- 芯片能力项是开启的（`CONFIG_SOC_SECURE_BOOT_SUPPORTED=y`、`CONFIG_SECURE_BOOT_V2_RSA_SUPPORTED=y`、`CONFIG_SOC_FLASH_ENCRYPTION_XTS_AES_256=y` 等），说明硬件支持 Secure Boot V2（RSA）与 Flash 加密（XTS-AES-128/256），但工程未启用。
- `build_all.sh` / `build_all.py` / `merge_all.sh` 均无签名字段或密钥参数；合并整包写入的是 `idf.py build` 的原始镜像。

若要启用，需要自行在 `idf.py build` 流程中完成（不属于本仓库脚本能力范围）：

1. 生成签名密钥（`espsecure.py generate_signing_key`），配置 `CONFIG_SECURE_BOOT` 与签名密钥路径。
2. 启用 `CONFIG_SECURE_FLASH_ENC_ENABLED`，并决定加密密钥由 eFuse 或主机侧生成。
3. 用 `idf.py` 的 secure boot / flash encryption 流程产出**已签名或已加密**的 bootloader、分区表、应用镜像。
4. **重新生成合并整包**：加密后的镜像不能与明文镜像混用，`merge_all.sh` 的 `dd` 偏移可用，但输入必须换成加密后的产物；`ota_data` 与 NVS 的处置需按加密模式确认。
5. eFuse 烧写不可逆，量产前先用样机验证签名启动与加密解密链路。

---

## 7. 发布物清单

单个厂商 ZIP（`images/<版本>/jd-iot-s3_<版本>_<厂商>.zip`）内含：

| 文件 | 是否必需 | 说明 |
|------|----------|------|
| `bootloader.bin` | 是 | 引导程序 |
| `partition_table.bin` | 是 | 分区表 |
| `ota_data.bin` | 是 | OTA 数据初始值 |
| `app.bin` | 是 | 应用固件，也用于按分区烧录 |
| `voice.bin` | 是 | 语音资源（随厂商变化） |
| `models.bin` | 是 | 唤醒词模型（随厂商变化） |
| `jd-iot-s3_<版本>_all.bin` | 是 | 产线一次性烧录 |
| `jd-iot-s3_<版本>_ota.bin` | 是 | OTA 升级包 |

ZIP **不含** `joyinside-demo.elf`、`joyinside-demo.map`、`sdkconfig`、构建日志。发布时建议另外提供：

- 固件版本与对应厂商清单（ZIP 名已带版本与厂商，可直接索引）；
- 归档 `.elf`/`.map`（售后定位崩溃必需，配合 `addr2line`）；
- 整包 SHA-256 校验和，便于产线比对；
- 版本说明（`CHANGELOG.md` / `change.md` 对应条目）。

---

## 8. 出包检查清单

- [ ] `main/version.h` 的 `FIRM_VERSION` 已更新为本次发布版本
- [ ] `CHANGELOG.md` / `change.md` 已补充本次更新说明
- [ ] 目标厂商配置全部编译通过（`build_all.sh` 或 `build_all.py` 无失败项）
- [ ] `merge_all.sh` 日志中未出现 `Not the build xxx bin file.`（该分支退出码为 0）
- [ ] 合并整包大小为 16777216 字节（16MB）
- [ ] `_ota.bin` 与 `_all.bin` 均存在，且 `_ota.bin` 与 `app.bin` 内容一致
- [ ] 抽查烧录后 `version` 命令输出与版本号一致；OTA 场景确认云端版本号与固件不同
- [ ] 抽查语音提示音正常（voice 分区内容与厂商匹配）
- [ ] 抽查唤醒词命中（model 分区与厂商唤醒词匹配，见[多厂商定制](vendor-customization.md)）
- [ ] 归档 `.elf` / `.map` 与整包校验和

---

## 相关文档

- [快速开始](quick-start.md) — 环境搭建、构建烧录基础流程与控制台命令
- [多厂商定制](vendor-customization.md) — 厂商配置差异与新增厂商 checklist
- [启动与配网流程](boot-and-provisioning.md) — 上电初始化、状态机与配网时序
- [模组 OTA](OTA.md) — 在线升级模块接口
- [MCU 固件升级说明](MCU_OTA.md) — 向 MCU 下发固件的对接说明

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
