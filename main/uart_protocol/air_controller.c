#include <string.h>
#include <stdlib.h>

#include "hal_log.h"
#include "air_controller.h"


static ac_status_t current_status = {
    .power = false,
    .mode = AC_MODE_COOL,
    .temperature = 25,
    .fan_speed = FAN_AUTO,
    .swing_vertical = false,
    .swing_horizontal = false,
    .eco_mode = false,
    .display = true,
    .health_mode = false,
    .strong_mode = false,
    .human_sensing = false,
    .self_cleaning = false,
    .auxiliary_heat = false,
    .timer_on_enabled = false,
    .timer_off_enabled = false,
    .timer_on_minutes = 0,
    .timer_off_minutes = 0,
    .temp_compensation = TEMP_COMPENSATION_0
};

static const uint8_t IR_HEADER[5] = {0x23, 0xCB, 0x26, 0x01, 0x00};
static const uint8_t XFID[4] = {0x58, 0x46, 0x00, 0x01};
static uart_send_cb_t uart_send_callback = NULL;

static uint8_t calculate_checksum(const uint8_t *data, uint16_t length)
{
    uint8_t sum = 0;
    for (int i = 0; i < length; i++) {
        sum += data[i];
    }
    return sum % 0xFF;
}

static error_code_t analyze_frame(const uint8_t *data, uint16_t data_len, protocol_frame_t *frame)
{
    if (data == NULL || frame == NULL) {
        return ERROR_INVALID_DATA;
    }

    if (data_len < 9) {
        hal_log_err("Frame too shortL %d bytes", data_len);
        return ERROR_INVALID_FRAME;
    }

    frame->header = (data[1] << 8) | data[0];
    frame->version = (data[3] << 8) | data[2];
    frame->action_id = (data[5] << 8) | data[4];
    frame->length = (data[7] << 8) | data[6];

    uint16_t expected_frame_len = 9 + frame->length;
    if (data_len != expected_frame_len) {
        hal_log_err("Frame length mismatch: expected %d bytes, got %d bytes", expected_frame_len, data_len);
        return ERROR_INVALID_FRAME;
    }
    if (frame->length < 0) {
        frame->payload = NULL;
        return ERROR_INVALID_FRAME;
    }
    if (frame->length == 0) {
        frame->payload = NULL;
        return ERROR_NONE;
    }
    if (frame->length > 0) {
        frame->payload = malloc(frame->length);
        if (frame->payload == NULL) {
            hal_log_err("Failed to allocate memory for payload");
            return ERROR_SYSTEM;
        }
        memcpy(frame->payload, &data[8], frame->length);
    }

    frame->checksum = data[8 + frame->length];
    return ERROR_NONE;
}

static error_code_t validata_frame(const protocol_frame_t *frame)
{
    if (frame->header != PROTOCOL_HEADER) {
        hal_log_err("Invalid frame header: 0x%04X", frame->header);
        return ERROR_INVALID_FRAME;
    }
    if (frame->version != PROTOCOL_VERSION) {
        hal_log_err("Unsupported protocol version: 0x%04X", frame->version);
        return ERROR_INVALID_FRAME;
    }
    return ERROR_NONE;
}

void ac_protocol_init(void) {
    // 初始化默认状态
    memset(&current_status, 0, sizeof(ac_status_t));
    current_status.power = false;
    current_status.mode = AC_MODE_COOL;
    current_status.temperature = 25;
    current_status.fan_speed = FAN_AUTO;
    current_status.display = true;
    current_status.temp_compensation = TEMP_COMPENSATION_0;
    
    hal_log_info("AC Protocol initialized");
}

