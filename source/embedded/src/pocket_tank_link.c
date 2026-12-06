#include <string.h>
#include "pocket_tank_cloud.h"
#include "pocket_tank_experimental.h"

struct cli_command {
    const char *name;
    const char *help;
    void (*function)(char *pcWriteBuffer, int xWriteBufferLen, int argc, char **argv);
};
extern int cli_register_commands(const struct cli_command *commands, int num_commands);
#include "pocket_tank_link.h"
#include "pocket_tank_link_star.h"
#include "render.h"
#include "setup.h"
#include "tal_api.h"
#include "tank_link.h"
#include "tkl_bluetooth.h"

#undef LIST_HEAD
#include "ble_hs.h"

#define LINK_ATT_MTU (LINK_FRAME_MAX + 3)
#define LINK_BLE_TIMEOUT_MS 30000u
#define LINK_SCAN_INIT_MIN_MS 1200u
#define LINK_SCAN_INIT_JITTER_MS 1200u
#define LINK_SCAN_PROBE_MIN_MS 600u
#define LINK_SCAN_PROBE_JITTER_MS 400u
#define LINK_ADV_WINDOW_MIN_MS 1800u
#define LINK_ADV_WINDOW_JITTER_MS 800u
#define LINK_RX_CAP 32u
#define LINK_RX_POLL_BATCH 32

typedef enum {
    AUTO_IDLE,
    AUTO_SCAN,
    AUTO_CONNECTING,
    AUTO_ADV,
    AUTO_HOST,
    AUTO_CLIENT,
} link_auto_phase_t;

typedef struct {
    uint16_t connection;
    uint16_t length;
    uint8_t bytes[LINK_FRAME_MAX];
} link_packet_t;

static const ble_uuid128_t service_uuid = BLE_UUID128_INIT(
    0xd8, 0x09, 0x6c, 0xee, 0x52, 0x91, 0x4c, 0x83, 0xb2, 0xfd, 0xe7, 0xe2, 0x2c, 0x18, 0xb1, 0x9b);
static const ble_uuid128_t packet_uuid = BLE_UUID128_INIT(
    0xd9, 0x09, 0x6c, 0xee, 0x52, 0x91, 0x4c, 0x83, 0xb2, 0xfd, 0xe7, 0xe2, 0x2c, 0x18, 0xb1, 0x9b);

static MUTEX_HANDLE peer_lock, rx_lock;
static link_packet_t *rx_ring;
static uint32_t rx_head, rx_count;
static uint16_t local_value;
static uint16_t client_conn = POCKET_TANK_LINK_HANDLE_NONE;
static uint16_t remote_value, remote_end, remote_cccd;
static link_star_t host_star;
static tank_ble_status_t status;
static link_auto_phase_t auto_phase;
static bool initiated, host_role, connected_once, restart_pending;
static bool host_want_adv, join_want_disc;
static uint32_t started_ms, phase_deadline_ms, touch_ms, host_adv_retry_at, join_disc_retry_at;
static uint32_t local_uid;
static link_t *engine;
static uint32_t sd_peer;
static bool sd_dial;

static uint32_t jitter_ms(uint32_t base, uint32_t span)
{
    if (!span) return base;
    return base + ((local_uid ^ tal_system_get_random(UINT32_MAX)) % span);
}

static void rx_clear(void)
{
    if (!rx_lock) return;
    tal_mutex_lock(rx_lock);
    rx_head = rx_count = 0;
    tal_mutex_unlock(rx_lock);
}

static bool rx_push(uint16_t conn, struct os_mbuf *data)
{
    if (!rx_ring || !rx_lock || !data) return false;
    link_packet_t packet = { .connection = conn };
    if (ble_hs_mbuf_to_flat(data, packet.bytes, sizeof(packet.bytes), &packet.length) != 0 ||
        packet.length == 0) {
        return false;
    }
    tal_mutex_lock(rx_lock);
    const bool ok = rx_count < LINK_RX_CAP;
    if (ok) {
        rx_ring[(rx_head + rx_count) % LINK_RX_CAP] = packet;
        ++rx_count;
    }
    tal_mutex_unlock(rx_lock);
    return ok;
}

static bool rx_pop(link_packet_t *out)
{
    if (!rx_ring || !rx_lock || !out) return false;
    tal_mutex_lock(rx_lock);
    const bool ok = rx_count > 0;
    if (ok) {
        *out = rx_ring[rx_head];
        rx_head = (rx_head + 1u) % LINK_RX_CAP;
        --rx_count;
    }
    tal_mutex_unlock(rx_lock);
    return ok;
}

static bool conn_tracked(uint16_t conn)
{
    if (conn == POCKET_TANK_LINK_HANDLE_NONE || !peer_lock) return false;
    tal_mutex_lock(peer_lock);
    const bool ok = __atomic_load_n(&host_role, __ATOMIC_ACQUIRE)
                        ? link_star_has_conn(&host_star, conn)
                        : (client_conn == conn);
    tal_mutex_unlock(peer_lock);
    return ok;
}

