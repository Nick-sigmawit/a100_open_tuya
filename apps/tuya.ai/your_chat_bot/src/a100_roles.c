#include "tuya_cloud_types.h"
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
#include <string.h>
#include "tal_api.h"
#include "cJSON.h"
#include "tuya_iot.h"
#include "tuya_iot_dp.h"
#include "ai_agent.h"
#include "ai_ui_locale.h"
#include "ai_audio_player.h"
#include "ai_ui_manage.h"
#include "a100_roles.h"
#include "a100_media.h"

enum { CURRENT = 103, FIRST = 106, LAST = 109, READ_VIEW = 1, SELECT = 2, REPORT_ACK, REPORT_ERROR };
enum { ID_MAX_BYTES = 128, SLOT_MAX_BYTES = 255 * 4 };
static const char *const slot_keys[] = {"a100_r1", "a100_r2", "a100_r3", "a100_r4"};
#define CURRENT_KEY "a100_current"

typedef struct {
    unsigned event;
    uint32_t ticket;
    a100_role_pick_t pick;
    char *value;
} role_message_t;

typedef struct {
    char id[ID_MAX_BYTES + 1];
    char name[97];
    uint8_t type;
} role_slot_t;

// Only the worker touches role state. The reset callback serializes KV deletion
// with writes, never with HTTP or UI delivery.
static role_slot_t slots[A100_ROLE_COUNT];
static char current[ID_MAX_BYTES + 1];
static bool pending_report, dirty_current;
static uint32_t revision;
static QUEUE_HANDLE inbox;
static THREAD_HANDLE worker;
static MUTEX_HANDLE kv_lock;
static unsigned resetting;
static unsigned selecting;

static bool valid_id(const char *id)
{
    if (!id || !*id || strlen(id) > ID_MAX_BYTES) return false;
    for (const unsigned char *p = (const unsigned char *)id; *p; ++p) {
        if (*p <= 0x20 || *p == 0x7f) return false;
    }
    return true;
}

static bool parse_slot(const char *raw, role_slot_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!*raw) return true; // only the explicit empty DP deletes a slot
    if (strlen(raw) > SLOT_MAX_BYTES || strstr(raw, "\\u0000")) return false;
    cJSON *obj = cJSON_ParseWithOpts(raw, NULL, true);
    if (!cJSON_IsObject(obj)) {
        cJSON_Delete(obj);
        return false;
    }
    cJSON *id = cJSON_GetObjectItemCaseSensitive(obj, "id");
    cJSON *name = cJSON_GetObjectItemCaseSensitive(obj, "nm");
    cJSON *type = cJSON_GetObjectItemCaseSensitive(obj, "tp");
    cJSON *avatar = cJSON_GetObjectItemCaseSensitive(obj, "av");
    cJSON *gif = cJSON_GetObjectItemCaseSensitive(obj, "gif");
    bool ok = cJSON_IsString(id) && valid_id(id->valuestring) &&
              (!name || cJSON_IsString(name)) && (!avatar || cJSON_IsString(avatar)) &&
              (!type || (cJSON_IsNumber(type) && type->valuedouble == type->valueint &&
                         type->valueint >= 0 && type->valueint <= 2)) &&
              (!gif || (cJSON_IsArray(gif) && cJSON_GetArraySize(gif) <= 5));
    cJSON *entry;
    cJSON_ArrayForEach(entry, gif) {
        if (!cJSON_IsString(entry)) ok = false;
    }
    if (ok) {
        strcpy(out->id, id->valuestring);
        out->type = type ? type->valueint : 0;
        if (name) {
            const char *text = name->valuestring;
            size_t n = strlen(text);
            if (n >= sizeof(out->name)) {
                n = sizeof(out->name) - 1;
                while (n && ((unsigned char)text[n] & 0xc0) == 0x80) --n;
            }
            memcpy(out->name, text, n);
        }
    }
    cJSON_Delete(obj);
    return ok;
}

