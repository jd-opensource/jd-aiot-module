
set(JOYINSIDE_SOCKET_SOURCES
    joyinside_http.c
    joyinside_network.c
    joyinside_tcp.c
    joyinside_tls.c
    joyinside_websocket.c
    joyinside_hmac.c
    joyinside_udp.c
    url_parse.c
)

#add_library(joyinside_socket STATIC ${JOYINSIDE_SOCKET_SOURCES})


idf_component_register(SRCS ${JOYINSIDE_SOCKET_SOURCES}
                        INCLUDE_DIRS "."
                        REQUIRES joyinside_log mbedtls)
