/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef _HMAC_SIGNATURE
#define _HMAC_SIGNATURE

int joyinside_cloud_signature(char *accessKeyID, 
        char *accessKeySecret, 
        char *accessNonce, 
        char *accessTimestamp, 
        char *botId, 
        char hexdigest[33]);

#endif