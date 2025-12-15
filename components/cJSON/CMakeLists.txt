idf_component_register(SRCS "cJSON.c"
                        INCLUDE_DIRS "."
                        REQUIRES joyinside_log joyinside_util joyinside_socket mbedtls afe)