error_code_t ac_process_data(uint8_t *data, uint16_t length, uint8_t *response, uint16_t *response_len)
{
    hal_log_hex_warn(data, length);

    protocol_frame_t frame = {0};
    if (data == NULL) {
        return ERROR_INVALID_DATA;
    }

    if (length < 9) {
        hal_log_err("Frame too shortL %d bytes", length);
        return ERROR_INVALID_FRAME;
    }

    frame.header = (data[0] << 8) | data[1];
    frame.version = (data[2] << 8) | data[3];
    frame.action_id = (data[4] << 8) | data[5];
    frame.length = (data[6] << 8) | data[7];

    uint16_t expected_frame_len = 9 + frame.length;
    if (length != expected_frame_len) {
        hal_log_err("Frame length mismatch: expected %d bytes, got %d bytes", expected_frame_len, length);
        return ERROR_INVALID_FRAME;
    }
    if (frame.length < 0) {
        frame.payload = NULL;
        return ERROR_INVALID_FRAME;
    }
    if (frame.length == 0) {
        frame.payload = NULL;
        return ERROR_NONE;
    }
    if (frame.length > 0) {
        frame.payload = malloc(frame.length);
        if (frame.payload == NULL) {
            hal_log_err("Failed to allocate memory for payload");
            return ERROR_SYSTEM;
        }
        memcpy(frame.payload, &data[8], frame.length);
    }
    frame.checksum = data[8 + frame.length];

    error_code_t error = validata_frame(&frame);
    if (error != ERROR_NONE) {
        free(frame.payload);
        return error;
    }
    uint8_t checksum = calculate_checksum(data, length - 1);
    if (checksum != frame.checksum) {
        hal_log_err("Checksum error: expect 0x%02X, got 0x%02X", checksum, frame.checksum);
        free(frame.payload);
        return ERROR_CHECKSUM;
    }

    protocol_frame_t response_frame = {
        .header = PROTOCOL_HEADER,
        .version = PROTOCOL_VERSION,
        .action_id = frame.action_id,
    };

    switch (frame.action_id) {
    case ACTION_SEND_STATUS:
        ac_parse_ir_data(frame.payload, &current_status);
        break;
    case ACTION_GET_STATUS_RESPONSE:
        response_frame.length = 0;
        response_frame.payload = NULL;
        break;
    case ACTION_SET_STATUS_RESPONSE:
        response_frame.length = 0;
        response_frame.payload = NULL;
        break;
    case ACTION_CONTROL_BUZZER_RESPONSE:
        response_frame.length = 0;
        response_frame.payload = NULL;
        break;
    case ACTION_GET_LED:
        // response_frame.length = 2;
        // response_frame.payload = malloc(2);
        // memcpy(response_frame.payload, led_status, 2);
        break;
    default:
        hal_log_err("Unknown action ID: 0x%04X", frame.action_id);
        break;
    }

    response_frame.checksum = calculate_checksum((uint8_t*)&response_frame, sizeof(protocol_frame_t) - 1);
    if (response != NULL && response_len != NULL) {
        *response_len = sizeof(protocol_frame_t);
        memcpy(response, &response_frame, *response_len);
    }

    if (frame.payload != NULL) {
        free(frame.payload);
    }
    return ERROR_NONE;
}
#define OEMID_INDEX         0
#define OEMID_LENGTH        4
#define HEADER_INDEX        (OEMID_INDEX + OEMID_LENGTH)
#define HEADER_LENGTH       4
#define DATA_INDEX          (HEADER_INDEX + HEADER_LENGTH)
void ac_parse_ir_data(const uint8_t* ir_data, ac_status_t* status) {
    if (ir_data == NULL || status == NULL) {
        return;
    }

    //检查厂商ID
    if (memcmp(ir_data, XFID, sizeof(XFID)) != 0) {
        hal_log_warn("IR data OEM_ID doesn't match expected value");
    }
    
    // 检查固定头
    if (memcmp(ir_data + 4, IR_HEADER, sizeof(IR_HEADER)) != 0) {
        hal_log_warn("IR data header doesn't match expected value");
    }

    uint8_t *data = (uint8_t*)ir_data + DATA_INDEX;
    
    // 解析Byte5
    status->timer_on_enabled = (*data & 0x01) != 0;
    status->display = (*data & 0x04) != 0;
    status->eco_mode = (*data & 0x08) != 0;
    status->power = (*data & 0x40) != 0;
    status->timer_off_enabled = (*data & 0x80) != 0;
    data++;
    
    // 解析Byte6
    status->health_mode = (*data & 0x01) != 0;
    status->strong_mode = (*data & 0x04) != 0;
    status->mode = (ac_mode_t)((*data >> 4) & 0x0F);
    data++;
    
    // 解析Byte7
    status->temp_compensation = (temp_compensation_t)(*data & 0x0F);
    status->temperature = ((*data >> 4) & 0x0F) + 16;
    data++;
    
    // 解析Byte8
    status->swing_vertical = ((*data & 0x81) == 0x81); // bit0和bit7都为1
    status->human_sensing = (*data & 0x08) != 0;
    status->fan_speed = (fan_speed_t)((*data >> 4) & 0x07);
    data++;
    
    // 解析Byte9
    status->timer_off_minutes = *data;
    data++;
    
    // 解析Byte10
    status->timer_on_minutes = *data;
    data++;
    
    // 解析Byte12
    status->self_cleaning = (*data & 0x04) != 0;
    status->auxiliary_heat = (*data & 0x08) != 0;
    status->swing_horizontal = (*data & 0x80) != 0;
}

