#include <stdio.h>
#include <string.h>
#include "advanced.h"
#include "battery.h"
#include "gift.h"
#include "notice.h"
#include "pocket_tank.h"
#include "pocket_tank_audio.h"
#include "pocket_tank_board.h"
#include "pocket_tank_cloud.h"
#include "pocket_tank_experimental.h"
#include "pocket_tank_net.h"
#include "pocket_tank_link.h"
#include "pocket_tank_ota.h"
#include "pocket_tank_shelf.h"
#include "pocket_tank_ui.h"
#include "progression.h"
#include "render.h"
#include "setup.h"
#include "shelf.h"
#include "sounds.h"
#include "tal_api.h"
#include "tank_events.h"
#include "touch_gate.h"
#include "tkl_system.h"
#include "update.h"

typedef enum {
    VIEW_TANK,
    VIEW_MILESTONES,
    VIEW_SHOP,
    VIEW_SETTINGS,
    VIEW_SHELF,
    VIEW_VISITORS,
    VIEW_DEVICE,
    VIEW_CALIBRATION,
    VIEW_RESET,
    VIEW_NETWORK,
    VIEW_WIFI_MENU,
    VIEW_WIFI_FORGET,
    VIEW_LINK,
    VIEW_CLOUD,
    VIEW_FIRMWARE,
#if defined(TANK_ROUND)
    VIEW_BATTERY,
#endif
} view_t;

typedef struct {
    uint8_t legacy_brightness;  /* Retain the SD controls layout for existing saves. */
    uint8_t volume;
    uint8_t graphics;
    uint8_t vignette;
} settings_t;

typedef struct {
    bool down;
    bool valid;
    bool moved;
    bool inside;
    uint32_t ms;
    double clock;
    float x, y;
    float last_x, last_y;
} touch_press_t;

static view_t view;
static int selected = -1;
static uint32_t selected_ms;
static int renaming_critter = -1;
static touch_press_t press;
static bool ignore_until_release;
static bool bubble_loop;
static bool light_tap;
static uint32_t light_tap_ms;
static float light_tap_x, light_tap_y;
static settings_t settings = { .legacy_brightness = 80, .volume = 60, .graphics = RENDER_GFX_HIGH, .vignette = 1 };
static uint8_t brightness = POCKET_TANK_DEFAULT_BRIGHTNESS;
static uint8_t saved_brightness = POCKET_TANK_DEFAULT_BRIGHTNESS;
static int display_quarter;
static bool reset_armed;
static bool cloud_repair_armed;
static bool clock_applied;
static pocket_tank_ota_offer_t ota_offer;
static pocket_tank_ota_state_t ota_phase;
static bool ota_offered, ota_downloading;
static int ota_progress;
static const char *ota_problem;
static const char *const wifi_rows[] = { "SYNC TIME", "ADD A NETWORK", "FORGET NETWORKS", "BACK" };

enum {
    DEVICE_CALIBRATE,
    DEVICE_RESET,
#if defined(TANK_ROUND)
    DEVICE_BATTERY,
#endif
    DEVICE_WIFI,
    DEVICE_CLOUD,
    DEVICE_LINK,
    DEVICE_FIRMWARE,
    DEVICE_RESTART,
    DEVICE_BACK,
    DEVICE_COUNT,
};

static const char *const device_rows[DEVICE_COUNT] = {
    [DEVICE_CALIBRATE] = "CALIBRATE TOUCH",
    [DEVICE_RESET] = "RESET THIS TANK",
#if defined(TANK_ROUND)
    [DEVICE_BATTERY] = "BATTERY",
#endif
    [DEVICE_WIFI] = "WI-FI AND CLOCK",
    [DEVICE_CLOUD] = "TUYA CLOUD",
    [DEVICE_FIRMWARE] = "FIRMWARE UPDATE",
    [DEVICE_LINK] = "TANK LINK",
    [DEVICE_RESTART] = "RESTART",
    [DEVICE_BACK] = "BACK",
};
static settings_t saved_settings;

const char *version_port_string(void)
{
    return "T5AI";
}

const char *board_port_hw(void)
{
#if defined(TANK_ROUND)
    return "waveshare-t5ai-touch-amoled-1-75";
#elif defined(POCKET_TANK_NICEMCU)
    return "nicemcu-t5-2-8ips";
#elif defined(POCKET_TANK_ATK)
    return "atk-t5ai-mini-board";
#else
    return "tuya-t5ai-board";
#endif
}

static void select_fish(int fish)
{
    if (selected != fish) {
        render_critter_shelve_disarm();
        pocket_tank_audio_play(fish >= 0 ? SND_CARD_OPEN : SND_CARD_CLOSE);
        selected = fish;
        selected_ms = tal_system_get_millisecond();
    }
}

static void open_view(tank_t *tank, view_t next)
{
    if (view == VIEW_MILESTONES) {
        progression_ack_milestones(tank);
        render_milestones_leave();
    } else if (view == VIEW_SHOP) {
        render_shop_leave();
    } else if (view == VIEW_SETTINGS) {
        render_settings_cancel();
    } else if (view == VIEW_SHELF) {
        pocket_tank_shelf_close();
    } else if (view == VIEW_VISITORS) {
        render_collection_leave();
    } else if (view == VIEW_CALIBRATION) {
        adv_close();
    } else if (view == VIEW_RESET) {
        render_reset_close();
        reset_armed = false;
    }
    if (view == VIEW_NETWORK) {
        update_cancel();
        net_port_off();
    }
    if (next == VIEW_SHELF) {
        pocket_tank_link_stop();
        pocket_tank_shelf_open();
    }
    if (next == VIEW_CALIBRATION) adv_open_touch();
    if (next == VIEW_RESET) render_reset_open(RESET_PG_TANK);
    if (next == VIEW_CLOUD) cloud_repair_armed = false;
    if (next == VIEW_SETTINGS) {
        render_settings_home();
    }
    render_give_modal_close();
    select_fish(-1);
    light_tap = false;
    view = next;
}

