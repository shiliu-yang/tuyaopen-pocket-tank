#ifndef POCKET_TANK_OTA_H
#define POCKET_TANK_OTA_H

#include <stdbool.h>
#include <stdint.h>

#define POCKET_TANK_OTA_URL_MAX 160
#define POCKET_TANK_OTA_DOWNLOAD POCKET_TANK_FOLDER "firmware.download"

typedef struct {
    uint32_t size;
    uint8_t sha256[32];
    char url[POCKET_TANK_OTA_URL_MAX];
} pocket_tank_ota_offer_t;

typedef enum {
    TANK_OTA_IDLE, TANK_OTA_VERIFY, TANK_OTA_WRITE, TANK_OTA_READBACK,
    TANK_OTA_READY, TANK_OTA_FAILED, TANK_OTA_RESTART_REQUIRED,
} pocket_tank_ota_state_t;

bool pocket_tank_ota_offer(pocket_tank_ota_offer_t *offer);
bool pocket_tank_ota_begin(const pocket_tank_ota_offer_t *offer);
pocket_tank_ota_state_t pocket_tank_ota_poll(int *percent);
bool pocket_tank_ota_commit(void);
pocket_tank_ota_state_t pocket_tank_ota_cancel(void);

#endif
