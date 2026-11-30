# JoyInside Log Module User Guide

> English | [简体中文](../log.md)

This document is based on the source code of `components/joyinside_log/` and explains the log levels, output macros, formatting behavior, color codes, runtime control interfaces, and the relationship with the ESP-IDF logging system (`ESP_LOG`).

---

## 1. Module Overview

`components/joyinside_log/` is the leveled logging component used uniformly by business code in the JoyInside firmware. It does not depend on `esp_log`; instead it calls `printf`/a custom output function directly, and provides level filtering, ANSI colors and hex dumps out of the box.

The directory contains 3 files:

| File | Purpose |
|------|---------|
| `joyinside_log.h` | Level enum, output macros, type and function declarations |
| `joyinside_log.c` | Level filtering, formatting, colors, timestamps, hex dump implementation |
| `CMakeLists.txt` | Component build configuration |

The build configuration is a single statement:

```cmake
idf_component_register(SRCS "joyinside_log.c"
                        INCLUDE_DIRS "."
                        REQUIRES joyinside_util)
```

> **Dependency**: `joyinside_log.c` generates timestamps through `joyinside_date_ms_str()`, declared in `components/joyinside_util/joyinside_time.h`. Note that the `CMakeLists.txt` of `joyinside_util` in turn does `REQUIRES joyinside_log`, so the two form a component-level circular dependency (see Section 10, "Notes").

---

## 2. Log Levels

The levels are defined in `joyinside_log.h` as an anonymous enum with 5 levels; the larger the value, the higher the level:

```c
enum {
    JOYINSIDE_LOG_LEVEL_VERBOSE = 0,
    JOYINSIDE_LOG_LEVEL_DEBUG,
    JOYINSIDE_LOG_LEVEL_INFO,
    JOYINSIDE_LOG_LEVEL_WARNING,
    JOYINSIDE_LOG_LEVEL_ERROR,
};
```

| Enum | Value | Single letter | Meaning |
|------|-------|---------------|---------|
| `JOYINSIDE_LOG_LEVEL_VERBOSE` | 0 | `V` | Most verbose |
| `JOYINSIDE_LOG_LEVEL_DEBUG` | 1 | `D` | Debug |
| `JOYINSIDE_LOG_LEVEL_INFO` | 2 | `I` | Regular information |
| `JOYINSIDE_LOG_LEVEL_WARNING` | 3 | `W` | Warning |
| `JOYINSIDE_LOG_LEVEL_ERROR` | 4 | `E` | Error |

The filter rule is to return immediately when `level < _joyinside_log_level`. The "current level" is therefore the **lowest output level**: when set to `INFO`, INFO/WARNING/ERROR are output and V/D are dropped.

The module-internal static variable `_joyinside_log_level` is initialized to `JOYINSIDE_LOG_LEVEL_VERBOSE`, i.e. **all levels are output by default**. This default is independent of the ESP-IDF `CONFIG_LOG_DEFAULT_LEVEL`.

> `joyinside_log_set_level()` does not validate the parameter range. When a value outside 0-4 is passed, filtering still takes effect by integer comparison, but the formatting-stage `switch` has no `default` branch, so the level letter is output as empty (of the form `[][time]: ...`) and the color variable is left unassigned. Business code should use only the enum values above.

---

## 3. Output Macros

The header provides 5 macros; each one eventually calls `joyinside_log_printf()` and is used in the same way as `printf`:

| Macro | Level after expansion |
|-------|-----------------------|
| `joyinside_log_verbose(fmt, ...)` | `JOYINSIDE_LOG_LEVEL_VERBOSE` |
| `joyinside_log_debug(fmt, ...)` | `JOYINSIDE_LOG_LEVEL_DEBUG` |
| `joyinside_log_info(fmt, ...)` | `JOYINSIDE_LOG_LEVEL_INFO` |
| `joyinside_log_warn(fmt, ...)` | `JOYINSIDE_LOG_LEVEL_WARNING` |
| `joyinside_log_err(fmt, ...)` | `JOYINSIDE_LOG_LEVEL_ERROR` |

The complete form of the macro definitions (verbatim; note the two spaces after the `#ifndef` of `warn`):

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

