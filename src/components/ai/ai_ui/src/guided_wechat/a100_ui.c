/* A100 360x360 home and setup pages. Widget changes run on the LVGL timer. */
#include "tuya_cloud_types.h"
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
#include "tal_api.h"
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "lv_vendor.h"
#include "ai_ui_manage.h"
#include "ai_ui_icon_font.h"
#include "guided_wechat_locale.h"
#include "guided_wechat_state.h"
#include "a100_ui.h"

#include "a100_images.h"
#include "tdl_display_manage.h"
#include "netmgr.h"
#include "tal_wifi.h"

#define TR guided_wechat_tr
#define WHITE 0xffffff
#define SLATE 0x2b313a
#define YELLOW 0xf9cd6e

typedef enum { HOME, SETTINGS, QUICK, GUIDE, ABOUT,
               ROLE, PLAY, SYSTEM, LANGUAGE, TALK, POWER, CHEER, PICTURES, ANIMATIONS, CHAT_MODE, TIMEOUT, RESET_CONFIRM, NO_NETWORK } page_t;
static struct {
    lv_obj_t *panel, *toast, *message, *frame, *volume_bar, *volume_text, *about_ip;
    lv_obj_t *wifi_icon, *wifi_text, *battery, *battery_unknown;
    const lv_image_dsc_t *battery_images[7];
    uint8_t percent, charge;
    const lv_image_dsc_t *wifi_images[6];
    page_t pages[5];
    unsigned depth;
    int32_t system_scroll;
    uint8_t cheer_color, cheer_mode, voice_mode;
    char caption[192];
    lv_obj_t *subtitle;
    uint32_t cheer_at;
    uint32_t offline_at, poll_at, toast_at, frame_at;
    int priority;
    bool dirty, online, pressed, animation, autoplay;
    uint8_t chat, brightness, volume, seconds, frame_index;
    lv_point_t origin;
} ui = {.percent = 0xff, .charge = 0xff, .brightness = 50, .autoplay = true, .seconds = 10};

static page_t page(void)
{
    return ui.pages[ui.depth];
}

static void push(page_t next)
{
    if (ui.depth + 1 < sizeof(ui.pages) / sizeof(ui.pages[0])) {
        if (next == SYSTEM) {
            ui.system_scroll = 0;
        }
        ui.pages[++ui.depth] = next;
        ui.dirty = true;
    }
}

static void back(void)
{
    if (ui.depth) {
        if (ui.priority == 1) {
            ui.priority = 0;
            lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
        }
        --ui.depth;
        ui.dirty = true;
    }
}

/* Only the current page owns pixel buffers. Both animation frames remain
 * valid until the page is cleaned, so the timer never allocates memory. */
static lv_image_dsc_t images[18];
static unsigned used;
static const lv_image_dsc_t *frames[2];

static const lv_image_dsc_t *unpack(const a100_art_t *art)
{
    if (used == sizeof(images) / sizeof(images[0])) {
        return NULL;
    }
    size_t count = art->w * art->h;
    uint16_t *dst = tal_psram_malloc(count * sizeof(*dst));
    if (!dst) {
        PR_ERR("A100 artwork allocation failed");
        return NULL;
    }
    lv_image_dsc_t *img = &images[used++];
    *img = (lv_image_dsc_t){
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                   .w = art->w, .h = art->h, .stride = art->w * 2},
        .data_size = count * sizeof(*dst), .data = (uint8_t *)dst,
    };
    const uint16_t *src = art->runs;
    while (count) {
        unsigned tag = *src++;
        size_t n = tag & 0x7fff;
        if (!n || n > count) {
            return NULL;
        }
        if (tag & 0x8000) {
            memcpy(dst, src, n * sizeof(*dst));
            src += n;
        } else {
            uint16_t color = *src++;
            for (size_t i = 0; i < n; ++i) {
                dst[i] = color;
            }
        }
        dst += n;
        count -= n;
    }
    return img;
}

static lv_obj_t *box(lv_obj_t *parent, int w, int h, int y, uint32_t color)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_size(obj, w, h);
    lv_obj_align(obj, LV_ALIGN_TOP_MID, 0, y);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(obj, w == 360 ? 0 : 24, 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return obj;
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, int w, int center_y, uint32_t color)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_style_text_font(obj, ai_ui_get_text_font(), 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(obj, w);
    lv_label_set_text(obj, text);
    lv_obj_align(obj, LV_ALIGN_CENTER, 0, center_y);
    return obj;
}


static lv_obj_t *text_at(const char *str, int y, int width)
{
    lv_obj_t *obj = label(ui.panel, str, width, y - 180, WHITE);
    if (y == 39 || y == 332) {
        lv_obj_set_style_transform_pivot_x(obj, LV_PCT(50), 0);
        lv_obj_set_style_transform_pivot_y(obj, LV_PCT(50), 0);
        lv_obj_set_style_transform_scale(obj, 341, 0);
    }
    return obj;
}

static lv_obj_t *image_at(const a100_art_t *art, int x, int y)
{
    const lv_image_dsc_t *img = unpack(art);
    if (!img) {
        return NULL;
    }
    lv_obj_t *obj = lv_image_create(ui.panel);
    lv_image_set_src(obj, img);
    lv_obj_align(obj, LV_ALIGN_TOP_LEFT, x, y);
    return obj;
}

