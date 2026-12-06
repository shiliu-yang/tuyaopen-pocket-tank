#ifndef POCKET_TANK_EXPERIMENTAL_H
#define POCKET_TANK_EXPERIMENTAL_H

#include "shelf.h"

bool pocket_tank_experimental_active(void);
void pocket_tank_experimental_init(const shelf_tank_t *entry);
void pocket_tank_experimental_tick(float dt);
void pocket_tank_experimental_draw(uint16_t *frame, bool show_shelf_button);
void pocket_tank_experimental_touch(float x, float y, bool down);
bool pocket_tank_experimental_feed(void);
bool pocket_tank_experimental_shelf_hit(float x, float y);

#endif