static void on_tank_sound(int event, int fish, void *user)
{
    static const int cues[TEV_COUNT] = {
        [TEV_TAP] = SND_TAP, [TEV_FEED] = SND_FEED, [TEV_LIGHT_ON] = SND_LIGHT_ON,
        [TEV_LIGHT_OFF] = SND_LIGHT_OFF, [TEV_WIPE] = SND_WIPE, [TEV_SNIP] = SND_SNIP,
        [TEV_EAT] = SND_EAT, [TEV_SPOOK] = SND_SPOOK, [TEV_INVESTIGATE] = SND_INVESTIGATE,
        [TEV_BUBBLES] = SND_BUBBLES, [TEV_WELCOME] = SND_WELCOME, [TEV_WHEEL_TICK] = SND_WHEEL_TICK,
        [TEV_CONFIRM] = SND_CONFIRM, [TEV_CRAB_FIND] = SND_CRAB_FIND, [TEV_CRAB_COIN] = SND_CRAB_COIN,
        [TEV_PLOP] = SND_PLOP,
    };
    (void)fish;
    (void)user;
    if (event >= 0 && event < TEV_COUNT) {
        pocket_tank_audio_play(cues[event]);
    }
}

void pocket_tank_ui_init(tank_t *tank)
{
    settings_t stored = settings;
    size_t size;
    if (persist_port_blob_load("controls", &stored, sizeof(stored), &size) &&
        (size == 2 || size == sizeof(stored)) && stored.volume <= 100 &&
        stored.graphics >= RENDER_GFX_LOW && stored.graphics <= RENDER_GFX_HIGH && stored.vignette <= 1) {
        settings = stored;
    }
    saved_settings = settings;
    render_set_gfx_level(settings.graphics);
    render_set_vignette(settings.vignette);
    touch_cal_t cal = TOUCH_CAL_NONE;
    uint8_t blob[sizeof(cal)];
    if (persist_port_blob_load("touch-fit", blob, sizeof(blob), &size)) touch_cal_load(blob, size, &cal);
    adv_init_cal(ADV_CELL_STOCK, &cal);
    if (pocket_tank_audio_init(settings.volume)) {
        PR_NOTICE("Tank audio ready, volume=%u", settings.volume);
        tank_events_set(on_tank_sound, NULL);
    } else {
        PR_WARN("Tank audio unavailable");
    }
    notice_sync(tank);
    if (progression_setup_pending()) {
        setup_begin(tank);
        PR_NOTICE("Tank first-run setup opened");
    } else {
        pocket_tank_audio_play(SND_LIGHT_ON);
    }
}

uint8_t pocket_tank_ui_brightness(void)
{
    return brightness;
}

void pocket_tank_ui_load_brightness(void)
{
    brightness = saved_brightness = pocket_tank_load_brightness();
    PR_NOTICE("Tank startup brightness: %u pct", brightness);
}

void pocket_tank_ui_set_brightness(uint8_t level, bool apply_panel)
{
    if (level < 5) level = 5;
    if (level > 100) level = 100;
    brightness = level;
    if (apply_panel) {
        pocket_tank_set_brightness(level);
    }
    if (brightness != saved_brightness && pocket_tank_save_brightness(brightness)) {
        saved_brightness = brightness;
    }
}

static void save_settings(void)
{
    if (brightness != saved_brightness) {
        if (pocket_tank_save_brightness(brightness)) {
            saved_brightness = brightness;
            PR_NOTICE("Tank brightness saved to flash: %u pct", brightness);
        } else {
            PR_WARN("Tank brightness flash write failed");
        }
    }
    if (memcmp(&settings, &saved_settings, sizeof(settings)) == 0) {
        return;
    }
    if (persist_port_blob_save("controls", &settings, sizeof(settings))) {
        saved_settings = settings;
        PR_NOTICE("Tank settings saved, volume=%u", settings.volume);
    }
}

uint8_t pocket_tank_ui_volume(void)
{
    return settings.volume;
}

void pocket_tank_ui_set_volume(uint8_t level, bool play_feedback)
{
    if (level > 100) level = 100;
    if (settings.volume != level) {
        settings.volume = level;
        pocket_tank_audio_volume(level);
        if (level == 0) {
            pocket_tank_audio_suspend();
        } else if (play_feedback) {
            pocket_tank_audio_play(SND_WHEEL_TICK);
        }
        save_settings();
    }
}

static void touch_settings(tank_t *tank, float x, float y, bool down)
{
    int value = 0;
    switch (render_settings_touch(tank, x, y, down, &value)) {
    case SET_TAP_BRIGHT_LIVE:
    case SET_TAP_BRIGHT:
        if (brightness != value) {
            brightness = value;
            pocket_tank_set_brightness(value);
        }
        break;
    case SET_TAP_VOLUME_LIVE:
    case SET_TAP_VOLUME:
        if (settings.volume != value) {
            settings.volume = value;
            pocket_tank_audio_volume(value);
            if (value == 0) {
                pocket_tank_audio_suspend();
            } else {
                pocket_tank_audio_play(SND_WHEEL_TICK);
            }
        }
        break;
    case SET_TAP_CLOSE:
        open_view(tank, pocket_tank_experimental_active() ? VIEW_SHELF : VIEW_MILESTONES);
        break;
    case SET_TAP_GFX:
        settings.graphics = value;
        break;
    case SET_TAP_VIG:
        settings.vignette = value != 0;
        break;
    case SET_TAP_LINK:
        open_view(tank, VIEW_DEVICE);
        break;
    case SET_TAP_SLEEP:
        pocket_tank_request_sleep_toggle();
        break;
    default:
        break;
    }
    if (!down) {
        save_settings();
    }
}

