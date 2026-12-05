#include <string.h>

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
#include "tal_api.h"
#include "tal_cli.h"
#include "tkl_ota.h"
#include "tuya_authorize.h"
#include "tuya_iot.h"
#include "tuya_iot_dp.h"

#ifndef PROJECT_VERSION
#define PROJECT_VERSION "1.0.0"
#endif

static tuya_iot_client_t cloud_client;
static tuya_iot_license_t cloud_license;
static THREAD_HANDLE cloud_thread;
static bool cloud_ready;
static bool cloud_online;
static bool wifi_managed;
static bool pairing_active;
static bool local_repair;
static bool ota_busy;
static uint32_t ota_activity_ms;
static bool save_requested;
static bool save_completed;
static bool feed_requested;
static int target_brightness = -1;
static int target_volume = -1;
static int target_sleep = -1;
static bool state_force_sync;
static int last_rep_brightness = -1;
static int last_rep_volume = -1;
static int last_rep_sleep = -1;
static int last_rep_battery = -1;
static int last_rep_fish = -1;

#define CLOUD_OTA_IDLE_TIMEOUT_MS 30000u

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
    return tkl_ota_data_process(pack, remain_len);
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
        PR_NOTICE("Cloud connected (event=%d)", (int)event->id);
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
        if (event->value.asInteger > 0) {
            pocket_tank_clock_set((int64_t)event->value.asInteger);
        }
        break;
    case TUYA_EVENT_UPGRADE_NOTIFY: {
        cJSON *upgrade = event->value.asJSON;
        cJSON *ver = upgrade ? cJSON_GetObjectItem(upgrade, "version") : NULL;
        cJSON *sz = upgrade ? cJSON_GetObjectItem(upgrade, "size") : NULL;
        PR_NOTICE("Cloud OTA notify: version=%s size=%s",
                  cJSON_IsString(ver) ? ver->valuestring : "?",
                  cJSON_IsString(sz) ? sz->valuestring : "?");
        __atomic_store_n(&ota_activity_ms, tal_system_get_millisecond(), __ATOMIC_RELEASE);
        __atomic_store_n(&ota_busy, true, __ATOMIC_RELEASE);
        __atomic_store_n(&save_requested, true, __ATOMIC_RELEASE);
        break;
    }
    case TUYA_EVENT_RESET:
        PR_NOTICE("Cloud device reset requested (%d)", (int)event->value.asInteger);
        __atomic_store_n(&cloud_online, false, __ATOMIC_RELEASE);
        if (!__atomic_load_n(&local_repair, __ATOMIC_ACQUIRE)) {
            request_save_and_wait(2000);
        }
        break;
    case TUYA_EVENT_RESET_COMPLETE:
        if (__atomic_exchange_n(&local_repair, false, __ATOMIC_ACQ_REL)) {
            PR_NOTICE("Cloud reset complete, entering pairing mode");
            __atomic_store_n(&pairing_active, true, __ATOMIC_RELEASE);
        } else {
            PR_NOTICE("Cloud reset complete, rebooting");
            tal_system_reset();
        }
        break;
    default:
        break;
    }
}

static void cloud_worker(void *arg)
{
    (void)arg;
    for (;;) {
        tuya_iot_yield(&cloud_client);
        tal_system_sleep(20);
    }
}

