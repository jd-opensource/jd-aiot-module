# JoyInside 日志模块使用指南

> [English](en/log.md) | 简体中文

本文档基于 `components/joyinside_log/` 源码，说明日志级别、输出宏、格式化行为、颜色码、运行时控制接口以及与 ESP-IDF 日志系统（`ESP_LOG`）的关系。

---

## 一、模块总览

`components/joyinside_log/` 是 JoyInside 固件中业务代码统一使用的分级日志组件。它不依赖 `esp_log`，而是直接调用 `printf`/自定义输出函数，自带级别过滤、ANSI 颜色与十六进制转储。

目录下共有 3 个文件：

| 文件 | 作用 |
|------|------|
| `joyinside_log.h` | 级别枚举、输出宏、类型与函数声明 |
| `joyinside_log.c` | 级别过滤、格式化、颜色、时间戳、hex dump 实现 |
| `CMakeLists.txt` | 组件构建配置 |

构建配置只有一句：

```cmake
idf_component_register(SRCS "joyinside_log.c"
                        INCLUDE_DIRS "."
                        REQUIRES joyinside_util)
```

> **依赖**：`joyinside_log.c` 通过 `joyinside_date_ms_str()` 生成时间戳，声明位于 `components/joyinside_util/joyinside_time.h`。注意 `joyinside_util` 的 `CMakeLists.txt` 又 `REQUIRES joyinside_log`，两者形成组件级循环依赖（见第十节“注意事项”）。

---

## 二、日志级别

级别定义在 `joyinside_log.h` 中，是无名枚举，共 5 级，数值越大级别越高：

```c
enum {
    JOYINSIDE_LOG_LEVEL_VERBOSE = 0,
    JOYINSIDE_LOG_LEVEL_DEBUG,
    JOYINSIDE_LOG_LEVEL_INFO,
    JOYINSIDE_LOG_LEVEL_WARNING,
    JOYINSIDE_LOG_LEVEL_ERROR,
};
```

| 枚举 | 数值 | 单字母 | 含义 |
|------|------|--------|------|
| `JOYINSIDE_LOG_LEVEL_VERBOSE` | 0 | `V` | 最详细 |
| `JOYINSIDE_LOG_LEVEL_DEBUG` | 1 | `D` | 调试 |
| `JOYINSIDE_LOG_LEVEL_INFO` | 2 | `I` | 常规信息 |
| `JOYINSIDE_LOG_LEVEL_WARNING` | 3 | `W` | 警告 |
| `JOYINSIDE_LOG_LEVEL_ERROR` | 4 | `E` | 错误 |

过滤规则为 `level < _joyinside_log_level` 时直接返回。因此“当前级别”是**最低输出级别**：设为 `INFO` 时输出 INFO/WARNING/ERROR，V/D 被丢弃。

模块内部静态变量 `_joyinside_log_level` 的初值为 `JOYINSIDE_LOG_LEVEL_VERBOSE`，即**默认输出全部级别**。该默认值与 ESP-IDF 的 `CONFIG_LOG_DEFAULT_LEVEL` 无关。

> `joyinside_log_set_level()` 不校验参数范围。传入 0～4 以外的值时，过滤按整数比较生效，但格式化阶段 `switch` 无 `default` 分支，级别字母会输出为空（形如 `[][时间]: ...`），颜色变量也不会被赋值。业务代码应只使用上述枚举值。

---

## 三、输出宏

头文件提供 5 个宏，每个宏最终调用 `joyinside_log_printf()`，用法与 `printf` 一致：

| 宏 | 展开后的级别 |
|----|--------------|
| `joyinside_log_verbose(fmt, ...)` | `JOYINSIDE_LOG_LEVEL_VERBOSE` |
| `joyinside_log_debug(fmt, ...)` | `JOYINSIDE_LOG_LEVEL_DEBUG` |
| `joyinside_log_info(fmt, ...)` | `JOYINSIDE_LOG_LEVEL_INFO` |
| `joyinside_log_warn(fmt, ...)` | `JOYINSIDE_LOG_LEVEL_WARNING` |
| `joyinside_log_err(fmt, ...)` | `JOYINSIDE_LOG_LEVEL_ERROR` |

宏定义的完整形式（逐字，注意 `warn` 的 `#ifndef` 后有两个空格）：

