# About JoyInside
> English | [简体中文](../about-joyinside.md)

## Overview

JoyInside is a smart IoT device firmware project based on the ESP32-S3, focused on building smart hardware products with AI voice interaction capabilities. The project is developed on the ESP-IDF framework and integrates voice wake-up, cloud AI dialogue, audio playback, device management, and many other capabilities. It supports multi-vendor customized configurations and provides a complete embedded solution for scenarios such as smart home and smart toys.

The current firmware version is **v1.7.19** (`FIRM_VERSION` in [`main/version.h`](../../main/version.h)); the hardware identifiers are `HW_OEM "JD"` and `HW_VERSION "V1"`.

### What you can build

With JoyInside you can:

- Develop smart devices with voice interaction capabilities, supporting `voice wake-up` (Wake-up), `ASR` (speech recognition), and `TTS` (speech synthesis)
- Integrate cloud AI large models for natural-language dialogue, supporting `full-duplex` (Full-Duplex) and `persistent dialogue` (Persistent Dialogue) modes
- Build smart devices with dual-mode `Wi-Fi` / `BLE` connectivity for remote control and OTA upgrades
- Develop customized firmware compatible with multiple vendors (Haotaitai, Meiling, Tongshijie, Xiangshan, Huida, Zhihuashi, Ailishite, DOCOX, and others — 16 configuration sets)
- Work with the host MCU over the `UART` protocol, and deliver firmware to the MCU over UART (XModem OTA)
- Manage voice resources, wake word models, and MCU firmware with the `SPIFFS` file system, benefiting from the ESP32-S3's 16MB Flash and Octal PSRAM

> For the complete vendor list refer to `configs/` and [`main/Kconfig.projbuild`](../../main/Kconfig.projbuild); the comparison of diff items is in [Multi-vendor customization](vendor-customization.md).

---

## JoyInside SDK framework

JoyInside uses a layered, modular architecture with five levels. The table below shows the actual directories and key modules of each layer:

| Layer | Main directories / components | Key modules |
|------|-----------------|----------|
| 1. Hardware Layer (hardware abstraction layer) | `main/hardware/`, `components/esp_lcd_nv3022b/`, `components/battery/` | `board.c`, `botton.c`, `lcd_nv3002b.c`, ES8311/ES7210 |
| 2. System Service Layer | `components/`, `main/scheduler/`, `main/dev_info/`, `main/ota/` | `wifi_manager`, `nimble_app`, `joyinside_util`, `joyinside_log`, `esp_cron` |
| 3. Protocol & Communication Layer | `main/uart_protocol/`, `main/xiot_cloud/`, `main/joyinside/`, `components/xcp_client/`, `components/xmodem/` | `protocol`, `spec_protocol`, `xmodem_ota`, `cloud`, `joyinside` (WSS) |
| 4. Audio & AI Pipeline Layer | `main/audio/`, `main/joyinside/`, `main/prox_wakeup/` | `audio.c`, `audio_message`, `joyinside_book`, `prox_wakeup_udp`, `mp3_stream` |
| 5. Application Layer | `main/`, `configs/`, root-directory scripts | `main.c`, `state.h`, `joyinside_global.c`, `build_all.sh`, `merge_all.sh` |

### 1. Hardware Layer

- **Positioning**: the lowest layer of the architecture, responsible for basic adaptation of the hardware platform and providing cross-hardware driver support to the upper layers.
- **Main contents**:
  - **Board interface**: [`main/hardware/board.c`](../../main/hardware/board.c) / [`board.h`](../../main/hardware/board.h) unify board-level initialization and provide input/output enable, gain, volume, and volume curve interfaces
  - **Audio hardware**: ES8311 DAC (I2S STD output) + ES7210 ADC (I2S TDM 4-channel input), controlled through `espressif/esp_codec_dev`
  - **Button and display**: `botton.c` (GPIO14, compiled only with `CONFIG_VENDOR_DEMO`), `lcd_nv3002b.c` (NV3002B/NV3022B, compiled only with `CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE=y`); see [`components/esp_lcd_nv3022b`](../../components/esp_lcd_nv3022b) for the LCD driver
  - **SPI Flash / PSRAM**: 16MB Flash, Octal PSRAM (80MHz); system memory is preferably allocated from PSRAM
  - **Power management**: [`components/battery`](../../components/battery) provides `battery_init()` / `battery_finish()` and voltage reading; battery percentage and charge-state detection are masked by `#if 0`; the business side does not call it, so it is currently not enabled

