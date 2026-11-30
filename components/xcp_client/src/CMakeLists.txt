# SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
# SPDX-License-Identifier: GPL-2.0-only
#
# This file is part of the JoyInside ESP32-S3 firmware.
# See the LICENSE and NOTICE files in the project root for details.

cmake_minimum_required(VERSION 3.5)

project (xcp)

set(SOURCES
    xcp_client.c
    xcp_verify_default.c
    xcp_transport.c
    xiot_protocol.c
    netconfig.c
)

add_library(xcp STATIC ${SOURCES})

add_executable(xcp_demo xcp_demo.c)

target_link_libraries(xcp_demo
    PRIVATE
        pthread xcp hal_socket mbedtls mbedcrypto mbedx509 ed25519 cjson curve25519
)