static void tap_milestones(tank_t *tank, float x, float y)
{
    const int hit = render_milestones_tap(tank, x, y);
    if (hit >= MS_TAP_EVOLVE) {
        open_view(tank, VIEW_TANK);
        setup_begin_evolve(tank, hit - MS_TAP_EVOLVE);
    } else if (hit >= MS_TAP_ABOUT) {
        open_view(tank, VIEW_TANK);
        setup_begin_about(tank, hit - MS_TAP_ABOUT);
    } else if (hit >= MS_TAP_SELL) {
        if (progression_sell_fish(tank, hit - MS_TAP_SELL)) {
            pocket_tank_audio_play(SND_CONFIRM);
        }
    } else if (hit >= MS_TAP_RENAME) {
        open_view(tank, VIEW_TANK);
        setup_begin_rename(tank, hit - MS_TAP_RENAME);
    } else if (hit == MS_TAP_CLOSE) {
        open_view(tank, VIEW_TANK);
    } else if (hit == MS_TAP_SETTINGS) {
        open_view(tank, VIEW_SETTINGS);
    } else if (hit == MS_TAP_SHOP) {
        open_view(tank, VIEW_SHOP);
    } else if (hit == MS_TAP_TANKS && shelf_port_size() > 0) {
        open_view(tank, VIEW_SHELF);
    } else if (hit == MS_TAP_VISITORS) {
        open_view(tank, VIEW_VISITORS);
    }
}

static bool shop_purchase(tank_t *tank, int hit, int *place)
{
    if (hit >= SHOP_TAP_BG_USE) return progression_bg_use(tank, hit - SHOP_TAP_BG_USE);
    if (hit >= SHOP_TAP_BG_BUY) return progression_bg_buy(tank, hit - SHOP_TAP_BG_BUY);
    if (hit >= SHOP_TAP_PLACE) {
        const int item = hit - SHOP_TAP_PLACE;
        if (!progression_unshelve(tank, item)) return false;
        if (tank_decor_placeable(item)) *place = item;
        return true;
    }
    if (hit >= SHOP_TAP_SHELVE) return progression_shelve(tank, hit - SHOP_TAP_SHELVE);
    if (hit >= SHOP_TAP_FRY) return progression_buy_fry(tank, hit - SHOP_TAP_FRY);
    if (hit >= SHOP_TAP_SELL) return progression_sell(tank, hit - SHOP_TAP_SELL);
    if (hit >= SHOP_TAP_MOVE) {
        *place = hit - SHOP_TAP_MOVE;
        return true;
    }
    const int item = hit - SHOP_TAP_BUY;
    if (item == SHOP_ITEM_LAB) return progression_lab_buy(tank);
    if (item == SHOP_ITEM_BREED) return progression_breed_buy(tank);

    const int had = progression_stage(tank, item);
    if (!progression_buy(tank, item)) return false;
    if (!had && tank_decor_placeable(item)) *place = item;
    return true;
}

static void tap_shop(tank_t *tank, float x, float y)
{
    const int hit = render_shop_tap(tank, x, y);
    if (hit == SHOP_TAP_CLOSE) {
        open_view(tank, VIEW_MILESTONES);
    } else if (hit == SHOP_TAP_LAB) {
        open_view(tank, VIEW_TANK);
        setup_begin_lab(tank);
    } else if (hit >= SHOP_TAP_BUY) {
        int place = -1;
        if (shop_purchase(tank, hit, &place)) {
            pocket_tank_audio_play(SND_CONFIRM);
            if (place >= 0 || (hit >= SHOP_TAP_FRY && hit < SHOP_TAP_SHELVE)) {
                open_view(tank, VIEW_TANK);
            }
            if (place >= 0) {
                setup_begin_place(tank, place);
            }
        }
    }
}

static int fish_at(const tank_t *tank, float x, float y)
{
    int closest = -1;
    float distance = 38.0f * 38.0f;
    for (int i = 0; i < tank->n_fish; ++i) {
        const float dx = tank->fish[i].x - x;
        const float dy = tank->fish[i].y - y;
        const float squared = dx * dx + dy * dy;
        if (squared < distance) {
            distance = squared;
            closest = i;
        }
    }
    return closest;
}

static bool tap_critter_card(tank_t *tank, float x, float y)
{
    const int direction = render_critter_nav_hit(selected, x, y);
    if (direction) {
        select_fish(render_critter_step(tank, selected, direction));
        return true;
    }
    if (selected == RENDER_CARD_CRAB && render_crab_collect_hit(tank, x, y)) {
        tank_crab_tap(tank, tank->cr_x);
        return true;
    }
    if (selected == RENDER_CARD_OCTOPUS && render_octo_collect_hit(tank, x, y)) {
        tank_octopus_collect(tank);
        return true;
    }
    const bool shelve = render_critter_shelve_hit(tank, selected, x, y);
    const bool rename = render_critter_name_hit(tank, selected, x, y);
    if (!shelve && !rename) return false;
    if (press.ms - selected_ms <= TAP_W_US / 1000) return true;
    if (shelve) {
        if (render_critter_shelve_tap(tank, selected, x, y) == CRIT_SHELVE_GO &&
            progression_shelve(tank, render_crit_item_of_card(selected))) {
            pocket_tank_audio_play(SND_CONFIRM);
            select_fish(-1);
        }
    } else {
        setup_begin_crit_rename(tank, render_crit_name_of_card(selected));
        if (setup_active()) {
            renaming_critter = selected;
            select_fish(-1);
        }
    }
    return true;
}

static bool tap_critter(tank_t *tank, float x, float y)
{
    int card;
    if (tank_snail_hit(tank, x, y)) card = RENDER_CARD_SNAIL;
    else if (tank_urchin_hit(tank, x, y)) card = RENDER_CARD_URCHIN;
    else if (tank_crab_hit(tank, x, y)) {
        const int taps = tank_crab_tap(tank, x);
        if (taps >= 3 && selected == RENDER_CARD_CRAB) select_fish(-1);
        if (taps != 1) return true;
        card = RENDER_CARD_CRAB;
    } else if (tank_octopus_hit(tank, x, y)) card = RENDER_CARD_OCTOPUS;
    else if (tank_seahorse_hit(tank, x, y)) card = RENDER_CARD_SEAHORSE;
    else if (tank_shrimp_hit(tank, x, y)) {
        const int taps = tank_shrimp_tap(tank, x, y);
        if (taps >= 3 && selected == RENDER_CARD_SHRIMP) select_fish(-1);
        if (taps != 1) return true;
        card = RENDER_CARD_SHRIMP;
    } else return false;
    select_fish(card == selected ? -1 : card);
    return true;
}

