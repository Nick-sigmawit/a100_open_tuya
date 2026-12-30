"""Test low power transitions without touching the board or sleeping the host."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class LowPowerShutdown(unittest.TestCase):
    def test_cancel_and_retry(self):
        root = Path(__file__).resolve().parents[2]
        keys = (root / "apps/tuya.ai/your_chat_bot/src/a100_keys.c").read_text()
        ui = (root / "src/components/ai/ai_ui/src/guided_wechat/a100_ui.c").read_text()

        def section(src, begin, end):
            i = src.index(begin)
            return src[i:src.index(end, i)]

        code = r"""
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
typedef int page_t;
enum {HOME,QUICK,POWER,ROLE,TALK,OPRT_OK=0};
static struct {int panel,toast,priority;bool dirty;int depth,pages[5];} ui={1,1,0,false,4,{0,1,3,4,3}};
static bool low_power_screen,low_charge_cancel,held,font,plug,fail_wake,fail_storage,invalid;
static unsigned long_action,now,shutdown_at,sleeps,guards,shown,restored,deadline,checks;
static unsigned snapshot=5|(1<<8)|(1<<16);
#define a100_power_snapshot() snapshot
#define lv_vendor_disp_lock() ((void)0)
#define lv_vendor_disp_unlock() ((void)0)
#define lv_obj_add_flag(...) ((void)0)
#define hide_charger() ((void)0)
#define update_protection(s) ((void)0)
#define update_warning(s) ((void)0)
#define PR_NOTICE(...) ((void)0)
#define PR_ERR(...) ((void)0)
#define tal_system_get_millisecond() now
#define a100_flush_volume(f) ((void)0)
#define a100_exit_chat() ((void)0)
#define notify(s) ((void)0)
#define a100_shake_suspend(s) ((void)0)
#define a100_media_prepare_shutdown(s) (++guards)
#define tdl_disp_find_dev(s) 0
#define tdl_disp_set_brightness(...) ((void)0)
#define TDL_DISP_HANDLE_T int
#define BOARD_BUTTON_PIN 46
#define TUYA_GPIO_WAKEUP_RISE 1
#define TUYA_WAKEUP_SOURCE_GPIO 1
typedef struct {int source;struct {struct {int gpio_num,level;}gpio_param;}wakeup_para;} TUYA_WAKEUP_SOURCE_BASE_CFG_T;
#define tkl_wakeup_source_set(p) (fail_wake?-1:0)
#define tkl_cpu_sleep_mode_set(...) do{assert(now-shutdown_at>=1600 && held && font);sleeps++;}while(0)
static void tal_system_sleep(unsigned ms){now+=ms;if(deadline && now-shutdown_at>=deadline)plug=true;}
static bool a100_low_confirm(void){checks++;if(plug||invalid){snapshot=plug?512:0;return false;}return true;}
static bool a100_low_discharging(void){if(plug){snapshot=512;return false;}return true;}
static bool a100_font_block_import(bool take){if(take&&font)return false;font=take;return true;}
static bool a100_low_storage_hold(bool take){if(take&&fail_storage)return false;held=take;return true;}
"""
        code += section(ui, "static page_t page(void)", "static void push(")
        code += r"""
static void draw(void){assert(page()==POWER);shown++;}
"""
        code += section(ui, "void a100_ui_low_power(", "void a100_ui_reset_failed(")
        code += section(keys, "static void finish_shutdown(", "// Runs on the action thread.")
        code += r"""
static void attempt(void){
    a100_low_shutdown();
    assert(!font&&!held&&!long_action&&!low_power_screen&&page()==ROLE&&ui.depth==4);
}
int main(void){
    fail_storage=true;attempt();assert(!shown);fail_storage=false;
    deadline=400;attempt();assert(shown==1&&!sleeps&&!guards&&now==400);
    plug=false;deadline=0;invalid=true;attempt();assert(shown==1&&!sleeps);
    invalid=false;fail_wake=true;attempt();assert(shown==2&&!sleeps&&!guards);
    fail_wake=false;now=UINT32_MAX-800;attempt();assert(shown==3&&sleeps==1&&guards==1);
    assert(now-shutdown_at==1600 && checks>=6);
    deadline=1600;attempt();assert(shown==4&&sleeps==1&&guards==1);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "shutdown"
            subprocess.run(["cc", "-std=c11", "-Werror", "-x", "c", "-", "-o", exe],
                           input=code, text=True, check=True)
            subprocess.run([exe], check=True, cwd=tmp)

