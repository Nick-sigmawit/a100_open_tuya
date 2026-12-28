#include "tal_api.h"
#include "app_dp.h"
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
#include "a100_keys.h"
#include "a100_roles.h"
#endif
#include "ai_chat_main.h"
#include "mqtt_service.h"
#if ENABLE_COMP_AI_DISPLAY
#include "ai_ui_manage.h"
#include "lang_config.h"
#endif
#if ENABLE_COMP_AI_MCP && ENABLE_COMP_AI_AUDIO
#include "ai_mcp.h"
#endif

enum { DP_EXIT_CHAT = 102, DP_BATTERY = 110, DP_VOLUME = 111, DP_CHARGE = 112 };
typedef enum { FROM_DEVICE, FROM_PANEL, FROM_CONNECT, FROM_QUERY } dp_source_t;

static MUTEX_HANDLE s_lock;
static int s_percent = -1;
static int s_charge = -1;
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
static uint32_t s_last_volume_ms;
static uint32_t volume_delay_ms = 2000u;
static unsigned s_volume_dirty;
#else
static bool s_save_pending;
#endif
static bool s_report_pending;

static bool valid_percent(int value)
{
    return value >= 0 && value <= 100;
}

/* Serialized with writes so a query cannot publish an older snapshot after a change. */
static void report_locked(dp_source_t source, bool volume, bool battery, bool charge)
{
    dp_obj_t dps[3] = {0};
    unsigned count = 0;
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    if (source == FROM_DEVICE && !tuya_iot_is_connected()) {
        // The connect callback publishes the full cached snapshot.
        return;
    }
#endif
    bool sync = source == FROM_CONNECT || source == FROM_QUERY || s_report_pending;
    if (volume || s_report_pending) {
        int actual = ai_chat_get_volume();
        if (valid_percent(actual)) {
            dps[count++] = (dp_obj_t){.id = DP_VOLUME, .type = PROP_VALUE, .value.dp_value = actual};
        }
    }
    if ((battery || s_report_pending) && s_percent >= 0) {
        dps[count++] = (dp_obj_t){.id = DP_BATTERY, .type = PROP_VALUE, .value.dp_value = s_percent};
    }
    if ((charge || s_report_pending) && s_charge >= 0) {
        dps[count++] = (dp_obj_t){.id = DP_CHARGE, .type = PROP_ENUM, .value.dp_enum = s_charge};
    }
    if (!count) {
        return;
    }

    int rc = tuya_iot_dp_obj_report(tuya_iot_client_get(), NULL, dps, count, sync ? DP_REPT_NO_FILTER_FLAG : 0);
    s_report_pending = rc != OPRT_OK;
    if (s_report_pending) {
        PR_WARN("DP report failed %d, source %d", rc, source);
    }
}