static void tap_tank(tank_t *tank, float x, float y, uint32_t now)
{
    if (render_give_modal_step(tank) != RENDER_GM_OFF) {
        render_give_modal_tap(tank, x, y);
        return;
    }
    if (notice_current() && notice_dismiss()) return;
    if (tank->tool == TOOL_BREED) {
        render_breed_tap(tank, x, y);
        return;
    }
    if (tank->tool != TOOL_HAND) {
        if (render_tool_chip_hit(tank, x, y)) tank_set_tool(tank, TOOL_HAND);
        return;
    }
    if (render_critter_here(tank, selected) && tap_critter_card(tank, x, y)) return;
    if (selected >= 0 && selected < tank->n_fish) {
        if (render_give_hit(tank, selected, x, y)) {
            render_give_tap(tank, selected);
            return;
        }
        const int tool = render_tools_hit(tank, selected, x, y);
        if (tool == TOOL_SPONGE || tool == TOOL_SCISSORS || tool == TOOL_BREED) {
            tank_set_tool(tank, tool);
            if (tool == TOOL_BREED) render_breed_tool_up(tank);
            select_fish(-1);
            return;
        }
        if (RENDER_CARD_HIT(x, y)) {
            open_view(tank, VIEW_MILESTONES);
            return;
        }
    }
    if (tank_octopus_find_hit(tank, x, y)) {
        tank_octopus_tap(tank, x, y);
        return;
    }
    if (tank_crab_find_hit(tank, x, y)) {
        tank_crab_tap(tank, x);
        return;
    }
    const int fish = fish_at(tank, x, y);
    if (fish >= 0) {
        select_fish(fish == selected ? -1 : fish);
        light_tap = false;
    } else if (tap_critter(tank, x, y)) {
        light_tap = false;
    } else if (selected >= 0) {
        select_fish(-1);
        light_tap = false;
    } else if (y >= FEED_ZONE_Y && light_tap && now - light_tap_ms <= TAP_W_US / 1000 &&
               tap_still(x - light_tap_x, y - light_tap_y)) {
        light_tap = false;
        tank_toggle_light(tank);
        progression_settings_changed();
    } else {
        light_tap = y >= FEED_ZONE_Y;
        light_tap_ms = now;
        light_tap_x = x;
        light_tap_y = y;
        tank_touch_tap(tank, x, y);
    }
}

bool pocket_tank_ui_calibrating(void)
{
    return view == VIEW_CALIBRATION;
}

int pocket_tank_ui_quarter(int normal, int sensed)
{
    display_quarter = view == VIEW_CALIBRATION ? adv_quarter(normal, sensed) : normal;
    return display_quarter;
}

void pocket_tank_ui_calibrate_point(float *x, float *y, int quarter)
{
    if (*x >= 0 && *x < TANK_W && *y >= 0 && *y < TANK_H) {
        touch_fit_apply(adv_touch_fit_at(quarter), x, y, quarter);
    }
}

static void tap_device(tank_t *tank, float x, float y)
{
    switch (render_t5_menu_hit(x, y, DEVICE_COUNT)) {
    case DEVICE_CALIBRATE:
        open_view(tank, VIEW_CALIBRATION);
        break;
    case DEVICE_RESET:
        if (!pocket_tank_experimental_active()) open_view(tank, VIEW_RESET);
        break;
#if defined(TANK_ROUND)
    case DEVICE_BATTERY:
        open_view(tank, VIEW_BATTERY);
        break;
#endif
    case DEVICE_WIFI:
        open_view(tank, VIEW_WIFI_MENU);
        break;
    case DEVICE_CLOUD:
        open_view(tank, VIEW_CLOUD);
        break;
    case DEVICE_LINK:
        if (!pocket_tank_experimental_active()) {
            if (pocket_tank_cloud_pairing_active()) {
                open_view(tank, VIEW_LINK);
            } else if (pocket_tank_link_status() == TANK_BLE_READY) {
                pocket_tank_link_open();
                open_view(tank, VIEW_LINK);
            } else {
                pocket_tank_link_stop();
                pocket_tank_link_start(tank);
                open_view(tank, VIEW_LINK);
            }
        }
        break;
    case DEVICE_FIRMWARE:
        ota_offered = pocket_tank_ota_offer(&ota_offer);
        ota_problem = ota_offered ? NULL : "NO VALID FIRMWARE";
        open_view(tank, VIEW_FIRMWARE);
        break;
    case DEVICE_RESTART:
        if (progression_save(tank)) {
            pocket_tank_ui_suspend(tank);
            tkl_system_reset();
        } else {
            PR_ERR("Tank restart cancelled: SD save failed");
        }
        break;
    case DEVICE_BACK:
        open_view(tank, VIEW_SETTINGS);
        break;
    }
}

bool pocket_tank_ui_update_busy(void)
{
    return ota_downloading || (ota_phase >= TANK_OTA_VERIFY && ota_phase <= TANK_OTA_READBACK);
}

static void start_ota(tank_t *tank)
{
    if (pocket_tank_cloud_ota_busy()) {
        ota_problem = "CLOUD UPDATE BUSY";
        return;
    }
#if defined(TANK_ROUND)
    int percent, mv, state;
    if (pocket_tank_board_battery(&percent, &mv, &state) && !BAT_ON_POWER(state) && percent < 50) {
        ota_problem = "CONNECT POWER FIRST";
        return;
    }
#endif
    if (!progression_save(tank)) {
        ota_problem = "CANNOT SAVE TANK";
        return;
    }
    pocket_tank_link_stop();
    pocket_tank_cloud_stop_pairing();
    if (ota_offer.url[0]) {
        ota_downloading = pocket_tank_net_download(&ota_offer);
        if (!ota_downloading) ota_problem = "CHECK SAVED WI-FI";
    } else if (pocket_tank_ota_begin(&ota_offer)) {
        ota_phase = TANK_OTA_VERIFY;
    } else {
        ota_problem = "CHECK SD IMAGE";
    }
}