static void menu(void)
{
    const a100_art_t *icons[] = {&art_ai_talking_eng_alpha, &art_pic_setting_eng_alpha,
                                 &art_system_setting_eng_alpha, &art_about_setting_eng_alpha};
    const char *names[] = {TR("角色选择", "Role"), TR("轮播设置", "Auto Play"),
                           TR("系统", "System"), TR("关于", "About")};
    for (int i = 0; i < 4; ++i) {
        int x = 56 + i % 2 * 132, y = 80 + i / 2 * 110;
        image_at(icons[i], x, y);
        lv_obj_t *caption = label(ui.panel, names[i], 114, 0, 0x161616);
        lv_obj_align(caption, LV_ALIGN_CENTER, x + 58 - 180, y + 71 - 180);
    }
}

static void save_display(void)
{
    a100_display_prefs_t prefs = {ui.brightness, ui.animation, ui.autoplay, ui.seconds};
    ai_ui_notify_action(AI_UI_ACT_SAVE_DISPLAY, (uint8_t *)&prefs, sizeof(prefs));
}

static void load_display(void)
{
    uint8_t *buf = NULL;
    size_t size = 0;
    if (tal_kv_get(A100_DISPLAY_KEY, &buf, &size) == OPRT_OK) {
        if (size == sizeof(a100_display_prefs_t)) {
            a100_display_prefs_t prefs;
            memcpy(&prefs, buf, size);
            if (prefs.brightness >= 5 && prefs.brightness <= 100 && prefs.seconds >= 5 && prefs.seconds <= 60) {
                ui.brightness = prefs.brightness;
                ui.animation = prefs.animation != 0;
                ui.autoplay = prefs.autoplay != 0;
                ui.seconds = prefs.seconds;
            }
        }
        tal_kv_free(buf);
    }
    TDL_DISP_HANDLE_T display = tdl_disp_find_dev(DISPLAY_NAME);
    if (display) {
        tdl_disp_set_brightness(display, ui.brightness);
    }
}

static void slider_event(lv_event_t *event)
{
    lv_obj_t *bar = lv_event_get_target(event);
    lv_obj_t *value = lv_event_get_user_data(event);
    uint8_t v = lv_slider_get_value(bar);
    lv_label_set_text_fmt(value, "%d", v);
    if (bar == ui.volume_bar) {
        if (lv_event_get_code(event) == LV_EVENT_RELEASED) {
            ai_ui_notify_action(AI_UI_ACT_SET_VOLUME, &v, 1);
        }
    } else if (ui.brightness != v) {
        TDL_DISP_HANDLE_T display = tdl_disp_find_dev(DISPLAY_NAME);
        if (display && tdl_disp_set_brightness(display, v) == OPRT_OK) {
            ui.brightness = v;
        }
    }
    if (bar != ui.volume_bar && lv_event_get_code(event) == LV_EVENT_RELEASED) {
        save_display();
    }
}

