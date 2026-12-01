#include <string.h>
#include "pocket_tank_link.h"
#include "render.h"
#include "tal_api.h"
#include "tank_link.h"
#include "tkl_bluetooth.h"

#undef LIST_HEAD
#include "ble_hs.h"

#define LINK_ATT_MTU (LINK_FRAME_MAX + 3)
#define LINK_BLE_TIMEOUT_MS 25000u
#define HANDLE_NONE UINT16_MAX

typedef struct {
    uint16_t connection;
    uint16_t length;
    uint8_t bytes[LINK_FRAME_MAX];
} link_packet_t;

static const ble_uuid128_t service_uuid = BLE_UUID128_INIT(
    0xd8, 0x09, 0x6c, 0xee, 0x52, 0x91, 0x4c, 0x83, 0xb2, 0xfd, 0xe7, 0xe2, 0x2c, 0x18, 0xb1, 0x9b);
static const ble_uuid128_t packet_uuid = BLE_UUID128_INIT(
    0xd9, 0x09, 0x6c, 0xee, 0x52, 0x91, 0x4c, 0x83, 0xb2, 0xfd, 0xe7, 0xe2, 0x2c, 0x18, 0xb1, 0x9b);

static QUEUE_HANDLE received;
static uint16_t local_value;
static uint16_t connection = HANDLE_NONE;
static uint16_t remote_value, remote_end, remote_cccd;
static tank_ble_status_t status;
static bool initiated, host_role, connected_once;
static uint32_t started_ms, touch_ms;
static link_t *engine;

static bool enqueue(uint16_t conn, struct os_mbuf *data)
{
    link_packet_t packet = { .connection = conn };
    if (!data || ble_hs_mbuf_to_flat(data, packet.bytes, sizeof(packet.bytes), &packet.length) != 0 ||
        packet.length == 0) return false;
    return tal_queue_post(received, &packet, 0) == OPRT_OK;
}

