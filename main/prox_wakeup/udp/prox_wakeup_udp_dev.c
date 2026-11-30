/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <string.h>
#include <stdlib.h>
#include "utlist.h"
#include "joyinside_log.h"
#include "joyinside_mutex.h"
#include "prox_wakeup_udp_dev.h"

static joyinside_mutex_t *dev_mutex;
static prox_wakeup_udp_dev_t *prox_udp_dev_list;

static inline void append_prox_dev(prox_wakeup_udp_dev_t *dev)
{
    LL_APPEND(prox_udp_dev_list, dev);
}

static inline prox_wakeup_udp_dev_t *find_prox_dev(const char *ip_addr)
{
    prox_wakeup_udp_dev_t *dev, *tmp;
    LL_FOREACH_SAFE(prox_udp_dev_list, dev, tmp)
    {
        if (strcmp(dev->ip_addr, ip_addr) == 0) {
            return dev;
        }
    }
    return NULL;
}

static inline void del_prox_dev(prox_wakeup_udp_dev_t *dev)
{
    LL_DELETE(prox_udp_dev_list, dev);
    free(dev->ip_addr);
    free(dev);
}

prox_wakeup_udp_dev_t *prox_wakeup_udp_dev_add(const char *ip_addr, uint8_t priority, int32_t rms)
{
    prox_wakeup_udp_dev_t *dev = NULL;

    joyinside_mutex_lock(dev_mutex);

    uint8_t len = strlen(ip_addr);
    if (len == 0) {
        joyinside_log_err("invalid ip addr\n");
        goto exit;
    }

    dev = find_prox_dev(ip_addr);
    if (!dev) {
        dev = malloc(sizeof(prox_wakeup_udp_dev_t));
        if (!dev) {
            joyinside_log_err("malloc prox udp dev failed\n");
            goto exit;
        }
        memset(dev, 0, sizeof(prox_wakeup_udp_dev_t));

        dev->ip_addr = (char*)malloc(len + 1);
        if (!dev->ip_addr) {
            free(dev);
            dev = NULL;
            joyinside_log_err("malloc ip addr failed\n");
            goto exit;
        }
        strncpy(dev->ip_addr, ip_addr, len);
        dev->ip_addr[len] = '\0';

        append_prox_dev(dev);
        joyinside_log_info("add new wakeup udp dev, pri:%d, rms:%d, ip_addr:%s\n", priority, rms, ip_addr);
    }

    dev->priority = priority;
    dev->rms = rms;

exit:
    joyinside_mutex_unlock(dev_mutex);
    return dev;
}

void prox_wakeup_udp_dev_foreach(void (*func)(prox_wakeup_udp_dev_t *dev, void *arg), void *arg)
{
    joyinside_mutex_lock(dev_mutex);

    prox_wakeup_udp_dev_t *dev, *tmp;
    LL_FOREACH_SAFE(prox_udp_dev_list, dev, tmp)
    {
        func(dev, arg);
    }

    joyinside_mutex_unlock(dev_mutex);
}

void prox_wakeup_udp_dev_del_all(void)
{
    joyinside_mutex_lock(dev_mutex);

    prox_wakeup_udp_dev_t *dev, *tmp;
    LL_FOREACH_SAFE(prox_udp_dev_list, dev, tmp)
    {
        joyinside_log_info("del wakeup udp dev, ip_addr:%s\n", dev->ip_addr);
        del_prox_dev(dev);
    }
    prox_udp_dev_list = NULL;

    joyinside_mutex_unlock(dev_mutex);
}

int prox_wakeup_udp_dev_get_cnt(void)
{
    joyinside_mutex_lock(dev_mutex);

    int count = 0;
    prox_wakeup_udp_dev_t *dev;
    LL_COUNT(prox_udp_dev_list, dev, count);

    joyinside_mutex_unlock(dev_mutex);

    return count;
}

int prox_wakeup_udp_dev_init(void)
{
    dev_mutex = joyinside_mutex_create();
    if (!dev_mutex) {
        joyinside_log_err("Create dev muetx failed.\n");
        return -1;
    }
    return 0;
}

int prox_wakeup_udp_dev_deinit(void)
{
    if (dev_mutex) {
        prox_wakeup_udp_dev_del_all();
        joyinside_mutex_destory(dev_mutex);
        dev_mutex = NULL;
    }
    return 0;
}
