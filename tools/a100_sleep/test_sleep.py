"""Host regression for the A100 automatic sleep timer and shutdown handoff."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class SleepTests(unittest.TestCase):
    def test_timeout_and_power_handoff(self):
        ui = (ROOT / "src/components/ai/ai_ui/src/guided_wechat/a100_ui.c").read_text()
        keys = (ROOT / "apps/tuya.ai/your_chat_bot/src/a100_keys.c").read_text()
        uart = (ROOT / "apps/tuya.ai/your_chat_bot/src/a100_font_uart.c").read_text()
        source = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
typedef void lv_obj_t;
enum { POWER=1, ROLE, ROLE_SWITCHING, AI_UI_ACT_A100_SLEEP, OPRT_OK=0 };
static unsigned current_page, deleting_id, pending_language, actions;
static uint32_t now, touch, generation, shutdown_at;
static struct {int chat;} ui;
static struct {int layer;} protection;
static struct {int status;} roles;
static unsigned long_action, shutdowns, notices;
static bool playing, chatting;
static int saved;
static int tal_kv_get(const char *k, uint8_t **p,size_t *n) {
    if (saved<0) return -1;
    *p=malloc(1); **p=saved; *n=1; return 0;
}
#define tal_kv_free free
#define lv_tick_get() now
#define lv_tick_elaps(at) (now-(at))
#define lv_display_get_inactive_time(d) (now-touch)
#define page() current_page
#define a100_volume_in_chat() chatting
#define ai_audio_player_is_playing() playing
#define tal_system_get_millisecond() now
#define PR_NOTICE(...) ((void)0)
#define a100_exit_chat() ((void)0)
#define a100_finish_shutdown() do { assert(font_access==FONT_BLOCKED); ++shutdowns; } while(0)
static bool active, locked;
static char reboot_token[9];
#define a100_font_import_active() active
#define tal_mutex_unlock(m) do { assert(locked); locked=false; } while(0)
static void notify(const char *s) { assert(!strcmp(s,"Power off")); notices++; }
static void ai_ui_notify_action(int id,uint8_t *p,unsigned n) {
    assert(id==AI_UI_ACT_A100_SLEEP && n==sizeof(generation));
    memcpy(&generation,p,n); actions++;
}
'''
        source += next(line for line in (ROOT / "src/components/ai/ai_ui/src/guided_wechat/a100_ui.h").read_text().splitlines(True)
                       if line.startswith("#define A100_SLEEP_KEY"))
        source += ui[ui.index("static const uint16_t sleep_minutes"):ui.index("static void option_click")]
        source += uart[uart.index("enum { FONT_IDLE"):uart.index("bool a100_storage_is_ready")]
        source += uart[uart.index("static void font_leave"):uart.index("static const char *font_command")]
        source += ui[ui.index("static void poll_sleep"):ui.index("static void tick(lv_timer_t *timer)\n{")]
        source += keys[keys.index("void a100_auto_sleep"):keys.index("void a100_start_chat")]
        source += r'''
int main(void) {
    saved=-1; load_sleep(); assert(sleep_index==2);
    saved=255; load_sleep(); assert(sleep_index==2);
    for (saved=0;saved<10;saved++) {
        now=touch=UINT32_MAX-120000;
        load_sleep(); assert(sleep_index==saved);
        uint32_t ms=(unsigned[]){0,5,10,30,60,120,180,360,720,1440}[saved]*60000u;
        now+=ms?ms-1:86400001u; poll_sleep(); assert(!actions);
        if(!ms) continue;
        now++; poll_sleep(); assert(actions==1); actions=0;
        a100_idle_activity(); a100_auto_sleep(generation); assert(!shutdowns);
        poll_sleep(); now+=ms-1; touch=now; now+=2; poll_sleep(); assert(!actions);
        ui.chat=1; now+=ms; poll_sleep(); assert(!actions);
        ui.chat=0; now+=ms; poll_sleep(); assert(actions==1); actions=0;
        playing=true; a100_auto_sleep(generation); playing=false;
        chatting=true; a100_auto_sleep(generation); chatting=false;
        long_action=1; a100_auto_sleep(generation); long_action=0;
        assert(!shutdowns && !notices);
    }
    // Already queued timeout must not enter shutdown when import won the race.
    font_access=FONT_WORKING;
    a100_auto_sleep(generation);
    assert(!long_action && !notices && !shutdowns && a100_font_busy());
    saved=1; load_sleep(); touch=now;
    active=locked=true; font_leave();
    now+=300001; poll_sleep(); assert(!actions && a100_font_busy());
    // A pending reboot also keeps sleep blocked after the last file.
    active=false; reboot_token[0]='a'; locked=true; font_leave();
    now+=300001; poll_sleep(); assert(!actions && a100_font_busy());
    // Simulate release after cancellation or worker expiry without another packet.
    reboot_token[0]=0; locked=true; font_leave();
    assert(!a100_font_busy() && !a100_idle_current(generation));
    a100_auto_sleep(generation); assert(!shutdowns);
    poll_sleep(); now+=299999; poll_sleep(); assert(!actions);
    now++; poll_sleep(); assert(actions==1);
    assert(a100_font_block_import(true));
    a100_auto_sleep(generation); assert(!shutdowns && !long_action && font_access==FONT_BLOCKED);
    assert(a100_font_block_import(false));
    a100_auto_sleep(generation); assert(font_access==FONT_IDLE);
    a100_auto_sleep(generation);
    assert(shutdowns==1 && notices==1 && shutdown_at==now);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "sleep"
            subprocess.run(["cc", "-std=c11", "-x", "c", "-", "-o", exe],
                           input=source, text=True, check=True)
            subprocess.run([exe], check=True)

