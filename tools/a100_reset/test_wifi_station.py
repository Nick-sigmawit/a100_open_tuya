"""Exercise the real STA policy and lwIP synchronization without hardware."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class StationAddress(unittest.TestCase):
    def test_vif_mask_and_scan_rejection(self):
        root = Path(__file__).resolve().parents[2]
        platform = root / "platform/T5AI"
        cp = platform / "t5_os/cp/components/bk_wifi/src"
        driver = (cp / "rw_msg_tx.c").read_text()
        mask = driver[driver.index("static bool a100_vif_matches"):driver.index("int rw_msg_send_add_if(")]
        adapter = (platform / "tuyaos/tuyaos_adapter/src/driver/tkl_wifi.c").read_text()
        code = r"""
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#include <string.h>
""" + mask + r"""
static int waits, releases, result;
#define BK_OK 0
#define bk_wifi_scan_start(...) result
#define tkl_semaphore_wait(...) (++waits,0)
#define tkl_semaphore_release(...) (++releases)
static int scan(void){
    int ret;
    void *scanHandle=(void*)1;
""" + adapter[adapter.index("    ret = bk_wifi_scan_start(NULL);"):adapter.index("    if (ret !=  OPRT_OK)", adapter.index("    ret = bk_wifi_scan_start(NULL);"))] + r"""
    assert(!scanHandle);
    return ret;
}
int main(void){
    uint8_t a[]={2,1,2,3,4,4}, b[]={2,1,2,3,4,5}, c[]={2,1,2,3,4,6};
    uint8_t factory[]={0xc8,0x47,0x8c,0,0,0x19};
    uint8_t native[]={0xc8,0x47,0x8c,0,0,0x18};
    assert(a100_vif_matches(native,factory,0,0x100));
    assert(!a100_vif_matches(a,factory,0,0x100));
    assert(a100_vif_matches(a,b,0,0x100));
    assert(!a100_vif_matches(a,c,0,0x100));
    assert((a[5]^1)==b[5] && (b[5]^1)==a[5]);
    for(int bit=0;bit<48;bit++){
        memcpy(c,a,6);c[bit/8]^=1u<<(bit%8);
        assert(a100_vif_matches(a,c,0,0x100)==(bit==40));
    }
    result=-1;assert(scan()==-1 && !waits && releases==1);
    result=0;assert(scan()==0 && waits==1 && releases==2);
}
"""
        self.assertEqual(adapter.count("if (ret == BK_OK) ret = tkl_semaphore_wait(scanHandle"), 2)
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "vif"
            subprocess.run(["cc", "-std=c11", "-Werror", "-x", "c", "-", "-o", exe],
                           input=code, text=True, check=True)
            subprocess.run([exe], check=True, cwd=tmp)

    def test_station_address(self):
        root = Path(__file__).resolve().parents[2]
        netmgr = (root / "src/system/netmgr/src/netconn_wifi.c").read_text()
        begin = netmgr.index("    case NETCONN_WIFI_MSG_CONNECT:")
        end = netmgr.index("    case NETCONN_WIFI_MSG_DISCONNECT:", begin)
        connect = r"""
#include <stdint.h>
#include <assert.h>
typedef int OPERATE_RET;
enum {OPRT_OK, WSS_IDLE, WSS_CONN_FAIL, NETCONN_WIFI_CONN_CHECK, NETCONN_WIFI_CONN_REDAY,
      NETMGR_LINK_DOWN, ACTION_BEFORE, ACTION_AFTER, NETCFG_ERR_CANT_CONN_AP};