static int write_packet(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *context, void *arg)
{
    (void)attr;
    (void)arg;
    if (context->op != BLE_GATT_ACCESS_OP_WRITE_CHR ||
        conn != __atomic_load_n(&connection, __ATOMIC_ACQUIRE)) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    return enqueue(conn, context->om) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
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

static int got_subscription(uint16_t conn, const struct ble_gatt_error *error, struct ble_gatt_attr *attr, void *arg)
{
    (void)conn;
    (void)attr;
    (void)arg;
    report_status(error->status == 0 ? TANK_BLE_READY : TANK_BLE_FAILED);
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
    if (error->status != BLE_HS_EDONE || !remote_cccd ||
        ble_gattc_write_flat(conn, remote_cccd, notify, sizeof(notify), got_subscription, NULL) != 0) {
        report_status(TANK_BLE_FAILED);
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
    if (error->status != BLE_HS_EDONE || !remote_value ||
        ble_gattc_disc_all_dscs(conn, remote_value, remote_end, got_descriptor, NULL) != 0) {
        report_status(TANK_BLE_FAILED);
    }
    return 0;
}

static int got_service(uint16_t conn, const struct ble_gatt_error *error, const struct ble_gatt_svc *service, void *arg)
{
    (void)arg;
    static uint16_t start;
    if (error->status == 0) {
        start = service->start_handle;
        remote_end = service->end_handle;
        return 0;
    }
    if (error->status != BLE_HS_EDONE || !remote_end ||
        ble_gattc_disc_chrs_by_uuid(conn, start, remote_end, &packet_uuid.u, got_characteristic, NULL) != 0) {
        report_status(TANK_BLE_FAILED);
    }
    return 0;
}

static int got_mtu(uint16_t conn, const struct ble_gatt_error *error, uint16_t mtu, void *arg)
{
    (void)arg;
    if (error->status != 0 || mtu < LINK_ATT_MTU ||
        ble_gattc_disc_svc_by_uuid(conn, &service_uuid.u, got_service, NULL) != 0) {
        report_status(TANK_BLE_FAILED);
    }
    return 0;
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    if (pocket_tank_link_status() == TANK_BLE_OFF) {
        if (event->type == BLE_GAP_EVENT_CONNECT && event->connect.status == 0) {
            ble_gap_terminate(event->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        }
        return 0;
    }
    switch (event->type) {
    case BLE_GAP_EVENT_DISC: {
        struct ble_hs_adv_fields fields;
        if (ble_hs_adv_parse_fields(&fields, event->disc.data, event->disc.length_data) != 0) break;
        for (int i = 0; i < fields.num_uuids128; ++i) {
            if (ble_uuid_cmp(&fields.uuids128[i].u, &service_uuid.u) != 0) continue;
            uint8_t own_address;
            if (ble_hs_id_infer_auto(0, &own_address) != 0 || ble_gap_disc_cancel() != 0 ||
                ble_gap_connect(own_address, &event->disc.addr, 10000, NULL, gap_event, NULL) != 0) {
                report_status(TANK_BLE_FAILED);
            }
            break;
        }
        break;
    }
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status != 0) {
            report_status(TANK_BLE_FAILED);
            break;
        }
        __atomic_store_n(&connection, event->connect.conn_handle, __ATOMIC_RELEASE);
        if (!__atomic_load_n(&host_role, __ATOMIC_ACQUIRE) &&
            ble_gattc_exchange_mtu(event->connect.conn_handle, got_mtu, NULL) != 0) {
            report_status(TANK_BLE_FAILED);
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        __atomic_store_n(&connection, HANDLE_NONE, __ATOMIC_RELEASE);
        report_status(TANK_BLE_FAILED);
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == local_value) {
            if (event->subscribe.cur_notify && ble_att_mtu(event->subscribe.conn_handle) >= LINK_ATT_MTU)
                report_status(TANK_BLE_READY);
            else if (pocket_tank_link_status() == TANK_BLE_READY) report_status(TANK_BLE_FAILED);
        }
        break;
    case BLE_GAP_EVENT_NOTIFY_RX:
        if (event->notify_rx.attr_handle == remote_value) {
            enqueue(event->notify_rx.conn_handle, event->notify_rx.om);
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
    (void)to; /* There is one BLE peer. The Link frame carries its logical destination. */
    if (pocket_tank_link_status() != TANK_BLE_READY || size <= 0 || size > LINK_FRAME_MAX) return;
    const uint16_t conn = __atomic_load_n(&connection, __ATOMIC_ACQUIRE);
    if (conn == HANDLE_NONE) return;
    if (__atomic_load_n(&host_role, __ATOMIC_ACQUIRE)) {
        struct os_mbuf *packet = ble_hs_mbuf_from_flat(bytes, size);
        if (packet) ble_gattc_notify_custom(conn, local_value, packet);
    } else {
        ble_gattc_write_no_rsp_flat(conn, remote_value, bytes, size);
    }
}

static bool start_discovery(bool host)
{
    uint8_t address;
    if (ble_hs_id_infer_auto(0, &address) != 0) return false;
    if (!host) {
        const struct ble_gap_disc_params parameters = { .passive = 1, .filter_duplicates = 1 };
        return ble_gap_disc(address, LINK_BLE_TIMEOUT_MS, &parameters, gap_event, NULL) == 0;
    }
    const struct ble_hs_adv_fields fields = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .uuids128 = &service_uuid, .num_uuids128 = 1, .uuids128_is_complete = 1,
    };
    const struct ble_gap_adv_params parameters = { .conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN };
    return ble_gap_adv_set_fields(&fields) == 0 &&
           ble_gap_adv_start(address, NULL, LINK_BLE_TIMEOUT_MS, &parameters, gap_event, NULL) == 0;
}

bool pocket_tank_link_start(tank_t *tank, bool host)
{
    if (__atomic_load_n(&connection, __ATOMIC_ACQUIRE) != HANDLE_NONE) return false;
    if (!received && tal_queue_create_init(&received, sizeof(link_packet_t), 8) != OPRT_OK) return false;
    if (!engine) {
        engine = tal_psram_malloc(link_size());
        if (!engine) return false;
        const link_host_t callbacks = tank_link_host(tank, send_packet);
        link_init(engine, tank->uid, &callbacks, tal_system_get_random(UINT32_MAX), tal_system_get_millisecond());
    }
    if (!initiated) {
        if (tkl_ble_stack_init(TKL_BLE_ROLE_SERVER | TKL_BLE_ROLE_CLIENT) != OPRT_OK ||
            ble_att_set_preferred_mtu(LINK_ATT_MTU) != 0) return false;
        initiated = true;
    }
    remote_value = remote_end = remote_cccd = 0;
    connected_once = false;
    __atomic_store_n(&host_role, host, __ATOMIC_RELEASE);
    __atomic_store_n(&status, TANK_BLE_WAITING, __ATOMIC_RELEASE);
    started_ms = tal_system_get_millisecond();
    if (start_discovery(host)) {
        link_mode(engine, true);
        return true;
    }
    report_status(TANK_BLE_FAILED);
    return false;
}

void pocket_tank_link_stop(void)
{
    if (engine) link_sleep(engine);
    const tank_ble_status_t previous = __atomic_exchange_n(&status, TANK_BLE_OFF, __ATOMIC_ACQ_REL);
    if (previous == TANK_BLE_OFF || !initiated) return;
    ble_gap_adv_stop();
    ble_gap_disc_cancel();
    ble_gap_conn_cancel();
    const uint16_t conn = __atomic_load_n(&connection, __ATOMIC_ACQUIRE);
    if (conn != HANDLE_NONE) ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    render_link_leave();
}

tank_ble_status_t pocket_tank_link_status(void)
{
    return __atomic_load_n(&status, __ATOMIC_ACQUIRE);
}

void pocket_tank_link_poll(tank_t *tank, uint32_t now)
{
    if (!engine) return;
    tank_ble_status_t state = pocket_tank_link_status();
    if (state == TANK_BLE_WAITING && now - started_ms >= LINK_BLE_TIMEOUT_MS) {
        pocket_tank_link_stop();
        __atomic_store_n(&status, TANK_BLE_FAILED, __ATOMIC_RELEASE);
        state = TANK_BLE_FAILED;
    }
    if (state == TANK_BLE_FAILED && connected_once) {
        link_sleep(engine);
        connected_once = false;
    }
    link_packet_t packet;
    for (int i = 0; i < 8 && tal_queue_fetch(received, &packet, 0) == OPRT_OK; ++i) {
        if (state == TANK_BLE_READY && packet.connection == __atomic_load_n(&connection, __ATOMIC_ACQUIRE)) {
            link_rx(engine, packet.bytes, packet.length, -50, now);
        }
    }
    if (state == TANK_BLE_READY) connected_once = true;
    link_tick(engine, now);
    tank_link_tick(tank, engine);
    link_ev_t event;
    while (link_poll(engine, &event)) tank_link_event(tank, engine, &event);
}

bool pocket_tank_link_touch(float x, float y, bool down, uint32_t now)
{
    if (!engine || pocket_tank_link_status() != TANK_BLE_READY) return false;
    link_view_t view;
    link_view(engine, &view);
    const float dt = (now - touch_ms) / 1000.0f;
    touch_ms = now;
    switch (render_link_touch(&view, x, y, down, dt > 0.1f ? 0.1f : dt)) {
    case LINK_UI_ARM_LEFT: link_arm(engine, LINK_LEFT); break;
    case LINK_UI_ARM_RIGHT: link_arm(engine, LINK_RIGHT); break;
    case LINK_UI_CLOSE_LEFT: link_close(engine, LINK_LEFT); break;
    case LINK_UI_CLOSE_RIGHT: link_close(engine, LINK_RIGHT); break;
    case LINK_UI_DISCONNECT: pocket_tank_link_stop(); break;
    case LINK_UI_DONE: link_mode(engine, false); render_link_leave(); return true;
    }
    return false;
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