static void tick_ota(void)
{
    if (ota_downloading) {
        const int status = pocket_tank_net_download_status(&ota_progress);
        if (status == NET_BUSY) return;
        ota_downloading = false;
        net_port_off();
        if (status != NET_DONE || !pocket_tank_ota_begin(&ota_offer)) {
            ota_problem = "DOWNLOAD FAILED";
            return;
        }
        ota_phase = TANK_OTA_VERIFY;
    }
    if (ota_phase >= TANK_OTA_VERIFY && ota_phase <= TANK_OTA_READBACK) {
        ota_phase = pocket_tank_ota_poll(&ota_progress);
    }
}

static void tap_cloud(tank_t *tank, float x, float y)
{
    if (!pocket_tank_cloud_initialized() || pocket_tank_cloud_online()) {
        if (render_t5_menu_hit(x, y, 1) == 0) open_view(tank, VIEW_DEVICE);
        return;
    }
    if (!pocket_tank_cloud_pairing_active() && pocket_tank_link_status() != TANK_BLE_OFF) {
        if (render_t5_menu_hit(x, y, 1) == 0) open_view(tank, VIEW_DEVICE);
        return;
    }
    const int hit = render_t5_menu_hit(x, y, 2);
    if (hit < 0) return;
    if (pocket_tank_cloud_pairing_active()) {
        if (hit == 0) {
            pocket_tank_cloud_stop_pairing();
            pocket_tank_audio_play(SND_CARD_CLOSE);
        } else if (hit == 1) {
            open_view(tank, VIEW_DEVICE);
        }
        return;
    }
    if (pocket_tank_cloud_activated()) {
        if (cloud_repair_armed) {
            if (hit == 0) {
                cloud_repair_armed = false;
                progression_save(tank);
                if (pocket_tank_cloud_begin_pairing()) pocket_tank_audio_play(SND_CONFIRM);
            } else if (hit == 1) {
                cloud_repair_armed = false;
            }
        } else if (hit == 0) {
            cloud_repair_armed = true;
            pocket_tank_audio_play(SND_WHEEL_TICK);
        } else if (hit == 1) {
            open_view(tank, VIEW_DEVICE);
        }
        return;
    }
    if (hit == 0) {
        if (pocket_tank_cloud_begin_pairing()) pocket_tank_audio_play(SND_CONFIRM);
    } else if (hit == 1) {
        open_view(tank, VIEW_DEVICE);
    }
}

static void draw_cloud(uint16_t *frame)
{
    if (!pocket_tank_cloud_initialized()) {
        const char *rows[] = { "BACK" };
        render_t5_menu(frame, TANK_W, "NO CLOUD LICENSE", rows, 1);
    } else if (pocket_tank_cloud_online()) {
        const char *rows[] = { "BACK" };
        render_t5_menu(frame, TANK_W, "CLOUD CONNECTED", rows, 1);
    } else if (pocket_tank_cloud_pairing_active()) {
        const char *rows[] = { "STOP PAIRING", "BACK" };
        render_t5_menu(frame, TANK_W, "PAIRING MODE", rows, 2);
    } else if (pocket_tank_link_status() != TANK_BLE_OFF) {
        const char *rows[] = { "BACK" };
        render_t5_menu(frame, TANK_W, "STOP LINK FIRST", rows, 1);
    } else if (pocket_tank_cloud_activated()) {
        if (cloud_repair_armed) {
            const char *rows[] = { "CONFIRM RE-PAIR", "BACK" };
            render_t5_menu(frame, TANK_W, "RE-PAIR CLOUD?", rows, 2);
        } else {
            const char *rows[] = { "RE-PAIR CLOUD", "BACK" };
            render_t5_menu(frame, TANK_W, "CLOUD OFFLINE", rows, 2);
        }
    } else {
        const char *rows[] = { "START PAIRING", "BACK" };
        render_t5_menu(frame, TANK_W, "TUYA CLOUD", rows, 2);
    }
}

static void tap_firmware(tank_t *tank, float x, float y)
{
    const bool choose = !ota_problem && (ota_offered || ota_phase == TANK_OTA_READY) && !pocket_tank_ui_update_busy() &&
                        ota_phase < TANK_OTA_FAILED;
    const int hit = render_t5_menu_hit(x, y, choose ? 2 : 1);
    if (hit < 0 || pocket_tank_ui_update_busy()) return;
    if (choose && hit == 0) {
        if (ota_phase == TANK_OTA_READY) {
            if (!progression_save(tank)) ota_problem = "CANNOT SAVE TANK";
            else if (!pocket_tank_ota_commit()) ota_phase = TANK_OTA_RESTART_REQUIRED;
        } else {
            start_ota(tank);
        }
        return;
    }
    ota_phase = pocket_tank_ota_cancel();
    open_view(tank, VIEW_DEVICE);
}

static void draw_firmware(uint16_t *frame)
{
    if (pocket_tank_ui_update_busy()) {
        const char *label = ota_downloading ? "DOWNLOADING" : ota_phase == TANK_OTA_VERIFY ? "VERIFYING IMAGE" :
                            ota_phase == TANK_OTA_WRITE ? "WRITING UPDATE" : "VERIFYING FLASH";
        char percentage[24];
        snprintf(percentage, sizeof(percentage), "%d%%", ota_progress);
        const char *rows[] = { percentage };
        render_t5_menu(frame, TANK_W, label, rows, 1);
    } else if (ota_problem || ota_phase >= TANK_OTA_FAILED) {
        const char *rows[] = { "BACK" };
        const char *title = ota_problem ? ota_problem : ota_phase == TANK_OTA_FAILED ? "INVALID IMAGE" : "RESTART REQUIRED";
        render_t5_menu(frame, TANK_W, title, rows, 1);
    } else {
        const bool ready = ota_phase == TANK_OTA_READY;
        const char *rows[] = { ready ? "RESTART TO INSTALL" : ota_offer.url[0] ? "DOWNLOAD AND VERIFY" : "VERIFY SD IMAGE", "BACK" };
        render_t5_menu(frame, TANK_W, ready ? "UPDATE VERIFIED" : "FIRMWARE UPDATE", rows, 2);
    }
}

