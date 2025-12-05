idf_component_register(SRCS "afe.c"
                        INCLUDE_DIRS "."
                        REQUIRES  joyinside_util esp-sr hardware_driver sr_ringbuf joyinside_player)
