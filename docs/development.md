# 开发指南

> [English](en/development.md) | 简体中文

本文面向在本仓库上继续开发的工程师，覆盖开发环境、仓库与命名约定、代码风格、日志与
错误码规范、新增模块的完整步骤、提交信息与分支版本流程，以及提交前必须通过的合规与
文档检查。文中命令、路径与配置符号均取自仓库现有内容。

---

## 1. 概述

本仓库是一套基于 ESP-IDF 的 ESP32-S3 固件工程，版本号由 `main/version.h` 定义：

```c
#undef FIRM_VERSION
#define FIRM_VERSION "1.7.19"

#define HW_OEM "JD"
#define HW_VERSION "V1"
```

工程特点决定了开发约定：

| 特点 | 对开发的影响 |
|------|--------------|
| 一套代码 + 多厂商配置（`configs/sdkconfig.vendor.*`） | 任何新增配置项都必须给出**所有厂商可用**的默认值，厂商差异用 `CONFIG_VENDOR_*` 区分 |
| 大量功能由托管组件（`managed_components/`）提供 | 不修改托管组件；需要改动时改用 `components/` 内的本地组件 |
| 开源发布（`GPL-2.0-only`） | 每个自研文件必须带 SPDX 头，第三方代码必须登记许可证 |
| 中英双语文档 | 代码变更需同步更新 `docs/` 与 `docs/en/` 下的对应文档 |

---

## 2. 架构与目录

### 2.1 开发环境

| 项目 | 要求 |
|------|------|
| ESP-IDF | v5.5.x（`sdkconfig.defaults` 由 IDF 5.5.4 生成；CI 使用 `espressif/idf:release-v5.5` 镜像） |
| 目标芯片 | `esp32s3`（`idf.py set-target esp32s3`） |
| Python | 3.11（CI 的 `actions/setup-python` 版本；检查脚本仅用标准库） |
| 串口 | 设备控制台走 USB Serial/JTAG，不是 UART0 |

```bash
. $IDF_PATH/export.sh
cp configs/sdkconfig.vendor.default sdkconfig.vendor
idf.py set-target esp32s3
idf.py build
```

### 2.2 仓库结构

```text
.
├── CMakeLists.txt          # 顶层工程：SDKCONFIG_DEFAULTS、编译选项、voice 分区镜像
├── main/                   # 应用层（组件名 main）
├── components/             # 本地组件（wifi_manager、joyinside_log、esp_cron…）
├── managed_components/     # 托管组件，只读
├── third_party/images/     # 第三方图片资源（demo_rgb565.c）
├── configs/                # 16 个厂商的 sdkconfig.vendor.*
├── voice/                  # 按厂商分目录的提示音资源（打包进 voice 分区）
├── tools/                  # 合规检查、文档检查、录音上位机
├── docs/                   # 中文文档正文（英文镜像在 docs/en/）
├── partitions.csv          # 分区表
├── sdkconfig.defaults      # 公共默认配置
└── sdkconfig.vendor        # 当前厂商覆盖配置（由脚本复制生成）
```

`main/` 下按功能分子目录：`audio/`、`hardware/`、`joyinside/`、`xiot_cloud/`、
`uart_protocol/`、`scheduler/`、`prox_wakeup/`、`ota/`、`dev_info/`、`recorder/`。

### 2.3 构建入口

顶层 `CMakeLists.txt` 用两个配置文件叠加生成 `sdkconfig`：

```cmake
set(SDKCONFIG_DEFAULTS
    "${CMAKE_SOURCE_DIR}/sdkconfig.defaults"
    "${CMAKE_SOURCE_DIR}/sdkconfig.vendor"
)
```

同时定义了本工程的编译选项与提示音镜像：

```cmake
if (NOT RELEASE)
  add_definitions("-g -O0")
endif()

add_compile_options("-Wno-format")
add_compile_options("-Wno-unused-label")

project(joyinside-demo)

spiffs_create_partition_image(voice ${CONFIG_VOICE_PATH} FLASH_IN_PROJECT)
```

