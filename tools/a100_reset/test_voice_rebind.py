"""Rebuild the MQTT protocol list without recreating the AI agent."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class VoiceRebind(unittest.TestCase):
    def test_repeated_context_replacement(self):
        src = (ROOT / "tuyaopen-core/agent-core/port/src/mqc_app.c").read_text()
        code = r"""
#include <stdint.h>
#include <assert.h>
#include <stdlib.h>
typedef int OPERATE_RET;
#define OPRT_OK 0
#define OPRT_COM_ERROR -1
#define PR_NOTICE(...)
#define PR_DEBUG(...)
#define PR_ERR(...)
typedef int (*mqc_protocol_handler_cb)(void *);
typedef struct {unsigned event_id;void *user_data,*root_json;} tuya_protocol_event_t;
typedef void (*callback)(tuya_protocol_event_t *);
typedef struct node {struct node *next;unsigned id;callback cb;void *user_data;} tuya_protocol_handle_t;
typedef struct {tuya_protocol_handle_t *protocol_list;} context;
typedef struct {context mqctx;} tuya_iot_client_t;
static tuya_iot_client_t client;
static int failures, delivered, registrations;
static tuya_iot_client_t *tuya_iot_client_get(void){return &client;}
static int tuya_mqtt_protocol_register(context *c,unsigned id,callback cb,void *entry){
    if(failures) return -3;
    assert(!c->protocol_list);
    c->protocol_list=malloc(sizeof(tuya_protocol_handle_t));
    *c->protocol_list=(tuya_protocol_handle_t){NULL,id,cb,entry};
    registrations++;
    return 0;
}
static int recv_ai(void *root){ delivered++;return 0; }
"""
        code += src[src.index("typedef struct {"):src.index("OPERATE_RET mqc_app_unregister_cb(")]
        code += r"""
int main(void){
    assert(!mqc_app_register_cb(9000,recv_ai));
    for(int i=0;i<100;i++){
        free(client.mqctx.protocol_list);client.mqctx.protocol_list=NULL;
        failures=1;assert(mqc_app_restore_callbacks()==-3);
        failures=0;assert(!mqc_app_restore_callbacks());
        assert(!mqc_app_restore_callbacks());
        tuya_protocol_handle_t *p=client.mqctx.protocol_list;
        assert(p->id==9000 && !p->next && g_mqc_protocol_count==1);
        p->cb(&(tuya_protocol_event_t){9000,p->user_data,NULL});
    }
    free(client.mqctx.protocol_list);
    assert(delivered==100 && registrations==101);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "rebind"
            subprocess.run(["cc", "-std=c11", "-x", "c", "-", "-o", exe], input=code, text=True, check=True)
            subprocess.run([exe], check=True, timeout=3)
