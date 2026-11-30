# SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
# SPDX-License-Identifier: GPL-2.0-only
#
# This file is part of the JoyInside ESP32-S3 firmware.
# See the LICENSE and NOTICE files in the project root for details.

# The following lines of boilerplate have to be in your project's CMakeLists
# in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.5)

set(SDKCONFIG_DEFAULTS
    "${CMAKE_SOURCE_DIR}/sdkconfig.defaults"
    "${CMAKE_SOURCE_DIR}/sdkconfig.vendor"
)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

if (NOT RELEASE)
  add_definitions("-g -O0")
endif()

add_compile_options("-Wno-format")
add_compile_options("-Wno-unused-label")

project(joyinside-demo)

spiffs_create_partition_image(voice ${CONFIG_VOICE_PATH} FLASH_IN_PROJECT)

