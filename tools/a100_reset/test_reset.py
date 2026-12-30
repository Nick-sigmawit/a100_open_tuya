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
static int authorized=1,idle=1,paused;
#define a100_check_auth_kv(stage) ((void)0)
#define a100_identity_ready() authorized
#define a100_power_pause() (paused=idle)
#define a100_power_resume() (paused=0)
static int blocked,failed,roles_deleted,reboot,wifi,activated=1,unbind,preferences,io_error;
typedef int tuya_iot_client_t;
typedef int OPERATE_RET;
static int no_client,local_remove;
#define tuya_iot_client_get() (no_client ? NULL : &activated)
#define tuya_iot_activated(client) (*(client))
#define tal_system_sleep(ms) ((void)0)
static int prepared;
#define a100_media_prepare_restart(source) (++prepared)
#define tal_system_reset() do {assert(prepared==reboot+1); ++reboot;} while(0)
#define ai_audio_player_stop(...) ((void)0)
#define ai_audio_player_alert(...) ((void)0)
#define netmgr_conn_set(...) (++wifi)
#define ROOT "a100_roles"
#define TEMP ROOT "/incoming.tmp"
enum { A100_ROLE_COUNT=4, MEDIA_COUNT=6, ITEMS=24, CURRENT_KEY=4 };
static int slot_keys[]={0,1,2,3}, kv_lock=1, role_io=1, mounted=1;
static unsigned resetting;
static int rechecks;
#define a100_media_recheck_on_pair() (++rechecks)
#define a100_media_reset() ((void)0)
static int delete_station(const char *key){assert(!strcmp(key,"netinfo"));wifi++;return 0;}
static int delete_role(int key){roles_deleted |= 1<<key;return 0;}
#define tal_kv_del(key) _Generic((key),char*:delete_station,default:delete_role)(key)
void a100_roles_reset(void);
#define a100_ui_reset_failed() (++failed)
#define a100_media_prepare_shutdown(source) ((void)0)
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
static void a100_ble_rebind_begin(bool active){(void)active;}
static int provisioning;
static void a100_wifi_rebind_if_idle(void){if(!provisioning)netmgr_conn_set(NETCONN_WIFI,NETCONN_CMD_RESET,NULL);}
static void a100_ble_rebind_finish(void){}
void a100_clear_pairing(void);
bool a100_system_resetting(void);
bool a100_pairing_only(void);
void a100_pairing_finish(void);
static int reset_events(int *client){
"""
        c += events[events.index("        if (a100_system_resetting()) a100_roles_reset();"):].splitlines()[0]
        c += """
 do {
"""
        start = events.index('        a100_check_auth_kv("sdk-complete");')
        c += events[start:events.index("#endif",start)]
        c += """
 tal_system_reset();
 } while (0);
 return 0;
}
"""
        c += """
static int tuya_iot_reset(int *client){assert(authorized);unbind++;return reset_events(client);}
static int tuya_iot_activated_data_remove(int *client){
 assert(!authorized&&*client);local_remove++;*client=0;return reset_events(client);
}
"""
        c += album[album.index("static void photo_path"):album.index("static unsigned base_index")]
        c += album[album.index("void a100_album_resume"):album.index("void a100_album_init")]
        c += roles[roles.index("void a100_roles_reset"):roles.index("OPERATE_RET a100_roles_init")]
        c += media[media.index("static void path_for"):media.index("static int display_asset")]
        c += media[media.index("bool a100_media_purge_roles"):media.index("static bool role_writing")]
        c += keys[keys.index("bool a100_system_resetting"):keys.index("static void finish_shutdown")]
        c += """
static void make(const char *p){FILE *f=fopen(p,"wb");assert(f);fputs("keep",f);fclose(f);}
int main(void){
 mkdir("album",0700);mkdir("font",0700);mkdir("a100_roles",0700);
 make("font/cn.ttf");make("a100_roles/s0_0.bin");make("a100_roles/s3_5.bin");make(TEMP);
 make(CURRENT);make("album/00000004.bin");make("album/00000005.bin");make(STAGING);
 state.count[0]=2;state.count[1]=1;
 authorized=0;long_action=3;a100_clear_pairing();assert(!paused&&!long_action&&!wifi&&!unbind);
 blocked=1;a100_system_reset();assert(failed==1&&!paused&&!long_action&&!preferences&&!access(CURRENT,0));blocked=0;
 authorized=1;idle=0;a100_system_reset();assert(failed==2&&!paused&&!long_action&&!preferences&&!access(CURRENT,0));
 idle=1;failed=0;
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
 resetting=roles_deleted=0;make("a100_roles/s3_5.bin");make(CURRENT);
 long_action=3;a100_clear_pairing();
 assert(!long_action&&!paused&&!roles_deleted&&wifi==3&&reboot==2&&unbind==1);
 activated=1;long_action=3;a100_clear_pairing();
 assert(paused&&pairing_queued&&a100_pairing_only()&&!roles_deleted);
 a100_pairing_poll();a100_pairing_poll();
 assert(rechecks==2&&!long_action&&!paused&&!roles_deleted&&wifi==4&&reboot==2&&unbind==2);
 assert(!access("a100_roles/s3_5.bin",0)&&!access(CURRENT,0)&&preferences==8);
 activated=1;long_action=3;a100_clear_pairing();assert(pairing_queued);
 activated=0;provisioning=1;a100_pairing_poll();
 assert(!long_action&&!paused&&!pairing_queued&&wifi==4&&unbind==2&&reboot==2);
 provisioning=0;long_action=3;a100_clear_pairing();assert(wifi==5&&!long_action&&!paused);
 activated=0;
 resetting=roles_deleted=blocked=long_action=album_closed=0;
 make("a100_roles/s3_5.bin");io_error=2;
 a100_system_reset();assert(failed==5&&reboot==2&&!blocked&&!long_action);
 io_error=0;a100_system_reset();assert(reboot==3&&access("a100_roles/s3_5.bin",0));
 authorized=0;
 for(int i=0;i<3;i++){
  int starts=reboot,clears=wifi,prefs=preferences;
  resetting=roles_deleted=blocked=long_action=album_closed=0;
  no_client=i==0;activated=i==2;
  state.count[0]=1;make(CURRENT);make("a100_roles/s3_5.bin");
  a100_system_reset();
  assert(reboot==starts+1&&wifi==clears+1&&unbind==2&&local_remove==(i==2));
  assert(prepared==reboot);
  assert(preferences==prefs+4&&roles_deleted==31&&access(CURRENT,0));
  assert(access("a100_roles/s3_5.bin",0)&&!access("font/cn.ttf",0));
 }
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "reset"
            subprocess.run(["cc", "-std=c11", "-x", "c", "-", "-o", exe], input=c, text=True, check=True)
            subprocess.run([exe], cwd=tmp, check=True)

