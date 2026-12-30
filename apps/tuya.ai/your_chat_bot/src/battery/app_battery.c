/**
 * @file app_battery.c
 * @brief Battery/charge status for the app, over the tdl_power abstraction.
 *        Board hardware (ADC divider, charge GPIO, curve, thresholds) lives in the
 *        board's power registration; this module only polls/reports and owns policy.
 * @version 0.2
 * @copyright Copyright (c) 2021-2025 Tuya Inc. All Rights Reserved.
 */
#include "app_battery.h"
#include "app_dp.h"
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
#include "a100_keys.h"
#endif

#include "tal_api.h"
#include "tdl_power_manage.h"

#define GET_BATTERY_TIME_MS (5 * 60 * 1000) // 5 minutes

static TDL_POWER_HANDLE sg_pwr               = NULL;
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
static THREAD_HANDLE sg_power_thread;
#else
static TIMER_ID         sg_battery_timer_id  = NULL;
#endif
static uint8_t          sg_battery_percentage = 50;
static volatile bool    sg_is_charging       = false;

#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
// One atomic snapshot for both pages. Zero means no valid reading yet.
static unsigned power_snapshot;
static uint32_t low_since;
static unsigned low_samples;
static bool first_sample = true;

unsigned a100_power_snapshot(void)
{
    return __atomic_load_n(&power_snapshot, __ATOMIC_ACQUIRE);
}

static void power_policy(bool sample, int percent, int charge)
{
    static int source = -1, level = -1;
    static uint32_t last_attempt;
    uint32_t now = tal_system_get_millisecond();
    if (source != charge) {
        source = charge;
        level = -1;
        low_samples = 0;
    }
    if (sample) {
        level = percent;
        if (charge != TDL_CHG_DISCHARGE || level < 0 || level >= 5) {
            low_samples = 0;
        } else if (low_samples < 3) {
            ++low_samples;
            if (first_sample) low_samples = 3;
            if (low_samples == 3) {
                low_since = now;
                last_attempt = now;
            }
        }
        first_sample = false;
    }
    if (charge != TDL_CHG_DISCHARGE) low_samples = 0;
    unsigned seconds = 0;
    if (low_samples == 3) {
        uint32_t elapsed = now - low_since;
        seconds = elapsed < 5000u ? 5u - elapsed / 1000u : 1u;
    }
    unsigned snapshot = (unsigned)(level + 1) | ((unsigned)(charge + 1) << 8) | (seconds << 16);
    __atomic_store_n(&power_snapshot, snapshot, __ATOMIC_RELEASE);
    if (seconds && now - low_since >= 5000u && now - last_attempt >= 1000u) {
        last_attempt = now;
        a100_low_shutdown();
    }
}

bool a100_low_discharging(void)
{
    TDL_CHG_STATE_E state;
    int charge = tdl_power_charger_get_state(sg_pwr, &state) == OPRT_OK ? (int)state : -1;
    if (charge == TDL_CHG_DISCHARGE) return true;
    power_policy(true, -1, charge);
    return false;
}

bool a100_low_confirm(void)
{
    TDL_CHG_STATE_E state;
    uint8_t percent;
    int level = tdl_power_battery_get_percent(sg_pwr, &percent) == OPRT_OK ? percent : -1;
    int charge = tdl_power_charger_get_state(sg_pwr, &state) == OPRT_OK ? (int)state : -1;
    if (level >= 0 && level < 5 && charge == TDL_CHG_DISCHARGE) return true;
    // Publish the new reading before restoring the page. A cancelled countdown
    // must not reappear on the next UI tick.
    power_policy(true, level, charge);
    return false;
}
#endif