批量构建用 `build_all.sh`（或 `build_all.py`）：脚本遍历 `configs/sdkconfig.vendor.<厂商>`，
逐个复制为根目录的 `sdkconfig.vendor`、删除旧 `sdkconfig`、重新编译，并在退出时恢复原
`sdkconfig.vendor` / `sdkconfig`（备份后缀 `.build_all.bak`）。细节见
[构建与发布](build-and-release.md)。

---

## 3. 关键数据结构与约定

### 3.1 错误码 `joyinside_err_t`

定义在 `components/joyinside_util/joyinside_err.h`：

```c
typedef enum {
 	JOYINSIDE_ERR_FAIL =       -1,      /*!< Generic esp_err_t code indicating failure */
	JOYINSIDE_OK = 0,
	JOYINSIDE_ERR_OK = JOYINSIDE_OK,

	JOYINSIDE_ERR_NO_MEM = 				0x101,   /*!< Out of memory */
 	JOYINSIDE_ERR_INVALID_ARG  =       	0x102,   /*!< Invalid argument */
 	JOYINSIDE_ERR_INVALID_STATE =      	0x103,   /*!< Invalid state */
 	JOYINSIDE_ERR_INVALID_SIZE =       	0x104,   /*!< Invalid size */
 	JOYINSIDE_ERR_NOT_FOUND =          	0x105,   /*!< Requested resource not found */
 	JOYINSIDE_ERR_NOT_SUPPORTED =      	0x106,  /*!< Operation or feature not supported */
 	JOYINSIDE_ERR_TIMEOUT  =           	0x107,   /*!< Operation timed out */
 	JOYINSIDE_ERR_INVALID_RESPONSE = 	0x108,   /*!< Received response was invalid */
 	JOYINSIDE_ERR_INVALID_CRC  =       	0x109,   /*!< CRC or checksum was invalid */
 	JOYINSIDE_ERR_INVALID_VERSION =    	0x10A,  /*!< Version was invalid */
 	JOYINSIDE_ERR_INVALID_MAC =        	0x10B,  /*!< MAC address was invalid */
 	JOYINSIDE_ERR_NOT_FINISHED =       	0x10C,  /*!< Operation has not fully completed */
 	JOYINSIDE_ERR_NOT_ALLOWED  =       	0x10D,  /*!< Operation is not allowed */
	JOYINSIDE_ERR_BUSY	=				0x10E,
	JOYINSIDE_ERR_NOT_INIT = 			0x10F,
	JOYINSIDE_ERR_BUFFER_TOO_SMALL = 	0x110,
	JOYINSIDE_ERR_STORAGE  = 			0x111,
}joyinside_err_t;
```

约定：

- 应用层对外接口优先返回 `joyinside_err_t`，需要与 ESP-IDF API 互操作时用 `esp_err_t`；
- `JOYINSIDE_ERR_OK` 与 `JOYINSIDE_OK` 等价（后者为 0），源码中两种写法都存在；
- 返回值判空写法沿用现有代码：`if (ret != JOYINSIDE_ERR_OK)` / `if (ret != JOYINSIDE_OK)`。

### 3.2 日志级别

`components/joyinside_log/joyinside_log.h`：

```c
enum {
    JOYINSIDE_LOG_LEVEL_VERBOSE = 0,
    JOYINSIDE_LOG_LEVEL_DEBUG,
    JOYINSIDE_LOG_LEVEL_INFO,
    JOYINSIDE_LOG_LEVEL_WARNING,
    JOYINSIDE_LOG_LEVEL_ERROR,
};
```

控制台 `log_level` 命令接受的取值即 `verbose:0 debug:1 info:2 warning:3 error:4`。

### 3.3 模块注册结构（`main/CMakeLists.txt`）

