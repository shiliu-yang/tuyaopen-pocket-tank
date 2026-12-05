#include <stdint.h>
#include "pocket_tank_board.h"
#include "tal_api.h"

#define CLOCK_MIN_UTC INT64_C(1704067200)
#define CLOCK_MAX_UTC INT64_C(4102444800)

static int64_t clock_utc;
static uint32_t clock_ms;

int64_t clock_port_now_unix(void)
{
    if (clock_utc == 0) return 0;
    const uint32_t now = tal_system_get_millisecond();
    const uint32_t elapsed = (now - clock_ms) / 1000;
    clock_utc += elapsed;
    clock_ms += elapsed * 1000;
    return clock_utc;
}

#if defined(TANK_ROUND)
#include <math.h>
#include <time.h>
#include "board_com_api.h"
#include "battery.h"
#include "notice.h"
#include "qmi8658.h"
#include "rtc_judge.h"
#include "tdl_power_manage.h"
#include "tkl_i2c.h"

#define RTC_ADDRESS 0x51
#define RTC_SECONDS 0x04
#define BATTERY_LOW_PERCENT 15

static TDL_POWER_HANDLE power;
static bool battery_valid;
static bool battery_warned;
static int battery_pct, battery_mv, battery_state;
static uint32_t last_battery, last_orientation;
static unsigned quarter, candidate, stable_samples;
static bool poweroff_requested;
static bool poweroff_ready;

static bool read_rtc(void *context, uint8_t fields[7])
{
    (void)context;
    uint8_t reg = RTC_SECONDS;
    return tkl_i2c_master_send(TUYA_I2C_NUM_0, RTC_ADDRESS, &reg, 1, false) == OPRT_OK &&
           tkl_i2c_master_receive(TUYA_I2C_NUM_0, RTC_ADDRESS, fields, 7, false) == OPRT_OK;
}

static void rtc_pause(void)
{
    tal_system_sleep(5);
}

static uint8_t bcd(int number)
{
    return (number / 10) * 16 + number % 10;
}

static bool write_rtc(int64_t utc)
{
    time_t time = (time_t)utc;
    struct tm date;
    if ((int64_t)time != utc || !gmtime_r(&time, &date)) return false;
    uint8_t data[] = { RTC_SECONDS, bcd(date.tm_sec), bcd(date.tm_min), bcd(date.tm_hour),
                       bcd(date.tm_mday), date.tm_wday, bcd(date.tm_mon + 1), bcd(date.tm_year - 100) };
    return tkl_i2c_master_send(TUYA_I2C_NUM_0, RTC_ADDRESS, data, sizeof(data), false) == OPRT_OK;
}

void pocket_tank_clock_init(void)
{
    int64_t utc = 0;
    const int result = rtcj_boot(read_rtc, NULL, rtc_pause, &utc, NULL);
    if (result == RTCJ_OK && utc >= CLOCK_MIN_UTC && utc < CLOCK_MAX_UTC) {
        clock_utc = utc;
        clock_ms = tal_system_get_millisecond();
    }
    PR_NOTICE("Tank RTC: %s", clock_utc ? "time restored" : result == RTCJ_UNKNOWN ? "read unavailable" : "time unset");
}

/* The Waveshare BSP retains its default PWR behavior for every other app. */
bool pocket_tank_waveshare_poweroff_hook(void)
{
    if (!__atomic_load_n(&poweroff_ready, __ATOMIC_RELAXED)) return false;
    __atomic_store_n(&poweroff_requested, true, __ATOMIC_RELAXED);
    return true;
}

bool pocket_tank_board_poweroff_requested(void)
{
    return __atomic_exchange_n(&poweroff_requested, false, __ATOMIC_RELAXED);
}

extern void board_waveshare_power_off(void);

void pocket_tank_board_poweroff(void)
{
    board_waveshare_power_off();
}

void pocket_tank_board_init(void)
{
    __atomic_store_n(&poweroff_ready, true, __ATOMIC_RELAXED);
    power = tdl_power_find(POWER_NAME);
    const uint32_t now = tal_system_get_millisecond();
    last_battery = now - 2000;
    last_orientation = now - 150;
}

static void poll_battery(void)
{
    uint8_t percent;
    uint32_t millivolts;
    TDL_CHG_STATE_E charge;
    const bool was_valid = battery_valid;
    battery_valid = power && tdl_power_battery_get_voltage(power, &millivolts) == OPRT_OK &&
                    millivolts >= 2500 && millivolts <= 4500 &&
                    tdl_power_battery_get_percent(power, &percent) == OPRT_OK &&
                    tdl_power_charger_get_state(power, &charge) == OPRT_OK;
    if (!battery_valid) return;
    battery_pct = percent;
    battery_mv = millivolts;
    const int state = charge == TDL_CHG_CHARGING ? BAT_CHARGING :
                      charge == TDL_CHG_FULL ? BAT_FULL : BAT_ON_BATTERY;
    if (!was_valid || state != battery_state) {
        PR_NOTICE("Tank battery: %u pct, %u mV, charger=%s", (unsigned)percent, (unsigned)millivolts,
                  state == BAT_CHARGING ? "charging" : state == BAT_FULL ? "full" : "inactive");
    }
    battery_state = state;
    if (battery_state != BAT_ON_BATTERY || percent >= BATTERY_LOW_PERCENT + 5) battery_warned = false;
    if (battery_state == BAT_ON_BATTERY && percent <= BATTERY_LOW_PERCENT && !battery_warned) {
        notice_low_battery();
        battery_warned = true;
    }
}

void pocket_tank_board_poll(uint32_t now, bool rotate)
{
    if (now - last_battery >= 2000) {
        last_battery = now;
        poll_battery();
    }
    if (!rotate) {
        stable_samples = 0;
        return;
    }
    if (now - last_orientation < 150) return;
    last_orientation = now;
    float x, y, z;
    if (g_qmi8658_dev.accel_lsb_div == 0 ||
        qmi8658_read_accel(&g_qmi8658_dev, &x, &y, &z) != OPRT_OK) {
        stable_samples = 0;
        return;
    }
    const float ax = fabsf(x), ay = fabsf(y), az = fabsf(z);
    if (fmaxf(ax, ay) < 1.35f * fmaxf(fminf(ax, ay), az)) {
        stable_samples = 0;
        return;
    }
    /* Measured facing the AMOLED: +X points toward the top, +Y toward the left. */
    const unsigned next = ax > ay ? (x > 0 ? 0 : 2) : (y > 0 ? 3 : 1);
    if (next != candidate) {
        candidate = next;
        stable_samples = 0;
    }
    if (stable_samples < 3 && ++stable_samples == 3 && quarter != candidate) {
        quarter = candidate;
        PR_NOTICE("Tank orientation: %u degrees", quarter * 90);
    }
}

unsigned pocket_tank_board_quarter(void)
{
    return quarter;
}

bool pocket_tank_board_battery(int *percent, int *millivolts, int *state)
{
    if (!battery_valid) return false;
    *percent = battery_pct;
    *millivolts = battery_mv;
    *state = battery_state;
    return true;
}
#else
void pocket_tank_clock_init(void) {}
#endif

bool pocket_tank_clock_set(int64_t utc)
{
    if (utc < CLOCK_MIN_UTC || utc >= CLOCK_MAX_UTC) return false;
    clock_utc = utc;
    clock_ms = tal_system_get_millisecond();
#if defined(TANK_ROUND)
    if (!write_rtc(utc)) PR_WARN("Tank RTC write failed");
#endif
    return true;
}
