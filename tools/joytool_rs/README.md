# JOYTOOL · 设备调试中心（Rust 原生版）

Rust + Win32 原生 GUI，不使用 Python、PyInstaller、GPU 渲染或临时解包目录。整体布局与 Python 版一致：左侧导航、串口助手/JOYINSIDE 两顶层页、五个串口子页和底部状态栏。

## 一键编译并启动

双击 `build_and_run.bat`，或在 `tools/joytool_rs` 执行：

```bat
build_and_run.bat
```

脚本使用 release 构建并启动 `target\release\JOYTOOL.exe`。开发调试使用 `cargo run`，只有 release 明确关闭控制台窗口。

## 一键打包

双击 `tools/joytool/build_exe.bat`。外层 `merge_all.sh` 也继续调用同一入口，产物仍为：

```text
tools/joytool/dist/JOYTOOL.exe
```

单文件 EXE 可直接复制到其他 Windows x64 电脑。首次运行会在 EXE 旁创建 `commands.json`；主题、凭据、产测配置、日志和录音均使用 EXE 旁的数据目录；流式 TTS 和有声书等临时播放文件单独清理。测试可通过 `JOYTOOL_HOME` 使用独立目录。

多实例共用数据目录时，云页凭据写完后才替换原文件；保存被拒不丢输入，可解除文件占用后重试。显式保存仍是整份配置，不会合并另一个窗口尚未保存的编辑。

## 功能范围

- 串口监视：自动识别 VID 303A、自动重连、两类复位时序、混流 AT 拆帧、滚动日志、等级过滤、搜索/仅匹配、暂停、选择复制、日志多选加载。
- 发送：自由 HEX/文本、CRLF、64 条默认命令、右侧命令表、循环发送、sscom ini 导入、回包名称与 fmt 解码。
- ESP-IDF：编译、烧录、编译+烧录，烧录前释放串口，结束后自动恢复。
- 产测：版本、进入产测、WiFi 下发、连接轮询、回环人工判断、恢复出厂，全部支持取消。
- 音频：音量、MIC/AEC、灵敏度、曲线、局域网录音、裸四声道 PCM→双声道 WAV、指标、HTTP WAV 播放。
- MCU：第二路串口 XMODEM-CRC/1K、握手、断点续传、六种异常模拟、部分固件保留。
- US673：ESP32 透传 CIAS OTA、逐帧 ACK、重试、取消与退出桥接。
- JOYINSIDE：凭据、getToken/register/WSS、文字对话、打断、TTS 单条/批量/试听、有声书、双日志。

## 内存与性能

- 原生 Win32 控件，不加载 GPU 渲染器、Python 运行时或嵌入式浏览器。
- 串口只有一个 worker 写 `write_all`；日志文件单写者；AT/CIAS 订阅有界且独立。
- UI 事件队列上限 16384，日志视图容量默认 100000 行，可在 `settings.json` 调整 `log_capacity`（1000..1000000）。
- 界面队列满时计数未显示的行，不影响串口写文件。若文件被锁或磁盘写入失败，界面仍接收原文，恢复写入或停止时提示缺行数；不占内存缓存待补写的行。状态栏显示队列、淘汰、工作集、私有内存和日志估算。
- 每条 TTS 合成超过 64 KiB 时转到临时文件；保存或取消后释放，不把最后一条长音频保留在内存。云页音色、音调、情绪和采样率既能选预设，也能手动输入。
- PCM 队列上限 512；WS 接收与 WAV 写盘分离，避免网络接收反压。
- 原生公共控件 v6 清单与应用图标内嵌，无额外 DLL 依赖（系统组件除外）。

## 验证

```bat
cargo check
cargo test --no-fail-fast
cargo build --release
```

主程序的 `cargo test` 不包含三个本地库的独立测试；要跑完整回归，在本目录再执行：

```bat
cargo test --locked --manifest-path crates/jproto/Cargo.toml
cargo test --locked --manifest-path crates/jaudio/Cargo.toml
cargo test --locked --manifest-path crates/jcloud/Cargo.toml
```

开发机可另运行 `python -B -X utf8 tests/windows_smoke.py --lines 120000`，使用测试自己的数据目录验证真实窗口、命令表和日志回放。默认不打开串口，也不连云；仅显式加 `--com44` 时进行一次无复位的 0103 版本查询。使用者运行 EXE 不需要 Python。

开发机还可运行 `python -B -X utf8 tests/build_recovery.py`。该用例使用本机 Rust 工具链创建只返回测试结果的子进程，并打开隔离的 GUI 检查失败回滚；不调用真实 ESP-IDF 或任何真实串口。

实际跑过的项目、数据及未确认项见 [本轮验收记录](spec/acceptance.md)。
