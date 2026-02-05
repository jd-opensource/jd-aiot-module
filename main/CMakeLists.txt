idf_component_register(
    SRCS
        "main.c"
        "voice.c"
        "global.c"
        "ws_params.c"
        "hmac_signature.c"
        "timestamp_calc.c"

        "xiot_cloud/cloud.c"
        "xiot_cloud/property_notify.c"
        "xiot_cloud/resource_download.c"

        "uart_protocol/uart_handler.c"
        "uart_protocol/protocol.c"
        "uart_protocol/spec_protocol.c"
        "uart_protocol/xmodem_ota.c"
        "uart_protocol/Factory/uart_factory.c"
        
        "ota/ota.c"

        "http_auth/color_request.c"
        "http_auth/config_login.c"

        "state_machine/app_event_handlers.c"
        "state_machine/event_handler.c"
        
        "scheduler/timer_scheduler.c"
        "scheduler/air_conditioner_timer.c"
    INCLUDE_DIRS 
        "." 
        "include" 
        "http_auth"
        "xiot_cloud"
        "uart_protocol" 
        "uart_protocol/Factory"
        "ota"
        "scheduler"
        "state_machine"        
)
