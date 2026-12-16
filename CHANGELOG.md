# Changelog

All notable changes to the JoyInside ESP32-S3 firmware are documented in this
file. The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/)
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

> Historical Chinese release notes for v1.5.10 and earlier are kept in
> [`change.md`](change.md).

---

## [Unreleased]

### Fixed

- `esp_cron`: expressions with no future occurrence (notably a 7-field
  expression whose fixed year has already passed) no longer retrigger their
  callback in a ~1 ms loop. `cron_next()` returning `CRON_INVALID_INSTANT` now
  detaches the job from the schedule instead of inserting
  `next_execution = -1`; `cron_job_schedule()` returns `-2` and
  `cron_job_create()` returns an unscheduled job. `main/cron_alarm.c` clears
  `alarm_job_t::cron` after `cron_job_destroy()` to avoid a double free on
  re-enable.

---

## [1.7.19] - 2026-11-23

Open-source readiness release: no functional changes to the firmware logic,
only licensing, documentation and repository hygiene.

### Added

- SPDX license and copyright headers (`GPL-2.0-only`, `JD.com, Inc.`) on all
  178 first-party source, script and build files.
- Complete third-party inventory: rewritten [`NOTICE`](NOTICE),
  [`LICENSES/`](LICENSES/) with the full text of every applicable license, and
  [`docs/third-party.md`](docs/third-party.md) / `docs/en/third-party.md`.
- Open-source compliance documentation
  ([`docs/compliance.md`](docs/compliance.md)) covering license obligations,
  compatibility risks and the release checklist.
- Compliance tooling: `tools/compliance/check_headers.py`,
  `tools/compliance/add_license_headers.py` and a CI workflow.
- Project governance files: `CONTRIBUTING.md`, `SECURITY.md`,
  `CODE_OF_CONDUCT.md`, `CHANGELOG.md`, issue/PR templates.
- Missing module documentation: scheduler, cron alarms, proximity wake-up,
  audio pipeline, debug tools, development guide, FAQ and documentation index.
- English mirrors for every document under `docs/en/`, plus `README.en.md`.
- `voice/README.md` describing prompt assets and their licensing.

### Changed

- README rewritten for v1.7.19: corrected build flow (`sdkconfig.defaults` +
  `sdkconfig.vendor`), vendor count (16), component list (12) and document map.
- `docs/OTA.md` rewritten for `main/ota/` (the former
  `components/joyinside_ota` no longer exists); `docs/components.md` gained the
  `esp_cron` section and dropped the removed component.
- `components/esp_cron` now documents its local modifications in
  `MODIFICATIONS.md`; modified files carry an explicit notice (Apache-2.0 §4(b)).
- `.gitignore` now ignores `sdkconfig`, `sdkconfig.old`, OS/editor files and
  Python caches; `managed_components` keeps only the two components required for
  offline builds.
- `main/joyinside/joyinside.c` header no longer claims `Apache-2.0` /
  "All rights reserved"; it now matches the project license.

### Removed

- Demo device long-term private key and demo public keys from
  `components/xcp_client/src/xcp_demo.h` (replaced by documented placeholders).
- Product credentials from `main/joyinside/params.h` and the default product
  credentials in `main/main.c`; devices are now provisioned through UART
  command `0x0201`, the `setpid` console command or NVS.
- Color-gateway signing key from `main/xiot_cloud/color_request.c` and
  `main/xiot_cloud/public_config.c` (color requests fail fast when unconfigured).
- Test-device certificate, private key, token and DID from the `TEST` branch of
  `main/dev_info/dev_info.c`.
- `components/xcp_client/.gitmodules`, which referenced internal
  `coding.jd.com` submodules that no longer exist.
- Internal development IP addresses from the sample code and documentation.

### Security

- Credential and internal-address scrub as described above.

### Known issues

- Legal review is still required for the combination of GPL-2.0-only with the
  Apache-2.0 dependencies and the Espressif restricted licenses. See
  [`docs/compliance.md`](docs/compliance.md) §2.

---

## [1.7.0] - 2026-06-12 … 2026-11-23

Feature line that introduced the cron-based alarm subsystem, proximity wake-up,
latency probe, elastic PCM buffering and the split `sdkconfig` build model.

### Added

- Cron-based alarms (`main/cron_alarm.c`, local `components/esp_cron` with
  7-field cron support) and cloud alarm properties.
- Proximity wake-up (`main/prox_wakeup/`): UDP multicast arbitration, RMS
  threshold configuration and BLE auxiliary path.
- End-to-end latency probe (`main/lat_probe.c`).
- MP3 streaming parser (`main/mp3_stream.c`) and `jason-mao/av_processor`
  integration for the audio pipeline.
- `build_all.py`, replacing the shell batch build with a cross-platform script
  (build + merge + zip, `--vendor`, `--merge-only`, `--list`).
- 16 vendor profiles under `configs/sdkconfig.vendor.*` (`huida.toilet`,
  `huida.showerhead`, `leshi.floorlamp`, `huipu.desklamp`,
  `mulinsen.tracksocket`, `docox.mirror`, `lufu.mattress`, `tiankang.mattress`,
  `ailishite`, `haotaitai`, …).
- Wake word "你好东东" for WakeNet 10 and per-vendor prompt packs.
- System time helper in `joyinside_util`; device token retrieval after first
  binding.

### Changed

- Final `sdkconfig` is generated from `sdkconfig.defaults` + `sdkconfig.vendor`
  instead of checked-in per-vendor `sdkconfig` files.
- OTA moved from `components/joyinside_ota` to `main/ota/`.
- `esp_cron` moved from the component registry into `components/esp_cron`.
- `CONFIG_MBEDTLS_SSL_MAX_CONTENT_LEN` raised to 16384.
- XIoT countdown/alarm property IDs corrected; alarm properties are reported
  one by one.
- Removed KV entries `config_url`, `ai_config_str`, `uid` and `access_url` to
  re-fetch configuration after a factory reset.
- Dozens of fixes across Wi-Fi state reporting, UART framing, XModem OTA,
  speaker volume synchronization and memory handling.

---

## [1.6.0] - 2026-07-24

### Added

- Proximity wake-up foundation and RMS fitting functions.
- COMBINATION property parsing and encoding in the UART/spec protocol.
- Voice configuration through AT commands.
- BLE Combo protocol improvements (hidden SSID filtering, duplicate SSID
  filtering).
- XModem OTA documentation and firmware padding fixes.

### Changed

- Wi-Fi manager timer moved from FreeRTOS to `esp_timer` to avoid reboots.
- Menuconfig optimized for Wi-Fi/lwIP RAM usage; ECDHE-ECDSA key exchange enabled.
- `xcp_client` HTTP download and header parsing fixed.

---

## [1.5.x]

See [`change.md`](change.md) for the complete Chinese release notes of v1.5.10
and earlier, including the WSS rework, TTS-over-UART, spec protocol fixes and
the introduction of the multi-vendor build.

---

## [1.0.4]

First public version: ESP-SR wake word, Wi-Fi/BLE provisioning, XCP cloud
client, JoyInside WebSocket client, OTA and audio player.

---

## Versioning

- `MAJOR.MINOR.PATCH`, e.g. `1.7.19`.
- The version reported by the firmware is `FIRM_VERSION` in
  [`main/version.h`](main/version.h).
- Vendor configurations share the same firmware version; the vendor is
  reflected in the build output name and the `sdkconfig.vendor.*` file used.
