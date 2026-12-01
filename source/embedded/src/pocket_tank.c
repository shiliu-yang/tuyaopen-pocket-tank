#include <math.h>
#include <string.h>

#include "board_com_api.h"
#include "collection.h"
#include "pocket_tank.h"
#include "pocket_tank_audio.h"
#include "pocket_tank_board.h"
#include "pocket_tank_experimental.h"
#include "pocket_tank_net.h"
#include "pocket_tank_ui.h"
#include "progression.h"
#include "render.h"
#include "sounds.h"
#include "shelf.h"
#include "tal_api.h"
#include "tdl_button_manage.h"
#include "tdl_display_manage.h"
#include "tdl_tp_manage.h"
#include "tkl_fs.h"
#include "tkl_memory.h"

#if defined(TANK_ROUND)
#define LCD_WIDTH TANK_W
#define LCD_HEIGHT TANK_H
#define WAKE_KEY "KEY"
#elif defined(POCKET_TANK_NICEMCU)
#define LCD_WIDTH 320
#define LCD_HEIGHT 240
#define WAKE_KEY "KEY"
#else
#define LCD_WIDTH 480
#define LCD_HEIGHT 320
#define WAKE_KEY "USER"
#endif
#define VIEW_WIDTH ((TANK_W * LCD_HEIGHT + TANK_H / 2) / TANK_H)
#define VIEW_LEFT ((LCD_WIDTH - VIEW_WIDTH) / 2)
#define FRAME_PERIOD_MS 40
#define ADVISOR_SLICE_MS 20
#define ROTATE_TILE 8

static TDL_DISP_HANDLE_T display;
static TDL_TP_HANDLE_T touch;
static TDL_FB_MANAGE_HANDLE_T frames;
static TDL_DISP_DEV_INFO_T panel;
static bool panel_is_portrait;
#if defined(POCKET_TANK_NICEMCU)
static uint8_t lcd_brightness = 100;
#endif
static bool swap_colors;
static uint16_t *canvas;
#if !defined(TANK_ROUND)
static uint16_t viewport_x[VIEW_WIDTH];
static uint32_t viewport_y[LCD_HEIGHT];
#endif
static tank_t tank;
static bool sleep_toggle;
static int display_quarter;
static bool finger_down;

void pocket_tank_set_brightness(uint8_t level)
{
#if defined(POCKET_TANK_NICEMCU)
    lcd_brightness = level;
#endif
    OPERATE_RET status = tdl_disp_set_brightness(display, level);
    if (status != OPRT_OK) {
        PR_ERR("Tank backlight set failed: %d", status);
    }
}

void pocket_tank_request_sleep_toggle(void)
{
    __atomic_store_n(&sleep_toggle, true, __ATOMIC_RELAXED);
}

static void on_user_button(char *name, TDL_BUTTON_TOUCH_EVENT_E event, void *arg)
{
    (void)name;
    (void)event;
    (void)arg;
    pocket_tank_request_sleep_toggle();
}

static bool init_user_button(void)
{
    TDL_BUTTON_HANDLE button;
    TDL_BUTTON_CFG_T config = { .button_debounce_time = 40, .long_start_valid_time = 2000 };
    OPERATE_RET status = tdl_button_create(BUTTON_NAME, &config, &button);
    if (status != OPRT_OK) {
        PR_ERR("Tank user button unavailable: %d", status);
        return false;
    }
    tdl_button_event_register(button, TDL_BUTTON_PRESS_UP, on_user_button);
    PR_NOTICE("Tank user button ready for sleep/wake");
    return true;
}

