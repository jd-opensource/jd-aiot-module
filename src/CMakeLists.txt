cmake_minimum_required(VERSION 3.5)

project (xcp)

set(SOURCES
    xcp_client.c
    xcp_mem.c
    xcp_verify_default.c
    xcp_cert_request.c
    xcp_transport.c
    xcp_ws.c
    xcp_http.c
    xiot_protocol.c
    netconfig.c
)

add_library(xcp STATIC ${SOURCES})

add_executable(xcp_demo xcp_demo.c)

target_link_libraries(xcp_demo
    PRIVATE
        pthread xcp hal_socket mbedtls mbedcrypto mbedx509 ed25519 cjson curve25519
)
