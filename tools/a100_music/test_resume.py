"""Exercise device-local PlayControl resume with no audio or network."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2] / "src/components"


class ResumeTests(unittest.TestCase):
    def test_resume_queue_and_history(self):
        player = (ROOT / "media/audio_player/src/svc_ai_player.c").read_text()
        chat = (ROOT / "ai/ai_main/src/ai_chat_main.c").read_text()
        code = r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <string.h>
#define BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855 1
#define PR_NOTICE(...) ((void)0)
#define PR_WARN(...) (++warnings)
typedef int AI_AUDIO_CODEC_E;
typedef int OPERATE_RET;
enum { OPRT_OK, AI_PLAYER_SRC_URL, AI_PLAYER_MODE_BACKGROUND, AI_PLAYER_STOPPED,
       AI_PLAYER_PLAYING, AI_PLAYER_PAUSED, AI_USER_EVT_PLAY_CTL_PLAY, AI_USER_EVT_PLAY_CTL_RESUME };
typedef struct { int state, mode; } AI_PLAYER_T;
typedef struct { struct { struct { int src; char *value; int codec; } cmd_start; } param; } AI_PLAYER_MSG_T;
static char a[]="first", b[]="second";
static int releases, starts, resumes, posted, warnings, fail;
static void Free(char *ptr) { assert(ptr==a || ptr==b); releases++; }
static int a100_queue_music_continue(void) { posted++; return fail; }
static void ai_audio_player_set_resume(int yes) { assert(yes); }
#define true 1
static void event(int type) {
    switch(type) {
'''
        code += chat[chat.index("        case AI_USER_EVT_PLAY_CTL_PLAY:"):chat.index("        case AI_USER_EVT_PLAY_CTL_PAUSE:")]
        code += "    }\n}\n"
        code += player[player.index("static char *last_music_url;"):player.index("// BG only,")]
        code += r'''
static int __cmd_player_resume(AI_PLAYER_T *p) {
    assert(p->state==AI_PLAYER_PAUSED);
    p->state=AI_PLAYER_PLAYING; resumes++; return 0;
}
static int __cmd_player_start(AI_PLAYER_T *p,AI_PLAYER_MSG_T *msg) {
    assert(msg->param.cmd_start.src==AI_PLAYER_SRC_URL);
    assert(msg->param.cmd_start.value==last_music_url && msg->param.cmd_start.codec==last_music_codec);
    if(fail) return -1;
    remember_music(msg); assert(!msg->param.cmd_start.value);
    p->state=AI_PLAYER_PLAYING; starts++; return 0;
}
'''
        start = player.index("static OPERATE_RET continue_music(")
        code += player[start:player.index("#endif", start)]
        code += r'''
int main(void) {
    event(AI_USER_EVT_PLAY_CTL_PLAY); assert(!posted);
    event(AI_USER_EVT_PLAY_CTL_RESUME); assert(posted==1);
    fail=1; event(AI_USER_EVT_PLAY_CTL_RESUME); assert(warnings==1); fail=0;
    AI_PLAYER_T p={AI_PLAYER_STOPPED,AI_PLAYER_MODE_BACKGROUND};
    continue_music(&p); assert(!starts);
    AI_PLAYER_MSG_T msg={0};
    msg.param.cmd_start.src=AI_PLAYER_SRC_URL;
    msg.param.cmd_start.value=a; msg.param.cmd_start.codec=7;
    remember_music(&msg); assert(!msg.param.cmd_start.value && last_music_url==a);
    continue_music(&p); continue_music(&p);
    assert(starts==1 && !resumes && !releases);
    p.state=AI_PLAYER_PAUSED;
    continue_music(&p); assert(resumes==1 && starts==1);
    p.state=AI_PLAYER_STOPPED;
    msg.param.cmd_start.value=b; msg.param.cmd_start.codec=8;
    remember_music(&msg); assert(releases==1 && last_music_url==b && last_music_codec==8);
    fail=1; assert(continue_music(&p)==-1 && last_music_url==b && releases==1);
    fail=0; continue_music(&p); assert(starts==2 && releases==1);
    msg.param.cmd_start.src=0;
    remember_music(&msg); assert(!last_music_url && releases==2);
}
'''
        with tempfile.TemporaryDirectory() as work:
            subprocess.run(["cc","-std=c11","-Wall","-Werror","-x","c","-","-o","test"],
                           cwd=work, input=code, text=True, check=True)
            subprocess.run(["./test"], cwd=work, check=True, timeout=3)