### 2. System Service Layer

- **Positioning**: sits above the hardware layer and provides system-level infrastructure services and common capabilities.
- **Main contents**:
  - **Wi-Fi management**: [`components/wifi_manager`](../../components/wifi_manager), responsible for connecting, disconnecting, scanning, and reconnecting
  - **BLE service**: [`components/nimble_app`](../../components/nimble_app), based on the NimBLE stack, including GATT TLS encrypted provisioning
  - **NTP time synchronization**: [`main/ntp.c`](../../main/ntp.c), synchronizes time once the network is ready (the business side requires the timestamp to be later than 2025-06-18)
  - **Scheduled dispatching**: [`main/scheduler`](../../main/scheduler) (device timer `device_timer` and `timer_scheduler` countdown); cron-expression scheduling is implemented by [`components/esp_cron`](../../components/esp_cron) + [`main/cron_alarm.c`](../../main/cron_alarm.c)
  - **Task monitoring**: [`main/task_monitor.c`](../../main/task_monitor.c), statistics of task stack high-water mark, priority, and running core
  - **Logging system**: [`components/joyinside_log`](../../components/joyinside_log), leveled logging, hex dump, and custom output
  - **Utility library**: [`components/joyinside_util`](../../components/joyinside_util), providing KV storage, an event bus, software timers, and mutexes; `sr_ringbuf` provides the speech recognition ring buffer
  - **Base libraries**: `cJSON` (JSON parsing), `uthash` (hash table)
  - **Firmware upgrade**: [`main/ota`](../../main/ota) provides the module's own A/B partition OTA (download, verify, switch partition)

### 3. Protocol & Communication Layer

- **Positioning**: responsible for implementing the communication protocols between the device and external systems; it is the bridge connecting the "device" and the "cloud".
- **Main contents**:
  - **UART protocol**: [`main/uart_protocol`](../../main/uart_protocol), implements UART communication with the MCU, supporting:
    - Standard protocol frames (`protocol.c`)
    - Property model control protocol (`spec_protocol.c`)
    - XModem OTA upgrade protocol (`xmodem_ota.c` + [`components/xmodem`](../../components/xmodem))
    - Factory test protocol (`Factory/uart_factory.c`)
  - **XCP client**: [`components/xcp_client`](../../components/xcp_client), the long-connection access protocol for IoT devices (including property model read/write and the OTA command channel)
  - **Cloud connection**:
    - [`main/xiot_cloud`](../../main/xiot_cloud): XIoT property model cloud, including device registration, property reporting, config/certificate requests (`public_config.c`), resource download, and OTA messages
    - [`main/joyinside`](../../main/joyinside): JoyInside AI cloud, WebSocket/WSS real-time communication, JWT authentication, HMAC signing, and audio message encoding/decoding

### 4. Audio & AI Pipeline Layer