static bool init_display(void)
{
    display = tdl_disp_find_dev(DISPLAY_NAME);
    if (display == NULL || tdl_disp_dev_get_info(display, &panel) != OPRT_OK) {
        PR_ERR("Board display is not registered");
        return false;
    }
    panel_is_portrait = LCD_WIDTH != LCD_HEIGHT && panel.width == LCD_HEIGHT && panel.height == LCD_WIDTH;
    if (!panel_is_portrait && (panel.width != LCD_WIDTH || panel.height != LCD_HEIGHT)) {
        PR_ERR("Unsupported panel size: %ux%u", panel.width, panel.height);
        return false;
    }
    OPERATE_RET error = tdl_disp_dev_open(display);
    if (error != OPRT_OK) {
        PR_ERR("Panel open failed: %d", error);
        return false;
    }
    pocket_tank_set_brightness(pocket_tank_ui_brightness());
    PR_NOTICE("Panel ready: native %ux%u, viewport %dx%d", panel.width, panel.height, VIEW_WIDTH, LCD_HEIGHT);
    swap_colors = panel.is_swap;
#if !defined(TANK_ROUND)
    for (int x = 0; x < VIEW_WIDTH; ++x) {
        viewport_x[x] = x * TANK_W / VIEW_WIDTH;
    }
    for (int y = 0; y < LCD_HEIGHT; ++y) {
        viewport_y[y] = y * TANK_H / LCD_HEIGHT * TANK_W;
    }
#endif
    canvas = tal_psram_malloc(TANK_W * TANK_H * sizeof(*canvas));
    if (canvas == NULL || tdl_disp_fb_manage_init(&frames) != OPRT_OK) {
        PR_ERR("Cannot create tank canvas or LCD buffer pool");
        return false;
    }
    for (int i = 0; i < 2; ++i) {
        if (tdl_disp_fb_manage_add(frames, panel.fmt, panel.width, panel.height) != OPRT_OK) {
            PR_ERR("Cannot allocate LCD framebuffer %d", i);
            return false;
        }
    }
    return true;
}

#if !defined(TANK_ROUND)
static void fill_portrait_panel(uint16_t *pixels)
{
#if defined(POCKET_TANK_NICEMCU)
    /* Match the BSP's LVGL rotation of 90 degrees for the native ST7789. */
    const bool reverse = panel.rotation == TUYA_DISPLAY_ROTATION_90;
#else
    const bool reverse = false;
#endif
    const int left = reverse ? LCD_WIDTH - VIEW_LEFT - VIEW_WIDTH : VIEW_LEFT;
    uint16_t *viewport = pixels + left * LCD_HEIGHT;
    uint16_t *right = viewport + VIEW_WIDTH * LCD_HEIGHT;
    memset(pixels, 0, left * LCD_HEIGHT * sizeof(*pixels));
    memset(right, 0, (LCD_WIDTH - left - VIEW_WIDTH) * LCD_HEIGHT * sizeof(*pixels));
    /* Read each source row and write each rotated row in short contiguous runs. */
    for (int x = 0; x < VIEW_WIDTH; x += ROTATE_TILE) {
        int width = VIEW_WIDTH - x < ROTATE_TILE ? VIEW_WIDTH - x : ROTATE_TILE;
        for (int column = 0; column < LCD_HEIGHT; column += ROTATE_TILE) {
            uint16_t tile[ROTATE_TILE][ROTATE_TILE];
            for (int y = 0; y < ROTATE_TILE; ++y) {
                const int source_y = reverse ? column + y : LCD_HEIGHT - 1 - column - y;
                const uint16_t *source = canvas + viewport_y[source_y];
                for (int i = 0; i < width; ++i) {
                    tile[i][y] = source[viewport_x[x + i]];
                }
            }
            for (int i = 0; i < width; ++i) {
                const int row_index = reverse ? VIEW_WIDTH - 1 - x - i : x + i;
                uint16_t *row = viewport + row_index * LCD_HEIGHT + column;
                memcpy(row, tile[i], sizeof(tile[i]));
            }
        }
    }
}
#endif

