# SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
# SPDX-License-Identifier: GPL-2.0-only
#
# This file is part of the JoyInside ESP32-S3 firmware.
# See the LICENSE and NOTICE files in the project root for details.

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

idf_component_register(
    SRCS
        "main.c"
        "joyinside_global.c"
        "ntp.c"
        "ble.c"
        "xiot_cloud/cloud.c"
        "xiot_cloud/color_request.c"
        "xiot_cloud/public_config.c"
        "xiot_cloud/timestamp_calc.c"
        "xiot_cloud/ota_message.c"
        "xiot_cloud/resource_download.c"
        "xiot_cloud/module_spec.c"
        "joyinside/ws_params.c"
        "joyinside/hmac_signature.c"
        #"joyinside/ws_connect.c"
        "joyinside/joyinside.c"
        "joyinside/joyinside_book.c"
        "joyinside/audio_message.c"
        "joyinside/get_params.c"
        "joyinside/jwt.c"
        "joyinside/joyinside_hmac.c"
        "dev_info/dev_info.c"
        "uart_protocol/uart_handler.c"
        "uart_protocol/spec_protocol.c"
        "uart_protocol/protocol.c"
        "uart_protocol/xmodem_ota.c"
        "uart_protocol/Factory/uart_factory.c"
        "scheduler/device_timer.c"
        "scheduler/timer_scheduler.c"
        "hardware/board.c"
        #"opus_encodec_decodec.c"
        "task_monitor.c"
        "lat_probe.c"
        "audio/audio.c"
        "audio/udp_sender.c"
        "prox_wakeup/udp/prox_wakeup_udp.c"
        "prox_wakeup/udp/prox_wakeup_udp_dev.c"
        "prox_wakeup/mic/prox_wakeup_mic.c"
        "prox_wakeup/rms_config/rms_config.c"
        "cron_alarm.c"
        "mp3_stream.c"
        "ota/ota.c"
        "voiceprint/voiceprint_db.c"
        "voiceprint/voiceprint_sync.c"
        "voiceprint/voiceprint_joy.c"
        "voiceprint/voiceprint_mcu.c"
        "voiceprint/voiceprint_xiot.c"
        ${_SRCS}
    INCLUDE_DIRS
        "./"
        "./xiot_cloud/"
        "./dev_info/"
        "./uart_protocol/"
        "./uart_protocol/Factory/"
        "./joyinside"
        "./scheduler"
        "./hardware"
        "./audio"
        "./recorder"
        "../third_party/images"
        "./prox_wakeup/mic/"
        "./prox_wakeup/udp/"
        "./prox_wakeup/rms_config/"
        "./ota/"
        "./voiceprint/"
    EMBED_FILES "alarm.mp3"
)