All 5 macros are wrapped in `#ifndef`, so an application can predefine macros with the same names before including the header to redirect logging or strip it at compile time (note: if a predefined macro takes no arguments, you must ensure `fmt` is used yourself to avoid `-Wunused` warnings).

### 3.1 Usage Example

```c
joyinside_log_verbose("verbose message: %d", val);
joyinside_log_debug("debug message");
joyinside_log_info("device boot, version %s", "1.7.19");
joyinside_log_warn("battery low: %d%%", 20);
joyinside_log_err("connect failed, err = %d", err);
```

---

## 4. Output Format

Each log line is output by one call to `__joyinside_log_func()`, and the format string is verbatim:

```c
"%s[%s][%s]: %s%s\n"
```

which corresponds to: `color escape` + `[level letter]` + `[time]` + `: ` + `message` + `color reset` + newline. The time comes from `joyinside_date_ms_str()` and has the format `MM-DD HH:MM:SS.mmm` (**no year**).

What it looks like in a terminal (`^[` denotes ESC):

```text
^[[0;32m[I][11-23 12:02:34.567]: device boot, version 1.7.19^[[0m
^[[0;31m[E][11-23 12:02:35.001]: connect failed, err = -1^[[0m
```

Formatting details (all per `joyinside_log.c`):

1. The message is first written by `vsnprintf()` into a 256-byte stack buffer (macro `LOG_BUF_SIZE`); at most 255 bytes are kept and the remainder is truncated.
2. Before output, all trailing `\r` and `\n` are removed from the message and a single `\n` is appended; callers therefore need not add a newline themselves, and adding one does not create a blank line.
3. The level letter is always the single character `V/D/I/W/E`; the full level name is not output.
4. The timestamp uses the local system time (`gettimeofday` + `localtime_r`). Without SNTP synchronization the 1970 epoch is shown, so the application must complete time synchronization first.

---

## 5. Color Codes

At the top of `joyinside_log.c`, `HAS__JS_LOG_COLORS` is fixed to `1`, and `#ifdef HAS__JS_LOG_COLORS` selects the color branch. The ANSI color codes are:

| Macro | Color code | Used for level |
|-------|------------|----------------|
| `_JS_LOG_COLOR_RED` | `"31"` | ERROR (`_JS_LOG_COLOR_E`) |
| `_JS_LOG_COLOR_BROWN` | `"33"` | WARNING (`_JS_LOG_COLOR_W`) |
| `_JS_LOG_COLOR_GREEN` | `"32"` | INFO (`_JS_LOG_COLOR_I`) |
| Empty string `""` | none | DEBUG (`_JS_LOG_COLOR_D`), VERBOSE (`_JS_LOG_COLOR_V`) |

Color wrapper macros and reset:

```c
#define _JS_LOG_COLOR(COLOR)  "\033[0;" COLOR "m"
#define _JS_LOG_BOLD(COLOR)   "\033[1;" COLOR "m"
#define _JS_LOG_RESET_COLOR   "\033[0m"
```

Only `_JS_LOG_COLOR()` and `_JS_LOG_RESET_COLOR` actually take effect; `_JS_LOG_BOLD` is defined but unused. The color escape is prepended to the whole line, and the reset is appended at the end of the message, before the newline.

> **The correct way to disable colors**: because the code tests `#ifdef HAS__JS_LOG_COLORS` rather than `#if`, changing the macro to `0` **still enables colors**. To disable colors, comment it out or `#undef` it, or modify the source (the documentation convention of this repository is not to modify source code).

---

## 6. Core Interfaces

All declarations are verbatim as follows (`joyinside_log.h`):

```c
int joyinside_log_get_level(void);

void joyinside_log_set_level(int level);

typedef int (*joyinside_log_func_t)(const char *fmt, ...);
void joyinside_log_set_func(joyinside_log_func_t func);

void joyinside_log_printf(int level, const char *fmt, ...);

void joyinside_log_printf_hex(int level, const void *buf, int len);
```