static void fill_panel(uint16_t *pixels)
{
#if defined(TANK_ROUND)
    if (display_quarter == 0) {
        memcpy(pixels, canvas, TANK_W * TANK_H * sizeof(*pixels));
        return;
    }
    if (display_quarter == 2) {
        const size_t count = TANK_W * TANK_H;
        for (size_t i = 0; i < count; ++i) pixels[i] = canvas[count - 1 - i];
        return;
    }
    const bool clockwise = display_quarter == 1;
    for (int y = 0; y < TANK_H; y += ROTATE_TILE) {
        const int height = TANK_H - y < ROTATE_TILE ? TANK_H - y : ROTATE_TILE;
        for (int x = 0; x < TANK_W; x += ROTATE_TILE) {
            const int width = TANK_W - x < ROTATE_TILE ? TANK_W - x : ROTATE_TILE;
            uint16_t tile[ROTATE_TILE][ROTATE_TILE];
            for (int row = 0; row < height; ++row) {
                const uint16_t *source = canvas + (y + row) * TANK_W + x;
                for (int col = 0; col < width; ++col) tile[col][clockwise ? height - row - 1 : row] = source[col];
            }
            for (int col = 0; col < width; ++col) {
                const int dst_y = clockwise ? x + col : TANK_H - 1 - x - col;
                const int dst_x = clockwise ? TANK_W - y - height : y;
                memcpy(pixels + dst_y * TANK_W + dst_x, tile[col], height * sizeof(*pixels));
            }
        }
    }
#else
    if (panel_is_portrait) {
        fill_portrait_panel(pixels);
    } else {
        for (int y = 0; y < LCD_HEIGHT; ++y) {
            uint16_t *row = pixels + y * LCD_WIDTH;
            const uint16_t *source = canvas + viewport_y[y];
            memset(row, 0, VIEW_LEFT * sizeof(*row));
            for (int x = 0; x < VIEW_WIDTH; ++x) {
                row[VIEW_LEFT + x] = source[viewport_x[x]];
            }
            memset(row + VIEW_LEFT + VIEW_WIDTH, 0, (LCD_WIDTH - VIEW_LEFT - VIEW_WIDTH) * sizeof(*row));
        }
    }
    if (display_quarter == 2) {
        const size_t count = LCD_WIDTH * LCD_HEIGHT;
        for (size_t i = 0; i < count / 2; ++i) {
            uint16_t first = pixels[i];
            pixels[i] = pixels[count - 1 - i];
            pixels[count - 1 - i] = first;
        }
    }
#endif
}

static bool present(bool blank)
{
    TDL_DISP_FRAME_BUFF_T *frame = tdl_disp_get_free_fb(frames);
    if (frame == NULL) {
        return false;
    }
    uint16_t *pixels = (uint16_t *)frame->frame;
    if (blank) {
        memset(pixels, 0, LCD_WIDTH * LCD_HEIGHT * sizeof(*pixels));
    } else {
        fill_panel(pixels);
#if defined(POCKET_TANK_NICEMCU)
        /* The GPIO backlight supports on/off. Dim the picture for intermediate levels. */
        if (lcd_brightness < 100) {
            const uint32_t scale = (lcd_brightness * 64u + 50u) / 100u;
            for (size_t i = 0; i < LCD_WIDTH * LCD_HEIGHT; ++i) {
                const uint32_t pixel = pixels[i];
                const uint32_t rb = (((pixel & 0xf81f) * scale) >> 6) & 0xf81f;
                const uint32_t g = (((pixel & 0x07e0) * scale) >> 6) & 0x07e0;
                pixels[i] = (uint16_t)(rb | g);
            }
        }
#endif
        if (swap_colors) {
            tdl_disp_dev_rgb565_swap(pixels, LCD_WIDTH * LCD_HEIGHT);
        }
    }
    if (tdl_disp_dev_flush(display, frame) != OPRT_OK) {
        frame->free_cb(frame);
        return false;
    }
    return true;
}

static bool blank_display(void)
{
#if defined(TANK_ROUND)
    /* CO5300 clamps zero brightness, so send a frame with all OLED pixels off. */
    return present(true);
#else
    pocket_tank_set_brightness(0);
    return true;
#endif
}

static void init_render_cache(void)
{
    uint16_t *scene = tal_psram_malloc(TANK_W * TANK_H * sizeof(*scene));
    uint32_t *dirty = tal_psram_malloc(RENDER_DIRTY_WORDS * sizeof(*dirty));
    if (scene == NULL || dirty == NULL) {
        tal_psram_free(scene);
        tal_psram_free(dirty);
        PR_NOTICE("Scene cache unavailable; drawing complete frames");
        return;
    }
    render_set_scene_cache(scene);
    render_set_dirty_mask(dirty);
    render_set_vignette_cache(tal_psram_malloc(render_vignette_cache_bytes()));
}