```c
#ifndef joyinside_log_verbose
#define joyinside_log_verbose(fmt, ...) joyinside_log_printf(JOYINSIDE_LOG_LEVEL_VERBOSE, fmt, ##__VA_ARGS__)
#endif

#ifndef joyinside_log_debug
#define joyinside_log_debug(fmt, ...) joyinside_log_printf(JOYINSIDE_LOG_LEVEL_DEBUG, fmt, ##__VA_ARGS__)
#endif

#ifndef joyinside_log_info
#define joyinside_log_info(fmt, ...) joyinside_log_printf(JOYINSIDE_LOG_LEVEL_INFO, fmt, ##__VA_ARGS__)
#endif

#ifndef  joyinside_log_warn
#define joyinside_log_warn(fmt, ...) joyinside_log_printf(JOYINSIDE_LOG_LEVEL_WARNING, fmt, ##__VA_ARGS__)
#endif

#ifndef joyinside_log_err
#define joyinside_log_err(fmt, ...) joyinside_log_printf(JOYINSIDE_LOG_LEVEL_ERROR, fmt, ##__VA_ARGS__)
#endif
```

5 个宏都包在 `#ifndef` 中，因此应用可以在包含头文件之前预定义同名宏，将日志重定向或编译期裁剪（注意：若预定义宏不带参数，需自行保证 `fmt` 被使用，避免 `-Wunused` 告警）。

### 3.1 使用示例

```c
joyinside_log_verbose("verbose message: %d", val);
joyinside_log_debug("debug message");
joyinside_log_info("device boot, version %s", "1.7.19");
joyinside_log_warn("battery low: %d%%", 20);
joyinside_log_err("connect failed, err = %d", err);
```

---

## 四、输出格式

每条日志由一次 `__joyinside_log_func()` 调用输出，格式串逐字为：

```c
"%s[%s][%s]: %s%s\n"
```

对应：`颜色转义` + `[级别字母]` + `[时间]` + `: ` + `消息` + `颜色复位` + 换行。时间来自 `joyinside_date_ms_str()`，格式为 `MM-DD HH:MM:SS.mmm`（**无年份**）。

终端中看到的形态（`^[` 表示 ESC）：

```text
^[[0;32m[I][11-23 12:02:34.567]: device boot, version 1.7.19^[[0m
^[[0;31m[E][11-23 12:02:35.001]: connect failed, err = -1^[[0m
```

格式化细节（均以 `joyinside_log.c` 为准）：

1. 消息先经 `vsnprintf()` 写入 256 字节栈缓冲区（宏 `LOG_BUF_SIZE`），最多保留 255 字节，超出部分截断。
2. 输出前会删除消息末尾所有 `\r`、`\n`，再统一补一个 `\n`；因此调用方无需自己加换行，加了也不会出现空行。
3. 级别字母固定为单字符 `V/D/I/W/E`，不输出完整级别名。
4. 时间戳取本机系统时间（`gettimeofday` + `localtime_r`）。未做 SNTP 同步时显示 1970 年基准时间，需要业务侧先完成对时。

---

## 五、颜色码

`joyinside_log.c` 顶部将 `HAS__JS_LOG_COLORS` 固定定义为 `1`，并使用 `#ifdef HAS__JS_LOG_COLORS` 选择颜色分支。ANSI 颜色码如下：

| 宏 | 颜色码 | 用于级别 |
|----|--------|----------|
| `_JS_LOG_COLOR_RED` | `"31"` | ERROR（`_JS_LOG_COLOR_E`） |
| `_JS_LOG_COLOR_BROWN` | `"33"` | WARNING（`_JS_LOG_COLOR_W`） |
| `_JS_LOG_COLOR_GREEN` | `"32"` | INFO（`_JS_LOG_COLOR_I`） |
| 空串 `""` | 无 | DEBUG（`_JS_LOG_COLOR_D`）、VERBOSE（`_JS_LOG_COLOR_V`） |

颜色包装宏与复位：

```c
#define _JS_LOG_COLOR(COLOR)  "\033[0;" COLOR "m"
#define _JS_LOG_BOLD(COLOR)   "\033[1;" COLOR "m"
#define _JS_LOG_RESET_COLOR   "\033[0m"
```

实际生效的只有 `_JS_LOG_COLOR()` 与 `_JS_LOG_RESET_COLOR`；`_JS_LOG_BOLD` 已定义但未被使用。颜色转义加在整行最前，复位加在消息末尾、换行之前。

> **关闭颜色的正确做法**：由于代码判断的是 `#ifdef HAS__JS_LOG_COLORS` 而不是 `#if`，把宏改成 `0` **仍然会启用颜色**。要禁用颜色，需注释掉或 `#undef` 该宏，或者修改源码（本仓库文档约定不修改源码）。

---

## 六、核心接口

全部声明逐字如下（`joyinside_log.h`）：

```c
int joyinside_log_get_level(void);

void joyinside_log_set_level(int level);

typedef int (*joyinside_log_func_t)(const char *fmt, ...);
void joyinside_log_set_func(joyinside_log_func_t func);

void joyinside_log_printf(int level, const char *fmt, ...);

void joyinside_log_printf_hex(int level, const void *buf, int len);
```

