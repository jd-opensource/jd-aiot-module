# joyinside ESP32-S3 firmware (clean-room rewrite)
#
# Top-level project file. Must include IDF's project.cmake before project().

cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Components are grouped into layered subdirectories (core/driver/net/service/lib)
# for readability. ESP-IDF resolves components by name, not path, so REQUIRES in
# each component and in main/ stay unchanged — only these search roots are needed.
set(EXTRA_COMPONENT_DIRS
    "components/core"
    "components/driver"
    "components/net"
    "components/service"
    "components/lib"
)

project(joyinside-demo)

# Voice prompt SPIFFS image: built from voice/default_mp3 into the "voice" partition.
spiffs_create_partition_image(voice voice/default_mp3 FLASH_IN_PROJECT)
