"""Exercise the actual A100 C paths with a fault-injecting host shim."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
APP = ROOT / "apps/tuya.ai/your_chat_bot/src"
SDK = ROOT / "platform/T5AI"


def function(path, name):
    source = path.read_text()
    i = source.index(name)
    return source[i:source.index("\n}", i) + 2]


def run(code):
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "check"
        subprocess.run(["cc", "-std=c11", "-Werror", "-x", "c", "-", "-o", exe],
                       input="#include <assert.h>\n#include <stdint.h>\n#include <stdbool.h>\n" + code,
                       text=True, check=True)
        subprocess.run([exe], check=True)


class IpcFaults(unittest.TestCase):
    def test_adc(self):
        run("""
typedef int OPERATE_RET, TUYA_ADC_NUM_E;
enum { ADC_DEV_NUM=1, BK_OK=0, OPRT_OK=0, OPRT_COM_ERROR=-1, OPRT_INVALID_PARM=-2 };
int adc[1],g_adc_current_ch_num=1,g_adc_init[1]={1}, fail, calls[11],power;
struct {int chan,output_buf_len;} g_config[]={{14,8}};
int op(int n){calls[n]++;return n==fail?-1:0;}
#define bk_adc_acquire() op(1)
#define sys_drv_set_ana_pwd_gadc_buf(n) (power=(n))
#define gpio_dev_unmap(n) ((void)0)
#define bk_adc_init(c) op(2)
#define bk_adc_set_config(c) op(3)
#define bk_adc_enable_bypass_clalibration() op(4)
#define bk_adc_start() op(5)
#define bk_adc_read(v,t) op(6)
#define bk_adc_data_calculate(v,c) (calls[7]++,1000)
#define bk_adc_stop() op(8)
#define bk_adc_deinit(c) op(9)
#define bk_adc_release() op(10)
""" + function(SDK / "tuyaos/tuyaos_adapter/src/driver/tkl_adc.c", "OPERATE_RET tkl_adc_read_voltage(") + """
int main(void){
    int32_t out[8];
    for(fail=0;fail<=10;fail++){
        if(fail==7)continue;
        for(int i=0;i<=10;i++)calls[i]=0;
        assert(tkl_adc_read_voltage(0,out,8)==(fail?-1:0));
        assert(!power && calls[10]==(fail!=1));
        assert(calls[9]==(!fail||fail>2) && calls[8]==(!fail||fail>5));
        assert(calls[6]==(fail==6?1:(!fail||fail>6?8:0)));
        assert(calls[7]==(!fail||fail>6?8:0));
    }
}
""")

    def test_saves(self):
        run("""
#include <string.h>
static uint32_t fake_ms, s_last_volume_ms, volume_delay_ms=2000, current_failed_ms, current_delay_ms;
static unsigned s_volume_dirty=1, attempts;
static bool ok, dirty_current, pending_report;
static char current[8]="abc";
#define tal_system_get_millisecond() fake_ms
#define tal_mutex_lock(x) ((void)0)
#define tal_mutex_unlock(x) ((void)0)
#define a100_system_resetting() false
#define a100_volume_in_chat() false
#define a100_save_current_volume() (attempts++,!ok)
#define OPRT_OK 0
#define PR_WARN(...) ((void)0)
#define write_record(k,v) ok
""" + function(APP / "app_dp.c", "void a100_flush_volume(") +
            function(APP / "a100_roles.c", "static void persist_current(") + """
int main(void){
    s_last_volume_ms=UINT32_MAX-100;
    unsigned delays[]={2000,4000,8000,16000,30000,30000};
    unsigned role[]={5000,10000,20000,30000,30000,30000};
    for(unsigned i=0;i<6;i++){
        fake_ms=s_last_volume_ms+delays[i]-1;
        a100_flush_volume(false);assert(attempts==i);
        fake_ms++;a100_flush_volume(false);assert(attempts==i+1 && s_volume_dirty);
        persist_current();assert(dirty_current && current_delay_ms==role[i]);
    }
    ok=true;
    a100_flush_volume(true);persist_current();
    assert(!s_volume_dirty && volume_delay_ms==2000 && !dirty_current && !current_delay_ms);
}
""")

    def test_ipc_snapshot(self):
        run("""
typedef uint32_t u32;
typedef uint8_t u8;
typedef struct {u8 dst_cpu,dst_port;} mb_ipc_socket_t;
typedef struct {
    u32 diag_time[2],diag_count[2],chnl_tx_queue_in_idx,chnl_tx_queue_out_idx,write_errors;
    int last_write_error;
    struct {u8 dst_port,user_cmd;} chnl_tx_queue[5];
} mb_ipc_route_t;
static mb_ipc_route_t route;
static u32 fake_ms,logs,locked;
#define MB_IPC_TX_TIMEOUT 8
#define ARRAY_SIZE(x) (sizeof(x)/sizeof((x)[0]))
#define rtos_get_time() fake_ms
#define ipc_router_search_route(c,i) (&route)
#define mb_ipc_enter_critical() (++locked)
#define mb_ipc_exit_critical(f) (--locked)
#define BK_LOGE(tag,fmt,t,rc,n,cpu,p,cmd,used,cap,...) assert(!locked && used==4 && cap==4)
#define a100_mailbox_diag(cpu) (++logs)
""" + function(SDK / "t5_os/ap/middleware/driver/mailbox/mb_ipc.c", "static void ipc_send_diag(") + """
int main(void){
    mb_ipc_socket_t s={0};
    route.chnl_tx_queue_out_idx=1;
    fake_ms=UINT32_MAX-100;
    ipc_send_diag(&s,1,-8);ipc_send_diag(&s,1,-33);
    fake_ms+=29999;ipc_send_diag(&s,1,-33);assert(logs==2 && !locked);
    fake_ms++;ipc_send_diag(&s,1,-33);assert(logs==3 && route.diag_count[1]==3);
}
""")

