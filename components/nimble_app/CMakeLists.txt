# SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
# SPDX-License-Identifier: GPL-2.0-only
#
# This file is part of the JoyInside ESP32-S3 firmware.
# See the LICENSE and NOTICE files in the project root for details.

idf_component_register(SRCS 
                    "nimble_app.c"
                    "ble_gatt_tls.c" 
                    "gatt_tls/hkdf_sha256.c"       
                    "gatt_tls/jd_gatt_tls.c" 
                    "gatt_tls/lower_tls.c" 
                    "gatt_tls/upper_tls.c" 
                    INCLUDE_DIRS "." "gatt_tls"
                    PRIV_REQUIRES bt joyinside_log mbedtls wifi_manager)
