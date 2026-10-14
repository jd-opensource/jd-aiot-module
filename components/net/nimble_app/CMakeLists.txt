idf_component_register(SRCS 
                    "nimble_app.c"
                    "nimble_gatt_tls.c" 
                    "gatt_tls/hkdf_sha256.c"       
                    "gatt_tls/jd_gatt_tls.c" 
                    "gatt_tls/lower_tls.c" 
                    "gatt_tls/upper_tls.c" 
                    INCLUDE_DIRS "." "gatt_tls"
                    PRIV_REQUIRES bt joyinside_log mbedtls wifi_manager)
