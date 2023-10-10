cmake_minimum_required(VERSION 3.5)

if (NOT RELEASE)
	add_definitions("-g -O0")
endif()

project(xcp_client C)

set(PROJECT_DIR ${CMAKE_CURRENT_LIST_DIR})

add_subdirectory(thirdparty/mbedtls)
add_subdirectory(thirdparty/cJSON)
add_subdirectory(thirdparty/ed25519)
add_subdirectory(thirdparty/curve25519)

include_directories(${PROJECT_DIR}/thirdparty/mbedtls/include)
add_subdirectory(thirdparty/socket)

include_directories(${PROJECT_DIR}/thirdparty/ed25519/src)
include_directories(${PROJECT_DIR}/thirdparty/cJSON)
include_directories(${PROJECT_DIR}/thirdparty/socket)
include_directories(${PROJECT_DIR}/thirdparty/curve25519/include)

add_subdirectory(src)
