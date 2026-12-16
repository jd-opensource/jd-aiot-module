# Modifications to esp_cron

This directory contains a **modified** copy of the `esp_cron` component.

| Item | Value |
|------|-------|
| Upstream project | [`bubao/esp_cron`](https://github.com/bubao/esp_cron) (v0.0.7) |
| Based on | [`DavidMora/esp_cron`](https://github.com/DavidMora/esp_cron), which vendors [`staticlibs/ccronexpr`](https://github.com/staticlibs/ccronexpr) |
| Upstream license | Apache License 2.0 (`LICENSE.txt`, `library/ccronexpr/LICENSE.txt`) |
| Modifier | JD.com, Inc. |
| Modification date | 2026 |
| Maintained in | JoyInside ESP32-S3 firmware (`components/esp_cron`) |

## Why this component is vendored

The component is not downloaded from the ESP-IDF Component Registry at build
time. It is kept in the repository so that the firmware can be built offline and
so that the alarm feature can rely on a pinned, reproducible implementation.

## Changes made by JD.com, Inc.

1. **Relocated into the repository.** The component was moved from the Component
   Registry dependency list into `components/esp_cron/` and wired into the
   project build. `idf_component.yml` was added for local metadata only.
2. **Extended cron expression parser (7-field format).** The parser in
   `library/ccronexpr/ccronexpr.c` / `ccronexpr.h` was extended to accept the
   7-field expression format used by `main/cron_alarm.c` (the extra field is
   parsed and evaluated by the alarm scheduler). The public API of `cron_expr`
   parsing remains backward compatible with the upstream 5/6-field forms.
3. **Build integration.** `CMakeLists.txt` and `Kconfig` were adjusted for the
   ESP-IDF component model (`CRON_USE_LOCAL_TIME` definition, `esp_timer`
   dependency, compile options).
4. **Fixed the retrigger loop for exhausted expressions.** When `cron_next()`
   returns `CRON_INVALID_INSTANT` (e.g. a 7-field expression whose fixed year
   has already passed, or an impossible date such as 30 February), the job is
   now detached from the schedule instead of being re-inserted with
   `next_execution = -1`. `cron_job_schedule()` returns `-2` in that case and
   `cron_job_create()` returns a valid but unscheduled job (so callers can
   still destroy it or reload a new expression). Previously `-1` was treated
   as "due now" and the callback was invoked every `MIN_DELAY_US` (1 ms).

Modified files carry a prominent "Modified by JD.com, Inc. in 2026" notice in
their file header, as required by Section 4(b) of the Apache License 2.0.

## Files

| File | Status |
|------|--------|
| `esp_cron.c` | Modified (build integration, local time support) |
| `include/cron.h` | Modified (7-field API surface) |
| `include/esp_cron.h` | Upstream |
| `library/ccronexpr/ccronexpr.c` | Modified (7-field parser) |
| `library/ccronexpr/ccronexpr.h` | Modified (7-field parser) |
| `library/ccronexpr/ccronexpr_test.c` | Upstream (not built) |
| `library/jobs/*` | Upstream |
| `examples/`, `test/` | Upstream (not built) |

## Redistribution

Redistributions of this component, in source or binary form, must retain the
upstream copyright notices and the Apache License 2.0 text. The full license
text is available at [`../../LICENSES/Apache-2.0.txt`](../../LICENSES/Apache-2.0.txt)
and in [`LICENSE.txt`](LICENSE.txt).