static OPERATE_RET set_volume(int volume, dp_source_t source, bool feedback)
{
    if (!valid_percent(volume)) {
        return OPRT_INVALID_PARM;
    }

    tal_mutex_lock(s_lock);
    int previous = ai_chat_get_volume();
    OPERATE_RET rc = OPRT_OK;
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    if (previous != volume) {
        rc = ai_audio_player_set_vol(volume);
        int actual = ai_chat_get_volume();
        if (valid_percent(actual) && actual != previous) {
            s_last_volume_ms = (uint32_t)tal_system_get_millisecond();
            __atomic_store_n(&s_volume_dirty, 1, __ATOMIC_RELEASE);
        }
#else
    if (previous != volume || s_save_pending) {
        rc = ai_chat_set_volume(volume);
        int actual = ai_chat_get_volume();
        s_save_pending = rc != OPRT_OK && actual == volume;
#endif
        if (actual != volume) {
            rc = OPRT_COM_ERROR;
        }
        if (rc != OPRT_OK) {
            PR_WARN("DP111 requested %d actual %d error %d", volume, actual, rc);
        }
        if (valid_percent(actual) && actual != previous) {
            PR_NOTICE("DP111 %s volume %d", source == FROM_PANEL ? "panel" : "device", actual);
#if ENABLE_COMP_AI_DISPLAY
            uint8_t value = actual;
            ai_ui_disp_msg(AI_UI_DISP_VOLUME_VALUE, &value, 1);
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
            if (feedback && !a100_volume_in_chat()) {
                a100_volume_changed();
            }
#else
            char text[32];
            snprintf(text, sizeof(text), "%s%d", VOLUME, actual);
            ai_ui_disp_msg(AI_UI_DISP_NOTIFICATION, (uint8_t *)text, strlen(text));
#endif
#endif
            report_locked(source, true, false, false);
        }
    } else if (s_report_pending) {
        report_locked(source, true, false, false);
    }
    tal_mutex_unlock(s_lock);
    return rc;
}

OPERATE_RET app_dp_set_volume(int volume)
{
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    return set_volume(volume, FROM_DEVICE, !a100_volume_in_chat());
#else
    return set_volume(volume, FROM_DEVICE, true);
#endif
}

#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
// LAN/MQTT own the receive buffer. Copy only the scalar here, never call the
// mixer, KV or report stack recursively from the network dispatch callback.
// Preserve the receive-time decision if the worker runs after chat exit.
enum { PANEL_SILENT = 0x100u };
static unsigned panel_volume;
static THREAD_HANDLE panel_thread;

// Save the final volume after a quiet period. Bound retries during a persistent storage fault.
void a100_flush_volume(bool force)
{
    if (!__atomic_load_n(&s_volume_dirty, __ATOMIC_ACQUIRE) || (!force && a100_volume_in_chat())) {
        return;
    }
    tal_mutex_lock(s_lock);
    if (a100_system_resetting()) {
        tal_mutex_unlock(s_lock);
        return;
    }
    uint32_t now = (uint32_t)tal_system_get_millisecond();
    if (__atomic_load_n(&s_volume_dirty, __ATOMIC_RELAXED) && (force || now - s_last_volume_ms >= volume_delay_ms)) {
        if (a100_save_current_volume() == OPRT_OK) {
            volume_delay_ms = 2000u;
            __atomic_store_n(&s_volume_dirty, 0, __ATOMIC_RELEASE);
        } else {
            volume_delay_ms = volume_delay_ms < 15000u ? volume_delay_ms * 2u : 30000u;
            s_last_volume_ms = (uint32_t)tal_system_get_millisecond();
            PR_WARN("A100 volume save failed, retry ms=%u", volume_delay_ms);
        }
    }
    tal_mutex_unlock(s_lock);
}

static void panel_worker(void *arg)
{
    for (;;) {
        tal_system_sleep(40);
        unsigned request = __atomic_exchange_n(&panel_volume, 0, __ATOMIC_ACQ_REL);
        if (request) {
            set_volume((int)(request & 0xffu) - 1, FROM_PANEL, !(request & PANEL_SILENT));
        }
        a100_flush_volume(false);
    }
}
#endif

void app_dp_receive(const dp_obj_recv_t *msg)
{
    if (!msg || (msg->devid && msg->devid[0] && strcmp(msg->devid, tuya_iot_client_get()->activate.devid))) {
        return;
    }
    for (unsigned i = 0; i < msg->dpscnt; ++i) {
        const dp_obj_t *dp = &msg->dps[i];
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
        if (dp->type == PROP_STR && (dp->id == 103 || (dp->id >= 106 && dp->id <= 109))) {
            a100_roles_receive(dp->id, dp->value.dp_str);
            continue;
        }
        if (dp->id == DP_EXIT_CHAT && dp->type == PROP_BOOL && dp->value.dp_bool) {
            a100_exit_chat();
        }
#endif
        if (dp->id != DP_VOLUME) {
            continue;
        }
        if (dp->type != PROP_VALUE || !valid_percent(dp->value.dp_value)) {
            PR_WARN("Rejected invalid DP111");
            continue;
        }
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
        // Zero is a valid volume. Reserve zero in the mailbox for "no request".
        unsigned request = (unsigned)dp->value.dp_value + 1;
        if (a100_volume_in_chat()) {
            request |= PANEL_SILENT;
        }
        __atomic_store_n(&panel_volume, request, __ATOMIC_RELEASE);
#else
        set_volume(dp->value.dp_value, FROM_PANEL, true);
#endif
    }
}

void app_dp_refresh_power_ui(void)
{
#if ENABLE_COMP_AI_DISPLAY && BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    if (!s_lock) {
        return;
    }
    tal_mutex_lock(s_lock);
    // Negative (not sampled yet) maps to 0xff for each field independently.
    uint8_t state[] = {(uint8_t)s_percent, (uint8_t)s_charge};
    tal_mutex_unlock(s_lock);
    ai_ui_disp_msg(AI_UI_DISP_POWER_VALUE, state, sizeof(state));
#endif
}