static lv_obj_t *slider(int y, uint8_t initial, int min, int max, lv_obj_t *value)
{
    lv_obj_t *bar = lv_slider_create(ui.panel);
    lv_obj_set_size(bar, 250, 14);
    lv_obj_align(bar, LV_ALIGN_TOP_MID, -10, y);
    lv_slider_set_range(bar, min, max);
    lv_slider_set_value(bar, initial, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(bar, lv_color_hex(SLATE), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, lv_color_white(), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(bar, lv_color_white(), LV_PART_KNOB);
    lv_obj_set_style_pad_all(bar, 7, LV_PART_KNOB);
    lv_obj_set_ext_click_area(bar, 11);
    lv_obj_set_style_border_width(bar, 1, LV_PART_KNOB);
    lv_obj_set_style_border_color(bar, lv_color_hex(0x999999), LV_PART_KNOB);
    lv_obj_add_event_cb(bar, slider_event, LV_EVENT_VALUE_CHANGED, value);
    lv_obj_add_event_cb(bar, slider_event, LV_EVENT_RELEASED, value);
    return bar;
}

static void quick_wifi(const guided_wechat_device_state_t *net)
{
    if (!ui.wifi_icon) {
        return;
    }
    unsigned level = net->activated ? 1 : 0;
    if (net->link_up) {
        int8_t rssi;
        level = 2;
        if (tal_wifi_station_get_conn_ap_rssi(&rssi) == OPRT_OK) {
            level = rssi >= -50 ? 5 : rssi >= -60 ? 4 : rssi >= -70 ? 3 : 2;
        }
    }
    const char *status = level >= 2 ? TR("WiFi已连接", "Wi-Fi Connected") :
                         level == 1 ? TR("WiFi已断开", "Wi-Fi Disconnected") :
                                      TR("WiFi未配置", "Wi-Fi Not Configured");
    if (ui.wifi_images[level] && lv_image_get_src(ui.wifi_icon) != ui.wifi_images[level]) {
        lv_image_set_src(ui.wifi_icon, ui.wifi_images[level]);
    }
    if (strcmp(lv_label_get_text(ui.wifi_text), status)) {
        lv_label_set_text(ui.wifi_text, status);
    }
}

static void quick_battery(void)
{
    if (!ui.battery) {
        return;
    }
    // DP112 follows TDL_CHG_STATE_E (discharging, charging, full).
    bool unknown = ui.percent > 100 && ui.charge != 1 && ui.charge != 2;
    unsigned level = ui.charge == 1 ? 6 : unknown ? 0 : ui.percent >= 90 ? 5 :
                     ui.percent >= 70 ? 4 : ui.percent >= 50 ? 3 : ui.percent >= 30 ? 2 :
                     ui.percent >= 10 ? 1 : 0;
    if (ui.battery_images[level]) {
        lv_image_set_src(ui.battery, ui.battery_images[level]);
    }
    if (unknown) {
        lv_obj_remove_flag(ui.battery_unknown, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(ui.battery_unknown, LV_OBJ_FLAG_HIDDEN);
    }
}

static void shortcuts(void)
{
    image_at(&art_arrow_alpha, 147, 22);
    for (int i = 0; i < 2; ++i) {
        bool active = i == ui.animation;
        lv_obj_t *btn = box(ui.panel, 120, 52, 64, active ? WHITE : SLATE);
        lv_obj_set_style_radius(btn, 32, 0);
        lv_obj_align(btn, LV_ALIGN_TOP_LEFT, 30 + i * 158, 64);
        label(btn, i ? TR("动画", "Animations") : TR("图片", "Pictures"), 118, 0, active ? 0 : WHITE);
    }
    image_at(&art_brightness_down_alpha, 10, 155);
    image_at(&art_brightness_up_alpha, 314, 153);
    image_at(&art_vol_down_alpha, 10, 222);
    image_at(&art_vol_up_alpha, 314, 218);
    lv_obj_t *light = label(ui.panel, "", LV_SIZE_CONTENT, 0, WHITE);
    lv_obj_align(light, LV_ALIGN_TOP_RIGHT, -60, 122);
    lv_label_set_text_fmt(light, "%d", ui.brightness);
    slider(158, ui.brightness, 5, 100, light);
    ui.volume_text = label(ui.panel, "", LV_SIZE_CONTENT, 0, WHITE);
    lv_obj_align(ui.volume_text, LV_ALIGN_TOP_RIGHT, -60, 185);
    lv_label_set_text_fmt(ui.volume_text, "%d", ui.volume);
    ui.volume_bar = slider(224, ui.volume, 0, 100, ui.volume_text);
    ai_ui_notify_action(AI_UI_ACT_READ_VOLUME, NULL, 0);
    const a100_art_t *icons[] = {&art_wifi_not_config_alpha, &art_wifi_disconnect_alpha,
                                 &art_wifi_connected_1_alpha, &art_wifi_connected_2_alpha,
                                 &art_wifi_connected_3_alpha, &art_wifi_connected_4_alpha};
    for (unsigned i = 0; i < sizeof(icons) / sizeof(icons[0]); ++i) {
        ui.wifi_images[i] = unpack(icons[i]);
    }
    ui.wifi_icon = lv_image_create(ui.panel);
    lv_obj_align(ui.wifi_icon, LV_ALIGN_TOP_LEFT, 90, 280);
    ui.wifi_text = label(ui.panel, "", LV_SIZE_CONTENT, 0, 0xcccccc);
    lv_obj_align(ui.wifi_text, LV_ALIGN_TOP_LEFT, 120, 280);
    guided_wechat_device_state_t net;
    guided_wechat_state_read(&net);
    quick_wifi(&net);

    const a100_art_t *battery_icons[] = {
        &art_bat_level_0_alpha, &art_bat_level_1_alpha, &art_bat_level_2_alpha, &art_bat_level_3_alpha,
        &art_bat_level_4_alpha, &art_bat_level_5_alpha, &art_bat_charging_alpha,
    };
    for (unsigned i = 0; i < sizeof(battery_icons) / sizeof(battery_icons[0]); ++i) {
        ui.battery_images[i] = unpack(battery_icons[i]);
    }
    ui.battery = lv_image_create(ui.panel);
    lv_obj_align(ui.battery, LV_ALIGN_TOP_MID, 0, 320);
    ui.battery_unknown = box(ui.panel, 8, 2, 326, 0x07cd4c);
    quick_battery();
    ai_ui_notify_action(AI_UI_ACT_READ_POWER, NULL, 0);
}

static void conversation(void)
{
    const a100_art_t *first, *second;
    int x = 111, y;
    bool en = guided_wechat_locale_get() == GUIDED_WECHAT_LANG_EN;
    if (ui.chat == 3) {
        image_at(&art_speak_1, 80, 80);
        first = &art_talk_1;
        second = &art_talk_2;
        x = 139;
        y = 172;
    } else if (ui.chat == 2) {
        image_at(&art_think_bg, 85, 80);
        image_at(en ? &art_think_text_en_alpha : &art_think_text_cn_alpha, en ? 98 : 126, 260);
        first = &art_think_eyes_1;
        second = &art_think_eyes_2;
        y = 149;
    } else {
        image_at(&art_listen_bg, 80, 70);
        image_at(en ? &art_listen_text_en_alpha : &art_listen_text_cn_alpha, en ? 85 : 90, 230);
        first = &art_listen_eye_1;
        second = &art_listen_eye_2;
        y = 152;
    }
    if (ui.chat == 2) {
        lv_obj_t *caption = label(ui.panel, ui.caption, 188, 126, 0x333333);
        ui.subtitle = caption;
        lv_label_set_long_mode(caption, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_set_height(caption, ai_ui_get_text_font()->line_height);
    }
    frames[0] = unpack(first);
    frames[1] = unpack(second);
    if (frames[0] && frames[1]) {
        ui.frame = lv_image_create(ui.panel);
        lv_image_set_src(ui.frame, frames[0]);
        lv_obj_align(ui.frame, LV_ALIGN_TOP_LEFT, x, y);
        ui.frame_at = lv_tick_get();
        ui.frame_index = 0;
    }
}

static void refresh_about_ip(void)
{
    if (!ui.about_ip) {
        return;
    }

    NW_IP_S ip = {0};
    netmgr_status_e status = NETMGR_LINK_DOWN;
    const char *value = "No WiFi";
    if (netmgr_conn_get(NETCONN_WIFI, NETCONN_CMD_STATUS, &status) == OPRT_OK &&
        (status == NETMGR_LINK_UP || status == NETMGR_LINK_UP_SWITH) &&
        netmgr_conn_get(NETCONN_WIFI, NETCONN_CMD_IP, &ip) == OPRT_OK &&
        ip.ip[0] && strcmp(ip.ip, "0.0.0.0") != 0) {
        value = ip.ip;
    }
    if (strcmp(lv_label_get_text(ui.about_ip), value) != 0) {
        lv_label_set_text(ui.about_ip, value);
    }
}

static void play_toggle(lv_event_t *event)
{
    ui.autoplay = lv_obj_has_state(lv_event_get_target(event), LV_STATE_CHECKED);
    save_display();
}

static void play_interval(lv_event_t *event)
{
    uint8_t seconds = lv_slider_get_value(lv_event_get_target(event));
    lv_label_set_text_fmt(lv_event_get_user_data(event), "%d", seconds);
    if (lv_event_get_code(event) == LV_EVENT_RELEASED && seconds != ui.seconds) {
        ui.seconds = seconds;
        save_display();
    }
}

static void play_settings(void)
{
    lv_color_t green = lv_color_hex(0x00e266);
    const char *title = TR("轮播设置", "Auto Play");
    text_at(title, 39, 184);
    lv_obj_t *card = box(ui.panel, 280, 70, 98, SLATE);
    lv_obj_set_style_radius(card, 32, 0);
    lv_obj_t *caption = label(card, title, LV_SIZE_CONTENT, 0, WHITE);
    lv_obj_align(caption, LV_ALIGN_LEFT_MID, 16, 0);

    lv_obj_t *toggle = lv_switch_create(card);
    lv_obj_set_size(toggle, 60, 32);
    lv_obj_align(toggle, LV_ALIGN_RIGHT_MID, -30, 0);
    lv_obj_set_style_bg_color(toggle, lv_color_hex(0xcccccc), LV_PART_MAIN);
    lv_obj_set_style_bg_color(toggle, green, LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(toggle, lv_color_white(), LV_PART_KNOB);
    lv_obj_set_ext_click_area(toggle, 10);
    if (ui.autoplay) {
        lv_obj_add_state(toggle, LV_STATE_CHECKED);
    }
    lv_obj_add_event_cb(toggle, play_toggle, LV_EVENT_VALUE_CHANGED, NULL);

    caption = label(ui.panel, TR("轮播间隔", "Auto Play Interval"), LV_SIZE_CONTENT, 0, WHITE);
    lv_obj_align(caption, LV_ALIGN_TOP_LEFT, 56, 186);
    lv_obj_t *value = label(ui.panel, "", LV_SIZE_CONTENT, 0, WHITE);
    lv_label_set_text_fmt(value, "%d", ui.seconds);
    lv_obj_align(value, LV_ALIGN_TOP_RIGHT, -80, 186);

    card = box(ui.panel, 280, 70, 216, SLATE);
    lv_obj_set_style_radius(card, 32, 0);
    lv_obj_t *bar = lv_slider_create(card);
    // Keep the endpoints inside the comfortable thumb area on the round panel.
    lv_obj_set_size(bar, 170, 16);
    lv_obj_center(bar);
    lv_slider_set_range(bar, 5, 60);
    lv_slider_set_value(bar, ui.seconds, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(bar, lv_color_white(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, green, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(bar, lv_color_white(), LV_PART_KNOB);
    lv_obj_set_style_pad_all(bar, 6, LV_PART_KNOB);
    lv_obj_set_style_border_width(bar, 1, LV_PART_KNOB);
    lv_obj_set_style_border_color(bar, green, LV_PART_KNOB);
    lv_obj_set_ext_click_area(bar, 22);
    lv_obj_add_event_cb(bar, play_interval, LV_EVENT_VALUE_CHANGED, value);
    lv_obj_add_event_cb(bar, play_interval, LV_EVENT_RELEASED, value);
}

static lv_obj_t *settings_list(void)
{
    // Keep the title and exit target fixed while the middle viewport scrolls.
    lv_obj_t *list = box(ui.panel, 360, 248, 68, 0);
    lv_obj_add_flag(list, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(list, lv_color_hex(0x9c9c9c), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(list, LV_OPA_60, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(list, 3, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(list, 32, LV_PART_SCROLLBAR);

    return list;
}

typedef enum { SYS_LANGUAGE, SYS_PICTURES, SYS_ANIMATIONS, SYS_AI, SYS_CHEER, SYS_SLEEP, SYS_RESET } system_item_t;

static void system_click(lv_event_t *event)
{
    if (ui.dirty || page() != SYSTEM || ui.priority >= 2) {
        return;
    }
    system_item_t item = (system_item_t)(uintptr_t)lv_event_get_user_data(event);
    lv_obj_t *list = lv_obj_get_parent(lv_event_get_target(event));
    ui.system_scroll = lv_obj_get_scroll_y(list);
    static const page_t destinations[] = {
        [SYS_LANGUAGE] = LANGUAGE, [SYS_PICTURES] = PICTURES, [SYS_ANIMATIONS] = ANIMATIONS,
        [SYS_AI] = CHAT_MODE, [SYS_CHEER] = CHEER, [SYS_SLEEP] = TIMEOUT, [SYS_RESET] = RESET_CONFIRM,
    };
    if (item == SYS_CHEER) {
        ui.cheer_at = lv_tick_get();
    }
    ui.priority = 0;
    lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
    if (item == SYS_AI) {
        ui.voice_mode = 0xff;
        ai_ui_notify_action(AI_UI_ACT_VOICE_MODE, NULL, 0);
    }
    push(destinations[item]);
}

// Called on the LVGL thread. Never re-enter the display lock here.
static void settings_hint(const char *hint)
{
    ui.priority = 1;
    ui.toast_at = lv_tick_get();
    lv_label_set_text(ui.message, hint);
    lv_obj_remove_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
}

static void option_click(lv_event_t *event)
{
    if (ui.dirty || ui.priority >= 2) {
        return;
    }
    unsigned index = (uintptr_t)lv_event_get_user_data(event);
    if (page() == LANGUAGE) {
        if (index >= 2) {
            settings_hint(TR("暂仅支持中文和英文", "English and Chinese only"));
            return;
        }
        guided_wechat_locale_set(index == 0 ? GUIDED_WECHAT_LANG_EN : GUIDED_WECHAT_LANG_ZH);
        ui.priority = 0;
        lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
        back();
    } else if (page() == CHAT_MODE) {
        uint8_t mode = index;
        ai_ui_notify_action(AI_UI_ACT_VOICE_MODE, &mode, sizeof(mode));
    } else if (page() == TIMEOUT) {
        settings_hint(TR("自动休眠未启用", "Sleep timer unavailable"));
    }
}

static void option_list(page_t p)
{
    const a100_art_t *languages[] = {&art_lang_en_text_alpha, &art_lang_cn_text_alpha,
                                     &art_lang_kr_text_alpha, &art_lang_jp_text_alpha};
    const char *modes[] = {TR("自由对话", "Free mode"), TR("唤醒对话", "Wake-up mode")};
    const char *times[] = {TR("从不", "Never"), TR("5分钟", "5 Minutes"), TR("10分钟", "10 Minutes"),
                           TR("30分钟", "30 Minutes"), TR("1小时", "1 Hour"), TR("2小时", "2 Hours"),
                           TR("3小时", "3 Hours"), TR("6小时", "6 Hours"), TR("12小时", "12 Hours"),
                           TR("24小时", "24 Hours")};
    unsigned count = p == LANGUAGE ? sizeof(languages) / sizeof(languages[0]) :
                     p == CHAT_MODE ? sizeof(modes) / sizeof(modes[0]) : sizeof(times) / sizeof(times[0]);
    text_at(p == LANGUAGE ? TR("语言", "Language") : p == CHAT_MODE ? TR("AI模式", "AI mode") :
            TR("自动休眠", "Screen Timeout"), 39, 212);
    lv_obj_t *list = settings_list();
    unsigned language = guided_wechat_locale_get() == GUIDED_WECHAT_LANG_EN ? 0 : 1;
    for (unsigned i = 0; i < count; ++i) {
        lv_obj_t *card = box(list, 280, 70, i * 80, SLATE);
        lv_obj_set_style_radius(card, 32, 0);
        lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(card, option_click, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)i);
        if (p == LANGUAGE) {
            const lv_image_dsc_t *img = unpack(languages[i]);
            if (img) {
                lv_obj_t *name = lv_image_create(card);
                lv_image_set_src(name, img);
                lv_obj_align(name, LV_ALIGN_LEFT_MID, 20, 0);
            }
        } else {
            lv_obj_t *name = label(card, p == TIMEOUT ? times[i] : modes[i], LV_SIZE_CONTENT, 0, WHITE);
            lv_obj_align(name, LV_ALIGN_LEFT_MID, p == TIMEOUT ? 20 : 16, 0);
        }
        if ((p == LANGUAGE && i == language) || (p == TIMEOUT && i == 0) ||
            (p == CHAT_MODE && i == ui.voice_mode)) {
            const lv_image_dsc_t *img = unpack(&art_selected_alpha);
            if (img) {
                lv_obj_t *check = lv_image_create(card);
                lv_image_set_src(check, img);
                lv_obj_align(check, LV_ALIGN_RIGHT_MID, -20, 0);
            }
        }
    }
}

static void reset_confirmation(void)
{
    const int y = 228;
    label(ui.panel, TR("确定要还原所有数据？", "Are you sure to reset all data?"), 300, -22, WHITE);
    for (unsigned i = 0; i < 2; ++i) {
        lv_obj_t *btn = box(ui.panel, 120, 52, y, i ? 0xbbbbbb : 0xff0000);
        lv_obj_align(btn, LV_ALIGN_TOP_LEFT, 50 + 138 * i, y);
        lv_obj_set_style_radius(btn, 32, 0);
        const char *title = i ? TR("取消", "Cancel") : TR("确认", "Confirm");
        lv_obj_t *caption = label(btn, title, 98, 0, WHITE);
        lv_obj_set_style_transform_pivot_x(caption, LV_PCT(50), 0);
        lv_obj_set_style_transform_pivot_y(caption, LV_PCT(50), 0);
        lv_obj_set_style_transform_scale(caption, 320, 0);
    }
}

static void system_settings(void)
{
    text_at(TR("系统设置", "System Setting"), 39, 184);
    lv_obj_t *list = settings_list();
    const struct {
        const char *title;
        const a100_art_t *icon;
    } items[] = {
        [SYS_LANGUAGE]   = {TR("语言", "Language"), &art_lang_setting_icon_alpha},
        [SYS_PICTURES]   = {TR("图片管理", "Manage Pictures"), &art_pic_manage_icon_alpha},
        [SYS_ANIMATIONS] = {TR("动画管理", "Manage Animations"), &art_ani_manage_icon_alpha},
        [SYS_AI]         = {TR("AI模式", "AI mode"), &art_ai_mode_icon_alpha},
        [SYS_CHEER]      = {TR("应援灯", "Cheering Light"), &art_power_off_icon_alpha},
        [SYS_SLEEP]      = {TR("自动休眠", "Screen Timeout"), &art_power_off_icon_alpha},
        [SYS_RESET]      = {TR("还原", "Factory Reset"), &art_reset_icon_alpha},
    };
    for (unsigned i = 0; i < sizeof(items) / sizeof(items[0]); ++i) {
        lv_obj_t *card = box(list, 280, 70, 10 + i * 80, SLATE);
        lv_obj_set_style_radius(card, 32, 0);
        lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(card, system_click, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)i);
        const lv_image_dsc_t *image = unpack(items[i].icon);
        if (image) {
            lv_obj_t *icon = lv_image_create(card);
            lv_image_set_src(icon, image);
            lv_obj_align(icon, LV_ALIGN_LEFT_MID, 10, 0);
        }
        lv_obj_t *caption = label(card, items[i].title, 203, 0, WHITE);
        lv_obj_set_style_text_align(caption, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_align(caption, LV_ALIGN_LEFT_MID, 60, 0);
    }
    if (ui.system_scroll > 0) {
        lv_obj_update_layout(list);
        lv_obj_scroll_to_y(list, ui.system_scroll, LV_ANIM_OFF);
    }
}

static const uint32_t cheer_colors[] = {0xff0000, 0x00ff00, 0x0000ff, 0xff69b4, 0xffffff, 0xff8c00};

static void cheer_refresh(void)
{
    uint32_t elapsed = lv_tick_elaps(ui.cheer_at);
    uint32_t level = 255;
    if (ui.cheer_mode == 1) {
        // Ease in and out over a two-second rise and a two-second fall.
        uint32_t t = elapsed % 4000;
        t = (t <= 2000 ? t : 4000 - t) * 256 / 2000;
        level = 51 + ((t * t * (768 - 2 * t) * 204u) >> 24);
    } else if (ui.cheer_mode == 2 && (elapsed / 200) % 2) {
        level = 0;
    }
    lv_color_t color = lv_color_hex(cheer_colors[ui.cheer_color]);
    lv_obj_set_style_bg_color(ui.panel, lv_color_mix(color, lv_color_black(), level), 0);
}

static void about(void)
{
    text_at(TR("关于", "About"), 39, 184);
    lv_obj_t *list = settings_list();
    // Memory refers to album storage. The album index is not mounted yet.
    const struct {
        const char *title;
        const char *value;
    } fields[] = {
        {TR("产品名称", "Product Name"), "POKI"},
        {TR("型号", "Model Name"), "A100"},
        {TR("固件版本", "Firmware Version"), "V" PROJECT_VERSION},
        {TR("内存", "Memory"), "--"},
        {TR("图片总数", "Pictures Total"), "--"},
        {TR("动画总数", "Animations Total"), "--"},
        {TR("IP地址", "IP Address"), NULL},
    };
    for (unsigned i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        lv_obj_t *card = box(list, 280, 80, i * 90, SLATE);
        lv_obj_set_style_radius(card, 32, 0);
        lv_obj_t *title = label(card, fields[i].title, 240, 0, WHITE);
        lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_align(title, LV_ALIGN_TOP_LEFT, 20, 10);
        lv_obj_t *value = label(card, fields[i].value ? fields[i].value : "No WiFi", 240, 0, 0x9c9c9c);
        lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_align(value, LV_ALIGN_TOP_LEFT, 20, 40);
        if (!fields[i].value) {
            ui.about_ip = value;
        }
    }
    refresh_about_ip();
}

static void draw(void)
{
    page_t p = page();
    ui.dirty = ui.pressed = false;
    ui.subtitle = NULL;
    ui.battery = ui.battery_unknown = NULL;
    ui.wifi_icon = ui.wifi_text = NULL;
    ui.frame = ui.volume_bar = ui.volume_text = ui.about_ip = NULL;
    lv_obj_clean(ui.panel);
    while (used) {
        lv_image_dsc_t *img = &images[--used];
        lv_image_cache_drop(img);
        tal_psram_free((void *)img->data);
    }
    PR_NOTICE("A100 UI page=%d chat=%d", p, ui.chat);
    uint32_t bg = p == HOME ? YELLOW : (p == TALK || p == GUIDE || p == NO_NETWORK) ? WHITE : 0;
    lv_obj_set_style_bg_color(ui.panel, lv_color_hex(bg), 0);
    switch (p) {
    case POWER:
        image_at(&art_Power_off_2, 90, 90);
        return;
    case PICTURES:
    case ANIMATIONS:
        label(ui.panel, TR("没有图片", "No pictures"), 240, 0, WHITE);
        return;
    case NO_NETWORK:
        image_at(&art_wifi_dis_large, 127, 127);
        return;
    case RESET_CONFIRM:
        reset_confirmation();
        return;
    case HOME:
        image_at(&art_no_pic_icon, 108, 137);
        return;
    case TALK:
        conversation();
        return;
    case SETTINGS:
        text_at(TR("设置", "Settings"), 39, 184);
        menu();
        break;
    case QUICK:
        shortcuts();
        return;
    case ROLE:
        label(ui.panel, TR("无图像", "No Image"), 200, 0, 0x9c9c9c);
        break;
    case PLAY:
        play_settings();
        break;
    case SYSTEM:
        system_settings();
        break;
    case CHEER:
        cheer_refresh();
        return;
    case LANGUAGE:
    case TIMEOUT:
    case CHAT_MODE:
        option_list(p);
        break;
    case ABOUT:
        about();
        break;
    case GUIDE: {
        const char *url = TR("https://tuyaopen.ai/zh/docs/quick-start/device-network-configuration#add-device",
                             "https://tuyaopen.ai/docs/quick-start/device-network-configuration");
        label(ui.panel, TR("扫码查看配网教程", "Scan for guide"), 220, -123, 0);
        lv_obj_t *qr = lv_qrcode_create(ui.panel);
        lv_qrcode_set_size(qr, 166);
        lv_qrcode_set_dark_color(qr, lv_color_black());
        lv_qrcode_set_light_color(qr, lv_color_white());
        lv_qrcode_update(qr, url, strlen(url));
        lv_obj_remove_flag(qr, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_center(qr);
        break;
    }
    }
    lv_obj_t *exit_label = text_at(TR("退出", "Exit"), 332, 132);
    if (p == GUIDE) {
        lv_obj_set_style_text_color(exit_label, lv_color_black(), 0);
    }
}

static void tap(int x, int y)
{
    page_t p = page();
    if (p == QUICK) {
        if (y >= 64 && y < 116 && ((x >= 30 && x < 150) || (x >= 188 && x < 308))) {
            if (ui.animation == (x >= 188)) {
                return;
            }
            ui.animation = x >= 188;
            save_display();
            if (ui.chat) {
                ai_ui_notify_action(AI_UI_ACT_EXIT_CHAT, NULL, 0);
            }
            ui.depth = 0;
            ui.dirty = true;
        } else if (y < 60) {
            back();
        } else if (y >= 268 && y < 315) {
            push(GUIDE);
        }
    } else if (p == NO_NETWORK) {
        back();
    } else if (p == RESET_CONFIRM) {
        if (y >= 228 && y < 280) {
            if (x >= 188 && x < 308) {
                back();
            } else if (x >= 50 && x < 170) {
                settings_hint(TR("还原功能未启用", "Reset unavailable"));
            }
        }
    } else if (y >= 306 && ui.depth) {
        back();
    } else if (p == SETTINGS) {
        const page_t items[] = {ROLE, PLAY, SYSTEM, ABOUT};
        if (x >= 56 && x < 304 && (x < 172 || x >= 188) &&
            ((y >= 80 && y < 170) || (y >= 190 && y < 280))) {
            push(items[(y >= 190) * 2 + (x >= 188)]);
        }
    }
}

static void touch(lv_event_t *event)
{
    lv_indev_t *input = lv_indev_active();
    if (!input || ui.dirty || page() == POWER || ui.priority >= 2) {
        ui.pressed = false;
        return;
    }
    lv_point_t point;
    lv_indev_get_point(input, &point);
    if (lv_event_get_code(event) == LV_EVENT_PRESSED) {
        ui.origin = point;
        ui.pressed = true;
        return;
    }
    if (!ui.pressed) {
        return;
    }
    ui.pressed = false;
    int dx = point.x - ui.origin.x, dy = point.y - ui.origin.y;
    if (page() == CHEER) {
        unsigned count = sizeof(cheer_colors) / sizeof(cheer_colors[0]);
        if (abs(dx) >= 48 && abs(dx) > abs(dy)) {
            ui.cheer_color = (ui.cheer_color + (dx > 0 ? 1 : count - 1)) % count;
        } else if (dy >= 48) {
            ui.cheer_mode = (ui.cheer_mode + 1) % 3;
            ui.cheer_at = lv_tick_get();
        } else if (dy <= -48) {
            back();
            return;
        }
        cheer_refresh();
        return;
    }
    if (abs(dy) >= 48 && abs(dy) > abs(dx)) {
        if (dy < 0) {
            if (page() == TALK) {
                ai_ui_notify_action(AI_UI_ACT_EXIT_CHAT, NULL, 0);
            } else if (ui.depth) {
                back();
            } else {
                push(SETTINGS);
            }
        } else if (page() == HOME || page() == TALK || page() == SETTINGS) {
            push(QUICK);
        }
    } else if (abs(dx) <= 12 && abs(dy) <= 12) {
        tap(point.x, point.y);
    }
}
static void refresh_network(void)
{
    guided_wechat_device_state_t net;
    guided_wechat_state_read(&net);
    bool online = net.cloud_online && net.activated;
    // Provisioning runs in the background. Network changes never replace the home screen.
    if (online && ui.priority == 2) {
        ui.priority = 0;
        lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
    }
    if (page() != POWER) {
        if (!online && ui.online && ui.chat) {
            ui.chat = 0;
            ui.depth = 0;
            ui.dirty = true;
        } else if (online && !ui.online && ui.chat && !ui.depth) {
            push(TALK);
        }
    }
    ui.online = online;
    refresh_about_ip();
    quick_wifi(&net);
}

static void tick(lv_timer_t *timer)
{
    (void)timer;
    if (lv_tick_elaps(ui.poll_at) >= 500) {
        ui.poll_at = lv_tick_get();
        refresh_network();
    }
    if (page() == NO_NETWORK && lv_tick_elaps(ui.offline_at) >= 2200) {
        back();
    }
    if (ui.priority && lv_tick_elaps(ui.toast_at) >= (ui.priority == 3 ? 6000 : 2200)) {
        lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
        ui.priority = 0;
    }

    if (ui.dirty) {
        draw();
    }
    if (page() == CHEER && ui.cheer_mode) {
        cheer_refresh();
    }
    if (ui.frame && lv_tick_elaps(ui.frame_at) >= 750) {
        ui.frame_at = lv_tick_get();
        ui.frame_index ^= 1;
        lv_image_set_src(ui.frame, frames[ui.frame_index]);
    }
}

void a100_ui_message(uint32_t type, const uint8_t *data, int len)
{
    lv_vendor_disp_lock();
    if (type == AI_UI_DISP_A100_OFFLINE && page() != POWER) {
        ui.priority = 0;
        lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
        ui.offline_at = lv_tick_get();
        if (page() != NO_NETWORK) {
            push(NO_NETWORK);
        }
    } else if (type == AI_UI_DISP_A100_MODE && data && len == 2 && page() == CHAT_MODE) {
        ui.voice_mode = data[0];
        ui.dirty = true;
        if (data[1]) {
            settings_hint(TR("切换失败", "Mode change failed"));
        }
    } else if (type == AI_UI_DISP_A100_CAPTION && ui.chat && data && len > 0) {
        size_t n = (size_t)len;
        if (n >= sizeof(ui.caption)) {
            n = sizeof(ui.caption) - 1;
            while (n && (data[n] & 0xc0) == 0x80) {
                --n;
            }
        }
        memcpy(ui.caption, data, n);
        ui.caption[n] = 0;
        if (ui.subtitle && ui.chat == 2 && !ui.dirty) {
            lv_label_set_text(ui.subtitle, ui.caption);
        }
    } else if (type == AI_UI_DISP_CHAT_STATE && data && len == 1 && ui.chat != data[0]) {
        if (data[0] <= 1) {
            ui.caption[0] = 0;
        }
        bool entering = !ui.chat;
        ui.chat = data[0];
        if (page() != POWER) {
            if (!ui.chat) {
                ui.depth = 0;
                ui.dirty = true;
            } else if (entering) {
                ui.depth = 0;
                push(TALK);
            } else if (page() == TALK) {
                ui.dirty = true;
            }
        }
    } else if (type == AI_UI_DISP_NAV_BACK && page() != POWER) {
        if (ui.chat || (data && len && data[0]) || page() == QUICK) {
            ui.chat = 0;
            ui.depth = 0;
            ui.dirty = true;
        } else if (page() == HOME) {
            push(SETTINGS);
        } else {
            back();
        }
    } else if (type == AI_UI_DISP_POWER_VALUE && data && len == 2) {
        ui.percent = data[0];
        ui.charge = data[1];
        quick_battery();
    } else if (type == AI_UI_DISP_VOLUME_VALUE && data && len == 1 && data[0] <= 100) {
        ui.volume = data[0];
        if (ui.volume_bar && !lv_slider_is_dragged(ui.volume_bar)) {
            lv_slider_set_value(ui.volume_bar, ui.volume, LV_ANIM_OFF);
            lv_label_set_text_fmt(ui.volume_text, "%d", ui.volume);
        }
    }
    lv_vendor_disp_unlock();
}

void a100_ui_notify(const char *text)
{
    if (!text || !*text) {
        return;
    }
    lv_vendor_disp_lock();
    if (!ui.toast) {
        lv_vendor_disp_unlock();
        return;
    }
    if (strcmp(text, "Power off") == 0) {
        ui.depth = 0;
        push(POWER);
        lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
    } else if (strcmp(text, "Wake setup failed") == 0) {
        ui.depth = 0;
        ui.dirty = true;
    }
    int priority = strcmp(text, "Wake setup failed") == 0 ? 3 : strcmp(text, "Connecting...") == 0 ? 2 : 1;
    if (ui.toast && page() != POWER && page() != QUICK && priority >= ui.priority) {
        ui.priority = priority;
        ui.toast_at = lv_tick_get();
        ui.pressed = false;
        lv_label_set_text(ui.message, text);
        lv_obj_remove_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
    }
    lv_vendor_disp_unlock();
}

OPERATE_RET a100_ui_init(void)
{
    guided_wechat_locale_load();
    load_display();
    lv_vendor_disp_lock();
    ui.panel = box(lv_screen_active(), 360, 360, 0, 0);
    lv_obj_add_flag(ui.panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ui.panel, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(ui.panel, touch, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(ui.panel, touch, LV_EVENT_RELEASED, NULL);
    ui.toast = box(lv_screen_active(), 260, 58, 90, SLATE);
    ui.message = label(ui.toast, "", 234, 0, WHITE);
    lv_label_set_long_mode(ui.message, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_height(ui.message, ai_ui_get_text_font()->line_height);
    lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
    ui.pages[0] = HOME;
    ui.poll_at = lv_tick_get();
    draw();
    lv_timer_t *timer = lv_timer_create(tick, 50, NULL);
    lv_vendor_disp_unlock();
    return timer ? OPRT_OK : OPRT_COM_ERROR;
}
#endif
