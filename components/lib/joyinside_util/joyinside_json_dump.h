/*
 * joyinside_json_dump.h — dev/diagnostic printer for WS JSON frames
 * (Xiot + Joyinside).
 *
 * Prints a frame in full (no 256B clamp) and masks values that repeat across
 * frames: the first sighting of a long-id/secret value is shown, later repeats
 * are replaced by "***" so the wire log stays readable. Dev-only; always-on.
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Dump one WS JSON frame, complete + repeat-masked.
 *
 * @param tag   log tag (also the per-tag level filter key)
 * @param json  NUL-terminated JSON text (not modified)
 */
void joyinside_json_dump(const char *tag, const char *json);

#ifdef __cplusplus
}
#endif
