#include <string.h>

#include "ble_mgr.h"
#include "cJSON.h"
#include "netcfg.h"
#include "netmgr.h"
#if defined(ENABLE_WIFI) && (ENABLE_WIFI == 1)
#include "netconn_wifi.h"
#endif
#include "pocket_tank.h"
#include "pocket_tank_board.h"
#include "pocket_tank_cli.h"
#include "pocket_tank_cloud.h"
#include "pocket_tank_link.h"
#include "pocket_tank_ui.h"
#include "tal_api.h"
#include "tal_cli.h"
#include "tkl_ota.h"
#include "tuya_authorize.h"
#include "tuya_iot.h"
#include "tuya_iot_dp.h"
#include "update.h"

#ifndef PROJECT_VERSION
#define PROJECT_VERSION "1.0.0"
#endif

enum {
    REPAIR_NONE = 0,
    REPAIR_TO_PAIR = 1,
    REPAIR_CANCELLED = 2,
};

static tuya_iot_client_t cloud_client;
static tuya_iot_license_t cloud_license;
static THREAD_HANDLE cloud_thread;
static MUTEX_HANDLE dp_lock;
static bool cloud_ready;
static bool cloud_online;
static bool wifi_managed;
static bool pairing_active;
static int repair_mode;
static int pending_action;
static bool ota_busy;
static uint32_t ota_activity_ms;
static bool save_requested;
static bool save_completed;
static bool feed_requested;
static bool report_fed_pending;
static int target_brightness = -1;
static int target_volume = -1;
static int target_sleep = -1;
static int64_t pending_cloud_utc;
static bool state_force_sync;
static bool snap_valid;
static uint8_t snap_brightness;
static uint8_t snap_volume;
static bool snap_asleep;
static int snap_battery = -1;
static int snap_fish = -1;
static uint32_t snap_slider_ms;
static bool last_rep_failed;
static uint32_t last_rep_fail_ms;
static int last_rep_brightness = -1;
static int last_rep_volume = -1;
static int last_rep_sleep = -1;
static int last_rep_battery = -1;
static int last_rep_fish = -1;

#define CLOUD_OTA_IDLE_TIMEOUT_MS 30000u
#define CLOUD_SLIDER_DEBOUNCE_MS 250u
#define CLOUD_DP_RETRY_BACKOFF_MS 1000u

static void request_save_and_wait(uint32_t timeout_ms)
{
    __atomic_store_n(&save_completed, false, __ATOMIC_RELEASE);
    __atomic_store_n(&save_requested, true, __ATOMIC_RELEASE);
    const uint32_t start = tal_system_get_millisecond();
    while (!__atomic_load_n(&save_completed, __ATOMIC_ACQUIRE) &&
           tal_system_get_millisecond() - start < timeout_ms) {
        tal_system_sleep(20);
    }
}

static OPERATE_RET cloud_ota_start_notify(uint32_t image_size, TUYA_OTA_TYPE_E type, TUYA_OTA_PATH_E path)
{
    if (pocket_tank_ui_update_busy()) {
        PR_WARN("Cloud OTA rejected: local firmware update is already in progress");
        return OPRT_COM_ERROR;
    }
    PR_NOTICE("Cloud OTA start: size=%u type=%d path=%d", (unsigned)image_size, (int)type, (int)path);
    __atomic_store_n(&ota_activity_ms, tal_system_get_millisecond(), __ATOMIC_RELEASE);
    __atomic_store_n(&ota_busy, true, __ATOMIC_RELEASE);
    __atomic_store_n(&save_requested, true, __ATOMIC_RELEASE);
    const OPERATE_RET ret = tkl_ota_start_notify(image_size, type, path);
    if (ret != OPRT_OK) {
        __atomic_store_n(&ota_busy, false, __ATOMIC_RELEASE);
    }
    return ret;
}

static OPERATE_RET cloud_ota_data_process(TUYA_OTA_DATA_T *pack, uint32_t *remain_len)
{
    __atomic_store_n(&ota_activity_ms, tal_system_get_millisecond(), __ATOMIC_RELEASE);
    const OPERATE_RET ret = tkl_ota_data_process(pack, remain_len);
    if (ret != OPRT_OK) {
        PR_ERR("Cloud OTA write failed: %d", ret);
        __atomic_store_n(&ota_busy, false, __ATOMIC_RELEASE);
    }
    return ret;
}

