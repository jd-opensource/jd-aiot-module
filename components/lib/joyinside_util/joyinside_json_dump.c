#include "joyinside_json_dump.h"

#include "joyinside_log.h"

void joyinside_json_dump(const char *tag, const char *json)
{
    if (!tag || !json) {
        return;
    }
    joyinside_log_write_raw(JOYINSIDE_LOG_LEVEL_INFO, tag, json, -1);
}