static bool read_record(const char *key, char *buf, size_t size)
{
    uint8_t *raw = NULL;
    size_t n = 0;
    if (tal_kv_get(key, &raw, &n) != OPRT_OK || !raw) return false;
    bool ok = n > 0 && n <= size && raw[n - 1] == 0 && strlen((char *)raw) == n - 1;
    if (ok) memcpy(buf, raw, n);
    tal_kv_free(raw);
    return ok;
}

static bool write_record(const char *key, const char *value)
{
    tal_mutex_lock(kv_lock);
    bool ok = !__atomic_load_n(&resetting, __ATOMIC_ACQUIRE) &&
              tal_kv_set(key, (const uint8_t *)value, strlen(value) + 1) == OPRT_OK;
    tal_mutex_unlock(kv_lock);
    if (!ok) PR_WARN("A100 role KV write failed key=%s", key);
    return ok;
}

static int current_slot(void)
{
    if (*current) {
        for (int i = 0; i < A100_ROLE_COUNT; ++i) {
            if (!strcmp(slots[i].id, current)) return i;
        }
    }
    return A100_ROLE_NONE;
}

static void publish_view(uint8_t status)
{
    a100_role_view_t view = {.revision = revision, .current = current_slot(), .status = status};
    for (int i = 0; i < A100_ROLE_COUNT; ++i) {
        if (*slots[i].id) {
            view.occupied |= 1u << i;
            strcpy(view.names[i], slots[i].name);
        }
    }
    a100_media_current(view.current);
    ai_ui_disp_msg(AI_UI_DISP_A100_ROLES, (uint8_t *)&view, sizeof(view));
}

static void restore(void)
{
    char raw[SLOT_MAX_BYTES + 1];
    for (int i = 0; i < A100_ROLE_COUNT; ++i) {
        if (read_record(slot_keys[i], raw, sizeof(raw)) && parse_slot(raw, &slots[i]))
            a100_media_slot(i, raw);
        else
            a100_media_slot(i, "");
    }
    if (read_record(CURRENT_KEY, raw, sizeof(raw)) && (*raw == '0' || *raw == '1') && valid_id(raw + 1)) {
        strcpy(current, raw + 1);
        pending_report = raw[0] == '1';
    }
    PR_NOTICE("A100 roles restored current=%d pending=%d", current_slot(), pending_report);
}

// The first byte records an unacknowledged local selection. A panel selection
// never generates an echo, including after reboot or reconnect.
// Worker-owned. Only defer retries of the same value, never a new selection.
static uint32_t current_failed_ms, current_delay_ms;

static void persist_current(void)
{
    char record[sizeof(current) + 1];
    record[0] = pending_report ? '1' : '0';
    strcpy(record + 1, current);
    dirty_current = !write_record(CURRENT_KEY, record);
    if (!dirty_current) {
        current_delay_ms = 0;
    } else {
        current_failed_ms = (uint32_t)tal_system_get_millisecond();
        if (!current_delay_ms) current_delay_ms = 5000u;
        else current_delay_ms = current_delay_ms < 15000u ? current_delay_ms * 2u : 30000u;
    }
}

// MQTT callbacks run outside the role worker. Only the matching PUBACK may
// clear the persisted outbox. A late callback cannot confirm a newer role.
static uint32_t report_seq, in_flight, sent_at;

static void on_report(int rc, void *context)
{
    role_message_t msg = {
        .event = rc == OPRT_OK ? REPORT_ACK : REPORT_ERROR,
        .ticket = (uint32_t)(uintptr_t)context,
    };
    // If the queue is full the worker's deadline will cause a retry.
    tal_queue_post(inbox, &msg, 0);
}

static uint8_t role_status(void)
{
    if (dirty_current) return ROLE_SAVING;
    if (pending_report && current_slot() != A100_ROLE_NONE) return ROLE_SYNCING;
    return ROLE_READY;
}

