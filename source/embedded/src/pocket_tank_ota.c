#include <stdio.h>
#include <string.h>
#include "mbedtls/sha256.h"
#include "pocket_tank.h"
#include "pocket_tank_ota.h"
#include "tal_api.h"
#include "tkl_flash.h"
#include "tkl_fs.h"
#include "tkl_ota.h"
#include "tkl_system.h"

#define UPGRADE_MANIFEST POCKET_TANK_FOLDER "firmware.txt"
#define UPGRADE_IMAGE POCKET_TANK_FOLDER "firmware.ug"
#define OTA_CHUNK 4096
#define OTA_HEAD_SIZE 64u
#define OTA_COMPRESSED UINT32_C(0x4c5a4350)
#define OTA_MAGIC UINT32_C(0x004d4d4d)

static TUYA_FILE image;
static uint32_t image_size, offset, flash_start;
static uint8_t expected[32];
static uint8_t *chunk;
static pocket_tank_ota_state_t phase;
static mbedtls_sha256_context sha;
static bool started;

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

bool pocket_tank_ota_offer(pocket_tank_ota_offer_t *offer)
{
    char line[288] = { 0 };
    TUYA_FILE file = tkl_fopen(UPGRADE_MANIFEST, "rb");
    if (!file) return false;
    const int32_t bytes = tkl_fread(line, sizeof(line) - 1, file);
    tkl_fclose(file);
    if (bytes <= 0 || bytes >= (int32_t)sizeof(line) - 1) return false;
    char board[44], digest[65], extra;
    unsigned size;
    memset(offer, 0, sizeof(*offer));
    const int fields = sscanf(line, "TANK-UG1 %43s %u %64s %159s %c", board, &size, digest, offer->url, &extra);
    if ((fields != 3 && fields != 4) || strcmp(board, PLATFORM_BOARD) != 0 || strlen(digest) != 64) return false;
    uint32_t limit;
    TUYA_OTA_TYPE_E type;
    if (tkl_ota_get_ability(&limit, &type) != OPRT_OK || type != TUYA_OTA_FULL ||
        size < OTA_HEAD_SIZE || size > limit) return false;
    for (int i = 0; i < 32; ++i) {
        int hi = hex_digit(digest[i * 2]), lo = hex_digit(digest[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        offer->sha256[i] = (uint8_t)((hi << 4) | lo);
    }
    offer->size = size;
    return true;
}

static uint32_t get_word(unsigned word)
{
    const uint8_t *p = chunk + word * 4;
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool valid_header(void)
{
    /* The standalone T5 UG output is a full compressed image with a 64 B header. */
    return get_word(0) == OTA_MAGIC && get_word(1) == OTA_COMPRESSED &&
           get_word(2) == get_word(3) && get_word(4) == get_word(5) &&
           get_word(4) > 0 && get_word(4) < 4 * 1024 * 1024 &&
           get_word(6) == OTA_HEAD_SIZE && get_word(7) == 0 &&
           get_word(8) == image_size - OTA_HEAD_SIZE &&
           (get_word(8) + 28 + OTA_CHUNK - 1) / OTA_CHUNK == (image_size + OTA_CHUNK - 1) / OTA_CHUNK &&
           get_word(10) == 0 &&
           get_word(11) == OTA_CHUNK && get_word(13) == 0 && get_word(14) == 0 &&
           get_word(15) == 0;
}

static void close_image(void)
{
    if (image) tkl_fclose(image);
    image = NULL;
    if (chunk) {
        tal_psram_free(chunk);
        chunk = NULL;
    }
    mbedtls_sha256_free(&sha);
}

bool pocket_tank_ota_begin(const pocket_tank_ota_offer_t *offer)
{
    if (started || image) return false;
    const char *path = *offer->url ? POCKET_TANK_OTA_DOWNLOAD : UPGRADE_IMAGE;
    image_size = offer->size;
    if (tkl_fgetsize(path) != (int32_t)image_size) return false;
    chunk = tal_psram_malloc(OTA_CHUNK);
    if (!chunk) return false;
    image = tkl_fopen(path, "rb");
    if (!image) {
        tal_psram_free(chunk);
        chunk = NULL;
        return false;
    }
    memcpy(expected, offer->sha256, sizeof(expected));
    offset = 0;
    mbedtls_sha256_init(&sha);
    if (mbedtls_sha256_starts(&sha, 0) != 0) {
        close_image();
        return false;
    }
    phase = TANK_OTA_VERIFY;
    return true;
}

static bool verify_digest(void)
{
    uint8_t found[32];
    return mbedtls_sha256_finish(&sha, found) == 0 && memcmp(found, expected, sizeof(found)) == 0;
}

static bool verify_chunk(uint32_t length)
{
    if (tkl_fread(chunk, length, image) != (int32_t)length ||
        (offset == 0 && !valid_header()) || mbedtls_sha256_update(&sha, chunk, length) != 0) return false;
    offset += length;
    if (offset < image_size) return true;
    if (!verify_digest() || tkl_fseek(image, 0, SEEK_SET) != 0) return false;
    if (tkl_ota_start_notify(image_size, TUYA_OTA_FULL, TUYA_OTA_PATH_AIR) != OPRT_OK) return false;
    offset = 0;
    started = true;
    phase = TANK_OTA_WRITE;
    return true;
}

static bool write_chunk(uint32_t length)
{
    if (tkl_fread(chunk, length, image) != (int32_t)length || (offset == 0 && !valid_header())) return false;
    TUYA_OTA_DATA_T part = { .total_len = image_size, .offset = offset, .data = chunk, .len = length };
    uint32_t remain = length;
    if (tkl_ota_data_process(&part, &remain) != OPRT_OK || remain != 0) return false;
    if (offset == 0) flash_start = part.start_addr;
    offset += length;
    if (offset < image_size) return true;
    offset = 0;
    phase = TANK_OTA_READBACK;
    return flash_start != 0 && mbedtls_sha256_starts(&sha, 0) == 0;
}

static bool check_flash_chunk(uint32_t length)
{
    if (tkl_flash_read(flash_start + offset, chunk, length) != OPRT_OK ||
        mbedtls_sha256_update(&sha, chunk, length) != 0) return false;
    offset += length;
    if (offset < image_size) return true;
    if (!verify_digest()) return false;
    close_image();
    phase = TANK_OTA_READY;
    return true;
}

pocket_tank_ota_state_t pocket_tank_ota_poll(int *percent)
{
    if (phase >= TANK_OTA_VERIFY && phase <= TANK_OTA_READBACK) {
        for (int i = 0; i < 3; ++i) {
            const uint32_t left = image_size - offset;
            const uint32_t length = left < OTA_CHUNK ? left : OTA_CHUNK;
            const bool ok = phase == TANK_OTA_VERIFY ? verify_chunk(length) :
                            phase == TANK_OTA_WRITE ? write_chunk(length) : check_flash_chunk(length);
            if (!ok) {
                close_image();
                phase = started ? TANK_OTA_RESTART_REQUIRED : TANK_OTA_FAILED;
            }
            if (phase >= TANK_OTA_READY) break;
        }
    }
    *percent = image_size ? (int)((uint64_t)offset * 100 / image_size) : 0;
    return phase;
}

bool pocket_tank_ota_commit(void)
{
    if (phase != TANK_OTA_READY) return false;
    if (tkl_ota_end_notify(false) != OPRT_OK) {
        phase = TANK_OTA_RESTART_REQUIRED;
        return false;
    }
    tkl_system_reset();
    return true;
}

pocket_tank_ota_state_t pocket_tank_ota_cancel(void)
{
    close_image();
    phase = started ? TANK_OTA_RESTART_REQUIRED : TANK_OTA_IDLE;
    return phase;
}
