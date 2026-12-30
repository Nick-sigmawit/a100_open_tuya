"""Exercise clean SDK reboots on both sides of the delayed SCAN marker."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class BootGuard(unittest.TestCase):
    def test_planned_restart(self):
        src = (Path(__file__).resolve().parents[2] / "apps/tuya.ai/your_chat_bot/src/a100_media.c").read_text()
        code = r'''
#include <stdbool.h>
#include <stdint.h>
#include <assert.h>
#define BOOT_GUARD "marker"
#define OPRT_OK 0
#define PR_NOTICE(...) ((void)0)
#define PR_WARN(...) ((void)0)
static bool mounted,reader_enabled,stopped,locked,fail;
static void *lock; static int marker,deletes;
static void tal_mutex_lock(void *l){assert(l && !locked);locked=true;}
static void tal_mutex_unlock(void *l){assert(l && locked);locked=false;}
static int tal_kv_set(const char *key,uint8_t *p,unsigned n){
    assert(locked && n==1);marker=*p;return 0;
}
static int tal_kv_del(const char *key){
    assert(locked);deletes++;if(fail)return -1;marker=0;return 0;
}
'''
        code += src[src.index("enum { PROBE ="):src.index("// Called after a100_media_reset.")]
        code += r'''
int main(void){
    for(int stage=PROBE;stage<=LFS_MOUNT;stage++){
        marker=stage; a100_media_prepare_restart("sdk-reset");
        assert(marker==stage && !deletes);
    }
    marker=WORKERS; mounted=true; a100_media_prepare_restart("sdk-reset");
    lock=&marker; a100_media_prepare_restart("sdk-reset");
    assert(marker==WORKERS && !deletes && restarting);
    reader_enabled=true;
    a100_media_prepare_restart("sdk-reset");
    assert(!marker && !begin_scan() && !marker && !stopped);
    restarting=false; marker=WORKERS;
    assert(begin_scan() && marker==SCAN);
    a100_media_prepare_restart("sdk-reset");
    assert(!marker && !stopped && !locked);
    restarting=false; stopped=true; marker=WORKERS;
    assert(!begin_scan()); a100_media_prepare_restart("sdk-reset"); assert(!marker);
    restarting=false; stopped=false; fail=true; marker=WORKERS;
    a100_media_prepare_restart("sdk-reset"); assert(marker==WORKERS && !locked && !begin_scan());
}
'''
        with tempfile.TemporaryDirectory() as work:
            subprocess.run(["cc","-std=c11","-Wall","-Werror","-x","c","-","-o","guard"],
                           input=code,text=True,check=True,cwd=work)
            subprocess.run(["./guard"],check=True,cwd=work,timeout=3)