void ac_generate_ir_data(const ac_status_t* status, uint8_t* ir_data) {
    if (status == NULL || ir_data == NULL) {
        return;
    }

    memset(ir_data, 0, 14);
    
    memcpy(ir_data, IR_HEADER, sizeof(IR_HEADER));
    
    // 设置Byte5
    if (status->timer_on_enabled) ir_data[5] |= 0x01;
    ir_data[5] |= 0x02;
    if (status->display) ir_data[5] |= 0x04;
    if (status->eco_mode) ir_data[5] |= 0x08;
    if (status->power) ir_data[5] |= 0x40;
    if (status->timer_off_enabled) ir_data[5] |= 0x80;
    
    // 设置Byte6
    if (status->health_mode) ir_data[6] |= 0x01;
    // WiFi重置位需要同时设置bit1和Byte12的bit5
    if (status->strong_mode) ir_data[6] |= 0x04;
    ir_data[6] |= (status->mode & 0x0F) << 4;
    
    // 设置Byte7
    ir_data[7] = (status->temp_compensation & 0x0F) | ((status->temperature - 16) << 4);
    
    // 设置Byte8
    if (status->swing_vertical) {
        ir_data[8] |= 0x81; // 设置bit0和bit7
    }
    if (status->human_sensing) ir_data[8] |= 0x08;
    ir_data[8] |= (status->fan_speed & 0x07) << 4;
    
    // 设置Byte9
    ir_data[9] = status->timer_off_minutes;
    
    // 设置Byte10
    ir_data[10] = status->timer_on_minutes;
    
    // 设置Byte12
    if (status->self_cleaning) ir_data[12] |= 0x04;
    if (status->auxiliary_heat) ir_data[12] |= 0x08;
    // WiFi重置位需要同时设置Byte6的bit1和bit5
    if (status->swing_horizontal) ir_data[12] |= 0x80;
    
    // 计算校验和(Byte13)
    ir_data[13] = calculate_checksum(ir_data, 13);
}

void ac_get_current_status(ac_status_t* status) {
    if (status != NULL) {
        memcpy(status, &current_status, sizeof(ac_status_t));
    }
}

error_code_t ac_set_status(const ac_status_t* new_status) {
    if (new_status == NULL) {
        return ERROR_INVALID_DATA;
    }
    
    if (new_status->temperature < 16 || new_status->temperature > 31) {
        return ERROR_INVALID_DATA;
    }
    
    memcpy(&current_status, new_status, sizeof(ac_status_t));

    // hal_log_info("AC status updated:");
    // hal_log_info("  Power: %s", current_status.power ? "ON" : "OFF");
    // hal_log_info("  Mode: %d", current_status.mode);
    // hal_log_info("  Temperature: %d", current_status.temperature);
    // hal_log_info("  Fan speed: %d", current_status.fan_speed);
    // hal_log_info("  Swing V/H: %s/%s", 
    //          current_status.swing_vertical ? "ON" : "OFF",
    //          current_status.swing_horizontal ? "ON" : "OFF");
    
    return ERROR_NONE;
}

void register_uart_send_callback(uart_send_cb_t callback)
{
    uart_send_callback = callback;
}

// =====================================
// Bool字段的Getter和Setter函数实现
// =====================================