static void drain_sd_news(const tank_t *tank)
{
    int edge = 0, amount = 0, verdict = 0;
    for (;;) {
        const int kind = tank_link_sd_news(&edge, &amount, &verdict);
        if (kind == TL_SD_NONE) break;
        render_link_sd_news(kind, edge, amount, verdict, tank->clock);
    }
}

static int write_packet(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *context, void *arg)
{
    (void)attr;
    (void)arg;
    if (context->op != BLE_GATT_ACCESS_OP_WRITE_CHR || !conn_tracked(conn)) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    return rx_push(conn, context->om) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

int pocket_tank_ble_register(void)
{
    static struct ble_gatt_chr_def characteristics[] = {
        { .uuid = &packet_uuid.u, .access_cb = write_packet, .val_handle = &local_value,
          .flags = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY },
        { 0 },
    };
    static const struct ble_gatt_svc_def services[] = {
        { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &service_uuid.u, .characteristics = characteristics },
        { 0 },
    };
    const int error = ble_gatts_count_cfg(services);
    return error ? error : ble_gatts_add_svcs(services);
}

static void report_status(tank_ble_status_t next)
{
    if (__atomic_load_n(&status, __ATOMIC_ACQUIRE) != TANK_BLE_OFF) {
        __atomic_store_n(&status, next, __ATOMIC_RELEASE);
    }
}

static void notify_targets(const uint16_t *targets, int count, const uint8_t *bytes, int size)
{
    for (int i = 0; i < count; ++i) {
        struct os_mbuf *packet = ble_hs_mbuf_from_flat(bytes, size);
        if (packet) ble_gattc_notify_custom(targets[i], local_value, packet);
    }
}

static int got_subscription(uint16_t conn, const struct ble_gatt_error *error, struct ble_gatt_attr *attr, void *arg)
{
    (void)attr;
    (void)arg;
    PR_NOTICE("Tank Link got_subscription conn=%u status=%d", conn, error->status);
    if (error->status == 0) {
        report_status(TANK_BLE_READY);
    } else {
        report_status(TANK_BLE_FAILED);
        ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    }
    return 0;
}

static int got_descriptor(uint16_t conn, const struct ble_gatt_error *error, uint16_t value,
                          const struct ble_gatt_dsc *desc, void *arg)
{
    (void)value;
    (void)arg;
    if (error->status == 0) {
        if (ble_uuid_u16(&desc->uuid.u) == BLE_GATT_DSC_CLT_CFG_UUID16) remote_cccd = desc->handle;
        return 0;
    }
    const uint8_t notify[] = { 1, 0 };
    const int rc = (error->status == BLE_HS_EDONE && remote_cccd)
                       ? ble_gattc_write_flat(conn, remote_cccd, notify, sizeof(notify), got_subscription, NULL)
                       : -1;
    if (rc != 0) {
        PR_WARN("Tank Link got_descriptor failed conn=%u st=%d cccd=%u rc=%d", conn, error->status, remote_cccd, rc);
        report_status(TANK_BLE_FAILED);
        ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    }
    return 0;
}

static int got_characteristic(uint16_t conn, const struct ble_gatt_error *error,
                              const struct ble_gatt_chr *characteristic, void *arg)
{
    (void)arg;
    if (error->status == 0) {
        remote_value = characteristic->val_handle;
        return 0;
    }
    const int rc = (error->status == BLE_HS_EDONE && remote_value)
                       ? ble_gattc_disc_all_dscs(conn, remote_value, remote_end, got_descriptor, NULL)
                       : -1;
    if (rc != 0) {
        PR_WARN("Tank Link got_chr failed conn=%u st=%d val=%u rc=%d", conn, error->status, remote_value, rc);
        report_status(TANK_BLE_FAILED);
        ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    }
    return 0;
}

static int got_service(uint16_t conn, const struct ble_gatt_error *error, const struct ble_gatt_svc *service, void *arg)
{
    (void)arg;
    static uint16_t start;
    if (error->status == 0) {
        if (ble_uuid_cmp(&service->uuid.u, &service_uuid.u) == 0) {
            start = service->start_handle;
            remote_end = service->end_handle;
        }
        return 0;
    }
    const int rc = (error->status == BLE_HS_EDONE && remote_end)
                       ? ble_gattc_disc_chrs_by_uuid(conn, start, remote_end, &packet_uuid.u, got_characteristic, NULL)
                       : -1;
    if (rc != 0) {
        PR_WARN("Tank Link got_svc failed conn=%u st=%d end=%u rc=%d", conn, error->status, remote_end, rc);
        report_status(TANK_BLE_FAILED);
        ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    }
    return 0;
}

static int got_mtu(uint16_t conn, const struct ble_gatt_error *error, uint16_t mtu, void *arg)
{
    (void)arg;
    const int rc = (error->status == 0 && mtu >= LINK_ATT_MTU)
                       ? ble_gattc_disc_all_svcs(conn, got_service, NULL)
                       : -1;
    if (rc != 0) {
        PR_WARN("Tank Link got_mtu failed conn=%u st=%d mtu=%u rc=%d", conn, error->status, mtu, rc);
        report_status(TANK_BLE_FAILED);
        ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    } else {
        PR_NOTICE("Tank Link got_mtu ok conn=%u mtu=%u", conn, mtu);
    }
    return 0;
}

static int gap_event(struct ble_gap_event *event, void *arg);

static bool start_scan(uint32_t duration_ms)
{
    uint8_t address;
    int rc = ble_hs_id_infer_auto(0, &address);
    if (rc != 0) {
        PR_WARN("Tank Link scan id_infer rc=%d", rc);
        return false;
    }
    const struct ble_gap_disc_params parameters = { .passive = 1, .filter_duplicates = 1 };
    rc = ble_gap_disc(address, (int32_t)duration_ms, &parameters, gap_event, NULL);
    if (rc != 0) PR_WARN("Tank Link ble_gap_disc(%u) rc=%d", (unsigned)duration_ms, rc);
    return rc == 0;
}

static bool start_adv(void)
{
    uint8_t address;
    int rc = ble_hs_id_infer_auto(0, &address);
    if (rc != 0) {
        PR_WARN("Tank Link adv id_infer rc=%d", rc);
        return false;
    }
    const struct ble_hs_adv_fields fields = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .uuids128 = &service_uuid, .num_uuids128 = 1, .uuids128_is_complete = 1,
    };
    const struct ble_gap_adv_params parameters = { .conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN };
    rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        PR_WARN("Tank Link adv_set_fields rc=%d", rc);
        return false;
    }
    rc = ble_gap_adv_start(address, NULL, BLE_HS_FOREVER, &parameters, gap_event, NULL);
    if (rc != 0) PR_WARN("Tank Link adv_start rc=%d", rc);
    return rc == 0;
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    if (event->type == BLE_GAP_EVENT_DISCONNECT) {
        const uint16_t h = event->disconnect.conn.conn_handle;
        int ready_n = 0, conn_n = 0;
        bool was_host_conn = false;
        bool was_client_conn = false;
        if (peer_lock) tal_mutex_lock(peer_lock);
        if (link_star_remove(&host_star, h)) {
            was_host_conn = true;
            ready_n = link_star_ready_count(&host_star);
            conn_n = link_star_conn_count(&host_star);
        } else if (client_conn == h) {
            client_conn = POCKET_TANK_LINK_HANDLE_NONE;
            was_client_conn = true;
        }
        if (peer_lock) tal_mutex_unlock(peer_lock);
        PR_NOTICE("Tank Link DISCONNECT conn=%u reason=%d host=%d ready=%d conns=%d st=%d",
                  h, event->disconnect.reason, was_host_conn, ready_n, conn_n, (int)pocket_tank_link_status());

        if (pocket_tank_link_status() != TANK_BLE_OFF && !__atomic_load_n(&restart_pending, __ATOMIC_ACQUIRE)) {
            if (was_host_conn) {
                if (ready_n > 0) {
                    __atomic_store_n(&host_want_adv, true, __ATOMIC_RELEASE);
                } else if (conn_n == 0 && __atomic_load_n(&connected_once, __ATOMIC_ACQUIRE)) {
                    report_status(TANK_BLE_FAILED);
                } else {
                    __atomic_store_n(&auto_phase, AUTO_ADV, __ATOMIC_RELEASE);
                    __atomic_store_n(&host_want_adv, true, __ATOMIC_RELEASE);
                }
            } else if (was_client_conn) {
                report_status(TANK_BLE_FAILED);
            }
        }
        return 0;
    }

    if (pocket_tank_link_status() == TANK_BLE_OFF) {
        if (event->type == BLE_GAP_EVENT_CONNECT && event->connect.status == 0) {
            ble_gap_terminate(event->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        }
        return 0;
    }

    switch (event->type) {
    case BLE_GAP_EVENT_DISC: {
        if (__atomic_load_n(&auto_phase, __ATOMIC_ACQUIRE) != AUTO_SCAN) break;
        struct ble_hs_adv_fields fields;
        if (ble_hs_adv_parse_fields(&fields, event->disc.data, event->disc.length_data) != 0) break;
        for (int i = 0; i < fields.num_uuids128; ++i) {
            if (ble_uuid_cmp(&fields.uuids128[i].u, &service_uuid.u) != 0) continue;
            uint8_t own_address;
            __atomic_store_n(&host_role, false, __ATOMIC_RELEASE);
            __atomic_store_n(&auto_phase, AUTO_CONNECTING, __ATOMIC_RELEASE);
            if (ble_hs_id_infer_auto(0, &own_address) != 0 || ble_gap_disc_cancel() != 0 ||
                ble_gap_connect(own_address, &event->disc.addr, 8000, NULL, gap_event, NULL) != 0) {
                __atomic_store_n(&auto_phase, AUTO_SCAN, __ATOMIC_RELEASE);
                __atomic_store_n(&join_want_disc, true, __ATOMIC_RELEASE);
            }
            break;
        }
        break;
    }
    case BLE_GAP_EVENT_DISC_COMPLETE:
        if (__atomic_load_n(&auto_phase, __ATOMIC_ACQUIRE) == AUTO_SCAN &&
            pocket_tank_link_status() == TANK_BLE_WAITING) {
            __atomic_store_n(&join_want_disc, true, __ATOMIC_RELEASE);
        }
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE: {
        const link_auto_phase_t ph = __atomic_load_n(&auto_phase, __ATOMIC_ACQUIRE);
        if ((ph == AUTO_ADV || ph == AUTO_HOST) && pocket_tank_link_status() != TANK_BLE_FAILED) {
            __atomic_store_n(&host_want_adv, true, __ATOMIC_RELEASE);
        }
        break;
    }
    case BLE_GAP_EVENT_CONNECT: {
        PR_NOTICE("Tank Link CONNECT status=%d conn=%u ph=%d", event->connect.status,
                  event->connect.conn_handle, (int)__atomic_load_n(&auto_phase, __ATOMIC_ACQUIRE));
        if (event->connect.status != 0) {
            if (__atomic_load_n(&auto_phase, __ATOMIC_ACQUIRE) == AUTO_CONNECTING &&
                pocket_tank_link_status() == TANK_BLE_WAITING) {
                __atomic_store_n(&auto_phase, AUTO_SCAN, __ATOMIC_RELEASE);
                __atomic_store_n(&join_want_disc, true, __ATOMIC_RELEASE);
            }
            break;
        }
        const uint16_t h = event->connect.conn_handle;
        struct ble_gap_conn_desc desc;
        const bool is_slave = ble_gap_conn_find(h, &desc) == 0 ? (desc.role == BLE_GAP_ROLE_SLAVE)
                                                               : __atomic_load_n(&host_role, __ATOMIC_ACQUIRE);
        PR_NOTICE("Tank Link CONNECT role=%s conn=%u", is_slave ? "HOST(slave)" : "JOIN(master)", h);
        if (is_slave) {
            bool added = false, more_room = false;
            tal_mutex_lock(peer_lock);
            added = link_star_add(&host_star, h);
            more_room = link_star_conn_count(&host_star) < (int)POCKET_TANK_LINK_STAR_MAX;
            tal_mutex_unlock(peer_lock);
            if (!added) {
                ble_gap_terminate(h, BLE_ERR_CONN_LIMIT);
                break;
            }
            __atomic_store_n(&host_role, true, __ATOMIC_RELEASE);
            __atomic_store_n(&auto_phase, AUTO_HOST, __ATOMIC_RELEASE);
            if (more_room) __atomic_store_n(&host_want_adv, true, __ATOMIC_RELEASE);
        } else {
            tal_mutex_lock(peer_lock);
            client_conn = h;
            tal_mutex_unlock(peer_lock);
            __atomic_store_n(&host_role, false, __ATOMIC_RELEASE);
            __atomic_store_n(&auto_phase, AUTO_CLIENT, __ATOMIC_RELEASE);
            remote_value = remote_end = remote_cccd = 0;
            if (ble_gattc_exchange_mtu(h, got_mtu, NULL) != 0) {
                report_status(TANK_BLE_FAILED);
            }
        }
        break;
    }
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (__atomic_load_n(&host_role, __ATOMIC_ACQUIRE) && event->subscribe.attr_handle == local_value) {
            const bool ready = event->subscribe.cur_notify && ble_att_mtu(event->subscribe.conn_handle) >= LINK_ATT_MTU;
            int ready_n = 0, conn_n = 0;
            tal_mutex_lock(peer_lock);
            link_star_set_ready(&host_star, event->subscribe.conn_handle, ready);
            ready_n = link_star_ready_count(&host_star);
            conn_n = link_star_conn_count(&host_star);
            tal_mutex_unlock(peer_lock);
            if (ready) {
                __atomic_store_n(&auto_phase, AUTO_HOST, __ATOMIC_RELEASE);
                report_status(TANK_BLE_READY);
                PR_NOTICE("Tank Link auto-host peer ready (handle=%u, peers=%d)", event->subscribe.conn_handle, ready_n);
            } else if (ready_n == 0 && conn_n == 0 && pocket_tank_link_status() == TANK_BLE_READY) {
                report_status(TANK_BLE_FAILED);
            }
        }
        break;
    case BLE_GAP_EVENT_NOTIFY_RX:
        if (!__atomic_load_n(&host_role, __ATOMIC_ACQUIRE) && event->notify_rx.attr_handle == remote_value &&
            conn_tracked(event->notify_rx.conn_handle)) {
            rx_push(event->notify_rx.conn_handle, event->notify_rx.om);
        }
        break;
    default:
        break;
    }
    return 0;
}

