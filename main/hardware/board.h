/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef JD_BOARD_H
#define JD_BOARD_H

#include <stdint.h>
#include "joyinside_err.h"

typedef struct board board_t;
board_t *get_board_instance();
void *board_get_output_dev();
void *board_get_input_dev();

joyinside_err_t board_init();

void board_finish();
int board_start();

void board_set_output_volume(int volume);
void board_get_output_volume(int *volume);

void board_enable_input(bool enable);
void board_enable_output(bool enable);
void board_enable(bool enable);

bool board_is_enable();
bool board_input_is_enable();
bool board_output_is_enable();

int board_input_data(int16_t *data, int size);

int board_output_data(int16_t *data, int size);
//int board_output_data_by_speed(int16_t *data, int size, float speed); //0.5 //2倍速， 1.25 //0.75倍速， 1.5 //0.5倍速
void board_input_set_gain(float gain);

int board_input_get_gain();

typedef enum  {
    VOLUME_MAP_TYPE_DEFAULT = 0,
    VOLUME_MAP_TYPE_LOGARITHMIC_FUNCTION = 1,
    VOLUME_MAP_TYPE_CUSTOM = 2,
}voleme_map_type_t;

typedef struct  {
    voleme_map_type_t type;
    union {
        int32_t custome_db_value[11];
        struct {
            int32_t min;
            int32_t max;
            int32_t k;
        }logarithmic;
    };
}volume_map_params_t;

int board_output_set_volume_map(volume_map_params_t * );

#endif
