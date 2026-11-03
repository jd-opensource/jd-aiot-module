/* AI 对话、有声书和保活事件的出站接口。 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

void ai_outbound_mid_rotate(void);

bool ai_outbound_config_missing_mcp(void);

esp_err_t ai_outbound_config_send(void);

esp_err_t ai_outbound_send_interrupt(void);

esp_err_t ai_outbound_text_to_speech(const char *text);

esp_err_t ai_outbound_book_play(const char *book_id, const char *chapter_id);

esp_err_t ai_outbound_book_stop(const char *book_id, const char *chapter_id, int progress, bool finish);

esp_err_t ai_outbound_book_ping(void);

#ifdef __cplusplus
}
#endif