static void send_packet(void *context, uint32_t to, const uint8_t *bytes, int size)
{
    (void)context;
    if (pocket_tank_link_status() != TANK_BLE_READY || size <= 0 || size > LINK_FRAME_MAX) return;
    if (__atomic_load_n(&host_role, __ATOMIC_ACQUIRE)) {
        uint16_t targets[POCKET_TANK_LINK_STAR_MAX];
        tal_mutex_lock(peer_lock);
        const int count = link_star_tx_targets(&host_star, to, targets, (int)POCKET_TANK_LINK_STAR_MAX);
        tal_mutex_unlock(peer_lock);
        notify_targets(targets, count, bytes, size);
    } else {
        tal_mutex_lock(peer_lock);
        const uint16_t conn = client_conn;
        tal_mutex_unlock(peer_lock);
        if (conn != POCKET_TANK_LINK_HANDLE_NONE) {
            ble_gattc_write_no_rsp_flat(conn, remote_value, bytes, size);
        }
    }
}

static bool begin_negotiation(tank_t *tank)
{
    if (!engine) {
        engine = tal_psram_malloc(link_size());
        if (!engine) return false;
        const link_host_t callbacks = tank_link_host(tank, send_packet);
        link_init(engine, tank->uid, &callbacks, tal_system_get_random(UINT32_MAX), tal_system_get_millisecond());
    }
    local_uid = tank->uid;
    if (!initiated) {
        if (tkl_ble_stack_init(TKL_BLE_ROLE_SERVER | TKL_BLE_ROLE_CLIENT) != OPRT_OK ||
            ble_att_set_preferred_mtu(LINK_ATT_MTU) != 0) {
            PR_ERR("Tank Link BLE stack init failed");
            return false;
        }
        initiated = true;
    }
    ble_gap_adv_stop();
    rx_clear();
    remote_value = remote_end = remote_cccd = 0;
    host_adv_retry_at = join_disc_retry_at = 0;
    __atomic_store_n(&restart_pending, false, __ATOMIC_RELEASE);
    __atomic_store_n(&connected_once, false, __ATOMIC_RELEASE);
    __atomic_store_n(&host_want_adv, false, __ATOMIC_RELEASE);
    __atomic_store_n(&join_want_disc, false, __ATOMIC_RELEASE);
    __atomic_store_n(&host_role, false, __ATOMIC_RELEASE);
    __atomic_store_n(&auto_phase, AUTO_SCAN, __ATOMIC_RELEASE);
    __atomic_store_n(&status, TANK_BLE_WAITING, __ATOMIC_RELEASE);
    started_ms = tal_system_get_millisecond();
    const uint32_t scan_ms = jitter_ms(LINK_SCAN_INIT_MIN_MS, LINK_SCAN_INIT_JITTER_MS);
    phase_deadline_ms = started_ms + scan_ms;
    if (start_scan(scan_ms)) {
        PR_NOTICE("Tank Link auto-negotiation started (scan=%ums, uid=0x%08x)", scan_ms, (unsigned)local_uid);
        link_mode(engine, true);
        return true;
    }
    PR_ERR("Tank Link initial BLE scan failed");
    __atomic_store_n(&auto_phase, AUTO_IDLE, __ATOMIC_RELEASE);
    report_status(TANK_BLE_FAILED);
    return false;
}