static void tap_wifi_menu(tank_t *tank, float x, float y)
{
    const int hit = render_t5_menu_hit(x, y, 4);
    if (hit == 0 || hit == 1) {
        int percent = -1;
        bool charging = false;
#if defined(TANK_ROUND)
        int mv, state;
        if (pocket_tank_board_battery(&percent, &mv, &state)) charging = BAT_ON_POWER(state);
#endif
        clock_applied = false;
        pocket_tank_link_stop();
        pocket_tank_cloud_stop_pairing();
        open_view(tank, VIEW_NETWORK);
        update_begin_clock(percent, charging, hit == 1);
    } else if (hit == 2) {
        open_view(tank, VIEW_WIFI_FORGET);
    } else if (hit == 3) {
        open_view(tank, VIEW_DEVICE);
    }
}

void pocket_tank_ui_apply_utc(tank_t *tank, int64_t utc)
{
    if (utc <= 0) return;
    const int64_t previous = clock_port_now_unix();
    const int64_t saved = progression_loaded_unix();
    if (previous > 0) progression_clock_rebase(tank, utc);
    if (pocket_tank_clock_set(utc)) {
        if (!pocket_tank_experimental_active() && previous == 0 && saved > 0 && utc > saved) {
            int64_t elapsed = utc - saved;
            if (elapsed > PROGRESSION_SLEEP_CAP_S) elapsed = PROGRESSION_SLEEP_CAP_S;
            progression_slept(tank, (float)elapsed);
            progression_woke(tank);
        }
        progression_save(tank);
        PR_NOTICE("Tank clock synced");
    }
}

static void tick_network(tank_t *tank, float dt)
{
    update_tick(dt);
    const int64_t utc = pocket_tank_net_utc();
    if (!clock_applied && utc > 0 && strcmp(update_message_title(), "CLOCK SYNCED") == 0) {
        clock_applied = true;
        pocket_tank_ui_apply_utc(tank, utc);
    }
    if (!update_active()) open_view(tank, VIEW_WIFI_MENU);
}

static void touch_reset(tank_t *tank, float x, float y)
{
    if (reset_armed) {
        const int hit = render_t5_menu_hit(x, y, 2);
        if (hit == 1) open_view(tank, VIEW_DEVICE);
        if (hit == 0 && progression_save(tank)) {
            pocket_tank_link_reset();
            progression_reset(tank, tal_system_get_random(UINT32_MAX));
            open_view(tank, VIEW_TANK);
            setup_begin(tank);
            notice_sync(tank);
        }
        return;
    }
    const int answer = render_reset_tap(press.x, press.y, x, y);
    if (answer == RESET_ANS_TANK) reset_armed = true;
    if (answer == RESET_ANS_NO) open_view(tank, VIEW_DEVICE);
}

