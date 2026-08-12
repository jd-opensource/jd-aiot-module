/*
 * joyinside_json_dump.c — see header. Text walker: no cJSON parse, so a partial
 * or oversized frame still prints. Sensitive-key values are masked to "***"
 * after their first sighting (values cached in a small round-robin table).
 *
 * Thread safety: concurrent dump calls share the value table; a torn read only
 * ever re-prints a value in full (never crashes, never leaks). Frame content
 * itself is only ever read, never written.
 */

#include "joyinside_json_dump.h"

#include <stdbool.h>
#include <string.h>

#include "joyinside_log.h"
#include "esp_log_level.h"

#include "app_mem.h"

/* Sensitive keys whose VALUES get masked-on-repeat. Wire keys differ between
   Xiot and Joyinside, so list both sets. */
static const char *const k_mask_keys[] = {
    "mid", "roundId", "sessionId", "id", "did", "requestId",
    "deviceToken", "accessKey", "botid", "botId",
};

#define VAL_CACHE_MAX   24          /* cached distinct values before eviction */
#define VAL_MAX_LEN     96          /* only values <= this are cached/masked */
#define MASK_MIN_LEN    8           /* shorter values are low-signal; show always */

static char s_val_cache[VAL_CACHE_MAX][VAL_MAX_LEN + 1];
static int  s_val_count;            /* entries populated so far (<= VAL_CACHE_MAX) */
static int  s_val_next;             /* round-robin eviction cursor once full */

/* True if the byte range [k, k+klen) is one of k_mask_keys. */
static bool key_is_masked(const char *k, int klen)
{
    for (size_t i = 0; i < sizeof(k_mask_keys) / sizeof(k_mask_keys[0]); i++) {
        const char *mk = k_mask_keys[i];
        if ((int)strlen(mk) == klen && memcmp(k, mk, klen) == 0) {
            return true;
        }
    }
    return false;
}

/* Look up `val` in the cache. If present -> already seen (mask it). If absent
   and eligible -> cache it and show in full this once. Returns true to mask. */
static bool value_seen_before(const char *val, int vlen)
{
    if (vlen < MASK_MIN_LEN || vlen > VAL_MAX_LEN) {
        return false;   /* too short to bother, or too long to cache: always show */
    }
    for (int i = 0; i < s_val_count; i++) {
        if (strncmp(s_val_cache[i], val, vlen) == 0 && s_val_cache[i][vlen] == '\0') {
            return true;
        }
    }
    /* First sighting: record it (round-robin once full), show in full. */
    int slot = (s_val_count < VAL_CACHE_MAX) ? s_val_count++ : (s_val_next++ % VAL_CACHE_MAX);
    memcpy(s_val_cache[slot], val, vlen);
    s_val_cache[slot][vlen] = '\0';
    return false;
}

/* Copy `json` into a fresh buffer, collapsing repeat sensitive values to "***".
   Output is compact (a masked value never pads, so the frame re-reads as valid
   JSON). Returns the masked copy (caller frees) or NULL on OOM. */
static char *mask_build(const char *json, int len)
{
    char *out = (char *)app_mem_alloc_psram((size_t)len + 1);
    if (!out) {
        return NULL;
    }
    int w = 0;   /* write cursor into out */

    for (int i = 0; i < len; i++) {
        if (json[i] != '"') {
            out[w++] = json[i];
            continue;
        }
        int kstart = i + 1;
        int kend = kstart;
        while (kend < len && json[kend] != '"') {
            kend++;
        }
        if (kend >= len || !key_is_masked(json + kstart, kend - kstart)) {
            out[w++] = json[i];   /* not a masked key: copy the quote, keep scanning */
            continue;
        }
        /* Expect :" then the value's opening quote. */
        int p = kend + 1;
        if (p >= len || json[p] != ':') {
            out[w++] = json[i];
            continue;
        }
        p++;
        if (p >= len || json[p] != '"') {
            out[w++] = json[i];
            continue;   /* non-string value (number/bool/null): leave as-is */
        }
        int vstart = p + 1;
        int vend = vstart;
        while (vend < len && json[vend] != '"') {
            if (json[vend] == '\\' && vend + 1 < len) {
                vend++;   /* skip escaped char so an escaped quote isn't the terminator */
            }
            vend++;
        }
        if (vend >= len) {
            break;   /* truncated frame: flush the rest verbatim below */
        }
        /* Matched a masked key with a string value: copy "key":" then the value
           (full on first sighting, "***" on repeat), then resume after it. */
        memcpy(out + w, json + i, vstart - i);
        w += vstart - i;
        if (value_seen_before(json + vstart, vend - vstart)) {
            out[w++] = '*';
            out[w++] = '*';
            out[w++] = '*';
        } else {
            memcpy(out + w, json + vstart, vend - vstart);
            w += vend - vstart;
        }
        i = vend - 1;   /* -1: the loop's i++ lands on the closing quote, copied next */
    }
    out[w] = '\0';
    return out;
}

void joyinside_json_dump(const char *tag, const char *json)
{
    if (!tag || !json) {
        return;
    }
    if (esp_log_level_get(tag) < ESP_LOG_INFO) {
        return;   /* filtered out: skip the alloc + scan entirely */
    }
    char *masked = mask_build(json, (int)strlen(json));
    /* On OOM, fall back to the raw frame: a full frame beats none. */
    joyinside_log_write_raw(JOYINSIDE_LOG_LEVEL_INFO, tag, masked ? masked : json, -1);
    app_mem_free(masked);
}
