#ifndef POCKET_TANK_APP_SHELF_H
#define POCKET_TANK_APP_SHELF_H

#include "tank.h"

typedef enum {
    TANK_SHELF_STAY,
    TANK_SHELF_CLOSE,
    TANK_SHELF_SETTINGS,
} tank_shelf_action_t;

void pocket_tank_shelf_open(void);
void pocket_tank_shelf_close(void);
void pocket_tank_shelf_draw(tank_t *tank, uint16_t *frame);
tank_shelf_action_t pocket_tank_shelf_touch(tank_t *tank, float x, float y, bool down, uint32_t now);

#endif
