#ifndef POCKET_TANK_PORT_H
#define POCKET_TANK_PORT_H

#include "tank.h"

#define POCKET_TANK_MOUNT "/sdcard"
#define POCKET_TANK_FOLDER POCKET_TANK_MOUNT "/pocket-tank/"
#define POCKET_TANK_DEFAULT_BRIGHTNESS 100

void pocket_tank_run(void);
bool pocket_tank_shelf_init(void);
bool pocket_tank_kv_init(void);
uint8_t pocket_tank_load_brightness(void);
bool pocket_tank_save_brightness(uint8_t level);
void pocket_tank_set_brightness(uint8_t level);
void pocket_tank_request_sleep_toggle(void);
const char *pocket_tank_advisor_start(void);
goal_t pocket_tank_advise(const tank_t *tank, int fish, bool request);

#endif
