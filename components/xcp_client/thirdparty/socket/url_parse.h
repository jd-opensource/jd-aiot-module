/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __URL_PARSE_H__
#define __URL_PARSE_H__

int url_parse(const char *url, char *scheme, int max_scheme_len, char *host, int max_host_len, int *port, char *path, int max_path_len);

#endif
