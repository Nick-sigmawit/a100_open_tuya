"""Exercise the boot guard with retained KV across simulated restarts."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class GuardRecovery(unittest.TestCase):
    def test_seventeen_scenarios(self):
        root = Path(__file__).resolve().parents[2] / "apps/tuya.ai/your_chat_bot/src"
        media = (root / "a100_media.c").read_text()
        font = (root / "a100_font_uart.c").read_text()

        def section(src, start, end):
            pos = src.index(start)
            return src[pos:src.index(end, pos)]

        code = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define BOOT_GUARD "guard"
#define ROOT "roles"
#define TEMP "temp"
#define DEV_EXT_FLASH 1
#define OPRT_OK 0
#define ITEMS 2
#define THREAD_PRIO_2 2
#define A100_STORAGE_FONTS "/font"
enum {A100_EN,A100_CN,A100_KR,A100_JP,A100_LANG_COUNT};
typedef struct {int file;} asset_t;
typedef struct {int available;} a100_font_data_t;
typedef struct {char *thrdname;int stackDepth,priority;} THREAD_CFG_T;
static asset_t items[ITEMS],*assets;
static bool mounted,reader_enabled,stopped,storage_ready,locked,fail_delete,fail_scan;
static void *lock,*role_io,*downloader,*reader;
static uint8_t marker;
static int fail,scenario,scans;
#define PR_NOTICE(...) ((void)0)
#define PR_WARN(...) ((void)0)
#define tal_kv_free(p) ((void)0)
#define qflash_init() 0
#define bk_vfs_init() 0
#define tkl_fs_mount(...) 0
#define migrate_legacy_storage() ((void)0)
#define exists(p) (!strcmp(p,ROOT))
#define tkl_fs_mkdir(p) 0
#define tkl_fs_remove(p) 0
#define a100_album_init() ((void)0)
#define a100_shake_init() ((void)0)
#define a100_font_import_recover() true
#define tkl_faccess(p,n) 0
#define tkl_fgetsize(p) 1024
#define tal_psram_malloc(n) (fail==2?NULL:items)
#define tal_thread_create_and_start(t,...) (fail==((t)==&reader?4:3))
static int tal_mutex_create_init(void **p){if(fail==1)return -1;*p=&marker;return 0;}
static void tal_mutex_lock(void *p){assert(p && !locked);locked=true;}
static void tal_mutex_unlock(void *p){assert(p && locked);locked=false;}
static int tal_kv_get(const char *k,uint8_t **v,size_t *n){
    *v=&marker;*n=1;return marker?0:-1;
}
static int tal_kv_set(const char *k,uint8_t *p,unsigned n){
    assert(n==1);
    if(*p==7){assert(locked);scans++;if(fail_scan)return -1;}
    marker=*p;
    return 0;
}
static int tal_kv_del(const char *k){
    assert(!lock || locked);
    if(fail_delete)return -1;
    marker=0;return 0;
}
"""
        code += section(media, "enum { PROBE =", "// Called after a100_media_reset.")
        code += section(media, "static void mount_media(void)", "void a100_media_init(void)")
        code += section(font, "static const char *const paths[", "static void load_face(")
        code += """
static int languages(void){
""" + section(font, "    storage_ready = mounted", ";\n") + ";\n" + section(
            font, "    a100_font_data_t scan = {.available = 1}", "    tal_queue_post(fonts, &scan") + """
    return scan.available;
}
static void stable(void) {
""" + section(media, "            tal_mutex_lock(lock);\n            if (!restarting && !stopped)", "\n        }\n        tal_system_sleep") + """
}
static void boot(int fault){
    lock=role_io=reader=downloader=NULL;assets=NULL;
    mounted=reader_enabled=stopped=restarting=storage_ready=false;
    fail=fault;fail_delete=fail_scan=false;assert(!locked);
    mount_media();
}
static void start(int fault){marker=0;boot(fault);}
static void verify(int expected){
    int before=marker;
    assert(before==expected);
    boot(0);
    int mask=languages();
    printf("case=%02d key=%d storage=%d languages=0x%X\\n",++scenario,before,storage_ready,mask);
    assert(storage_ready==!expected && mask==(expected?1:15));
    if(expected){
        assert(!lock);
        a100_media_prepare_shutdown("power");assert(!marker);
        boot(0);assert(languages()==15 && storage_ready);
    }
}
int main(void){
    marker=WORKERS; a100_media_prepare_restart("early");verify(6);
    start(0);verify(6);
    for(int i=1;i<=3;i++){start(i);verify(6);}
    start(0);fail_scan=true;assert(!begin_scan());verify(6);
    start(0);fail_delete=true;a100_media_prepare_restart("sdk");assert(!begin_scan());verify(6);
    start(0);fail_delete=true;a100_media_prepare_shutdown("power");assert(!begin_scan());verify(6);
    marker=6;boot(0);verify(6);
    start(0);assert(begin_scan());fail_delete=true;stable();verify(7);
    start(0);a100_media_prepare_shutdown("power");int count=scans;
    assert(!begin_scan() && count==scans);verify(0);
    start(0);a100_media_prepare_restart("sdk");assert(!begin_scan());verify(0);
    start(0);assert(begin_scan());a100_media_prepare_restart("sdk");verify(0);
    start(0);assert(begin_scan());stable();verify(0);
    start(4);assert(!reader_enabled && begin_scan());stable();verify(0);
    start(0);assert(begin_scan());stable();a100_media_prepare_shutdown("power");verify(0);
    start(0);assert(begin_scan());a100_media_prepare_shutdown("power");verify(0);
    assert(scenario==17);
    start(4);a100_media_prepare_restart("early");assert(marker==6 && !begin_scan());
    start(0);assert(begin_scan());fail_delete=true;a100_media_prepare_shutdown("power");stable();assert(marker==7);
    start(0);assert(begin_scan());boot(0);assert(languages()==1);
}
"""
        with tempfile.TemporaryDirectory() as work:
            subprocess.run(["cc", "-std=c11", "-Werror", "-x", "c", "-", "-o", "guard"],
                           input=code, text=True, check=True, cwd=work)
            subprocess.run(["./guard"], check=True, cwd=work, timeout=3)

