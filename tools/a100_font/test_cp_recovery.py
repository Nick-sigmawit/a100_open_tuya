"""Exercise CP-local checks without a UART or hardware reset."""
import subprocess
import tempfile
import unittest
from pathlib import Path

CP = Path(__file__).resolve().parents[2]/'platform/T5AI/t5_os/cp/components/bk_cli'


class RecoveryTest(unittest.TestCase):
    def test_local_reboot_and_stall(self):
        cli = (CP/'cli_main.c').read_text()
        shell = (CP/'shell_task.c').read_text()
        code = r"""
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#include <string.h>
typedef unsigned char u8;
#include <stdio.h>
typedef uint16_t u16;
typedef struct {struct {unsigned state;}hdr; uint32_t ack_data1,ack_data2,ack_state;} mb_chnl_ack_t;
enum { ACK_STATE_COMPLETE=2, ACK_STATE_FAIL=3 };
static unsigned resets;
static char logbuf[4096];
static uint32_t now;
static uint32_t rtos_get_time(void) {return now;}
static void bk_wdt_force_reboot(void) {++resets;}
static void shell_log_raw_data(const u8 *data, unsigned len) {
    assert(strlen(logbuf)+len<sizeof(logbuf));
    strncat(logbuf,(const char *)data,len);
}
"""
        start = cli.index('static void a100_reboot_cmd')
        code += cli[start:cli.index('#endif',start)]
        code += (CP.parents[2]/'a100_font_diag.h').read_text().replace('#pragma once','')
        code += shell[shell.index('// Only the CP shell task reports.'):shell.index('static int a100_factory_raw_rx')]
        code += r"""
int main(void) {
    char *args[]={"a100reboot","1234ABCD","CONFIRM","FF54"};
    a100_reboot_cmd(NULL,0,3,args);
    args[2]="CANCEL";a100_reboot_cmd(NULL,0,4,args);
    args[2]="CONFIRM";args[3]="0000";a100_reboot_cmd(NULL,0,4,args);
    assert(!resets);
    args[3]="FF54";a100_reboot_cmd(NULL,0,4,args);assert(resets==1);
    const u8 req[]="@A100|1|1234ABCD|FNDATA|REQ|020ef8:YWJj|0000\n";
    const u8 ack[]="\r\n@A100|1|1234ABCD|FNDATA|OK|134907|ABCD\n";
    const u8 old[]="\r\n@A100|1|1234ABCC|FNDATA|OK|134907|ABCD\n";
    const u8 err[]="\r\n@A100|1|1234ABCD|FNDATA|ERR|OFFSET|ABCD\n";
    const u8 wrong[]="\r\n@A100|1|1234ABCD|FNDATA|OK|134904|ABCD\n";
    memcpy(wire,req,sizeof(req));
    mb_chnl_ack_t invalid={.ack_data1=32,.ack_data2=A100_DIAG_MAGIC};
    a100_font_mb_ack(&invalid); assert(!peer);
    a100_diag_t mock={.magic=A100_DIAG_MAGIC,.parsed=0x1234abcd};
    peer=&mock;
    a100_watch_request(wire,sizeof(req)-1);
    assert(live.end==134907);
    a100_watch_reply(ack,sizeof(ack)-1,ACK_STATE_COMPLETE);
    now=3000;a100_watch_poll();assert(!logbuf[0] && !a100_pending);
    a100_watch_request(req,sizeof(req)-1);
    a100_watch_reply(err,sizeof(err)-1,ACK_STATE_COMPLETE);
    assert(!a100_pending);
    now=UINT32_MAX-1500;
    a100_watch_request(req,sizeof(req)-1);
    a100_watch_reply(old,sizeof(old)-1,ACK_STATE_COMPLETE);
    now+=2499;a100_watch_poll();assert(!logbuf[0]);
    ++now;a100_watch_poll();a100_watch_poll();
    assert(captured && resets==1 && strstr(logbuf,"seen=1234abcc/134907"));
    assert(strstr(logbuf,"parsed=1234abcd/") && strstr(logbuf,"bad=1"));
    a100_watch_request(req,sizeof(req)-1);
    a100_watch_reply(wrong,sizeof(wrong)-1,ACK_STATE_COMPLETE);
    assert(a100_pending && live.mismatch);
    a100_watch_request(req,sizeof(req)-1);
    a100_watch_reply(ack,sizeof(ack)-1,ACK_STATE_FAIL);
    assert(a100_pending && live.mismatch);
    now+=2500;a100_watch_poll();
    logbuf[0]=0;a100_font_dump();
    assert(strstr(logbuf,"seen=1234abcc/134907"));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/'cp'
            subprocess.run(['cc','-std=c11','-Wall','-Werror','-x','c','-','-o',exe],
                           input=code,text=True,check=True)
            subprocess.run([exe],check=True,cwd=tmp)
