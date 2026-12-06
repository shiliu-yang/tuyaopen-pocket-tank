#ifndef POCKET_TANK_CLOUD_H
#define POCKET_TANK_CLOUD_H

#include <stdbool.h>
#include <stdint.h>

#define POCKET_TANK_DP_FEED        101
#define POCKET_TANK_DP_BRIGHTNESS  102
#define POCKET_TANK_DP_SLEEP_MODE  103
#define POCKET_TANK_DP_BATTERY_PCT 104
#define POCKET_TANK_DP_VOLUME      106
/* DP 105 is reserved for standard basic_private (Privacy Mode) on Tuya products. */
#define POCKET_TANK_DP_FISH_COUNT  107

#ifndef TUYA_PRODUCT_ID
#if defined(TANK_ROUND)
#define TUYA_PRODUCT_ID "6suz8cevwurdrij2"
#elif defined(POCKET_TANK_TUYA_BOARD)
#define TUYA_PRODUCT_ID "bu51yzfgreyovu6l"
#else
#define TUYA_PRODUCT_ID ""
#endif
#endif

void pocket_tank_cloud_init(void);
bool pocket_tank_cloud_initialized(void);
bool pocket_tank_cloud_online(void);
bool pocket_tank_cloud_activated(void);
bool pocket_tank_cloud_wifi_managed(void);
bool pocket_tank_cloud_pairing_active(void);
bool pocket_tank_cloud_begin_pairing(void);
void pocket_tank_cloud_stop_pairing(void);
void pocket_tank_cloud_ble_acquire_for_link(void);
void pocket_tank_cloud_ble_release_from_link(void);
bool pocket_tank_cloud_ota_busy(void);
bool pocket_tank_cloud_take_save_request(void);
void pocket_tank_cloud_mark_saved(void);
void pocket_tank_cloud_request_save(void);
void pocket_tank_cloud_request_brightness(uint8_t level);
void pocket_tank_cloud_queue_action(int action);
int pocket_tank_cloud_take_action(void);
int64_t pocket_tank_cloud_take_utc_sync(void);
bool pocket_tank_cloud_take_feed_request(void);
int pocket_tank_cloud_take_brightness_request(void);
int pocket_tank_cloud_take_volume_request(void);
int pocket_tank_cloud_take_sleep_request(void);
void pocket_tank_cloud_report_fed(void);
void pocket_tank_cloud_sync_state(uint8_t brightness, uint8_t volume, bool asleep, int battery_pct, int fish_count);
void pocket_tank_cloud_print_status(void);
void pocket_tank_cloud_start(void);
void pocket_tank_cloud_stop(void);
void pocket_tank_cloud_reset(void);

#endif