- **Positioning**: the core business layer, responsible for the complete chain of audio capture, processing, encoding/decoding, and AI interaction.
- **Main contents**:
  - **Audio capture and playback**: [`main/audio/audio.c`](../../main/audio/audio.c), manages microphone capture, AFE processing, playback, and volume; `udp_sender.c` provides a debug sending interface that mirrors uplink audio to a specified IP:Port (not initialized by default; call `udp_sender_open()` / `udp_sender_open_to()` yourself)
  - **Voice wake-up**: the AFE front end is provided by `jason-mao/av_processor` (`AFE_MODE_HIGH_PERF`, `AFE_TYPE_FD`, with AEC, NS, and `AI_MODE_WAKEUP` enabled; VAD is enabled only when `CONFIG_TD_ENABLE_DEBUG_LOG=y`), and the wake word model is selected by `CONFIG_SR_WN_*` and packed into the `model` partition together with `espressif__esp-sr`
  - **Proximity wake-up**: [`main/prox_wakeup`](../../main/prox_wakeup), multi-device UDP multicast (`239.0.0.100:10086`, 300ms arbitration window) + RMS energy threshold (`rms_config`) decides which device responds; the `prox_wakeup/ble` variant is currently not in the build
  - **AI cloud interaction**: connects to the AI cloud over WebSocket for real-time voice dialogue (full-duplex), TTS, ASR, and audiobook playback (`joyinside_book.c`)
  - **Local audio**: [`main/mp3_stream.c`](../../main/mp3_stream.c) provides MP3 streaming playback; `main/opus_encodec_decodec.c` keeps the OPUS codec implementation but is currently **not in the build** (commented out in [`main/CMakeLists.txt`](../../main/CMakeLists.txt)); actual audio processing is handled by the AV Processor/GMF components
  - **Debug bypass**: [`main/recorder`](../../main/recorder) provides dual-channel UDP recording (raw MIC + post-AFE), currently not in the build; [`main/lat_probe.c`](../../main/lat_probe.c) enables the end-to-end latency probe when `CONFIG_TD_ENABLE_DEBUG_LOG=y`

### 5. Application Layer

- **Positioning**: the topmost layer of the architecture, integrating all lower-layer capabilities for specific business scenarios.
- **Main contents**:
  - **Event-driven main loop**: `app_main()` in [`main/main.c`](../../main/main.c) performs initialization, registers events, and runs `joyinside_event_run()`; event IDs are defined in [`main/state.h`](../../main/state.h)
  - **Global state**: [`main/joyinside_global.c`](../../main/joyinside_global.c) maintains the dialogue state, full-duplex, continuous dialogue timeout, volume, and the various enable switches
  - **Typical scenarios**:
    - **Smart home**: voice control, remote management, scene linkage
    - **AI companion**: full-duplex voice dialogue, audio content playback, intelligent Q&A
    - **Children's toys**: voice interaction, story playback, scheduled reminders
    - **Multi-vendor customization**: multi-brand differentiated configuration through the `configs/` directory
  - **Build and release**: [`build_all.sh`](../../build_all.sh) builds all vendor configurations in batch, and [`merge_all.sh`](../../merge_all.sh) generates the 16MB merged firmware

> **Core advantage of the layered design**: the bottom layer adapts flexibly to hardware, the capabilities of the middle layers are reusable, and upper-layer applications can be developed quickly on top of standardized services, realizing "develop once, deploy everywhere" and accelerating the delivery of IoT and AI applications.

---

## Supported platforms

| Platform | Runs on the device | As a development host |
|---------|-----------|-------------|
| ESP32-S3 | ✅ Supported (the only target chip) | — |
| ESP32 / ESP32-S2 / ESP32-C3, etc. | ➖ Not supported (the partition table, audio hardware, and `sdkconfig.defaults` are all adapted for the S3) | — |
| Linux | ➖ Not supported | ✅ Supported (build, flash, monitor) |
| macOS | ➖ Not supported | ✅ Supported (build, flash, monitor) |
| Windows | ➖ Not supported | ✅ Supported (build, flash, monitor; `build_all.sh` requires Git Bash or WSL) |

- ✅: supported
- ➖: not supported

Host-side environment setup, port identification, and platform differences are detailed in [Quick start](quick-start.md).

---

## Project structure

