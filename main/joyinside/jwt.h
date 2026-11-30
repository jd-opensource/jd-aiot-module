/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef _XIOT_JWT_CALCULATION_H
#define _XIOT_JWT_CALCULATION_H

int xiot_jwt_calculation(const char *did, const char *device_token, char *jwt_data);

#endif
