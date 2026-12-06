#include <math.h>
#include <stdio.h>
#include "jelly.h"
#include "lib_thumbs.h"
#include "pocket_tank_audio.h"
#include "pocket_tank_experimental.h"
#include "pocket_tank_shelf.h"
#include "progression.h"
#include "render.h"
#include "shelf.h"
#include "sounds.h"
#include "tal_api.h"
#include "tkl_system.h"

#define SHELF_PAGE_SIZE 8
#define SHELF_NO_CARD (-2)
#define LIBRARY_PAGES 2

typedef enum {
    PAGE_SHELF,
    PAGE_LIBRARY,
    PAGE_JELLY_THEME,
    PAGE_CARD,
    PAGE_RENAME,
    PAGE_REMOVE,
} shelf_page_t;

static shelf_page_t screen;
static int page, card, move_from;
static int library_page, picked_theme;
static int thumb_w, thumb_h;
static size_t thumb_pixels;
static uint16_t *thumbs;
static bool active_thumb_ready, refresh, locked;
static bool library_thumbs_ready;
static bool pressed;
static float press_x, press_y, hold;
static uint32_t press_ms;
static shelf_slot_t slots[SHELF_PAGE_SIZE];
static shelf_rename_t name_edit;
static const char *problem;

static const shelf_tank_t *tank_at(int index)
{
    return index == -1 ? shelf_now() : index >= 0 ? shelf_get(index) : NULL;
}

static int pages(void)
{
    const int places = shelf_count() + 1 + shelf_free_places();
    return (places + SHELF_PAGE_SIZE - 1) / SHELF_PAGE_SIZE;
}

void pocket_tank_shelf_open(void)
{
    screen = PAGE_SHELF;
    page = shelf_now()->pos / SHELF_PAGE_SIZE;
    card = move_from = SHELF_NO_CARD;
    pressed = locked = active_thumb_ready = false;
    refresh = true;
    problem = NULL;
    library_thumbs_ready = false;
    render_shelf_thumb_size(&thumb_w, &thumb_h);
    thumb_pixels = (size_t)thumb_w * thumb_h;
    if (!thumbs) thumbs = tal_psram_malloc((SHELF_PAGE_SIZE + 3) * thumb_pixels * sizeof(*thumbs));
}

void pocket_tank_shelf_close(void)
{
    render_shelf_free();
    if (thumbs) tal_psram_free(thumbs);
    thumbs = NULL;
}

static void refill_slots(void)
{
    for (int i = 0; i < SHELF_PAGE_SIZE; ++i) {
        const int index = shelf_at_pos(page * SHELF_PAGE_SIZE + i);
        const shelf_tank_t *entry = tank_at(index);
        if (!entry) {
            slots[i] = (shelf_slot_t){ .state = SHELF_EMPTY, .name = "" };
            continue;
        }
        uint16_t *thumb = thumbs ? thumbs + (index == -1 ? SHELF_PAGE_SIZE : i) * thumb_pixels : NULL;
        const bool photo = thumb && (index == -1 ? active_thumb_ready : shelf_thumb(index, thumb, thumb_pixels));
        slots[i] = (shelf_slot_t){
            .state = index == -1 ? SHELF_NOW : entry->time_mode == SHELF_TIME_PAUSED ? SHELF_PAUSED : SHELF_DORMANT,
            .name = entry->name, .experimental = SHELF_TYPE_EXPERIMENTAL(entry->type),
            .thumb = photo ? thumb : NULL,
        };
    }
    refresh = false;
}

static bool swap_tank(tank_t *tank)
{
    if (!progression_save(tank)) return false;
    progression_carry_t carry;
    progression_carry_take(tank, &carry);
    const uint16_t *thumb = active_thumb_ready ? thumbs + SHELF_PAGE_SIZE * thumb_pixels : NULL;
    if (!shelf_swap(card, thumb, thumb ? thumb_w : 0, thumb ? thumb_h : 0, &carry, sizeof(carry),
                    clock_port_now_unix())) return false;
    /* The boot finishes the journal and loads the incoming tank. */
    pocket_tank_audio_suspend();
    tkl_system_reset();
    return true;
}

static void tank_added(int index)
{
    if (index < 0) {
        problem = shelf_free_places() < 1 ? "TANK SHELF IS FULL" : "CANNOT ADD TANK";
        return;
    }
    page = shelf_get(index)->pos / SHELF_PAGE_SIZE;
    screen = PAGE_SHELF;
    refresh = true;
    pocket_tank_audio_play(SND_CONFIRM);
}

