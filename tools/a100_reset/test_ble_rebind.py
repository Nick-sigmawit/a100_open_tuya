"""Run the A100 BLE recovery policy and GAP events with a queued host adapter."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class RebindTests(unittest.TestCase):
    def test_rebind(self):
        root = Path(__file__).resolve().parents[2]
        src = (root / "tuyaopen-core/iot-core/ble/ble_mgr.c").read_text()
        wifi = (root / "src/system/netmgr/src/netconn_wifi.c").read_text()
        code = r"""
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <assert.h>
#define A100_BLE_REBIND 1
#define OPRT_OK 0
#define PR_NOTICE(...) ((void)0)
#define PR_WARN(...) ((void)0)
#define PR_ERR(...) ((void)0)
#define PR_TRACE(...) ((void)0)
#define WORKQ_HIGHTPRI 1
#define CORE_BLE_STACK_INIT 1
#define CORE_BLE_EVT_PERIPHERAL_CONNECT 2
#define CORE_BLE_EVT_DISCONNECT 3
#define CORE_BLE_EVT_WRITE_REQ 4
typedef struct { unsigned conn_handle; } peer_t; typedef peer_t CORE_BLE_PEER_INFO_T;
typedef struct {
    int type;
    struct { int init; struct { int result; peer_t peer; } connect;
             struct { int reason; peer_t peer; } disconnect; } ble_event;
} CORE_BLE_EVT_PARAMS_T;
typedef struct {
    void *adv_mutex;
    bool *is_bound, is_paired, is_advertising;
    peer_t peer_info;
    unsigned adv_len,rsp_len,recv_sn,send_sn,last_active_ms,iot_online_ms;
    uint8_t adv_data[8],rsp_data[8],pair_rand[6];
} tuya_ble_mgr_t;
static bool bound,radio,changed,locked,gate;
static int starts,stops,disconnects,fail_start,fail_disconnect,clears;
static tuya_ble_mgr_t manager={.adv_mutex=&bound,.is_bound=&bound};
static tuya_ble_mgr_t *s_ble_mgr=&manager;
typedef struct { uint8_t *p_data; unsigned len; } CORE_BLE_DATA_T;
typedef int CORE_BLE_ADV_PARAMS_T;
#define DEFAULT_ADV_PARAMS(...) 1
#define core_system_get_millisecond() 0
#define core_sw_timer_start(...) ((void)0)
#define core_sw_timer_stop(...) ((void)0)
#define ble_channel_reset_rx() ((void)0)
#define tuya_iot_is_connected() false
#define ble_event_msg_free(d) ((void)0)
#define core_mutex_lock(x) do {assert(!locked); locked=true;}while(0)
#define core_mutex_unlock(x) do {assert(locked); locked=false;}while(0)
#define tal_mutex_lock(x) do {assert(!gate); gate=true;}while(0)
#define tal_mutex_unlock(x) do {assert(gate); gate=false;}while(0)
#define netmgr_conn_set(...) (++clears,0)
typedef int MUTEX_HANDLE;
static void (*queued)(void *);
static int core_workq_schedule(int q,void (*fn)(void *),void *d){queued=fn;return 0;}
static void run(void){assert(queued);void (*fn)(void *)=queued;queued=NULL;fn(NULL);assert(!locked);}
static int ble_gap_adv_active(void){return radio;}
static int ble_adv_set(tuya_ble_mgr_t *b,bool *c){*c=changed;changed=false;return 0;}
static int core_ble_disconnect(peer_t p){assert(p.conn_handle==7);disconnects++;return fail_disconnect;}
static int core_ble_advertising_stop(void){stops++;radio=false;return 0;}
static int core_ble_advertising_data_set(CORE_BLE_DATA_T *a,CORE_BLE_DATA_T *b){return 0;}
static int core_ble_advertising_start(int *p){starts++;radio=!fail_start;return fail_start;}
"""
        code += src[src.index("static unsigned incoming_link;"):src.index("#endif\n\nstatic void ble_adv_update")]
        code += wifi[wifi.index("static MUTEX_HANDLE rebind_gate;"):wifi.index("#endif",wifi.index("static MUTEX_HANDLE rebind_gate;"))]
        code += """
static void ble_adv_update(tuya_ble_mgr_t *b){if(rebind.pending)rebind_kick();}
"""
        code += src[src.index("static void core_ble_event_callback(void *data)"):src.index("    case CORE_BLE_EVT_WRITE_REQ: {",src.index("static void core_ble_event_callback(void *data)"))]
        code += """
    default: break;
    }
}
static void event(bool connect,unsigned handle){
    CORE_BLE_EVT_PARAMS_T msg={0};
    if(connect){
        msg.type=CORE_BLE_EVT_PERIPHERAL_CONNECT;
        msg.ble_event.connect.peer.conn_handle=handle;
        incoming_link++;
        radio=false;
    }else{
        msg.type=CORE_BLE_EVT_DISCONNECT;
        msg.ble_event.disconnect.peer.conn_handle=handle;
    }
    core_ble_event_callback(&msg);
}
static void inactive(void){
    a100_ble_rebind_begin(false);
    a100_wifi_rebind_if_idle();
    a100_ble_rebind_finish();
    run();
}
int main(void){
    rebind_gate=1;
    // An activated offline peer must be released only after the new bind is ready.
    bound=true;event(true,7);manager.is_paired=true;
    a100_ble_rebind_begin(true);a100_ble_netcfg_state(false);
    bound=false;a100_ble_rebind_finish();assert(!queued);
    a100_ble_netcfg_state(true);ble_adv_update(&manager);run();
    assert(disconnects==1 && !starts && !radio);
    rebind_kick();run();assert(disconnects==1 && !starts);
    event(false,8);assert(rebind.connected && !queued);
    event(false,7);run();assert(starts==1 && radio && !rebind.pending);
    // No visible advertising despite the stale SDK flag.
    radio=false;inactive();assert(clears==1 && starts==2 && radio);
    inactive();assert(clears==2 && starts==2 && !stops);
    // Reused handle, fresh connection, and a queued token handoff.
    a100_ble_rebind_begin(false);a100_ble_rebind_finish();
    event(true,7);run();assert(disconnects==1 && starts==2);
    inactive();assert(clears==2 && disconnects==1);
    a100_ble_netcfg_state(false);a100_ble_rebind_begin(false);
    a100_wifi_rebind_if_idle();a100_ble_rebind_finish();
    assert(!queued && clears==2 && disconnects==1);
    event(false,7);a100_ble_netcfg_state(true);
    fail_start=1;inactive();rebind_kick();run();rebind_kick();run();rebind_kick();run();
    assert(starts==5 && !rebind.pending && !radio);
    fail_start=0;inactive();assert(starts==6 && radio);
    // A connection delivered to the GAP callback before the worker is protected.
    a100_ble_rebind_begin(false);incoming_link++;
    a100_wifi_rebind_if_idle();a100_ble_rebind_finish();run();
    assert(clears==4 && disconnects==1 && starts==6);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "rebind"
            subprocess.run(["cc", "-std=c11", "-Werror", "-x", "c", "-", "-o", exe],
                           input=code, text=True, check=True)
            subprocess.run([exe], cwd=tmp, check=True, timeout=5)