static OPERATE_RET cloud_ota_end_notify(BOOL_T reset)
{
    if (reset) {
        PR_NOTICE("Cloud OTA finished, saving tank before reboot");
        request_save_and_wait(2000);
    }
    const OPERATE_RET ret = tkl_ota_end_notify(reset);
    if (ret != OPRT_OK || !reset) {
        __atomic_store_n(&ota_busy, false, __ATOMIC_RELEASE);
    }
    return ret;
}

static const TAL_OTA_CBS_T cloud_ota_cbs = {
    .start_notify = cloud_ota_start_notify,
    .data_process = cloud_ota_data_process,
    .end_notify = cloud_ota_end_notify,
};

static bool cloud_network_check(void)
{
    netmgr_status_e status = NETMGR_LINK_DOWN;
    netmgr_conn_get(NETCONN_AUTO, NETCONN_CMD_STATUS, &status);
    return status != NETMGR_LINK_DOWN;
}

static void cloud_event_handler(tuya_iot_client_t *client, tuya_event_msg_t *event)
{
    (void)client;
    if (!event) return;
    switch (event->id) {
    case TUYA_EVENT_BIND_START:
        __atomic_store_n(&pairing_active, true, __ATOMIC_RELEASE);
        PR_NOTICE("Cloud pairing started (PID=%s, ver=%s)", TUYA_PRODUCT_ID, PROJECT_VERSION);
        break;
    case TUYA_EVENT_BINDED_NOTIFY:
    case TUYA_EVENT_ACTIVATE_SUCCESSED:
        PR_NOTICE("Cloud activated (event=%d)", (int)event->id);
        break;
    case TUYA_EVENT_MQTT_CONNECTED:
        __atomic_store_n(&pairing_active, false, __ATOMIC_RELEASE);
        __atomic_store_n(&cloud_online, true, __ATOMIC_RELEASE);
        __atomic_store_n(&state_force_sync, true, __ATOMIC_RELEASE);
        PR_NOTICE("Cloud connected (ver=%s, event=%d)", PROJECT_VERSION, (int)event->id);
        break;
    case TUYA_EVENT_DP_RECEIVE_OBJ: {
        dp_obj_recv_t *dpobj = event->value.dpobj;
        if (!dpobj) break;
        for (uint32_t i = 0; i < dpobj->dpscnt; ++i) {
            dp_obj_t *dp = &dpobj->dps[i];
            if (dp->id == POCKET_TANK_DP_FEED && dp->type == PROP_BOOL) {
                if (dp->value.dp_bool) {
                    __atomic_store_n(&feed_requested, true, __ATOMIC_RELEASE);
                    PR_NOTICE("Cloud DP: feed requested");
                }
            } else if (dp->id == POCKET_TANK_DP_BRIGHTNESS && dp->type == PROP_VALUE) {
                int val = dp->value.dp_value;
                if (val < 5) val = 5;
                if (val > 100) val = 100;
                __atomic_store_n(&target_brightness, val, __ATOMIC_RELEASE);
                PR_NOTICE("Cloud DP: brightness=%d", val);
            } else if (dp->id == POCKET_TANK_DP_VOLUME && dp->type == PROP_VALUE) {
                int val = dp->value.dp_value;
                if (val < 0) val = 0;
                if (val > 100) val = 100;
                __atomic_store_n(&target_volume, val, __ATOMIC_RELEASE);
                PR_NOTICE("Cloud DP: volume=%d", val);
            } else if (dp->id == POCKET_TANK_DP_SLEEP_MODE && dp->type == PROP_BOOL) {
                __atomic_store_n(&target_sleep, dp->value.dp_bool ? 1 : 0, __ATOMIC_RELEASE);
                PR_NOTICE("Cloud DP: sleep_mode=%d", dp->value.dp_bool ? 1 : 0);
            }
        }
        break;
    }
    case TUYA_EVENT_MQTT_DISCONNECT:
        __atomic_store_n(&cloud_online, false, __ATOMIC_RELEASE);
        PR_NOTICE("Cloud MQTT disconnected");
        break;
    case TUYA_EVENT_TIMESTAMP_SYNC:
        if (event->value.asInteger > 0 && dp_lock) {
            tal_mutex_lock(dp_lock);
            pending_cloud_utc = (int64_t)event->value.asInteger;
            tal_mutex_unlock(dp_lock);
        }
        break;
    case TUYA_EVENT_UPGRADE_NOTIFY: {
        cJSON *upgrade = event->value.asJSON;
        cJSON *ver = upgrade ? cJSON_GetObjectItem(upgrade, "version") : NULL;
        cJSON *sz = upgrade ? cJSON_GetObjectItem(upgrade, "size") : NULL;
        PR_NOTICE("Cloud OTA notify: version=%s size=%s",
                  cJSON_IsString(ver) ? ver->valuestring : "?",
                  cJSON_IsString(sz) ? sz->valuestring : "?");
        if (pocket_tank_ui_update_busy()) {
            PR_WARN("Cloud OTA notify ignored while local firmware update is busy");
            break;
        }
        __atomic_store_n(&ota_activity_ms, tal_system_get_millisecond(), __ATOMIC_RELEASE);
        __atomic_store_n(&ota_busy, true, __ATOMIC_RELEASE);
        __atomic_store_n(&save_requested, true, __ATOMIC_RELEASE);
        break;
    }
    case TUYA_EVENT_RESET:
        PR_NOTICE("Cloud device reset requested (%d)", (int)event->value.asInteger);
        __atomic_store_n(&cloud_online, false, __ATOMIC_RELEASE);
        if (__atomic_load_n(&repair_mode, __ATOMIC_ACQUIRE) == REPAIR_NONE) {
            request_save_and_wait(2000);
        }
        break;
    case TUYA_EVENT_RESET_COMPLETE: {
        const int mode = __atomic_exchange_n(&repair_mode, REPAIR_NONE, __ATOMIC_ACQ_REL);
        if (mode == REPAIR_TO_PAIR) {
            PR_NOTICE("Cloud reset complete, entering pairing mode");
            __atomic_store_n(&pairing_active, true, __ATOMIC_RELEASE);
        } else if (mode == REPAIR_CANCELLED) {
            PR_NOTICE("Cloud re-pair cancelled after reset");
            __atomic_store_n(&pairing_active, false, __ATOMIC_RELEASE);
            tuya_ble_set_suspended(true);
            tuya_iot_stop(&cloud_client);
        } else {
            PR_NOTICE("Cloud reset complete, rebooting");
            tal_system_reset();
        }
        break;
    }
    default:
        break;
    }
}

