#ifndef POCKET_TANK_UI_H
#define POCKET_TANK_UI_H

#include "tank.h"

void pocket_tank_ui_init(tank_t *tank);
void pocket_tank_ui_touch(tank_t *tank, float x, float y, bool down, uint32_t now);
void pocket_tank_ui_update(tank_t *tank, float dt);
void pocket_tank_ui_draw(tank_t *tank, uint16_t *frame);
bool pocket_tank_ui_calibrating(void);
bool pocket_tank_ui_update_busy(void);
int pocket_tank_ui_quarter(int normal, int sensed);
void pocket_tank_ui_calibrate_point(float *x, float *y, int quarter);
void pocket_tank_ui_suspend(tank_t *tank);
uint8_t pocket_tank_ui_brightness(void);
void pocket_tank_ui_load_brightness(void);
void pocket_tank_ui_set_brightness(uint8_t level, bool apply_panel);
uint8_t pocket_tank_ui_volume(void);
void pocket_tank_ui_set_volume(uint8_t level, bool play_feedback);
void pocket_tank_ui_apply_utc(tank_t *tank, int64_t utc);

#endif
