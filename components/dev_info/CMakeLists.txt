idf_component_register(SRCS "dev_info.c"
                        INCLUDE_DIRS "."
                        REQUIRES nvs_flash hal_log hal_kv_db)