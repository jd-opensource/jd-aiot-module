idf_component_register(SRCS "ota.c"
                        INCLUDE_DIRS "."
                        REQUIRES joyinside_log joyinside_util joyinside_socket mbedtls app_update)
