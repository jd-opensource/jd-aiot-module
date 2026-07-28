idf_component_register(SRCS "wifi_manager.c"
                    INCLUDE_DIRS "."
                    REQUIRES esp_wifi esp_event joyinside_util
                    PRIV_REQUIRES esp_netif joyinside_log)
