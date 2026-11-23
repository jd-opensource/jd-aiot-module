# Open-Source Compliance

> English | [简体中文](../compliance.md)

This document describes the licenses, third-party obligations, sensitive-data
handling and release checks for the JoyInside ESP32-S3 firmware ("the project").
It is intended for maintainers, legal reviewers and downstream integrators.

---

## 1. License

| Item | Value |
|------|-------|
| Project license | **GNU General Public License v2.0 only** (`GPL-2.0-only`) |
| License text | [`LICENSE`](../../LICENSE), [`LICENSES/GPL-2.0-only.txt`](../../LICENSES/GPL-2.0-only.txt) |
| Copyright holder | `JD.com, Inc.` |
| Copyright years | 2025-2026 (see the SPDX header of each file) |
| SPDX identifier | `GPL-2.0-only` |

> **Note:** the project does **not** use the "or later" wording. Relicensing to
> GPL-3.0 requires a decision by the copyright holder and an update of every
> file header, `LICENSE` and `NOTICE`; it cannot be changed unilaterally by a
> third party.

### 1.1 File headers

Every first-party source file (`.c` / `.h` / `.sh` / `.py` / `CMakeLists.txt` /
`Kconfig*`) must start with an SPDX header:

```c
/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */
```

Use `#` comments for scripts and `REM` for Windows batch files. New files can be
fixed automatically with `tools/compliance/add_license_headers.py` and validated
with `tools/compliance/check_headers.py`.

### 1.2 Third-party files

- Never add GPL headers to third-party files and never remove their original
  copyright or license notices.
- Vendored third-party directories (`components/cJSON`, `components/uthash`,
  `components/esp_cron`, `components/esp_lcd_nv3022b`,
  `components/sr_ringbuf`, `components/xcp_client/thirdparty/*`,
  `managed_components/*`) keep their upstream headers.
- Modifications to Apache-2.0 components must carry a prominent modification
  notice in each modified file plus a `MODIFICATIONS.md` in the component
  directory (see `components/esp_cron/MODIFICATIONS.md`).

---

## 2. License compatibility and known risks

> This section is a technical risk assessment, not legal advice. A legal review
> is required before any public release.

### 2.1 Primary risk: Apache-2.0 dependencies combined with GPL-2.0

The firmware statically links several Apache-2.0 components:

| Component | License | Source |
|-----------|---------|--------|
| ESP-IDF v5.5.x | Apache-2.0 (some bundled parts BSD/MIT) | build-time |
| `espressif/esp_codec_dev` | Apache-2.0 | build-time |
| `espressif/esp_websocket_client` | Apache-2.0 | build-time |
| `espressif/gmf_ai_audio`, `esp_audio_codec` and related GMF components | Apache-2.0 | build-time |
| `espressif/button` | Apache-2.0 | build-time |
| `components/esp_cron` (incl. ccronexpr) | Apache-2.0 | in-tree |
| `components/esp_lcd_nv3022b` | Apache-2.0 | in-tree |

The Free Software Foundation considers **Apache-2.0 incompatible with
GPL-2.0** (the patent-termination and indemnity clauses add restrictions beyond
GPL-2.0 §7). Distributing the combined firmware "as GPL-2.0" is therefore
legally debatable.

Options (require a legal decision):

1. **Keep the current license and state the scope** — first-party code is
   GPL-2.0-only; third-party components remain under their own licenses, fully
   listed in `NOTICE` and `LICENSES/`. Common industry practice, but it does not
   remove the interpretation risk.
2. **Switch to Apache-2.0** — consistent with ESP-IDF and all Apache-2.0
   dependencies; cleanest compatibility. Requires replacing `LICENSE` and all
   SPDX headers.
3. **Dual licensing** — offer the first-party code under both GPL-2.0-only and
   Apache-2.0 at the user's choice. Eases downstream integration but does not
   resolve the GPL branch itself.

Until legal has decided, **every public release must ship `NOTICE` and
`LICENSES/` together with `LICENSE`**.

### 2.2 Espressif restricted licenses

The following components use Espressif licenses with a **field-of-use
restriction** (Espressif products only):

| Component | License | Restriction |
|-----------|---------|-------------|
| `managed_components/espressif__esp-sr` | Espressif MIT | Espressif products only |
| `components/sr_ringbuf` | Espressif MIT | same |
| `managed_components/jason-mao__av_processor` | Espressif Modified MIT | Espressif products only; redistribution for non-Espressif products prohibited |
| `shootao/esp_elastic_pcm_buffer` | Espressif Modified MIT | same |

These restrictions are also not GPL-compatible. Because the target hardware is
the ESP32-S3 (an Espressif product), **use on Espressif hardware is unaffected**;
however:

- do not port the firmware to non-Espressif silicon and keep distributing
  binaries that contain these components;
- if non-Espressif support is required, remove or replace these components and
  re-evaluate the licenses.

### 2.3 Other notes

- **OpenSSL/SSLeay license** —
  `components/xcp_client/thirdparty/curve25519/source/sha512.c` comes from
  OpenSSL and carries advertising clauses. The required acknowledgements are
  preserved in `NOTICE`.
