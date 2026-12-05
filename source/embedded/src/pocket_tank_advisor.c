#include <string.h>

#include "advisor_core.h"
#include "pocket_tank.h"
#include "tal_api.h"
#include "tal_hash.h"
#include "tkl_fs.h"
#include "tkl_memory.h"

extern void *os_malloc(size_t size);

#define MODEL_BYTES 7557640
#define TOKENIZER_BYTES 737
#define SRAM_RESERVE_BYTES (24 * 1024)

static const uint8_t model_sha256[32] = {
    0x50, 0xbe, 0xd3, 0xe1, 0x6a, 0x6b, 0x11, 0xf3, 0x49, 0x6d, 0xde, 0x21, 0xd8, 0x78, 0x4d, 0xa9,
    0x06, 0x7f, 0x40, 0xec, 0x9f, 0x0a, 0x77, 0xcf, 0x97, 0xf6, 0x0a, 0x95, 0xac, 0xb8, 0x0f, 0x6b,
};
static const uint8_t tokenizer_sha256[32] = {
    0x50, 0xfb, 0x0d, 0x45, 0xf1, 0x0c, 0x4c, 0xca, 0xbc, 0xf2, 0x6f, 0x8a, 0x5e, 0xa5, 0x2b, 0x81,
    0xeb, 0x2f, 0xa8, 0x93, 0x9c, 0xc4, 0x29, 0x98, 0x36, 0x38, 0xda, 0x26, 0xbd, 0x3d, 0x32, 0xa4,
};

static MUTEX_HANDLE advisor_lock;
static SEM_HANDLE request_ready;
static THREAD_HANDLE advisor_thread;
static char request_state[400];
static int request_fish = -1;
static int response_fish = -1;
static uint32_t request_generation;
static uint32_t response_generation;
static uint32_t roster_generation;
static goal_t response_goal;
static bool pending[N_FISH_MAX];
static int next_fish;
static uint8_t tokenizer[TOKENIZER_BYTES];

static void *advisor_fast_alloc(size_t size)
{
    int32_t available = tkl_system_get_free_heap_size();
    if (available <= SRAM_RESERVE_BYTES || size > (size_t)(available - SRAM_RESERVE_BYTES)) {
        return NULL;
    }
    return os_malloc(size);
}

static int64_t advisor_clock_us(void)
{
    return (int64_t)tal_system_get_millisecond() * 1000;
}

static bool read_verified_file(const char *path, uint8_t *data, size_t size, const uint8_t expected[32])
{
    TUYA_FILE file = tkl_fopen(path, "rb");
    if (file == NULL) {
        PR_ERR("Cannot open %s", path);
        return false;
    }

    size_t offset = 0;
    while (offset < size) {
        size_t left = size - offset;
        int32_t count = tkl_fread(data + offset, left < 16384 ? left : 16384, file);
        if (count <= 0) {
            break;
        }
        offset += count;
    }
    uint8_t extra;
    bool exact_size = offset == size && tkl_fread(&extra, 1, file) == 0;
    tkl_fclose(file);

    uint8_t hash[32];
    if (!exact_size || tal_sha256_ret(data, size, hash, 0) != OPRT_OK || memcmp(hash, expected, sizeof(hash))) {
        PR_ERR("Size or SHA-256 check failed for %s (read %u bytes)", path, (unsigned)offset);
        return false;
    }
    return true;
}

static void advisor_main(void *arg)
{
    (void)arg;
    unsigned decisions = 0;
    for (;;) {
        if (tal_semaphore_wait(request_ready, SEM_WAIT_FOREVER) != OPRT_OK) {
            continue;
        }
        uint32_t start = tal_system_get_millisecond();
        int tokens = 0;
        memset(q4_prof_us, 0, sizeof(q4_prof_us));
        goal_t goal = advisor_core_infer(request_state, &tokens);
        uint32_t elapsed = (uint32_t)tal_system_get_millisecond() - start;
        tal_mutex_lock(advisor_lock);
        int fish = request_fish;
        response_fish = fish;
        response_generation = request_generation;
        response_goal = goal;
        request_fish = -1;
        tal_mutex_unlock(advisor_lock);
        if (goal.id < GOAL_COUNT) {
            const q4_decision_profile_t *profile = q4_model_decision_profile(advisor_core_model());
            PR_NOTICE("Decision %u fish=%d goal=%s urgency=%.0f tokens=%d ms=%u", ++decisions, fish,
                      GOAL_NAMES[goal.id], goal.urgency, tokens, (unsigned)elapsed);
            PR_NOTICE("Inference %u prompt_tokens=%d output_tokens=%d prefill_ms=%u decode_ms=%u matmul_ms=%u SRAM=%d",
                      decisions, profile->prompt_tokens, profile->output_tokens,
                      (unsigned)(profile->prompt_us / 1000),
                      (unsigned)(profile->continuation_us / 1000), (unsigned)(q4_prof_us[0] / 1000),
                      tkl_system_get_free_heap_size());
        }
    }
}

