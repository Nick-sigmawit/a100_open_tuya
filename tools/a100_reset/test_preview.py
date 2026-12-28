"""Exercise A100 preview priority and HTTP connection lifetime with mock TLS and storage."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class PreviewTests(unittest.TestCase):
    def test_preview_and_connection(self):
        s = (ROOT / "apps/tuya.ai/your_chat_bot/src/a100_media.c").read_text()
        code = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <assert.h>
#include "a100_media.h"
#define A100_ROLE_COUNT 4
#define A100_ROLE_NONE 255
typedef int MUTEX_HANDLE,THREAD_HANDLE;
typedef FILE *TUYA_FILE;
typedef void *tuya_transporter_t;
typedef struct {char *ca_cert,*hostname;int ca_cert_size,port,mode,verify;} tuya_tls_config_t;
#define tal_mutex_lock(x) ((void)0)
#define tal_mutex_unlock(x) ((void)0)
#define PR_NOTICE(...)
#define PR_WARN(...)
#include <unistd.h>
#define tkl_faccess access
#define tkl_fclose fclose
#define tkl_fread(p,n,f) fread(p,1,n,f)
static int tkl_fgetsize(const char *path) {
    FILE *f=fopen(path,"rb");assert(f);fseek(f,0,SEEK_END);int n=ftell(f);fclose(f);return n;
}
a100_media_t *a100_media_decode(uint8_t *data,unsigned size,bool validate) {
    static a100_media_t image;
    assert(size==3&&!memcmp(data,"abc",3));free(data);return &image;
}
#define tkl_fopen fopen
#define tal_system_sleep(ms) (ticks+=(ms))
#define tkl_fwrite(p,n,f) fwrite(p,1,n,f)
#define tal_psram_malloc malloc
#define tal_psram_free free
#define core_free free
#define a100_idle_activity() ((void)0)
#define a100_volume_in_chat() false
#define TUYA_TLS_SERVER_CERT_MODE 1
#define tuya_transporter_create(a,b) malloc(1)
#define tuya_transporter_destroy free
#define tuya_transporter_close(n) ((void)0)
#define tuya_transporter_ctrl(a,b,c) (!(c)->verify)
#define tuya_transporter_connect(...) (++connections,0)
#define tal_system_get_millisecond() ticks
#define bk_vfs_statfs(a,b) (-1)
struct statfs {unsigned f_bsize,f_blocks,f_bavail;};
static int connections, stale, closing, writes;
static unsigned ticks=500;
static int tuya_iotdns_query_domain_certs(char *url,uint8_t **p,uint16_t *n){
    *p=malloc(1);*n=1;return 0;
}
static int tuya_transporter_write(void *net,uint8_t *buf,int len,int t){
    assert(strstr((char*)buf,"Connection: keep-alive"));writes++;
    if(stale){stale=0;return -1;}
    return len;
}
static int tuya_transporter_read(void *net,uint8_t *buf,int len,int t){
    return snprintf((char*)buf,len,"HTTP/1.1 200 OK\r\nContent-Length: 3\r\n%s\r\nabc",
                    closing?"Connection: close\r\n":"");
}
"""
        code += s[s.index("#define TEMP"):s.index("static int display_asset")]
        code += s[s.index("static int display_asset"):s.index("static void invalidate")]
        code += "static void invalidate(void) {}\n"
        code += s[s.index("static bool valid("):s.index("static bool capacity_pending")]
        code += s[s.index("static bool resolve("):s.index("static void process(")]
        code += r"""
int main(void){
    asset_t list[ITEMS]={0};assets=list;
    active=3;wanted=MEDIA_PREVIEW;
    assert(!a100_preview_configured(0));
    strcpy(list[0].wanted.token,"1_a.png");
    assert(a100_preview_configured(0)&&relevant(0));
    for(int i=0;i<ITEMS;i++){
        strcpy(list[i].wanted.token,"1_a.gif");
        list[i].pending=true;
    }
    assert(!relevant(0)&&relevant(1)&&!relevant(3));
    assert(choose(true,ticks)==1);
    list[1].pending=false;
    assert(choose(true,ticks)==19);
    list[19].pending=false;
    assert(choose(true,ticks)==7);
    wanted=MEDIA_HOME;
    assert(choose(false,ticks)==-1);
    record_t key=list[1].wanted;
    assert(fetch(1,0,&key,false)&&connections==1);
    assert(fetch(1,0,&key,false)&&connections==1);
    for(int j=0;j<ITEMS;j++) list[j].file=j;
    assert(probe(7,&key)==CACHE_ABSENT);
    assert(!rename(TEMP,"s1_1.bin"));
    assert(probe(7,&key)==CACHE_HIT);
    strcpy(list[7].wanted.id,"different");
    assert(probe(7,&list[7].wanted)==CACHE_CHANGED);
    assert(locate(1,&list[1])==CACHE_HIT && list[1].file==7 && list[7].file==1);
    assert(list[7].scan && !list[7].pending);
    assert(!rename("s1_1.bin",TEMP));
    bool exact=false;
    assert(load_image(TEMP,&key,true,&exact)&&exact);
    assert(tkl_fgetsize(TEMP)==sizeof(key)+3+sizeof(key.checksum));
    FILE *out=fopen(TEMP,"wb");assert(out);
    fwrite(&key,1,sizeof(key),out);fwrite("abc",1,3,out);fclose(out);
    assert(load_image(TEMP,&key,true,&exact)&&exact);
    assert(!rename(TEMP,"s0_1.bin"));
    assert(probe(1,&key)==CACHE_HIT);
    assert(!rename("s0_1.bin",TEMP));
    out=fopen(TEMP,"ab");fwrite("oops",1,4,out);fclose(out);
    assert(!load_image(TEMP,&key,true,&exact));
    assert(!rename(TEMP,"s0_1.bin"));
    assert(probe(1,&key)==CACHE_BAD);
    stale=1;
    assert(fetch(1,0,&key,false)&&connections==2&&writes==4);
    a100_media_recheck_on_pair();
    assert(choose(false,ticks)==7 && list[7].scan && recheck_on_pair);
    list[7].scan=false;  // finish the local check left by the slot swap
    assert(choose(false,ticks)==-1 && recheck_on_pair);
    assert(choose(true,ticks)==-1 && !recheck_on_pair);
    assert(list[1].scan && !list[1].pending && choose(true,ticks+500)==19);  // home prioritizes active slot 3
    ticks+=3100;closing=1;
    assert(fetch(1,0,&key,false)&&connections==3&&!cdn_net&&!cdn_cert);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "preview"
            subprocess.run(["cc", "-std=c11", "-I", ROOT / "src/components/ai/ai_ui/include",
                            "-DROOT=\".\"", "-x", "c", "-", "-o", binary],
                           input=code, text=True, check=True)
            subprocess.run([binary], cwd=tmp, check=True, timeout=3)