static void sync_current(void)
{
    if (dirty_current) persist_current();
    if (role_status() != ROLE_SYNCING || !tuya_iot_is_connected()) return;
    uint32_t now = tal_system_get_millisecond();
    if (in_flight && now - sent_at < 7000u) return;

    cJSON *dp = cJSON_CreateObject();
    if (!dp || !cJSON_AddStringToObject(dp, "103", current)) {
        cJSON_Delete(dp);
        return;
    }
    char *json = cJSON_PrintUnformatted(dp);
    cJSON_Delete(dp);
    if (!json) return;

    if (++report_seq == 0) ++report_seq;
    in_flight = report_seq;
    sent_at = now;
    int rc = tuya_iot_dp_report_json_with_notify(tuya_iot_client_get(), json, NULL, on_report,
                                                 (void *)(uintptr_t)report_seq, 5000);
    cJSON_free(json);
    PR_NOTICE("A100 role DP103 send slot=%d seq=%u rc=%d", current_slot() + 1, report_seq, rc);
    if (rc != OPRT_OK) in_flight = 0;
}

static void finish_report(const role_message_t *msg)
{
    if (!in_flight || msg->ticket != in_flight || !pending_report) return;
    in_flight = 0;
    if (msg->event != REPORT_ACK) {
        PR_WARN("A100 role DP103 unconfirmed seq=%u", msg->ticket);
        publish_view(role_status());
        return;
    }
    pending_report = false;
    persist_current();
    PR_NOTICE("A100 role DP103 PUBACK seq=%u", msg->ticket);
    publish_view(dirty_current ? ROLE_SAVING : ROLE_SUCCESS);
}

static void apply_dp(unsigned dp, const char *value)
{
    if (dp == CURRENT) {
        if ((*value && !valid_id(value)) || !strcmp(current, value)) return;
        in_flight = 0;
        strcpy(current, value);
        pending_report = false;
        persist_current();
        PR_NOTICE("A100 role panel DP103 matched=%d", current_slot() != A100_ROLE_NONE);
    } else {
        unsigned i = dp - FIRST;
        role_slot_t slot;
        if (i >= A100_ROLE_COUNT || !parse_slot(value, &slot)) {
            PR_WARN("A100 invalid role DP%u ignored", dp);
            return;
        }
        char previous[SLOT_MAX_BYTES + 1];
        if (read_record(slot_keys[i], previous, sizeof(previous)) && !strcmp(previous, value)) return;
        // Preserve empty GIF positions and the exact resource versions.
        if (!write_record(slot_keys[i], value)) return;
        slots[i] = slot;
        a100_media_slot(i, value);
        PR_NOTICE("A100 role DP%u present=%d tp=%u", dp, !!*slot.id, slot.type);
    }
    ++revision;
    publish_view(role_status());
}

static void receive_message(role_message_t *msg)
{
    if (msg->event == READ_VIEW) {
        publish_view(role_status());
    } else if (msg->event == REPORT_ACK || msg->event == REPORT_ERROR) {
        finish_report(msg);
    } else if (msg->value) {
        apply_dp(msg->event, msg->value);
        tal_free(msg->value);
    }
}

static uint8_t select_role(a100_role_pick_t pick)
{
    if (pick.revision != revision || pick.slot >= A100_ROLE_COUNT || !*slots[pick.slot].id) return ROLE_FAILED;
    tuya_iot_client_t *client = tuya_iot_client_get();
    if (!client || !tuya_iot_activated(client) || !tuya_iot_is_connected()) return ROLE_OFFLINE;
    if (a100_volume_in_chat()) return ROLE_CHAT;
    if (!strcmp(current, slots[pick.slot].id)) return role_status();

    char target[sizeof(current)];
    strcpy(target, slots[pick.slot].id);
    publish_view(ROLE_SWITCHING);
    PR_NOTICE("A100 role switch slot=%u tp=%u", pick.slot + 1, slots[pick.slot].type);
    unsigned type = slots[pick.slot].type;
    int rc = a100_agent_bind_role(target, type, ai_ui_locale_is_english() ? "en" : "zh");
    if (__atomic_load_n(&resetting, __ATOMIC_ACQUIRE)) return ROLE_FAILED;
    // Process panel changes received during HTTP before committing the local choice.
    role_message_t msg;
    bool superseded = false;
    while (tal_queue_fetch(inbox, &msg, 0) == OPRT_OK) {
        if (msg.event == CURRENT && msg.value && (!*msg.value || valid_id(msg.value))) superseded = true;
        if (msg.event == READ_VIEW) continue;
        receive_message(&msg);
    }
    if (rc != OPRT_OK || superseded || type != slots[pick.slot].type || strcmp(target, slots[pick.slot].id)) {
        PR_WARN("A100 role switch not committed rc=%d superseded=%d", rc, superseded);
        return superseded && !strcmp(current, target) ? ROLE_READY : ROLE_FAILED;
    }
    in_flight = 0;
    strcpy(current, target);
    ++revision;
    pending_report = true;
    current_delay_ms = 0;
    dirty_current = true;
    sync_current();
    return role_status();
}

