"""Host checks for the actual R3 A100 home and network display helpers."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class HomeNetworkTests(unittest.TestCase):
    def test_home_states(self):
        root = Path(__file__).resolve().parents[2]
        source = (root / "src/components/ai/ai_ui/src/guided_wechat/a100_ui.c").read_text()

        def section(start, end):
            pos = source.index(start)
            return source[pos:source.index(end, pos)]

        code = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
typedef struct {bool activated,link_up,cloud_online;} guided_wechat_device_state_t;
typedef struct {int hidden,y,opacity,color,height;char text[96];} lv_obj_t;
typedef struct {int tm_hour,tm_min,tm_mon,tm_mday;} POSIX_TM_S;
typedef struct {int dummy;} lv_indev_t,lv_timer_t;
typedef int lv_image_dsc_t;
enum { HOME, QUICK, ROLE, TALK, OPRT_OK=0, LV_OBJ_FLAG_HIDDEN=1, LV_INDEV_TYPE_POINTER=1 };
static bool low_power_screen, low_charge_cancel;
enum { POWER=99 };
static struct {lv_obj_t *layer,*caption,*seconds;struct {void *data;} image;} protection;
static int created,deleted;
#define lv_obj_delete(o) (++deleted)
#define lv_image_cache_drop(...) ((void)0)
#define tal_psram_free(...) ((void)0)
#define hide_charger() ((void)0)
#define box(...) (++created,widgets+8)
#define lv_obj_set_style_radius(...) ((void)0)
#define lv_obj_set_style_border_width(...) ((void)0)
#define lv_obj_set_style_border_color(...) ((void)0)
#define decode_art(...) false
#define protection_mask(...) ((void)0)
#define lv_obj_set_style_image_recolor(...) ((void)0)
#define lv_obj_set_style_image_recolor_opa(...) ((void)0)
#define lv_image_create(...) (widgets+8)
#define lv_image_set_src(...) ((void)0)
#define lv_obj_center(...) ((void)0)
#define lv_obj_align(...) ((void)0)
#define lv_obj_set_style_text_line_space(...) ((void)0)
#define lv_obj_set_style_text_font(...) ((void)0)
static int current=HOME, rssi=-50, read_fail, language, icon, battery, sync, disconnect, notices;
static unsigned snapshot, signal_level;
static int page(void){return current;}
static lv_obj_t widgets[10], *status_bar=widgets,*clock_text=widgets+1,*date_text=widgets+2,
 *start_button=widgets+3,*start_caption=widgets+4,*wifi_status=widgets+5,*battery_status=widgets+6,
 *warning=widgets+7,*panel=widgets+8;
static struct {lv_obj_t *panel;bool pressed;} ui;
static lv_image_dsc_t icons[]={0,1,2,3,4,5};
static lv_image_dsc_t *wifi_images[]={icons,icons+1,icons+2,icons+3,icons+4,icons+5};
#define TR(zh,en,kr,jp) (language==0?zh:language==1?en:language==2?kr:jp)
#define a100_power_snapshot() snapshot
#define lv_indev_get_next(i) NULL
#define lv_indev_get_type(i) 0
#define lv_indev_get_read_timer(i) NULL
#define lv_timer_set_period(i,p) ((void)0)
#define lv_obj_add_flag(o,f) ((o)->hidden=1)
#define lv_obj_remove_flag(o,f) ((o)->hidden=0)
#define lv_obj_get_style_height(o,f) ((o)->height)
#define lv_obj_set_height(o,h) ((o)->height=(h))
#define lv_obj_get_style_y(o,f) ((o)->y)
#define lv_obj_set_y(o,pos) ((o)->y=(pos))
#define LV_OPA_TRANSP 0
#define LV_OPA_COVER 255
#define WHITE 0xffffff
typedef int lv_opa_t,lv_color_t;
#define lv_color_hex(c) (c)
#define lv_color_eq(a,b) ((a)==(b))
#define lv_obj_get_style_bg_opa(o,f) ((o)->opacity)
#define lv_obj_set_style_bg_opa(o,v,f) ((o)->opacity=(v))
#define lv_obj_get_style_text_color(o,f) ((o)->color)
#define lv_obj_set_style_text_color(o,v,f) ((o)->color=(v))
#define active_language language
#define A100_KR 2
#define A100_CN 0
typedef struct {bool is_placeholder;} lv_font_glyph_dsc_t;
static unsigned missing=0xc6d4;
#define lv_font_get_glyph_dsc(font,g,code,n) ((code)!=missing)
#define lv_obj_get_child(o,n) (o)
#define lv_label_get_text(o) ((o)->text)
#define lv_label_set_text(o,t) strcpy((o)->text,t)
#define tal_time_check_time_sync() (!sync)
#define tal_time_get_local_time_custom(n,t) ((t)->tm_hour=12,(t)->tm_min=34,(t)->tm_mon=11,(t)->tm_mday=28,0)
#define status_icon(o,img) (icon=*(img))
#define update_battery_icon(o,s) (++battery)
#define image_at(...) (++disconnect)
#define label(p,msg,...) (strcpy(panel->text,msg),++notices)
static int tal_wifi_station_get_conn_ap_rssi(int8_t *out){*out=rssi;return read_fail;}
"""
        code += section("static unsigned wifi_level(", "extern unsigned a100_power_snapshot")
        code += section("static bool empty_home, chat_tap;", "enum { START_X")
        self.assertNotIn('"--:--"', source)
        self.assertNotIn('"--/--"', source)
        frame = section("role_widget = full_frame(ui.panel, image, &role_descriptor);", "next_frame = lv_tick_get() + 100;")
        self.assertIn("home_frame_visible = true;", frame)
        self.assertIn("update_warning(a100_power_snapshot());", frame)
        code += section("static void set_status_text(", "static void protection_mask(")
        code += """
#undef label
#define label(o,t,w,...) (widgets+((w)==248?8:9))
"""
        self.assertIn("lv_image_create(protection.layer)", source)
        self.assertIn("lv_obj_set_style_image_recolor(icon, lv_color_hex(0xff3b30)", source)
        self.assertIn("lv_obj_set_style_border_color(ring, lv_color_hex(CHARGE_GREEN)", source)
        code += section("static void update_protection(", "static void quick_wifi(")
        code += section("enum { START_X", "static const lv_image_dsc_t *const wifi_images")
        code += section("static bool in_chat_button(", "static void tap(int x, int y)")
        code += r"""
int main(void){
    empty_home=true;sync=1;
    guided_wechat_device_state_t net={0};
    for(language=0;language<4;language++){
        net.activated=false;net.link_up=true;net.cloud_online=true;
        home_network=home_connection(&net);signal_level=wifi_level(&net);status_update();
        assert(icon==0 && clock_text->hidden && date_text->hidden && start_button->hidden && !chat_available());
        int before=disconnect;show_connection_issue();assert(disconnect==before+1);
        net.activated=true;net.link_up=false;
        home_network=home_connection(&net);signal_level=wifi_level(&net);status_update();
        assert(icon==1 && !clock_text->hidden && !date_text->hidden && chat_available());
        assert(!strcmp(clock_text->text,"12:34"));show_connection_issue();assert(disconnect==before+2);
        net.link_up=true;net.cloud_online=false;home_network=home_connection(&net);
        int values[]={-80,-70,-69,-60,-59,-50,-49};
        int levels[]={2,3,3,4,4,5,5};
        for(int i=0;i<7;i++){
            rssi=values[i];signal_level=wifi_level(&net);status_update();
            assert(icon==levels[i] && chat_available() && !start_button->hidden);
        }
        read_fail=1;assert(wifi_level(&net)==2);read_fail=0;
        show_connection_issue();assert(notices==language+1 && panel->text[0]);
        net.cloud_online=true;home_network=home_connection(&net);status_update();
        assert(chat_available() && !start_button->hidden && home_network==HOME_ONLINE);
        const char *dates[]={"12月28日","12/28","12/28","12月28日"};
        assert(!strcmp(date_text->text,dates[language]));
        if(language==2){
            missing=0;status_update();assert(!strcmp(date_text->text,"12월 28일"));
            missing=0xc77c;status_update();assert(!strcmp(date_text->text,"12/28"));
            missing=0xc6d4;
        }
        sync=0;status_update();assert(clock_text->hidden && date_text->hidden && !start_button->hidden);
        sync=1;status_update();assert(!clock_text->hidden && !date_text->hidden);
        assert(!strcmp(clock_text->text,"12:34") && !strcmp(date_text->text,dates[language]));
        empty_home=false;status_update();assert(status_bar->hidden && !chat_available());empty_home=true;
        assert(in_chat_button(180,238) && in_chat_button(180,287) && !in_chat_button(180,290));
        for(int pct=11;pct>=4;pct--){
            snapshot=(pct+1)|(1u<<8);status_update();
            assert(warning->hidden==(pct>10 || pct<5));
            if(pct<=10 && pct>=5)assert(warning->y==290 && warning->height==54 && (!!strchr(warning->text,10)==(language!=0)) && !warning->opacity && warning->color==0xff8000);
        }
        snapshot|=(5u<<16);status_update();assert(warning->hidden);
        for(int second=5;second>0;--second){
            update_protection(5u|(1u<<8)|((unsigned)second<<16));
            assert(protection.layer && protection.seconds->text[0]==48+second);
            assert(created==language+1);
        }
        assert(protection.caption->text[0]);
        update_protection(5u|(2u<<8));
        assert(!protection.layer && deleted==language+1 && low_charge_cancel);
        for(int mode=0;mode<3;mode++){
            empty_home=mode==0;current=HOME;snapshot=11u|(1u<<8);
            home_frame_visible=false;
            update_warning(snapshot);assert(warning->hidden==(mode!=0));
            home_frame_visible=mode!=0;
            update_warning(snapshot);assert(!warning->hidden);
            current=ROLE;home_frame_visible=false;update_warning(snapshot);assert(warning->hidden);
            status_update();assert(warning->hidden);
            current=HOME;update_warning(snapshot);assert(warning->hidden==(mode!=0));
            home_frame_visible=mode!=0;update_warning(snapshot);assert(!warning->hidden);
            current=TALK;update_warning(snapshot);assert(warning->hidden);
            snapshot=5u|(1u<<8)|(5u<<16);update_warning(snapshot);
            assert(warning->hidden);
            current=HOME;snapshot=11u|(2u<<8);update_warning(snapshot);assert(warning->hidden);
        }
        empty_home=true;
        snapshot=5u|(2u<<8);status_update();assert(warning->hidden);
        snapshot=5u|(3u<<8);status_update();assert(warning->hidden);
        current=HOME;snapshot=11u|(1u<<8);status_update();assert(!warning->hidden);
        current=QUICK;update_warning(snapshot);assert(warning->hidden);
        status_update();assert(warning->hidden);
        current=HOME;status_update();assert(!warning->hidden);
        snapshot=0;status_update();assert(warning->hidden);
        current=QUICK;status_update();assert(!chat_available());current=HOME;
    }
    assert(battery>0);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "home"
            subprocess.run(["cc", "-std=c11", "-Werror", "-x", "c", "-", "-o", exe],
                           input=code, text=True, check=True)
            subprocess.run([exe], check=True)

