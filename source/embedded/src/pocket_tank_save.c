#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "pocket_tank.h"
#include "progression.h"
#include "shelf.h"
#include "tal_api.h"
#include "tkl_fs.h"

#define SAVE_MAGIC 0x31535450u
#define SAVE_MAX_BYTES 16384u
#define BRIGHTNESS_KV_KEY "tank_brightness"
#define SAVE_DIR_CACHE_MAX 64u
#define SAVE_DIR_NAME_MAX 44u

#if defined(POCKET_TANK_T5AI)
#define SAVE_CACHE_RAM __attribute__((section(".psram.bss")))
#else
#define SAVE_CACHE_RAM
#endif

static SAVE_CACHE_RAM char save_dir_names[SAVE_DIR_CACHE_MAX][SAVE_DIR_NAME_MAX];
static unsigned save_dir_count;
static bool save_dir_scanned;
static bool save_dir_complete;

static const char *path_basename(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static void save_dir_scan_once(void)
{
    if (save_dir_scanned) return;
    save_dir_scanned = true;
    save_dir_count = 0;
    save_dir_complete = false;

    char dir_path[64];
    size_t len = strlen(POCKET_TANK_FOLDER);
    if (len == 0 || len >= sizeof(dir_path)) return;
    memcpy(dir_path, POCKET_TANK_FOLDER, len + 1);
    while (len > 1 && dir_path[len - 1] == '/') dir_path[--len] = '\0';

    TUYA_DIR dir = NULL;
    if (tkl_dir_open(dir_path, &dir) != 0 || !dir) return;

    TUYA_FILEINFO info = NULL;
    bool overflow = false;
    while (tkl_dir_read(dir, &info) == 0) {
        const char *name = NULL;
        if (tkl_dir_name(info, &name) != 0 || !name || !name[0]) continue;
        const size_t nlen = strlen(name);
        if (nlen >= SAVE_DIR_NAME_MAX) {
            overflow = true;
            continue;
        }
        if (save_dir_count < SAVE_DIR_CACHE_MAX) {
            memcpy(save_dir_names[save_dir_count++], name, nlen + 1);
        } else {
            overflow = true;
        }
    }
    tkl_dir_close(dir);
    save_dir_complete = !overflow;
}

static bool save_dir_maybe_exists(const char *path)
{
    save_dir_scan_once();
    if (!save_dir_complete) return true;
    const char *base = path_basename(path);
    for (unsigned i = 0; i < save_dir_count; ++i) {
        if (strcasecmp(save_dir_names[i], base) == 0) return true;
    }
    return false;
}

static void save_dir_note_added(const char *path)
{
    if (!save_dir_complete) return;
    const char *base = path_basename(path);
    for (unsigned i = 0; i < save_dir_count; ++i) {
        if (strcasecmp(save_dir_names[i], base) == 0) return;
    }
    const size_t nlen = strlen(base);
    if (save_dir_count < SAVE_DIR_CACHE_MAX && nlen < SAVE_DIR_NAME_MAX) {
        memcpy(save_dir_names[save_dir_count++], base, nlen + 1);
    } else {
        save_dir_complete = false;
    }
}

static void save_dir_note_removed(const char *path)
{
    if (!save_dir_complete) return;
    const char *base = path_basename(path);
    for (unsigned i = 0; i < save_dir_count; ++i) {
        if (strcasecmp(save_dir_names[i], base) == 0) {
            if (i + 1 < save_dir_count) {
                memcpy(save_dir_names[i], save_dir_names[save_dir_count - 1], SAVE_DIR_NAME_MAX);
            }
            --save_dir_count;
            return;
        }
    }
}

bool pocket_tank_kv_init(void)
{
    static bool ready;
    if (!ready) {
        tal_kv_cfg_t config = { .seed = "PocketTank-net01", .key = "PocketTank-kv-01" };
        ready = tal_kv_init(&config) == OPRT_OK;
    }
    return ready;
}

uint8_t pocket_tank_load_brightness(void)
{
    uint8_t level = POCKET_TANK_DEFAULT_BRIGHTNESS;
    uint8_t *data = NULL;
    size_t size = 0;
    if (pocket_tank_kv_init() && tal_kv_get(BRIGHTNESS_KV_KEY, &data, &size) == OPRT_OK) {
        if (data && size == sizeof(level) && *data >= 5 && *data <= 100) level = *data;
        tal_free(data);
    }
    return level;
}

bool pocket_tank_save_brightness(uint8_t level)
{
    return pocket_tank_kv_init() && tal_kv_set(BRIGHTNESS_KV_KEY, &level, sizeof(level)) == OPRT_OK;
}

typedef struct {
    uint32_t magic;
    uint32_t generation;
    uint32_t length;
    uint32_t crc;
} save_header_t;

static uint32_t crc_update(uint32_t crc, const void *data, size_t length)
{
    const uint8_t *bytes = data;
    while (length-- > 0) {
        crc ^= *bytes++;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return crc;
}

static uint32_t header_crc(const save_header_t *header)
{
    return crc_update(UINT32_MAX, header, offsetof(save_header_t, crc));
}

static void snapshot_path(char *path, size_t capacity, const char *key, unsigned slot)
{
#if defined(TANK_ROUND)
    /* Keep the geometry-dependent tank state separate from rectangular saves. */
    snprintf(path, capacity, POCKET_TANK_FOLDER "save-round-%s-%u.bin", key, slot);
#elif defined(POCKET_TANK_NICEMCU)
    snprintf(path, capacity, POCKET_TANK_FOLDER "save-nicemcu-%s-%u.bin", key, slot);
#elif defined(POCKET_TANK_ATK)
    snprintf(path, capacity, POCKET_TANK_FOLDER "save-atk-%s-%u.bin", key, slot);
#else
    snprintf(path, capacity, POCKET_TANK_FOLDER "save-%s-%u.bin", key, slot);
#endif
}

static bool read_snapshot(const char *key, unsigned slot, void *buffer, size_t capacity, save_header_t *header)
{
    char path[96];
    snapshot_path(path, sizeof(path), key, slot);
    if (!save_dir_maybe_exists(path)) {
        return false;
    }
    TUYA_FILE file = tkl_fopen(path, "rb");
    if (file == NULL) {
        return false;
    }

    bool valid = tkl_fread(header, sizeof(*header), file) == sizeof(*header) &&
                 header->magic == SAVE_MAGIC && header->length > 0 && header->length <= capacity;
    if (valid) {
        uint32_t crc = header_crc(header);
        uint8_t scratch[256];
        size_t offset = 0;
        while (offset < header->length) {
            size_t left = header->length - offset;
            size_t chunk = left < sizeof(scratch) ? left : sizeof(scratch);
            uint8_t *output = buffer == NULL ? scratch : (uint8_t *)buffer + offset;
            if (tkl_fread(output, chunk, file) != (int32_t)chunk) {
                break;
            }
            crc = crc_update(crc, output, chunk);
            offset += chunk;
        }
        valid = offset == header->length && ~crc == header->crc && tkl_fread(scratch, 1, file) == 0;
    }
    tkl_fclose(file);
    return valid;
}

static int latest_slot(const char *key, size_t capacity, save_header_t *latest)
{
    save_header_t first, second;
    bool a = read_snapshot(key, 0, NULL, capacity, &first);
    bool b = read_snapshot(key, 1, NULL, capacity, &second);
    if (b && (!a || (int32_t)(second.generation - first.generation) > 0)) {
        *latest = second;
        return 1;
    }
    if (a) {
        *latest = first;
        return 0;
    }
    return -1;
}

bool persist_port_blob_load(const char *key, void *buffer, size_t capacity, size_t *got)
{
    save_header_t header;
    *got = 0;
    int slot = latest_slot(key, capacity, &header);
    if (slot < 0 || !read_snapshot(key, slot, buffer, capacity, &header)) {
        return false;
    }
    *got = header.length;
    return true;
}

/* T5AI's FAT VFS passes the positive FatFs FR_NO_FILE result through stat. */
#define T5_FAT_NO_FILE 4

static bool snapshot_exists(const char *path, BOOL_T *exists)
{
    if (!save_dir_maybe_exists(path)) {
        *exists = false;
        return true;
    }
    errno = 0;
    const int result = tkl_fs_is_exist(path, exists);
    return result == OPRT_OK || result == T5_FAT_NO_FILE || (result < 0 && errno == ENOENT);
}

static bool finish_write(TUYA_FILE file, bool complete)
{
    if (complete) complete = tkl_fsync(tkl_fileno(file)) == 0;
    return tkl_fclose(file) == 0 && complete;
}

bool persist_port_blob_save(const char *key, const void *buffer, size_t length)
{
    if (length == 0 || length > SAVE_MAX_BYTES) {
        return false;
    }
    save_header_t previous;
    int active = latest_slot(key, SAVE_MAX_BYTES, &previous);
    save_header_t header = {
        .magic = SAVE_MAGIC,
        .generation = active < 0 ? 1 : previous.generation + 1,
        .length = length,
    };
    header.crc = ~crc_update(header_crc(&header), buffer, length);

    char path[96];
    snapshot_path(path, sizeof(path), key, active == 0 ? 1 : 0);
    TUYA_FILE file = tkl_fopen(path, "wb");
    if (file == NULL) {
        PR_ERR("Cannot write %s", path);
        return false;
    }
    save_dir_note_added(path);
    bool complete = tkl_fwrite(&header, sizeof(header), file) == sizeof(header) &&
                    tkl_fwrite((void *)buffer, length, file) == (int32_t)length;
    if (!finish_write(file, complete)) {
        PR_ERR("Snapshot write failed: %s", path);
        return false;
    }
    if (strcmp(key, "tank") == 0) {
        PR_NOTICE("Saved tank generation %u (%u bytes)", (unsigned)header.generation, (unsigned)length);
    }
    return true;
}

bool persist_port_blob_forget(const char *key)
{
    bool success = true;
    for (unsigned slot = 0; slot < 2; ++slot) {
        char path[96];
        snapshot_path(path, sizeof(path), key, slot);
        BOOL_T exists = false;
        if (!snapshot_exists(path, &exists)) {
            success = false;
        } else if (exists) {
            if (tkl_fs_remove(path) != 0) success = false;
            else save_dir_note_removed(path);
        }
    }
    return success;
}

bool persist_port_load(void *buffer, size_t capacity, size_t *got)
{
    bool loaded = persist_port_blob_load("tank", buffer, capacity, got);
    PR_NOTICE("Tank snapshot: %s (%u bytes)", loaded ? "restored" : "starting fresh", (unsigned)*got);
    return loaded;
}

bool persist_port_save(const void *buffer, size_t length)
{
    return persist_port_blob_save("tank", buffer, length);
}

bool persist_port_forget(void) { return persist_port_blob_forget("tank"); }
bool persist_port_erase(void) { return persist_port_forget(); }

/* The single tank uses the same blob interface for its frame metadata. */
bool shelf_port_frame_get(const char *key, void *buf, size_t max, size_t *got)
{
    return persist_port_blob_load(key, buf, max, got);
}
bool shelf_port_frame_set(const char *key, const void *buf, size_t n)
{
    return persist_port_blob_save(key, buf, n);
}
bool shelf_port_frame_del(const char *key) { return persist_port_blob_forget(key); }

/* The shelf protocol journals changes in the snapshots above. Its raw area
 * uses an erased 0xff value and separate aligned erases. */
#define SHELF_SECTOR_BYTES 4096u
#define SHELF_SD_BYTES (SHELF_SLOT_SIZE * 25u)
#if defined(TANK_ROUND)
#define SHELF_PATH POCKET_TANK_FOLDER "shelf-round.bin"
#elif defined(POCKET_TANK_NICEMCU)
#define SHELF_PATH POCKET_TANK_FOLDER "shelf-nicemcu.bin"
#elif defined(POCKET_TANK_ATK)
#define SHELF_PATH POCKET_TANK_FOLDER "shelf-atk.bin"
#else
#define SHELF_PATH POCKET_TANK_FOLDER "shelf.bin"
#endif

static bool shelf_ready;

static bool shelf_fill(TUYA_FILE file, size_t n)
{
    uint8_t erased[512];
    memset(erased, 0xff, sizeof(erased));
    while (n > 0) {
        size_t chunk = n < sizeof(erased) ? n : sizeof(erased);
        if (tkl_fwrite(erased, chunk, file) != (int32_t)chunk) return false;
        n -= chunk;
    }
    return true;
}

bool pocket_tank_shelf_init(void)
{
    BOOL_T exists = false;
    if (!snapshot_exists(SHELF_PATH, &exists)) return false;
    int32_t size = exists ? tkl_fgetsize(SHELF_PATH) : 0;
    if (size < 0 || size > (int32_t)SHELF_SD_BYTES) return false;
    if ((size_t)size == SHELF_SD_BYTES) {
        shelf_ready = true;
        return true;
    }
    TUYA_FILE file = tkl_fopen(SHELF_PATH, exists ? "r+b" : "w+b");
    if (!file) return false;
    save_dir_note_added(SHELF_PATH);
    shelf_ready = finish_write(file, tkl_fseek(file, size, SEEK_SET) == 0 &&
                               shelf_fill(file, SHELF_SD_BYTES - size));
    return shelf_ready;
}

size_t shelf_port_size(void)
{
    return shelf_ready ? SHELF_SD_BYTES : 0;
}

static TUYA_FILE shelf_open(uint32_t off, size_t n, const char *mode)
{
    if (!shelf_ready || off > SHELF_SD_BYTES || n > SHELF_SD_BYTES - off) return NULL;
    TUYA_FILE file = tkl_fopen(SHELF_PATH, mode);
    if (file && tkl_fseek(file, off, SEEK_SET) != 0) {
        tkl_fclose(file);
        return NULL;
    }
    return file;
}

bool shelf_port_read(uint32_t off, void *buf, size_t n)
{
    TUYA_FILE file = shelf_open(off, n, "rb");
    if (!file) return false;
    bool complete = tkl_fread(buf, n, file) == (int32_t)n;
    return tkl_fclose(file) == 0 && complete;
}

bool shelf_port_write(uint32_t off, const void *buf, size_t n)
{
    TUYA_FILE file = shelf_open(off, n, "r+b");
    return file && finish_write(file, tkl_fwrite((void *)buf, n, file) == (int32_t)n);
}

bool shelf_port_erase(uint32_t off, size_t n)
{
    if (off % SHELF_SECTOR_BYTES || n % SHELF_SECTOR_BYTES) return false;
    TUYA_FILE file = shelf_open(off, n, "r+b");
    return file && finish_write(file, shelf_fill(file, n));
}

bool persist_port_rescue_erase(void) { return true; }
