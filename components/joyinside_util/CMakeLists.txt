idf_component_register(SRCS "joyinside_kv.c"
                            "joyinside_event.c"
                            "joyinside_time.c"
                        INCLUDE_DIRS "."
                        REQUIRES joyinside_log nvs_flash)
