cmake_minimum_required(VERSION 3.5)

if (NOT RELEASE)
	add_definitions("-g -O0")
endif()

project(xcp_client C)

set(PROJECT_DIR ${CMAKE_CURRENT_LIST_DIR})

add_subdirectory(thirdparty/mbedtls)
add_subdirectory(thirdparty/cJSON)
add_subdirectory(thirdparty/ed25519)

include_directories(${PROJECT_DIR}/thirdparty/mbedtls/include)
include_directories(${PROJECT_DIR}/thirdparty/ed25519/src)
include_directories(${PROJECT_DIR}/thirdparty/cJSON)

add_subdirectory(src)
