#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <time.h>
#include <sys/time.h>

#include "joyinside_log.h"
#include "xcp_client.h"
#include "timestamp_calc.h"
#include "joyinside_timer.h"
#include "joyinside_time.h"
#include "cloud.h"

static uint64_t cli_tx_time = 0;
static uint64_t g_time_sync_timer = 0;

static joyinside_timer_t *sync_timer = NULL;

#define TIME_SYNC_TIMEOUT           (120 * 60 * 1000)   // 2 hour

static void timestamp_request(joyinside_timer_t *timer, void *p)
{
    cli_tx_time = joyinside_get_timestamp_ms();

    if (get_xcp_client_ctx() == NULL) {
        return;
    }

    char id[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), id);
    char timestamp_str[24];
    snprintf(timestamp_str, sizeof(timestamp_str), "%llu", (unsigned long long)cli_tx_time);
    
    cJSON *get_timestamp = xiot_get_timestamp_query_iq_create(id, timestamp_str);
    xcp_client_send(get_xcp_client_ctx(), get_timestamp);
    cJSON_Delete(get_timestamp);

    int ret = joyinside_timer_reset(timer, TIME_SYNC_TIMEOUT);
    if (ret != 0) {
        joyinside_log_err("Failed to reset timestamp sync timer");
    }
}

int timestamp_calc(uint64_t receive, uint64_t transmit)
{
    uint64_t cli_rx_time = joyinside_get_timestamp_ms();

    uint64_t offset = ((receive - cli_tx_time) + (transmit - cli_rx_time)) / 2;
    uint64_t timestamp_ms = cli_rx_time - offset;
    joyinside_log_debug("offset: %llu, timestamp: %llu", offset, timestamp_ms);
    cli_tx_time = 0;
    return timestamp_set(timestamp_ms);
}

int timestamp_set(uint64_t timestamp)
{
    struct timeval tv = {
        .tv_sec = timestamp / 1000,
        .tv_usec = (timestamp % 1000) * 1000
    };

    if (settimeofday(&tv, NULL) != 0) {
        joyinside_log_warn("Failed ot set ststem time from timestamp");
        return -1;
    }

    return 0;
}

void time_sync_timer_create(void)
{
    sync_timer = joyinside_timer_create("time_sync_timer", TIME_SYNC_TIMEOUT, timestamp_request, NULL);
}

void time_sync_timer_delete(void)
{
    joyinside_timer_free(sync_timer);
}

