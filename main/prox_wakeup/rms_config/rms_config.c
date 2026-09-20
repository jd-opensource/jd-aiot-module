#include <stdbool.h>
#include "rms_config.h"
#include "joyinside_log.h"

prox_wakeup_rms_params rms_params_used = 
{
#ifdef CONFIG_VENDOR_HUIDA_TOILET
    .fcun_type = RMS_FUNC_TYPE_LINEAR,
    .param1 = 161200,
    .param2 = 61761,
    .param3 = 0
#elifdef CONFIG_VENDOR_HUIPU_DESK_LAMP
    .fcun_type = RMS_FUNC_TYPE_LINEAR,
    .param1 = 24180,
    .param2 = 25914,
    .param3 = 0
#elifdef CONFIG_VENDOR_MULINSEN_TRACK_SOCKET
    .fcun_type = RMS_FUNC_TYPE_LINEAR,
    .param1 = 21080,
    .param2 = 35388,
    .param3 = 0
#else
    .fcun_type = RMS_FUNC_TYPE_LINEAR,
    .param1 = 62000,
    .param2 = -52310,
    .param3 = 0
#endif
};

bool rms_config_get_init_enable_state(void)
{
    bool enable;
#ifdef CONFIG_VENDOR_HUIDA_TOILET
    enable = true;
#elifdef CONFIG_VENDOR_HUIPU_DESK_LAMP
    enable = true;
#elifdef CONFIG_VENDOR_MULINSEN_TRACK_SOCKET
    enable = true;
#else
    enable = false;
#endif    
    return enable;
}

void rms_config_printf_vendor(void)
{
    char *p = NULL;
#ifdef CONFIG_VENDOR_HUIDA_TOILET
    p = "VENDOR_HUIDA_TOILET";
#elifdef CONFIG_VENDOR_HUIPU_DESK_LAMP
    p = "VENDOR_HUIPU_DESK_LAMP";
#elifdef CONFIG_VENDOR_MULINSEN_TRACK_SOCKET
    p = "VENDOR_MULINSEN_TRACK_SOCKET";
#else
    p = "VENDOR_DEFAULT";
#endif
    joyinside_log_info("choose :%s\n", p);
}