static void role_worker(void *arg)
{
    restore();
    a100_media_current(current_slot());
    uint32_t last_retry = tal_system_get_millisecond();
    for (;;) {
        role_message_t msg;
        if (tal_queue_fetch(inbox, &msg, 1000) == OPRT_OK) {
            if (__atomic_load_n(&resetting, __ATOMIC_ACQUIRE)) {
                if (msg.value) tal_free(msg.value);
                continue;
            }
            if (msg.event == SELECT) {
                uint8_t status = select_role(msg.pick);
                __atomic_store_n(&selecting, 0, __ATOMIC_RELEASE);
                publish_view(status);
            } else {
                receive_message(&msg);
            }
        }
        uint32_t now = tal_system_get_millisecond();
        bool due = dirty_current ? now - current_failed_ms >= current_delay_ms :
                                   pending_report && now - last_retry >= 5000u;
        if (due &&
            !__atomic_load_n(&resetting, __ATOMIC_ACQUIRE)) {
            last_retry = now;
            sync_current();
            publish_view(role_status());
        }
    }
}

void a100_roles_receive(unsigned dp, const char *value)
{
    if (!inbox || !value || (dp != CURRENT && (dp < FIRST || dp > LAST))) return;
    size_t n = strlen(value);
    if (n > (dp == CURRENT ? ID_MAX_BYTES : SLOT_MAX_BYTES)) {
        PR_WARN("A100 oversized role DP%u", dp);
        return;
    }
    role_message_t msg = {.event = dp, .value = tal_malloc(n + 1)};
    if (msg.value) {
        memcpy(msg.value, value, n + 1);
        if (tal_queue_post(inbox, &msg, 0) == OPRT_OK) return;
        tal_free(msg.value);
    }
    PR_WARN("A100 role DP%u queue full", dp);
}

void a100_roles_action(const uint8_t *data, uint32_t len)
{
    if (!inbox) return;
    role_message_t msg = {.event = READ_VIEW};
    if (data && len == sizeof(msg.pick)) {
        if (__atomic_exchange_n(&selecting, 1, __ATOMIC_ACQ_REL)) return;
        msg.event = SELECT;
        memcpy(&msg.pick, data, len);
    }
    if (tal_queue_post(inbox, &msg, 0) != OPRT_OK && msg.event == SELECT) {
        __atomic_store_n(&selecting, 0, __ATOMIC_RELEASE);
    }
}

void a100_roles_reset(void)
{
    // The SDK reset event can follow an explicit system reset.
    if (__atomic_exchange_n(&resetting, 1, __ATOMIC_ACQ_REL)) return;
    a100_media_reset();
    if (!kv_lock) return;
    tal_mutex_lock(kv_lock);
    for (int i = 0; i < A100_ROLE_COUNT; ++i) tal_kv_del(slot_keys[i]);
    tal_kv_del(CURRENT_KEY);
    tal_mutex_unlock(kv_lock);
}

OPERATE_RET a100_roles_init(void)
{
    OPERATE_RET rt = OPRT_OK;
    TUYA_CALL_ERR_RETURN(tal_mutex_create_init(&kv_lock));
    TUYA_CALL_ERR_RETURN(tal_queue_create_init(&inbox, sizeof(role_message_t), 16));
    a100_media_init();
    THREAD_CFG_T cfg = {.thrdname = "a100_roles", .stackDepth = 12288, .priority = THREAD_PRIO_2};
    return tal_thread_create_and_start(&worker, NULL, NULL, role_worker, NULL, &cfg);
}
#endif