```text
joyinside-esp32s3/
├── main/                    # Application layer
│   ├── main.c               # Entry: initialization, event registration, console commands
│   ├── state.h              # Event ID enumeration
│   ├── joyinside_global.c   # Global state
│   ├── cron_alarm.c         # Alarm clock (esp_cron)
│   ├── task_monitor.c       # Task statistics
│   ├── lat_probe.c          # End-to-end latency probe
│   ├── mp3_stream.c         # MP3 streaming playback
│   ├── ntp.c                # NTP time synchronization
│   ├── audio/               # Audio capture/playback, UDP audio sending
│   ├── joyinside/           # JoyInside AI cloud (WSS/JWT/HMAC, audiobooks)
│   ├── xiot_cloud/          # XIoT property model cloud, config/certificate, resource download, OTA messages
│   ├── uart_protocol/       # UART protocol (protocol frames/property model/factory test/XModem OTA)
│   ├── prox_wakeup/         # Proximity wake-up (UDP arbitration + RMS threshold)
│   ├── scheduler/           # Device timers and countdown
│   ├── recorder/            # UDP dual-channel recording bypass (not in the build)
│   ├── dev_info/            # Device info KV read/write
│   ├── ota/                 # Module's own A/B partition OTA
│   └── hardware/            # Board-level abstraction (audio codec/button/LCD)
├── components/              # Reusable components (12)
│   ├── battery/             # Battery monitoring (not enabled by the business side)
│   ├── cJSON/               # JSON parsing
│   ├── esp_cron/            # Cron expression scheduling
│   ├── esp_lcd_nv3022b/     # NV3022B LCD driver
│   ├── joyinside_log/       # Logging system
│   ├── joyinside_util/      # KV, event bus, timers, mutexes
│   ├── nimble_app/          # BLE (NimBLE, GATT TLS)
│   ├── sr_ringbuf/          # Speech recognition ring buffer
│   ├── uthash/              # Hash table
│   ├── wifi_manager/        # Wi-Fi management
│   ├── xcp_client/          # IoT long-connection protocol (XCP)
│   └── xmodem/              # XModem file transfer
├── configs/                 # Vendor override configurations (sdkconfig.vendor.*, 16 sets)
├── voice/                   # Voice resources (split by vendor)
├── managed_components/      # IDF component manager dependencies (only 2 committed with the repo)
├── third_party/images/      # Demo board LCD image resources
├── tools/recorder_tool/     # PC-side recording analysis tool
├── docs/                    # Documentation
├── partitions.csv           # Partition table (16MB Flash)
├── sdkconfig.defaults       # Common default configuration
├── sdkconfig.vendor         # Current vendor override configuration (replaced before building)
├── build_all.sh             # Build in batch and package
├── merge_all.sh             # Generate the 16MB merged firmware
└── CMakeLists.txt           # Top-level build configuration
```

---

## Key features

### 1. Multi-vendor customization support

`sdkconfig` is generated by merging the root `sdkconfig.defaults` with `configs/sdkconfig.vendor.*`, so customized firmware can be built for different vendors. The repository currently provides **16 sets** of override configurations, for example:

- Haotaitai (`haotaitai`), Meiling (`meiling`), Tongshijie (`tongshijie`), Xiangshan (`xiangshan`)
- Ailishite (`ailishite`), Huida toilet/showerhead (`huida.toilet` / `huida.showerhead`), Zhihuashi (`zhihuashi`)
- Huipu desk lamp (`huipu.desklamp`), Leshi floor lamp (`leshi.floorlamp`), Mulinsen track socket (`mulinsen.tracksocket`)
- DOCOX makeup mirror (`docox.mirror`), Lufu mattress (`lufu.mattress`), Tiankang mattress (`tiankang.mattress`)
- Default configuration (`default`) and Demo board (`demo`)

Each vendor can independently configure the wake word, voice resource directory (`CONFIG_VOICE_PATH`), UART baud rate, and feature switches; for the comparison of diff items and the steps to add a vendor, see [Multi-vendor customization](vendor-customization.md).

### 2. Dual-mode network connectivity

- **Wi-Fi**: supports 2.4GHz 802.11b/g/n; `wifi_manager` manages connection, scanning, and reconnection uniformly
- **BLE**: based on the NimBLE stack, supports GATT TLS encrypted provisioning and device discovery

### 3. AI voice interaction

- **Full-duplex dialogue**: uplink audio and downlink playback at the same time, for a natural and fluent dialogue experience
- **Continuous dialogue**: configurable continuous dialogue timeout (15 seconds by default, 2 minutes for the Xiangshan configuration), with no need to wake the device repeatedly
- **Voice wake-up**: local offline wake word detection (ESP-SR); the wake word is selected automatically with the vendor configuration
- **Proximity wake-up**: in multi-device scenarios, UDP arbitration + RMS threshold ensure that only the most suitable device responds
- **Cloud ASR/TTS**: integrates cloud speech recognition and speech synthesis services
- **Audiobook playback**: supports online streaming of audio content (`joyinside_book`)

### 4. Audio processing capabilities

