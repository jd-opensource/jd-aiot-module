#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t ai_offline_keyword_init(void);
void ai_offline_keyword_on_wake(bool offline);

#ifdef __cplusplus
}
#endif
