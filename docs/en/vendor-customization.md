# Multi-vendor Customization

> English | [简体中文](../vendor-customization.md)

This project generates `sdkconfig` by merging `sdkconfig.defaults` (common default configuration) with `configs/sdkconfig.vendor.*` (vendor override configurations), and then implements vendor differentiation through `#ifdef CONFIG_VENDOR_XXX` conditional compilation in `main/`. This document lists the actual differences between vendors, the code locations of the customization points, and the files and directories that must be changed together when adding a vendor.

---

## 1. Differentiation mechanism

A three-layer structure:

1. **Kconfig selection**: the `choice VENDOR_CHOICE` in [`main/Kconfig.projbuild`](../../main/Kconfig.projbuild) defines all vendor options, each option `select`s the corresponding ESP-SR wake word model; the `config VOICE_PATH` in the same file gives the default voice resource directory per vendor.
2. **Override configuration**: `configs/sdkconfig.vendor.<vendor-id>` stores only the items that differ from the default configuration (at minimum `CONFIG_VENDOR_<X>=y` and `CONFIG_VOICE_PATH`).
3. **Conditional compilation**: C code uses `#ifdef CONFIG_VENDOR_<X>` to implement behavioral differences such as volume curves, proximity wake-up parameters and ASR filtering.

There are 16 configuration sets under `configs/`; the vendor identifier is the part after `sdkconfig.vendor.`. An identifier containing `.` denotes a "vendor + product" sub-model, and `.` is replaced with `_` in artifact directory and ZIP names.

---

## 2. Vendor overview

The `CONFIG_VENDOR_*`, wake word models and `CONFIG_VOICE_PATH` in the table below are taken from the actual contents of `configs/sdkconfig.vendor.*` (the Kconfig `select` and `VOICE_PATH` defaults are used to generate these values, and explicit assignments in the override files take precedence).

| Configuration file | Vendor identifier (artifact name) | `CONFIG_VENDOR_*` | Wake word model | `CONFIG_VOICE_PATH` |
|--------------------|-----------------------------------|-------------------|-----------------|---------------------|
| `sdkconfig.vendor.default` | `default` | `VENDOR_DEFAULT` | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/default` |
| `sdkconfig.vendor.tongshijie` | `tongshijie` | `VENDOR_TONGSHIJIE` | `WN9_NIHAODONGDONG_TTS2` + `WN9L_XIAO3TONG2XIAO3TONG2` | `voice/tongshijie` |
| `sdkconfig.vendor.meiling` | `meiling` | `VENDOR_MEILING` | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/meiling` |
| `sdkconfig.vendor.demo` | `demo` | `VENDOR_DEMO` | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/demo` |
| `sdkconfig.vendor.zhihuashi` | `zhihuashi` | `VENDOR_ZHIHUASHI` | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/default` |
| `sdkconfig.vendor.xiangshan` | `xiangshan` | `VENDOR_XIANGSHAN` | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/default` |
| `sdkconfig.vendor.huida.toilet` | `huida_toilet` | `VENDOR_HUIDA_TOILET` (toilet) | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/40309` |
| `sdkconfig.vendor.huida.showerhead` | `huida_showerhead` | `VENDOR_HUIDA_SHOWERHEAD` (showerhead) | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/default` |
| `sdkconfig.vendor.ailishite` | `ailishite` | `VENDOR_AILISHITE` | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/40309` |
| `sdkconfig.vendor.haotaitai` | `haotaitai` | `VENDOR_HAOTAITAI` | `SR_WN_WN9L_XIAO3HAO3XIAO3HAO3V1` | `voice/haotaitai` |
| `sdkconfig.vendor.leshi.floorlamp` | `leshi_floorlamp` | `VENDOR_LEISHI_FLOORLAMP` (floor lamp) | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/default` |
| `sdkconfig.vendor.huipu.desklamp` | `huipu_desklamp` | `VENDOR_HUIPU_DESK_LAMP` (desk lamp) | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/default` |
| `sdkconfig.vendor.mulinsen.tracksocket` | `mulinsen_tracksocket` | `VENDOR_MULINSEN_TRACK_SOCKET` (track socket) | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/default` |
| `sdkconfig.vendor.docox.mirror` | `docox_mirror` | `VENDOR_DOCOX_COSMETIC_MIRROR` (cosmetic mirror) | `WN10_MO2JING4MO2JING4` + `WN10_NI3HAO3DONG1DONG1` | `voice/default` |
| `sdkconfig.vendor.lufu.mattress` | `lufu_mattress` | `VENDOR_LUFU_MATTRESS` (mattress) | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/40309` |
| `sdkconfig.vendor.tiankang.mattress` | `tiankang_mattress` | `VENDOR_TIANKANG_MATTRESS` (mattress) | `SR_WN_WN9_NIHAODONGDONG_TTS2` | `voice/default` |

