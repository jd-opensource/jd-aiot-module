idf_component_register(
    SRCS
        "main.c"
        "wifi_manager.c"
        "hmac_signature.c"
        "app_events.c"
        "global_config.c"
        "dev_info.c"
        "voice.c"
        "uart_protocol/air_controller.c"
        "uart_protocol/uart_handler.c"
    INCLUDE_DIRS 
        "./include" "." "uart_protocol"
)