static int fish_tank_price(void)
{
    return shelf_count_type(SHELF_TYPE_FISH) > 0 ? SHELF_NEW_PRICE : 0;
}

static void tap_library(tank_t *tank, float x, float y)
{
    const int hit = render_library_tap(x, y, 2);
    const int64_t now = clock_port_now_unix();
    if (hit == LIB_TAP_BACK) screen = PAGE_SHELF;
    else if (hit == LIB_TAP_PREV || hit == LIB_TAP_NEXT) library_page = hit == LIB_TAP_NEXT;
    else if (hit >= LIB_TAP_ROW0 && hit < LIB_TAP_ROW0 + 2) {
        if (library_page == 0 && hit == LIB_TAP_ROW0 + 1) {
            if (shelf_jelly_themes() != (1u << JELLY_THEME_N) - 1) {
                picked_theme = -1;
                screen = PAGE_JELLY_THEME;
            }
            return;
        }
        const int type = library_page == 0 ? SHELF_TYPE_FISH :
                         hit == LIB_TAP_ROW0 ? SHELF_TYPE_PIRANHA : SHELF_TYPE_MINNOWS;
        const int price = type == SHELF_TYPE_FISH ? fish_tank_price() : shelf_xt_price(type);
        if (price < 0) return;
        if (tank->sd_balance < price) {
            problem = "NOT ENOUGH SAND DOLLARS";
            return;
        }
        if (type != SHELF_TYPE_FISH) tank_added(progression_get_xt(tank, type, now));
        else tank_added(price ? progression_buy_tank(tank, price, now) : shelf_new(type, now));
    }
}

static void tap_jelly_theme(float x, float y)
{
    const int hit = render_jelly_pick_tap(x, y);
    if (hit == JP_TAP_BACK) screen = PAGE_LIBRARY;
    else if (hit >= JP_TAP_THEME0 && hit < JP_TAP_THEME0 + JELLY_THEME_N) {
        const int theme = hit - JP_TAP_THEME0;
        if (!(shelf_jelly_themes() & (1u << theme))) picked_theme = theme;
    } else if (hit == JP_TAP_NEW && picked_theme >= 0) {
        tank_added(shelf_new_jelly(picked_theme, JELLY_TANK_NAMES[picked_theme], clock_port_now_unix()));
    }
}

static tank_shelf_action_t shelf_tap(tank_t *tank, float x, float y)
{
    if (problem) {
        problem = NULL;
        return TANK_SHELF_STAY;
    }
    if (screen == PAGE_REMOVE) {
        const int hit = render_shelf_remove_hit(x, y);
        if (hit == SHM_TAP_BACK || hit == SHM_TAP_OUTSIDE) screen = PAGE_CARD;
        return TANK_SHELF_STAY;
    }
    if (screen == PAGE_LIBRARY) {
        tap_library(tank, x, y);
        return TANK_SHELF_STAY;
    }
    if (screen == PAGE_JELLY_THEME) {
        tap_jelly_theme(x, y);
        return TANK_SHELF_STAY;
    }
    if (screen == PAGE_CARD) {
        const int hit = render_shelf_card_tap(x, y);
        if (hit == SHC_TAP_OUTSIDE) screen = PAGE_SHELF;
        if (hit == SHC_TAP_SETTINGS) return TANK_SHELF_SETTINGS;
        if (hit == SHC_TAP_RENAME) {
            const shelf_tank_t *cur = tank_at(card);
            if (cur) {
                render_shelf_rename_begin(&name_edit, cur->name);
                screen = PAGE_RENAME;
            }
        }
        if (card < 0) return TANK_SHELF_STAY;
        if (hit == SHC_TAP_DORMANT || hit == SHC_TAP_PAUSED) {
            if (!shelf_set_time(card, hit == SHC_TAP_PAUSED ? SHELF_TIME_PAUSED : SHELF_TIME_DORMANT,
                                clock_port_now_unix())) problem = "CANNOT SAVE TANK";
            refresh = true;
        }
        if (hit == SHC_TAP_SWAP && !swap_tank(tank)) problem = "CANNOT SWAP TANK";
        if (hit == SHC_TAP_MORE) screen = PAGE_REMOVE;
        return TANK_SHELF_STAY;
    }

    const int hit = render_shelf_tap(x, y);
    if (hit == SHELF_TAP_TOUCH_LOCK && move_from < 0) locked = !locked;
    if (locked) return TANK_SHELF_STAY;
    if (hit == SHELF_TAP_CLOSE) return TANK_SHELF_CLOSE;
    if (hit == SHELF_TAP_SETTINGS && move_from < 0) return TANK_SHELF_SETTINGS;
    if (hit == SHELF_TAP_PREV && page > 0) { --page; refresh = true; }
    if (hit == SHELF_TAP_NEXT && page + 1 < pages()) { ++page; refresh = true; }
    if (hit == SHELF_TAP_LIBRARY) {
        if (move_from >= 0) move_from = SHELF_NO_CARD;
        else {
            library_page = 0;
            screen = PAGE_LIBRARY;
        }
    }
    if (hit >= SHELF_TAP_SLOT0) {
        const int position = page * SHELF_PAGE_SIZE + hit - SHELF_TAP_SLOT0;
        if (move_from >= 0) {
            if (position != move_from && !shelf_move(shelf_at_pos(move_from), position)) problem = "CANNOT MOVE TANK";
            move_from = SHELF_NO_CARD;
            refresh = true;
        } else {
            card = shelf_at_pos(position);
            if (card != SHELF_NO_CARD) screen = PAGE_CARD;
        }
    }
    return TANK_SHELF_STAY;
}