新增源文件通过 `idf_component_register()` 的 `SRCS` 与 `INCLUDE_DIRS` 注册；
厂商/功能相关的源文件用 `_SRCS` 变量按条件累加：

```cmake
set(_SRCS "")
if (CONFIG_VENDOR_DEMO)
    set(_SRCS
		${_SRCS}
        "hardware/botton.c")
endif()

idf_component_register(
    SRCS
        "main.c"
        ...
        ${_SRCS}
    INCLUDE_DIRS
        "./"
        ...
)
```

已注册的子目录：`./`、`./xiot_cloud/`、`./dev_info/`、`./uart_protocol/`、
`./uart_protocol/Factory/`、`./joyinside`、`./scheduler`、`./hardware`、`./audio`、
`./recorder`、`../third_party/images`、`./prox_wakeup/mic/`、`./prox_wakeup/udp/`、
`./prox_wakeup/rms_config/`、`./ota/`。

---

## 4. API 与参数

### 4.1 日志接口（`joyinside_log.h`，逐字）

```c
#define joyinside_log_verbose(fmt, ...) joyinside_log_printf(JOYINSIDE_LOG_LEVEL_VERBOSE, fmt, ##__VA_ARGS__)
#define joyinside_log_debug(fmt, ...) joyinside_log_printf(JOYINSIDE_LOG_LEVEL_DEBUG, fmt, ##__VA_ARGS__)
#define joyinside_log_info(fmt, ...) joyinside_log_printf(JOYINSIDE_LOG_LEVEL_INFO, fmt, ##__VA_ARGS__)
#define joyinside_log_warn(fmt, ...) joyinside_log_printf(JOYINSIDE_LOG_LEVEL_WARNING, fmt, ##__VA_ARGS__)
#define joyinside_log_err(fmt, ...) joyinside_log_printf(JOYINSIDE_LOG_LEVEL_ERROR, fmt, ##__VA_ARGS__)

int joyinside_log_get_level(void);
void joyinside_log_set_level(int level);
typedef int (*joyinside_log_func_t)(const char *fmt, ...);
void joyinside_log_set_func(joyinside_log_func_t func);
void joyinside_log_printf(int level, const char *fmt, ...);
void joyinside_log_printf_hex(int level, const void *buf, int len);
```

### 4.2 检查脚本 CLI

| 命令 | 参数 | 行为 |
|------|------|------|
| `python3 tools/compliance/check_headers.py` | `--quiet`（仅输出失败项） | 校验 SPDX 头、敏感/禁用内容、第三方许可证文件、`NOTICE` 覆盖；退出码 0 通过 / 1 失败 |
| `python3 tools/compliance/add_license_headers.py` | `--dry-run` | 幂等补齐自研文件的 SPDX 头；已带 `SPDX-License-Identifier` 的文件跳过 |
| `python3 tools/docs/check_links.py` | `--include-third-party` | 检查 Markdown 相对链接与图片是否存在；跳过 `http/https/mailto/#` |
| `python3 tools/docs/check_bilingual.py` | 无 | 校验 `docs/` 与 `docs/en/` 一一对应、代码块数量一致、英文镜像不含中文正文、语言切换行存在 |

`check_headers.py` 中定义的自研目录（`FIRST_PARTY_DIRS`）：`main`、
`components/battery`、`components/joyinside_log`、`components/joyinside_util`、
`components/nimble_app`、`components/wifi_manager`、`components/xmodem`、
`components/xcp_client/src`、`components/xcp_client/thirdparty/socket`、
`third_party/images`、`tools`。第三方目录（保留上游许可证头）如 `components/cJSON`、
`components/uthash`、`components/esp_cron`、`components/esp_lcd_nv3022b`、
`components/sr_ringbuf`、`components/xcp_client/thirdparty/*`。

### 4.3 文件头模板

C 源文件（**必须**出现在每个自研 `.c` / `.h` 顶部）：

