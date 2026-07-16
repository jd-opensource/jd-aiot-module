idf_component_register(SRCS "ota.c"
                        INCLUDE_DIRS "."
                        REQUIRES joyinside_log joyinside_util xcp_client mbedtls app_update esp_http_client)