| Function | Return value | Description |
|----------|--------------|-------------|
| `joyinside_log_get_level()` | Current level (int) | Returns `_joyinside_log_level` |
| `joyinside_log_set_level(int level)` | none | Plain assignment with no range check; may be changed at any time at runtime |
| `joyinside_log_set_func(joyinside_log_func_t func)` | none | Replaces the underlying output function, which defaults to `printf`; does not check for `NULL` |
| `joyinside_log_printf(int level, const char *fmt, ...)` | none | The underlying function called by the macros; filters first, then formats and outputs |
| `joyinside_log_printf_hex(int level, const void *buf, int len)` | none | Hex dump that reuses `joyinside_log_printf()` per line |

### 6.1 Setting the Level at Runtime

```c
// Output only INFO and above (INFO/WARNING/ERROR)
joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_INFO);

// Restore output of all logs
joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_VERBOSE);

// Query the current level
int level = joyinside_log_get_level();
```

The persistence approach used in this project (`main/main.c`): at startup an `int` is read from the NVS key `JOYINSIDE_KV_LOG_LEVEL` (string value `"log_l"`, defined in `main/dev_info/dev_info.h`), and `JOYINSIDE_LOG_LEVEL_VERBOSE` is used when no value has been stored; the console command `log_level <0-4>` sets this module, `hal_log_set_level()` and `esp_log_level_set("*", ...)` at the same time, and writes the new level back to NVS.

### 6.2 Custom Output Function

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

The signature must match `int (*)(const char *fmt, ...)`. The custom function does **not** receive a pre-assembled single-line string; it receives the format string `"%s[%s][%s]: %s%s\n"` and 5 arguments (color, level letter, time, message, reset), and must perform `vprintf`/`vsnprintf` itself like `printf`. `func` must not be `NULL`, otherwise the next print dereferences a null pointer.

### 6.3 Hex Dump

```c
uint8_t data[32] = {0};
joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, data, sizeof(data));
```

Each line holds 16 bytes (`BYTES_PER_LINE`), and the in-line format is:

```text
%08x  <16 x "%02x ">|<16 printable ASCII, non-printable as '.'>|
```

Example (each line still carries the level, time and color prefix):

```text
[D][11-23 12:02:34.567]: 00000000  00 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f |................|
[D][11-23 12:02:34.567]: 00000010  10 11 12 13 14 15 16 17 18 19 1a 1b 1c 1d 1e 1f |................|
```

Implementation notes:

- Filtering by `level < _joyinside_log_level` happens first, then `joyinside_log_printf()` is called per line, so every line has its own timestamp prefix.
- For a final line shorter than 16 bytes the hex column is padded with `-- `; however the ASCII view loop always runs 16 times and reads `b[i + j]` directly, so when `len` is not a multiple of 16 it reads past the end of the buffer (up to 15 bytes). Callers should ensure the buffer is at least 15 bytes larger than `len`, or pass data aligned to 16 bytes.
- `isprint()` shows `.` for non-printable bytes; when `len <= 0` nothing is output.

---

## 7. Relationship with ESP_LOG

| Dimension | `joyinside_log` | ESP-IDF `ESP_LOGx` |
|-----------|-----------------|--------------------|
| Implementation | Direct `printf` + custom function | `esp_log` component |
| Level configuration | `joyinside_log_set_level()` / internal static variable | `esp_log_level_set()`, `CONFIG_LOG_DEFAULT_LEVEL` |
| Compile-time stripping | None; code for all levels is compiled | Limited by `CONFIG_LOG_MAXIMUM_LEVEL` |
| Tag (TAG) | None | Yes; levels are set per TAG |
| Colors | Fixed on in the source (`HAS__JS_LOG_COLORS`) | Controlled by `CONFIG_LOG_COLORS` |
| Output format | `[V/D/I/W/E][MM-DD HH:MM:SS.mmm]: msg` | `I (1234) TAG: msg`, etc. |

Conclusions:

1. The two are **two independent systems**; setting one does not automatically affect the other. The `CONFIG_LOG_DEFAULT_LEVEL=3`, `CONFIG_LOG_MAXIMUM_LEVEL=3`, `CONFIG_LOG_COLORS` not enabled and other settings in `sdkconfig.defaults` apply only to `ESP_LOGx` and do not change this module's default VERBOSE level or forced colors.
2. In this project, `all_log_set()` in `main/main.c` sends the same level to `joyinside_log_set_level()`, `hal_log_set_level()` and `esp_log_level_set("*", ...)` at the same time, so that the filter levels of the two logging systems stay consistent; this is an application-level convention, not built-in component behavior.
3. The output destination of this module follows `printf` (usually via VFS to the UART console). If `stdout` is redirected, the log destination changes accordingly; when a fixed destination is required, use `joyinside_log_set_func()`.