static void cloud_flush_dps(void)
{
    if (!__atomic_load_n(&cloud_online, __ATOMIC_ACQUIRE) || pocket_tank_cloud_ota_busy()) return;
    const uint32_t now = tal_system_get_millisecond();
    if (last_rep_failed && now - last_rep_fail_ms < CLOUD_DP_RETRY_BACKOFF_MS) return;

    if (__atomic_load_n(&report_fed_pending, __ATOMIC_ACQUIRE)) {
        dp_obj_t dp = { .id = POCKET_TANK_DP_FEED, .type = PROP_BOOL, .value = { .dp_bool = false } };
        if (tuya_iot_dp_obj_report(&cloud_client, NULL, &dp, 1, 0) == OPRT_OK) {
            __atomic_store_n(&report_fed_pending, false, __ATOMIC_RELEASE);
            last_rep_failed = false;
        } else {
            last_rep_failed = true;
            last_rep_fail_ms = now;
            return;
        }
    }

    if (!dp_lock) return;
    tal_mutex_lock(dp_lock);
    const bool valid = snap_valid;
    const uint8_t brightness = snap_brightness;
    const uint8_t volume = snap_volume;
    const bool asleep = snap_asleep;
    const int battery_pct = snap_battery;
    const int fish_count = snap_fish;
    const uint32_t slider_ms = snap_slider_ms;
    tal_mutex_unlock(dp_lock);
    if (!valid) return;

    const bool force = __atomic_load_n(&state_force_sync, __ATOMIC_ACQUIRE);
    const bool slider_settled = (now - slider_ms) >= CLOUD_SLIDER_DEBOUNCE_MS;
    dp_obj_t dps[6];
    uint16_t count = 0;
    bool rep_bright = false, rep_vol = false, rep_sleep = false, rep_bat = false, rep_fish = false;

    if (force) {
        dps[count++] = (dp_obj_t){ .id = POCKET_TANK_DP_FEED, .type = PROP_BOOL, .value = { .dp_bool = false } };
    }
    if (force || ((int)brightness != last_rep_brightness && (last_rep_brightness < 0 || slider_settled))) {
        dps[count++] = (dp_obj_t){ .id = POCKET_TANK_DP_BRIGHTNESS, .type = PROP_VALUE, .value = { .dp_value = brightness } };
        rep_bright = true;
    }
    if (force || ((int)volume != last_rep_volume && (last_rep_volume < 0 || slider_settled))) {
        dps[count++] = (dp_obj_t){ .id = POCKET_TANK_DP_VOLUME, .type = PROP_VALUE, .value = { .dp_value = volume } };
        rep_vol = true;
    }
    if (force || (asleep ? 1 : 0) != last_rep_sleep) {
        dps[count++] = (dp_obj_t){ .id = POCKET_TANK_DP_SLEEP_MODE, .type = PROP_BOOL, .value = { .dp_bool = asleep } };
        rep_sleep = true;
    }
    if (battery_pct >= 0 && (force || battery_pct != last_rep_battery)) {
        dps[count++] = (dp_obj_t){ .id = POCKET_TANK_DP_BATTERY_PCT, .type = PROP_VALUE, .value = { .dp_value = battery_pct } };
        rep_bat = true;
    }
    if (fish_count >= 0 && (force || fish_count != last_rep_fish)) {
        dps[count++] = (dp_obj_t){ .id = POCKET_TANK_DP_FISH_COUNT, .type = PROP_VALUE, .value = { .dp_value = fish_count } };
        rep_fish = true;
    }
    if (count > 0) {
        if (tuya_iot_dp_obj_report(&cloud_client, NULL, dps, count, 0) == OPRT_OK) {
            last_rep_failed = false;
            if (force) __atomic_store_n(&state_force_sync, false, __ATOMIC_RELEASE);
            if (rep_bright) last_rep_brightness = brightness;
            if (rep_vol) last_rep_volume = volume;
            if (rep_sleep) last_rep_sleep = asleep ? 1 : 0;
            if (rep_bat) last_rep_battery = battery_pct;
            if (rep_fish) last_rep_fish = fish_count;
        } else {
            last_rep_failed = true;
            last_rep_fail_ms = now;
        }
    }
}

