#ifndef __VOICE_H__
#define __VOICE_H__

#include <stdint.h>
#include <ctype.h>

#define RING_BUF_SIZE                   16000
#define TOTAL_SAMPLES                   500
#define VOICE_GATT_DATA_LEN             200

#define VOICE_GATT_END_DATA             "audio finish"
#define VOICE_GATT_END_DATA_LEN         12

typedef enum {
    VOICE_GATT_BIND_REQUEST = 1,
    VOICE_GATT_BING_RESPONSE,
    VOICE_GATT_DATA_REPORT,
    VOICE_GATT_END_REPORT
} voice_notify_type_t;

typedef struct {
    uint16_t len;
    voice_notify_type_t type;
    uint8_t *data;
} voice_notify_prop_t;

void voice_notify_handler(uint16_t conn_handle, uint16_t char_handle, 
                                    const uint8_t *data, uint16_t len);

void audio_consumer_task(void *pv_parameters);

void voice_process_handler(void);

#endif