static void show_message(const char *message, bool error)
{
    memset(canvas, 0, TANK_W * TANK_H * sizeof(*canvas));
    const char *title = "POCKET TANK";
    render_text(canvas, TANK_W, (TANK_W - render_text_w(title, 3)) / 2, TANK_H / 2 - 30, 3, 0xdbeeff, title);
    render_text(canvas, TANK_W, (TANK_W - render_text_w(message, 2)) / 2, TANK_H / 2 + 10, 2,
                error ? 0xffab88 : 0xdbeeff, message);
    present(false);
    if (error) {
        PR_ERR("%s", message);
    }
}

static void poll_touch(uint32_t now)
{
    if (touch == NULL) {
        return;
    }
    TDL_TP_POS_T point;
    uint8_t count = 0;
    if (tdl_tp_dev_read(touch, 1, &point, &count) != OPRT_OK) {
        return;
    }
    finger_down = count > 0;
    if (count == 0) {
        pocket_tank_ui_touch(&tank, -1, -1, false, now);
        return;
    }
    int x = point.x, y = point.y;
    if (panel_is_portrait) {
#if defined(POCKET_TANK_NICEMCU)
        if (panel.rotation == TUYA_DISPLAY_ROTATION_90) {
            x = LCD_WIDTH - 1 - point.y;
            y = point.x;
        } else
#endif
        {
            x = point.y;
            y = LCD_HEIGHT - 1 - point.x;
        }
    }
    x -= VIEW_LEFT;
    float logical_x = x * (float)TANK_W / VIEW_WIDTH;
    float logical_y = y * (float)TANK_H / LCD_HEIGHT;
    tank_quarter_from_upright(display_quarter, &logical_x, &logical_y);
    pocket_tank_ui_calibrate_point(&logical_x, &logical_y, display_quarter);
    pocket_tank_ui_touch(&tank, logical_x, logical_y, true, now);
}

static bool touch_wake(bool *armed)
{
    TDL_TP_POS_T point;
    uint8_t count = 0;
    if (touch == NULL || tdl_tp_dev_read(touch, 1, &point, &count) != OPRT_OK) {
        return false;
    }
    if (count == 0) {
        *armed = true;
        return false;
    }
    return *armed;
}

