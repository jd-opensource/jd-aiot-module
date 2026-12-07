# Third-Party Inventory (SBOM)

> English | [简体中文](../third-party.md)

This document is the Software Bill of Materials for third-party software
distributed with the JoyInside ESP32-S3 firmware. Full license texts are in
[`LICENSES/`](../../LICENSES/); distribution obligations are described in
[`compliance.md`](compliance.md); the device-facing notice is
[`NOTICE`](../../NOTICE).

---

## 1. Components distributed in this repository

| Component | Version | License | Copyright | Location | Modified |
|-----------|---------|---------|-----------|----------|----------|
| cJSON | 1.7.15 | MIT | © 2009-2017 Dave Gamble and cJSON contributors | `components/cJSON/` | No |
| Unity (cJSON test framework) | 2007-14 | MIT | © Mike Karlesky, Mark VanderVoord, Greg Williams | `components/cJSON/tests/unity/` | No (tests only, not linked) |
| uthash | 2.3.0 | BSD-1-Clause | © 2005-2022 Troy D. Hanson | `components/uthash/` | No |
| utlist (uthash subset) | as uthash 2.3.0 | BSD-1-Clause | © 2007-2022 Troy D. Hanson | `main/scheduler/utlist.h` | No |
| esp_cron | 0.0.7 | Apache-2.0 | © 2018 Insite SAS | `components/esp_cron/` | **Yes** (localized + 7-field cron + exhausted-expression fix) |
| ccronexpr | 2015 | Apache-2.0 | © 2015 alex at staticlibs.net | `components/esp_cron/library/ccronexpr/` | **Yes** (7-field parser) |
| esp_lcd_nv3022b | local copy | Apache-2.0 | © 2022-2023 Espressif Systems | `components/esp_lcd_nv3022b/` | No |
| sr_ringbuf | local copy | Espressif MIT | © 2018 Espressif Systems | `components/sr_ringbuf/` | No |
| ed25519 | local copy | zlib | © 2015 Orson Peters | `components/xcp_client/thirdparty/ed25519/` | No |
| curve25519 | local copy | MIT | © 2015 mehdi sotoodeh | `components/xcp_client/thirdparty/curve25519/` | No |
| OpenSSL SHA-512 | local copy | OpenSSL + SSLeay | © 1995-1998 Eric Young; © 2004 The OpenSSL Project | `components/xcp_client/thirdparty/curve25519/source/sha512.{c,h}` | No |
| ESP-SR | 2.5.5 | Espressif MIT | © 2018 Espressif Systems | `managed_components/espressif__esp-sr/` | No |
| av_processor | 0.7.1 | Espressif Modified MIT | © 2025 Espressif Systems | `managed_components/jason-mao__av_processor/` | No |

> "Espressif MIT / Espressif Modified MIT" restrict use to Espressif products;
> see [`compliance.md`](compliance.md) §2.2.
>
> Note: some headers inside `av_processor` carry an `Apache-2.0` SPDX tag while the
> component `LICENSE` is Espressif Modified MIT. This project follows the stricter
> `LICENSE` and declares the component as Modified MIT in `NOTICE`.

### 1.1 License text mapping

| License | Text | Components |
|---------|------|------------|
| GPL-2.0-only | `LICENSE`, `LICENSES/GPL-2.0-only.txt` | first-party code |
| Apache-2.0 | `LICENSES/Apache-2.0.txt` | esp_cron, ccronexpr, esp_lcd_nv3022b, ESP-IDF and GMF components |
| MIT | `LICENSES/MIT.txt` | cJSON |
| MIT (Unity) | `LICENSES/MIT-Unity.txt` | Unity inside cJSON |
| MIT (curve25519) | `LICENSES/MIT-curve25519.txt` | curve25519 |
| BSD-1-Clause | `LICENSES/BSD-1-Clause.txt` | uthash, utlist |
| Zlib | `LICENSES/Zlib.txt` | ed25519 |
| OpenSSL + SSLeay | `LICENSES/OpenSSL-SSLeay.txt` | sha512.c / sha512.h |
| Espressif MIT | `LICENSES/Espressif-MIT.txt` | ESP-SR, sr_ringbuf |
| Espressif Modified MIT | `LICENSES/Espressif-Modified-MIT.txt` | av_processor, esp_elastic_pcm_buffer |

---

## 2. Build-time dependencies (not distributed in this repository)

These components are downloaded by the ESP-IDF Component Manager. Version
constraints are declared in `main/idf_component.yml`; resolved versions are
recorded in `dependencies.lock`, which release packages must include.

| Component | Constraint | Expected license | Notes |
|-----------|------------|------------------|-------|
| ESP-IDF | v5.5.x | Apache-2.0 (parts BSD/MIT) | framework, `$IDF_PATH/COPYING` |
| `espressif/esp_codec_dev` | 1.5.0 | Apache-2.0 | audio codec driver |
| `espressif/esp_websocket_client` | 1.6.0 | Apache-2.0 | WSS client |
| `espressif/gmf_ai_audio` | 1.1.1 | Apache-2.0 | GMF audio front end |
| `espressif/gmf_audio` | ~1.1 | Apache-2.0 | GMF audio pipeline |
| `shootao/esp_elastic_pcm_buffer` | 0.5.3 | Espressif Modified MIT | elastic PCM buffer, Espressif products only |
| `espressif/button` | =* | Apache-2.0 | button component |

> The GMF components pull in transitive dependencies such as `esp_audio_codec`,
> `gmf_core` and `esp_opus`; their versions and licenses are defined by
> `dependencies.lock` and the respective component packages.

### 2.1 Obtaining the exact versions

```bash
idf.py reconfigure

python3 - <<'EOF'
import json, pathlib
lock = json.loads(pathlib.Path('dependencies.lock').read_text())
for name, spec in lock['dependencies'].items():
    print(f"{name:40s} {spec['version']}")
EOF

git add -f dependencies.lock
```

---

## 3. Binary distribution notes

The firmware image statically links all components above. When distributing
binaries (`.bin`, merged images, production programming packages):

1. ship `NOTICE` and every applicable license from `LICENSES/`;
2. ensure the product uses Espressif silicon (restricted licenses);
3. provide a way to obtain the corresponding source (GPL-2.0 §3);
4. list versions and license entry points in the product documentation or about
   screen.

---

## 4. Adding or upgrading a third-party component

1. Add it through `main/idf_component.yml` or `components/`, and verify license
   compatibility with GPL-2.0.
2. Add the license text to `LICENSES/` if it is a new license type.
3. Update the tables in section 1 or 2 of this document.
4. Update the root `NOTICE`.
5. If the component is modified, add or update its `MODIFICATIONS.md` and put a
   "Modified by JD.com, Inc." notice in each modified file.
6. Run `python3 tools/compliance/check_headers.py`.

---

## 5. Verification commands

```bash
python3 tools/compliance/check_headers.py

find components managed_components -maxdepth 3 \
     \( -iname 'LICENSE*' -o -iname 'COPYING*' -o -iname '*license*.txt' \) | sort

grep -c '^====' NOTICE
```

---

## Related documents

- [Open-Source Compliance](compliance.md)
- [Component API](components.md)
- [Build and Release](build-and-release.md)
- [Documentation Index](index.md)

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
