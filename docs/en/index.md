# Documentation Index

> English | [简体中文](../index.md)

This page is the entry point for all documentation of the JoyInside ESP32-S3
firmware (v1.7.19), organized into six groups: **Getting Started / Architecture
and Protocols / Module APIs / Upgrade and Operations / Customization and Release
/ Compliance and Contribution**. All links point to files that actually exist in
the repository; relative paths are based on `docs/`, and `../` is used when
pointing at the repository root.

---

## 1. Overview

| I want to… | Start here |
|------------|------------|
| Build, flash, and hear the device speak for the first time | [Quick Start](quick-start.md) |
| Understand what the project is and which capabilities it contains | [About JoyInside](about-joyinside.md) |
| Understand the complete flow from power-on to cloud ready | [Boot and Provisioning Flow](boot-and-provisioning.md) |
| Look up how to call some function | [API Reference](api-reference.md) |
| A field device has a problem | [FAQ](faq.md) |
| Submit code or change docs | [Development Guide](development.md) |

The documentation is maintained in Simplified Chinese with a complete English
mirror under `docs/en/`; every document has a counterpart, so keep both sides in
sync when editing. Each document starts with a language switch line and ends
with the document version and last-updated date.

---

## 2. Getting Started

| Document | Content | Intended reader |
|----------|---------|-----------------|
| [Quick Start](quick-start.md) | Environment requirements, hardware pins, partition table, `idf.py` build and flash, `joyinside>` console commands, self-check steps | First contact with the project |
| [About JoyInside](about-joyinside.md) | Project positioning, layered architecture, core features, version history | Evaluating / learning about the project |
| [Boot and Provisioning Flow](boot-and-provisioning.md) | State machine and timing of power-on → device info check → BLE provisioning → WiFi → cloud ready, plus failure troubleshooting | Integrators, testers |

---

## 3. Architecture and Protocols

| Document | Content |
|----------|---------|
| [Audio Pipeline](audio-pipeline.md) | ES7210 capture → AFE (wake-up/VAD/AEC/NS/AGC) → OPUS encode → WSS uplink; downlink TTS/MP3 → decode → playback; sample rate / frame length / bitrate constants and prompt arbitration |
| [UART Protocol Specification](uart-protocol.md) | Frame format, all command words, payload layout, property model TLV, factory test commands |
| [AI Cloud Connection Guide](Joyinside.md) | Responsibilities of each file under `main/joyinside/`, authentication parameters, the full flow of WSS link setup and message exchange |
| [Proximity Wake-up](prox-wakeup.md) | UDP arbitration and RMS threshold, multi-device contention handling, BLE proximity wake-up path |

---

## 4. Module APIs

| Document | Content |
|----------|---------|
| [API Reference](api-reference.md) | Quick reference and coverage statistics for all public interfaces in the project |
| [Main Application API](main.md) | Interface descriptions and examples for all modules under `main/` |
| [Components API](components.md) | Interface descriptions and examples for all modules under `components/` |
| [Log Module](log.md) | Leveled logging, hex dump, custom output, and level control |
| [Utility Library](util.md) | KV, event bus, timers, ring buffer |
| [Timers and Scheduling](scheduler.md) | Device timers, countdown, scheduler task model and concurrency constraints |
| [Scheduled Alarms](cron-alarm.md) | cron expressions, alarm persistence and the local playback flow |

---

## 5. Upgrade and Operations

| Document | Content |
|----------|---------|
| [Module OTA](OTA.md) | HTTP download, MD5 verification, and A/B partition upgrade in `main/ota/` |
| [MCU Firmware Upgrade](MCU_OTA.md) | Negotiation and XModem transfer when the module delivers firmware to the MCU over UART |
| [Debug Tools](debug-tools.md) | UDP dual-channel recording and host tool, latency probe, task/memory/socket monitoring, console commands |
| [FAQ](faq.md) | 27 real questions on build / flashing / provisioning / cloud connection / audio / OTA / performance / compliance |

---

## 6. Customization and Release

| Document | Content |
|----------|---------|
| [Multi-Vendor Customization](vendor-customization.md) | Vendor difference comparison, steps to add a vendor, voice resources and wake words, volume curve |
| [Build and Release](build-and-release.md) | Version number, batch build of `configs/*`, merged firmware, production-line flashing |

---

## 7. Compliance and Contribution

| Document | Content |
|----------|---------|
| [Open-Source Compliance](compliance.md) | Licenses, obligations, compatibility risks and release checklist |
| [Third-Party Component Inventory](third-party.md) | SBOM: components, versions, licenses and upstream addresses |
| [Development Guide](development.md) | Development environment, code style, steps to add a module, logging and error code conventions, commit and branch flow, check commands |
| [README](../../README.md) | Project overview, build flow, directory structure and documentation map |
| [CONTRIBUTING](../../CONTRIBUTING.md) | Contribution flow, code conventions, PR requirements, DCO sign-off |
| [SECURITY](../../SECURITY.md) | Reporting channel and handling process for security vulnerabilities |
| [CODE_OF_CONDUCT](../../CODE_OF_CONDUCT.md) | Community code of conduct |
| [CHANGELOG](../../CHANGELOG.md) | Version change log (Keep a Changelog format) |
| [NOTICE](../../NOTICE) | Copyright and license notices for third-party components |

---

## 8. Reading Order by Role

| Role | Suggested order |
|------|-----------------|
| Newly joined firmware engineer | Quick Start → Boot and Provisioning Flow → Development Guide → Audio Pipeline → Debug Tools |
| Cloud / protocol integrator | Joyinside → UART Protocol Specification → API Reference → FAQ |
| Hardware and acoustic debugging | Quick Start (pins and partitions) → Audio Pipeline → Debug Tools → Proximity Wake-up |
| Vendor customization and delivery | Multi-Vendor Customization → Build and Release → OTA → MCU Firmware Upgrade |
| Compliance and legal review | Open-Source Compliance → Third-Party Component Inventory → NOTICE → CHANGELOG |

---

## 9. Usage Conventions

1. **Link validity**: every documentation link is validated by
   `python3 tools/docs/check_links.py` and must pass before submission; update
   this page whenever a document is added.
2. **Chinese-English sync**: the Chinese body lives in `docs/` and the English
   mirror in `docs/en/`; `python3 tools/docs/check_bilingual.py` verifies that they
   correspond one-to-one and that their code block counts match.
3. **Code consistency**: function signatures, macros and file paths in the
   documentation are identical word for word to the source; if you find a
   discrepancy, the source prevails — submit a PR to fix it following the
   [Development Guide](development.md).
4. **Version marking**: each document ends with the document version and
   last-updated date, updated together with `main/version.h` on every release.

---

## Related documents

- [Quick Start](quick-start.md)
- [About JoyInside](about-joyinside.md)
- [Development Guide](development.md)
- [FAQ](faq.md)
- [Open-Source Compliance](compliance.md)
- [Third-Party Component Inventory](third-party.md)
- [CONTRIBUTING](../../CONTRIBUTING.md)
- [SECURITY](../../SECURITY.md)

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