bool pocket_tank_link_start(tank_t *tank)
{
    if (pocket_tank_cloud_pairing_active()) {
        PR_WARN("Tank Link blocked: Tuya Cloud pairing is active");
        return false;
    }
    const tank_ble_status_t cur = pocket_tank_link_status();
    if (cur == TANK_BLE_WAITING || cur == TANK_BLE_READY) return false;
    pocket_tank_cloud_ble_acquire_for_link();
    if (!peer_lock && tal_mutex_create_init(&peer_lock) != OPRT_OK) return false;
    if (!rx_lock && tal_mutex_create_init(&rx_lock) != OPRT_OK) return false;
    if (!rx_ring) {
        rx_ring = tal_psram_malloc(sizeof(link_packet_t) * LINK_RX_CAP);
        if (!rx_ring) return false;
    }
    tal_mutex_lock(peer_lock);
    const bool busy = link_star_conn_count(&host_star) > 0 || client_conn != POCKET_TANK_LINK_HANDLE_NONE;
    if (!busy) {
        link_star_reset(&host_star);
        client_conn = POCKET_TANK_LINK_HANDLE_NONE;
    }
    tal_mutex_unlock(peer_lock);
    if (busy) {
        if (!engine) {
            engine = tal_psram_malloc(link_size());
            if (!engine) return false;
            const link_host_t callbacks = tank_link_host(tank, send_packet);
            link_init(engine, tank->uid, &callbacks, tal_system_get_random(UINT32_MAX), tal_system_get_millisecond());
        }
        local_uid = tank->uid;
        started_ms = tal_system_get_millisecond();
        __atomic_store_n(&auto_phase, AUTO_IDLE, __ATOMIC_RELEASE);
        __atomic_store_n(&restart_pending, true, __ATOMIC_RELEASE);
        __atomic_store_n(&status, TANK_BLE_WAITING, __ATOMIC_RELEASE);
        PR_NOTICE("Tank Link start queued: waiting for previous BLE disconnect");
        return true;
    }

    return begin_negotiation(tank);
}

