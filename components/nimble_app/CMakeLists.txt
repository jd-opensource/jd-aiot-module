idf_component_register(SRCS 
                    "nimble_app.c" 
                    "nimble_client.c" 
                    "ble_gatt_tls.c" 
                    "gatt_tls/hkdf_sha256.c"       
                    "gatt_tls/aciga_gatt_tls.c" 
                    "gatt_tls/lower_tls.c" 
                    "gatt_tls/upper_tls.c" 
                    # "gatt_tls/ecc_dh.c"
                    INCLUDE_DIRS "." "gatt_tls"
                    PRIV_REQUIRES bt hal_log mbedtls)