Notes:

- The `VOICE_PATH` default for `VENDOR_TIANKANG_MATTRESS` in `Kconfig.projbuild` is `voice/40619`, but the released `configs/sdkconfig.vendor.tiankang.mattress` explicitly sets `CONFIG_VOICE_PATH="voice/default"`; **the override file wins**, i.e. this model actually packs `voice/default`.
- The number of `# CONFIG_VENDOR_XXX is not set` entries in the override files differs from file to file (some files carry historical entries left over from earlier incremental edits); `choice` allows only one `=y`, and the default "not set" lines do not affect the result, but when adding a vendor it is recommended to use `configs/sdkconfig.vendor.default` as the template and keep the complete set of "not set" lines.
- `CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE` already defaults to `y` in Kconfig; `demo`'s override file explicitly keeps `=y` while the other vendors explicitly write `is not set`; however the whole LCD initialization block in `main.c` is disabled by `#if 0`, so this option currently has no effect on actual behavior. `default` and `tiankang.mattress` additionally carry `# CONFIG_CODEC_UAC_SUPPORT is not set` (that symbol is explicitly defined in `Kconfig.projbuild` only so that dependency resolution gets a definite value — do not enable it).

### 2.1 Quick reference of difference dimensions

| Dimension | Location with vendor branches | Vendors involved |
|-----------|-------------------------------|------------------|
| Wake word model | `select` in `main/Kconfig.projbuild` | Only `tongshijie`, `haotaitai` and `docox.mirror` differ from the default |
| Voice resource directory | `CONFIG_VOICE_PATH` in `configs/*` | `tongshijie`, `meiling`, `demo`, `haotaitai`, `huida.toilet`, `ailishite`, `lufu.mattress` |
| Volume curve | [`board.c`](../../main/hardware/board.c) `default_volume_maps[]` | `meiling`, `tongshijie`, `xiangshan`, `ailishite`, `huida.toilet`, `zhihuashi`, `huida.showerhead`, `leshi.floorlamp` |
| Proximity wake-up RMS parameters | [`rms_config.c`](../../main/prox_wakeup/rms_config/rms_config.c) | `huida.toilet`, `huipu.desklamp`, `mulinsen.tracksocket` |
| Dialogue timeout | [`main.c`](../../main/main.c) `CHAT_TIMEOUT` | `xiangshan` (2 minutes) |
| Voice resource self-repair | [`main.c`](../../main/main.c) `flash_mount_init()` | `meiling` (rewrites `/v/d/voice_exit_0.wav`) |
| ASR homophone filtering | [`joyinside.c`](../../main/joyinside/joyinside.c) | `haotaitai`, `tongshijie` |
| Stop-dialogue semantics | [`protocol.c`](../../main/uart_protocol/protocol.c) `protocol_audio_stop()` | `meiling` (does not trigger `audio_chat_exit`) |
| Test device information | [`main.c`](../../main/main.c) `set_default_product_info()` | `demo` (or define `USE_TEST_PID`) |
| Periodic full property request | [`cloud.c`](../../main/xiot_cloud/cloud.c) `req_notify_all()` | `demo` (skips the `0x0307` request) |
| Playback EQ | [`audio.c`](../../main/audio/audio.c) `audio_init()` | `demo` (EQ enabled, filter list currently empty) |

---

## 3. Wake word models

The wake word is decided by the `select` of `VENDOR_CHOICE`; the selected model automatically appears in the generated `sdkconfig`, so there is no need to repeat `CONFIG_SR_WN_*` in the override file.