void pocket_tank_link_open(void)
{
    if (engine) link_mode(engine, true);
}

void pocket_tank_link_stop(void)
{
    if (engine) link_sleep(engine);
    __atomic_store_n(&restart_pending, false, __ATOMIC_RELEASE);
    const tank_ble_status_t previous = __atomic_exchange_n(&status, TANK_BLE_OFF, __ATOMIC_ACQ_REL);
    __atomic_store_n(&auto_phase, AUTO_IDLE, __ATOMIC_RELEASE);
    __atomic_store_n(&host_want_adv, false, __ATOMIC_RELEASE);
    __atomic_store_n(&join_want_disc, false, __ATOMIC_RELEASE);
    rx_clear();
    if (previous == TANK_BLE_OFF || !initiated) return;
    ble_gap_adv_stop();
    ble_gap_disc_cancel();
    ble_gap_conn_cancel();
    uint16_t conns[POCKET_TANK_LINK_STAR_MAX + 1];
    int n_conns = 0;
    if (peer_lock) tal_mutex_lock(peer_lock);
    n_conns = link_star_snapshot_conns(&host_star, conns, (int)POCKET_TANK_LINK_STAR_MAX);
    if (client_conn != POCKET_TANK_LINK_HANDLE_NONE && n_conns < (int)(POCKET_TANK_LINK_STAR_MAX + 1)) {
        conns[n_conns++] = client_conn;
    }
    if (peer_lock) tal_mutex_unlock(peer_lock);
    for (int i = 0; i < n_conns; ++i) {
        ble_gap_terminate(conns[i], BLE_ERR_REM_USER_CONN_TERM);
    }
    pocket_tank_cloud_ble_release_from_link();
    render_link_leave();
}