- **AFE front end**: AFE based on AV Processor (high-performance, full-duplex type), with AEC, NS, and wake detection enabled; VAD is controlled by `CONFIG_TD_ENABLE_DEBUG_LOG`
- **I2S audio interface**: ES8311 DAC output (STD mode) + ES7210 ADC input (TDM 4 channels)
- **Playback pipeline**: the AV Processor playback pipeline supports WAV prompt tones, PCM, MP3 streaming, and variable-speed playback
- **End-to-end latency probe**: when `CONFIG_TD_ENABLE_DEBUG_LOG=y`, measures the wake→ASR→first TTS frame latency

### 5. Device management and OTA

- **XCP protocol**: the long-connection access protocol for IoT devices
- **Module OTA**: [`main/ota`](../../main/ota) downloads firmware over HTTP, writes it to the A/B partitions, and switches the boot partition, with rollback support
- **XModem OTA**: transparently delivers firmware upgrades to the MCU over UART
- **Partition management**: `ota_0` / `ota_1` dual-partition design, with `otadata` recording the boot partition

### 6. Storage and file system

| Partition | Type | Offset | Size | Usage |
|------|------|------|------|------|
| nvs | data/nvs | 0x9000 | 80K | Non-volatile storage (device info, Wi-Fi credentials, volume, etc.) |
| otadata | data/ota | 0x1d000 | 8K | OTA boot partition record |
| phy_init | data/phy | 0x1f000 | 4K | RF calibration data |
| ota_0 | app/ota_0 | 0x20000 | 4M | Main firmware partition |
| ota_1 | app/ota_1 | 0x420000 | 4M | Backup firmware partition |
| voice | data/spiffs | 0x820000 | 3M | Voice resources (mount point `/v`) |
| model | data/spiffs | 0xB20000 | 3M | Wake word model `srmodels.bin` |
| mcu | data/spiffs | 0xE20000 | 1M | MCU firmware (mount point `/mcu`) |

The partition definitions are in [`partitions.csv`](../../partitions.csv); the partition table ends at `0xF20000` (within the 16MB Flash).

### 7. Debugging and operations capabilities

