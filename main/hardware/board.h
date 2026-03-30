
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

int board_input_data(int16_t *data, int size);

int board_output_data(int16_t *data, int size);
int board_output_data_by_speed(int16_t *data, int size, float speed); //0.5 //2倍速， 1.25 //0.75倍速， 1.5 //0.5倍速

#endif
