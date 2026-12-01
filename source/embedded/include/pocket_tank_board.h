#ifndef POCKET_TANK_BOARD_H
#define POCKET_TANK_BOARD_H

#include <stdbool.h>
#include <stdint.h>

void pocket_tank_clock_init(void);
bool pocket_tank_clock_set(int64_t utc);

#if defined(TANK_ROUND)
void pocket_tank_board_init(void);
void pocket_tank_board_poll(uint32_t now, bool rotate);
unsigned pocket_tank_board_quarter(void);
bool pocket_tank_board_battery(int *percent, int *millivolts, int *state);
bool pocket_tank_board_poweroff_requested(void);
void pocket_tank_board_poweroff(void);
#endif

#endif