static void cloud_ensure_netmgr(void)
{
#if defined(ENABLE_WIFI) && (ENABLE_WIFI == 1)
    if (!__atomic_load_n(&wifi_managed, __ATOMIC_ACQUIRE)) {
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
    if (__atomic_load_n(&cloud_online, __ATOMIC_ACQUIRE)) {
        PR_NOTICE("Cloud pairing ignored: already connected to Tuya Cloud");
        return false;
    }
    if (__atomic_load_n(&pairing_active, __ATOMIC_ACQUIRE)) {
        return true;
    }
    cloud_ensure_netmgr();
    if (tuya_iot_activated(&cloud_client)) {
        PR_NOTICE("Cloud offline: resetting activation to re-pair");
        __atomic_store_n(&local_repair, true, __ATOMIC_RELEASE);
        if (tuya_iot_reset(&cloud_client) != OPRT_OK || !cloud_ensure_thread()) {
            __atomic_store_n(&local_repair, false, __ATOMIC_RELEASE);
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
        return false;
    }
    if (!cloud_ensure_thread()) {
        return false;
    }
    __atomic_store_n(&pairing_active, true, __ATOMIC_RELEASE);
    PR_NOTICE("Cloud pairing started by user");
    return true;
}

void pocket_tank_cloud_stop_pairing(void)
{
    if (!pocket_tank_cloud_initialized() || !__atomic_load_n(&pairing_active, __ATOMIC_ACQUIRE)) {
        return;
    }
    __atomic_store_n(&local_repair, false, __ATOMIC_RELEASE);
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
    dp_obj_t dp = { .id = POCKET_TANK_DP_FEED, .type = PROP_BOOL, .value = { .dp_bool = false } };
    tuya_iot_dp_obj_report(&cloud_client, NULL, &dp, 1, 0);
}

void pocket_tank_cloud_sync_state(uint8_t brightness, uint8_t volume, bool asleep, int battery_pct, int fish_count)
{
    if (!__atomic_load_n(&cloud_online, __ATOMIC_ACQUIRE)) return;
    const bool force = __atomic_exchange_n(&state_force_sync, false, __ATOMIC_ACQ_REL);
    dp_obj_t dps[6];
    uint16_t count = 0;

    if (force) {
        dps[count++] = (dp_obj_t){ .id = POCKET_TANK_DP_FEED, .type = PROP_BOOL, .value = { .dp_bool = false } };
    }
    if (force || (int)brightness != last_rep_brightness) {
        dps[count++] = (dp_obj_t){ .id = POCKET_TANK_DP_BRIGHTNESS, .type = PROP_VALUE, .value = { .dp_value = brightness } };
        last_rep_brightness = brightness;
    }
    if (force || (int)volume != last_rep_volume) {
        dps[count++] = (dp_obj_t){ .id = POCKET_TANK_DP_VOLUME, .type = PROP_VALUE, .value = { .dp_value = volume } };
        last_rep_volume = volume;
    }
    if (force || (asleep ? 1 : 0) != last_rep_sleep) {
        dps[count++] = (dp_obj_t){ .id = POCKET_TANK_DP_SLEEP_MODE, .type = PROP_BOOL, .value = { .dp_bool = asleep } };
        last_rep_sleep = asleep ? 1 : 0;
    }
    if (battery_pct >= 0 && (force || battery_pct != last_rep_battery)) {
        dps[count++] = (dp_obj_t){ .id = POCKET_TANK_DP_BATTERY_PCT, .type = PROP_VALUE, .value = { .dp_value = battery_pct } };
        last_rep_battery = battery_pct;
    }
    if (fish_count >= 0 && (force || fish_count != last_rep_fish)) {
        dps[count++] = (dp_obj_t){ .id = POCKET_TANK_DP_FISH_COUNT, .type = PROP_VALUE, .value = { .dp_value = fish_count } };
        last_rep_fish = fish_count;
    }
    if (count > 0) {
        tuya_iot_dp_obj_report(&cloud_client, NULL, dps, count, 0);
    }
}

void pocket_tank_cloud_print_status(void)
{
    tuya_iot_license_t lic = { 0 };
    const bool has_lic = tuya_authorize_read(&lic) == OPRT_OK;
    PR_NOTICE("Cloud: pid=%s ver=%s ready=%d activated=%d online=%d pairing=%d wifi_mgr=%d ota_busy=%d auth=%s",
              TUYA_PRODUCT_ID[0] ? TUYA_PRODUCT_ID : "(none)",
              PROJECT_VERSION,
              (int)pocket_tank_cloud_initialized(),
              (int)pocket_tank_cloud_activated(),
              (int)__atomic_load_n(&cloud_online, __ATOMIC_ACQUIRE),
              (int)pocket_tank_cloud_pairing_active(),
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
    tuya_iot_stop(&cloud_client);
    PR_NOTICE("Cloud client stopped");
}

void pocket_tank_cloud_reset(void)
{
    if (!pocket_tank_cloud_initialized()) {
        PR_WARN("Cloud not initialized");
        return;
    }
    tuya_iot_reset(&cloud_client);
    PR_NOTICE("Cloud client reset triggered");
}