static int timer,awake,reported,result;
#define PR_DEBUG(...)
#define PR_ERR(...)
#define tal_wifi_station_disconnect()
#define tal_sw_timer_start(...) (timer=1)
#define tal_sw_timer_stop(...) (timer=0)
#define tal_system_get_millisecond() 1
#define tal_wifi_set_work_mode(...)
#define tal_wifi_station_connect(...) result
#define tuya_dev_evt_notify(e,a,p) (awake+=((a)==ACTION_BEFORE?1:-1))
#define netcfg_stat_set(stage,err) (reported=err)
static struct {
    struct {int conn_fail_seq,conn_fail_stat,conn_start_ms,stat;} conn;
    struct {int status;void (*event_cb)(int,int);} base;
} state, *wifi=&state;
#define NETCONN_WIFI 1
int main(void){
    for(result=0;result>=-1;result--){
        switch(1){
        case 1: {
""" + netmgr[begin:end].split("\n", 1)[1] + r"""
        }}
        assert(timer==!result && awake==!result);
        assert(wifi->conn.stat==(result?NETCONN_WIFI_CONN_REDAY:NETCONN_WIFI_CONN_CHECK));
        assert(wifi->conn.conn_fail_seq==!!result);
        assert(reported==(result?NETCFG_ERR_CANT_CONN_AP:0));
        awake=0;
    }
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "connect"
            subprocess.run(["cc", "-std=c11", "-Werror", "-x", "c", "-", "-o", exe],
                           input=connect, text=True, check=True)
            subprocess.run([exe], check=True, cwd=tmp)

    def test_station_lifecycle(self):
        root = Path(__file__).resolve().parents[2]
        platform = root / "platform/T5AI"
        adapter = (platform / "tuyaos/tuyaos_adapter/src/driver/tkl_wifi.c").read_text()
        ap = platform / "t5_os/ap/components"
        cp = platform / "t5_os/cp/components"
        net = (ap / "lwip_intf_v2_1/lwip-2.1.2/port/net.c").read_text()
        mac = (cp / "bk_system/mac.c").read_text()
        driver = (ap / "bk_wifi/src/wifi_api.c").read_text()
        for name in ("bk_wifi_sta_set_config", "bk_wifi_sta_start", "bk_wifi_sta_connect", "bk_wifi_ap_start"):
            body = driver.split("bk_err_t " + name + "(", 1)[1].split("}", 1)[0]
            check = "a100_wifi_prepare_ap()" if name == "bk_wifi_ap_start" else "a100_wifi_prepare()"
            self.assertIn(check, body)
        self.assertNotIn("a100_sta_mac", mac)
        self.assertNotIn("a100_wifi_apply_sta_mac", adapter + driver)
        self.assertIn("os_memcpy(mac, s_base_mac, BK_MAC_ADDR_LEN);", mac.split("case MAC_TYPE_BLUETOOTH:")[1])
        code = r"""
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <assert.h>
#define BK_OK 0
#define BK_FAIL -1
#define BK_MAC_ADDR_LEN 6
#define os_memcpy memcpy
#define bk_printf(...) ((void)0)
typedef int bk_err_t, err_t;
enum {ERR_OK=0,ERR_IF=-1,ERR_USE=-2};
struct tcpip_api_call_data {int dummy;};
struct netif {struct netif *next;uint8_t hwaddr[6];int hwaddr_len,up;};
static struct {struct netif netif;int ipaddr;} g_mlan;
static struct netif *netif_list=&g_mlan.netif;
#define netif_is_up(n) ((n)->up)
#define tcpip_api_call(f,p) f(p)
static uint8_t s_base_mac[6]={0xc8,0x47,0x8c,0,0,0x18};
static bool s_mac_inited=true;
#define mac_init() assert(0)
#define BK_ERR_INVALID_MAC_TYPE -1
typedef enum {MAC_TYPE_BASE,MAC_TYPE_AP,MAC_TYPE_STA,MAC_TYPE_BLUETOOTH} mac_type_t;
static int fault,reads,adds;
#define LWIP_LOGI(...) ((void)0)
#define ip_addr_set_ip4_u32(a,b) ((void)0)
#define netif_add(n,...) mock_add(n)
static void netif_remove(struct netif *n){netif_list=n->next;n->up=0;}
static struct netif *mock_add(struct netif *n){
    adds++;
    if(fault==9)return NULL;
    n->next=netif_list;netif_list=n;
    n->hwaddr_len=fault==10?5:6;
    if(fault==11)n->hwaddr[5]++;
    return n;
}
"""
        code += mac[mac.index("bk_err_t bk_get_mac("):mac.index("bk_err_t bk_set_base_mac(")]
        code += net[net.index("enum a100_sta_op {"):net.index("int host_wlan_add_netif(")]
        code += r"""
static int bk_wifi_sta_get_mac(uint8_t *out){
    ++reads;
    if(fault==1)return -1;
    return bk_get_mac(out,MAC_TYPE_STA);
}
"""
        code += adapter[adapter.index("static bool a100_blank("):adapter.index("#endif",adapter.index("static bool a100_blank("))]
        code += r"""
int main(int argc,char **argv){
    fault=argv[1][0]-'0';
    struct netif *sta=netif_list;
    uint8_t expected[6],ap[6],ble[6];
    if(fault==2)sta->up=1;
    if(fault==3)netif_list=NULL;
    if(fault==4)s_base_mac[0]=0x01;
    if(fault==5)memset(s_base_mac,0,6);
    if(fault==6)memset(s_base_mac,255,6);
    if(fault==7)s_base_mac[5]=0x19;
    memcpy(expected,s_base_mac,6);
    if(fault==8){sta->up=1;memcpy(sta->hwaddr,expected,6);sta->hwaddr_len=6;}
    if(fault==0||fault>=7){
        assert(a100_wifi_prepare_ap()==0);
        assert(a100_wifi_prepare()==0);
        assert(!memcmp(sta->hwaddr,expected,6) && sta->hwaddr_len==6);
        assert(!bk_get_mac(ap,MAC_TYPE_AP) && !bk_get_mac(ble,MAC_TYPE_BLUETOOTH));
        assert(!memcmp(ap,expected,5) && ap[5]==(expected[5]^1));
        assert(!memcmp(ble,expected,5) && ble[5]==expected[5]+1);
        sta->up=1;
        assert(a100_wifi_prepare()==0);
        if(fault>=9){
            struct netif other={0};
            for(int round=0;round<2;round++){
                assert(a100_sta_call(NULL,STA_REMOVE)==0);
                assert(a100_sta_call(NULL,STA_REMOVE)==0);
                assert(!netif_list);
                if(fault==12){
                    memcpy(other.hwaddr,expected,6);other.hwaddr_len=6;
                    netif_list=&other;
                }
                if(fault!=12 && !round){
                    assert(a100_wifi_prepare_ap()==0 && !netif_list && !adds);
                }
                if(fault<13){
                    assert(a100_wifi_prepare()!=0);
                    int previous=reads;
                    assert(a100_wifi_prepare_ap()!=0 && reads==previous);
                    assert(adds==(fault!=12));
                    return 0;
                }
                assert(a100_wifi_prepare()==0 && netif_list==sta);
                assert(a100_wifi_prepare()==0 && adds==round+1);
                sta->up=1;
                assert(a100_wifi_prepare()==0);
            }
        }
        if(fault==0){
            assert(s_base_mac[0]==0xc8 && s_base_mac[5]==0x18);
            sta->hwaddr[5]++;
            assert(a100_wifi_prepare()!=0 && sta->hwaddr[5]==0x19);
        }
    }else{
        assert(a100_wifi_prepare()!=0);
        int previous=reads;fault=0;
        assert(a100_wifi_prepare()!=0 && previous==reads);
        assert(!sta->hwaddr_len);
    }
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "station"
            subprocess.run(["cc", "-std=c11", "-Werror", "-x", "c", "-", "-o", exe],
                           input=code, text=True, check=True)
            for scenario in range(14):
                subprocess.run([exe, chr(48 + scenario)], check=True, cwd=tmp)