tank_ble_status_t pocket_tank_link_status(void)
{
    return __atomic_load_n(&status, __ATOMIC_ACQUIRE);
}

static void tick_auto_negotiation(tank_ble_status_t state, uint32_t now)
{
    const link_auto_phase_t ph = __atomic_load_n(&auto_phase, __ATOMIC_ACQUIRE);
    if (state == TANK_BLE_WAITING) {
        if (ph == AUTO_SCAN) {
            if ((int32_t)(now - phase_deadline_ms) >= 0) {
                ble_gap_disc_cancel();
                __atomic_store_n(&join_want_disc, false, __ATOMIC_RELEASE);
                __atomic_store_n(&host_role, true, __ATOMIC_RELEASE);
                __atomic_store_n(&auto_phase, AUTO_ADV, __ATOMIC_RELEASE);
                const uint32_t adv_ms = jitter_ms(LINK_ADV_WINDOW_MIN_MS, LINK_ADV_WINDOW_JITTER_MS);
                phase_deadline_ms = now + adv_ms;
                PR_NOTICE("Tank Link phase SCAN -> ADV (%ums)", (unsigned)adv_ms);
                if (!start_adv()) {
                    __atomic_store_n(&host_want_adv, true, __ATOMIC_RELEASE);
                    host_adv_retry_at = now + 200u;
                }
            } else if (__atomic_load_n(&join_want_disc, __ATOMIC_ACQUIRE) &&
                       (int32_t)(now - join_disc_retry_at) >= 0 &&
                       !ble_gap_disc_active() && !ble_gap_conn_active()) {
                __atomic_store_n(&join_want_disc, false, __ATOMIC_RELEASE);
                const uint32_t remain = (int32_t)(phase_deadline_ms - now) > 0 ? (phase_deadline_ms - now) : 300u;
                if (!start_scan(remain < 200u ? 200u : remain)) {
                    __atomic_store_n(&join_want_disc, true, __ATOMIC_RELEASE);
                    join_disc_retry_at = now + 200u;
                }
            }
        } else if (ph == AUTO_ADV) {
            tal_mutex_lock(peer_lock);
            const int conns = link_star_conn_count(&host_star);
            tal_mutex_unlock(peer_lock);
            if (conns == 0 && (int32_t)(now - phase_deadline_ms) >= 0) {
                ble_gap_adv_stop();
                /* Re-check in case a JOIN connected right as adv stopped. */
                tal_mutex_lock(peer_lock);
                const int conns_after = link_star_conn_count(&host_star);
                tal_mutex_unlock(peer_lock);
                if (conns_after == 0) {
                    __atomic_store_n(&host_want_adv, false, __ATOMIC_RELEASE);
                    __atomic_store_n(&host_role, false, __ATOMIC_RELEASE);
                    __atomic_store_n(&auto_phase, AUTO_SCAN, __ATOMIC_RELEASE);
                    const uint32_t probe_ms = jitter_ms(LINK_SCAN_PROBE_MIN_MS, LINK_SCAN_PROBE_JITTER_MS);
                    phase_deadline_ms = now + probe_ms;
                    PR_NOTICE("Tank Link phase ADV -> SCAN (%ums)", (unsigned)probe_ms);
                    if (!start_scan(probe_ms)) {
                        __atomic_store_n(&join_want_disc, true, __ATOMIC_RELEASE);
                        join_disc_retry_at = now + 150u;
                    }
                }
            } else if (__atomic_load_n(&host_want_adv, __ATOMIC_ACQUIRE) &&
                       (int32_t)(now - host_adv_retry_at) >= 0 &&
                       !ble_gap_adv_active()) {
                if (start_adv()) {
                    __atomic_store_n(&host_want_adv, false, __ATOMIC_RELEASE);
                } else {
                    host_adv_retry_at = now + 200u;
                }
            }
        }
    }

    if ((ph == AUTO_HOST) && (state == TANK_BLE_WAITING || state == TANK_BLE_READY) &&
        __atomic_load_n(&host_want_adv, __ATOMIC_ACQUIRE) && (int32_t)(now - host_adv_retry_at) >= 0 &&
        !ble_gap_adv_active()) {
        tal_mutex_lock(peer_lock);
        const bool more_room = link_star_conn_count(&host_star) < (int)POCKET_TANK_LINK_STAR_MAX;
        tal_mutex_unlock(peer_lock);
        if (!more_room) {
            __atomic_store_n(&host_want_adv, false, __ATOMIC_RELEASE);
        } else if (start_adv()) {
            __atomic_store_n(&host_want_adv, false, __ATOMIC_RELEASE);
        } else {
            host_adv_retry_at = now + (state == TANK_BLE_READY ? 1000u : 200u);
        }
    }
}

