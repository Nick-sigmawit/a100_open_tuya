#include "tuya_cloud_types.h"

#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
#include "a100_keys.h"
#include "a100_ui.h"
#include "ai_ui_locale.h"
#include "a100_font_import.h"
#include "app_dp.h"
#include "a100_roles.h"
#include "a100_media.h"
#include "tal_api.h"
#include "ai_chat_main.h"
#include "ai_user_event.h"
#include "ai_audio_input.h"
#include "ai_audio_player.h"
#include "tuya_ai_agent.h"
#include "tuya_iot.h"
#include "netmgr.h"
#include "board_com_api.h"
#include "tdl_button_manage.h"
#include "tdl_display_manage.h"
#include "tkl_gpio.h"
#include "tkl_wakeup.h"
#include "tkl_sleep.h"
#include "ai_ui_manage.h"

typedef struct {
    char *name;
    TUYA_GPIO_NUM_E pin;
    uint32_t long_ms;
    TDL_BUTTON_HANDLE handle;
    bool held;
} a100_key_t;

static a100_key_t power = {.name = BUTTON_NAME, .pin = BOARD_BUTTON_PIN, .long_ms = 2000};
static a100_key_t ai = {.name = BUTTON_NAME_2, .pin = BOARD_BUTTON2_PIN, .long_ms = 3000};

static void notify(const char *text)
{
    ai_ui_disp_msg(AI_UI_DISP_NOTIFICATION, (uint8_t *)text, strlen(text));
}

void a100_exit_chat(void)
{
    AI_MODE_STATE_E state = ai_mode_get_state();
    if (state == AI_MODE_STATE_IDLE || state == AI_MODE_STATE_INVALID || state == AI_MODE_STATE_INIT) {
        return;
    }
    ai_user_event_notify(AI_USER_EVT_EXIT, NULL);
    // Audio teardown runs on the mode task, never on the key timer.
}

static uint32_t shutdown_at;
static unsigned long_action;

bool a100_system_resetting(void)
{
    return __atomic_load_n(&long_action, __ATOMIC_ACQUIRE) == 2;
}

static bool restore_preferences(void)
{
    const a100_display_prefs_t display = {.brightness=50, .animation=0, .autoplay=1, .seconds=10};
    const uint8_t sleep_index = 2, chinese = '0';
    return tal_kv_set(A100_DISPLAY_KEY, (const uint8_t *)&display, sizeof(display)) == OPRT_OK &&
           tal_kv_set(A100_SLEEP_KEY, &sleep_index, 1) == OPRT_OK &&
           tal_kv_set(AI_UI_LOCALE_KEY, &chinese, 1) == OPRT_OK &&
           a100_save_chat_defaults() == OPRT_OK;
}

