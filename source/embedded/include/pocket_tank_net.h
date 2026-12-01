#ifndef POCKET_TANK_NET_H
#define POCKET_TANK_NET_H

#include <stdint.h>
#include "pocket_tank_ota.h"

void pocket_tank_net_init(void);
int64_t pocket_tank_net_utc(void);
bool pocket_tank_net_download(const pocket_tank_ota_offer_t *offer);
int pocket_tank_net_download_status(int *percent);

#endif
