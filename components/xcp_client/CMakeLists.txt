cmake_minimum_required(VERSION 3.5)

if(NOT ESP_PLATFORM)

if (NOT RELEASE)
    add_definitions("-g -O0")
endif()

project(xcp_client C)

set(PROJECT_DIR ${CMAKE_CURRENT_LIST_DIR})

#add_subdirectory(thirdparty/mbedtls)
#add_subdirectory(thirdparty/cJSON)
add_subdirectory(thirdparty/ed25519)
add_subdirectory(thirdparty/curve25519)

include_directories(${PROJECT_DIR}/thirdparty/mbedtls/include)
add_subdirectory(thirdparty/socket)

include_directories(${PROJECT_DIR}/thirdparty/ed25519/src)
include_directories(${PROJECT_DIR}/thirdparty/cJSON)
include_directories(${PROJECT_DIR}/thirdparty/socket)
include_directories(${PROJECT_DIR}/thirdparty/curve25519/include)

add_subdirectory(src)

else()

set(SOURCES
    "src/xcp_client.c"
    "src/xcp_verify_default.c"
    "src/xcp_transport.c"
    "src/xiot_protocol.c"
    "src/netconfig.c"
)

set (include_dirs "src")

list(APPEND SOURCES
    "thirdparty/socket/hal_log.c"
    "thirdparty/socket/hal_http.c"
    "thirdparty/socket/hal_network.c"
    "thirdparty/socket/hal_tcp.c"
    "thirdparty/socket/hal_tls.c"
    "thirdparty/socket/hal_websocket.c"
    "thirdparty/socket/hal_udp.c"
    "thirdparty/socket/url_parse.c"
)

list(APPEND include_dirs "thirdparty/socket")

list(APPEND SOURCES
    "thirdparty/ed25519/src/add_scalar.c"
    "thirdparty/ed25519/src/fe.c"
    "thirdparty/ed25519/src/ge.c"
    "thirdparty/ed25519/src/key_exchange.c"
    "thirdparty/ed25519/src/keypair.c"
    "thirdparty/ed25519/src/sc.c"
    "thirdparty/ed25519/src/sha512.c"
    "thirdparty/ed25519/src/sign.c"
    "thirdparty/ed25519/src/verify.c"
)

list(APPEND include_dirs "thirdparty/ed25519/src")

list(APPEND SOURCES
    "thirdparty/curve25519/source/curve25519_dh.c"
    "thirdparty/curve25519/source/curve25519_mehdi.c"
    "thirdparty/curve25519/source/curve25519_order.c"
    "thirdparty/curve25519/source/curve25519_utils.c"
    "thirdparty/curve25519/source/custom_blind.c"
    "thirdparty/curve25519/source/ed25519_sign.c"
    "thirdparty/curve25519/source/ed25519_verify.c"
    "thirdparty/curve25519/source/sha512.c"
)

list(APPEND include_dirs "thirdparty/curve25519/include")


idf_component_register( SRCS
                            ${SOURCES}
                        INCLUDE_DIRS
                            ${include_dirs}
                        REQUIRES
                            pthread json mbedtls
                    )

# Vendored third-party client carried in as-is (ed25519/curve25519/socket HAL +
# JD xiot protocol). It predates this project's -Wall -Werror, so relax -Werror
# for this component only rather than patching vendor sources.
# Vendored third-party client carried in as-is (ed25519/curve25519/socket HAL +
# JD xiot protocol). It predates this project's -Wall -Werror=all; suppress its
# warnings entirely (-w) rather than patching vendor sources. Bare -Wno-error
# does not undo IDF's -Werror=all (that form needs per-warning -Wno-error=).
target_compile_options(${COMPONENT_LIB} PRIVATE -w)

endif()