```c
/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */
```

脚本类用 `#` 注释，Windows 批处理用 `REM`。

---

## 5. 流程

### 5.1 新增模块与合入流程

```mermaid
flowchart TD
    A[确定模块归属: main/ 子目录 或 components/] --> B[创建 .c / .h 并加 SPDX 头]
    B --> C[在 main/CMakeLists.txt 的 SRCS 注册源文件]
    C --> D[按需在 INCLUDE_DIRS 增加目录]
    D --> E{是否引入新配置项?}
    E -- 是 --> F[在 main/Kconfig.projbuild 增加 config 与 help]
    E -- 否 --> G[编写日志与自测]
    F --> G
    G --> H[idf.py build 至少一个厂商配置]
    H --> I[更新 docs/ 与 docs/en/ 对应文档]
    I --> J[运行合规与文档检查]
    J --> K[git commit -s + PR]
    K --> L[合规 CI + Review 后合入 main]
    L --> M[打版本: version.h + CHANGELOG.md + 批量构建 configs/*]
```

---

## 6. 配置项（真实取值）

### 6.1 Kconfig 结构（`main/Kconfig.projbuild`）

菜单根为 `menu "Jingdong IoT configure"`，厂商选择是一个 `choice VENDOR_CHOICE`
（`default VENDOR_DEFAULT`），每个厂商 `config` 用 `select SR_WN_*` 绑定唤醒词，例如：

```text
	config VENDOR_DEFAULT
		bool "default vendor, wakeup word is nihaodongdong"
		select SR_WN_WN9_NIHAODONGDONG_TTS2
```

调试选项（本文件第 122 行起）：`config TD_ENABLE_DEBUG_LOG`，`bool`，`default n`。
提示音目录是字符串型并按厂商给默认值：`config VOICE_PATH` 的 `default` 依次覆盖
`voice/tongshijie`、`voice/haotaitai`、`voice/meiling`、`voice/demo`、`voice/40309`
（`VENDOR_HUIDA_TOILET`、`VENDOR_LUFU_MATTRESS`、`VENDOR_AILISHITE`）、
`voice/40619`（`VENDOR_TIANKANG_MATTRESS`），兜底 `voice/default`。

新增 `config` 时的硬性要求：给 `bool`/`choice` 提供 `default`、给 `string`/`int` 提供
`default`、写 `help` 文本；若影响产物（分区、语音资源），必须同步
[构建与发布](build-and-release.md) 与 [多厂商定制](vendor-customization.md)。

### 6.2 厂商配置

`configs/` 下共 16 个文件：`sdkconfig.vendor.default`、`ailishite`、`demo`、
`docox.mirror`、`haotaitai`、`huida.showerhead`、`huida.toilet`、`huipu.desklamp`、
`leshi.floorlamp`、`lufu.mattress`、`meiling`、`mulinsen.tracksocket`、
`tiankang.mattress`、`tongshijie`、`xiangshan`、`zhihuashi`。

### 6.3 编译与分区参数

| 项目 | 值 | 来源 |
|------|-----|------|
| 工程名 | `joyinside-demo` | 顶层 `CMakeLists.txt` |
| 未定义 `RELEASE` 时 | `add_definitions("-g -O0")` | 顶层 `CMakeLists.txt` |
| 屏蔽的告警 | `-Wno-format`、`-Wno-unused-label` | 顶层 `CMakeLists.txt` |
| app 分区 | `ota_0` @ `0x20000` 4M、`ota_1` @ `0x420000` 4M | `partitions.csv` |
| 资源分区 | `voice` 3M、`model` 3M、`mcu` 1M；`nvs`/`otadata`/`phy_init` 为 80K/8K/4K | `partitions.csv` |
| 提示音镜像 | `spiffs_create_partition_image(voice ${CONFIG_VOICE_PATH} FLASH_IN_PROJECT)` | 顶层 `CMakeLists.txt` |