---

## 8. Kconfig Options

`components/joyinside_log/` has **no** `Kconfig` or `Kconfig.projbuild`, so there is **no component-level Kconfig switch**. `TD_ENABLE_DEBUG_LOG` in `main/Kconfig.projbuild` only controls compilation of the latency probe (`main/lat_probe.c`) and does not change this module's behavior. All configurable items are source constants:

| Constant | Location | Current value | Purpose |
|----------|----------|---------------|---------|
| `HAS__JS_LOG_COLORS` | `joyinside_log.c` | `1` | Whether the color branch is compiled (`#ifdef` test; setting it to 0 has no effect) |
| `BYTES_PER_LINE` | `joyinside_log.c` | `16` | Bytes per line of the hex dump |
| `LOG_BUF_SIZE` | `joyinside_log.c` | `256` | Size of the formatting buffer for a single message |

Log-related `sdkconfig.defaults` settings (they affect only the ESP-IDF `esp_log`):

| Setting | Value | Impact |
|---------|-------|--------|
| `CONFIG_LOG_DEFAULT_LEVEL` | `3` (INFO) | Default level of `ESP_LOGx` |
| `CONFIG_LOG_MAXIMUM_LEVEL` | `3` | Highest level retained at compile time |
| `CONFIG_LOG_COLORS` | Not enabled | `ESP_LOGx` output has no ANSI colors |
| `CONFIG_LOG_VERSION` | `1` | Uses the log v1 implementation |

---

## 9. Typical Usage Scenarios

### 9.1 Temporarily Adjusting the Level While Debugging

```c
// Output all logs during development
joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_VERBOSE);

// Keep only warnings and errors in releases to reduce UART overhead
joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_WARNING);
```

### 9.2 Printing Protocol Packets

```c
// Dump received audio/UART data as hex
joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, audio_buf, audio_len);
```

In this project, `main/uart_protocol/uart_handler.c` (UART frames) and `components/nimble_app/gatt_tls/` (GATT/TLS traffic) both use this interface to dump raw bytes at DEBUG level.

### 9.3 Redirecting to a Custom Backend

```c
static FILE *g_log_fp;   // file handle opened by the application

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

## 10. Notes

1. **Filtering is not zero-cost**: `joyinside_log_printf_hex()` returns immediately after filtering at entry and no longer reads the buffer; but `joyinside_log_printf()` still has to evaluate its arguments and pay for one function call before discarding the message. On hot paths, check first with `if (joyinside_log_get_level() <= JOYINSIDE_LOG_LEVEL_DEBUG)` and only then decide whether to build the arguments.
2. **Buffer limit**: a single message is at most 255 bytes; longer content is truncated. A single line of hex dump output is about 76 bytes and is not subject to this limit.
3. **Thread safety**: the module has no lock of its own; the level and the output function are plain static variables. Each log line calls the underlying output function only once, but multi-line logs can still interleave under concurrency. Changing the level/output function at runtime concurrently with printing is a data race, so these should be configured during initialization.
4. **Timestamp**: depends on `joyinside_date_ms_str()` from `joyinside_time`; when the system time is not synchronized it shows the 1970 time.
5. **Colors**: ANSI escapes are also written to terminals that do not support colors, such as log files or Web serial ports; disable them as described in Section 5.
6. **Circular component dependency**: `REQUIRES joyinside_util` in `joyinside_log` and `REQUIRES joyinside_log` in `joyinside_util` point at each other. Keep this in mind when adjusting component dependencies or building the component on its own.
7. **Out-of-bounds read in the hex dump**: when the final line is shorter than 16 bytes, up to 15 bytes beyond `len` are read; this is an implemented latent defect (see 6.3), and callers must guarantee buffer headroom.

---

## Related documents

- [Components module API](components.md)
- [API reference](api-reference.md)
- [Utility library](util.md)
- [Quick start](quick-start.md)
- [JoyInside project overview](about-joyinside.md)

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
