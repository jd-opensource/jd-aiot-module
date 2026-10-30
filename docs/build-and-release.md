# 构建与发布

本文说明固件版本号管理、单配置构建、批量构建、合并固件生成与产线烧录，供出包与量产使用。

---

## 1. 版本号管理

固件版本定义在 [`main/version.h`](../main/version.h)：

```c
#undef FIRM_VERSION
#define FIRM_VERSION "1.7.13"

#define HW_OEM "JD"
#define HW_VERSION "V1"
```

| 宏 | 用途 |
|----|------|
| `FIRM_VERSION` | 固件版本。经 UART `0x0103` 上报、控制台 `version` 打印、OTA 升级时用于版本比对 |
| `HW_OEM` | OEM 标识 |
| `HW_VERSION` | 硬件版本 |

发布新固件前先修改 `FIRM_VERSION`，再编译。构建脚本从该宏解析版本号用于产物命名：

```bash
# build_all.sh / merge_all.sh 中的取版本方式
cat main/version.h | grep "define FIRM_VERSION" | awk '{print $3}' | tr -d '"'
```

---

## 2. 单配置构建

工程根目录的 [`CMakeLists.txt`](../CMakeLists.txt) 通过 `SDKCONFIG_DEFAULTS` 指定两份配置输入：

```cmake
set(SDKCONFIG_DEFAULTS
    "${CMAKE_SOURCE_DIR}/sdkconfig.defaults"
    "${CMAKE_SOURCE_DIR}/sdkconfig.vendor"
)
```

- `sdkconfig.defaults`：公共默认配置，包含芯片、Flash、PSRAM、分区表等默认项。
- `sdkconfig.vendor`：当前厂商的覆盖配置，由 `configs/sdkconfig.vendor.<厂商>` 复制而来。
- 编译时 ESP-IDF 按顺序合并两份文件并生成根目录 `sdkconfig`；同名选项以 `sdkconfig.vendor` 为准。

以好太太为例：

```bash
# 1. 进入 ESP-IDF 环境
source $IDF_PATH/export.sh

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
idf.py -p COM10 flash monitor
```

> **关键**：只替换 `sdkconfig.vendor` 而不删除 `sdkconfig` 时，ESP-IDF 会继续使用已有的 `sdkconfig`，新的厂商配置不会生效。切换厂商后务必删除 `sdkconfig`；如仍怀疑缓存残留，再执行 `idf.py fullclean`。
>
> 目标芯片已在 `sdkconfig.defaults` 中指定为 `esp32s3`，正常不需要先执行 `idf.py set-target`。若执行过 `set-target`，它生成的 `sdkconfig` 同样应在编译前删除。

### 2.1 构建产物

| 产物 | 说明 |
|------|------|
| `build/bootloader/bootloader.bin` | 二级引导程序 |
| `build/partition_table/partition-table.bin` | 分区表 |
| `build/ota_data_initial.bin` | OTA 数据初始值 |
| `build/joyinside-demo.bin` | 应用固件 |
| `build/voice.bin` | 语音资源 SPIFFS 镜像 |
| `build/srmodels/srmodels.bin` | 唤醒词模型镜像 |

---

## 3. 批量构建

[`build_all.sh`](../build_all.sh) 遍历 `configs/sdkconfig.vendor.*`，逐个生成 `sdkconfig` 并编译打包：

```bash
./build_all.sh
```

流程：

1. 检查 ESP-IDF 环境（未检测到 `IDF_PATH` 时尝试自动克隆安装）
2. 备份当前根目录的 `sdkconfig.vendor` 与 `sdkconfig`（后缀 `.build_all.bak`）
3. 对每个 `configs/sdkconfig.vendor.*`：
   - 复制为根目录 `sdkconfig.vendor`
   - 删除 `sdkconfig` / `sdkconfig.old`，确保重新生成
   - 存在 `build/` 时执行 `idf.py fullclean`，再执行 `idf.py reconfigure`，由 `sdkconfig.defaults + sdkconfig.vendor` 生成新的 `sdkconfig`
   - 打印当前 `CONFIG_VENDOR_*` 与 `CONFIG_VOICE_PATH`，执行 `idf.py build`
   - 调用 `merge_all.sh <厂商名>` 生成合并固件
   - 打包 `images/{版本号}/{厂商}/jd-iot-s3_{版本号}_{厂商}.zip`
4. 脚本退出时（含异常中断）删除本次生成的 `sdkconfig`，并恢复原始 `sdkconfig.vendor` / `sdkconfig`（若原本存在）

> `configs/sdkconfig.vendor.mulinsen.tracksocket` 这类含多个点的厂商名，产物目录和 ZIP 名中的 `.` 会替换为 `_`（如 `mulinsen_tracksocket`）。

