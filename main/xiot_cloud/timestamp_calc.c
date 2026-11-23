/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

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
static joyinside_timer_t *sync_timer = NULL;

#define TIME_SYNC_TIMEOUT           (120 * 60 * 1000)   // 2 hour
#define NTP_UNIX_OFFSET             2208988800UL

static uint64_t unix_to_ntp(uint32_t unix_sec, uint32_t usec)
{
    uint64_t ntp = ((uint64_t)(unix_sec + NTP_UNIX_OFFSET) << 32)
                 | ((uint64_t)usec << 32) / 1000000;
    return ntp;
}
static void timestamp_request(joyinside_timer_t *timer, void *p)
{
    if (get_xcp_client_ctx() == NULL) {
        return;
    }

    struct timeval tv;
    gettimeofday(&tv, NULL);
    cli_tx_time = unix_to_ntp(tv.tv_sec, tv.tv_usec);

    char id[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), id);
    char timestamp_str[16];
    snprintf(timestamp_str, sizeof(timestamp_str), "%016llx", (unsigned long long)cli_tx_time);
    joyinside_log_debug("time: %s", timestamp_str);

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
    struct timeval tv;
    gettimeofday(&tv, NULL);
    uint64_t cli_rx_time = unix_to_ntp(tv.tv_sec, tv.tv_usec);

    uint64_t offset = ((receive - cli_tx_time) + (transmit - cli_rx_time)) / 2;
    uint64_t timestamp_ntp = cli_rx_time - offset;
    joyinside_log_debug("offset: %llu, timestamp: %llu", offset, timestamp_ntp);
    cli_tx_time = 0;
    return timestamp_set(timestamp_ntp);
}

int timestamp_set(uint64_t timestamp)
{
    uint32_t ntp_sec = (uint32_t)(timestamp >> 32);
    uint32_t ntp_frac = (uint32_t)(timestamp & 0xFFFFFFFF);
    struct timeval tv = {
        .tv_sec = ntp_sec - NTP_UNIX_OFFSET,
        .tv_usec = ((uint64_t)ntp_frac * 1000000ULL) >> 32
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
