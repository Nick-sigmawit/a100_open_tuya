"""Compile the official CLI handler with a simulated KV and A100 reboot."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class AuthorizationTests(unittest.TestCase):
    def test_official_auth(self):
        sdk = (ROOT / "src/system/authorize/tuya_authorize.c").read_text()
        app = (ROOT / "apps/tuya.ai/your_chat_bot/src/tuya_main.c").read_text()
        ui = (ROOT / "src/components/ai/ai_ui/src/guided_wechat/a100_ui.c").read_text()
        code = r"""
#include <stdbool.h>
#include <stdint.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#define OPRT_OK 0
#define OPRT_NOT_FOUND -6
#define OPRT_INVALID_PARM -2
#define PR_DEBUG(...) ((void)0)
#define PR_NOTICE(...) ((void)0)
#define UUID_LENGTH 20
#define UUID_LENGTH_16 16
#define AUTHKEY_LENGTH 32
#define KVKEY_TYOPEN_UUID "UUID_TUYAOPEN"
#define KVKEY_TYOPEN_AUTHKEY "AUTHKEY_TUYAOPEN"
#define TR(zh,en,kr,jp) zh
typedef enum { A100_AUTH_MISSING, A100_AUTH_READY, A100_AUTH_ERROR } a100_auth_state_t;
typedef int OPERATE_RET;
typedef struct {char *uuid,*authkey;} tuya_iot_license_t;
static int fault, checks, response, reboots, wait_ms, guard;
static char records[2][33];
static int tal_kv_get(const char *key,uint8_t **data,size_t *n){
 int i=!strcmp(key,KVKEY_TYOPEN_AUTHKEY);
 checks++;
 if(fault==1 || (fault==2 && i))return OPRT_NOT_FOUND;
 if(fault==3)return -10;
 *n=strlen(records[i]); *data=malloc(*n); memcpy(*data,records[i],*n);
 if(fault==4+i)(*data)[0]^=1;
 if(fault==6 && i)(*n)--;
 return 0;
}
#define tal_kv_free free
static int tuya_authorize_write_with_storage(tuya_iot_license_t *l,char *mac,int storage){
 if(fault==7)return -1;
 strcpy(records[0],l->uuid);strcpy(records[1],l->authkey);return 0;
}
static void tal_cli_echo(char *msg){
 if(strstr(msg,"Authorization write succeeds."))response=1;
 if(strstr(msg,"Authorization write failure."))response=-1;
}
static void tal_system_sleep(int ms){assert(response==1);wait_ms=ms;}
static void a100_media_prepare_shutdown(const char *source){guard=1;}
static void tal_system_reset(void){assert(response==1&&wait_ms==1500&&guard);reboots++;}
"""
        code += sdk[sdk.index("static void (*cli_result_cb)"):sdk.index("static void cli_authorize_read(", sdk.index("static void (*cli_result_cb)"))]
        code += app[app.index("static int auth_record_status"):app.index("static bool identity_ready;")]
        code += ui[ui.index("static const char *auth_text"):ui.index("static void about(void)")]
        code += r"""
int main(void){
 char uuid[21],key[33]; memset(uuid,'x',20);uuid[20]=0;memset(key,'y',32);key[32]=0;
 char *args[]={"auth",uuid,key,"1"};
 fault=1;a100_check_auth_kv("boot");assert(!strcmp(auth_text(),"未授权"));
 fault=0;cli_authorize(3,args);assert(!reboots);
 tuya_authorize_set_cli_result_cb(auth_cli_result);
 cli_authorize(4,args);assert(!reboots);
 for(fault=1;fault<=7;fault++){
  response=0;auth_state=A100_AUTH_READY;
  cli_authorize(3,args);
  assert(response==-1&&!reboots&&!wait_ms&&!guard&&!strcmp(auth_text(),"授权异常"));
 }
 fault=0;auth_state=A100_AUTH_READY;assert(!strcmp(auth_text(),"已授权"));
 for(int i=1;i<=3;i++){
  response=wait_ms=guard=checks=0;
  if(i==3)uuid[16]=0;
  cli_authorize(3,args);assert(reboots==i&&checks==2);
 }
 uuid[15]=0;cli_authorize(3,args);assert(reboots==3);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "auth"
            subprocess.run(["cc", "-std=c11", "-x", "c", "-", "-o", exe], input=code, text=True, check=True)
            subprocess.run([exe], check=True)