---

## 7. 典型用法

### 7.1 代码风格

| 规则 | 现状（可直接对照） |
|------|--------------------|
| 缩进 | 4 个空格。全部 `main/**/*.c` 中仅 `main/main.c` 第 739 行残留 1 处制表符，新代码不要用 Tab |
| 命名 | `snake_case`：函数 `board_input_data()`、变量 `_g_audio`、静态量 `s_dest_fd` |
| 模块前缀 | 应用层 `joyinside_`、`app_audio_`、`board_`、`audio_`、`lat_`；组件层 `wifi_manager_`、`xcp_`、`cron_` |
| 类型后缀 | `_t`：`audio_t`、`board_t`、`task_info_t`、`joyinside_err_t` |
| 私有全局 | 文件级 `static` + `_g_xxx` 命名（`_g_audio`、`_g_board`、`_g_joyinside`） |
| 宏 | 全大写（`PLAY_FRAME_RATE`、`DRAIN_BUF_SIZE`），带单位注释 |
| 头文件保护 | 现存三种写法：`__JOYINSIDE_ERR_H`、`_UDP_SENDER_H`、`TASK_MONITOR_H`；新文件建议用 `__XXX_H__` |
| 注释 | 中文说明 + `/* ... */`；函数注释用 `@brief` / `@param` / `@return` |

### 7.2 新增一个模块（最小示例）

```c
/* main/demo/demo_feature.h（SPDX 头见 4.3 节，此处省略） */
#ifndef __DEMO_FEATURE_H__
#define __DEMO_FEATURE_H__

#include "joyinside_err.h"

/**
 * @brief 初始化 demo 功能
 * @return JOYINSIDE_OK 成功，其它为失败
 */
joyinside_err_t demo_feature_init(void);

#endif /* __DEMO_FEATURE_H__ */
```

对应改动：

1. `main/CMakeLists.txt` 的 `SRCS` 增加 `"demo/demo_feature.c"`；
2. `INCLUDE_DIRS` 增加 `"./demo"`；
3. 若需要开关，在 `main/Kconfig.projbuild` 增加 `config DEMO_FEATURE_ENABLE`；
4. 在 `docs/main.md` 与 `docs/en/main.md` 记录接口；
5. 运行第 8 节的检查命令。

### 7.3 日志使用

```c
joyinside_log_info("audio init success.");
joyinside_log_err("audio_recorder_open failed: %d", ret);
joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, buf, len);
```

禁止直接 `printf` / `ESP_LOGI` 输出业务日志（`board.c` 中个别 `ESP_LOGE("AUDIO", ...)`
属历史遗留，会同时受 `esp_log_level_set("*", ...)` 影响，新代码不要模仿）。

### 7.4 提交信息

格式：`<type>(<scope>): <subject>`，`scope` 用目录或模块名。现有历史示例：
`feat(uart_protocol): support COMBINATION property parse`、
`fix(wifi_manager): change freertos timer to esp_timer`、
`docs(compliance): add third-party inventory`。

常用 `type`：`feat`、`fix`、`docs`、`build`、`pref`（性能）、`chore`、`test`。
每个提交需带 DCO 签名（`git commit -s`），表示同意以 GPL-2.0-only 授权。

### 7.5 分支与版本

| 分支 | 用途 |
|------|------|
| `main` | 稳定主线 |
| `v1.x.0` | 版本维护分支（CI 在 `push` 到 `main` 与 `v1.*` 时触发） |
| `feat/*`、`fix/*` | 功能 / 修复分支，合入后删除 |

发版需要同步修改：

1. `main/version.h` 的 `FIRM_VERSION`；
2. `CHANGELOG.md`（Keep a Changelog 格式，英文）；
3. `docs/` 与 `docs/en/` 各文档末尾的 `*文档版本：… · 最后更新：…*`；
4. `README.md` / `README.en.md` 中涉及的版本与统计数字。

