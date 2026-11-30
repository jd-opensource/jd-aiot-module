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
#include "prox_wakeup_ble_dev.h"

static prox_wakeup_ble_dev_t *prox_dev_list;

static inline void append_prox_dev(prox_wakeup_ble_dev_t *dev)
{
    LL_APPEND(prox_dev_list, dev);
}

static inline prox_wakeup_ble_dev_t *find_prox_dev(const uint8_t *mac)
{
    prox_wakeup_ble_dev_t *dev, *tmp;
    LL_FOREACH_SAFE(prox_dev_list, dev, tmp)
    {
        if (!memcmp(dev->mac, mac, sizeof(dev->mac))) {
            return dev;
        }
    }
    return NULL;
}

static inline void del_prox_dev(prox_wakeup_ble_dev_t *dev)
{
    LL_DELETE(prox_dev_list, dev);
    free(dev);
}

prox_wakeup_ble_dev_t *prox_wakeup_ble_dev_add(const uint8_t *mac, uint8_t priority, float volume)
{
    prox_wakeup_ble_dev_t *dev = find_prox_dev(mac);
    if (!dev) {
        dev = malloc(sizeof(prox_wakeup_ble_dev_t));
        if (!dev) {
            joyinside_log_err("malloc prox dev failed\n");
            return NULL;
        }
        memset(dev, 0, sizeof(prox_wakeup_ble_dev_t));
        memcpy(dev->mac, mac, sizeof(dev->mac));
        append_prox_dev(dev);
        joyinside_log_info("add new wakeup ble dev, pri:%d, volume:%.2f, mac:%02x:%02x:%02x:%02x:%02x:%02x\n",
                            priority, volume, mac[5], mac[4], mac[3], mac[2], mac[1], mac[0]);
    }

    dev->priority = priority;
    dev->volume = volume;

    return dev;
}

void prox_wakeup_ble_dev_foreach(void (*func)(prox_wakeup_ble_dev_t *dev, void *arg), void *arg)
{
    prox_wakeup_ble_dev_t *dev, *tmp;
    LL_FOREACH_SAFE(prox_dev_list, dev, tmp)
    {
        func(dev, arg);
    }
}

void prox_wakeup_ble_dev_del_all(void)
{
    prox_wakeup_ble_dev_t *dev, *tmp;
    LL_FOREACH_SAFE(prox_dev_list, dev, tmp)
    {
        uint8_t *mac = dev->mac;
        joyinside_log_info("del wakeup ble dev, mac:%02x:%02x:%02x:%02x:%02x:%02x\n", mac[5], mac[4], mac[3], mac[2], mac[1], mac[0]);
        del_prox_dev(dev);
    }
    prox_dev_list = NULL;
}

int prox_wakeup_ble_dev_get_cnt(void)
{
    int count = 0;
    prox_wakeup_ble_dev_t *dev;
    LL_COUNT(prox_dev_list, dev, count);

    return count;
}
