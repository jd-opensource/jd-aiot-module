idf_component_register(
    SRCS "src/svc_audio_record.c"
    INCLUDE_DIRS "include"
    REQUIRES
        app_core
        drv_us673
        svc_ai_cloud
        svc_iot_cloud
        wifi_manager
        joyinside_log
        esp_http_server
        esp_http_client
        mbedtls
        json
)