| Model option | Wake word (as described by the Kconfig prompt) | Vendors using it |
|--------------|-----------------------------------------------|------------------|
| `SR_WN_WN9_NIHAODONGDONG_TTS2` | 你好，东东 | All vendors except `haotaitai` and `docox.mirror` |
| `SR_WN_WN9L_XIAO3TONG2XIAO3TONG2` | 小童小童 | `tongshijie` (coexists with "你好，东东", dual wake words) |
| `SR_WN_WN9L_XIAO3HAO3XIAO3HAO3V1` | 小好小好 | `haotaitai` (this one only) |
| `SR_WN_WN10_MO2JING4MO2JING4` | 魔镜魔镜 | `docox.mirror` (coexists with "你好，东东") |
| `SR_WN_WN10_NI3HAO3DONG1DONG1` | 你好，东东 | `docox.mirror` |

The selected models are packed at build time into `build/srmodels/srmodels.bin` and flashed to the `model` partition (offset `0xB20000`). Note that `tongshijie` and `docox.mirror` **each** `select` two models, so the `model` partition (3MB) must hold both wake word models at the same time.

A comment in `haotaitai`'s configuration says `wakeup word is haotaitai`, but the model actually `select`ed is "小好小好"; the `select` is authoritative.

---

## 4. Voice resources

The directory pointed to by `CONFIG_VOICE_PATH` is packed by `CMakeLists.txt` into the SPIFFS image of the `voice` partition:

```cmake
spiffs_create_partition_image(voice ${CONFIG_VOICE_PATH} FLASH_IN_PROJECT)
```

The directory structure is `voice/<vendor-id>/d/*.wav`; at runtime it is mounted at `/v`, and playback paths are uniformly `file://v/d/<filename>.wav`.

| Resource directory | Number of files | Vendors using it |
|--------------------|-----------------|------------------|
| `voice/default` | 15 | `default`, `zhihuashi`, `xiangshan`, `huida.showerhead`, `leshi.floorlamp`, `huipu.desklamp`, `mulinsen.tracksocket`, `docox.mirror`, `tiankang.mattress` |
| `voice/40309` | 15 | `huida.toilet`, `ailishite`, `lufu.mattress` |
| `voice/haotaitai` | 15 | `haotaitai` |
| `voice/meiling` | 16 | `meiling` (one extra `voice_exit_0.wav`) |
| `voice/tongshijie` | 15 | `tongshijie` |
| `voice/demo` | 15 | `demo` |
| `voice/40619` | 15 | Currently not pointed to by any vendor configuration (the Kconfig default for `VENDOR_TIANKANG_MATTRESS` points here, but the override file has changed it to `voice/default`) |
| `voice/bak` | 0 | Empty directory, unreferenced |

The 15 files in `voice/default/d/`:

| File | Usage in the code |
|------|-------------------|
| `I_comeon.wav` | First-round acknowledgement after wake-up (`main.c`) |
| `I_here1.wav` / `I_here2.wav` | Acknowledgement for a second wake-up during a conversation, `I_here2` preferred (`main.c`) |
| `s.wav` | Short prompt tone (`audio.c`) |
| `voice_exit.wav` / `voice_exit_%d.wav` | Dialogue exit prompt tones (`audio.c`, concatenated by prompt number) |
| `please_connect.wav` | Played when starting BLE provisioning (`main.c`) |
| `config_connecting.wav` | Played after receiving provisioning data (`ble.c`) |
| `wifi_connecting.wav` | Wi-Fi connecting (`main.c`) |
| `wifi_connect_failed.wav` | Network/cloud failure, provisioning timeout (`main.c`) |
| `net_connect_success.wav` | Network connected successfully (`main.c`) |
| `reset.wav` | Factory reset prompt (`main.c`) |
| `I_comeon_wakeup.wav` | Kept in the repository, **not referenced by the current code** |
| `bye.wav`, `please_config.wav`, `voice_close.wav` | Kept in the repository, **not referenced by the current code** |

Caveats:

- The fallback branch for `I_here1.wav` in `main.c` actually looks up `/v/d/I_here.wav` (missing a `1`), so that fallback branch can never be reached; when `I_here2.wav` exists it is not affected.
- The file name `I_comeom_wakeup.wav` in `voice/40619/d/` is misspelled (and that directory is currently referenced by no vendor); like `I_comeon_wakeup.wav` in other directories, the code does not use it.
- The `voice/` directory is not ignored by `.gitignore`, so voice resources are committed with the repository; however there is also a leftover symlink `voice/voice -> default` in the repository, referenced by no configuration.
- When playback fails, the log shows `Not the I_here and I_here2 wav files` or a file-open error; when investigating, first confirm whether that vendor's `CONFIG_VOICE_PATH` matches the directory actually committed.