---

## 8. 排查与注意事项

### 8.1 提交前检查清单

```bash
python3 tools/compliance/check_headers.py     # SPDX 头 / 敏感内容 / 许可证 / NOTICE
python3 tools/docs/check_links.py             # 文档死链
python3 tools/docs/check_bilingual.py         # 中英文文档一致性
idf.py build                                  # 至少一个厂商配置能编过
```

CI 对应关系：`.github/workflows/compliance.yml` 在 `push` 到 `main`、`v1.*` 及所有
`pull_request` 上依次执行上述三个脚本；`.github/workflows/build.yml` 是 `workflow_dispatch`
手动触发，输入 `vendor`（对应 `configs/sdkconfig.vendor.<vendor>`），在
`espressif/idf:release-v5.5` 容器中 `idf.py set-target esp32s3 && idf.py build`。

### 8.2 常见开发问题

| 现象 | 原因 | 处理 |
|------|------|------|
| 链接报 `undefined reference to xxx` | 源文件没加进 `SRCS` | 检查 `main/CMakeLists.txt`；注意 `opus_encodec_decodec.c` 与 `recorder/udp_recorder.c` 当前**有意**未编译 |
| 头文件找不到 | 目录未加进 `INCLUDE_DIRS` | 例如 `./recorder` 只提供头文件可见性，不等于参与编译 |
| 改了 `sdkconfig.vendor` 却无效果 | 根目录 `sdkconfig` 已存在时 IDF 不会重新叠加 defaults | 删除 `sdkconfig` 后重新 `idf.py build`（`build_all.sh` 即如此做） |
| 新增 `config` 后选项不出现 | 未放在 `main/Kconfig.projbuild` 的菜单内 | 确认缩进与 `menu`/`endmenu` 配对，然后 `idf.py menuconfig` |
| 合规检查报 "缺 SPDX 头" | 新文件未加头 | `python3 tools/compliance/add_license_headers.py` 自动补齐 |
| 合规检查报敏感内容 | 文件中出现内网域名、内网 IP、"All rights reserved" | 改为公开地址或删除；第三方代码放在 `THIRD_PARTY_DIRS` 内 |
| 死链检查失败 | 链接指向不存在的文件 | 中英文镜像未生成前，不要链接 `docs/en/` 下尚未存在的文件 |
| 编译告警被掩盖 | 工程显式加了 `-Wno-format`、`-Wno-unused-label` | 这两类告警不会报错，需自行审阅；格式串务必与参数类型匹配 |

### 8.3 注意事项

- **不要修改 `managed_components/`**：它由 `main/idf_component.yml` 拉取并受校验和约束，
  需要定制时复制到 `components/` 并登记许可证与 `MODIFICATIONS.md`；
- **不要修改 `LICENSE` / `NOTICE` / `LICENSES/`**：许可证变更需版权方统一决策；
- 引入第三方代码必须在 PR 中说明来源、版本、许可证，并更新 `NOTICE`、
  `docs/third-party.md` 与 `LICENSES/`；
- 任务栈优先放 PSRAM（`task_stack_in_ext = true` 或
  `xTaskCreatePinnedToCoreWithCaps(..., MALLOC_CAP_SPIRAM)`），内部 RAM 留给 WiFi/BLE
  与 AFE 工作内存；
- 实时音频任务的回调里不得出现阻塞式 `printf`、长延时或动态申请内存。

---

## 相关文档

- [快速开始](quick-start.md)
- [构建与发布](build-and-release.md)
- [开源合规说明](compliance.md)
- [第三方组件清单](third-party.md)
- [多厂商定制](vendor-customization.md)
- [日志模块](log.md)
- [音频管线](audio-pipeline.md)
- [FAQ](faq.md)
- [贡献指南](../CONTRIBUTING.md)
- [文档导航](index.md)

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