产物目录结构：

```text
images/
└── 1.7.13/
    ├── haotaitai/
    │   ├── bootloader.bin
    │   ├── partition_table.bin
    │   ├── ota_data.bin
    │   ├── app.bin
    │   ├── voice.bin
    │   ├── models.bin
    │   ├── jd-iot-s3_1.7.13_all.bin    # 16MB 合并整包
    │   └── jd-iot-s3_1.7.13_ota.bin    # 仅应用，用于 OTA
    ├── meiling/
    └── ...
```

> 脚本依赖 bash 环境（Windows 下用 Git Bash），并需要 `zip`、`dd`、`tr` 命令可用。任一配置编译失败会记录并继续，最终汇总失败列表并以非零码退出。

---

## 4. 合并固件

[`merge_all.sh`](../merge_all.sh) 把各分区镜像合并成一个 16MB 整包，用于产线一次性烧录：

```bash
./merge_all.sh haotaitai     # 参数为输出子目录名，缺省为 default
```

### 4.1 合并偏移

合并脚本按以下偏移写入（与 [`partitions.csv`](../partitions.csv) 一致，已用构建产物核对）：

| 偏移 | 内容 | 分区 |
|------|------|------|
| `0x000000` | `bootloader.bin` | — |
| `0x008000` | `partition-table.bin` | — |
| `0x01D000` | `ota_data.bin` | `otadata` |
| `0x020000` | `app.bin` | `ota_0` |
| `0x820000` | `voice.bin` | `voice` |
| `0xB20000` | `models.bin`（`srmodels.bin`） | `model` |

整包大小固定 **16MB**（`FLASH_SIZE=16M`），未写入区域填 `0xFF`。

### 4.2 分区表

| 分区 | 类型 | 偏移 | 大小 |
|------|------|------|------|
| `nvs` | data/nvs | `0x009000` | 80K |
| `otadata` | data/ota | `0x01D000` | 8K |
| `phy_init` | data/phy | `0x01F000` | 4K |
| `ota_0` | app/ota_0 | `0x020000` | 4M |
| `ota_1` | app/ota_1 | `0x420000` | 4M |
| `voice` | data/spiffs | `0x820000` | 3M |
| `model` | data/spiffs | `0xB20000` | 3M |
| `mcu` | data/spiffs | `0xE20000` | 1M |

> 调整分区后需重新编译并**全新烧录**（合并整包会一并写入新分区表）。改动时注意 `ota_0`/`ota_1` 地址需对齐 `0x10000`。

### 4.3 两种整包

| 文件 | 用途 |
|------|------|
| `jd-iot-s3_{版本}_all.bin` | bootloader + 分区表 + OTA 数据 + 应用 + 语音 + 模型，全新烧录 |
| `jd-iot-s3_{版本}_ota.bin` | 仅应用固件，用于 OTA 升级包 |

---

## 5. 烧录

### 5.1 单板调试

```bash
idf.py -p COM10 flash monitor
```

日志口为 UART0，波特率 115200，退出监控用 `Ctrl+]`。

### 5.2 产线烧录

使用合并整包配合乐鑫批量烧录工具（`flash_download_tool`），整包从偏移 `0x0` 一次写入即可，无需逐分区配置。

手工按分区烧录时，各偏移见 §4.1。

### 5.3 模拟 OTA 升级

把 `_ota.bin` 烧录到当前运行分区之外的 OTA 分区：

| 当前运行 | 目标分区 | 偏移 |
|----------|----------|------|
| `ota_0` | `ota_1` | `0x420000` |
| `ota_1` | `ota_0` | `0x020000` |

---

## 6. 出包检查清单

- [ ] `main/version.h` 的 `FIRM_VERSION` 已更新为本次发布版本
- [ ] 目标厂商配置已全部编译通过（`build_all.sh` 无失败项）
- [ ] 合并整包大小确为 16MB
- [ ] `_ota.bin` 与 `_all.bin` 均存在
- [ ] 抽查烧录后 `version` 命令输出与版本号一致
- [ ] 抽查语音提示音正常（voice 分区内容与厂商匹配）
- [ ] 抽查唤醒词命中（model 分区与厂商唤醒词匹配）
- [ ] `change.md` 已补充本次更新说明

---

## 7. 相关文档

- [快速开始](quick-start.md) — 环境搭建与前置条件
- [多厂商定制](vendor-customization.md) — 厂商配置与新增厂商步骤
- [模组 OTA](OTA.md) — 在线升级模块接口
- [MCU 固件升级说明](MCU_OTA.md) — 向 MCU 下发固件的对接说明