static void cmd_set_power(bool value) {
    current_status.power = value;
    hal_log_info("Power set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_swing_vertical(bool value) {
    current_status.swing_vertical = value;
    hal_log_info("Vertical swing set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_swing_horizontal(bool value) {
    current_status.swing_horizontal = value;
    hal_log_info("Horizontal swing set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_eco_mode(bool value) {
    current_status.eco_mode = value;
    hal_log_info("ECO mode set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_display(bool value) {
    current_status.display = value;
    hal_log_info("Display set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_health_mode(bool value) {
    current_status.health_mode = value;
    hal_log_info("Health mode set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_strong_mode(bool value) {
    current_status.strong_mode = value;
    hal_log_info("Strong mode set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_human_sensing(bool value) {
    current_status.human_sensing = value;
    hal_log_info("Human sensing set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_self_cleaning(bool value) {
    current_status.self_cleaning = value;
    hal_log_info("Self cleaning set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_auxiliary_heat(bool value) {
    current_status.auxiliary_heat = value;
    hal_log_info("Auxiliary heat set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_timer_on_enabled(bool value) {
    current_status.timer_on_enabled = value;
    hal_log_info("Timer ON enabled set to: %s", value ? "ON" : "OFF");
}

static void cmd_set_timer_off_enabled(bool value) {
    current_status.timer_off_enabled = value;
    hal_log_info("Timer OFF enabled set to: %s", value ? "ON" : "OFF");
}

// 函数指针类型定义
typedef void (*command_handler_t)(bool value);

// 静态函数表 - 按照枚举顺序排列
static const command_handler_t command_handlers[AC_CMD_MAX] = {
    [AC_CMD_POWER] = cmd_set_power,
    [AC_CMD_SWING_VERTICAL] = cmd_set_swing_vertical,
    [AC_CMD_SWING_HORIZONTAL] = cmd_set_swing_horizontal,
    [AC_CMD_ECO_MODE] = cmd_set_eco_mode,
    [AC_CMD_DISPLAY] = cmd_set_display,
    [AC_CMD_HEALTH_MODE] = cmd_set_health_mode,
    [AC_CMD_STRONG_MODE] = cmd_set_strong_mode,
    [AC_CMD_HUMAN_SENSING] = cmd_set_human_sensing,
    [AC_CMD_SELF_CLEANING] = cmd_set_self_cleaning,
    [AC_CMD_AUXILIARY_HEAT] = cmd_set_auxiliary_heat,
};

/**
 * @brief 统一的空调控制命令接口
 * @param command 命令类型
 * @param value 要设置的布尔值
 */
void ac_set_command_status(ac_command_type_t command, bool value)
{
    // 参数验证
    if (command >= AC_CMD_MAX) {
        hal_log_err("Invalid command type: %d", command);
        return;
    }
    
    // 检查函数指针是否有效
    if (command_handlers[command] == NULL) {
        hal_log_err("Command handler not implemented for command: %d", command);
        return;
    }
    
    // 调用对应的处理函数
    command_handlers[command](value);
}

static bool cmd_get_power(void) {
    return current_status.power;
}

static bool cmd_get_swing_vertical(void) {
    return current_status.swing_vertical;
}

static bool cmd_get_swing_horizontal(void) {
    return current_status.swing_horizontal;
}

static bool cmd_get_eco_mode(void) {
    return current_status.eco_mode;
}

static bool cmd_get_display(void) {
    return current_status.display;
}

static bool cmd_get_health_mode(void) {
    return current_status.health_mode;
}

static bool cmd_get_strong_mode(void) {
    return current_status.strong_mode;
}

static bool cmd_get_human_sensing(void) {
    return current_status.human_sensing;
}

static bool cmd_get_self_cleaning(void) {
    return current_status.self_cleaning;
}

static bool cmd_get_auxiliary_heat(void) {
    return current_status.auxiliary_heat;
}

// Getter 函数指针类型定义
typedef bool (*getter_handler_t)(void);

// 静态 Getter 函数表 - 按照枚举顺序排列
static const getter_handler_t getter_handlers[AC_CMD_MAX] = {
    [AC_CMD_POWER] = cmd_get_power,
    [AC_CMD_SWING_VERTICAL] = cmd_get_swing_vertical,
    [AC_CMD_SWING_HORIZONTAL] = cmd_get_swing_horizontal,
    [AC_CMD_ECO_MODE] = cmd_get_eco_mode,
    [AC_CMD_DISPLAY] = cmd_get_display,
    [AC_CMD_HEALTH_MODE] = cmd_get_health_mode,
    [AC_CMD_STRONG_MODE] = cmd_get_strong_mode,
    [AC_CMD_HUMAN_SENSING] = cmd_get_human_sensing,
    [AC_CMD_SELF_CLEANING] = cmd_get_self_cleaning,
    [AC_CMD_AUXILIARY_HEAT] = cmd_get_auxiliary_heat
};

/**
 * @brief 统一的空调状态获取接口
 * @param command 命令类型
 * @return bool 对应字段的状态值
 */
bool ac_get_command_status(ac_command_type_t command)
{
    // 参数验证
    if (command >= AC_CMD_MAX) {
        hal_log_err("Invalid command type for getter: %d", command);
        return false;
    }
    
    // 检查函数指针是否有效
    if (getter_handlers[command] == NULL) {
        hal_log_err("Getter handler not implemented for command: %d", command);
        return false;
    }
    
    // 调用对应的处理函数并返回结果
    return getter_handlers[command]();
}


void ac_control_scheduled_open(bool enable, uint8_t time)
{
    current_status.timer_on_enabled = enable;
    if (enable) {
        current_status.timer_on_minutes = time;
    }
}

void ac_control_scheduled_close(bool enable, uint8_t time)
{
    current_status.timer_off_enabled = enable;
    if (enable) {
        current_status.timer_off_minutes = time;
    }
}

void ac_set_temp_compensation(int value)
{
    current_status.temp_compensation = value;
}

void ac_set_mode(int value)
{
    if (value < AC_MODE_MAX) {
        current_status.mode = value;
    }
}

void ac_set_temperature(int value)
{
    current_status.temperature = value;
}

void ac_set_fan_speed(int value)
{
    current_status.fan_speed = value;
}
