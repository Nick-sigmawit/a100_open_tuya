/* JD9855 shares one microphone, KWS engine and conversation across both modes. */
#include "tuya_cloud_types.h"
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855 && ENABLE_COMP_AI_MODE_WAKEUP && ENABLE_COMP_AI_MODE_FREE
#include "tal_api.h"
#include "tuya_ai_agent.h"
#include "tkl_kws.h"
#include "ai_audio_player.h"
#include "ai_manage_mode.h"
#include "ai_mode_a100.h"
#include "ai_ui_manage.h"

#define CHAT_IDLE_MS 30000u

// The mode task owns hardware transitions. Callbacks can run on the recorder,
// player, MQTT and KWS threads, including synchronously from player_stop().
static AI_MODE_STATE_E phase = AI_MODE_STATE_IDLE;
static AI_MODE_STATE_E shown = AI_MODE_STATE_INVALID;
static uint32_t since;
static unsigned pending;
enum { NONE, ENTER, EXIT_CHAT };
static bool capturing, waiting;

static AI_MODE_STATE_E state(void)
{
    return __atomic_load_n(&phase, __ATOMIC_ACQUIRE);
}

static bool transition(AI_MODE_STATE_E from, AI_MODE_STATE_E to)
{
    return __atomic_compare_exchange_n(&phase, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

static bool free_mode(void)
{
    AI_CHAT_MODE_E mode;
    return ai_mode_get_curr_mode(&mode) == OPRT_OK && mode == AI_CHAT_MODE_FREE;
}

static void request_entry(void)
{
    unsigned empty = NONE;
    __atomic_compare_exchange_n(&pending, &empty, ENTER, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

static void wake_word(TKL_KWS_WAKEUP_WORD_E word)
{
    if (state() != AI_MODE_STATE_LISTEN && tuya_ai_agent_is_ready()) {
        PR_NOTICE("A100 wake word %d", word);
        request_entry();
    }
}

static OPERATE_RET key(TDL_BUTTON_TOUCH_EVENT_E event, void *arg)
{
    if (event == TDL_BUTTON_PRESS_SINGLE_CLICK && state() != AI_MODE_STATE_LISTEN) {
        request_entry();
    }
    return OPRT_OK;
}

static void request_exit(void)
{
    __atomic_store_n(&pending, EXIT_CHAT, __ATOMIC_RELEASE);
    __atomic_store_n(&phase, AI_MODE_STATE_IDLE, __ATOMIC_RELEASE);
}

bool a100_voice_sending(void)
{
    return state() == AI_MODE_STATE_LISTEN && __atomic_load_n(&capturing, __ATOMIC_ACQUIRE);
}

bool a100_voice_accept_reply(void)
{
    AI_MODE_STATE_E s = state();
    return s == AI_MODE_STATE_UPLOAD || s == AI_MODE_STATE_THINK || s == AI_MODE_STATE_SPEAK;
}

static OPERATE_RET on_event(AI_NOTIFY_EVENT_T *event)
{
    AI_MODE_STATE_E s = state();
    switch (event->type) {
    case AI_USER_EVT_EXIT:
        request_exit();
        break;
    case AI_USER_EVT_ASR_EMPTY:
    case AI_USER_EVT_ASR_ERROR:
        if (s == AI_MODE_STATE_UPLOAD || s == AI_MODE_STATE_THINK) {
            transition(s, AI_MODE_STATE_LISTEN);
        }
        break;
    case AI_USER_EVT_ASR_OK:
        transition(AI_MODE_STATE_UPLOAD, AI_MODE_STATE_THINK);
        break;
    case AI_USER_EVT_TTS_PRE:
        if (s == AI_MODE_STATE_UPLOAD || s == AI_MODE_STATE_THINK) {
            transition(s, AI_MODE_STATE_SPEAK);
        }
        break;
    case AI_USER_EVT_PLAY_END:
    case AI_USER_EVT_PLAY_CTL_END:
        transition(AI_MODE_STATE_SPEAK, AI_MODE_STATE_LISTEN);
        break;
    default:
        break;
    }
    return OPRT_OK;
}

static OPERATE_RET vad(AI_AUDIO_VAD_STATE_E flag)
{
    AI_MODE_STATE_E s = state();
    if (flag == AI_AUDIO_VAD_START) {
        if (__atomic_load_n(&waiting, __ATOMIC_ACQUIRE) || s == AI_MODE_STATE_IDLE || !tuya_ai_agent_is_ready() ||
            __atomic_load_n(&capturing, __ATOMIC_ACQUIRE) ||
            (s != AI_MODE_STATE_LISTEN && !free_mode()) ||
            !transition(s, AI_MODE_STATE_LISTEN)) {
            return OPRT_OK;
        }
        if (s != AI_MODE_STATE_LISTEN) {
            // Keep the VAD pre-roll for the interrupting utterance.
            ai_audio_player_stop(AI_AUDIO_PLAYER_ALL);
        }
        if (state() == AI_MODE_STATE_LISTEN) {
            tuya_ai_agent_set_scode(AI_AGENT_SCODE_DEFAULT);
            tuya_ai_input_start(s != AI_MODE_STATE_LISTEN);
            __atomic_store_n(&capturing, true, __ATOMIC_RELEASE);
        }
    } else if (__atomic_exchange_n(&capturing, false, __ATOMIC_ACQ_REL)) {
        transition(AI_MODE_STATE_LISTEN, AI_MODE_STATE_UPLOAD);
        tuya_ai_input_stop();
    }
    return OPRT_OK;
}

static void stop_turn(void)
{
    ai_audio_input_wakeup_set(false);
    if (__atomic_exchange_n(&capturing, false, __ATOMIC_ACQ_REL)) {
        tuya_ai_input_stop();
    }
    tuya_ai_output_stop(true);
    ai_audio_player_stop(AI_AUDIO_PLAYER_ALL);
    tuya_ai_agent_event(AI_EVENT_CHAT_BREAK, 0);
    ai_audio_input_reset();
}

// A background URL has its own transport. Do not tear it down during
// agent reconnect. The player still owns EOF, read errors and stop events.
static const char *exit_reason(unsigned cmd, AI_MODE_STATE_E s, uint32_t now)
{
    static bool keeping_music;
    if (cmd == EXIT_CHAT || s == AI_MODE_STATE_IDLE) {
        keeping_music = false;
        return cmd == EXIT_CHAT ? "request" : NULL;
    }
    if (!tuya_ai_agent_is_ready()) {
        if (!a100_music_playing()) {
            keeping_music = false;
            return "ai_not_ready";
        }
        if (!keeping_music) PR_NOTICE("A100 music keep BG during AI reconnect");
        keeping_music = true;
        return NULL;
    }
    if (keeping_music) {
        PR_NOTICE("A100 music AI ready again");
        keeping_music = false;
    }
    if (s == shown && (uint32_t)(now - since) >= CHAT_IDLE_MS &&
        !__atomic_load_n(&capturing, __ATOMIC_ACQUIRE) && !ai_audio_player_is_playing())
        return "idle_timeout";
    return NULL;
}

static OPERATE_RET run(void *args)
{
    unsigned cmd = __atomic_exchange_n(&pending, NONE, __ATOMIC_ACQ_REL);
    uint32_t now = tal_system_get_millisecond();
    AI_MODE_STATE_E s = state();
    // MQTT may be online before the speech connection is ready. Never
    // advertise listening or upload a partial utterance during setup.
    if (cmd == ENTER) {
        a100_volume_chat_set(true);
        if (!tuya_ai_agent_is_ready()) {
            __atomic_store_n(&waiting, true, __ATOMIC_RELEASE);
            since = now;
            __atomic_store_n(&phase, AI_MODE_STATE_LISTEN, __ATOMIC_RELEASE);
            shown = AI_MODE_STATE_LISTEN;
            uint8_t display = 4;
            ai_ui_disp_msg(AI_UI_DISP_CHAT_STATE, &display, sizeof(display));
            PR_NOTICE("A100 voice awaiting AI service");
            return OPRT_OK;
        }
    }
    if (__atomic_load_n(&waiting, __ATOMIC_ACQUIRE)) {
        if (cmd == EXIT_CHAT || s == AI_MODE_STATE_IDLE) {
            cmd = EXIT_CHAT;
        } else if (tuya_ai_agent_is_ready()) {
            PR_NOTICE("A100 voice ready after %u ms", (unsigned)(now - since));
            cmd = ENTER;
        } else if ((uint32_t)(now - since) >= CHAT_IDLE_MS) {
            PR_NOTICE("A100 voice service timeout");
            cmd = EXIT_CHAT;
        } else {
            return OPRT_OK;
        }
        __atomic_store_n(&phase, AI_MODE_STATE_IDLE, __ATOMIC_RELEASE);
        __atomic_store_n(&waiting, false, __ATOMIC_RELEASE);
    }
    if (cmd == ENTER) {
        __atomic_store_n(&phase, AI_MODE_STATE_IDLE, __ATOMIC_RELEASE);
        stop_turn();
        if (__atomic_load_n(&pending, __ATOMIC_ACQUIRE) != EXIT_CHAT) {
            transition(AI_MODE_STATE_IDLE, AI_MODE_STATE_LISTEN);
        }
        shown = AI_MODE_STATE_INVALID;
    } else {
        const char *reason = exit_reason(cmd, s, now);
        if (reason) {
            PR_NOTICE("A100 voice exit reason=%s state=%d stateMs=%u", reason, s, (unsigned)(now - since));
            __atomic_store_n(&phase, AI_MODE_STATE_IDLE, __ATOMIC_RELEASE);
            stop_turn();
            a100_volume_chat_set(false);
        }
    }
    s = state();
    if (s == AI_MODE_STATE_IDLE) {
        a100_volume_sound_poll();
    }
    if (s != shown) {
        since = now;
        bool interruptible = free_mode();
        bool listen = s == AI_MODE_STATE_LISTEN || (s != AI_MODE_STATE_IDLE && interruptible);
        if (listen && !interruptible && shown != AI_MODE_STATE_INVALID) {
            ai_audio_input_reset();
        }
        ai_audio_input_wakeup_set(listen);
        shown = s;
        PR_NOTICE("A100 voice mode=%d state=%d", interruptible, s);
        ai_user_event_notify(AI_USER_EVT_MODE_STATE_UPDATE, (void *)(uintptr_t)s);
    }
    return OPRT_OK;
}

OPERATE_RET a100_voice_register(void)
{
    AI_MODE_HANDLE_T handle = {
        .name = "Wake word", .task = run, .get_state = state, .handle_event = on_event,
        .handle_key = key, .vad_change = vad,
    };
    OPERATE_RET rt = ai_mode_register(AI_CHAT_MODE_WAKEUP, &handle);
    if (rt != OPRT_OK) {
        return rt;
    }
    handle.name = "Free talk";
    return ai_mode_register(AI_CHAT_MODE_FREE, &handle);
}

OPERATE_RET a100_voice_enable_kws(void)
{
    OPERATE_RET rt = tkl_kws_init();
    if (rt == OPRT_OK) {
        rt = tkl_kws_reg_wakeup_cb(wake_word);
    }
    return rt == OPRT_OK ? tkl_kws_enable() : rt;
}
#endif
