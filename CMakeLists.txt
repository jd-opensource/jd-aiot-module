# The following lines of boilerplate have to be in your project's CMakeLists
# in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.5)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

if(${IDF_VERSION_MAJOR} EQUAL 5)
  add_definitions("-DIDF_VERSION_5")
endif()

set(EXTRA_COMPONENT_DIRS components)

if (NOT RELEASE)
  add_definitions("-g -O0")
endif()

add_definitions("-DUSE_ESP32")
add_compile_options(-fdiagnostics-color=always)

project(components)
