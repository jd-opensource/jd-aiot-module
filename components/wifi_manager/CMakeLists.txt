idf_component_register(SRCS "wifi_manager.c"
                    INCLUDE_DIRS "."
                    PRIV_REQUIRES hal_log esp_wifi esp_timer dev_info hal_kv_db)
