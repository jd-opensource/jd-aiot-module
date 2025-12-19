idf_component_register(SRCS "ws_params.c"
                            "hmac_signature.c"
                            "ws_connect.c"
                            "audio_message.c"
                            "base64.c"
                        INCLUDE_DIRS "."
                        REQUIRES 
                            joyinside_log 
                            joyinside_util 
                            joyinside_socket 
                            joyinside_player 
                            mbedtls 
                            afe 
                            hardware_driver
                            esp-opus
                            cJSON
                       )
