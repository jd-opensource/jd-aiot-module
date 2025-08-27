idf_component_register(
    SRCS
        "main.c"
        "wifi_manager.c"
        "hmac_signature.c"
        "websocket_client.c"
        "ws_params.c"
        "app_events.c"
        "jd_voice.c"
        "gatt_client.c"
        "global_config.c"
        "ble_client_globals.c"
        "ble_gap_handler.c" 
        "ble_gatt_client.c" 
        "ws_protocol.c"
        "ring_buf.c"
    INCLUDE_DIRS 
        "../include"
)

# 证书已移至 certificates.h