| 函数 | 返回值 | 说明 |
|------|--------|------|
| `joyinside_log_get_level()` | 当前级别（int） | 返回 `_joyinside_log_level` |
| `joyinside_log_set_level(int level)` | 无 | 直接赋值，不做范围校验，可在运行时任意时刻修改 |
| `joyinside_log_set_func(joyinside_log_func_t func)` | 无 | 替换底层输出函数，默认 `printf`；不校验 `NULL` |
| `joyinside_log_printf(int level, const char *fmt, ...)` | 无 | 宏最终调用的底层函数，先过滤、再格式化输出 |
| `joyinside_log_printf_hex(int level, const void *buf, int len)` | 无 | 十六进制转储，按行复用 `joyinside_log_printf()` |

### 6.1 运行时设置级别

```c
// 只输出 INFO 及以上（INFO/WARNING/ERROR）
joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_INFO);

// 恢复输出全部日志
joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_VERBOSE);

// 查询当前级别
int level = joyinside_log_get_level();
```

本项目的持久化做法（`main/main.c`）：启动时从 NVS 键 `JOYINSIDE_KV_LOG_LEVEL`（字符串值 `"log_l"`，定义见 `main/dev_info/dev_info.h`）读取 `int`，未保存时使用 `JOYINSIDE_LOG_LEVEL_VERBOSE`；控制台命令 `log_level <0-4>` 会同时设置本模块、`hal_log_set_level()` 与 `esp_log_level_set("*", ...)`，并把新级别写回 NVS。

### 6.2 自定义输出函数

```c
static int my_log_output(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int ret = vprintf(fmt, args);
    va_end(args);
    return ret;
}

joyinside_log_set_func(my_log_output);
```

签名必须匹配 `int (*)(const char *fmt, ...)`。自定义函数收到的**不是**预先拼好的单行字符串，而是格式串 `"%s[%s][%s]: %s%s\n"` 及 5 个参数（颜色、级别字母、时间、消息、复位），需要像 `printf` 一样自行 `vprintf`/`vsnprintf`。`func` 不允许为 `NULL`，否则下一次打印会解引用空指针。

### 6.3 十六进制转储

```c
uint8_t data[32] = {0};
joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, data, sizeof(data));
```

每行 16 字节（`BYTES_PER_LINE`），行内格式为：

```text
%08x  <16 个 "%02x ">|<16 个可打印 ASCII，不可打印为 '.'>|
```

示例（每行前面仍带级别、时间与颜色）：

```text
[D][11-23 12:02:34.567]: 00000000  00 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f |................|
[D][11-23 12:02:34.567]: 00000010  10 11 12 13 14 15 16 17 18 19 1a 1b 1c 1d 1e 1f |................|
```

实现要点：

- 先按 `level < _joyinside_log_level` 过滤，再逐行调用 `joyinside_log_printf()`，因此每一行都有独立的时间戳前缀。
- 不足 16 字节的末行，十六进制列用 `-- ` 补齐；但 ASCII 视图循环固定执行 16 次、直接读取 `b[i + j]`，当 `len` 不是 16 的整数倍时会读到缓冲区之外（最多 15 字节）。调用方应保证缓冲区至少比 `len` 多 15 字节，或按 16 字节对齐传入。
- `isprint()` 对非可打印字节显示 `.`；`len <= 0` 时无输出。

---

## 七、与 ESP_LOG 的关系

| 维度 | `joyinside_log` | ESP-IDF `ESP_LOGx` |
|------|-----------------|--------------------|
| 实现 | 直接 `printf` + 自定义函数 | `esp_log` 组件 |
| 级别配置 | `joyinside_log_set_level()` / 内部静态变量 | `esp_log_level_set()`、`CONFIG_LOG_DEFAULT_LEVEL` |
| 编译期裁剪 | 无；所有级别代码都会编译 | 受 `CONFIG_LOG_MAXIMUM_LEVEL` 限制 |
| 标签（TAG） | 无 | 有，按 TAG 设置级别 |
| 颜色 | 源码内固定开启（`HAS__JS_LOG_COLORS`） | 受 `CONFIG_LOG_COLORS` 控制 |
| 输出格式 | `[V/D/I/W/E][MM-DD HH:MM:SS.mmm]: msg` | `I (1234) TAG: msg` 等 |

结论：

