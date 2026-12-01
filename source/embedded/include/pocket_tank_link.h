#ifndef POCKET_TANK_BLE_LINK_H
#define POCKET_TANK_BLE_LINK_H

#include "tank.h"

typedef enum {
    TANK_BLE_OFF,
    TANK_BLE_WAITING,
    TANK_BLE_READY,
    TANK_BLE_FAILED,
} tank_ble_status_t;

bool pocket_tank_link_start(tank_t *tank);
void pocket_tank_link_cli_init(void);
void pocket_tank_link_open(void);
void pocket_tank_link_stop(void);
void pocket_tank_link_reset(void);
void pocket_tank_link_poll(tank_t *tank, uint32_t now);
tank_ble_status_t pocket_tank_link_status(void);
bool pocket_tank_link_touch(tank_t *tank, float x, float y, bool down, uint32_t now);
void pocket_tank_link_sd_send(tank_t *tank, int edge, int amount);
void pocket_tank_link_draw(tank_t *tank, uint16_t *frame);
void pocket_tank_link_draw_doors(tank_t *tank, uint16_t *frame);

#endif