void pocket_tank_ui_touch(tank_t *tank, float x, float y, bool down, uint32_t now)
{
    if (ignore_until_release) {
        if (down) return;
        ignore_until_release = false;
    }
    const bool inside = x >= 0 && x < TANK_W && y >= 0 && y < TANK_H;
    if (down && !press.down) {
        press = (touch_press_t){ .down = true, .valid = inside, .inside = inside, .ms = now, .clock = tank->clock,
                                 .x = x, .y = y, .last_x = x, .last_y = y };
    } else if (down) {
        press.inside = inside;
        press.moved |= !inside || !tap_still(x - press.x, y - press.y);
        if (inside) {
            press.last_x = x;
            press.last_y = y;
        }
    }

    const bool modal_down = down && press.valid;
    const bool modal_pos = press.valid && (down || press.inside);
    const float modal_x = modal_pos ? press.last_x : -1;
    const float modal_y = modal_pos ? press.last_y : -1;
    if (view == VIEW_TANK && pocket_tank_experimental_active()) {
        if (press.valid && pocket_tank_experimental_shelf_hit(press.x, press.y)) {
            if (!down && press.down && !press.moved && press.inside) open_view(tank, VIEW_SHELF);
        } else if (press.valid && press.down) {
            pocket_tank_experimental_touch(press.last_x, press.last_y, down);
        }
    } else if (!setup_active() && view != VIEW_RESET && view != VIEW_CALIBRATION && render_gift_up(tank)) {
        if (!down && press.down && press.valid && press.inside && !press.moved) {
            gift_book_t *gifts = gift_of(tank);
            if (gifts && gifts->ask.on) {
                const int hit = render_gift_hit(press.x, press.y);
                if ((hit == GIFT_HIT_ACCEPT || hit == GIFT_HIT_NO) &&
                    !render_gift_back_window(tank, press.clock)) {
                    if (gift_answer(gifts, press.clock, tank->clock, hit == GIFT_HIT_ACCEPT)) {
                        pocket_tank_audio_play(hit == GIFT_HIT_ACCEPT ? SND_CONFIRM : SND_CARD_CLOSE);
                    }
                }
            } else {
                render_tap_press(press.clock);
                render_swap_tap(tank, press.x, press.y);
                render_tap_press_end();
            }
        }
    } else if (setup_active()) {
        const bool completing_setup = !down && setup_page() == SETUP_PG_CARE;
        setup_touch(tank, modal_x, modal_y, modal_down);
        if (completing_setup && !setup_active()) PR_NOTICE("Tank first-run setup complete");
        int sd_edge = 0;
        const int sd_amount = setup_take_sdgift(&sd_edge);
        if (sd_amount > 0) pocket_tank_link_sd_send(tank, sd_edge, sd_amount);
        const int renamed = setup_take_renamed();
        const int critter = setup_take_crit_renamed();
        if (renamed >= 0) {
            open_view(tank, VIEW_MILESTONES);
            render_milestones_show_fish(tank, renamed);
        }
        if (renaming_critter >= 0 && !setup_active()) {
            const int card = critter >= 0 ? render_card_of_crit_name(critter) : renaming_critter;
            renaming_critter = -1;
            if (render_critter_here(tank, card)) select_fish(card);
        }
    } else if (view == VIEW_SETTINGS) {
        touch_settings(tank, modal_x, modal_y, modal_down);
    } else if (view == VIEW_LINK && pocket_tank_link_status() == TANK_BLE_READY) {
        if (pocket_tank_link_touch(tank, modal_x, modal_y, modal_down, now)) open_view(tank, VIEW_TANK);
    } else if (view == VIEW_NETWORK) {
        update_touch(modal_x, modal_y, modal_down);
    } else if (view == VIEW_CALIBRATION) {
        const int action = adv_touch(modal_x, modal_y, modal_down, display_quarter);
        if (action == ADV_ACT_FIT) {
            if (!persist_port_blob_save("touch-fit", adv_touch_cal(), sizeof(touch_cal_t))) PR_ERR("Touch calibration save failed");
        }
        if (action == ADV_ACT_TICK) pocket_tank_audio_play(SND_WHEEL_TICK);
        if (action == ADV_ACT_BACK || adv_page() == ADV_PG_MAIN) open_view(tank, VIEW_DEVICE);
    } else if (view == VIEW_SHELF) {
        const tank_shelf_action_t action = pocket_tank_shelf_touch(tank, modal_x, modal_y, modal_down, now);
        if (action == TANK_SHELF_CLOSE) open_view(tank, pocket_tank_experimental_active() ? VIEW_TANK : VIEW_MILESTONES);
        else if (action == TANK_SHELF_SETTINGS) open_view(tank, VIEW_SETTINGS);
    } else if (!down && press.down && press.valid && press.inside) {
        if (!press.moved && now - press.ms < TAP_QUICK_US / 1000) {
            render_tap_press(press.clock);
            if (view == VIEW_MILESTONES) tap_milestones(tank, press.x, press.y);
            else if (view == VIEW_SHOP) tap_shop(tank, press.x, press.y);
            else if (view == VIEW_VISITORS) {
                if (render_collection_tap(tank, press.x, press.y) == COLL_TAP_CLOSE) open_view(tank, VIEW_MILESTONES);
            }
            else if (view == VIEW_DEVICE) tap_device(tank, press.x, press.y);
            else if (view == VIEW_LINK) {
                if (pocket_tank_cloud_pairing_active()) {
                    if (render_t5_menu_hit(press.x, press.y, 1) == 0) {
                        open_view(tank, VIEW_DEVICE);
                    }
                } else {
                    const tank_ble_status_t st = pocket_tank_link_status();
                    if (st == TANK_BLE_WAITING) {
                        if (render_t5_menu_hit(press.x, press.y, 1) == 0) {
                            pocket_tank_link_stop();
                            open_view(tank, VIEW_DEVICE);
                        }
                    } else {
                        const int hit = render_t5_menu_hit(press.x, press.y, 2);
                        if (hit == 0) {
                            pocket_tank_link_stop();
                            pocket_tank_link_start(tank);
                        } else if (hit == 1) {
                            pocket_tank_link_stop();
                            open_view(tank, VIEW_DEVICE);
                        }
                    }
                }
            }
            else if (view == VIEW_CLOUD) tap_cloud(tank, press.x, press.y);
            else if (view == VIEW_FIRMWARE) tap_firmware(tank, press.x, press.y);
            else if (view == VIEW_WIFI_MENU) tap_wifi_menu(tank, press.x, press.y);
            else if (view == VIEW_WIFI_FORGET) {
                const int hit = render_t5_menu_hit(press.x, press.y, 2);
                if (hit == 1 || (hit == 0 && net_port_creds_forget())) open_view(tank, VIEW_WIFI_MENU);
            }
            else if (view == VIEW_RESET) touch_reset(tank, press.last_x, press.last_y);
#if defined(TANK_ROUND)
            else if (view == VIEW_BATTERY) open_view(tank, VIEW_DEVICE);
#endif
            else tap_tank(tank, press.x, press.y, now);
            render_tap_press_end();
        } else if (view == VIEW_TANK && !render_card_over_tank(tank) && press.moved && tank->tool == TOOL_HAND &&
                   selected < 0 && press.y < 60 && press.last_y - press.y >= 40) {
            tank_feed(tank, press.last_x, 3);
        } else if (view == VIEW_MILESTONES && press.moved) {
            render_milestones_swipe(tank, press.x, press.y, press.last_x - press.x);
        }
    } else if (down && press.valid && inside && view == VIEW_TANK && !render_card_over_tank(tank)) {
        if (tank->tool == TOOL_SPONGE || tank->tool == TOOL_SCISSORS) {
            tank_touch_drag(tank, x, y);
        } else if (tank->tool == TOOL_HAND && selected < 0 && !press.moved && now - press.ms > 300) {
            tank_touch_hold(tank, x, y);
        }
    }
    press.down = down;
}

void pocket_tank_ui_update(tank_t *tank, float dt)
{
    if (view == VIEW_CALIBRATION) adv_tick(dt);
    if (view == VIEW_NETWORK) tick_network(tank, dt);
    if (view == VIEW_FIRMWARE) tick_ota();
    pocket_tank_link_poll(tank, tal_system_get_millisecond());
    if (selected >= tank->n_fish && !render_critter_here(tank, selected)) select_fish(-1);
    if (view == VIEW_TANK && !pocket_tank_experimental_active() && !press.down &&
        tank->tool == TOOL_HAND && setup_poll_birth(tank) >= 0) {
        select_fish(-1);
        pocket_tank_audio_play(SND_ARRIVAL);
        PR_NOTICE("Tank newborn welcome opened");
    }
    const bool bubbles = setup_active() && setup_page() == SETUP_PG_BUBBLES;
    if (bubbles != bubble_loop) {
        if (bubbles) pocket_tank_audio_play(SND_BUBBLES_LOOP);
        else pocket_tank_audio_stop(SND_BUBBLES_LOOP);
        bubble_loop = bubbles;
    }
    render_gift_allow(!pocket_tank_experimental_active() && !setup_active() &&
                      view != VIEW_RESET && view != VIEW_CALIBRATION);
    tank->hold_light = setup_active() && !setup_is_about();
    tank->ui_cover = setup_active() || view != VIEW_TANK || render_card_over_tank(tank);
    notice_tick(tank, dt, tank->ui_cover || setup_holds_notices(tank));
    const int cue = notice_take_cue();
    if (cue >= 0) pocket_tank_audio_play(cue);
}

