# SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
# SPDX-License-Identifier: GPL-2.0-only
#
# This file is part of the JoyInside ESP32-S3 firmware.
# See the LICENSE and NOTICE files in the project root for details.

cmake_minimum_required(VERSION 3.5)

project (hal_socket)

set(SOURCES
    hal_log.c
    hal_http.c
    hal_network.c
    hal_tcp.c
    hal_tls.c
    hal_websocket.c
    hal_udp.c
    url_parse.c
)

add_library(hal_socket STATIC ${SOURCES})
