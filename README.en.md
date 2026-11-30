# JoyInside ESP32-S3

[![MCU](https://img.shields.io/badge/MCU-ESP32--S3-red)](https://www.espressif.com/en/products/socs/esp32-s3)
[![Framework](https://img.shields.io/badge/ESP--IDF-v5.5-blue)](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/get-started/index.html)
[![Language](https://img.shields.io/badge/Language-C-informational)]()
[![License](https://img.shields.io/badge/License-GPL--2.0--only-blue)](LICENSE)
[![Docs](https://img.shields.io/badge/Docs-English%20%7C%20中文-green)](docs/en/index.md)

> English | [简体中文](README.md)

AI voice-interaction firmware for the ESP32-S3. It integrates wake-word
detection, cloud AI dialogue, audio playback, dual-mode Wi-Fi/BLE connectivity,
UART collaboration with a host MCU, OTA updates, cron-based alarms and
proximity wake-up, and supports 16 product variants through the vendor
configurations under `configs/`.

Current version: **v1.7.19** (see [`main/version.h`](main/version.h))

---

## Features

- **AI voice interaction** — on-device wake-word detection (ESP-SR) plus cloud
  ASR/TTS, supporting full-duplex and continuous dialogue.
- **Dual-mode connectivity** — Wi-Fi (2.4G 802.11b/g/n) and BLE (NimBLE, GATT
  TLS-encrypted provisioning).
- **Audio pipeline** — ES7210 capture and ES8311 output, AFE/AEC/VAD, OPUS
  codec, elastic PCM buffering.
- **UART protocol** — status queries, property model read/write, event
  reporting, factory test and XModem OTA with the host MCU.
- **Two clouds** — XIoT property-model cloud (XCP) and JoyInside AI cloud
  (WebSocket/WSS).
- **OTA** — A/B partition update for the module and pass-through update for the
  MCU firmware.
- **Cron alarms** — 7-field cron expressions backed by `esp_cron`, configurable
  from the cloud and persisted locally.
- **Proximity wake-up** — UDP multicast arbitration plus RMS thresholds so that
  only the nearest device responds.
- **Observability** — leveled logging, end-to-end latency probe, UDP recording
  and task stack monitoring.
- **Vendor customization** — 16 `sdkconfig.vendor.*` profiles with different
  wake words, prompt assets, volume curves and RMS thresholds.

---

## Quick Start

Pick a vendor configuration first (since v1.7 the final configuration is
generated from `sdkconfig.defaults` + `sdkconfig.vendor`, see
[Build and Release](docs/en/build-and-release.md)):

```bash
# 1. Enter the ESP-IDF environment (v5.5.x)
. $IDF_PATH/export.sh

# 2. Select the target
idf.py set-target esp32s3

# 3. Copy a vendor configuration (default shown here)
cp configs/sdkconfig.vendor.default sdkconfig.vendor

# 4. Build, flash and monitor
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor     # Windows: -p COM10; quit with Ctrl+]
```

Build every vendor configuration and package the images:

```bash
python3 build_all.py                      # build + merge + zip (recommended)
python3 build_all.py --vendor haotaitai   # single vendor
./build_all.sh                            # legacy equivalent
```

See [Quick Start](docs/en/quick-start.md) for prerequisites, pinout, partition
table and self-checks.

---

## Repository Layout

```text
joyinside-esp32s3-tk/
├── main/                     Application layer
│   ├── main.c                Entry point: init, event loop, console commands
│   ├── joyinside/            JoyInside AI cloud (WSS/JWT/HMAC/audio books)
│   ├── xiot_cloud/           XIoT property-model cloud and provisioning
│   ├── uart_protocol/        UART protocol stack (frames/model/factory/XModem)
│   ├── prox_wakeup/          Proximity wake-up (UDP arbitration + RMS)
│   ├── scheduler/            Device timers and countdown scheduler
│   ├── ota/                  Module OTA (HTTP download + A/B partitions)
│   ├── audio/                Audio capture/playback and UDP mirroring
│   └── hardware/             Board abstraction (codec/button/LCD)
├── components/               Reusable components (12)
├── configs/                  16 vendor sdkconfig.vendor.* profiles
├── voice/                    Prompt assets grouped per vendor
├── managed_components/       Component-manager deps (only esp-sr, av_processor committed)
├── tools/compliance/         Open-source compliance checks
├── docs/                     Chinese docs (English mirror in docs/en/)
├── LICENSES/                 Full third-party license texts
├── NOTICE                    Third-party notices
├── partitions.csv            Partition table (16 MB flash)
├── build_all.py              Batch build and packaging
└── CMakeLists.txt            Top-level build configuration
```

---

## Documentation

Full navigation: **[docs/en/index.md](docs/en/index.md)** (Chinese:
**[docs/index.md](docs/index.md)**).

| Area | Documents |
|------|-----------|
| Getting started | [Quick Start](docs/en/quick-start.md), [About JoyInside](docs/en/about-joyinside.md), [Boot and Provisioning](docs/en/boot-and-provisioning.md), [Development Guide](docs/en/development.md), [FAQ](docs/en/faq.md) |
| API reference | [API Reference](docs/en/api-reference.md), [main/ modules](docs/en/main.md), [components/ modules](docs/en/components.md), [JoyInside cloud guide](docs/en/Joyinside.md) |
| Architecture & protocols | [Audio Pipeline](docs/en/audio-pipeline.md), [UART Protocol](docs/en/uart-protocol.md), [XCP Protocol](components/xcp_client/README.md), [Scheduler](docs/en/scheduler.md), [Cron Alarms](docs/en/cron-alarm.md), [Proximity Wake-up](docs/en/prox-wakeup.md) |
| Upgrade & operations | [Module OTA](docs/en/OTA.md), [MCU OTA](docs/en/MCU_OTA.md), [Logging](docs/en/log.md), [Utilities](docs/en/util.md), [Debug Tools](docs/en/debug-tools.md) |
| Customization, build & compliance | [Vendor Customization](docs/en/vendor-customization.md), [Build and Release](docs/en/build-and-release.md), [Compliance](docs/en/compliance.md), [Third-Party Inventory](docs/en/third-party.md), [Contributing](CONTRIBUTING.md), [Security](SECURITY.md), [Changelog](CHANGELOG.md) |

---

## Console Commands

The device exposes a `joyinside>` console on UART0 (115200 baud). Type `help`
for the full list.

| Command | Arguments | Description |
|---------|-----------|-------------|
| `version` | — | Print firmware version |
| `ps` | — | Memory and task list |
| `log_level` | `<0-4>` | Set log level (0 verbose … 4 error) |
| `vol` | `[0-100]` | Set/query output volume |
| `tts` | `<text>` | Cloud text-to-speech |
| `wifi` | `connect <ssid> [password]` / `disconnect` / `status` | Wi-Fi control |
| `pid` | — | Show device PID/AppID/AccessKey info |
| `setpid` | `<pid> <appid> <accesskey_id> <accesskey_secret> <vendorid> [feature_version] [model_id]` | Store device info |
| `ls` / `pwd` / `rm` | `<path>` | File-system operations |
| `download` / `wget` | `<url> ...` | File download (size/MD5 verification) |
| `wake_up` | — | Wake-word test |
| `reboot` / `reset` | — | Reboot / factory reset |

See [Quick Start · Console](docs/en/quick-start.md#console-commands) for details.

---

## Open-Source Compliance

- First-party code is licensed under **GPL-2.0-only** (see [LICENSE](LICENSE)),
  copyright `JD.com, Inc.`;
- Third-party components remain under their own licenses; the authoritative
  inventory is [NOTICE](NOTICE) and [docs/en/third-party.md](docs/en/third-party.md),
  with full texts in [LICENSES/](LICENSES/);
- Run the compliance check before releasing:

```bash
python3 tools/compliance/check_headers.py
```

License-compatibility risks (Apache-2.0 dependencies, Espressif restricted
licenses) and distribution obligations are described in
[docs/en/compliance.md](docs/en/compliance.md).

---

## Contributing

Read [CONTRIBUTING.md](CONTRIBUTING.md) and [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md)
before opening issues or pull requests. Report security issues privately as
described in [SECURITY.md](SECURITY.md). Keep `docs/` and `docs/en/` in sync.

---

## Related Documents

| Location | Content |
|----------|---------|
| [`components/xcp_client/README.md`](components/xcp_client/README.md) | XCP protocol (WebSocket, XIOT JSON messages) |
| [`components/xmodem/README.md`](components/xmodem/README.md) | XMODEM transmitter state machine |
| [`components/esp_cron/README.md`](components/esp_cron/README.md) | Cron component and local modifications |
| [`tools/recorder_tool/README.md`](tools/recorder_tool/README.md) | PC-side dual-channel recording tool |
| [`voice/README.md`](voice/README.md) | Prompt assets and licensing |
| [`change.md`](change.md) | Chinese changelog up to v1.5.10 |