void pocket_tank_ui_draw(tank_t *tank, uint16_t *frame)
{
    render_frame_begin();
    if (setup_lab_black()) {
        render_lab_page(tank, frame, TANK_W, tank->clock);
    } else if (setup_evo_black()) {
        render_evo_held(tank, frame, TANK_W, tank->clock);
    } else if (setup_is_about()) {
        render_keeper_about(tank, frame, TANK_W, tank->clock);
    } else if (view == VIEW_MILESTONES) {
        render_milestones(tank, frame, TANK_W);
    } else if (view == VIEW_SETTINGS) {
        if (!pocket_tank_experimental_active() && render_gfx_busy()) render_gfx_settle(tank, frame, TANK_W);
        render_settings(tank, frame, TANK_W, brightness, settings.volume);
    } else if (view == VIEW_VISITORS) {
        render_collection(tank, frame, TANK_W);
    } else if (view == VIEW_SHELF) {
        pocket_tank_shelf_draw(tank, frame);
    } else if (view == VIEW_DEVICE) {
        const char *rows[DEVICE_COUNT];
        memcpy(rows, device_rows, sizeof(rows));
        if (pocket_tank_experimental_active()) rows[DEVICE_LINK] = rows[DEVICE_RESET] = NULL;
        render_t5_menu(frame, TANK_W, "DEVICE", rows, DEVICE_COUNT);
    } else if (view == VIEW_CALIBRATION) {
        adv_render(frame, TANK_W);
    } else if (view == VIEW_LINK) {
        if (pocket_tank_cloud_pairing_active()) {
            const char *rows[] = { "BACK" };
            render_t5_menu(frame, TANK_W, "STOP PAIRING FIRST", rows, 1);
        } else if (setup_is_sdgift()) {
            render_tank(tank, frame, TANK_W);
            render_setup(tank, frame, TANK_W, tank->clock);
        } else {
            const tank_ble_status_t status = pocket_tank_link_status();
            if (status == TANK_BLE_READY) {
                pocket_tank_link_draw(tank, frame);
            } else if (status == TANK_BLE_WAITING) {
                const char *rows[] = { "BACK" };
                render_t5_menu(frame, TANK_W, "FINDING TANK", rows, 1);
            } else {
                const char *rows[] = { "TRY AGAIN", "BACK" };
                render_t5_menu(frame, TANK_W, "LINK CLOSED", rows, 2);
            }
        }
    } else if (view == VIEW_CLOUD) {
        draw_cloud(frame);
    } else if (view == VIEW_FIRMWARE) {
        draw_firmware(frame);
    } else if (view == VIEW_WIFI_MENU) {
        render_t5_menu(frame, TANK_W, "WI-FI AND CLOCK", wifi_rows, 4);
    } else if (view == VIEW_WIFI_FORGET) {
        const char *rows[] = { "FORGET ALL", "BACK" };
        render_t5_menu(frame, TANK_W, "FORGET WI-FI?", rows, 2);
    } else if (view == VIEW_NETWORK) {
        render_update(frame, TANK_W, tank->clock);
    } else if (view == VIEW_RESET) {
        if (reset_armed) {
            const char *rows[] = { "CONFIRM RESET", "BACK" };
            render_t5_menu(frame, TANK_W, "RESET THIS TANK", rows, 2);
        } else {
            render_reset_prompt(frame, TANK_W, 1);
        }
#if defined(TANK_ROUND)
    } else if (view == VIEW_BATTERY) {
        int percent = 0, millivolts = 0, state = BAT_ON_BATTERY;
        char level[28], status[24];
        const bool available = pocket_tank_board_battery(&percent, &millivolts, &state);
        snprintf(level, sizeof(level), available ? "%d%%  %d MV" : "READING UNAVAILABLE", percent, millivolts);
        snprintf(status, sizeof(status), "%s", state == BAT_CHARGING ? "CHARGING" :
                 state == BAT_FULL ? "FULL" : "CHARGER INACTIVE");
        const char *rows[] = { level, available ? status : NULL, "BACK" };
        render_t5_menu(frame, TANK_W, "BATTERY", rows, 3);
#endif
    } else if (view == VIEW_SHOP) {
        render_shop(tank, frame, TANK_W);
    } else if (pocket_tank_experimental_active()) {
        pocket_tank_experimental_draw(frame, true);
    } else {
        render_tank(tank, frame, TANK_W);
        if (setup_active()) {
            render_setup(tank, frame, TANK_W, tank->clock);
            return;
        }
#if defined(TANK_ROUND)
        int percent, millivolts, state;
        if (selected < 0 && tank->tool == TOOL_HAND &&
            pocket_tank_board_battery(&percent, &millivolts, &state)) {
            render_battery(frame, TANK_W, percent / 100.0f, state, tank->clock);
        }
#endif
        render_sd_toast(tank, frame, TANK_W);
        pocket_tank_link_draw_doors(tank, frame);
        if (selected >= 0) render_stats_card(tank, selected, frame, TANK_W);
        render_tool_chip(tank, selected, frame, TANK_W);
        if (tank->tool == TOOL_BREED) render_breed_card(tank, frame, TANK_W);
        const notice_t *notice = notice_current();
        if (notice != NULL) {
            render_notice(tank, frame, TANK_W, notice->kind, notice->fish, notice->bit,
                          1.0f - notice->age / NOTICE_UP_S);
        }
        render_give_modal(tank, frame, TANK_W);
    }
    if (!pocket_tank_experimental_active()) {
        if (view != VIEW_MILESTONES) render_gift(tank, frame, TANK_W);
        const int cue = render_gift_take_cue();
        if (cue >= 0) pocket_tank_audio_play(cue);
    }
}

void pocket_tank_ui_suspend(tank_t *tank)
{
    if (setup_active()) setup_touch(tank, -1, -1, false);
    render_give_modal_close();
    if (view == VIEW_CALIBRATION || view == VIEW_RESET) open_view(tank, VIEW_DEVICE);
    if (view == VIEW_NETWORK) open_view(tank, VIEW_WIFI_MENU);
    if (view == VIEW_LINK) open_view(tank, VIEW_DEVICE);
    pocket_tank_link_stop();
    render_settings_cancel();
    save_settings();
    press.down = false;
    ignore_until_release = true;
    light_tap = false;
    bubble_loop = false;
    pocket_tank_audio_suspend();
}
