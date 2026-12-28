"""Exercise the A100 KV mount policy and T5 flash adapter without a device."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class StorageTests(unittest.TestCase):
    def test_original_mount_policy(self):
        flash = (ROOT / "platform/T5AI/tuyaos/tuyaos_adapter/src/driver/tkl_flash.c").read_text()
        kv = (ROOT / "src/system/lib_kv/src/lib_kv.c").read_text()
        battery = (ROOT / "apps/tuya.ai/your_chat_bot/src/battery/app_battery.c").read_text()
        code = """
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855 1
#define PR_ERR(...)
#define PR_NOTICE(...)
#define PARTITION_SIZE 4096
typedef int OPERATE_RET;
enum {OPRT_OK=0, BK_OK=0, BK_FAIL=-1, OPRT_COM_ERROR=-2, OPRT_INVALID_PARM=-3,
 FLASH_PROTECT_NONE=0, FLASH_UNPROTECT_LAST_BLOCK=1, FLASH_PROTECT_ALL=2,
 LFS_ERR_OK=0, LFS_ERR_IO=-5, LFS_ERR_CORRUPT=-84, TUYA_FLASH_TYPE_UF=1};
static int locked, protection=1, fault, erased, formatted, mount_rc, ticks;
static uint8_t medium[65536];
static int __tkl_flash_opt_lock(void){assert(!locked);locked=1;return 0;}
static void __tkl_flash_opt_unlock(void){assert(locked);locked=0;}
static int bk_flash_set_protect_type(int type){protection=type;return 0;}
#define bk_flash_get_protect_type() protection
#define tkl_system_sleep(x) ((void)0)
#define tal_system_sleep(x) (ticks+=(x))
static int bk_flash_read_bytes(unsigned addr,void *dst,unsigned len){
 assert(locked && addr+len<=sizeof(medium));
 if(fault==1 && addr>=32768)return -8;
 memcpy(dst,medium+addr,len);return 0;
}
#define bk_flash_write_bytes(a,b,c) (fault==2?-8:0)
#define bk_flash_erase_sector(addr) (++erased,fault==3?-8:0)
"""
        code += flash[flash.index("OPERATE_RET tkl_flash_read("):flash.index("OPERATE_RET tkl_flash_lock(")]
        code += """
typedef unsigned lfs_size_t,lfs_block_t,lfs_off_t;
static unsigned lfs_flash_addr;
struct lfs_config {
 void *read,*prog,*erase,*sync;
 unsigned read_size,prog_size,block_size,block_count,cache_size,lookahead_size,block_cycles;
};
typedef struct {struct {unsigned start_addr,block_size,size;} partition[1];} TUYA_FLASH_BASE_INFO_T;
static int tkl_flash_get_one_type_info(int type,TUYA_FLASH_BASE_INFO_T *p){
 *p=(TUYA_FLASH_BASE_INFO_T){{{0,4096,sizeof(medium)}}};return 0;
}
#define lfs_mount(a,b) mount_rc
#define lfs_format(a,b) (++formatted,mount_rc=format_rc)
static int format_rc;
"""
        code += kv[kv.index("static int user_provided_block_device_read"):kv.index("static OPERATE_RET kv_storage_write")]
        code += battery[battery.index("static unsigned power_paused"):battery.index("// ADC and debounce")]
        code += """
int main(void){
 memset(medium,255,sizeof(medium));
 medium[65535]=0;
 mount_rc=0;assert(!kv_storage_init() && !formatted);
 mount_rc=LFS_ERR_CORRUPT;assert(!kv_storage_init() && formatted==1);
 mount_rc=LFS_ERR_IO;assert(!kv_storage_init() && formatted==2);
 format_rc=LFS_ERR_IO;mount_rc=LFS_ERR_IO;assert(kv_storage_init()!=0 && formatted==3);
 fault=2;assert(tkl_flash_write(0,medium,1)!=0 && protection && !locked);
 fault=3;assert(tkl_flash_erase(0,8192)!=0 && erased==1 && protection && !locked);
 power_busy=1;assert(!a100_power_pause() && !power_paused && ticks==1000);
 power_busy=0;assert(a100_power_pause() && power_paused);
 a100_power_resume();assert(!power_paused);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "storage"
            subprocess.run(["cc", "-std=c11", "-x", "c", "-", "-o", binary],
                           input=code, text=True, check=True)
            subprocess.run([binary], cwd=tmp, check=True, timeout=3)

