idf_component_register(SRCS "joyinside_kv.c"
                            "joyinside_time.c"
                            "joyinside_mutex.c"
                            "joyinside_timer.c"
                            "joyinside_hmac.c"
                            "joyinside_jwt.c"
                            "joyinside_json_dump.c"
                        INCLUDE_DIRS "."
                        REQUIRES joyinside_log app_core uthash nvs_flash esp_timer mbedtls)