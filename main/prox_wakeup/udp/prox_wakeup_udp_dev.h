/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef PROX_WAKEUP_UDP_DEV_H
#define PROX_WAKEUP_UDP_DEV_H

#include <stdint.h>

typedef struct prox_wakeup_udp_dev {
    struct prox_wakeup_udp_dev *next;
    char *ip_addr;
    uint8_t priority;
    int32_t rms;
} prox_wakeup_udp_dev_t;

/** Add one udp device to list.
  * @param [in] ip_addr IP address of device.
  * @param [in] priority Priority of device.
  * @param [in] rms RMS of device.
  * @returns Pointer to device. 
  */
prox_wakeup_udp_dev_t *prox_wakeup_udp_dev_add(const char *ip_addr, uint8_t priority, int32_t rms);

/** Foreach all device and call func.
  * @param [in] func Call function to each device.
  * @param [in] arg Argument to passed to func. 
  */
void prox_wakeup_udp_dev_foreach(void (*func)(prox_wakeup_udp_dev_t *dev, void *arg), void *arg);

/** Delete all devices.
  * @param none
  */
void prox_wakeup_udp_dev_del_all(void);

/** Get number of devices in list.
  * @param none
  * @returns Number of devices in list.
  */
int prox_wakeup_udp_dev_get_cnt(void);

/** Init of udp device list.
  * @param none
  * @returns 0: success, others: failure.
  */
int prox_wakeup_udp_dev_init(void);

/** Deinit of udp device list.
  * @param none
  * @returns 0: success, others: failure.
  */
int prox_wakeup_udp_dev_deinit(void);

#endif