static void cloud_worker(void *arg)
{
    (void)arg;
    for (;;) {
        tuya_iot_yield(&cloud_client);
        cloud_flush_dps();
        tal_system_sleep(20);
    }
}

static void cloud_ensure_netmgr(void)
{
#if defined(ENABLE_WIFI) && (ENABLE_WIFI == 1)
    if (!__atomic_load_n(&wifi_managed, __ATOMIC_ACQUIRE)) {
        net_port_off();
        netmgr_init(NETCONN_WIFI);
        netmgr_conn_set(NETCONN_WIFI, NETCONN_CMD_NETCFG,
                        &(netcfg_args_t){ .type = NETCFG_TUYA_BLE | NETCFG_TUYA_WIFI_AP });
        __atomic_store_n(&wifi_managed, true, __ATOMIC_RELEASE);
    }
#endif
}

static bool cloud_ensure_thread(void)
{
    if (cloud_thread == NULL) {
        THREAD_CFG_T config = {
            .stackDepth = 4096,
            .priority = THREAD_PRIO_2,
            .thrdname = "tank_cloud",
        };
        if (tal_thread_create_and_start(&cloud_thread, NULL, NULL, cloud_worker, NULL, &config) != OPRT_OK) {
            PR_ERR("Cannot start tank_cloud thread");
            return false;
        }
    }
    return true;
}

