#ifndef POCKET_TANK_LINK_STAR_H
#define POCKET_TANK_LINK_STAR_H

#include <stdbool.h>
#include <stdint.h>

#define POCKET_TANK_LINK_STAR_MAX 5u
#define POCKET_TANK_LINK_HANDLE_NONE UINT16_MAX

typedef struct {
    uint16_t conn_handle;
    uint32_t tank_uid;
    bool active;
    bool ready;
} link_star_slot_t;

typedef struct {
    link_star_slot_t slots[POCKET_TANK_LINK_STAR_MAX];
} link_star_t;

/** Reset all peer slots to empty disconnected state. */
void link_star_reset(link_star_t *star);

/** Register a connected peer handle in the first free slot. */
bool link_star_add(link_star_t *star, uint16_t conn_handle);

/** Remove a disconnected peer handle from the table. */
bool link_star_remove(link_star_t *star, uint16_t conn_handle);

/** Mark a connected peer handle as GATT-ready or unready. */
bool link_star_set_ready(link_star_t *star, uint16_t conn_handle, bool ready);

/** Return true if conn_handle is currently tracked in any slot. */
bool link_star_has_conn(const link_star_t *star, uint16_t conn_handle);

/** Return true if conn_handle is tracked and ready for link traffic. */
bool link_star_is_ready(const link_star_t *star, uint16_t conn_handle);

/** Count currently connected peer slots. */
int link_star_conn_count(const link_star_t *star);

/** Count currently GATT-ready peer slots. */
int link_star_ready_count(const link_star_t *star);

/** Copy all active connection handles into out, returning the copied count. */
int link_star_snapshot_conns(const link_star_t *star, uint16_t *out, int max);

/** Validate a Link wire frame header and extract its source and target tank UIDs. */
bool link_star_parse_header(const uint8_t *bytes, uint16_t length, uint32_t *from_uid, uint32_t *to_uid);

/** Collect destination handles for a frame originating from the star host itself. */
int link_star_tx_targets(const link_star_t *star, uint32_t to_uid, uint16_t *out, int max);

/** Bind src_conn's tank UID and decide local delivery plus star-relay target handles. */
bool link_star_rx_route(link_star_t *star, uint32_t host_uid, uint16_t src_conn, const uint8_t *bytes,
                        uint16_t length, bool *deliver_local, uint16_t *relay_out, int relay_max, int *relay_count);

#endif
