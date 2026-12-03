# JOYTOOL Qt6 开发环境（Gate 0 实测）

## 一、结论
- 工具链全部来自 MSYS2 的 `C:\msys64\ucrt64`，没有另装 Qt 官方安装包：
  Qt 6.12.1、GCC 16.2.0、CMake 4.5.1、Ninja 1.13.2、ccache 4.14.3。
- 构建：`scripts/build.ps1`；运行：`scripts/run.ps1`。
- 系统 PATH 与用户环境变量一处未改，ESP-IDF 的 `idf.py build` 实测仍通过，证据见 `docs/gate0-report.md`。

## 二、和交接文档的两处偏离（需要知会）
1. **Qt 用 6.12.1，不是 6.8 LTS。** MSYS2 是滚动仓库，当前镜像里 mingw64/ucrt64 都只有 6.12.1，没有 6.8。
   要严格锁 6.8 得用 `aqtinstall` 另装 Qt + MinGW 13.1，代价是多一套工具链；届时只换 `PATH` 里的 Qt 目录和
   `CMAKE_PREFIX_PATH`，CMakeLists 与源码不用改。
2. **用 ucrt64 环境，不是文档里写的 mingw64。** 当前镜像的 mingw64 仓库只剩 `qt6-base`/`qt6-declarative`，
   没有 `qt6-serialport`（`pacman -Ss qt6-serialport` 无 mingw64 结果）；ucrt64 齐全。
   两个环境的库 ABI 不通用，编译器和 Qt 必须取自同一个环境，混用会链接失败。

## 三、装了什么
```
pacman -S --needed mingw-w64-ucrt-x86_64-qt6-base mingw-w64-ucrt-x86_64-qt6-serialport \
                  mingw-w64-ucrt-x86_64-qt6-websockets \
                  mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja \
                  mingw-w64-ucrt-x86_64-ccache
```
升级到当前镜像另跑过一次 `pacman -Syu`（只动 `C:\msys64` 内的包）。

**qt6-websockets 是 Gate 2 补装的**：Qt6 的 Network 模块本身不含 WebSocket，交接文档 §1.5 的发布模块清单里也没列它。
云端 JOYINSIDE 连接必须走 WSS，与其手写 RFC6455 和 TLS 帧处理，改用官方模块：`Qt6WebSockets.dll` 259888 字节，
仍是 LGPL 动态链接，`windeployqt` 会一起带上（发布体积影响约 0.25MB，30–40MB 目标不受影响）。
装完 `C:\msys64\ucrt64\lib\cmake\Qt6WebSockets` 存在，`find_package(Qt6 ... WebSockets)` 可用。

## 四、为什么不会影响 ESP32 编译
1. 安装只落在 `C:\msys64`，不碰 `C:\Espressif`、`D:\.espressif`。
2. 没改系统/用户 PATH：`build.ps1` 只在自身 pwsh 进程内前置 `C:\msys64\ucrt64\bin`，进程退出即失效。
3. ESP-IDF 的 profile 用固定 `SYSTEM_PATH` 加自带工具，实测加载后 `cmake` 仍解析到
   `C:\Espressif\tools\tools\cmake\3.30.2\bin\cmake.exe`、`ninja` 解析到 `C:\Espressif\tools\tools\ninja\1.12.1\ninja.exe`。
4. Qt 构建目录固定在 `tools/joytool_qt/build`；交接文档里 `cmake -B build` 会写进仓库根的 `build/`，
   那是 ESP-IDF 的构建目录，会互相踩，已改到项目内。
5. 实测：环境装完后在仓库根跑 `idf.py build`，输出 `Project build complete.`。

## 五、日常命令
```powershell
# 构建（Release，带 ccache）
& D:\Work\joyinside-esp32s3-tk\tools\joytool_qt\scripts\build.ps1

# 直接运行
& D:\Work\joyinside-esp32s3-tk\tools\joytool_qt\scripts\run.ps1

# 自动验收：截图 + 自检报告（Qt 版本、窗口尺寸、串口枚举）
& ...\scripts\run.ps1 -Screenshot D:\tmp\shell.png -SelfCheck D:\tmp\selfcheck.txt
```

## 六、已知坑
- `.ps1` 必须存成 UTF-8 with BOM。Windows PowerShell 5.1 读无 BOM 的 UTF-8 会按 ANSI 解，中文注释能把语句解析坏
  （本次首次运行报 `Test-Path` 收到 null）。
- 本机系统缩放 150%：Qt6 自动按设备像素比放大，`window=1180x740` 截出来的图是 1770x1110。验收看逻辑尺寸，不看像素。
- 运行时需要 Qt DLL，`run.ps1` 已把 `ucrt64\bin` 前置进子进程 PATH，别直接双击 `build\joytool_qt.exe`。
