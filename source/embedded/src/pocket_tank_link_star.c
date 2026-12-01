#include <stddef.h>
#include "pocket_tank_link_star.h"

#define LINK_WIRE_HDR_BYTES 12u
#define LINK_WIRE_MAX_BYTES 250u
#define LINK_WIRE_MAGIC_LO 0x4cu
#define LINK_WIRE_MAGIC_HI 0x4bu
#define LINK_WIRE_PROTO 1u

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int find_slot(const link_star_t *star, uint16_t conn_handle)
{
    if (!star || conn_handle == POCKET_TANK_LINK_HANDLE_NONE) return -1;
    for (int i = 0; i < (int)POCKET_TANK_LINK_STAR_MAX; ++i) {
        if (star->slots[i].active && star->slots[i].conn_handle == conn_handle) return i;
    }
    return -1;
}

static int collect_targets(const link_star_t *star, uint32_t to_uid, uint16_t exclude_conn, uint16_t *out, int max)
{
    if (!star || !out || max <= 0) return 0;
    int count = 0;
    for (int i = 0; i < (int)POCKET_TANK_LINK_STAR_MAX && count < max; ++i) {
        const link_star_slot_t *s = &star->slots[i];
        if (!s->active || s->conn_handle == exclude_conn || !s->ready) continue;
        if (to_uid == 0 || s->tank_uid == to_uid) out[count++] = s->conn_handle;
    }
    /* Fall back to ready slots that have not sent their first beacon yet. */
    if (to_uid != 0 && count == 0) {
        for (int i = 0; i < (int)POCKET_TANK_LINK_STAR_MAX && count < max; ++i) {
            const link_star_slot_t *s = &star->slots[i];
            if (!s->active || s->conn_handle == exclude_conn || !s->ready) continue;
            if (s->tank_uid == 0) out[count++] = s->conn_handle;
        }
    }
    return count;
}

void link_star_reset(link_star_t *star)
{
    if (!star) return;
    for (int i = 0; i < (int)POCKET_TANK_LINK_STAR_MAX; ++i) {
        star->slots[i].conn_handle = POCKET_TANK_LINK_HANDLE_NONE;
        star->slots[i].tank_uid = 0;
        star->slots[i].active = false;
        star->slots[i].ready = false;
    }
}

bool link_star_add(link_star_t *star, uint16_t conn_handle)
{
    if (!star || conn_handle == POCKET_TANK_LINK_HANDLE_NONE) return false;
    if (find_slot(star, conn_handle) >= 0) return true;
    for (int i = 0; i < (int)POCKET_TANK_LINK_STAR_MAX; ++i) {
        if (!star->slots[i].active) {
            star->slots[i].conn_handle = conn_handle;
            star->slots[i].tank_uid = 0;
            star->slots[i].active = true;
            star->slots[i].ready = false;
            return true;
        }
    }
    return false;
}

bool link_star_remove(link_star_t *star, uint16_t conn_handle)
{
    const int idx = find_slot(star, conn_handle);
    if (idx < 0) return false;
    star->slots[idx].conn_handle = POCKET_TANK_LINK_HANDLE_NONE;
    star->slots[idx].tank_uid = 0;
    star->slots[idx].active = false;
    star->slots[idx].ready = false;
    return true;
}

bool link_star_set_ready(link_star_t *star, uint16_t conn_handle, bool ready)
{
    const int idx = find_slot(star, conn_handle);
    if (idx < 0) return false;
    star->slots[idx].ready = ready;
    return true;
}

bool link_star_has_conn(const link_star_t *star, uint16_t conn_handle)
{
    return find_slot(star, conn_handle) >= 0;
}

bool link_star_is_ready(const link_star_t *star, uint16_t conn_handle)
{
    const int idx = find_slot(star, conn_handle);
    return idx >= 0 && star->slots[idx].ready;
}

int link_star_conn_count(const link_star_t *star)
{
    if (!star) return 0;
    int n = 0;
    for (int i = 0; i < (int)POCKET_TANK_LINK_STAR_MAX; ++i) {
        if (star->slots[i].active) ++n;
    }
    return n;
}

int link_star_ready_count(const link_star_t *star)
{
    if (!star) return 0;
    int n = 0;
    for (int i = 0; i < (int)POCKET_TANK_LINK_STAR_MAX; ++i) {
        if (star->slots[i].active && star->slots[i].ready) ++n;
    }
    return n;
}

int link_star_snapshot_conns(const link_star_t *star, uint16_t *out, int max)
{
    if (!star || !out || max <= 0) return 0;
    int n = 0;
    for (int i = 0; i < (int)POCKET_TANK_LINK_STAR_MAX && n < max; ++i) {
        if (star->slots[i].active) {
            out[n++] = star->slots[i].conn_handle;
        }
    }
    return n;
}

bool link_star_parse_header(const uint8_t *bytes, uint16_t length, uint32_t *from_uid, uint32_t *to_uid)
{
    if (!bytes || length < LINK_WIRE_HDR_BYTES || length > LINK_WIRE_MAX_BYTES) return false;
    if (bytes[0] != LINK_WIRE_MAGIC_LO || bytes[1] != LINK_WIRE_MAGIC_HI ||
        bytes[2] != LINK_WIRE_PROTO || bytes[3] == 0) {
        return false;
    }
    if (from_uid) *from_uid = read_le32(bytes + 4);
    if (to_uid) *to_uid = read_le32(bytes + 8);
    return true;
}

int link_star_tx_targets(const link_star_t *star, uint32_t to_uid, uint16_t *out, int max)
{
    return collect_targets(star, to_uid, POCKET_TANK_LINK_HANDLE_NONE, out, max);
}

bool link_star_rx_route(link_star_t *star, uint32_t host_uid, uint16_t src_conn, const uint8_t *bytes,
                        uint16_t length, bool *deliver_local, uint16_t *relay_out, int relay_max, int *relay_count)
{
    if (deliver_local) *deliver_local = false;
    if (relay_count) *relay_count = 0;
    const int src_idx = find_slot(star, src_conn);
    if (src_idx < 0 || !star->slots[src_idx].ready) return false;

    uint32_t from_uid = 0, to_uid = 0;
    if (!link_star_parse_header(bytes, length, &from_uid, &to_uid) || !from_uid || from_uid == host_uid) {
        return false;
    }
    for (int i = 0; i < (int)POCKET_TANK_LINK_STAR_MAX; ++i) {
        if (i != src_idx && star->slots[i].active && star->slots[i].tank_uid == from_uid) {
            star->slots[i].tank_uid = 0;
        }
    }
    star->slots[src_idx].tank_uid = from_uid;

    if (deliver_local) *deliver_local = (to_uid == 0 || to_uid == host_uid);
    if (relay_count && relay_out && relay_max > 0 && to_uid != host_uid) {
        *relay_count = collect_targets(star, to_uid, src_conn, relay_out, relay_max);
    }
    return true;
}