void pocket_tank_run(void)
{
    pocket_tank_ui_load_brightness();
    PR_NOTICE("Mounting microSD: SRAM free=%d, PSRAM free=%d", tkl_system_get_free_heap_size(),
              tal_psram_get_free_heap_size());
    int32_t status = tkl_fs_mount(POCKET_TANK_MOUNT, DEV_SDCARD);
    if (!init_display()) {
        return;
    }
    if (status != OPRT_OK) {
        PR_ERR("SD mount failed: %d", status);
        show_message("INSERT FAT32 SD AND RESTART", true);
        return;
    }
    touch = tdl_tp_find_dev(DISPLAY_NAME);
    if (touch == NULL || tdl_tp_dev_open(touch) != OPRT_OK) {
        touch = NULL;
        PR_ERR("Cannot open board touch panel");
    }
    pocket_tank_net_init();
    pocket_tank_clock_init();
    if (!pocket_tank_shelf_init()) PR_WARN("Tank shelf unavailable");
    shelf_boot(clock_port_now_unix());
    const bool experimental = SHELF_TYPE_EXPERIMENTAL(shelf_now()->type);
    progression_set_jelly(experimental);
    if (experimental) {
        show_message("LOADING TANK", false);
        pocket_tank_experimental_init(shelf_now());
    } else {
        show_message("LOADING MODEL FROM SD", false);
        const char *error = pocket_tank_advisor_start();
        if (error != NULL) {
            show_message(error, true);
            return;
        }
        init_render_cache();
        void *visitor_pages = tal_psram_malloc(collection_more_size());
        if (visitor_pages) {
            memset(visitor_pages, 0, collection_more_size());
            collection_set_more(visitor_pages);
        }
    }
    tank_init(&tank, tal_system_get_random(UINT32_MAX));
    progression_boot(&tank);
    progression_shelf_settle(&tank);
    progression_swap_carry(&tank);
    shelf_paid_note();
    shelf_home_note();
#if defined(TANK_ROUND)
    display_quarter = tank.orient_q;
    pocket_tank_board_init();
#endif
    progression_save(&tank);
    const bool button_ready = init_user_button();
    pocket_tank_ui_init(&tank);
    PR_NOTICE("Tank running: %d fish, LCD %dx%d, touch=%s", tank.n_fish, LCD_WIDTH, LCD_HEIGHT,
              touch == NULL ? "unavailable" : "ready");
    uint32_t previous = tal_system_get_millisecond();
    uint32_t last_report = previous;
    uint32_t slept_at = 0;
    unsigned rendered = 0;
    bool asleep = false;
    bool wake_touch_armed = false;
    for (;;) {
        uint32_t now = tal_system_get_millisecond();
#if defined(TANK_ROUND)
        if (pocket_tank_board_poweroff_requested() && !pocket_tank_ui_update_busy()) {
            if (asleep && !experimental) {
                progression_slept(&tank, (now - slept_at) / 1000.0f);
                progression_woke(&tank);
                slept_at = now;
            }
            pocket_tank_ui_suspend(&tank);
            if (progression_save(&tank)) {
                PR_NOTICE("Tank saved before PWR shutdown");
                pocket_tank_board_poweroff();
            } else {
                PR_ERR("Tank PWR shutdown deferred: SD save failed");
            }
        }
#endif
        const bool toggle = __atomic_exchange_n(&sleep_toggle, false, __ATOMIC_RELAXED);
        if ((toggle && !pocket_tank_ui_update_busy() && (button_ready || touch != NULL)) || (asleep && touch_wake(&wake_touch_armed))) {
            if (asleep) {
                const uint32_t slept_ms = now - slept_at;
                if (!experimental) {
                    progression_slept(&tank, slept_ms / 1000.0f);
                    progression_woke(&tank);
                    progression_save(&tank);
                }
                previous = now;
                last_report = now;
                rendered = 0;
                pocket_tank_set_brightness(pocket_tank_ui_brightness());
                pocket_tank_audio_play(SND_LIGHT_ON);
                PR_NOTICE("Tank awake after %u ms", (unsigned)slept_ms);
            } else {
                if (!blank_display()) {
                    PR_ERR("Cannot blank the display for sleep");
                    continue;
                }
                pocket_tank_ui_suspend(&tank);
                progression_save(&tank);
                slept_at = tal_system_get_millisecond();
                wake_touch_armed = false;
                PR_NOTICE("Tank asleep, touch screen or press " WAKE_KEY " to wake");
            }
            asleep = !asleep;
        }
        if (asleep) {
            tal_system_sleep(80);
            continue;
        }
        float dt = fminf((now - previous) / 1000.0f, 0.20f);
        previous = now;
        poll_touch(now);
#if defined(TANK_ROUND)
        pocket_tank_board_poll(now, !finger_down && (!tank.orient_lock || pocket_tank_ui_calibrating()));
        if (!finger_down) {
            const int sensed = pocket_tank_board_quarter();
            display_quarter = pocket_tank_ui_quarter(tank_orient(&tank, sensed), sensed);
        }
#else
        if (!finger_down) display_quarter = pocket_tank_ui_quarter(0, -1);
#endif
        pocket_tank_ui_update(&tank, dt);
        if (experimental) {
            tank.clock += dt;
            pocket_tank_experimental_tick(dt);
        } else {
            tank_tick(&tank, dt, pocket_tank_advise);
            if (!pocket_tank_ui_update_busy()) progression_tick(&tank, dt);
            collection_tick(&tank, dt);
        }
        pocket_tank_ui_draw(&tank, canvas);
        rendered += present(false);
        if (now - last_report >= 10000) {
            PR_NOTICE("Tank: %d fish, %u.%u fps, PSRAM free=%d", tank.n_fish, rendered / 10, rendered % 10,
                      tal_psram_get_free_heap_size());
            last_report = now;
            rendered = 0;
        }
        uint32_t spent = (uint32_t)tal_system_get_millisecond() - now;
        /* Reserve CPU time for the advisor while the ordinary fish tank is active. */
        const uint32_t min_idle = experimental ? 1 : ADVISOR_SLICE_MS;
        tal_system_sleep(spent < FRAME_PERIOD_MS - min_idle ? FRAME_PERIOD_MS - spent : min_idle);
    }
}
