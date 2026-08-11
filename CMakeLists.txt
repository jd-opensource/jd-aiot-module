# The following lines of boilerplate have to be in your project's CMakeLists
# in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.5)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

add_definitions("-DRT_USING_FINSH")

if (NOT RELEASE)
  add_definitions("-g -O0")
endif()

add_compile_options("-Wno-format")
add_compile_options("-Wno-unused-label")

project(joyinside-demo)

spiffs_create_partition_image(voice ${CONFIG_VOICE_PATH} FLASH_IN_PROJECT)

