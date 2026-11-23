/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef _COLOR_REQUEST_H
#define _COLOR_REQUEST_H

#include "joyinside_err.h"

typedef int (*color_params_response_func)(unsigned char *response, int len, void *user_ptr);

joyinside_err_t color_default_request(char *url, char *body, color_params_response_func response_func, void *user_ptr);

#endif