void a100_system_reset(void)
{
    unsigned expected = 0;
    if (!__atomic_compare_exchange_n(&long_action, &expected, 2, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        a100_ui_reset_failed();
        return;
    }
    if (tuya_iot_client_get() && a100_font_block_import(true)) {
        if (a100_album_clear()) {
            if (restore_preferences()) {
                a100_roles_reset();
                if (a100_media_purge_roles()) {
                    PR_NOTICE("A100 system reset: preferences restored, album and roles cleared, keeping fonts");
                    a100_clear_pairing();
                    return;
                }
                PR_ERR("A100 system reset: role file removal failed");
            } else {
                PR_ERR("A100 system reset: preference write failed");
            }
            a100_album_resume();
        }
        a100_font_block_import(false);
    }
    __atomic_store_n(&long_action, 0, __ATOMIC_RELEASE);
    a100_ui_reset_failed();
}

void a100_clear_pairing(void)
{
    // Run on the application action thread, outside the button scan callback.
    tal_system_sleep(100);
    ai_audio_player_stop(AI_AUDIO_PLAYER_ALL);
    ai_audio_player_alert(AI_AUDIO_ALERT_POWER_ON);
    tal_system_sleep(1000);
    tuya_iot_client_t *client = tuya_iot_client_get();
    if (!client) {
        if (a100_system_resetting()) {
            a100_album_resume();
            a100_font_block_import(false);
            a100_ui_reset_failed();
        }
        __atomic_store_n(&long_action, 0, __ATOMIC_RELEASE);
        PR_ERR("A100 client not ready");
        return;
    }
    if (!tuya_iot_activated(client)) {
        a100_roles_reset();
        // An inactive SDK client does not emit TUYA_EVENT_RESET_COMPLETE.
        netmgr_conn_set(NETCONN_WIFI, NETCONN_CMD_RESET, NULL);
        tal_system_reset();
        return;
    }
    // Keep Wi-Fi connected for the remote unbind. SDK schedules a local reset even offline.
    OPERATE_RET rt = tuya_iot_reset(client);
    if (rt != OPRT_OK) {
        PR_WARN("A100 remote unbind returned %d, local reset scheduled", rt);
    }
}

void a100_finish_shutdown(void)
{
    uint32_t elapsed = (uint32_t)tal_system_get_millisecond() - shutdown_at;
    if (elapsed < 1600) {
        tal_system_sleep(1600 - elapsed);
    }
    a100_flush_volume(true);
    TUYA_WAKEUP_SOURCE_BASE_CFG_T wake = {0};
    wake.source = TUYA_WAKEUP_SOURCE_GPIO;
    wake.wakeup_para.gpio_param.gpio_num = BOARD_BUTTON_PIN;
    wake.wakeup_para.gpio_param.level = TUYA_GPIO_WAKEUP_RISE;
    if (tkl_wakeup_source_set(&wake) != OPRT_OK) {
        PR_ERR("A100 wake setup failed, sleep cancelled");
        __atomic_store_n(&long_action, 0, __ATOMIC_RELEASE);
        notify("Wake setup failed");
        return;
    }

    a100_media_prepare_shutdown();
    PR_NOTICE("A100 deep sleep, wake GPIO46 rising");
    TDL_DISP_HANDLE_T display = tdl_disp_find_dev(DISPLAY_NAME);
    if (display) {
        tdl_disp_set_brightness(display, 0);
    }
    // T5AI stores wake parameters and resets into deep sleep.
    tkl_cpu_sleep_mode_set(1, TUYA_CPU_DEEP_SLEEP);
    if (display) {
        tdl_disp_set_brightness(display, DISPLAY_DEFAULT_BRIGHTNESS);
    }
    __atomic_store_n(&long_action, 0, __ATOMIC_RELEASE);
    notify("Wake setup failed");
    PR_ERR("A100 deep sleep returned");
}

// Runs on the action thread. Queued timeouts become stale on any new activity.
void a100_auto_sleep(uint32_t generation)
{
    if (!a100_idle_current(generation) || a100_volume_in_chat() || ai_audio_player_is_playing()) return;
    unsigned expected = 0;
    if (!__atomic_compare_exchange_n(&long_action, &expected, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return;
    if (!a100_idle_current(generation)) {
        __atomic_store_n(&long_action, 0, __ATOMIC_RELEASE);
        return;
    }
    PR_NOTICE("A100 auto sleep timeout");
    a100_exit_chat();
    shutdown_at = tal_system_get_millisecond();
    notify("Power off");
    a100_finish_shutdown();
}

static void on_key(char *name, TDL_BUTTON_TOUCH_EVENT_E event, void *arg)
{
    a100_key_t *key = strcmp(name, power.name) == 0 ? &power : &ai;
    PR_NOTICE("A100 GPIO%d event=%d arg=%u state=%d", key->pin, event, (unsigned)(uintptr_t)arg, ai_mode_get_state());

    a100_idle_activity();
    // Wait for release before arming rising-edge wake. Ignore all other keys during teardown.
    if (__atomic_load_n(&long_action, __ATOMIC_ACQUIRE)) {
        if (key == &power && key->held && event == TDL_BUTTON_PRESS_UP) {
            key->held = false;
            ai_ui_notify_action(AI_UI_ACT_A100_SLEEP, NULL, 0);
        }
        return;
    }
    // TDL timer scanning suppresses a held wake key until its first release.
    if (event == TDL_BUTTON_PRESS_DOWN) {
        key->held = false;
    } else if (event == TDL_BUTTON_LONG_PRESS_START) {
        if (key->held) {
            return;
        }
        key->held = true;
        __atomic_store_n(&long_action, 1, __ATOMIC_RELEASE);
        a100_exit_chat();
        if (key == &power) {
            notify("Power off");
            shutdown_at = tal_system_get_millisecond();
        } else {
            ai_ui_notify_action(AI_UI_ACT_A100_UNBIND, NULL, 0);
        }
    } else if (event == TDL_BUTTON_PRESS_SINGLE_CLICK && !key->held) {
        if (key == &power) {
            AI_MODE_STATE_E state = ai_mode_get_state();
            uint8_t leaving_chat = state >= AI_MODE_STATE_LISTEN && state <= AI_MODE_STATE_SPEAK;
            a100_exit_chat();
            ai_ui_disp_msg(AI_UI_DISP_NAV_BACK, &leaving_chat, 1);
        } else if (!tuya_iot_is_connected() || ai_mode_get_state() == AI_MODE_STATE_INVALID) {
            ai_ui_disp_msg(AI_UI_DISP_A100_OFFLINE, NULL, 0);
        } else if (ai_mode_get_state() != AI_MODE_STATE_LISTEN) {
            ai_mode_handle_key(TDL_BUTTON_PRESS_SINGLE_CLICK, NULL);
        }
    }
}

static OPERATE_RET open_key(a100_key_t *key)
{
    TDL_BUTTON_CFG_T cfg = {
        .long_start_valid_time = key->long_ms,
        .button_debounce_time = 50,
        .button_repeat_valid_count = 2,
        .button_repeat_valid_time = 200,
    };
    OPERATE_RET rt = tdl_button_create(key->name, &cfg, &key->handle);
    if (rt != OPRT_OK) {
        return rt;
    }
    TUYA_GPIO_LEVEL_E level = TUYA_GPIO_LEVEL_LOW;
    rt = tkl_gpio_read(key->pin, &level);
    if (rt != OPRT_OK) {
        return rt;
    }
    PR_NOTICE("A100 GPIO%d initial=%d active=1 long=%u", key->pin, level, key->long_ms);
    tdl_button_event_register(key->handle, TDL_BUTTON_PRESS_DOWN, on_key);
    tdl_button_event_register(key->handle, TDL_BUTTON_PRESS_UP, on_key);
    tdl_button_event_register(key->handle, TDL_BUTTON_LONG_PRESS_START, on_key);
    tdl_button_event_register(key->handle, TDL_BUTTON_PRESS_SINGLE_CLICK, on_key);
    tdl_button_event_register(key->handle, TDL_BUTTON_PRESS_DOUBLE_CLICK, on_key);
    tdl_button_event_register(key->handle, TDL_BUTTON_PRESS_REPEAT, on_key);
    return OPRT_OK;
}

OPERATE_RET a100_keys_init(void)
{
    OPERATE_RET rt = OPRT_OK;
    TUYA_CALL_ERR_RETURN(tdl_button_set_task_stack_size(6144));
    TUYA_CALL_ERR_RETURN(open_key(&power));
    return open_key(&ai);
}
#endif