1. 两者是**两套独立系统**，设置一边不会自动影响另一边。`sdkconfig.defaults` 中的 `CONFIG_LOG_DEFAULT_LEVEL=3`、`CONFIG_LOG_MAXIMUM_LEVEL=3`、`CONFIG_LOG_COLORS` 未开启等配置只作用于 `ESP_LOGx`，不会改变本模块默认的 VERBOSE 与强制颜色。
2. 项目中通过 `main/main.c` 的 `all_log_set()` 把同一级别同时下发给 `joyinside_log_set_level()`、`hal_log_set_level()` 和 `esp_log_level_set("*", ...)`，从而让两套日志的过滤级别保持一致；这是一层应用约定，不是组件内建行为。
3. 本模块的输出去向跟随 `printf`（通常经 VFS 到 UART 控制台）。若 `stdout` 被重定向，日志也会随之改变去向；需要固定去向时应使用 `joyinside_log_set_func()`。

---

## 八、Kconfig 选项

`components/joyinside_log/` **没有** `Kconfig` 或 `Kconfig.projbuild`，因此**没有任何组件级 Kconfig 开关**。`main/Kconfig.projbuild` 中的 `TD_ENABLE_DEBUG_LOG` 只控制时延探针（`main/lat_probe.c`）的编译，不会改变本模块的行为。可配置项全部是源码常量：

| 常量 | 位置 | 当前值 | 作用 |
|------|------|--------|------|
| `HAS__JS_LOG_COLORS` | `joyinside_log.c` | `1` | 是否编译颜色分支（`#ifdef` 判断，改为 0 无效） |
| `BYTES_PER_LINE` | `joyinside_log.c` | `16` | hex dump 每行字节数 |
| `LOG_BUF_SIZE` | `joyinside_log.c` | `256` | 单条消息格式化缓冲区大小 |

与日志相关的 `sdkconfig.defaults` 配置（仅作用于 ESP-IDF `esp_log`）：

| 配置 | 值 | 影响 |
|------|----|------|
| `CONFIG_LOG_DEFAULT_LEVEL` | `3`（INFO） | `ESP_LOGx` 默认级别 |
| `CONFIG_LOG_MAXIMUM_LEVEL` | `3` | 编译期保留的最高级别 |
| `CONFIG_LOG_COLORS` | 未开启 | `ESP_LOGx` 输出无 ANSI 颜色 |
| `CONFIG_LOG_VERSION` | `1` | 使用日志 v1 实现 |

---

## 九、典型使用场景

### 9.1 调试时临时调整级别

```c
// 开发阶段输出全部日志
joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_VERBOSE);

// 发布阶段只保留警告和错误，降低串口开销
joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_WARNING);
```

### 9.2 打印协议数据包

```c
// 收到的音频/串口数据按十六进制转储
joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, audio_buf, audio_len);
```

项目中 `main/uart_protocol/uart_handler.c`（UART 帧）、`components/nimble_app/gatt_tls/`（GATT/TLS 收发）都使用该接口在 DEBUG 级别转储原始字节。

### 9.3 重定向到自定义后端

```c
static FILE *g_log_fp;   // 由业务侧打开的文件句柄

static int log_to_file(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char line[256];
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n > 0) {
        fwrite(line, 1, (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1, g_log_fp);
    }
    return n;
}

joyinside_log_set_func(log_to_file);
```

---

## 十、注意事项

1. **过滤并非零开销**：`joyinside_log_printf_hex()` 在入口过滤后直接返回，不再读取缓冲区；但 `joyinside_log_printf()` 仍要完成实参求值并承担一次函数调用开销后才丢弃。高频路径建议先用 `if (joyinside_log_get_level() <= JOYINSIDE_LOG_LEVEL_DEBUG)` 判断，再决定是否构造参数。
2. **缓冲区上限**：单条消息最多 255 字节，超长内容被截断，hex dump 的单行输出约 76 字节，不受该上限影响。
3. **线程安全**：模块自身无锁，级别与输出函数都是普通静态变量；每条日志只调用一次底层输出函数，跨行日志在并发时仍可能交错。运行时修改级别/输出函数与打印并发属于数据竞争，应在初始化阶段完成设置。
4. **时间戳**：依赖 `joyinside_time` 的 `joyinside_date_ms_str()`，系统时间未同步时显示 1970 年时间。
5. **颜色**：ANSI 转义会写入日志文件或 Web 串口等不支持颜色的终端，需按第五节的方法禁用。
6. **组件循环依赖**：`joyinside_log` 的 `REQUIRES joyinside_util` 与 `joyinside_util` 的 `REQUIRES joyinside_log` 互指。调整组件依赖或单独构建该组件时需留意。
7. **hex dump 越界读**：末行不足 16 字节时会读取 `len` 之后最多 15 字节，属于已实现的潜在缺陷（见 6.3），调用方需保证缓冲区余量。

---

## 相关文档

- [Components 模块 API](components.md)
- [API 参考](api-reference.md)
- [工具库](util.md)
- [快速开始](quick-start.md)
- [JoyInside 项目总览](about-joyinside.md)

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