tank_shelf_action_t pocket_tank_shelf_touch(tank_t *tank, float x, float y, bool down, uint32_t now)
{
    if (screen == PAGE_RENAME) {
        int hit = render_shelf_rename_touch(&name_edit, x, y, down);
        if (hit == SHR_CANCEL || hit == SHR_DONE) screen = PAGE_CARD;
        if (hit == SHR_DONE) {
            char name[SHELF_NAME_MAX + 1];
            render_shelf_rename_name(&name_edit, name, sizeof(name));
            if (!shelf_rename(card, name)) problem = "CANNOT SAVE NAME";
            refresh = true;
        }
        return TANK_SHELF_STAY;
    }
    if (down && !pressed) {
        pressed = true;
        press_x = x;
        press_y = y;
        press_ms = now;
        hold = 0;
    }
    if (!pressed) return TANK_SHELF_STAY;
    const uint32_t age = now - press_ms;
    const bool steady = fabsf(x - press_x) < 24 && fabsf(y - press_y) < 24;
    if (down && screen == PAGE_REMOVE) {
        if (render_shelf_remove_hit(press_x, press_y) == SHM_TAP_HOLD && steady &&
            render_shelf_remove_hit(x, y) == SHM_TAP_HOLD) {
            hold = age / (1000.0f * SHM_HOLD_S);
            if (hold >= 1) {
                if (progression_remove_tank(tank, card) >= 0) {
                    screen = PAGE_SHELF;
                    refresh = true;
                    pocket_tank_audio_play(SND_CONFIRM);
                } else {
                    problem = "CANNOT REMOVE TANK";
                }
                press_x = -1000;
                hold = 0;
            }
        } else {
            press_x = -1000;
            hold = 0;
        }
    }
    if (down) return TANK_SHELF_STAY;
    pressed = false;
    hold = 0;
    if (!steady) return TANK_SHELF_STAY;
    if (screen == PAGE_SHELF && !locked && !problem && move_from < 0 && age >= 700) {
        const int hit = render_shelf_tap(x, y);
        if (hit >= SHELF_TAP_SLOT0) {
            const int position = page * SHELF_PAGE_SIZE + hit - SHELF_TAP_SLOT0;
            if (shelf_at_pos(position) != SHELF_NO_CARD) move_from = position;
        }
        return TANK_SHELF_STAY;
    }
    return age < 700 ? shelf_tap(tank, x, y) : TANK_SHELF_STAY;
}