- **Interactive console**: `joyinside>` REPL (UART0), providing commands such as `version`, `ps`, `log_level`, `vol`, `wifi`, `tts`, `pid`/`setpid`, file download, and reboot/factory reset; see [Quick start · Console commands](quick-start.md#console-commands)
- **Task and memory monitoring**: the `ps` command and an independent `sys_mon` task periodically print heap memory and socket information
- **Recording analysis**: the PC-side [`tools/recorder_tool`](../../tools/recorder_tool) is protocol-aligned with the firmware [`main/recorder/udp_recorder.c`](../../main/recorder/udp_recorder.c) (heartbeat UDP 3333, audio UDP 3334); this firmware source file is currently not in the build, so add it manually to [`main/CMakeLists.txt`](../../main/CMakeLists.txt) and call `udp_recorder_init()` in `app_main()` when needed

---

## Version history

Current version: **v1.7.19** ([`main/version.h`](../../main/version.h)).

Main version milestones (all taken from [`change.md`](../../change.md) and the version definitions in the repository; versions not recorded in the repository are not listed):

| Version | Main updates |
|------|----------|
| v1.7.19 | Current version (`FIRM_VERSION "1.7.19"`) |
| v1.5.10 | Fixed property model double type handling; added Haotaitai voice; removed `CALL_INTENT_END_EVENT` |
| v1.5.8 | Added NS for Meiling; Xiangshan dialogue timeout changed to 2 minutes; support for 9600 baud |
| v1.5.6 | Fixed a JSON memory free error |
| v1.5.3 | Variable-speed audio playback under weak networks; fixed several factory test issues |
| v1.5.2 | Dialogue start/stop notification to the MCU; fixed Wi-Fi factory test scanning and the ASR UART command |
| v1.5.0 | Reworked the WSS connection; added a UART text-to-speech interface |
| v1.4.8 | Build scripts support `configs/*`; Demo board button and LCD; variable-speed audio playback |
| v1.4.1 | SPI frequency changed to 80MHz (120MHz caused reboots under temperature changes); the default configuration became the `sdkconfig` baseline |
| v1.4.0 | Removed the submodule and vendored the `xcp_client` source; property model default version set to 1 |
| v1.3.0 | Introduced the AV Processor playback pipeline; added the MCU OTA completion event and full property model reporting |
| v1.2.4 | Added audio TTS and mute UART commands, the reset notification command, and the volume curve |
| v1.2.1 | Fully switched to PSRAM; replaced the old WebSocket client with `esp_websocket_client`; moved AFE data to SPI Flash |
| v1.1.0 | New I2S driver; SR/VOIP dual-pipeline audio processing; updated `xcp_client` |
| v1.0.11 | Added the Tongshijie configuration; upgraded ESP-SR; added the ASR prompt tone |
| v1.0.7 | Added XModem OTA and factory test UART commands |
| v1.0.4 | First version: ESP-SR, Wi-Fi, BLE, XCP, AI cloud WebSocket client, util/OTA/player |

> The records in `change.md` end at 1.5.10; the repository does not provide change notes for 1.5.11–1.7.18, so they are not speculated here. Refer to [`change.md`](../../change.md) for the complete changelog.

---

## License and compliance

- **License**: this project is released under **GPL-2.0-only**; the copyright holder is `JD.com, Inc.`; see [`LICENSE`](../../LICENSE) for the full text.
- **Third-party components**: copyright and license notices for third-party code distributed with the repository, such as `cJSON` (MIT) and `uthash` (BSD), are summarized in [`NOTICE`](../../NOTICE); for the complete list and license matrix see [Third-party components list](third-party.md).
- **Compliance obligations**: when redistributing (including shipping flashed firmware), you must include the license and copyright notices and provide a way to obtain the corresponding source code; see [Open-source compliance](compliance.md) for the release checklist and SBOM details.
- **Source and modifications**: distribution after modification requires publishing the corresponding source under GPL-2.0-only; please keep the SPDX identifier at the top of source files.

---

## Related links

- ESP-IDF documentation: https://docs.espressif.com/projects/esp-idf/
- ESP-IDF v5.5 ESP32-S3 getting started: https://docs.espressif.com/projects/esp-idf/zh_CN/release-v5.5/esp32s3/get-started/index.html
- ESP-SR (speech recognition framework): https://github.com/espressif/esp-sr
- ESP-IDF Component Registry: https://components.espressif.com/
- GNU GPL-2.0 license full text: https://www.gnu.org/licenses/old-licenses/gpl-2.0.html
- Project repository: https://github.com/jd-opensource/jd-aiot-module

---

## Quick start

Three steps are enough for the first build (for complete environment setup and troubleshooting see [Quick start](quick-start.md)):

```bash
# 1. Activate the ESP-IDF v5.5.x environment
source $IDF_PATH/export.sh

# 2. Apply the vendor override configuration (the default configuration here; overwrites sdkconfig.vendor in the project root)
cp configs/sdkconfig.vendor.default sdkconfig.vendor
rm -f sdkconfig sdkconfig.old

# 3. Build, flash, monitor
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor    # Windows: -p COM10; exit monitor: Ctrl+]
```

For batch packaging use [`build_all.sh`](../../build_all.sh), which builds each configuration in turn and generates `images/{version}/{vendor}/` and `jd-iot-s3_{version}_{vendor}.zip`.

---

## Related documents

- [Quick start](quick-start.md) — environment requirements, hardware pins, build and flashing, and console commands
- [Boot and provisioning flow](boot-and-provisioning.md) — the complete flow from power-on to cloud readiness
- [API Reference](api-reference.md) — quick lookup of all public interfaces in the project
- [Cloud connection module guide](Joyinside.md) — AI cloud connection, authentication, and audio messages
- [UART protocol specification](uart-protocol.md) — communication protocol with the MCU
- [Multi-vendor customization](vendor-customization.md) — vendor differences and steps for adding a vendor
- [Build and release](build-and-release.md) — version number management, merged firmware, and production-line flashing
- [Open-source compliance](compliance.md) — license obligations, SBOM, and release checklist
- [Third-party components list](third-party.md) — components and license matrix
- [Version changelog](../../change.md) — historical Chinese update records

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
