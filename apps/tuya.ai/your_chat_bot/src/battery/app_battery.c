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
        if (previous >= 0 && pct != previous && candidate != pct &&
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
