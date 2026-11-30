# SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
# SPDX-License-Identifier: GPL-2.0-only
#
# This file is part of the JoyInside ESP32-S3 firmware.
# See the LICENSE and NOTICE files in the project root for details.

idf_component_register(SRCS "wifi_manager.c"
                    INCLUDE_DIRS "."
                    PRIV_REQUIRES esp_wifi joyinside_util main)