---

## 5. Volume curves

### 5.1 Compile-time curve

The volume curve is defined in `default_volume_maps[]` in [`board.c`](../../main/hardware/board.c), with `#elifdef` branches per vendor mapping the 11 volume steps to dB values. Measured values for each branch (in dB):

| Branch | 1 | 10 | 20 | 30 | 40 | 50 | 60 | 70 | 80 | 90 | 100 |
|--------|---|---|---|---|---|---|---|---|---|----|-----|
| Default (`#else`) | -30.00 | -16.94 | -13.01 | -10.61 | -9.08 | -7.81 | -6.78 | -5.90 | -5.14 | -4.48 | -3.88 |
| `VENDOR_TONGSHIJIE` | -30.00 | -16.94 | -13.01 | -10.61 | -9.08 | -7.81 | -6.78 | -5.90 | -5.14 | -4.60 | -3.00 |
| `VENDOR_MEILING` | -30.00 | -17.95 | -14.32 | -12.20 | -10.70 | -9.53 | -8.57 | -7.77 | -7.07 | -6.45 | -5.90 |
| `VENDOR_XIANGSHAN` | -30.00 | -20.94 | -17.01 | -15.61 | -12.08 | -10.81 | -9.78 | -8.90 | -7.14 | -6.60 | -5.00 |
| `VENDOR_AILISHITE` | -30.00 | -20.94 | -17.01 | -15.61 | -13.08 | -12.81 | -11.78 | -10.90 | -9.14 | -8.60 | -7.00 |
| `VENDOR_HUIDA_TOILET` | -15.00 | -10.94 | -7.01 | -5.61 | -3.08 | -1.81 | -0.78 | 0.90 | 1.14 | 1.60 | 2.00 |
| `VENDOR_ZHIHUASHI` | -30.00 | -28.94 | -27.01 | -25.61 | -23.08 | -21.81 | -20.78 | -19.90 | -18.14 | -17.60 | -16.00 |
| `VENDOR_HUIDA_SHOWERHEAD` | -30.00 | -16.94 | -13.01 | -10.61 | -9.08 | -8.00 | -7.00 | -6.50 | -6.14 | -5.68 | -5.00 |
| `VENDOR_LEISHI_FLOORLAMP` | -30.00 | -16.94 | -13.01 | -10.61 | -8.08 | -5.00 | -6.00 | -6.50 | -7.14 | -8.68 | -9.00 |

Reading the table:

- `VENDOR_HUIDA_TOILET` is the only branch with positive dB values (high-power amplifier), and its step 1 only goes down to -15 dB, clearly different from the -30 dB mute step of the other branches.
- `VENDOR_ZHIHUASHI` is about 12 dB lower overall than the other branches, with the last step at only -16 dB — deliberately attenuated.
- The `VENDOR_LEISHI_FLOORLAMP` curve is non-monotonic: step 50 (-5.00) is louder than steps 60~100 — keep this in mind when tuning.
- In the `VENDOR_MEILING` source the `.vol` of the 6th and 7th entries are both written as `50` (expected 40 and 50); the table above records -9.53 at step 50 and -10.70 at step 40 by row order; in the actual code step 40 has no value, so fix `board.c` if needed.
- Vendors not listed in the table (`default`, `demo`, `huipu.desklamp`, `mulinsen.tracksocket`, `docox.mirror`, `lufu.mattress`, `tiankang.mattress`) all use the default curve.

### 5.2 Runtime delivered curve

The cloud or the MCU can deliver a curve over UART `0x0204` (`PROTOCOL_CMD_AUDIO_PARAMS_REQ`); `board_output_set_volume_map()` applies it and persists it to the KV `vol_m`. Three types (`main/hardware/board.h`):

| Type | Value | Payload |
|------|-------|---------|
| `VOLUME_MAP_TYPE_DEFAULT` | 0 | No extra data, falls back to the compile-time curve |
| `VOLUME_MAP_TYPE_LOGARITHMIC_FUNCTION` | 1 | Three int32 big-endian values `max` / `min` / `k` |
| `VOLUME_MAP_TYPE_CUSTOM` | 2 | 11 int32 big-endian dB values (unit 0.01 dB) |

---

## 6. Microphone gain and proximity wake-up threshold

### 6.1 Microphone gain