static void draw_library(tank_t *tank, uint16_t *frame)
{
    const unsigned themes = shelf_jelly_themes();
    library_row_t rows[2];
    render_library_set_page(library_page + 1, LIBRARY_PAGES);
    if (library_page == 0) {
        const int price = fish_tank_price();
        rows[0] = (library_row_t){
            .name = "FISH TANK", .line = "A NEW HOME FOR YOUR FISH.",
            .thumb = active_thumb_ready && !pocket_tank_experimental_active() ? thumbs + SHELF_PAGE_SIZE * thumb_pixels : NULL,
            .price = price, .installed = price > 0,
        };
        rows[1] = (library_row_t){
            .name = "JELLY TANK", .line = "GLOWING JELLIES DRIFTING IN THE DARK.",
            .experimental = true, .installed = themes != 0, .full = themes == (1u << JELLY_THEME_N) - 1,
        };
    } else {
        uint16_t *pictures = thumbs ? thumbs + (SHELF_PAGE_SIZE + 1) * thumb_pixels : NULL;
        if (pictures && !library_thumbs_ready) {
            library_thumbs_ready = lib_thumb(LIB_THUMB_PIRANHA, pictures, thumb_w, thumb_h) &&
                                   lib_thumb(LIB_THUMB_MINNOWS, pictures + thumb_pixels, thumb_w, thumb_h);
        }
        const int piranha = shelf_xt_price(SHELF_TYPE_PIRANHA), minnows = shelf_xt_price(SHELF_TYPE_MINNOWS);
        rows[0] = (library_row_t){
            .name = "PIRANHAS", .line = "TAP THE WATER TO DROP MEAT.", .experimental = true,
            .thumb = library_thumbs_ready ? pictures : NULL,
            .price = piranha < 0 ? 0 : piranha, .installed = piranha < 0, .full = piranha < 0,
        };
        rows[1] = (library_row_t){
            .name = "MINNOWS", .line = "TAP, DRAG OR FEED THE SCHOOL.", .experimental = true,
            .thumb = library_thumbs_ready ? pictures + thumb_pixels : NULL,
            .price = minnows < 0 ? 0 : minnows, .installed = minnows < 0, .full = minnows < 0,
        };
    }
    render_library(frame, TANK_W, rows, 2, tank->sd_balance, "");
}

void pocket_tank_shelf_draw(tank_t *tank, uint16_t *frame)
{
    if (thumbs && !active_thumb_ready) {
        if (pocket_tank_experimental_active()) pocket_tank_experimental_draw(frame, false);
        else render_tank(tank, frame, TANK_W);
        render_shelf_thumb(frame, thumbs + SHELF_PAGE_SIZE * thumb_pixels);
        active_thumb_ready = true;
    }
    if (refresh) refill_slots();
    if (problem) {
        const char *rows[] = { "OK" };
        render_t5_menu(frame, TANK_W, problem, rows, 1);
        return;
    }
    if (screen == PAGE_LIBRARY) {
        draw_library(tank, frame);
        return;
    }
    if (screen == PAGE_JELLY_THEME) {
        const char *names[JELLY_THEME_N];
        const uint16_t *pictures[JELLY_THEME_N] = {0};
        for (int i = 0; i < JELLY_THEME_N; i++) names[i] = JELLY_THEMES[i].name;
        render_jelly_pick_set_have(shelf_jelly_themes());
        render_jelly_pick(frame, TANK_W, names, pictures, picked_theme);
        return;
    }
    render_shelf_set_touch_lock(locked);
    const shelf_tank_t *moving = move_from >= 0 ? tank_at(shelf_at_pos(move_from)) : NULL;
    render_shelf_set_move(moving != NULL, move_from / SHELF_PAGE_SIZE == page ? move_from % SHELF_PAGE_SIZE : -1,
                          moving ? moving->name : NULL);
    render_shelf(frame, TANK_W, slots, page + 1, pages());
    const shelf_tank_t *entry = screen != PAGE_SHELF ? tank_at(card) : NULL;
    if (!entry) return;
    const shelf_slot_t *slot = &slots[entry->pos % SHELF_PAGE_SIZE];
    const int64_t now = clock_port_now_unix();
    const int days = entry->shelved_unix > 0 && now > entry->shelved_unix ? (now - entry->shelved_unix) / 86400 : 0;
    const bool experimental = SHELF_TYPE_EXPERIMENTAL(entry->type);
    const char *const kinds[] = {"FISH TANK", "JELLY TANK", "PIRANHA TANK", "MINNOW TANK"};
    const char *kind = entry->type < (sizeof(kinds) / sizeof(kinds[0])) ? kinds[entry->type] : "TANK";
    const char *theme = entry->type == SHELF_TYPE_JELLY && entry->variant < JELLY_THEME_N ?
                        JELLY_THEMES[entry->variant].name : NULL;
    render_shelf_set_jelly(theme);
    render_shelf_set_xt(entry->type == SHELF_TYPE_PIRANHA ? "PIRANHAS" :
                        entry->type == SHELF_TYPE_MINNOWS ? "MINNOWS" : NULL);
    if (screen == PAGE_RENAME) {
        render_shelf_rename(frame, TANK_W, slot, &name_edit, 3, tank->clock);
    } else {
        render_shelf_card(frame, TANK_W, slot, kind, days, experimental ? -1 : days);
        if (screen == PAGE_REMOVE) {
            int counts[3];
            const int refund = shelf_refund_value(card, counts);
            render_shelf_remove(frame, TANK_W, slot, refund, counts, hold, 3);
        }
    }
}
