"""Host checks for the JD9855 music counters and voice exit conditions."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2] / "src/components"


class MusicDiagnostics(unittest.TestCase):
    def check_c(self, code):
        with tempfile.TemporaryDirectory() as work:
            subprocess.run(["cc", "-std=c11", "-Wall", "-Werror", "-x", "c", "-", "-o", "test"],
                           cwd=work, input=code, text=True, check=True)
            subprocess.run(["./test"], cwd=work, check=True, timeout=3)

    def test_music_only(self):
        player = (ROOT / "media/audio_player/src/svc_ai_player.c").read_text()
        code = r'''
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
typedef int AI_PLAYER_T;
typedef int OPERATE_RET;
#define OPRT_OK 0
#define PR_NOTICE(...) printf(__VA_ARGS__)
static uint32_t now;
#define tal_system_get_millisecond() now
'''
        code += player[player.index("// BG only,"):player.index("// Player-thread only.")]
        code += r'''
int main(void) {
    int bg, fg;
    music.source=&bg;
    now=UINT32_MAX-500;
    music_output(768,0);
    now+=1000;
    music_output(900,-4);
    music_end(&fg,"eof");
    assert(music.source==&bg && music.writes==1 && music.pcm==768);
    assert(music.failures==1 && music.write_rc==-4 && now-music.last==1000);
    music_end(&bg,"stop_cmd");
    assert(!music.source && music.report==now);
    ++now;
    music_end(&bg,"destroy");
    assert(music.report!=now);
}
'''
        self.check_c(code)

    def test_disconnect_preserves_only_playing_background(self):
        mode = (ROOT / "ai/ai_mode/src/ai_mode_a100.c").read_text()
        audio = (ROOT / "ai/ai_audio/src/ai_audio_player.c").read_text()
        code = r'''
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <assert.h>
typedef int AI_MODE_STATE_E;
enum { EXIT_CHAT=2, AI_MODE_STATE_IDLE=0, CHAT_IDLE_MS=30000, AI_PLAYER_PLAYING=1 };
static bool ready, capturing, foreground;
static int shown, __s_music_player, notices;
static uint32_t since;
#define tuya_ai_player_get_state(x) (x)
#define tuya_ai_agent_is_ready() ready
#define ai_audio_player_is_playing() (foreground || a100_music_playing())
#define PR_NOTICE(...) (++notices)
'''
        start = audio.index("uint8_t a100_music_playing(void)")
        code += audio[start:audio.index("#endif", start)]
        code += mode[mode.index("static const char *exit_reason"):mode.index("static OPERATE_RET run(")]
        code += r'''
int main(void) {
    // Reproduce the 91 s disconnect, one second of reconnect, then natural end.
    __s_music_player=1; shown=5;
    assert(!exit_reason(0,5,91057));
    assert(!exit_reason(0,5,91999) && notices==1);
    ready=true;
    assert(!exit_reason(0,5,92000) && notices==2);
    __s_music_player=0;
    assert(!exit_reason(0,1,190000));
    shown=1; since=190000;
    assert(!exit_reason(0,1,219999));
    assert(!strcmp(exit_reason(0,1,220000),"idle_timeout"));
    ready=false; __s_music_player=1;
    assert(!exit_reason(0,5,230000));
    assert(!strcmp(exit_reason(EXIT_CHAT,5,230010),"request"));
    assert(!exit_reason(0,5,230020));
    __s_music_player=0;
    assert(!strcmp(exit_reason(0,5,230030),"ai_not_ready"));
    for (int bits=0; bits<128; ++bits) {
        int cmd=(bits&1)?EXIT_CHAT:0, s=!!(bits&2);
        shown=!!(bits&4); ready=bits&8; capturing=bits&16; foreground=bits&32;
        since=UINT32_MAX-100;
        uint32_t now=since+29999+(!!(bits&64));
        for (int bg=0; bg<3; ++bg) {
            __s_music_player=bg; // stopped, playing, paused
            bool expected=cmd==EXIT_CHAT || (s && bg!=1 &&
                (!ready || (s==shown && now-since>=CHAT_IDLE_MS && !capturing && !foreground)));
            assert((exit_reason(cmd,s,now)!=NULL)==expected);
        }
    }
}
'''
        self.check_c(code)


if __name__ == "__main__":
    unittest.main()