static int cli_req; /* 1=start, 2=stop, 3=status */

static void print_link_status(void)
{
    int conns = 0, ready = 0;
    uint16_t cli_conn = POCKET_TANK_LINK_HANDLE_NONE;
    if (peer_lock) {
        tal_mutex_lock(peer_lock);
        conns = link_star_conn_count(&host_star);
        ready = link_star_ready_count(&host_star);
        cli_conn = client_conn;
        tal_mutex_unlock(peer_lock);
    }
    link_peer_info_t peers[LINK_PEERS_MAX];
    const int near = engine ? link_peers(engine, peers, LINK_PEERS_MAX) : 0;
    PR_NOTICE("Tank Link status=%d phase=%d host=%d conns=%d ready=%d client=%u near=%d adv=%d disc=%d",
              (int)pocket_tank_link_status(), (int)__atomic_load_n(&auto_phase, __ATOMIC_ACQUIRE),
              (int)__atomic_load_n(&host_role, __ATOMIC_ACQUIRE), conns, ready, (unsigned)cli_conn,
              near, ble_gap_adv_active(), ble_gap_disc_active());
}

void pocket_tank_link_cli_exec(int argc, char *argv[])
{
    if (argc >= 2 && strcmp(argv[1], "start") == 0) {
        __atomic_store_n(&cli_req, 1, __ATOMIC_RELEASE);
        PR_NOTICE("Tank Link CLI: queued start");
    } else if (argc >= 2 && strcmp(argv[1], "stop") == 0) {
        __atomic_store_n(&cli_req, 2, __ATOMIC_RELEASE);
        PR_NOTICE("Tank Link CLI: queued stop");
    } else {
        __atomic_store_n(&cli_req, 3, __ATOMIC_RELEASE);
    }
}

static void cli_tanklink_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    pocket_tank_link_cli_exec(argc, argv);
}

void pocket_tank_link_cli_init(void)
{
    static const struct cli_command cmds[] = {
        { "tanklink", "tanklink [start|stop|status]", cli_tanklink_cmd },
    };
    cli_register_commands(cmds, 1);
}

