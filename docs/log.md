# JoyInside 日志模块使用指南

> 本文档基于 `components/joyinside_log/` 目录下的源码编写，介绍日志模块的接口含义及使用方法。

---

## 一、模块总览

`components/joyinside_log/` 是 JoyInside 项目的统一日志模块，基于标准 `printf` 实现，提供分级日志输出、十六进制打印、日志级别控制、自定义输出函数等功能。

目录下共有 3 个文件：

| 文件 | 作用 |
|------|------|
| `joyinside_log.h` | 日志接口声明（级别枚举、宏定义、函数声明） |
| `joyinside_log.c` | 日志实现（格式化、颜色、时间戳、hex 打印） |
| `CMakeLists.txt` | 组件构建配置 |

---

## 二、日志级别

日志分为 5 个级别，数值越大级别越高（过滤时只输出 `>= 当前级别` 的日志）：

```c
enum {
    JOYINSIDE_LOG_LEVEL_VERBOSE = 0,  // 详细（最低）
    JOYINSIDE_LOG_LEVEL_DEBUG,        // 调试
    JOYINSIDE_LOG_LEVEL_INFO,         // 信息
    JOYINSIDE_LOG_LEVEL_WARNING,      // 警告
    JOYINSIDE_LOG_LEVEL_ERROR,        // 错误（最高）
};
```

默认级别为 `JOYINSIDE_LOG_LEVEL_VERBOSE`（输出全部日志）。

---

## 三、日志输出宏

模块提供 5 个便捷宏，对应 5 个级别，用法与 `printf` 一致：

| 宏 | 级别 | 说明 |
|----|------|------|
| `joyinside_log_verbose(fmt, ...)` | VERBOSE | 详细日志 |
| `joyinside_log_debug(fmt, ...)` | DEBUG | 调试日志 |
| `joyinside_log_info(fmt, ...)` | INFO | 信息日志 |
| `joyinside_log_warn(fmt, ...)` | WARNING | 警告日志 |
| `joyinside_log_err(fmt, ...)` | ERROR | 错误日志 |

### 使用方法

```c
joyinside_log_verbose("verbose message: %d", val);
joyinside_log_debug("debug message");
joyinside_log_info("device boot, version %s", "1.0.0");
joyinside_log_warn("battery low: %d%%", 20);
joyinside_log_err("connect failed, err = %d", err);
```

输出格式为：`[级别][时间]: 消息`，例如：

```
[I][09-14 10:30:00.123]: device boot, version 1.0.0
[E][09-14 10:30:01.456]: connect failed, err = -1
```

> 级别字母：V（Verbose）、D（Debug）、I（Info）、W（Warning）、E（Error）。

---

## 四、核心接口

| 函数 | 说明 |
|------|------|
| `joyinside_log_get_level()` | 获取当前日志级别 |
| `joyinside_log_set_level(int level)` | 设置日志级别（低于该级别的日志不输出） |
| `joyinside_log_set_func(joyinside_log_func_t func)` | 自定义输出函数（默认 `printf`） |
| `joyinside_log_printf(int level, const char *fmt, ...)` | 底层日志打印函数（宏最终调用此函数） |
| `joyinside_log_printf_hex(int level, const void *buf, int len)` | 十六进制打印缓冲区 |

### 4.1 设置日志级别

```c
// 只输出 INFO 及以上级别（INFO/WARNING/ERROR）
joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_INFO);

// 恢复输出全部日志
joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_VERBOSE);

// 获取当前级别
int level = joyinside_log_get_level();
```

### 4.2 自定义输出函数

```c
// 自定义输出函数（例如重定向到 UART 或文件）
static int my_log_output(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    int ret = vprintf(fmt, args);
    va_end(args);
    return ret;
}

joyinside_log_set_func(my_log_output);
```

> 自定义函数签名需匹配 `typedef int (*joyinside_log_func_t)(const char *fmt, ...)`。

### 4.3 十六进制打印

```c
uint8_t data[32] = {0x00, 0x01, 0x02, ...};
joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, data, 32);
```

输出格式（每行 16 字节，含偏移、十六进制、ASCII 视图）：

```
00000000  00 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f |................|
00000010  10 11 12 13 14 15 16 17 18 19 1a 1b 1c 1d 1e 1f |................|
```

---

## 五、日志颜色

模块内置 ANSI 颜色支持（`HAS__JS_LOG_COLORS` 默认开启）：

| 级别 | 颜色 |
|------|------|
| ERROR | 红色 |
| WARNING | 棕色 |
| INFO | 绿色 |
| DEBUG | 无颜色 |
| VERBOSE | 无颜色 |

> 颜色通过 ANSI 转义序列实现，在支持 ANSI 的终端（如串口监视器、IDE 终端）中生效；如需禁用颜色，可将 `joyinside_log.c` 中的 `HAS__JS_LOG_COLORS` 改为 `0`。

---

## 六、典型使用场景

### 6.1 调试时临时降低日志级别

```c
// 开发阶段输出全部日志
joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_VERBOSE);

// 发布阶段只输出警告和错误，减少日志开销
joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_WARNING);
```

### 6.2 打印协议数据包

```c
// 打印收到的音频数据（十六进制）
joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, audio_buf, audio_len);
```

---

## 七、注意事项

1. **日志级别过滤**：`joyinside_log_printf()` 内部通过 `level < _joyinside_log_level` 判断，低于当前级别的日志会被直接丢弃，不产生任何输出开销。
2. **缓冲区限制**：单条日志最大 256 字节（`LOG_BUF_SIZE`），超长内容会被截断。
3. **线程安全**：日志模块基于 `printf` 实现，未加锁保护，多线程并发输出时可能出现日志交错，但不会导致崩溃。
4. **时间戳依赖**：日志输出依赖 `joyinside_date_ms_str()`（来自 `joyinside_time` 模块），需确保系统时间已同步，否则时间戳可能不准确。
5. **颜色转义**：日志包含 ANSI 转义序列，若输出到不支持 ANSI 的终端或日志文件，会出现乱码，需禁用颜色。