The default gain is `BOARD_INPUT_DEFAULT_GAIN = 34.0` (`read_init_info()` in [`main.c`](../../main/main.c)), overridable via the KV `mic_g`; the `mic_gain` field of UART `0x0204` is delivered in units of **0.01** (`i_gain / 100.0`), takes effect immediately when non-zero, and is written back to the KV.

### 6.2 Proximity wake-up RMS parameters

The parameters are defined in [`rms_config.c`](../../main/prox_wakeup/rms_config/rms_config.c):

| Branch | `fcun_type` | `param1` | `param2` | `param3` |
|--------|-------------|----------|----------|----------|
| `VENDOR_HUIDA_TOILET` | `RMS_FUNC_TYPE_LINEAR`(1) | 298000 | 49118 | 0 |
| `VENDOR_HUIPU_DESK_LAMP` | `RMS_FUNC_TYPE_LINEAR`(1) | 23000 | 80880 | 0 |
| `VENDOR_MULINSEN_TRACK_SOCKET` | `RMS_FUNC_TYPE_LINEAR`(1) | 17000 | 100165 | 0 |
| Others | `RMS_FUNC_TYPE_LINEAR`(1) | 100000 | 0 | 0 |

Conversion formula (`get_fitting_rms()`, linear only; the parabolic type is "not yet supported by any product" and returns `INVALID_RMS`):

```text
fitted value = param1 * rms + param2 / 100.0
```

That is, `param1` is the slope and `param2` the intercept (unit 0.01). In the log both `param2`/`param3` are printed after `/100.0`.

`rms_config_get_init_enable_state()` returns `true` only for the three branches above, and its sole effect is to make `read_init_info()` default proximity wake-up to **enabled** when reading the KV `nw` (`JOYINSIDE_KV_NEAEBY_WAKEUP`) fails; it does **not** write the KV `mic_r`. At boot, if the KV `mic_r` exists it overrides the compile-time parameters; `mic_r` is written back only when new parameters are delivered via `0x0204`.

---

## 7. Single-turn / multi-turn dialogue

Dialogue behavior is controlled by the KV and cloud properties; **there is no vendor-level "single-turn/multi-turn" default in the code** (the statement in older documentation that "Tongshijie and Haotaitai have full-duplex enabled by default" does not exist in the code; there is no such branch in `read_init_info()`):

| Behavior | Control item | Default | Notes |
|----------|--------------|---------|-------|
| Full-duplex (interruptible) | KV `fd` (`JOYINSIDE_KV_CHAT_FULL_DUPLEX`); cloud property `SRV_JOYINSIDE_PROP_FULL_DUPLEX_ID` (piid 10) | `false` | When disabled, capture stops immediately after ASR `IS_FINAL` (`chat_capture_set(false)`) |
| Continuous dialogue window | KV `pd` (`jOYINSIDE_KV_CHAT_PERSISTENT_DIALOGUE`); cloud property `SRV_JOYINSIDE_PROP_PERSISTENT_DIALOGUE_ID` (piid 11) | 15 seconds | When `persistent_dialogue > 0` a timeout does not exit but keeps waiting for the next turn; `<= 0` is treated as single-turn |
| Dialogue timeout | `CHAT_TIMEOUT` ([`main.c`](../../main/main.c)) | 15 seconds | Overridden to 2 minutes for `VENDOR_XIANGSHAN` (`2*60*1000`) |

The only vendor-specific aspects are: `xiangshan`'s timeout duration, `meiling` not calling `audio_chat_exit()` when receiving the UART stop-playback command (i.e. not voluntarily leaving the dialogue state), and `demo` skipping the periodic full property request. The dialogue behavior of all other vendors is entirely determined by cloud configuration.

---

## 8. New vendor checklist

Taking the addition of an "example vendor `example`" as an example, the following files/directories must be changed together (the first 3 items are required, the rest as needed):

### 8.1 Required items

1. **[`main/Kconfig.projbuild`](../../main/Kconfig.projbuild)**
   - Add the following inside `choice VENDOR_CHOICE`:

     ```text
     config VENDOR_EXAMPLE
         bool "example vendor, wakeup word is nihaodongdong"
         select SR_WN_WN9_NIHAODONGDONG_TTS2
     ```

   - Add a line to the `default` list of `config VOICE_PATH` (placed before the last unconditional `default "voice/default"`):

     ```text
     default "voice/example" if VENDOR_EXAMPLE
     ```

