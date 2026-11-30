/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdio.h>
#include <stdlib.h>

#include <time.h>
#include "esp_sntp.h"

#include "joyinside_log.h"
#include "joyinside_event.h"

#include "state.h"
#include "joyinside_time.h"
static void ntp_sync_callback(struct timeval *tv)
{

    settimeofday(tv, NULL);

    struct tm timeinfo;
    char strftime_buf[64] = {0x00};    
    localtime_r(&(tv->tv_sec), &timeinfo);
    strftime(strftime_buf, sizeof(strftime_buf), "%c", &timeinfo);
    joyinside_log_info("ntp time : %s  %3d", strftime_buf, tv->tv_usec);

    char cur_time[32] = {0x00};
    joyinside_date_ms_str(cur_time);
    joyinside_log_info("system time : %s", cur_time);

    

    joyinside_set_event(JOYINSIDE_EVENT_NTP_SYNC_SUCCESS);
}


void ntp_init(void)
{
    joyinside_log_info("start ntp time sync...");

    char *ntp_list[] = {
        "ntp4.aliyun.com",
        #if 0
        "ntp1.ntp.td.cn",
        "ntp2.ntp.td.cn", 
        "ntp3.ntp.td.cn",
        "ntp1.unicomtime.com", 
        "ntp2.unicomtime.com", 
        "ntp3.unicomtime.com",
        "ntp1.eas.ihost.com", 
        "ntp2.eas.ihost.com", 
        "ntp3.eas.ihost.com",
        "ntp1.cstnet.cn", 
        "ntp2.cstnet.cn", 
        "ntp3.cstnet.cn",
        "ntp.aliyun.com",
        "cn.pool.ntp.org",
        "ntp.ntsc.ac.cn",
        "time.ntsc.ac.cn",
        "s1b.time.edu.cn",
        "ntp.ustc.edu.cn",
        "ntp.tuna.tsinghua.edu.cn",
        #endif
    };

    setenv("TZ", "CST-8", 1);
    tzset();
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_set_sync_interval(3600000);  // 1小时

    int i;
    for (i = 0; i < sizeof(ntp_list)/sizeof(char *); i++) {
        joyinside_log_debug("Set %d ntp server: %s", i, ntp_list[i]);
        esp_sntp_setservername(i, ntp_list[i]);
    }
    esp_sntp_set_time_sync_notification_cb(ntp_sync_callback);
    esp_sntp_set_sync_mode(SNTP_SYNC_MODE_SMOOTH);
    esp_sntp_init();
}

void ntp_restart(void)
{
    esp_sntp_restart();
}