void pocket_tank_cloud_init(void)
{
    if (!pocket_tank_kv_init()) {
        PR_ERR("Cloud init skipped: KV init failed");
        return;
    }
    if (!dp_lock && tal_mutex_create_init(&dp_lock) != OPRT_OK) {
        PR_ERR("Cloud init skipped: DP lock failed");
        return;
    }
    tal_sw_timer_init();
    tal_workq_init();
    tal_cli_init();
    tuya_authorize_init();
    pocket_tank_cli_init();
    tal_ota_register_cbs(&cloud_ota_cbs);

    if (TUYA_PRODUCT_ID[0] == '\0') {
        PR_NOTICE("Cloud OTA disabled: no PID configured for %s", PLATFORM_BOARD);
        return;
    }

    if (tuya_authorize_read(&cloud_license) != OPRT_OK) {
#if defined(TUYA_OPENSDK_UUID) && defined(TUYA_OPENSDK_AUTHKEY)
        cloud_license.uuid = TUYA_OPENSDK_UUID;
        cloud_license.authkey = TUYA_OPENSDK_AUTHKEY;
#else
        PR_WARN("Cloud OTA waiting for device license (PID=%s): write UUID/AuthKey via firmware authorize",
                TUYA_PRODUCT_ID);
        return;
#endif
    }

    const int rt = tuya_iot_init(&cloud_client, &(const tuya_iot_config_t){
                                                    .software_ver = PROJECT_VERSION,
                                                    .productkey = TUYA_PRODUCT_ID,
                                                    .uuid = cloud_license.uuid,
                                                    .authkey = cloud_license.authkey,
                                                    .event_handler = cloud_event_handler,
                                                    .network_check = cloud_network_check,
                                                });
    if (rt != OPRT_OK) {
        PR_ERR("tuya_iot_init failed: %d", rt);
        return;
    }
    __atomic_store_n(&cloud_ready, true, __ATOMIC_RELEASE);
    /* Keep Tuya BLE suspended outside explicit pairing so Tank Link gets exclusive BLE radio access. */
    tuya_ble_set_suspended(true);

    /* Only auto-connect when the device is already bound to Tuya Cloud.
     * Unbound devices stay offline until the user explicitly taps TUYA CLOUD -> START PAIRING. */
    if (!tuya_iot_activated(&cloud_client)) {
        PR_NOTICE("Cloud standby (unbound, PID=%s ver=%s): tap TUYA CLOUD to pair",
                  TUYA_PRODUCT_ID, PROJECT_VERSION);
        return;
    }

    cloud_ensure_netmgr();
    tuya_iot_start(&cloud_client);
    if (!cloud_ensure_thread()) {
        return;
    }
    PR_NOTICE("Cloud OTA ready: PID=%s version=%s", TUYA_PRODUCT_ID, PROJECT_VERSION);
}

void pocket_tank_cloud_ble_acquire_for_link(void)
{
    /* Suspend Tuya BLE advertising & monitor timer first, then ensure the shared
     * NimBLE stack is initialized with both Tuya 0xFD50 and Tank Link GATT services
     * so entering Tank Link before first pairing never locks out Tuya BLE pairing. */
    tuya_ble_set_suspended(true);
    if (pocket_tank_cloud_initialized() && !__atomic_load_n(&wifi_managed, __ATOMIC_ACQUIRE)) {
        cloud_ensure_netmgr();
    }
}

void pocket_tank_cloud_ble_release_from_link(void)
{
    /* Keep Tuya BLE suspended until the user explicitly starts cloud pairing. */
    tuya_ble_set_suspended(true);
}

bool pocket_tank_cloud_initialized(void)
{
    return __atomic_load_n(&cloud_ready, __ATOMIC_ACQUIRE);
}

bool pocket_tank_cloud_online(void)
{
    return __atomic_load_n(&cloud_online, __ATOMIC_ACQUIRE);
}

bool pocket_tank_cloud_activated(void)
{
    return __atomic_load_n(&cloud_ready, __ATOMIC_ACQUIRE) && tuya_iot_activated(&cloud_client);
}

bool pocket_tank_cloud_wifi_managed(void)
{
    return __atomic_load_n(&wifi_managed, __ATOMIC_ACQUIRE);
}

bool pocket_tank_cloud_pairing_active(void)
{
    return __atomic_load_n(&pairing_active, __ATOMIC_ACQUIRE);
}