2. **`configs/sdkconfig.vendor.example`** (new file)
   - Use `configs/sdkconfig.vendor.default` as the template, change `CONFIG_VENDOR_DEFAULT=y` to `# CONFIG_VENDOR_DEFAULT is not set` + `CONFIG_VENDOR_EXAMPLE=y`, and confirm:

     ```text
     CONFIG_VOICE_PATH="voice/example"
     ```

   - Other items identical to the default configuration may be omitted; do not repeat the wake word model produced by `select`.

3. **`voice/example/d/` (new voice resource directory)**
   - Provide at least the same 15 wav files as `voice/default/d/`, otherwise the corresponding prompt tones fail to play:

     ```bash
     cp -r voice/default voice/example
     # Replace the wav contents under voice/example/d/ (keep the file names unchanged)
     ```

### 8.2 Optional items (when dedicated behavior is needed)

| File | Change |
|------|--------|
| [`main/hardware/board.c`](../../main/hardware/board.c) | Insert an `#elifdef CONFIG_VENDOR_EXAMPLE` branch (11 dB steps) before the `#else` of `default_volume_maps[]` |
| [`main/prox_wakeup/rms_config/rms_config.c`](../../main/prox_wakeup/rms_config/rms_config.c) | Insert the RMS parameters for `#elifdef CONFIG_VENDOR_EXAMPLE`; to enable proximity wake-up by default, also change `rms_config_get_init_enable_state()` and `rms_config_printf_vendor()` |
| [`main/joyinside/joyinside.c`](../../main/joyinside/joyinside.c) | Add wake word homophone filtering in the ASR text handling (see the `haotaitai`/`tongshijie` branches) |
| [`main/audio/audio.c`](../../main/audio/audio.c) | If EQ or dedicated playback parameters are needed |

> The `#elifdef` chain is ordered: a new branch must be inserted before `#else`, otherwise it never matches; when several branches hold at once only the first one takes effect, so there can be only one `CONFIG_VENDOR_*=y` in a given `sdkconfig`.

### 8.3 Verification

```bash
# Generate and check the configuration
cp configs/sdkconfig.vendor.example sdkconfig.vendor
rm -f sdkconfig sdkconfig.old
idf.py fullclean
idf.py reconfigure
grep -E "CONFIG_VENDOR_EXAMPLE=y|CONFIG_VOICE_PATH=" sdkconfig

# Or use the script to build only this vendor (it verifies the two items above)
python build_all.py --vendor example
```

`build_all.py` additionally verifies that `CONFIG_VENDOR_EXAMPLE=y` really appears in the generated `sdkconfig`, and treats its absence as a failure — this catches two kinds of low-level errors: "forgot to add the option in Kconfig" and "misspelled the vendor name in the override file".

After the build passes, also confirm:

- [ ] The wake word model loads correctly in the boot log (`srmodels` matches `select`)
- [ ] All prompt tones play correctly (`voice/example/d/` matches the playback paths)
- [ ] The volume steps sound as expected (whether the default curve suffices)
- [ ] When proximity wake-up is enabled, the RMS threshold matches the microphone sensitivity
- [ ] Documentation updated: the vendor table in §2 of this document, and the vendor list in [Build and release](build-and-release.md)

### 8.4 Naming and artifact conventions

- A vendor identifier may contain only lowercase letters, digits and `.`; `.` denotes a "vendor + model" subdivision, and `.` is turned into `_` in artifact directory and ZIP names (e.g. `huida.toilet` → `huida_toilet`).
- A newly added `configs/sdkconfig.vendor.*` is picked up automatically by `build_all.sh` and `build_all.py` for batch builds, with no script changes needed.
- The voice directory name need not equal the vendor identifier (`huida.toilet` can reuse `voice/40309`); only `CONFIG_VOICE_PATH` decides what gets packed.

---

## 9. Related documents

- [Build and release](build-and-release.md) — version management, batch builds, merged images and production-line flashing
- [Quick Start](quick-start.md) — basic build and flash flow and console commands
- [Boot and provisioning flow](boot-and-provisioning.md) — power-on initialization, state machine and BLE provisioning
- [UART Protocol Specification](uart-protocol.md) — the `0x0204` audio parameter delivery format
- [Components API](components.md) — the `board` interface and volume curves

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
