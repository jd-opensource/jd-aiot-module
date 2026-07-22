set(_SRCS "")
if (CONFIG_VENDOR_DEMO) 
    set(_SRCS
		${_SRCS}
        "hardware/botton.c")
endif()

if (CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE)
	set(_SRCS
			${_SRCS}
			"hardware/lcd_nv3002b.c"
			"../third_party/images/demo_rgb565.c")
endif()

if (CONFIG_JOYINSIDE_LCD_CO5300_ENABLE)
	set(_SRCS
			${_SRCS}
			"hardware/display_co5300.c")
endif()


idf_component_register(
    SRCS
        "main.c"
        "ntp.c"
        "ble.c"
        "xiot_cloud/cloud.c"
        "xiot_cloud/color_request.c"
        "xiot_cloud/public_config.c"
        "xiot_cloud/timestamp_calc.c"
        "xiot_cloud/ota_message.c"
        "xiot_cloud/resource_download.c"
        "xiot_cloud/property_notify.c"
        "joyinside_ai_cloud/ws_params.c"
        "joyinside_ai_cloud/hmac_signature.c"
        #"joyinside_ai_cloud/ws_connect.c"
        "joyinside_ai_cloud/joyinside.c"
        "joyinside_ai_cloud/joyinside_book.c"
        "joyinside_ai_cloud/audio_message.c"
        "joyinside_ai_cloud/http_util.c"
        "joyinside_ai_cloud/get_params.c"
        "joyinside_ai_cloud/jwt.c"
        "joyinside_ai_cloud/joyinside_hmac.c"
        "dev_info/dev_info.c"
        "uart_protocol/uart_handler.c"
        "uart_protocol/spec_protocol.c"
        "uart_protocol/protocol.c"
        "uart_protocol/xmodem_ota.c"
        "uart_protocol/cias_uart_codec.c"
        "uart_protocol/cias_ota.c"
        "uart_protocol/Factory/uart_factory.c"
        "scheduler/device_timer.c"
        "scheduler/timer_scheduler.c"
        "task_monitor.c"
        "audio/audio.c"
        ${_SRCS}
    INCLUDE_DIRS
        "./"
        "./xiot_cloud/"
        "./dev_info/"
        "./uart_protocol/"
        "./uart_protocol/Factory/"
        "./joyinside_ai_cloud"
        "./scheduler"
        "./audio"
        "./hardware"
        "../third_party/images"
)
