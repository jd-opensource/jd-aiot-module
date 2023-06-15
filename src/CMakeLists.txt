cmake_minimum_required(VERSION 3.5)

project (xcp)

set(SOURCES
    hal_log.c
    hal_tcp.c
    hal_websocket.c
    xcp_client.c
    xcp_verify_default.c
    xcp_transport.c
    xiot_protocol.c
)

add_library(xcp STATIC ${SOURCES})

add_executable(xcp_demo main.c)

target_link_libraries(xcp_demo
    PRIVATE
        pthread xcp mbedcrypto ed25519 cjson
)