bool pocket_tank_cloud_begin_pairing(void)
{
    if (!pocket_tank_cloud_initialized()) {
        PR_WARN("Cloud pairing unavailable: not initialized");
        return false;
    }
    if (pocket_tank_link_status() != TANK_BLE_OFF) {
        PR_WARN("Cloud pairing blocked: Tank Link is active");
        return false;
    }
    if (__atomic_load_n(&cloud_online, __ATOMIC_ACQUIRE)) {
        PR_NOTICE("Cloud pairing ignored: already connected to Tuya Cloud");
        return false;
    }
    if (__atomic_load_n(&pairing_active, __ATOMIC_ACQUIRE)) {
        return true;
    }
    tuya_ble_set_suspended(false);
    cloud_ensure_netmgr();
    if (tuya_iot_activated(&cloud_client)) {
        PR_NOTICE("Cloud offline: resetting activation to re-pair");
        __atomic_store_n(&repair_mode, REPAIR_TO_PAIR, __ATOMIC_RELEASE);
        if (tuya_iot_reset(&cloud_client) != OPRT_OK || !cloud_ensure_thread()) {
            __atomic_store_n(&repair_mode, REPAIR_NONE, __ATOMIC_RELEASE);
            tuya_ble_set_suspended(true);
            return false;
        }
        __atomic_store_n(&pairing_active, true, __ATOMIC_RELEASE);
        return true;
    }
    if (cloud_client.token_get.sem) {
        while (tal_semaphore_wait(cloud_client.token_get.sem, 0) == OPRT_OK) {
        }
    }
    if (tuya_iot_start(&cloud_client) != OPRT_OK) {
        PR_WARN("Cloud pairing start failed (state=%u)", (unsigned)cloud_client.state);
        tuya_ble_set_suspended(true);
        return false;
    }
    if (!cloud_ensure_thread()) {
        tuya_ble_set_suspended(true);
        return false;
    }
    tuya_ble_adv_update();
    __atomic_store_n(&pairing_active, true, __ATOMIC_RELEASE);
    PR_NOTICE("Cloud pairing started by user");
    return true;
}

