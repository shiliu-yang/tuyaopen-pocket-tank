#include <stdio.h>
#include <string.h>

#include "jelly.h"
#include "piranha_spike.h"
#include "pocket_tank_experimental.h"
#include "progression.h"
#include "render.h"
#include "school.h"
#include "tal_api.h"

#define SHELF_BUTTON_WIDTH 132
#define SHELF_BUTTON_HEIGHT 28
#define MINNOW_COUNT 256
#define PIRANHA_COUNT 8

typedef struct {
    uint8_t jet, aim, light, light_on;
} jelly_settings_t;

static jelly_tank_t *jelly;
static school_t *school;
static piranha_spike_t *piranhas;
static int type;
static double clock_s;
static char jelly_key[32];
static jelly_settings_t saved_jelly;

bool pocket_tank_experimental_active(void)
{
    return SHELF_TYPE_EXPERIMENTAL(type);
}

static jelly_settings_t jelly_settings(void)
{
    return (jelly_settings_t){jelly->jet, jelly->jet_aim, jelly->light, jelly->light_on};
}

static void init_jelly(jelly_tank_t *scene, uint16_t *background, void *scratch, const shelf_tank_t *entry)
{
    jelly = scene;
    jelly_set_bg_cache(background);
    jelly_set_scratch(scratch);
    jelly_theme_start(jelly, entry->variant);
    snprintf(jelly_key, sizeof(jelly_key), "jelly-%lu", (unsigned long)entry->id);

    jelly_settings_t prefs;
    size_t size;
    if (persist_port_blob_load(jelly_key, &prefs, sizeof(prefs), &size) && size == sizeof(prefs) &&
        prefs.jet <= JET_STEADY && prefs.aim < JET_AIMS && prefs.light < JLIGHT_N && prefs.light_on <= 1) {
        jelly_jet_set(jelly, prefs.jet, prefs.aim);
        jelly->light = prefs.light;
        jelly->light_on = prefs.light_on;
    }
    saved_jelly = jelly_settings();
}

static void yield_build(void)
{
    tal_system_sleep(1);
}

void pocket_tank_experimental_init(const shelf_tank_t *entry)
{
    type = entry->type;
    if (!pocket_tank_experimental_active()) return;

    size_t bytes, scratch_bytes = 0;
    switch (type) {
    case SHELF_TYPE_JELLY: bytes = sizeof(*jelly); scratch_bytes = jelly_scratch_bytes(); break;
    case SHELF_TYPE_MINNOWS: bytes = sizeof(*school); scratch_bytes = school_scratch_bytes(); break;
    case SHELF_TYPE_PIRANHA: bytes = piranha_spike_size(); break;
    default: return;
    }
    void *scene = tal_psram_malloc(bytes);
    uint16_t *background = tal_psram_malloc(TANK_W * TANK_H * sizeof(*background));
    void *scratch = scratch_bytes ? tal_psram_malloc(scratch_bytes) : NULL;
    if (!scene || !background || (scratch_bytes && !scratch)) {
        if (scene) tal_psram_free(scene);
        if (background) tal_psram_free(background);
        if (scratch) tal_psram_free(scratch);
        PR_ERR("Tank scene allocation failed: type=%d", type);
        return;
    }
    memset(scene, 0, bytes);
    if (scratch) memset(scratch, 0, scratch_bytes);

    if (type == SHELF_TYPE_JELLY) {
        init_jelly(scene, background, scratch, entry);
    } else if (type == SHELF_TYPE_MINNOWS) {
        school = scene;
        school_set_bg_cache(background);
        school_set_scratch(scratch);
        school_init(school, entry->id, MINNOW_COUNT);
    } else {
        piranhas = scene;
        memset(background, 0, TANK_W * TANK_H * sizeof(*background));
        piranha_spike_set_yield(yield_build);
        piranha_spike_build(piranhas, background, TANK_W, TANK_H, PIRANHA_COUNT);
        piranha_spike_set_yield(NULL);
        piranha_spike_auto(piranhas, 75);
    }
    PR_NOTICE("Experimental tank ready: %s (type=%d)", entry->name, type);
}

void pocket_tank_experimental_tick(float dt)
{
    clock_s += dt;
    if (jelly) jelly_tick(jelly, dt);
    if (school) school_tick(school, dt);
}

static int shelf_button_y(void)
{
    return tank_glass_top(TANK_W / 2) + 10;
}

bool pocket_tank_experimental_shelf_hit(float x, float y)
{
    return x >= (TANK_W - SHELF_BUTTON_WIDTH) / 2 - 8 && x < (TANK_W + SHELF_BUTTON_WIDTH) / 2 + 8 &&
           y >= shelf_button_y() - 6 && y < shelf_button_y() + SHELF_BUTTON_HEIGHT + 6;
}

void pocket_tank_experimental_draw(uint16_t *frame, bool show_shelf_button)
{
    if (jelly) jelly_render(jelly, frame, TANK_W);
    else if (school) school_render(school, frame, TANK_W);
    else if (piranhas) piranha_spike_frame(piranhas, frame, TANK_W, clock_s, false);
    else {
        const char *message = "TANK SCENE UNAVAILABLE";
        memset(frame, 0, TANK_W * TANK_H * sizeof(*frame));
        render_text(frame, TANK_W, (TANK_W - render_text_w(message, 2)) / 2, TANK_H / 2, 2, 0xffab88, message);
    }
    if (show_shelf_button) {
        const char *label = "MY TANKS";
        const int x = (TANK_W - SHELF_BUTTON_WIDTH) / 2, y = shelf_button_y();
        render_rect(frame, TANK_W, x, y, SHELF_BUTTON_WIDTH, SHELF_BUTTON_HEIGHT, 0x14252b);
        render_rect_edge(frame, TANK_W, x, y, SHELF_BUTTON_WIDTH, SHELF_BUTTON_HEIGHT, 0x9fd8e2);
        render_text(frame, TANK_W, (TANK_W - render_text_w(label, 2)) / 2, y + 7, 2, 0xdbeeff, label);
    }
}

void pocket_tank_experimental_touch(float x, float y, bool down)
{
    if (jelly) {
        jelly_touch(jelly, x, y, down, clock_s);
        const jelly_settings_t prefs = jelly_settings();
        if (!down && memcmp(&prefs, &saved_jelly, sizeof(prefs)) != 0 &&
            persist_port_blob_save(jelly_key, &prefs, sizeof(prefs))) saved_jelly = prefs;
    } else if (school) school_touch(school, x, y, down, clock_s);
    else if (piranhas) piranha_spike_touch(piranhas, x, y, down);
}

bool pocket_tank_experimental_feed(void)
{
    if (piranhas) {
        piranha_spike_feed(piranhas, TANK_W * 0.5f);
        return true;
    }
    if (school) {
        school_feed(school, TANK_W * 0.5f);
        return true;
    }
    return false;
}
