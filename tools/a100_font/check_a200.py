"""Run python3 -m tools.a100_font.check_a200 /path/to/A200_Write_ID [font files...] from the repository root."""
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
#include <assert.h>
typedef int TIMER_ID;
static TIMER_ID reboot_timer;
static char reboot_token[9];
static unsigned font_access, locked, starts;
enum {FONT_IDLE,FONT_WORKING,FONT_BLOCKED};
static unsigned gate_attempts;
#define __atomic_compare_exchange_n(...) (++gate_attempts, __atomic_compare_exchange_n(__VA_ARGS__))
"""+s[s.index('bool a100_font_block_import'):s.index('bool a100_storage_is_ready')]+"""
static void (*scheduled)(TIMER_ID,void*);
#define tal_mutex_lock(m) assert(!locked++)
#define tal_mutex_unlock(m) assert(locked--==1)
#define a100_idle_activity() ((void)0)
#define TAL_TIMER_ONCE 1
static int tal_sw_timer_create(void (*cb)(TIMER_ID,void*),void *arg,TIMER_ID *id){
    assert(!arg);scheduled=cb;*id=1;return 0;
}
static int tal_sw_timer_start(TIMER_ID timer,unsigned delay,int mode){
    assert(timer==1&&delay==1500&&mode==TAL_TIMER_ONCE);
    assert(++starts==1);return 0;
}
void fire_timer(void){assert(!locked && starts==1 && font_access==FONT_WORKING);scheduled(1,NULL);}

static void dispatch(char *);
static char reply_buf[160];
static char s_boot_id[33]="11111111111111111111111111111111",s_chip_id[65]="01020304050607080901020304050607";
static int shell_log_raw_data(const uint8_t *p,uint16_t n){memcpy(reply_buf,p,n);reply_buf[n]=0;return 1;}
#define a100_capacity_changed() ((void)0)
#define a100_media_prepare_shutdown(source) ((void)0)
#define tal_system_reset() (s_boot_id[0]='2')
"""+s[s.index('static uint16_t id_crc16'):s.index('static void factory_boot_info')]+s[s.index('static int receive_byte'):s.index('bool a100_font_take')]+"""
void check_gate(void) {
    assert(a100_font_block_import(true));
    assert(!font_enter(true) && !locked);
    assert(a100_font_block_import(false));
    assert(font_enter(false) && locked);
    assert(!a100_font_block_import(true));
    font_leave();
    assert(!locked && font_access==FONT_IDLE);
}
unsigned attempts(void){return gate_attempts;}
const char* send_frame(const char *packet){reply_buf[0]=0;for(;*packet;packet++)receive_byte(*packet);return reply_buf;}
"""
T.extra_source=extra
T.setUpClass()
t=T()
t.setUp()
lib=t.lib
lib.check_gate()
lib.send_frame.restype=ctypes.c_char_p
lib.send_frame.argtypes=[ctypes.c_char_p]
class Transport:
    reply=b''
    count=0
    def write(self,p):
        assert p.startswith(b'ap_cmd '),p[:35]
        before=lib.attempts()
        self.reply=lib.send_frame(p[7:])
        if b'FNDATA' in p:
            assert lib.attempts()==before
            self.count+=1
        if b'FNREBOOT' in p:
            assert b'|OK|' in self.reply
            assert lib.send_frame(p[7:]) == self.reply
            lib.fire_timer()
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
files=[Path(f) for f in sys.argv[2:]] or [folder/'fonts/cn.ttf']
res=import_font(c,files,lambda *a: None,threading.Event())
assert res['rebooted'] and not res['timing']['retries']
assert port.count==sum((f.stat().st_size+167)//168 for f in files)
for f in files:
    assert (t.root/'font'/f.name).read_bytes()==f.read_bytes()
    print('verified', f.name, f.stat().st_size)
print('PASS',port.count,res['size'])
t.doCleanups()
T.doClassCleanups()

