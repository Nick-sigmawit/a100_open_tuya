"""Exercise the actual CST816X poll path with injected bus and reopen failures."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class TouchRecovery(unittest.TestCase):
    def test_touch_timeout_recovery(self):
        src = (ROOT / "src/components/peripherals/tp/tdd_tp/src/i2c/tdd_tp_cst816x.c").read_text()
        driver = (ROOT / "platform/T5AI/t5_os/ap/middleware/driver/i2c/i2c_driver.c").read_text()
        code = r"""
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#include <string.h>
#define BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855 1
#define OPRT_OK 0
#define OPRT_INVALID_PARM -2
#define TUYA_GPIO_NUM_MAX 99
#define TUYA_GPIO_LEVEL_NONE 0
#define TUYA_GPIO_LEVEL_HIGH 1
#define tkl_gpio_read(...) ((void)0)
#define PR_NOTICE(...)
#define PR_WARN(...)
#define CST816_ADDR 0x15
#define CST816_POINT_NUM 1
#define REG_STATUS 0
#define REG_FINGER_NUM 2
#define REG_XPOS_HIGH 3
#define REG_XPOS_LOW 4
#define REG_YPOS_HIGH 5
#define REG_YPOS_LOW 6
#define I2C_ID_0 0
typedef int i2c_id_t,OPERATE_RET,TUYA_GPIO_LEVEL_E;
typedef void *TDD_TP_DEV_HANDLE_T;
typedef struct { unsigned x,y; } TDL_TP_POS_T;
typedef struct {int intr_pin; struct {int port;} i2c_cfg;uint32_t retry_at;bool recover;} TDD_TP_INFO_T;
static uint32_t ticks=UINT32_MAX-100;
static int reads,opens,closed,failed,fail_open;
#define tal_system_get_millisecond() ticks
#define tkl_i2c_deinit(port) (++closed)
static int __tdd_i2c_cst816x_open(void *dev){opens++;return fail_open?-3:0;}
static int tdd_tp_i2c_port_read(int port,int addr,int reg,int n,uint8_t *buf,int len){
    reads++;
    if(failed)return -1;
    memset(buf,0,len);buf[2]=1;buf[4]=120;buf[6]=98;return 0;
}
"""
        code += driver[driver.index("static bool a100_touch_transfer"):driver.index("static void a100_touch_abort")]
        code += src[src.index("static OPERATE_RET __tdd_i2c_cst816x_read"):src.index("static OPERATE_RET __tdd_i2c_cst816x_close")]
        code += r"""
int main(void) {
    assert(a100_touch_transfer(0,0x15,13,500)&&a100_touch_transfer(0,0x15,1,500));
    assert(!a100_touch_transfer(1,0x15,13,500)&&!a100_touch_transfer(0,0x42,1,500));
    TDD_TP_INFO_T d={.intr_pin=99};TDL_TP_POS_T p;uint8_t count;
#define poll() __tdd_i2c_cst816x_read(&d,1,&p,&count)
    assert(!poll()&&count==1&&!opens);
    failed=1;assert(poll()==-1&&count==0&&d.recover);
    failed=0;assert(!poll()&&count==1&&opens==1&&closed==1&&!d.recover);
    failed=1;assert(poll()==-1);fail_open=1;
    assert(poll()==-3&&opens==2&&!count);
    fail_open=failed=0;ticks+=999;
    assert(!poll()&&opens==2&&!count&&reads==4);
    ticks++;assert(!poll()&&opens==3&&closed==3&&count==1&&p.x==120&&p.y==98);
    assert(!poll()&&opens==3&&!d.recover);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "touch"
            subprocess.run(["cc", "-std=c11", "-x", "c", "-", "-o", exe], input=code, text=True, check=True)
            subprocess.run([exe], check=True, timeout=3)