static void __battery_refresh(bool sample_battery)
{
    uint8_t         pct = 0;
    TDL_CHG_STATE_E st;
    int percent = -1, charge = -1;

    if (sample_battery && OPRT_OK == tdl_power_battery_get_percent(sg_pwr, &pct)) {
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
        // Require repeated readings for small fluctuations on the steep part of the curve.
        static int previous = -1;
        static int candidate = -1;
        if (previous >= 0 && (pct < 5) == (previous < 5) && (pct <= 10) == (previous <= 10) &&
            pct != previous && candidate != pct &&
            (int)pct - previous < 3 && previous - (int)pct < 3) {
            candidate = pct;
            pct = previous;
        } else {
            candidate = -1;
            previous = pct;
        }
#endif
        sg_battery_percentage = pct;
        percent = pct;
    }
    if (OPRT_OK == tdl_power_charger_get_state(sg_pwr, &st)) {
        sg_is_charging = (TDL_CHG_CHARGING == st);
        charge = st;
    }
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    // Only transitions need an extra update. Keep pending DP retries at the ADC cadence.
    power_policy(sample_battery, percent, charge);
    unsigned current = a100_power_snapshot();
    // The shutdown check can cancel synchronously with a newer sample.
    if ((int)((current >> 8) & 255u) - 1 != charge || (sample_battery && (int)(current & 255u) - 1 != percent)) {
        charge = (int)((current >> 8) & 255u) - 1;
        percent = (int)(current & 255u) - 1;
        if (charge >= 0) sg_is_charging = charge == TDL_CHG_CHARGING;
        if (percent >= 0) sg_battery_percentage = percent;
    }
    static int last_charge = -1;
    if (!sample_battery && (charge < 0 || charge == last_charge)) return;
    if (charge >= 0) last_charge = charge;
#endif
    app_dp_power_update(percent, charge);
}

#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
// A reset must not overlap an ADC mailbox transaction.
static unsigned power_paused, power_busy;

bool a100_power_pause(void)
{
    __atomic_store_n(&power_paused, 1, __ATOMIC_SEQ_CST);
    for (int i = 0; i < 100; ++i) {
        if (!__atomic_load_n(&power_busy, __ATOMIC_SEQ_CST)) return true;
        tal_system_sleep(10);
    }
    __atomic_store_n(&power_paused, 0, __ATOMIC_SEQ_CST);
    return false;
}

void a100_power_resume(void)
{
    __atomic_store_n(&power_paused, 0, __ATOMIC_SEQ_CST);
}

// ADC and debounce sleep, and publishing can block. Keep all three off the timer/IRQ path.
static void a100_power_task(void *arg)
{
    enum { CHARGER_POLL_MS = 100, BATTERY_POLL_MS = 2000 };
    tal_system_sleep(100);
    uint32_t last_adc = (uint32_t)tal_system_get_millisecond() - BATTERY_POLL_MS;
    for (;;) {
        uint32_t now = tal_system_get_millisecond();
        bool sample_battery = now - last_adc >= BATTERY_POLL_MS;
        __atomic_store_n(&power_busy, 1, __ATOMIC_SEQ_CST);
        if (!__atomic_load_n(&power_paused, __ATOMIC_SEQ_CST)) {
            if (sample_battery) last_adc = now;
            __battery_refresh(sample_battery);
        }
        __atomic_store_n(&power_busy, 0, __ATOMIC_SEQ_CST);
        uint32_t elapsed = (uint32_t)tal_system_get_millisecond() - now;
        tal_system_sleep(elapsed < CHARGER_POLL_MS ? CHARGER_POLL_MS - elapsed : 1);
    }
}
#else
static void __battery_timer_cb(TIMER_ID timer_id, void *arg)
{
    __battery_refresh(true);
}

static void __charge_evt_cb(TDL_CHG_STATE_E state, void *arg)
{
    sg_is_charging = (TDL_CHG_CHARGING == state);
    app_dp_power_update(-1, state);
}
#endif

OPERATE_RET app_battery_init(void)
{
    sg_pwr = tdl_power_find(POWER_NAME);
    if (NULL == sg_pwr) {
        PR_ERR("power device not found");
        return OPRT_NOT_FOUND;
    }

#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    THREAD_CFG_T cfg = {.thrdname = "a100_power", .stackDepth = 6144, .priority = THREAD_PRIO_2};
    return tal_thread_create_and_start(&sg_power_thread, NULL, NULL, a100_power_task, NULL, &cfg);
#else
    OPERATE_RET rt = OPRT_OK;
    // Event-driven charge updates (replaces the old 1.5s polling timer).
    tdl_power_charger_on_event(sg_pwr, __charge_evt_cb, NULL);

    // Periodic battery-level refresh.
    TUYA_CALL_ERR_RETURN(tal_sw_timer_create(__battery_timer_cb, NULL, &sg_battery_timer_id));
    TUYA_CALL_ERR_RETURN(tal_sw_timer_start(sg_battery_timer_id, GET_BATTERY_TIME_MS, TAL_TIMER_CYCLE));
    tal_sw_timer_trigger(sg_battery_timer_id);
#endif

    return OPRT_OK;
}

void app_battery_get_status(uint8_t *percentage, bool *is_charging)
{
    if (NULL != percentage) {
        *percentage = sg_battery_percentage;
    }
    if (NULL != is_charging) {
        *is_charging = sg_is_charging;
    }
}