const char *pocket_tank_advisor_start(void)
{
    PR_NOTICE("PSRAM free before model: %d bytes", tal_psram_get_free_heap_size());
    if (!read_verified_file(POCKET_TANK_FOLDER "tokenizer.bin", tokenizer, sizeof(tokenizer), tokenizer_sha256)) {
        return "CHECK TOKENIZER.BIN";
    }
    uint8_t *model = tal_psram_malloc(MODEL_BYTES);
    if (model == NULL) {
        return "NOT ENOUGH PSRAM FOR MODEL";
    }
    if (!read_verified_file(POCKET_TANK_FOLDER "model_q4.bin", model, MODEL_BYTES, model_sha256)) {
        tal_psram_free(model);
        return "CHECK MODEL_Q4.BIN";
    }
    q4_fast_alloc = advisor_fast_alloc;
    q4_clock_us = advisor_clock_us;
    if (!advisor_core_init(model, MODEL_BYTES, tokenizer, sizeof(tokenizer), tal_psram_malloc,
                           tal_system_get_random(UINT32_MAX))) {
        return "MODEL INITIALIZATION FAILED";
    }

    THREAD_CFG_T config = {
        .stackDepth = 10 * 1024,
        .priority = THREAD_PRIO_4,
        .thrdname = "tank_advisor",
    };
    if (tal_mutex_create_init(&advisor_lock) != OPRT_OK ||
        tal_semaphore_create_init(&request_ready, 0, 1) != OPRT_OK ||
        tal_thread_create_and_start(&advisor_thread, NULL, NULL, advisor_main, NULL, &config) != OPRT_OK) {
        return "ADVISOR TASK COULD NOT START";
    }
    const q4_config_t *model_config = advisor_core_config();
    PR_NOTICE("Verified upstream Q4 model: %u bytes, dim=%d layers=%d, PSRAM free=%d", MODEL_BYTES,
              model_config->dim, model_config->n_layers, tal_psram_get_free_heap_size());
    PR_NOTICE("Q4 dot kernel: %s", q4_model_t5_dsp_enabled() ? "Arm DSP (SMLAD)" : "scalar");
    return NULL;
}

goal_t pocket_tank_advise(const tank_t *tank, int fish, bool request)
{
    goal_t goal = tank->fish[fish].goal;
    if (fish >= N_FISH_MAX) {
        return goal;
    }
    tal_mutex_lock(advisor_lock);
    if (roster_generation != tank->roster_shift) {
        roster_generation = tank->roster_shift;
        memset(pending, 0, sizeof(pending));
    }
    if (response_fish == fish) {
        if (response_generation == roster_generation && response_goal.id < GOAL_COUNT) {
            goal = response_goal;
        }
        response_fish = -1;
    }
    pending[fish] |= request;
    if (request_fish < 0 && pending[fish]) {
        int candidate = next_fish;
        for (int scanned = 0; scanned < N_FISH_MAX && !pending[candidate]; ++scanned) {
            candidate = (candidate + 1) % N_FISH_MAX;
        }
        if (candidate == fish) {
            pending[fish] = false;
            next_fish = (fish + 1) % N_FISH_MAX;
            advisor_core_encode(tank, fish, request_state, sizeof(request_state));
            request_generation = roster_generation;
            request_fish = fish;
            tal_semaphore_post(request_ready);
        }
    }
    tal_mutex_unlock(advisor_lock);
    return goal;
}
