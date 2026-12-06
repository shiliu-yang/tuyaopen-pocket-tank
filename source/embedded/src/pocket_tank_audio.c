#include <stdint.h>

#include "audio.h"
#include "pocket_tank_audio.h"
#include "tal_api.h"
#include "tdl_audio_manage.h"

__asm__(".pushsection .rodata.pocket_tank_sound_bank,\"a\",%progbits\n"
        ".balign 4\n"
        "pocket_tank_sound_bank_start:\n"
        ".incbin \"" POCKET_TANK_SOUND_BANK "\"\n"
        "pocket_tank_sound_bank_end:\n"
        ".popsection\n");

extern const uint8_t pocket_tank_sound_bank_start[], pocket_tank_sound_bank_end[];

#define AUDIO_FRAME_SAMPLES (SND_RATE / 50)
#define AUDIO_IDLE_CLOSE_MS 3000u

static TDL_AUDIO_HANDLE_T speaker;
static MUTEX_HANDLE mixer_lock;
static SEM_HANDLE sound_ready;
static THREAD_HANDLE speaker_thread;
static bool ready;
static bool close_requested;

static void speaker_main(void *arg)
{
    (void)arg;
    bool opened = false;
    int16_t pcm[AUDIO_FRAME_SAMPLES];

    for (;;) {
        tal_mutex_lock(mixer_lock);
        const bool play = audio_active();
        if (play) {
            audio_render(pcm, AUDIO_FRAME_SAMPLES);
        }
        tal_mutex_unlock(mixer_lock);

        if (!play) {
            if (opened) {
                if (__atomic_exchange_n(&close_requested, false, __ATOMIC_ACQ_REL)) {
                    tdl_audio_close(speaker);
                    opened = false;
                } else if (tal_semaphore_wait(sound_ready, AUDIO_IDLE_CLOSE_MS) != OPRT_OK) {
                    tal_mutex_lock(mixer_lock);
                    const bool still_idle = !audio_active();
                    tal_mutex_unlock(mixer_lock);
                    if (still_idle) {
                        tdl_audio_close(speaker);
                        opened = false;
                    }
                    continue;
                } else {
                    continue;
                }
            }
            tal_semaphore_wait(sound_ready, SEM_WAIT_FOREVER);
            continue;
        }

        if (!opened) {
            OPERATE_RET status = tdl_audio_open(speaker, NULL);
            if (status != OPRT_OK) {
                PR_ERR("Pocket Tank speaker open failed: %d", status);
                tal_mutex_lock(mixer_lock);
                audio_stop_all();
                tal_mutex_unlock(mixer_lock);
                continue;
            }
            opened = true;
        }
        OPERATE_RET status = tdl_audio_play(speaker, (uint8_t *)pcm, sizeof(pcm));
        if (status != OPRT_OK) {
            PR_ERR("Pocket Tank speaker write failed: %d", status);
            tal_mutex_lock(mixer_lock);
            audio_stop_all();
            tal_mutex_unlock(mixer_lock);
            tdl_audio_close(speaker);
            opened = false;
        }
    }
}

bool pocket_tank_audio_init(int volume)
{
    if ((uintptr_t)pocket_tank_sound_bank_end - (uintptr_t)pocket_tank_sound_bank_start != SND_BANK_BYTES ||
        tdl_audio_find(AUDIO_CODEC_NAME, &speaker) != OPRT_OK ||
        tal_mutex_create_init(&mixer_lock) != OPRT_OK) {
        return false;
    }
    if (tal_semaphore_create_init(&sound_ready, 0, 1) != OPRT_OK) {
        tal_mutex_release(mixer_lock);
        return false;
    }

    audio_init(pocket_tank_sound_bank_start, SND_BANK_BYTES);
    audio_set_volume(volume);
    THREAD_CFG_T config = {
        .stackDepth = 4 * 1024,
        .priority = THREAD_PRIO_3,
        .thrdname = "tank_audio",
    };
    ready = tal_thread_create_and_start(&speaker_thread, NULL, NULL, speaker_main, NULL, &config) == OPRT_OK;
    if (!ready) {
        tal_semaphore_release(sound_ready);
        tal_mutex_release(mixer_lock);
    }
    return ready;
}

void pocket_tank_audio_volume(int volume)
{
    if (ready) {
        tal_mutex_lock(mixer_lock);
        audio_set_volume(volume);
        tal_mutex_unlock(mixer_lock);
    }
}

void pocket_tank_audio_play(int cue)
{
    if (ready) {
        tal_mutex_lock(mixer_lock);
        bool played = audio_play(cue, AUDIO_PITCH_ONE, tal_system_get_millisecond());
        if (played) {
            __atomic_store_n(&close_requested, false, __ATOMIC_RELEASE);
        }
        tal_mutex_unlock(mixer_lock);
        if (played) {
            tal_semaphore_post(sound_ready);
        }
    }
}

void pocket_tank_audio_stop(int cue)
{
    if (ready) {
        tal_mutex_lock(mixer_lock);
        audio_stop(cue);
        tal_mutex_unlock(mixer_lock);
    }
}

void pocket_tank_audio_suspend(void)
{
    if (ready) {
        tal_mutex_lock(mixer_lock);
        audio_stop_all();
        __atomic_store_n(&close_requested, true, __ATOMIC_RELEASE);
        tal_mutex_unlock(mixer_lock);
        tal_semaphore_post(sound_ready);
    }
}
