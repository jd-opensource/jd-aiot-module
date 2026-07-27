idf_component_register(SRCS "joyinside_kv.c"
                            "joyinside_event.c"
                            "joyinside_time.c"
                            "joyinside_mutex.c"
                            "joyinside_timer.c"
                            "joyinside_hmac.c"
                            "joyinside_jwt.c"
                        INCLUDE_DIRS "."
                        REQUIRES joyinside_log uthash nvs_flash esp_timer mbedtls)