void pocket_tank_link_poll(tank_t *tank, uint32_t now)
{
    const int req = __atomic_exchange_n(&cli_req, 0, __ATOMIC_ACQ_REL);
    if (req == 1) {
        pocket_tank_link_stop();
        pocket_tank_link_start(tank);
        now = tal_system_get_millisecond();
    } else if (req == 2) {
        pocket_tank_link_stop();
    } else if (req == 3) {
        print_link_status();
    }
    if (__atomic_load_n(&restart_pending, __ATOMIC_ACQUIRE)) {
        bool busy = false;
        if (peer_lock) {
            tal_mutex_lock(peer_lock);
            busy = link_star_conn_count(&host_star) > 0 || client_conn != POCKET_TANK_LINK_HANDLE_NONE;
            if (!busy) {
                link_star_reset(&host_star);
                client_conn = POCKET_TANK_LINK_HANDLE_NONE;
            }
            tal_mutex_unlock(peer_lock);
        }
        if (!busy) {
            begin_negotiation(tank);
            now = tal_system_get_millisecond();
        }
    }
    if (!engine) {
        if (!pocket_tank_experimental_active()) {
            tank_link_tick(tank, NULL);
            drain_sd_news(tank);
        }
        return;
    }
    tank_ble_status_t state = pocket_tank_link_status();
    if (state == TANK_BLE_WAITING && (int32_t)(now - started_ms) >= (int32_t)LINK_BLE_TIMEOUT_MS) {
        PR_WARN("Tank Link timed out after %ums", (unsigned)(now - started_ms));
        pocket_tank_link_stop();
        __atomic_store_n(&status, TANK_BLE_FAILED, __ATOMIC_RELEASE);
        state = TANK_BLE_FAILED;
    }
    if (state == TANK_BLE_FAILED && __atomic_load_n(&connected_once, __ATOMIC_ACQUIRE)) {
        link_sleep(engine);
        __atomic_store_n(&connected_once, false, __ATOMIC_RELEASE);
        __atomic_store_n(&auto_phase, AUTO_IDLE, __ATOMIC_RELEASE);
        __atomic_store_n(&host_want_adv, false, __ATOMIC_RELEASE);
        ble_gap_adv_stop();
    }
    tick_auto_negotiation(state, now);

    const bool is_host = __atomic_load_n(&host_role, __ATOMIC_ACQUIRE);
    if (state == TANK_BLE_READY) {
        link_packet_t packet;
        for (int i = 0; i < LINK_RX_POLL_BATCH && rx_pop(&packet); ++i) {
            if (is_host) {
                bool deliver_local = false;
                uint16_t relay[POCKET_TANK_LINK_STAR_MAX];
                int relay_n = 0;
                tal_mutex_lock(peer_lock);
                const bool routed = link_star_rx_route(&host_star, local_uid, packet.connection, packet.bytes, packet.length,
                                                       &deliver_local, relay, (int)POCKET_TANK_LINK_STAR_MAX, &relay_n);
                tal_mutex_unlock(peer_lock);
                if (!routed) continue;
                if (deliver_local) link_rx(engine, packet.bytes, packet.length, -50, now);
                notify_targets(relay, relay_n, packet.bytes, packet.length);
            } else if (conn_tracked(packet.connection)) {
                link_rx(engine, packet.bytes, packet.length, -50, now);
            }
        }
    }
    if (state == TANK_BLE_READY) __atomic_store_n(&connected_once, true, __ATOMIC_RELEASE);
    link_tick(engine, now);
    tank_link_tick(tank, engine);
    link_ev_t event;
    while (link_poll(engine, &event)) {
        tank_link_event(tank, engine, &event);
        drain_sd_news(tank);
    }
    drain_sd_news(tank);
}

bool pocket_tank_link_touch(tank_t *tank, float x, float y, bool down, uint32_t now)
{
    if (!engine || pocket_tank_link_status() != TANK_BLE_READY) return false;
    link_view_t view;
    link_view(engine, &view);
    const float dt = (now - touch_ms) / 1000.0f;
    touch_ms = now;
    const int hit = render_link_touch(&view, x, y, down, dt > 0.1f ? 0.1f : dt);
    switch (hit) {
    case LINK_UI_ARM_LEFT: link_arm(engine, LINK_LEFT); break;
    case LINK_UI_ARM_RIGHT: link_arm(engine, LINK_RIGHT); break;
    case LINK_UI_CLOSE_LEFT: link_close(engine, LINK_LEFT); break;
    case LINK_UI_CLOSE_RIGHT: link_close(engine, LINK_RIGHT); break;
    case LINK_UI_DISCONNECT: {
        link_close(engine, LINK_LEFT);
        link_close(engine, LINK_RIGHT);
        link_tick(engine, now);
        link_ev_t event;
        while (link_poll(engine, &event)) {
            tank_link_event(tank, engine, &event);
            drain_sd_news(tank);
        }
        pocket_tank_link_stop();
        break;
    }
    case LINK_UI_SD_LEFT:
    case LINK_UI_SD_RIGHT: {
        const int edge = hit == LINK_UI_SD_LEFT ? LINK_LEFT : LINK_RIGHT;
        if (tank_link_sd_pending(tank)) {
            render_link_sd_news(TL_SD_BUSY, edge, 0, 0, tank->clock);
            break;
        }
        setup_begin_sdgift(tank, edge, view.edge[edge].badge);
        sd_peer = link_neighbor(engine, (link_edge_t)edge);
        sd_dial = true;
        break;
    }
    case LINK_UI_DONE: link_mode(engine, false); render_link_leave(); return true;
    }
    return false;
}

void pocket_tank_link_sd_send(tank_t *tank, int edge, int amount)
{
    if (!tank) return;
    const int result = engine && pocket_tank_link_status() == TANK_BLE_READY && !(sd_dial && !sd_peer)
                           ? tank_link_sd_send(tank, engine, edge, sd_peer, amount)
                           : TL_SD_NO_DOOR;
    sd_dial = false;
    render_link_sd_news(result, edge, amount, 0, tank->clock);
}

void pocket_tank_link_reset(void)
{
    pocket_tank_link_stop();
    if (engine) tal_psram_free(engine);
    engine = NULL;
}

void pocket_tank_link_draw(tank_t *tank, uint16_t *frame)
{
    link_view_t view;
    link_view(engine, &view);
    render_tank(tank, frame, TANK_W);
    render_link_mode(&view, frame, TANK_W, tank->clock);
}

void pocket_tank_link_draw_doors(tank_t *tank, uint16_t *frame)
{
    if (!engine || (!tank->door_open[LINK_LEFT] && !tank->door_open[LINK_RIGHT])) return;
    link_view_t view;
    link_view(engine, &view);
    render_link_doors(&view, frame, TANK_W, tank->clock);
}