void pocket_tank_cloud_stop_pairing(void)
{
    if (!pocket_tank_cloud_initialized() || !__atomic_load_n(&pairing_active, __ATOMIC_ACQUIRE)) {
        return;
    }
    int expected = REPAIR_TO_PAIR;
    __atomic_compare_exchange_n(&repair_mode, &expected, REPAIR_CANCELLED, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
    tuya_ble_set_suspended(true);
    netcfg_stop(NETCFG_STOP_ALL_CFG_MODULE);
    tuya_iot_stop(&cloud_client);
    if (cloud_client.binding != NULL && cloud_client.token_get.sem) {
        cloud_client.token_get.result = OPRT_COM_ERROR;
        tal_semaphore_post(cloud_client.token_get.sem);
    }
    const uint32_t start = tal_system_get_millisecond();
    while (cloud_client.state != 0 && tal_system_get_millisecond() - start < 1200u) {
        tal_system_sleep(20);
    }
    __atomic_store_n(&pairing_active, false, __ATOMIC_RELEASE);
    PR_NOTICE("Cloud pairing stopped by user");
}

bool pocket_tank_cloud_ota_busy(void)
{
    if (!__atomic_load_n(&ota_busy, __ATOMIC_ACQUIRE)) return false;
    const uint32_t last = __atomic_load_n(&ota_activity_ms, __ATOMIC_ACQUIRE);
    if (tal_system_get_millisecond() - last > CLOUD_OTA_IDLE_TIMEOUT_MS) {
        __atomic_store_n(&ota_busy, false, __ATOMIC_RELEASE);
        return false;
    }
    return true;
}

bool pocket_tank_cloud_take_save_request(void)
{
    return __atomic_exchange_n(&save_requested, false, __ATOMIC_ACQ_REL);
}

void pocket_tank_cloud_mark_saved(void)
{
    __atomic_store_n(&save_completed, true, __ATOMIC_RELEASE);
}

void pocket_tank_cloud_request_save(void)
{
    __atomic_store_n(&save_requested, true, __ATOMIC_RELEASE);
}

void pocket_tank_cloud_request_brightness(uint8_t level)
{
    int val = (int)level;
    if (val < 5) val = 5;
    if (val > 100) val = 100;
    __atomic_store_n(&target_brightness, val, __ATOMIC_RELEASE);
}

void pocket_tank_cloud_queue_action(int action)
{
    __atomic_store_n(&pending_action, action, __ATOMIC_RELEASE);
}

int pocket_tank_cloud_take_action(void)
{
    return __atomic_exchange_n(&pending_action, 0, __ATOMIC_ACQ_REL);
}

int64_t pocket_tank_cloud_take_utc_sync(void)
{
    if (!dp_lock) return 0;
    tal_mutex_lock(dp_lock);
    const int64_t utc = pending_cloud_utc;
    pending_cloud_utc = 0;
    tal_mutex_unlock(dp_lock);
    return utc;
}

bool pocket_tank_cloud_take_feed_request(void)
{
    return __atomic_exchange_n(&feed_requested, false, __ATOMIC_ACQ_REL);
}

int pocket_tank_cloud_take_brightness_request(void)
{
    return __atomic_exchange_n(&target_brightness, -1, __ATOMIC_ACQ_REL);
}

int pocket_tank_cloud_take_volume_request(void)
{
    return __atomic_exchange_n(&target_volume, -1, __ATOMIC_ACQ_REL);
}

int pocket_tank_cloud_take_sleep_request(void)
{
    return __atomic_exchange_n(&target_sleep, -1, __ATOMIC_ACQ_REL);
}

void pocket_tank_cloud_report_fed(void)
{
    if (!__atomic_load_n(&cloud_online, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&report_fed_pending, true, __ATOMIC_RELEASE);
}

void pocket_tank_cloud_sync_state(uint8_t brightness, uint8_t volume, bool asleep, int battery_pct, int fish_count)
{
    if (!dp_lock) return;
    tal_mutex_lock(dp_lock);
    if (!snap_valid || snap_brightness != brightness || snap_volume != volume) {
        snap_slider_ms = tal_system_get_millisecond();
    }
    snap_brightness = brightness;
    snap_volume = volume;
    snap_asleep = asleep;
    snap_battery = battery_pct;
    snap_fish = fish_count;
    snap_valid = true;
    tal_mutex_unlock(dp_lock);
}

void pocket_tank_cloud_print_status(void)
{
    tuya_iot_license_t lic = { 0 };
    const bool has_lic = tuya_authorize_read(&lic) == OPRT_OK;
    PR_NOTICE("Cloud: pid=%s ver=%s ready=%d activated=%d online=%d pairing=%d ble_susp=%d wifi_mgr=%d ota_busy=%d auth=%s",
              TUYA_PRODUCT_ID[0] ? TUYA_PRODUCT_ID : "(none)",
              PROJECT_VERSION,
              (int)pocket_tank_cloud_initialized(),
              (int)pocket_tank_cloud_activated(),
              (int)__atomic_load_n(&cloud_online, __ATOMIC_ACQUIRE),
              (int)pocket_tank_cloud_pairing_active(),
              (int)tuya_ble_is_suspended(),
              (int)pocket_tank_cloud_wifi_managed(),
              (int)pocket_tank_cloud_ota_busy(),
              has_lic ? "ok" : "missing");
}

void pocket_tank_cloud_start(void)
{
    if (!pocket_tank_cloud_initialized()) {
        PR_WARN("Cloud not initialized (check PID/license)");
        return;
    }
    cloud_ensure_netmgr();
    tuya_iot_start(&cloud_client);
    if (!cloud_ensure_thread()) {
        return;
    }
    PR_NOTICE("Cloud client started");
}

void pocket_tank_cloud_stop(void)
{
    if (!pocket_tank_cloud_initialized()) {
        PR_WARN("Cloud not initialized");
        return;
    }
    __atomic_store_n(&pairing_active, false, __ATOMIC_RELEASE);
    __atomic_store_n(&cloud_online, false, __ATOMIC_RELEASE);
    tuya_ble_set_suspended(true);
    tuya_iot_stop(&cloud_client);
    PR_NOTICE("Cloud client stopped");
}

void pocket_tank_cloud_reset(void)
{
    if (!pocket_tank_cloud_initialized()) {
        PR_WARN("Cloud not initialized");
        return;
    }
    cloud_ensure_netmgr();
    tuya_iot_reset(&cloud_client);
    cloud_ensure_thread();
    PR_NOTICE("Cloud client reset triggered");
}
