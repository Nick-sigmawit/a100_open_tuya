"""Host tests for the A100 accelerometer detector and SC7A20H register sequence."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class ShakeTest(unittest.TestCase):
    def test_sensor(self):
        src = (ROOT / "apps/tuya.ai/your_chat_bot/src/a100_shake.c").read_text()
        code = r"""
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#include <string.h>
#define OPRT_OK 0
#define BUS 1
#define SENSOR 0x19
#define PR_WARN(...)
#define PR_NOTICE(...)
#define tal_system_sleep(x) ((void)0)
static uint8_t regs[256], index_reg;
static int attempts;
static int tkl_i2c_master_send(int port,int addr,uint8_t *buf,int n,bool pending) {
    assert(port==1 && addr==0x19 && pending==(n==1));
    index_reg=buf[0];
    if(n==2) {
        regs[index_reg]=buf[1];
        if(index_reg==0x68) attempts++;
    }
    return 0;
}
static int tkl_i2c_master_receive(int port,int addr,uint8_t *buf,int n,bool pending) {
    assert(!pending && port==1 && addr==0x19);
    memcpy(buf,regs+index_reg,n); return 0;
}
"""
        code += src[src.index("typedef struct {"):src.index("static void motion_irq")]
        code += r"""
int main(void) {
    assert(!configure() && attempts==5 && !regs[0x20]);
    regs[0xf]=0x11;
    assert(configure() && regs[0x20]==0x47 && regs[0x23]==0x88 && regs[0x30]==0x2a);
    assert(axis((uint8_t[]){0,64})==256 && axis((uint8_t[]){0,192})==-256);
    shake_detector_t d={0};
    for(int t=0;t<1000;t+=10)assert(!shake_sample(&d,0,0,256,t));
    for(int k=0;k<10;k++)assert(!shake_sample(&d,k%2?170:320,0,0,1000+k*450));
    for(int j=0;j<3;j++){
        unsigned start=6000+j*1200;
        for(int k=0;k<5;k++){
            int v=k%2?170:320;
            assert(shake_sample(&d,j==0?v:0,j==1?-v:0,j==2?v:0,start+k*100)==(k==4));
        }
        for(int k=0;k<6;k++)assert(!shake_sample(&d,k%2?170:320,0,0,start+450+k*50));
    }
    d=(shake_detector_t){.fired=UINT32_MAX-2000};
    for(int k=0;k<5;k++)assert(shake_sample(&d,0,0,k%2?170:320,UINT32_MAX-240+k*100)==(k==4));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "shake"
            subprocess.run(["cc", "-std=c11", "-x", "c", "-", "-o", exe], input=code, text=True, check=True)
            subprocess.run([exe], check=True, timeout=3)