void app_dp_power_update(int percent, int charge)
{
    tal_mutex_lock(s_lock);
    bool battery_changed = valid_percent(percent) && s_percent != percent;
    bool charge_changed = charge >= 0 && charge <= 2 && s_charge != charge;
    if (battery_changed) {
        s_percent = percent;
    }
    if (charge_changed) {
        s_charge = charge;
    }
    if (battery_changed || charge_changed) {
        PR_NOTICE("A100 DP110=%d DP112=%d", s_percent, s_charge);
    }
    if (battery_changed || charge_changed || s_report_pending) {
        report_locked(FROM_DEVICE, false, battery_changed, charge_changed);
    }
    tal_mutex_unlock(s_lock);
    if (battery_changed || charge_changed) {
        app_dp_refresh_power_ui();
    }
}

static void on_query(tuya_protocol_event_t *event)
{
    cJSON *ids = cJSON_GetObjectItem(event->data, "dpId");
    bool all = !ids || (cJSON_IsArray(ids) && !cJSON_GetArraySize(ids));
    bool volume = all, battery = all, charge = all;
    cJSON *item;
    cJSON_ArrayForEach(item, ids) {
        if (!cJSON_IsNumber(item)) {
            continue;
        }
        volume |= item->valueint == DP_VOLUME;
        battery |= item->valueint == DP_BATTERY;
        charge |= item->valueint == DP_CHARGE;
    }
    tal_mutex_lock(s_lock);
    report_locked(FROM_QUERY, volume, battery, charge);
    tal_mutex_unlock(s_lock);
}

void app_dp_connected(tuya_iot_client_t *client)
{
    /* MQTT keeps handlers across reconnects and rejects identical registrations. */
    int rc = tuya_mqtt_protocol_register(&client->mqctx, PRO_MQ_QUERY_DP, on_query, NULL);
    if (rc != OPRT_OK && rc != OPRT_COM_ERROR) {
        PR_WARN("DP query registration failed %d", rc);
    }
    tal_mutex_lock(s_lock);
    report_locked(FROM_CONNECT, true, true, true);
    tal_mutex_unlock(s_lock);
}

OPERATE_RET app_dp_init(void)
{
    OPERATE_RET rc = tal_mutex_create_init(&s_lock);
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
    if (rc == OPRT_OK) {
        THREAD_CFG_T cfg = {.thrdname = "a100_panel", .stackDepth = 6144, .priority = THREAD_PRIO_2};
        rc = tal_thread_create_and_start(&panel_thread, NULL, NULL, panel_worker, NULL, &cfg);
    }
#endif
#if ENABLE_COMP_AI_MCP && ENABLE_COMP_AI_AUDIO
    if (rc == OPRT_OK) {
        ai_mcp_register_volume_setter(app_dp_set_volume);
    }
#endif
    return rc;
}