- **Trademarks** — `JD`, `JoyInside` and related marks belong to JD.com, Inc.
  GPL-2.0 grants no trademark rights; redistributions must not imply official
  endorsement.
- **Audio assets** — vendor prompt packs under `voice/` remain the property of
  the respective vendors; see [`voice/README.md`](../../voice/README.md).

---

## 3. Sensitive data and credentials

The following items were cleaned up before open-sourcing:

| Item | Handling |
|------|----------|
| Example device long-term private key (`DEVICELTSK` in `components/xcp_client/src/xcp_demo.h`) | Replaced with documented placeholders; request your own credentials from the JoyInside console |
| Product credentials (`APPID` / AccessKey in `main/joyinside/params.h`) | Removed; provision through UART `0x0201`, `setpid` or NVS |
| Default product credentials (`ACCESSKEY_ID` / `ACCESSKEY_SECRET` / `DEV_PID` in `main/main.c`) | Cleared and guarded; nothing is written when unconfigured |
| Color-gateway signing key (`main/xiot_cloud/color_request.c`, `public_config.c`) | Removed; color requests fail fast when unconfigured, other flows are unaffected |
| Test-device certificate / private key / token (`TEST` branch of `main/dev_info/dev_info.c`) | Replaced with placeholders |
| Internal `coding.jd.com` submodule references (`components/xcp_client/.gitmodules`) | File removed |
| Internal test-server IP addresses | Replaced with example host names or `127.0.0.1` |
| Developer machine address in `main/audio/udp_sender.c` | Replaced with the loopback address |

Pre-commit checks (also run in CI):

```bash
# 1. Full compliance check (headers / sensitive strings / license files / NOTICE)
python3 tools/compliance/check_headers.py

# 2. Manual credential scan
grep -rniE "(password|secret|api[_-]?key|access[_-]?key|private[_-]?key)" \
     --include='*.c' --include='*.h' --include='*.py' --include='*.sh' \
     main components tools | grep -viE "key_(len|size|id|type)|#define"
```

**Never commit** production PIDs, AccessKeys, AccessKey Secrets, device or
certificate private keys, internal host names, private ticket numbers, or
generated `sdkconfig` files (already ignored by `.gitignore`).

---

## 4. Distribution obligations

### 4.1 Source distribution

- Keep `LICENSE`, `NOTICE`, `LICENSES/` and all third-party copyright notices.
- Keep modification notices such as `components/esp_cron/MODIFICATIONS.md`.
- If you modify the project, state the changes and their date prominently
  (GPL-2.0 §2(a)).

### 4.2 Binary distribution (firmware)

GPL-2.0 requires the complete corresponding source to be available (§3). In
addition:

1. ship `NOTICE` and every applicable license text from `LICENSES/`;
2. ship the exact dependency versions (`dependencies.lock`, see below);
3. if restricted Espressif components are included, the product must be based
   on Espressif silicon;
4. provide a way to obtain the source (repository URL or a written offer) in
   the product documentation or about screen.

### 4.3 Version pinning

`dependencies.lock` is ignored by default but **must be included in release
source packages** so that third-party versions are reproducible and auditable:

```bash
idf.py reconfigure        # generates dependencies.lock
git add -f dependencies.lock
```

---

## 5. Contributor process

- Contributors confirm they have the right to submit the code and agree to
  license it under GPL-2.0-only (DCO sign-off);
- Third-party code must be declared in the PR together with its license, and the
  license text must be added to `LICENSES/`;
- See [`CONTRIBUTING.md`](../../CONTRIBUTING.md) for the full workflow.

---

## 6. Release checklist

Before any release (especially a binary release):

- [ ] `python3 tools/compliance/check_headers.py` passes
- [ ] `NOTICE` lists every added or upgraded third-party component
- [ ] `LICENSES/` contains the corresponding license texts
- [ ] `dependencies.lock` is included (`git add -f`)
- [ ] `docs/third-party.md` matches the actual dependencies
- [ ] no real credentials, internal addresses or personal data
- [ ] modification notices (`MODIFICATIONS.md`) are up to date
- [ ] version numbers in `README` and `CHANGELOG` match `main/version.h`
- [ ] legal has confirmed the compatibility conclusion in §2

---

## 7. Compliance tooling

| Tool | Purpose |
|------|---------|
| `tools/compliance/check_headers.py` | Validate SPDX headers, sensitive strings, license files and `NOTICE` coverage |
| `tools/compliance/add_license_headers.py` | Add SPDX headers to new first-party files (idempotent) |
| `.github/workflows/compliance.yml` | Run the checks in CI |

---

## 8. Third-party components

The full inventory with versions, licenses and upstream URLs is in
[`third-party.md`](third-party.md).

---

## Related documents

- [Third-Party Inventory](third-party.md)
- [Build and Release](build-and-release.md)
- [Contributing](../../CONTRIBUTING.md)
- [Security Policy](../../SECURITY.md)
- [Documentation Index](index.md)

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
