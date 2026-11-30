# SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
# SPDX-License-Identifier: GPL-2.0-only
#
# This file is part of the JoyInside ESP32-S3 firmware.
# See the LICENSE and NOTICE files in the project root for details.

idf_component_register(SRCS "joyinside_kv.c"
                            "joyinside_event.c"
                            "joyinside_time.c"
                            "joyinside_mutex.c"
                            "joyinside_timer.c"
                        INCLUDE_DIRS "."
                        REQUIRES joyinside_log uthash nvs_flash esp_timer)