"""Host checks for the A100 reset action. No serial device or cloud access."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
APP = ROOT / "apps/tuya.ai/your_chat_bot/src"


class ResetTests(unittest.TestCase):
    def test_reset(self):
        keys = (APP / "a100_keys.c").read_text()
        album = (APP / "a100_album.c").read_text()
        roles = (APP / "a100_roles.c").read_text()
        media = (APP / "a100_media.c").read_text()
        events = (APP / "tuya_main.c").read_text()
        c = r"""
#include <stdbool.h>
#include <stdint.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>
#define OPRT_OK 0
#define PR_NOTICE(...) ((void)0)
#define PR_ERR(...) ((void)0)
#define PR_WARN(...) ((void)0)
#define tal_mutex_lock(m) assert((m)++==1)
#define tal_mutex_unlock(m) assert(--(m)==1)
#define tkl_faccess access
#define ALBUM_DIR "album"
#define CURRENT ALBUM_DIR "/home.bin"
#define STAGING ALBUM_DIR "/incoming.tmp"
#define A100_DISPLAY_KEY "display"
#define A100_SLEEP_KEY "sleep"
#define AI_UI_LOCALE_KEY "lang"
typedef struct {uint8_t brightness,animation,autoplay,seconds;} a100_display_prefs_t;
static int album_io=1,album_lock=1,removal,sink,batch_active,album_closed;
static struct {unsigned count[2],latest,removed,revision;} state;
static unsigned entries[]={2,4,5}, long_action;
static int blocked,failed,roles_deleted,reboot,wifi,activated=1,unbind,preferences,io_error;
typedef int tuya_iot_client_t;
typedef int OPERATE_RET;
#define tuya_iot_client_get() (&activated)
#define tuya_iot_activated(client) (*(client))
#define tal_system_sleep(ms) ((void)0)
#define tal_system_reset() (++reboot)
#define ai_audio_player_stop(...) ((void)0)
#define ai_audio_player_alert(...) ((void)0)
#define netmgr_conn_set(...) (++wifi)
#define ROOT "a100_roles"
#define TEMP ROOT "/incoming.tmp"
enum { A100_ROLE_COUNT=4, MEDIA_COUNT=6, ITEMS=24, CURRENT_KEY=4 };
static int slot_keys[]={0,1,2,3}, kv_lock=1, role_io=1, mounted=1;
static unsigned resetting;
#define a100_media_reset() ((void)0)
#define tal_kv_del(key) (roles_deleted |= 1<<(key))
void a100_roles_reset(void);
#define a100_ui_reset_failed() (++failed)
#define a100_media_prepare_shutdown() ((void)0)
#define a100_save_chat_defaults() (++preferences,0)
static int tal_kv_set(const char *k,const uint8_t *p,size_t n){
 if(!strcmp(k,"display"))assert(n==4 && !memcmp(p,(uint8_t[]){50,0,1,10},4));
 else if(!strcmp(k,"sleep"))assert(n==1 && *p==2);
 else assert(!strcmp(k,"lang") && n==1 && *p=='0');
 preferences++;return 0;
}
static bool a100_font_block_import(bool hold){
 if(hold&&blocked)return false;
 blocked=hold;return true;
}
static int tkl_fs_remove(const char *p){
 assert(!strncmp(p,"album/",6)||!strncmp(p,"a100_roles/",11));
 if(io_error==2 && !strcmp(p,"a100_roles/s3_5.bin"))return -1;
 if(io_error && !strcmp(p,"album/00000004.bin"))return -1;
 return remove(p);
}
void a100_clear_pairing(void);
bool a100_system_resetting(void);
static int tuya_iot_reset(int *client){
 unbind++;
"""
        c += events[events.index("        a100_roles_reset();"):].splitlines()[0]
        c += """
 wifi++;reboot++;return 0;
}
"""
        c += album[album.index("static void photo_path"):album.index("static unsigned base_index")]
        c += album[album.index("void a100_album_resume"):album.index("void a100_album_init")]
        c += roles[roles.index("void a100_roles_reset"):roles.index("OPERATE_RET a100_roles_init")]
        c += media[media.index("static void path_for"):media.index("static bool relevant")]
        c += media[media.index("bool a100_media_purge_roles"):media.index("static void download_worker")]
        c += keys[keys.index("bool a100_system_resetting"):keys.index("void a100_finish_shutdown")]
        c += """
static void make(const char *p){FILE *f=fopen(p,"wb");assert(f);fputs("keep",f);fclose(f);}
int main(void){
 mkdir("album",0700);mkdir("font",0700);mkdir("a100_roles",0700);
 make("font/cn.ttf");make("a100_roles/s0_0.bin");make("a100_roles/s3_5.bin");make(TEMP);
 make(CURRENT);make("album/00000004.bin");make("album/00000005.bin");make(STAGING);
 state.count[0]=2;state.count[1]=1;
 blocked=1;a100_system_reset();assert(failed==1&&!reboot&&!long_action);blocked=0;
 batch_active=1;a100_system_reset();assert(failed==2&&!reboot&&!blocked);batch_active=0;
 sink=1;a100_system_reset();assert(failed==3&&!reboot&&!blocked);sink=0;
 io_error=1;a100_system_reset();assert(failed==4&&!reboot&&!preferences&&!album_closed);io_error=0;
 a100_system_reset();assert(reboot==1&&wifi==1&&unbind==1&&roles_deleted==31&&preferences==4);
 assert(access(CURRENT,0)&&access(STAGING,0)&&access("album/00000004.bin",0)&&access("album/00000005.bin",0));
 assert(!access("font/cn.ttf",0)&&access("a100_roles/s0_0.bin",0)&&access("a100_roles/s3_5.bin",0)&&access(TEMP,0));
 resetting=roles_deleted=0;make("a100_roles/s3_5.bin");
 activated=blocked=long_action=album_closed=0;
 a100_system_reset();assert(reboot==2&&wifi==2&&unbind==1&&roles_deleted==31&&preferences==8);
 assert(access("a100_roles/s3_5.bin",0));
 resetting=roles_deleted=0;long_action=1;a100_clear_pairing();assert(roles_deleted==31);
 resetting=roles_deleted=blocked=long_action=album_closed=0;
 make("a100_roles/s3_5.bin");io_error=2;
 a100_system_reset();assert(failed==5&&reboot==3&&!blocked&&!long_action);
 io_error=0;a100_system_reset();assert(reboot==4&&access("a100_roles/s3_5.bin",0));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "reset"
            subprocess.run(["cc", "-std=c11", "-x", "c", "-", "-o", exe], input=c, text=True, check=True)
            subprocess.run([exe], cwd=tmp, check=True)

