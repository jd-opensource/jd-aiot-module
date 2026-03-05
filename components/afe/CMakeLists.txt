idf_component_register(SRCS "afe.c"
                        INCLUDE_DIRS "."
                        REQUIRES joyinside_util joyinside_log esp-sr sr_ringbuf main)
