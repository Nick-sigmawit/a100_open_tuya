"""Run python3 -m tools.a100_font.check_a200 /path/to/A200_Write_ID from the repository root."""
from pathlib import Path
import ctypes,sys,threading
from tools.a100_font.test_font_import import FontFirmwareTests as T, ROOT
folder=Path(sys.argv[1]).resolve()
sys.path.insert(0,str(folder/'src'))
from factory import FactorySerial
from font_import import import_font
s=(ROOT/'apps/tuya.ai/your_chat_bot/src/a100_font_uart.c').read_text()
extra="""
#include <stdio.h>
typedef struct {char text[289];} frame_t;
static void dispatch(char *);
static char reply_buf[160];
static char s_boot_id[33]="11111111111111111111111111111111",s_chip_id[65]="01020304050607080901020304050607";
static void shell_log_raw_data(const uint8_t *p,uint16_t n){memcpy(reply_buf,p,n);reply_buf[n]=0;}
#define tal_queue_post(q,p,t) dispatch((p)->text)
#define tal_system_sleep(ms) ((void)0)
#define a100_capacity_changed() ((void)0)
#define a100_media_prepare_shutdown() ((void)0)
#define tal_system_reset() (s_boot_id[0]='2')
"""+s[s.index('static uint16_t id_crc16'):s.index('static void factory_boot_info')]+s[s.index('static int receive_byte'):s.index('bool a100_font_take')]+"""
const char* send_frame(const char *packet){reply_buf[0]=0;for(;*packet;packet++)receive_byte(*packet);return reply_buf;}
"""
T.extra_source=extra
T.setUpClass()
t=T()
t.setUp()
lib=t.lib
lib.send_frame.restype=ctypes.c_char_p
lib.send_frame.argtypes=[ctypes.c_char_p]
class Transport:
    reply=b''
    count=0
    def write(self,p):
        assert p.startswith(b'ap_cmd '),p[:35]
        self.reply=lib.send_frame(p[7:])
        if b'FNDATA' in p: self.count+=1
        assert self.reply, p[:40]
        return len(p)
    @property
    def in_waiting(self):return len(self.reply)
    def read(self,n):
        data,self.reply=self.reply[:n],self.reply[n:]
        return data
port=Transport()
c=FactorySerial(port)
c.hello()
c.read_identity_state()
f=folder/'fonts/cn.ttf'
res=import_font(c,[f],lambda *a: None,threading.Event())
assert res['rebooted'] and (t.root/'font/cn.ttf').read_bytes()==f.read_bytes(),res
print('PASS',port.count,res['size'])
t.doCleanups()
T.doClassCleanups()

