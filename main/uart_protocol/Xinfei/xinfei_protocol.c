#include <string.h>
#include <stdlib.h>
#include <sys/time.h>

#include "esp_system.h"
#include "esp_timer.h"

#include "global.h"
#include "hal_log.h"
#include "cloud.h"
#include "xcp_client.h"
#include "object_model.h"
#include "xinfei_protocol.h"

#define XINFEI_MODE_STATUS_COLD 0
#define XINFEI_MODE_STATUS_HEAT 1

// static const uint8_t IR_HEADER[5] = {0x23, 0xCB, 0x26, 0x01, 0x00};

typedef struct 
{
    uint8_t temp;
    uint8_t fan_level;
    uint8_t swing_vert;
} xinfei_mode_status_t;

static xinfei_mode_status_t g_xinfei_mode_status[5] = {
    {0x23, 0x00, 0x00},
    {0x23, 0x00, 0x00},
    {0x23, 0x00, 0x00},
    {0x23, 0x05, 0x00},
    {0x23, 0x00, 0x00}
};

static uint8_t g_target_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
static uint8_t g_current_protocol[XF_PROTOCOL_BYTE_MAX] = {0};

// 辅助函数：发送单个属性变更消息
static void xinfei_send_property_change(uint16_t piid, xiot_prop_val_t *val)
{
    if (get_xcp_client_ctx() == NULL) {
        return;
    }
    
    xiot_prop_info_t info = {0};
    info.did = global_did_get();
    info.siid = AC_SRV_CONTROL;
    info.piid = piid;
    
    char ids[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    cJSON *result = xiot_property_change_message_create(ids, &info, val, 1);
    if (result != NULL) {
        xcp_client_send(get_xcp_client_ctx(), result);
        cJSON_Delete(result);
    }
}

static void xinfei_parse_remote_protocol(int number, uint8_t byte, uint8_t protocol_byte)
{
    switch (number) {
    case XF_PROTOCOL_BYTE_5:
        if (byte != 0) {
            if (byte & UART_CMD_POWER) {
                xiot_prop_val_t val = {0};
                val.u = (protocol_byte & UART_CMD_POWER) ? true : false;
                val.type = XIOT_PROPERTY_TYPE_BOOL;
                xinfei_send_property_change(AC_PIID_POWER, &val);
            }
            if (byte & UART_CMD_DISPLAY) {
                xiot_prop_val_t val = {0};
                val.u = (protocol_byte & UART_CMD_DISPLAY) ? true : false;
                val.type = XIOT_PROPERTY_TYPE_BOOL;
                xinfei_send_property_change(AC_PIID_DIGITAL_DISPLAY, &val);
            }
            if (byte & UART_CMD_ECO_MODE) {
                xiot_prop_val_t val = {0};
                val.u = (protocol_byte & UART_CMD_ECO_MODE) ? true : false;
                val.type = XIOT_PROPERTY_TYPE_BOOL;
                xinfei_send_property_change(AC_PIID_ECO, &val);
            }
        }
        break;
    case XF_PROTOCOL_BYTE_6:
        if (byte != 0) {
            if (byte & UART_CMD_HEALTH) {
                xiot_prop_val_t val = {0};
                val.u = (protocol_byte & UART_CMD_HEALTH) ? true : false;
                val.type = XIOT_PROPERTY_TYPE_BOOL;
                // xinfei_send_property_change(AC_PIID_CLEAN, &val);
            }
            if (byte & UART_CMD_STRONG) {
                xiot_prop_val_t val = {0};
                val.u = (protocol_byte & UART_CMD_STRONG) ? true : false;
                val.type = XIOT_PROPERTY_TYPE_BOOL;
                xinfei_send_property_change(AC_PIID_STRONG, &val);
            }
            if (byte & UART_CMD_MODE) {
                xiot_prop_val_t val = {0};
                val.u = (ac_mode_t)(protocol_byte & UART_CMD_MODE);
                val.type = XIOT_PROPERTY_TYPE_UINT8;
                xinfei_send_property_change(AC_PIID_MODE, &val);
            }
        }
        break;
    case XF_PROTOCOL_BYTE_7:
        if (byte != 0) {
            if (byte & UART_CMD_TEMP) {
                xiot_prop_val_t val = {0};
                val.u = (uint8_t)(protocol_byte & UART_CMD_TEMP) + 16;
                val.type = XIOT_PROPERTY_TYPE_UINT8;
                xinfei_send_property_change(AC_PIID_TARGET_TEMP, &val);
            }
        }
        break;
    case XF_PROTOCOL_BYTE_8:
        if (byte != 0) {
            if (byte & UART_CMD_FAN_LEVEL) {
                fan_speed_t fan_level = (fan_speed_t)(protocol_byte & UART_CMD_FAN_LEVEL);
                xiot_prop_val_t val = {0};
                
                if (fan_level == FAN_SLEEP_ON) {
                    val.u = fan_level;
                    val.type = XIOT_PROPERTY_TYPE_BOOL;
                    xinfei_send_property_change(AC_PIID_SLEEP, &val);
                    xiot_prop_val_t fan_val = {0};
                    fan_val.type = XIOT_PROPERTY_TYPE_UINT8;
                    fan_val.u = AC_VAL_FAN_SPEED_LOW;
                    xinfei_send_property_change(AC_PIID_FAN_LEVEL, &fan_val);
                } else {
                    val.type = XIOT_PROPERTY_TYPE_UINT8;
                    if (fan_level == FAN_AUTO) {
                        val.u = AC_VAL_FAN_SPEED_AUTO;
                    } else if (fan_level == FAN_LOW) {
                        val.u = AC_VAL_FAN_SPEED_LOW;
                    } else if (fan_level == FAN_MIDDLE) {
                        val.u = AC_VAL_FAN_SPEED_MID;
                    } else if (fan_level == FAN_HIGH) {
                        val.u = AC_VAL_FAN_SPEED_HIGH;
                    }
                     xiot_prop_val_t sleep_val = {0};
                    sleep_val.type = XIOT_PROPERTY_TYPE_BOOL;
                    sleep_val.u = 0;
                    xinfei_send_property_change(AC_PIID_SLEEP, &sleep_val);
                    xinfei_send_property_change(AC_PIID_FAN_LEVEL, &val);
                }
            }
            if (byte & UART_CMD_SWING_VERT) {
                xiot_prop_val_t val = {0};
                val.u = (protocol_byte & UART_CMD_SWING_VERT) ? true : false;
                val.type = XIOT_PROPERTY_TYPE_BOOL;
                xinfei_send_property_change(AC_PIID_FAN_VERT, &val);
            }
        }
        break;
    case XF_PROTOCOL_BYTE_9:
        break;
    case XF_PROTOCOL_BYTE_10:
        break;
    case XF_PROTOCOL_BYTE_11:
        break;
    case XF_PROTOCOL_BYTE_12:
        if (byte != 0) {
            if (byte & UART_CMD_SWING_HORI) {
                xiot_prop_val_t val = {0};
                val.u = (protocol_byte & UART_CMD_SWING_HORI) ? true : false;
                val.type = XIOT_PROPERTY_TYPE_BOOL;
                xinfei_send_property_change(AC_PIID_FAN_HORI, &val);
            }
            if (byte & UART_CMD_AUX_HEAT) {
                xiot_prop_val_t val = {0};
                val.u = (protocol_byte & UART_CMD_AUX_HEAT) ? true : false;
                val.type = XIOT_PROPERTY_TYPE_BOOL;
                xinfei_send_property_change(AC_PIID_HEAT, &val);
            }
            if (byte & UART_CMD_SELF_CLEAN) {
                xiot_prop_val_t val = {0};
                val.u = (protocol_byte & UART_CMD_SELF_CLEAN) ? true : false;
                val.type = XIOT_PROPERTY_TYPE_BOOL;
                xinfei_send_property_change(AC_PIID_CLEAN, &val);
            }
        }
        break;
    default:
        break;
    }
}

static void xinfei_save_mode_statue(uint8_t *target_protocol, uint8_t *current_protocol)
{
    bool target_strong_status = (target_protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_STRONG) ? true : false;
    bool current_strong_status = (current_protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_STRONG) ? true : false;
    if (!target_strong_status && !current_strong_status) {
        ac_mode_t mode = (ac_mode_t)(current_protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_MODE);
        if (mode < AC_MODE_MAX) {
            g_xinfei_mode_status[mode].temp = current_protocol[XF_PROTOCOL_BYTE_7] & UART_CMD_TEMP;
            if ((current_protocol[XF_PROTOCOL_BYTE_8] & UART_CMD_FAN_LEVEL) != FAN_SLEEP_ON) {
                g_xinfei_mode_status[mode].fan_level = current_protocol[XF_PROTOCOL_BYTE_8] & UART_CMD_FAN_LEVEL;
            }            
            g_xinfei_mode_status[mode].swing_vert = current_protocol[XF_PROTOCOL_BYTE_8] & UART_CMD_SWING_VERT;
        }
    } 
}

int xinfei_recv_uart_protocol(uint8_t *protocol, size_t protocol_size)
{
    if (protocol_size > XF_PROTOCOL_BYTE_MAX) {
        hal_log_err("protocol size is too large");
        return -1;
    }

    /* 设置空调类型为单冷挂机，冷暖挂机还是柜机 */
    if ((protocol[XF_PROTOCOL_BYTE_12] & UART_CMD_INDOOR_UNIT_TYPE) == 0) {
        if ((protocol[XF_PROTOCOL_BYTE_12] & UART_CMD_HEAT_PUMP_TYPE) == 1) {
            /* 单冷挂机 */
            set_ac_idu_type(XF_IDU_WALL_MOUNTED_ONLY_COOL);
        } else {
            /* 冷暖挂机 */
            set_ac_idu_type(XF_IDU_WALL_MOUNTED_COOL_HEAT);
        }
    } else {
        /* 柜机 */
        set_ac_idu_type(XF_IDU_FLOOR_STANDING);
    }


    // 记忆各模式下的状态
    xinfei_save_mode_statue(protocol,  g_current_protocol);

    for (int i = XF_PROTOCOL_BYTE_5; i < XF_PROTOCOL_BYTE_MAX; i++) {
        uint8_t byte = protocol[i] ^ g_current_protocol[i];
        xinfei_parse_remote_protocol(i, byte, protocol[i]); 
    }

    memcpy(g_current_protocol, protocol, protocol_size);
    memcpy(g_target_protocol, protocol, protocol_size);
    return 0;
}

int xinfei_get_uart_protocol(uint8_t *protocol, size_t protocol_size)
{
    if (protocol_size < XF_PROTOCOL_BYTE_MAX) {
        hal_log_err("protocol size is too small");
        return -1;
    }

    xinfei_save_mode_statue(g_target_protocol, g_current_protocol);

    for (int i = XF_PROTOCOL_BYTE_5; i < XF_PROTOCOL_BYTE_MAX; i++) {
        uint8_t byte = g_current_protocol[i] ^ g_target_protocol[i];
        xinfei_parse_remote_protocol(i, byte, g_target_protocol[i]); 
    }
    memcpy(protocol, g_target_protocol, sizeof(g_target_protocol));
    memcpy(g_current_protocol, g_target_protocol, sizeof(g_target_protocol));
    return 0;
}

bool xinfei_get_wifi_reset_flag(uint8_t *protocol, size_t protocol_size)
{
    if (((protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_WIFI_RESET_1) != 0) && \
            ((protocol[XF_PROTOCOL_BYTE_12] & UART_CMD_WIFI_RESET_2) != 0)) {
        return true;
    } else {
        return false;
    }
}


// uart_protocol_set
typedef int (*setter_handler_t)(ac_set_value_t val);
typedef void (*getter_handler_t)(ac_set_value_t *val);

static int cmd_set_power(ac_set_value_t val) {
    int ret = -1;
    if (val.type == XIOT_PROPERTY_TYPE_BOOL) {
        uint8_t ctl_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
        memcpy(ctl_protocol, g_current_protocol, sizeof(g_current_protocol));

        hal_log_debug("Power set to: %s", val.val_bool ? "ON" : "OFF");

        if (val.val_bool) {
            ctl_protocol[XF_PROTOCOL_BYTE_5] |= UART_CMD_POWER;   
            ctl_protocol[XF_PROTOCOL_BYTE_12] &= ~UART_CMD_SELF_CLEAN;      // 退出自清洁            
            ctl_protocol[XF_PROTOCOL_BYTE_5] |= UART_CMD_DISPLAY;
        } else {
            ctl_protocol[XF_PROTOCOL_BYTE_5] &= ~UART_CMD_POWER;
            ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_FAN_LEVEL;        // 退出睡眠风
            ac_mode_t mode = (ac_mode_t)(ctl_protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_MODE);
            ctl_protocol[XF_PROTOCOL_BYTE_8] |= g_xinfei_mode_status[mode].fan_level;

            if ((ctl_protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_STRONG) == UART_CMD_STRONG) {
                ctl_protocol[XF_PROTOCOL_BYTE_6] &= ~UART_CMD_STRONG;
                ctl_protocol[XF_PROTOCOL_BYTE_7] &= ~UART_CMD_TEMP;
                ctl_protocol[XF_PROTOCOL_BYTE_7] |= g_xinfei_mode_status[mode].temp;
                ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_FAN_LEVEL;
                ctl_protocol[XF_PROTOCOL_BYTE_8] |= g_xinfei_mode_status[mode].fan_level;
                ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_SWING_VERT;
                ctl_protocol[XF_PROTOCOL_BYTE_8] |= g_xinfei_mode_status[mode].swing_vert;
            }
            ctl_protocol[XF_PROTOCOL_BYTE_5] &= ~UART_CMD_ECO_MODE;
            ctl_protocol[XF_PROTOCOL_BYTE_12] &= ~UART_CMD_AUX_HEAT;
        }

        memcpy(g_target_protocol, ctl_protocol, sizeof(ctl_protocol));
        ret = 0;
    }
    return ret;
}
static int cmd_set_mode(ac_set_value_t val) {
    int ret = -1;
    if (val.type == XIOT_PROPERTY_TYPE_INT32) {
        uint8_t ctl_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
        memcpy(ctl_protocol,  g_current_protocol, sizeof(g_current_protocol));

        hal_log_debug("Mode set to: %d", val.val_number);
        ac_mode_t mode = (ac_mode_t)((uint8_t)(val.val_number) & UART_CMD_MODE);

        ctl_protocol[XF_PROTOCOL_BYTE_6] &= ~UART_CMD_MODE;
        ctl_protocol[XF_PROTOCOL_BYTE_6] |= (mode & UART_CMD_MODE);

        // 恢复记忆状态
        ctl_protocol[XF_PROTOCOL_BYTE_7] &= ~UART_CMD_TEMP;
        ctl_protocol[XF_PROTOCOL_BYTE_7] |= g_xinfei_mode_status[mode].temp;
        ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_FAN_LEVEL;
        if (g_xinfei_mode_status[mode].fan_level == FAN_SLEEP_ON) {
            ctl_protocol[XF_PROTOCOL_BYTE_8] |= (FAN_AUTO & UART_CMD_FAN_LEVEL);
        } else {
            ctl_protocol[XF_PROTOCOL_BYTE_8] |= g_xinfei_mode_status[mode].fan_level;
        }
        ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_SWING_VERT;
        ctl_protocol[XF_PROTOCOL_BYTE_8] |= g_xinfei_mode_status[mode].swing_vert;
        // 功能互斥
        ctl_protocol[XF_PROTOCOL_BYTE_6] &= ~UART_CMD_STRONG;
        ctl_protocol[XF_PROTOCOL_BYTE_5] &= ~UART_CMD_ECO_MODE;
        if (mode != AC_MODE_HEAT) {
            ctl_protocol[XF_PROTOCOL_BYTE_12] &= ~UART_CMD_AUX_HEAT;
        }

        memcpy(g_target_protocol, ctl_protocol, sizeof(ctl_protocol));
        ret = 0;
    }
    return ret;
}

static int cmd_set_target_temp(ac_set_value_t val) {
    int ret = -1;
    if (val.type == XIOT_PROPERTY_TYPE_INT32) {
        uint8_t ctl_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
        memcpy(ctl_protocol, g_current_protocol, sizeof(g_current_protocol));

        uint8_t temp_val= (uint8_t)val.val_number;
        if ((temp_val < XINFEI_TARGET_TEMP_MIN_VAL) || (temp_val > XINFEI_TARGET_TEMP_MAX_VAL)) {
            hal_log_err("Target temperature out of range: %u", temp_val);
            return -1;
        }

        ac_mode_t mode = (ac_mode_t)(ctl_protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_MODE);
        if ((mode == AC_MODE_DRY) || (mode == AC_MODE_FAN) || (mode == AC_MODE_AUTO)) {
            return -1;
        } else {
            hal_log_debug("Target temperature set to: %d", val.val_number);
            if ((ctl_protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_STRONG) == UART_CMD_STRONG) {
                ctl_protocol[XF_PROTOCOL_BYTE_6] &= ~UART_CMD_STRONG;
                ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_FAN_LEVEL;
                ctl_protocol[XF_PROTOCOL_BYTE_8] |= g_xinfei_mode_status[mode].fan_level;
                ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_SWING_VERT;
                ctl_protocol[XF_PROTOCOL_BYTE_8] |= g_xinfei_mode_status[mode].swing_vert;
            }
            ctl_protocol[XF_PROTOCOL_BYTE_7] &= ~UART_CMD_TEMP;
            ctl_protocol[XF_PROTOCOL_BYTE_7] |= ((temp_val - XINFEI_TARGET_TEMP_MIN_VAL) & UART_CMD_TEMP);
        }

        memcpy(g_target_protocol, ctl_protocol, sizeof(ctl_protocol));
        ret = 0;
    }
    return ret;
}

static int cmd_set_fan_level(ac_set_value_t val) {
    int ret = -1;
    if (val.type == XIOT_PROPERTY_TYPE_INT32) {
        uint8_t ctl_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
        memcpy(ctl_protocol, g_current_protocol, sizeof(g_current_protocol));

        if ((ctl_protocol[XF_PROTOCOL_BYTE_8] & UART_CMD_FAN_LEVEL) == FAN_SLEEP_ON) {
            return -1;
        }
        ac_mode_t mode = (ac_mode_t)(ctl_protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_MODE);
        if (mode == AC_MODE_DRY) {
            ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_FAN_LEVEL;
            return -1;
        }
        if (mode == AC_MODE_FAN) {
            if (val.val_number == AC_VAL_FAN_SPEED_AUTO) {
                return -1;
            }
        }

        if ((ctl_protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_STRONG) == UART_CMD_STRONG) {
            ctl_protocol[XF_PROTOCOL_BYTE_6] &= ~UART_CMD_STRONG;
            ctl_protocol[XF_PROTOCOL_BYTE_7] &= ~UART_CMD_TEMP;
            ctl_protocol[XF_PROTOCOL_BYTE_7] |= g_xinfei_mode_status[mode].temp;
            ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_SWING_VERT;
            ctl_protocol[XF_PROTOCOL_BYTE_8] |= g_xinfei_mode_status[mode].swing_vert;
        }

        hal_log_debug("Fan level set to: %d", val.val_number);
        ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_FAN_LEVEL;
        ctl_protocol[XF_PROTOCOL_BYTE_8] |= (( (uint8_t)(val.val_number) & UART_CMD_FAN_LEVEL));

        memcpy(g_target_protocol, ctl_protocol, sizeof(ctl_protocol));
        ret = 0;
    }
    return ret;
}

static int cmd_set_swing_vertical(ac_set_value_t val) {
    int ret = -1;
    if (val.type == XIOT_PROPERTY_TYPE_BOOL) {
        uint8_t ctl_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
        memcpy(ctl_protocol, g_current_protocol, sizeof(g_current_protocol));

        hal_log_debug("Vertical swing set to: %s", val.val_bool ? "ON" : "OFF");
        if (val.val_bool) {
            ctl_protocol[XF_PROTOCOL_BYTE_8] |= UART_CMD_SWING_VERT;
        } else {
            ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_SWING_VERT;
        }

        memcpy(g_target_protocol, ctl_protocol, sizeof(ctl_protocol));
        ret = 0;
    }
    return ret;
}

static int cmd_set_swing_horizontal(ac_set_value_t val) {
    int ret = -1;
    if (val.type == XIOT_PROPERTY_TYPE_BOOL) {
        uint8_t ctl_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
        memcpy(ctl_protocol, g_current_protocol, sizeof(g_current_protocol));

        hal_log_debug("Horizontal swing set to: %s", val.val_bool ? "ON" : "OFF");
        if (val.val_bool) {
            ctl_protocol[XF_PROTOCOL_BYTE_12] |= UART_CMD_SWING_HORI;
        } else {
            ctl_protocol[XF_PROTOCOL_BYTE_12] &= ~UART_CMD_SWING_HORI;
        }

        memcpy(g_target_protocol, ctl_protocol, sizeof(ctl_protocol));
        ret = 0;
    }
    return ret;
}

static int cmd_set_eco_mode(ac_set_value_t val) {
    int ret = -1;
    if (val.type == XIOT_PROPERTY_TYPE_BOOL) {
        uint8_t ctl_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
        memcpy(ctl_protocol, g_current_protocol, sizeof(g_current_protocol));

        ac_mode_t mode = (ac_mode_t)(ctl_protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_MODE);
        if ((mode == AC_MODE_DRY) || (mode == AC_MODE_FAN) || (mode == AC_MODE_AUTO)) {
            return -1;
        }
        if ((ctl_protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_STRONG) == UART_CMD_STRONG) {
            ctl_protocol[XF_PROTOCOL_BYTE_6] &= ~UART_CMD_STRONG;
            ctl_protocol[XF_PROTOCOL_BYTE_7] &= ~UART_CMD_TEMP;
            ctl_protocol[XF_PROTOCOL_BYTE_7] |= g_xinfei_mode_status[mode].temp;
            ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_FAN_LEVEL;
            ctl_protocol[XF_PROTOCOL_BYTE_8] |= g_xinfei_mode_status[mode].fan_level;
            ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_SWING_VERT;
            ctl_protocol[XF_PROTOCOL_BYTE_8] |= g_xinfei_mode_status[mode].swing_vert;
        }

        hal_log_debug("ECO mode set to: %s", val.val_bool ? "ON" : "OFF");
        if (val.val_bool) {
            ctl_protocol[XF_PROTOCOL_BYTE_5] |= UART_CMD_ECO_MODE;
            
        } else {
            ctl_protocol[XF_PROTOCOL_BYTE_5] &= ~UART_CMD_ECO_MODE;
        }

        memcpy(g_target_protocol, ctl_protocol, sizeof(ctl_protocol));
        ret = 0;
    }
    return ret;
}

static int cmd_set_display(ac_set_value_t val) {
    int ret = -1;
    if (val.type == XIOT_PROPERTY_TYPE_BOOL) {
        uint8_t ctl_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
        memcpy(ctl_protocol, g_current_protocol, sizeof(g_current_protocol));

        hal_log_debug("Display set to: %s", val.val_bool ? "ON" : "OFF");
        if (val.val_bool) {
            ctl_protocol[XF_PROTOCOL_BYTE_5] |= UART_CMD_DISPLAY;
        } else {
            ctl_protocol[XF_PROTOCOL_BYTE_5] &= ~UART_CMD_DISPLAY;
        }

        memcpy(g_target_protocol, ctl_protocol, sizeof(ctl_protocol));
        ret = 0;
    }
    return ret;
}

static int cmd_set_health_mode(ac_set_value_t val) {
    int ret = -1;
    if (val.type == XIOT_PROPERTY_TYPE_BOOL) {
        uint8_t ctl_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
        memcpy(ctl_protocol, g_current_protocol, sizeof(g_current_protocol));

        hal_log_debug("Health mode set to: %s", val.val_bool ? "ON" : "OFF");
        if (val.val_bool) {
            ctl_protocol[XF_PROTOCOL_BYTE_6] |= UART_CMD_HEALTH;
        } else {
            ctl_protocol[XF_PROTOCOL_BYTE_6] &= ~UART_CMD_HEALTH;
        }

        memcpy(g_target_protocol, ctl_protocol, sizeof(ctl_protocol));
        ret = 0;
    }
    return ret;
}

static int cmd_set_strong_mode(ac_set_value_t val) {
    int ret = -1;
    if (val.type == XIOT_PROPERTY_TYPE_BOOL) {
        uint8_t ctl_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
        memcpy(ctl_protocol, g_current_protocol, sizeof(g_current_protocol));

        ac_mode_t mode = (ac_mode_t)(ctl_protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_MODE);

        if (mode == AC_MODE_AUTO) {
            return -1;
        }
        if ((ctl_protocol[XF_PROTOCOL_BYTE_8] & UART_CMD_FAN_LEVEL) == FAN_SLEEP_ON) {
            return -1;
        }

        hal_log_debug("Strong mode set to: %s", val.val_bool ? "ON" : "OFF");
        if (val.val_bool) {
            ctl_protocol[XF_PROTOCOL_BYTE_6] |= UART_CMD_STRONG;
            ctl_protocol[XF_PROTOCOL_BYTE_5] &= ~UART_CMD_ECO_MODE;
            ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_FAN_LEVEL;
            ctl_protocol[XF_PROTOCOL_BYTE_8] |= ((uint8_t)(FAN_HIGH) & UART_CMD_FAN_LEVEL);
            ctl_protocol[XF_PROTOCOL_BYTE_8] |= UART_CMD_SWING_VERT;


            if (mode == AC_MODE_COOL) {
                ctl_protocol[XF_PROTOCOL_BYTE_7] &= ~UART_CMD_TEMP;
                ctl_protocol[XF_PROTOCOL_BYTE_7] |= ((XINFEI_TARGET_TEMP_MIN_VAL) & UART_CMD_TEMP);
            } else if (mode == AC_MODE_HEAT) {
                ctl_protocol[XF_PROTOCOL_BYTE_7] &= ~UART_CMD_TEMP;
                ctl_protocol[XF_PROTOCOL_BYTE_7] |= ((XINFEI_TARGET_TEMP_MAX_VAL) & UART_CMD_TEMP);
            }

        } else {
            ctl_protocol[XF_PROTOCOL_BYTE_6] &= ~UART_CMD_STRONG;
            ctl_protocol[XF_PROTOCOL_BYTE_7] &= ~UART_CMD_TEMP;
            ctl_protocol[XF_PROTOCOL_BYTE_7] |= g_xinfei_mode_status[mode].temp;
            ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_FAN_LEVEL;
            ctl_protocol[XF_PROTOCOL_BYTE_8] |= g_xinfei_mode_status[mode].fan_level;
            ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_SWING_VERT;
            ctl_protocol[XF_PROTOCOL_BYTE_8] |= g_xinfei_mode_status[mode].swing_vert;
        }

        memcpy(g_target_protocol, ctl_protocol, sizeof(ctl_protocol));
        ret = 0;
    }
    return ret;
}

static int cmd_set_sleep(ac_set_value_t val) {
    int ret = -1;
    if (val.type == XIOT_PROPERTY_TYPE_BOOL) {
        uint8_t ctl_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
        memcpy(ctl_protocol, g_current_protocol, sizeof(g_current_protocol));

        ac_mode_t mode = (ac_mode_t)(ctl_protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_MODE);
        if ((mode == AC_MODE_DRY) || (mode == AC_MODE_FAN)) {
            return -1;
        }
        if ((ctl_protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_STRONG) != 0) {
            return -1;
        }

        hal_log_debug("Sleep mode set to: %s", val.val_bool ? "ON" : "OFF");
        if (val.val_bool) {
            ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_FAN_LEVEL;
            ctl_protocol[XF_PROTOCOL_BYTE_8] |= FAN_SLEEP_ON;
            ctl_protocol[XF_PROTOCOL_BYTE_6] &= ~UART_CMD_STRONG;
            ctl_protocol[XF_PROTOCOL_BYTE_5] &= ~UART_CMD_DISPLAY;
        } else {
            ctl_protocol[XF_PROTOCOL_BYTE_8] &= ~UART_CMD_FAN_LEVEL;
            ctl_protocol[XF_PROTOCOL_BYTE_8] |= g_xinfei_mode_status[mode].fan_level;
            ctl_protocol[XF_PROTOCOL_BYTE_5] |= UART_CMD_DISPLAY;
        }

        memcpy(g_target_protocol, ctl_protocol, sizeof(ctl_protocol));
        ret = 0;
    }
    return ret;
}

static int cmd_set_auxiliary_heat(ac_set_value_t val) {
    int ret = -1;
    if (val.type == XIOT_PROPERTY_TYPE_BOOL) {
        uint8_t ctl_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
        memcpy(ctl_protocol, g_current_protocol, sizeof(g_current_protocol));

        hal_log_debug("Auxiliary heat set to: %s", val.val_bool ? "ON" : "OFF");
        if (val.val_bool) {
            ac_mode_t mode = (ac_mode_t)(ctl_protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_MODE);
            if (mode != AC_MODE_HEAT) {
                return -1;
            }
            ctl_protocol[XF_PROTOCOL_BYTE_12] |= UART_CMD_AUX_HEAT;
        } else {
            ctl_protocol[XF_PROTOCOL_BYTE_12] &= ~UART_CMD_AUX_HEAT;
        }

        memcpy(g_target_protocol, ctl_protocol, sizeof(ctl_protocol));
        ret = 0;
    }
    return ret;
}
static int cmd_set_self_clean(ac_set_value_t val) {
    int ret = -1;
    if (val.type == XIOT_PROPERTY_TYPE_BOOL) {
        uint8_t ctl_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
        memcpy(ctl_protocol, g_current_protocol, sizeof(g_current_protocol));

        if ((ctl_protocol[XF_PROTOCOL_BYTE_5] & UART_CMD_POWER) != 0) {
            return -1;
        }

        hal_log_debug("Self clean set to: %s", val.val_bool ? "ON" : "OFF");
        if (val.val_bool) {
            if ((ctl_protocol[XF_PROTOCOL_BYTE_5] & UART_CMD_POWER) == 0) {
                ctl_protocol[XF_PROTOCOL_BYTE_12] |= UART_CMD_SELF_CLEAN;
            }
        } else {
            ctl_protocol[XF_PROTOCOL_BYTE_12] &= ~UART_CMD_SELF_CLEAN;
        }

        memcpy(g_target_protocol, ctl_protocol, sizeof(ctl_protocol));
        ret = 0;
    }
    return ret;
}
static int cmd_set_timer_on(ac_set_value_t val) {
    int ret = -1;
    if (val.type == XIOT_PROPERTY_TYPE_BOOL) {
        uint8_t ctl_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
        memcpy(ctl_protocol, g_current_protocol, sizeof(g_current_protocol));

        hal_log_debug("Timer on set to: %s", val.val_bool ? "ON" : "OFF");
        if (val.val_bool) {
            ctl_protocol[XF_PROTOCOL_BYTE_5] |= UART_CMD_TIMER_ON;
        } else {
            ctl_protocol[XF_PROTOCOL_BYTE_5] &= ~UART_CMD_TIMER_ON;
        }

        memcpy(g_target_protocol, ctl_protocol, sizeof(ctl_protocol));
        ret = 0;
    }
    return ret;
}
static int cmd_set_timer_on_val(ac_set_value_t val) {
    int ret = -1;
    if (val.type == XIOT_PROPERTY_TYPE_INT32) {
        uint8_t ctl_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
        memcpy(ctl_protocol, g_current_protocol, sizeof(g_current_protocol));

        hal_log_debug("Timer on val set to: %d", val.val_number);
        uint8_t timer_on_val = (uint8_t)val.val_number;
        ctl_protocol[XF_PROTOCOL_BYTE_10] = ((timer_on_val / 10) << 4) | ((timer_on_val / 10) >> 4);

        memcpy(g_target_protocol, ctl_protocol, sizeof(ctl_protocol));
        ret = 0;
    }
    return ret;
}
static int cmd_set_timer_off(ac_set_value_t val) {
    int ret = -1;
    if (val.type == XIOT_PROPERTY_TYPE_BOOL) {
        uint8_t ctl_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
        memcpy(ctl_protocol, g_current_protocol, sizeof(g_current_protocol));

        hal_log_debug("Timer off set to: %s", val.val_bool ? "ON" : "OFF");
        if (val.val_bool) {
            ctl_protocol[XF_PROTOCOL_BYTE_5] |= UART_CMD_TIMER_OFF;
        } else {
            ctl_protocol[XF_PROTOCOL_BYTE_5] &= ~UART_CMD_TIMER_OFF;
        }

        memcpy(g_target_protocol, ctl_protocol, sizeof(ctl_protocol));
        ret = 0;
    }
    return ret;
}
static int cmd_set_timer_off_val(ac_set_value_t val) {
    int ret = -1;
    if (val.type == XIOT_PROPERTY_TYPE_INT32) {
        uint8_t ctl_protocol[XF_PROTOCOL_BYTE_MAX] = {0};
        memcpy(ctl_protocol, g_current_protocol, sizeof(g_current_protocol));

        hal_log_debug("Timer ff val set to: %d", val.val_number);
        uint8_t timer_off_val = (uint8_t)val.val_number;
        ctl_protocol[XF_PROTOCOL_BYTE_9] = ((timer_off_val / 10) << 4) | ((timer_off_val / 10) >> 4);

        memcpy(g_target_protocol, ctl_protocol, sizeof(ctl_protocol));
        ret = 0;
    }
    return ret;
}
static const setter_handler_t setter_handlers[AC_CMD_MAX] = {
    [AC_CMD_POWER] = cmd_set_power,
    [AC_CMD_MODE] = cmd_set_mode,
    [AC_CMD_TARGET_TEMP] = cmd_set_target_temp,
    [AC_CMD_FAN_LEVEL] = cmd_set_fan_level,
    [AC_CMD_SWING_VERTICAL] = cmd_set_swing_vertical,
    [AC_CMD_SWING_HORIZONTAL] = cmd_set_swing_horizontal,
    [AC_CMD_STRONG_MODE] = cmd_set_strong_mode,
    [AC_CMD_SLEEP] = cmd_set_sleep,
    [AC_CMD_ECO_MODE] = cmd_set_eco_mode,    
    [AC_CMD_HEALTH_MODE] = cmd_set_health_mode,    
    [AC_CMD_AUXILIARY_HEAT] = cmd_set_auxiliary_heat,
    [AC_CMD_DISPLAY] = cmd_set_display,
    [AC_CMD_SELF_CLEAN] = cmd_set_self_clean,
    [AC_CMD_TIMER_ON] = cmd_set_timer_on,
    [AC_CMD_TIMER_ON_VAL] = cmd_set_timer_on_val,
    [AC_CMD_TIMER_OFF] = cmd_set_timer_off,
    [AC_CMD_TIMER_OFF_VAL] = cmd_set_timer_off_val,
};

int ac_set_command_status(ac_command_type_t command, ac_set_value_t val)
{
    if (command >= AC_CMD_MAX) {
        hal_log_err("Invalid command type: %d", command);
        return -1;
    }
    
    if (setter_handlers[command] == NULL) {
        hal_log_err("Command handler not implemented for command: %d", command);
        return -1;
    }
    
    return setter_handlers[command](val);
}

static void cmd_get_power(ac_set_value_t *val) {
    val->type = XIOT_PROPERTY_TYPE_BOOL;
    val->val_bool = (g_current_protocol[XF_PROTOCOL_BYTE_5] & UART_CMD_POWER) != 0;
}
static void cmd_get_mode(ac_set_value_t *val) {
    val->type = XIOT_PROPERTY_TYPE_INT32;
    val->val_number = g_current_protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_MODE;
}
static void cmd_get_target_temp(ac_set_value_t *val) {
    val->type = XIOT_PROPERTY_TYPE_INT32;
    val->val_number = (int)(g_current_protocol[XF_PROTOCOL_BYTE_7] & UART_CMD_TEMP) + 16;
}
static void cmd_get_fan_level(ac_set_value_t *val) {
    val->type = XIOT_PROPERTY_TYPE_INT32;
    if ((g_current_protocol[XF_PROTOCOL_BYTE_8] & UART_CMD_FAN_LEVEL) == FAN_SLEEP_ON) {
        val->val_number = 0;
    } else {
        uint8_t fan_level = g_current_protocol[XF_PROTOCOL_BYTE_8] & UART_CMD_FAN_LEVEL;
        if (fan_level == FAN_AUTO) {
            val->val_number = AC_VAL_FAN_SPEED_AUTO;
        } else if (fan_level == FAN_LOW) {
            val->val_number = AC_VAL_FAN_SPEED_LOW;
        } else if (fan_level == FAN_MIDDLE) {
            val->val_number = AC_VAL_FAN_SPEED_MID;
        } else if (fan_level == FAN_HIGH) {
            val->val_number = AC_VAL_FAN_SPEED_HIGH;
        }
    }
}
static void cmd_get_swing_vertical(ac_set_value_t *val) {
    val->type = XIOT_PROPERTY_TYPE_BOOL;
    val->val_bool = (g_current_protocol[XF_PROTOCOL_BYTE_8] & UART_CMD_SWING_VERT) != 0;
}
static void cmd_get_swing_horizontal(ac_set_value_t *val) {
    val->type = XIOT_PROPERTY_TYPE_BOOL;
    val->val_bool = (g_current_protocol[XF_PROTOCOL_BYTE_12] & UART_CMD_SWING_HORI) != 0;
}
static void cmd_get_strong_mode(ac_set_value_t *val) {
    val->type = XIOT_PROPERTY_TYPE_BOOL;
    val->val_bool = (g_current_protocol[XF_PROTOCOL_BYTE_6] & UART_CMD_STRONG) != 0;
}
static void cmd_get_sleep(ac_set_value_t *val) {
    val->type = XIOT_PROPERTY_TYPE_BOOL;
    if ((g_current_protocol[XF_PROTOCOL_BYTE_8] & FAN_SLEEP_ON) != 0) {
        val->val_bool = true;
    } else {
        val->val_bool = false;
    }
}
static void cmd_get_eco_mode(ac_set_value_t *val) {
    val->type = XIOT_PROPERTY_TYPE_BOOL;
    val->val_bool = (g_current_protocol[XF_PROTOCOL_BYTE_5] & UART_CMD_ECO_MODE) != 0;
}
static void cmd_get_health_mode(ac_set_value_t *val) {
    val->type = XIOT_PROPERTY_TYPE_BOOL;
    val->val_bool = (g_current_protocol[XF_PROTOCOL_BYTE_12] & UART_CMD_HEALTH) != 0;
}
static void cmd_get_auxiliary_heat(ac_set_value_t *val) {
    val->type = XIOT_PROPERTY_TYPE_BOOL;
    val->val_bool = (g_current_protocol[XF_PROTOCOL_BYTE_12] & UART_CMD_AUX_HEAT) != 0;
}
static void cmd_get_display(ac_set_value_t *val) {
    val->type = XIOT_PROPERTY_TYPE_BOOL;
    val->val_bool = (g_current_protocol[XF_PROTOCOL_BYTE_5] & UART_CMD_DISPLAY) != 0;
}
static void cmd_get_self_clean(ac_set_value_t *val) {
    val->type = XIOT_PROPERTY_TYPE_BOOL;
    val->val_bool = (g_current_protocol[XF_PROTOCOL_BYTE_12] & UART_CMD_SELF_CLEAN) != 0;
}
static void cmd_get_timer_on(ac_set_value_t *val) {
    val->type = XIOT_PROPERTY_TYPE_BOOL;
    val->val_bool = (g_current_protocol[XF_PROTOCOL_BYTE_12] & UART_CMD_TIMER_ON) != 0;
}
static void cmd_get_timer_on_val(ac_set_value_t *val) {
    uint8_t timer_on_data = g_current_protocol[XF_PROTOCOL_BYTE_10];
    val->type = XIOT_PROPERTY_TYPE_INT32;
    val->val_number = (timer_on_data << 4) | (timer_on_data >> 4);
}
static void cmd_get_timer_off(ac_set_value_t *val) {
    val->type = XIOT_PROPERTY_TYPE_BOOL;
    val->val_bool = (g_current_protocol[XF_PROTOCOL_BYTE_12] & UART_CMD_TIMER_OFF) != 0;
}
static void cmd_get_timer_off_val(ac_set_value_t *val) {
    uint8_t timer_off_data = g_current_protocol[XF_PROTOCOL_BYTE_9];
    val->type = XIOT_PROPERTY_TYPE_INT32;
    val->val_number = (timer_off_data << 4) | (timer_off_data >> 4);
}
static const getter_handler_t getter_handlers[AC_CMD_MAX] = {
    [AC_CMD_POWER] = cmd_get_power,
    [AC_CMD_MODE] = cmd_get_mode,
    [AC_CMD_TARGET_TEMP] = cmd_get_target_temp,
    [AC_CMD_FAN_LEVEL] = cmd_get_fan_level,
    [AC_CMD_SWING_VERTICAL] = cmd_get_swing_vertical,
    [AC_CMD_SWING_HORIZONTAL] = cmd_get_swing_horizontal,
    [AC_CMD_STRONG_MODE] = cmd_get_strong_mode,
    [AC_CMD_SLEEP] = cmd_get_sleep,
    [AC_CMD_ECO_MODE] = cmd_get_eco_mode,    
    [AC_CMD_HEALTH_MODE] = cmd_get_health_mode,    
    [AC_CMD_AUXILIARY_HEAT] = cmd_get_auxiliary_heat,
    [AC_CMD_DISPLAY] = cmd_get_display,
    [AC_CMD_SELF_CLEAN] = cmd_get_self_clean,
    [AC_CMD_TIMER_ON] = cmd_get_timer_on,
    [AC_CMD_TIMER_OFF_VAL] = cmd_get_timer_on_val,
    [AC_CMD_TIMER_OFF] = cmd_get_timer_off,
    [AC_CMD_TIMER_ON_VAL] = cmd_get_timer_off_val,
};

void ac_get_command_status(ac_command_type_t command, ac_set_value_t *val)
{
    if (command >= AC_CMD_MAX) {
        hal_log_err("Invalid command type for getter: %d", command);
        return;
    }
    
    if (getter_handlers[command] == NULL) {
        hal_log_err("Getter handler not implemented for command: %d", command);
        return;
    }
    
    getter_handlers[command](val);
}

void ac_get_status(ac_command_type_t command, xiot_prop_result_t *result)
{
    ac_set_value_t val = {0};
    ac_get_command_status(command, &val);
    result->val.type = val.type;
    if (val.type == XIOT_PROPERTY_TYPE_BOOL) {
        result->val.u = val.val_bool;
    } else if (val.type == XIOT_PROPERTY_TYPE_INT32) {
        result->val.i = val.val_number;
    }
}

void ac_get_prop_value(ac_command_type_t command, xiot_prop_val_t *val)
{
    ac_set_value_t value = {0};
    ac_get_command_status(command, &value);
    val->type = value.type;
    if (val->type == XIOT_PROPERTY_TYPE_BOOL) {
        val->u = value.val_bool;
    } else if (val->type == XIOT_PROPERTY_TYPE_INT32) {
        val->i = value.val_number;
    }
}