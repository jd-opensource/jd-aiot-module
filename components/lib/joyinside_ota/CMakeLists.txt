idf_component_register(SRCS "joyinside_ota.c"
                        INCLUDE_DIRS "."
                        REQUIRES joyinside_log joyinside_util app_core app_update esp_partition esp_http_client esp-tls mbedtls)
