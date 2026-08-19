/*
 * joyinside_json_dump.h — dev/diagnostic printer for complete WS JSON frames
 * (Xiot + Joyinside).
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Dump one complete WS JSON frame unchanged.
 *
 * @param tag   log tag (also the per-tag level filter key)
 * @param json  NUL-terminated JSON text (not modified)
 */
void joyinside_json_dump(const char *tag, const char *json);

#ifdef __cplusplus
}
#endif
