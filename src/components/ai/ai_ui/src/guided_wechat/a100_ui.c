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
#include "a100_role_view.h"
#include "a100_media.h"

#include "a100_images.h"
#include "a100_status_art.h"
#include "tdl_display_manage.h"
#include "netmgr.h"
#include "tal_wifi.h"

#include "a100_font_data.h"

#include "ai_ui_locale.h"

static lv_font_t *external_font;
static uint8_t *font_bytes;
static size_t font_size;
static lv_font_t *external_font_24;
static uint8_t active_language, available_languages = 1, pending_language;
static int selected_language = -1;
static bool save_language;
static lv_obj_t *language_title, *language_exit;
static bool english(void)
{
    return active_language == A100_EN;
}

static lv_font_t *page_font(void)
{
    return external_font ? external_font : ai_ui_get_text_font();
}

#define TR(zh, en, kr, jp) (active_language == A100_JP ? (jp) : active_language == A100_KR ? (kr) : english() ? (en) : (zh))

#define WHITE 0xffffff
#define SLATE 0x2b313a
#define YELLOW 0xf9cd6e

typedef enum { HOME, SETTINGS, QUICK, GUIDE, ABOUT,
               ROLE, PLAY, SYSTEM, LANGUAGE, TALK, POWER, CHEER, PICTURES, ANIMATIONS, CHAT_MODE, TIMEOUT, RESET_CONFIRM, NO_NETWORK } page_t;
static struct {
    lv_obj_t *panel, *toast, *message, *frame, *volume_bar, *volume_text, *about_ip, *about_memory;
    lv_obj_t *wifi_icon, *wifi_text, *battery, *battery_unknown;
    uint8_t percent, charge;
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

static bool low_power_screen, low_charge_cancel;
static struct {
    lv_obj_t *layer, *caption, *seconds;
    lv_image_dsc_t image;
} protection;

static page_t page(void)
{
    return low_power_screen ? POWER : ui.pages[ui.depth];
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

static const lv_image_dsc_t *decode_art(const a100_art_t *art, lv_image_dsc_t *img)
{
    size_t count = art->w * art->h;
    size_t bytes = count * sizeof(uint16_t);
    uint16_t *dst = tal_psram_malloc(bytes);
    if (!dst) {
        PR_ERR("A100 artwork allocation failed");
        return NULL;
    }
    *img = (lv_image_dsc_t){
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                   .w = art->w, .h = art->h, .stride = art->w * 2},
        .data_size = bytes, .data = (uint8_t *)dst,
    };
    const uint16_t *src = art->runs;
    while (count) {
        unsigned tag = *src++;
        size_t n = tag & 0x7fff;
        if (!n || n > count) {
            tal_psram_free((void *)img->data);
            img->data = NULL;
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

static const lv_image_dsc_t *unpack(const a100_art_t *art)
{
    if (used == sizeof(images) / sizeof(images[0])) {
        return NULL;
    }
    return decode_art(art, &images[used++]);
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
    lv_obj_set_style_text_font(obj, page_font(), 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(obj, w);
    lv_label_set_text(obj, text);
    lv_obj_align(obj, LV_ALIGN_CENTER, 0, center_y);
    return obj;
}


// Both native sizes share the active language's TTF buffer.
static const lv_font_t *base_font(void)
{
    if (!external_font) return &lv_font_montserrat_24;
    if (!external_font_24) {
        external_font_24 = lv_tiny_ttf_create_data(font_bytes, font_size, 24);
        if (!external_font_24) return page_font();
        external_font_24->fallback = &lv_font_montserrat_24;
    }
    return external_font_24;
}

static lv_obj_t *base_text_at(const char *str, int y, int width)
{
    lv_obj_t *obj = label(ui.panel, str, width, y - 180, WHITE);
    lv_obj_set_style_text_font(obj, base_font(), 0);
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

// This overlay owns its artwork separately: the quick page uses every image slot.
#define CHARGE_GREEN 0x23c860
static struct {
    lv_obj_t *layer, *icon, *caption;
    lv_image_dsc_t image;
    uint32_t shown_at;
    bool plugged, full_seen, announced, full, dismiss;
} charger;

static void hide_charger(void)
{
    if (!charger.layer) return;
    lv_obj_delete(charger.layer);
    charger.layer = charger.icon = charger.caption = NULL;
    if (charger.image.data) {
        lv_image_cache_drop(&charger.image);
        tal_psram_free((void *)charger.image.data);
        charger.image.data = NULL;
    }
}

static void charger_release(lv_event_t *event)
{
    (void)event;
    charger.dismiss = true;
}

static const char *charger_text(void)
{
    return charger.full ? TR("已充满", "Full", "충전 완료", "満充電") :
                          TR("充电中", "Charging", "충전...", "充電中");
}

static void show_charger(bool full)
{
    hide_charger();
    charger.full = full;
    charger.dismiss = false;
    charger.shown_at = lv_tick_get();
    charger.layer = box(lv_screen_active(), 360, 360, 0, 0);
    lv_obj_add_flag(charger.layer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(charger.layer, charger_release, LV_EVENT_RELEASED, NULL);
    lv_obj_t *ring = box(charger.layer, 240, 240, 60, 0);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(ring, 4, 0);
    lv_obj_set_style_border_color(ring, lv_color_hex(CHARGE_GREEN), 0);
    const a100_art_t *art = full ? &art_charging_full : &art_charging_icon;
    if (decode_art(art, &charger.image)) {
        charger.icon = lv_image_create(charger.layer);
        lv_image_set_src(charger.icon, &charger.image);
        lv_obj_center(charger.icon);
    }
    charger.caption = label(charger.layer, charger_text(), 192, 0, CHARGE_GREEN);
    lv_obj_align(charger.caption, LV_ALIGN_TOP_MID, 0, 320);
    PR_NOTICE("A100 charging page full=%d", full);
}

static void charger_update(uint8_t state)
{
    if (state > 2) return;
    if (state == 0) {
        low_charge_cancel = false;
        // The board already debounces both pins. Re-arm even after a manual dismissal.
        hide_charger();
        charger.plugged = charger.announced = charger.full_seen = false;
        return;
    }
    bool inserted = !charger.plugged;
    if (low_charge_cancel || protection.layer || low_power_screen) {
        // This insertion cancels protection. Reveal the original page directly.
        low_charge_cancel = false;
        charger.plugged = true;
        return;
    }
    bool full = state == 2;
    bool announce = inserted || (full && charger.announced && !charger.full_seen);
    charger.plugged = true;
    if (!announce || ui.chat || page() == TALK || page() == POWER || !ui.panel) return;
    charger.announced = true;
    charger.full_seen = full;
    show_charger(full);
}

static void charger_tick(void)
{
    if (!charger.layer) return;
    uint32_t elapsed = lv_tick_elaps(charger.shown_at);
    if (charger.dismiss || ui.chat || page() == POWER || page() == TALK ||
        (!charger.full && elapsed >= 6000)) {
        hide_charger();
    } else if (!charger.full && charger.icon) {
        int32_t wave = lv_trigo_sin((elapsed % 1500) * 360 / 1500);
        lv_obj_set_style_image_opa(charger.icon, 191 + wave * 63 / 32768, 0);
    }
}

static void menu(void)
{
    const a100_art_t *icons[] = {&art_ai_talking_eng_alpha, &art_pic_setting_eng_alpha,
                                 &art_system_setting_eng_alpha, &art_about_setting_eng_alpha};
    const char *names[] = {TR("角色选择", "Role", "친구 선택", "ロール"), TR("轮播设置", "Auto Play", "자동 재생", "自動再生"),
                           TR("系统", "System", "기기", "システム"), TR("关于", "About", "정보", "情報")};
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

static unsigned wifi_level(const guided_wechat_device_state_t *net)
{
    if (!net->activated) return 0;
    if (!net->link_up) return 1;
    int8_t rssi;
    if (tal_wifi_station_get_conn_ap_rssi(&rssi) != OPRT_OK || rssi >= 0)
        return 2; // Connected, RSSI unavailable: use the weakest connected icon.
    return rssi >= -50 ? 5 : rssi >= -60 ? 4 : rssi >= -70 ? 3 : 2;
}

extern unsigned a100_power_snapshot(void);
static lv_obj_t *status_bar, *clock_text, *wifi_status, *battery_status, *warning;
static unsigned signal_level;
static lv_obj_t *date_text, *start_button, *start_caption;
static bool empty_home, chat_tap;
typedef enum { HOME_UNPAIRED, HOME_WIFI_DOWN, HOME_CLOUD_DOWN, HOME_ONLINE } home_network_t;
static home_network_t home_network;
static bool media_pending, home_frame_visible;

static home_network_t home_connection(const guided_wechat_device_state_t *net)
{
    if (!net->activated) return HOME_UNPAIRED;
    if (!net->link_up) return HOME_WIFI_DOWN;
    return net->cloud_online ? HOME_ONLINE : HOME_CLOUD_DOWN;
}

static void show_connection_issue(void)
{
    if (home_network == HOME_CLOUD_DOWN) {
        label(ui.panel, TR("云端连接中", "Connecting to cloud", "클라우드 연결 중", "クラウド接続中"),
              300, 0, 0x303030);
    } else if (home_network == HOME_ONLINE) {
        label(ui.panel, TR("语音连接中…", "Connecting to voice…", "음성 연결 중…", "音声接続中…"),
              310, 0, 0x303030);
    } else {
        image_at(&art_wifi_dis_large, 127, 127);
    }
}

enum { START_X = 108, START_Y = 238, START_W = 144, START_H = 38 };
static const lv_image_dsc_t *const wifi_images[] = {
    &a100_wifi_not_config_alpha_20x17, &a100_wifi_disconnect_alpha_21x19,
    &a100_wifi_connected_1_alpha_20x15, &a100_wifi_connected_2_alpha_20x15,
    &a100_wifi_connected_3_alpha_20x15, &a100_wifi_connected_4_alpha_20x15,
};
static const lv_image_dsc_t *const battery_images[] = {
    &a100_bat_level_0_alpha_26x13, &a100_bat_level_1_alpha_26x13,
    &a100_bat_level_2_alpha_26x13, &a100_bat_level_3_alpha_26x13,
    &a100_bat_level_4_alpha_26x13, &a100_bat_level_5_alpha_26x13,
    &a100_bat_charging_alpha_26x13,
};

static void status_icon(lv_obj_t *target, const lv_image_dsc_t *image)
{
    if (target && image->data && lv_image_get_src(target) != image)
        lv_image_set_src(target, image);
}

static void update_battery_icon(lv_obj_t *target, unsigned snapshot)
{
    unsigned percent = (snapshot & 255u) - 1u;
    unsigned charge = ((snapshot >> 8) & 255u) - 1u;
    unsigned level = charge == 1 ? 6 : percent > 100 ? 0 : percent >= 90 ? 5 :
                     percent >= 70 ? 4 : percent >= 50 ? 3 : percent >= 30 ? 2 :
                     percent >= 10 ? 1 : 0;
    status_icon(target, battery_images[level]);
}

#define HOME_INK 0x432b22
static void status_init(void)
{
    status_bar = box(lv_screen_active(), 360, 360, 0, 0);
    lv_obj_set_style_bg_opa(status_bar, LV_OPA_TRANSP, 0);
    clock_text = label(status_bar, "", 240, 0, HOME_INK);
    lv_obj_align(clock_text, LV_ALIGN_TOP_MID, 0, 49);
    date_text = label(status_bar, "", 220, 0, HOME_INK);
    lv_obj_align(date_text, LV_ALIGN_TOP_MID, 0, 103);
    start_button = box(status_bar, START_W, START_H, START_Y, 0);
    lv_obj_set_style_bg_opa(start_button, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(start_button, 1, 0);
    lv_obj_set_style_border_color(start_button, lv_color_hex(HOME_INK), 0);
    start_caption = label(start_button, "", START_W - 8, 0, HOME_INK);

    wifi_status = lv_image_create(status_bar);
    battery_status = lv_image_create(status_bar);
    lv_obj_align(wifi_status, LV_ALIGN_TOP_MID, -24, 22);
    lv_obj_align(battery_status, LV_ALIGN_TOP_MID, 24, 23);
    lv_obj_set_style_text_font(clock_text, &lv_font_montserrat_48, 0);
    warning = box(lv_screen_active(), 256, 36, 324, 0x8e341c);
    lv_obj_set_style_radius(warning, 12, 0);
    lv_obj_t *caption = label(warning, "", 248, 0, WHITE);
    lv_obj_set_style_text_line_space(caption, 0, 0);
    lv_obj_add_flag(warning, LV_OBJ_FLAG_HIDDEN);
}

static void set_status_text(lv_obj_t *obj, const char *text)
{
    if (strcmp(lv_label_get_text(obj), text)) lv_label_set_text(obj, text);
}

static bool chat_available(void)
{
    return page() == HOME && empty_home && !media_pending && home_network != HOME_UNPAIRED;
}

static void show_widget(lv_obj_t *widget, bool visible)
{
    if (visible) lv_obj_remove_flag(widget, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(widget, LV_OBJ_FLAG_HIDDEN);
}

// The charging artwork is RGB565 on black. Its green channel captures
// both the white bolt and the soft glow. Compact the private copy in place.
static void protection_mask(lv_image_dsc_t *image)
{
    uint16_t *pixels = (uint16_t *)image->data;
    uint8_t *alpha = (uint8_t *)pixels;
    size_t count = image->header.w * image->header.h;
    for (size_t i = 0; i < count; ++i) {
        unsigned intensity = (pixels[i] >> 5) & 63u;
        alpha[i] = intensity >= 58u ? LV_OPA_COVER : (intensity * 255u + 29u) / 58u;
    }
    image->header.cf = LV_COLOR_FORMAT_A8;
    image->header.stride = image->header.w;
    image->data_size = count;
}

static void update_protection(unsigned state)
{
    unsigned seconds = state >> 16;
    bool show = seconds && page() != POWER;
    if (!show) {
        if (protection.layer) {
            low_charge_cancel = ((state >> 8) & 255u) > 1u;
            lv_obj_delete(protection.layer);
            if (protection.image.data) {
                lv_image_cache_drop(&protection.image);
                tal_psram_free((void *)protection.image.data);
            }
            memset(&protection, 0, sizeof(protection));
        }
        return;
    }
    if (!protection.layer) {
        hide_charger();
        ui.pressed = chat_tap = false;
        protection.layer = box(lv_layer_top(), 360, 360, 0, 0);
        lv_obj_add_flag(protection.layer, LV_OBJ_FLAG_CLICKABLE);
        if (decode_art(&art_charging_icon, &protection.image)) {
            protection_mask(&protection.image);
            lv_obj_t *icon = lv_image_create(protection.layer);
            lv_image_set_src(icon, &protection.image);
            lv_obj_set_style_image_recolor(icon, lv_color_hex(0xff3b30), 0);
            lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);
            lv_obj_center(icon);
        }
        protection.caption = label(protection.layer, "", 248, 0, 0xff3b30);
        lv_obj_align(protection.caption, LV_ALIGN_TOP_MID, 0, 273);
        lv_obj_set_style_text_line_space(protection.caption, 0, 0);
        protection.seconds = label(protection.layer, "", 100, 0, 0xff3b30);
        lv_obj_set_style_text_font(protection.seconds, &lv_font_montserrat_24, 0);
        lv_obj_align(protection.seconds, LV_ALIGN_TOP_MID, 0, 321);
    }
    set_status_text(protection.caption, TR("电量过低，即将关机", "Low battery\nPowering off",
                                            "배터리 부족\n곧 전원 끄기", "電池残量低下\nまもなく電源オフ"));
    char text[16];
    snprintf(text, sizeof(text), "%us", seconds);
    set_status_text(protection.seconds, text);
}

static void update_warning(unsigned state)
{
    if (low_power_screen || (state >> 16)) {
        lv_obj_add_flag(warning, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    int percent = (int)(state & 255) - 1;
    int charge = (int)((state >> 8) & 255) - 1;
    bool home_ready = page() == HOME && (empty_home || home_frame_visible);
    bool remind = charge == 0 && percent >= 5 && percent <= 10 && home_ready;
    if (remind) {
        int y = 290;
        int height = 54;
        if (lv_obj_get_style_height(warning, 0) != height) lv_obj_set_height(warning, height);
        lv_obj_t *caption = lv_obj_get_child(warning, 0);
        lv_opa_t opacity = LV_OPA_TRANSP;
        if (lv_obj_get_style_bg_opa(warning, 0) != opacity)
            lv_obj_set_style_bg_opa(warning, opacity, 0);
        lv_color_t ink = lv_color_hex(0xff8000);
        if (!lv_color_eq(lv_obj_get_style_text_color(caption, 0), ink))
            lv_obj_set_style_text_color(caption, ink, 0);
        if (lv_obj_get_style_y(warning, 0) != y) lv_obj_set_y(warning, y);
        const char *message = TR("电量低，请充电", "Low battery,\ncharge", "배터리 부족,\n충전하세요",
                                 "電池残量低下、\n充電してください");
        set_status_text(caption, message);
        lv_obj_remove_flag(warning, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(warning, LV_OBJ_FLAG_HIDDEN);
    }
}

static void status_update(void)
{
    unsigned state = a100_power_snapshot();
    update_warning(state);
    bool show = page() == HOME && empty_home;
    static bool fast_touch;
    if (fast_touch != show) {
        fast_touch = show;
        for (lv_indev_t *input = lv_indev_get_next(NULL); input; input = lv_indev_get_next(input)) {
            if (lv_indev_get_type(input) != LV_INDEV_TYPE_POINTER) continue;
            lv_timer_t *timer = lv_indev_get_read_timer(input);
            if (timer) lv_timer_set_period(timer, show ? 15 : LV_INDEV_REFR_PERIOD);
        }
    }
    if (!show) {
        lv_obj_add_flag(status_bar, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(status_bar, LV_OBJ_FLAG_HIDDEN);
    bool paired = home_network != HOME_UNPAIRED;
    POSIX_TM_S tm = {0};
    bool synced = paired && tal_time_check_time_sync() == OPRT_OK &&
                  tal_time_get_local_time_custom(0, &tm) == OPRT_OK;
    show_widget(clock_text, synced);
    show_widget(date_text, synced);
    show_widget(start_button, chat_available());
    status_icon(wifi_status, wifi_images[signal_level]);
    update_battery_icon(battery_status, state);
    if (!paired) return;
    set_status_text(start_caption, TR("开始聊天", "Start chat", "대화 시작", "会話を開始"));
    if (!synced) return;
    char text[32];
    snprintf(text, sizeof(text), "%02d:%02d", tm.tm_hour, tm.tm_min);
    set_status_text(clock_text, text);
    const char *format = TR("%d月%d日", "%02d/%02d", "%d월 %d일", "%d月%d日");
    if (active_language == A100_KR) {
        lv_font_glyph_dsc_t glyph = {0};
        if (!lv_font_get_glyph_dsc(page_font(), &glyph, 0xc6d4, 0) || glyph.is_placeholder ||
            !lv_font_get_glyph_dsc(page_font(), &glyph, 0xc77c, 0) || glyph.is_placeholder)
            format = "%02d/%02d";
    }
    snprintf(text, sizeof(text), format, tm.tm_mon + 1, tm.tm_mday);
    set_status_text(date_text, text);
}

static void quick_wifi(const guided_wechat_device_state_t *net)
{
    if (!ui.wifi_icon) {
        return;
    }
    unsigned level = signal_level;
    const char *status = level >= 2 ? TR("WiFi已连接", "Wi-Fi Connected", "WiFi 연결됨", "Wi-Fi接続済み") :
                         level == 1 ? TR("WiFi已断开", "Wi-Fi Disconnected", "WiFi 연결 끊김", "Wi-Fi切断") :
                                      TR("WiFi未配置", "Wi-Fi Not Configured", "WiFi 미설정", "Wi-Fi未設定");
    status_icon(ui.wifi_icon, wifi_images[level]);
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
    unsigned snapshot = a100_power_snapshot();
    bool unknown = (snapshot & 255u) == 0;
    update_battery_icon(ui.battery, snapshot);
    if (unknown) {
        lv_obj_remove_flag(ui.battery_unknown, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(ui.battery_unknown, LV_OBJ_FLAG_HIDDEN);
    }
}

static lv_obj_t *carousel_buttons[2];

static void select_carousel(bool animation)
{
    if (ui.animation == animation) return;
    ui.animation = animation;
    save_display();
    // Reflect an incoming App upload without rebuilding sliders during a drag.
    for (int i = 0; i < 2; ++i) {
        lv_obj_t *button = carousel_buttons[i];
        if (!button) continue;
        bool active = i == animation;
        lv_obj_set_style_bg_color(button, lv_color_hex(active ? WHITE : SLATE), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(button, 0), lv_color_hex(active ? 0 : WHITE), 0);
    }
}

static void shortcuts(void)
{
    image_at(&art_arrow_alpha, 147, 22);
    for (int i = 0; i < 2; ++i) {
        bool active = i == ui.animation;
        lv_obj_t *btn = box(ui.panel, 120, 52, 64, active ? WHITE : SLATE);
        carousel_buttons[i] = btn;
        lv_obj_set_style_radius(btn, 32, 0);
        lv_obj_align(btn, LV_ALIGN_TOP_LEFT, 30 + i * 158, 64);
        label(btn, i ? TR("动画", "Animations", "동화상", "アニメーション") : TR("图片", "Pictures", "사진", "画像"), 118, 0, active ? 0 : WHITE);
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
    ui.wifi_icon = lv_image_create(ui.panel);
    lv_obj_align(ui.wifi_icon, LV_ALIGN_TOP_LEFT, 90, 280);
    ui.wifi_text = label(ui.panel, "", LV_SIZE_CONTENT, 0, 0xcccccc);
    lv_obj_align(ui.wifi_text, LV_ALIGN_TOP_LEFT, 120, 280);
    guided_wechat_device_state_t net;
    guided_wechat_state_read(&net);
    signal_level = wifi_level(&net);
    quick_wifi(&net);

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
    bool en = english();
    if (ui.chat == 3) {
        image_at(&art_speak_1, 80, 80);
        first = &art_talk_1;
        second = &art_talk_2;
        x = 139;
        y = 172;
    } else if (ui.chat == 2) {
        image_at(&art_think_bg, 85, 80);
        if (active_language >= A100_KR)
            label(ui.panel, TR("思考中", "Thinking", "생각하고 있어요", "考え中"), 210, 95, 0x333333);
        else image_at(en ? &art_think_text_en_alpha : &art_think_text_cn_alpha, en ? 98 : 126, 260);
        first = &art_think_eyes_1;
        second = &art_think_eyes_2;
        y = 149;
    } else {
        image_at(&art_listen_bg, 80, 70);
        if (active_language >= A100_KR)
            label(ui.panel, TR("聆听中", "Listening", "듣고 있어요", "聞き取り中"), 210, 65, 0x333333);
        else image_at(en ? &art_listen_text_en_alpha : &art_listen_text_cn_alpha, en ? 85 : 90, 230);
        first = &art_listen_eye_1;
        second = &art_listen_eye_2;
        y = 152;
    }
    if (ui.chat == 2) {
        lv_obj_t *caption = label(ui.panel, ui.caption, 188, 126, 0x333333);
        ui.subtitle = caption;
        lv_label_set_long_mode(caption, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_set_height(caption, page_font()->line_height);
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
    const char *title = TR("轮播设置", "Auto Play", "자동 재생", "自動再生");
    base_text_at(title, 39, 184);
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

    caption = label(ui.panel, TR("轮播间隔", "Auto Play Interval", "재생 간격", "再生間隔"), LV_SIZE_CONTENT, 0, WHITE);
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

static bool reset_in_progress;
static const uint16_t sleep_minutes[] = {0, 5, 10, 30, 60, 120, 180, 360, 720, 1440};
#define SLEEP_COUNT (sizeof(sleep_minutes) / sizeof(sleep_minutes[0]))
static uint8_t sleep_index;
static uint32_t idle_generation, idle_seen, idle_since;
static lv_obj_t *sleep_check;

void a100_idle_activity(void)
{
    __atomic_add_fetch(&idle_generation, 1, __ATOMIC_RELAXED);
}

bool a100_idle_current(uint32_t generation)
{
    return generation == __atomic_load_n(&idle_generation, __ATOMIC_RELAXED);
}

static void load_sleep(void)
{
    uint8_t *value = NULL;
    size_t len = 0;
    sleep_index = 2; // Legacy A100 default: ten minutes.
    if (tal_kv_get(A100_SLEEP_KEY, &value, &len) == OPRT_OK && value && len == 1 && *value < SLEEP_COUNT)
        sleep_index = *value;
    if (value) tal_kv_free(value);
    idle_since = lv_tick_get();
}

static void option_click(lv_event_t *event)
{
    if (ui.dirty || ui.priority >= 2) {
        return;
    }
    unsigned index = (uintptr_t)lv_event_get_user_data(event);
    if (page() == LANGUAGE) {
        if (pending_language || selected_language >= 0 || index >= A100_LANG_COUNT ||
            !(available_languages & (1u << index))) return;
        selected_language = (int)index;
        ui.priority = 0;
        lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
    } else if (page() == CHAT_MODE) {
        uint8_t mode = index;
        ai_ui_notify_action(AI_UI_ACT_VOICE_MODE, &mode, sizeof(mode));
    } else if (page() == TIMEOUT) {
        if (index >= SLEEP_COUNT) return;
        uint8_t next = (uint8_t)index;
        if (next != sleep_index && tal_kv_set(A100_SLEEP_KEY, &next, sizeof(next)) != OPRT_OK) {
            settings_hint(TR("保存失败", "Save failed", "저장 실패", "保存失敗"));
            return;
        }
        sleep_index = next;
        a100_idle_activity();
        if (sleep_check) {
            lv_obj_set_parent(sleep_check, lv_event_get_target(event));
            lv_obj_align(sleep_check, LV_ALIGN_RIGHT_MID, -20, 0);
        }
    }
}

static void option_list(page_t p)
{
    const a100_art_t *languages[] = {&art_lang_en_text_alpha, &art_lang_cn_text_alpha,
                                     &art_lang_kr_text_alpha, &art_lang_jp_text_alpha};
    const char *modes[] = {TR("自由对话", "Free mode", "자유 모드", "自由会話"), TR("唤醒对话", "Wake-up mode", "깨우기 모드", "ウェイクアップ")};
    const char *times[] = {TR("从不", "Never", "사용 안 함", "なし"), TR("5分钟", "5 Minutes", "5분", "5分"), TR("10分钟", "10 Minutes", "10분", "10分"),
                           TR("30分钟", "30 Minutes", "30분", "30分"), TR("1小时", "1 Hour", "1시간", "1時間"), TR("2小时", "2 Hours", "2시간", "2時間"),
                           TR("3小时", "3 Hours", "3시간", "3時間"), TR("6小时", "6 Hours", "6시간", "6時間"), TR("12小时", "12 Hours", "12시간", "12時間"),
                           TR("24小时", "24 Hours", "24시간", "24時間")};
    unsigned count = p == LANGUAGE ? sizeof(languages) / sizeof(languages[0]) :
                     p == CHAT_MODE ? sizeof(modes) / sizeof(modes[0]) : sizeof(times) / sizeof(times[0]);
    lv_obj_t *title = base_text_at(p == LANGUAGE ? TR("语言", "Language", "언어", "言語") : p == CHAT_MODE ? TR("AI模式", "AI mode", "AI 모드", "AIモード") :
            TR("自动休眠", "Screen Timeout", "자동 화면 끄기", "自動スリープ"), 39, 212);
    lv_obj_t *list = settings_list();
    if (p == LANGUAGE) language_title = title;
    unsigned row = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (p == LANGUAGE && !(available_languages & (1u << i))) continue;
        lv_obj_t *card = box(list, 280, 70, row++ * 80, SLATE);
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
        if ((p == LANGUAGE && i == active_language) || (p == TIMEOUT && i == sleep_index) ||
            (p == CHAT_MODE && i == ui.voice_mode)) {
            const lv_image_dsc_t *img = unpack(&art_selected_alpha);
            if (img) {
                lv_obj_t *check = lv_image_create(card);
                if (p == TIMEOUT) sleep_check = check;
                lv_image_set_src(check, img);
                lv_obj_align(check, LV_ALIGN_RIGHT_MID, -20, 0);
            }
        }
    }
}

// Legacy coordinates are relative to the settings content area below the header.
enum { RESET_TOP = 68, RESET_BUTTON_Y = RESET_TOP + 160, RESET_BUTTON_HEIGHT = 52 };

static void reset_confirmation(void)
{
    if (reset_in_progress) {
        label(ui.panel, TR("正在还原，请勿断电", "Resetting. Keep power on", "초기화...", "初期化中..."), 290, 0, WHITE);
        return;
    }
    const int y = RESET_BUTTON_Y;
    const lv_font_t *face = base_font();
    lv_obj_t *tip = label(ui.panel, TR("确定要还原所有数据？", "Are you sure to reset all data?", "모든 데이터를 초기화하시겠습니까?", "すべてのデータをリセットしますか？"), 320, 0, WHITE);
    lv_obj_set_style_text_font(tip, face, 0);
    lv_obj_align(tip, LV_ALIGN_TOP_MID, 0, RESET_TOP + 80);
    for (unsigned i = 0; i < 2; ++i) {
        lv_obj_t *btn = box(ui.panel, 120, RESET_BUTTON_HEIGHT, y, i ? 0xbbbbbb : 0xff0000);
        lv_obj_align(btn, LV_ALIGN_TOP_LEFT, 50 + 138 * i, y);
        lv_obj_set_style_radius(btn, 32, 0);
        const char *title = i ? TR("取消", "Cancel", "취소", "キャンセル") : TR("确认", "Confirm", "확인", "確認");
        lv_obj_t *caption = label(btn, title, 120, 0, WHITE);
        lv_obj_set_style_text_font(caption, face, 0);
    }
}

static void system_settings(void)
{
    base_text_at(TR("系统设置", "System Setting", "기기 설정", "システム設定"), 39, 212);
    lv_obj_t *list = settings_list();
    const struct {
        const char *title;
        const a100_art_t *icon;
    } items[] = {
        [SYS_LANGUAGE]   = {TR("语言", "Language", "언어", "言語"), &art_lang_setting_icon_alpha},
        [SYS_PICTURES]   = {TR("图片管理", "Manage Pictures", "사진 관리", "画像管理"), &art_pic_manage_icon_alpha},
        [SYS_ANIMATIONS] = {TR("动画管理", "Manage Animations", "동화상 관리", "アニメーション管理"), &art_ani_manage_icon_alpha},
        [SYS_AI]         = {TR("AI模式", "AI mode", "AI 모드", "AIモード"), &art_ai_mode_icon_alpha},
        [SYS_CHEER]      = {TR("应援灯", "Cheering Light", "조명", "応援ライト"), &art_cheer_light},
        [SYS_SLEEP]      = {TR("自动休眠", "Screen Timeout", "자동 화면 끄기", "自動スリープ"), &art_power_off_icon_alpha},
        [SYS_RESET]      = {TR("系统还原", "System Reset", "기기 초기화", "システム初期化"), &art_reset_icon_alpha},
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

static a100_album_state_t album;

static void refresh_about_memory(void)
{
    uint64_t available, total;
    if (!ui.about_memory || !a100_capacity_take(&available, &total)) return;
    const uint64_t mb = 1024U * 1024U;
    if (!total || available > total) return;
    unsigned hundredths = (unsigned)((available * 100 + mb / 2) / mb);
    char value[40];
    snprintf(value, sizeof(value), "%u.%02u MB/%u MB", hundredths / 100,
             hundredths % 100, (unsigned)(total / mb));
    lv_label_set_text(ui.about_memory, value);
}

static const char *auth_text(void)
{
    switch (a100_auth_state()) {
    case A100_AUTH_READY: return TR("已授权", "Authorized", "인증 완료", "認証済み");
    case A100_AUTH_MISSING: return TR("未授权", "Not authorized", "미인증", "未認証");
    default: return TR("授权异常", "Auth error", "인증 오류", "認証エラー");
    }
}

static void about(void)
{
    base_text_at(TR("关于", "About", "정보", "情報"), 39, 184);
    lv_obj_t *list = settings_list();
    char counts[2][16];
    const char memory[] = "--";
    for (unsigned i = 0; i < 2; ++i)
        snprintf(counts[i], sizeof(counts[i]), "%u", album.count[i]);
    const struct {
        const char *title;
        const char *value;
    } fields[] = {
        {TR("产品名称", "Product Name", "기기명", "製品名"), "POKI"},
        {TR("型号", "Model Name", "모델명", "型番"), "A100"},
        {TR("固件版本", "Firmware Version", "버전", "ファームウェア"), "V" PROJECT_VERSION},
        {TR("授权状态", "Authorization", "인증 상태", "認証状態"), auth_text()},
        {TR("内存", "Memory", "메모리", "メモリ"), memory},
        {TR("图片总数", "Pictures Total", "사진 (개)", "画像数"), counts[0]},
        {TR("动画总数", "Animations Total", "동화상 (개)", "アニメーション数"), counts[1]},
        {TR("IP地址", "IP Address", "IP 주소", "IPアドレス"), NULL},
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
        if (fields[i].value == memory) {
            ui.about_memory = value;
            a100_capacity_request();
        } else if (!fields[i].value) {
            ui.about_ip = value;
        }
    }
    refresh_about_ip();
}

// The preview is local. A swipe never changes the active cloud role.
static a100_role_view_t roles = {.current = A100_ROLE_NONE};
static uint8_t preview = A100_ROLE_NONE;
static uint32_t role_feedback_at;

static bool role_present(uint8_t slot)
{
    return slot < A100_ROLE_COUNT && (roles.occupied & (1u << slot));
}

static void browse_role(int step)
{
    if (roles.status == ROLE_SWITCHING || !roles.occupied) return;
    int slot = role_present(preview) ? preview : step > 0 ? -1 : A100_ROLE_COUNT;
    for (int i = 0; i < A100_ROLE_COUNT; ++i) {
        slot = (slot + step + A100_ROLE_COUNT) % A100_ROLE_COUNT;
        if (role_present(slot)) {
            preview = slot;
            ui.dirty = true;
            return;
        }
    }
}

static void focus_role(void)
{
    preview = roles.current;
    if (!role_present(preview)) browse_role(1);
}

static a100_media_t *role_image;
static lv_image_dsc_t role_descriptor;
static lv_obj_t *role_widget, *role_placeholder;
static uint32_t next_frame;
static bool panda_visible;

static void release_role_image(void)
{
    if (role_image) {
        lv_image_cache_drop(&role_descriptor);
        a100_media_free(role_image);
        role_image = NULL;
    }
    role_widget = NULL;
}

#include "a100_chat_hints.h"


static void clear_panel(void);

static unsigned album_pos[2];
static uint32_t shown_id, selected_id, deleting_id, shown_at, prefetched_id;
static uint32_t delete_press_id;
static lv_obj_t *album_controls;

static bool manager(void)
{
    return page() == PICTURES || page() == ANIMATIONS;
}

static bool gallery(void)
{
    return manager() || page() == HOME;
}

static bool animated_group(void)
{
    return page() == ANIMATIONS || (page() == HOME && ui.animation);
}

static void album_select(int step)
{
    bool gif = animated_group();
    unsigned count = album.count[gif];
    unsigned *pos = &album_pos[gif];
    if (*pos >= count) *pos = count ? count - 1 : 0;
    if (count && step) *pos = (*pos + count + step) % count;
    selected_id = count ? a100_album_at(gif, *pos) : 0;
    empty_home = page() == HOME && !selected_id;
    if (!empty_home) lv_obj_add_flag(status_bar, LV_OBJ_FLAG_HIDDEN);
    delete_press_id = 0;
    if (manager() && album_controls) lv_obj_add_flag(album_controls, LV_OBJ_FLAG_HIDDEN);
    if (!selected_id) {
        a100_media_request(-1, -1);
        clear_panel();
        shown_id = 0;
        if (page() == HOME) {
            lv_obj_set_style_bg_color(ui.panel, lv_color_hex(YELLOW), 0);
            image_at(&art_no_pic_icon, 108, 137);
            status_update();
        } else {
            label(ui.panel, gif ? TR("暂无动画", "No animations", "동화상 없음", "アニメーションなし") : TR("暂无图片", "No pictures", "사진 없음", "画像なし"),
                  240, 0, WHITE);
        }
        return;
    }
    media_pending = true;
    if (selected_id != prefetched_id) a100_media_request(selected_id, MEDIA_HOME);
    prefetched_id = 0;
}

static lv_obj_t *album_badge(int width, int height, int y, uint32_t color)
{
    lv_obj_t *item = box(ui.panel, width, height, y, color);
    lv_obj_set_style_bg_opa(item, LV_OPA_80, 0);
    lv_obj_set_style_radius(item, 18, 0);
    return item;
}

enum { ACTION_Y = 253, ACTION_H = 46, ACTION_W = 100, ACTION_GAP = 12,
       DELETE_X = 180 - ACTION_W - ACTION_GAP / 2, CANCEL_X = 180 + ACTION_GAP / 2 };

static bool in_album_button(int left, int x, int y)
{
    return x >= left && x < left + ACTION_W && y >= ACTION_Y && y < ACTION_Y + ACTION_H;
}

static void album_actions(void)
{
    char position[32];
    bool gif = animated_group();
    snprintf(position, sizeof(position), "%u / %u", album_pos[gif] + 1, album.count[gif]);
    label(album_badge(112, 36, 25, 0x141414), position, 106, 0, WHITE);
    album_controls = box(ui.panel, ACTION_W * 2 + ACTION_GAP, ACTION_H, ACTION_Y, 0);
    lv_obj_set_style_bg_opa(album_controls, LV_OPA_TRANSP, 0);
    for (int i = 0; i < 2; ++i) {
        lv_obj_t *btn = box(album_controls, ACTION_W, ACTION_H, 0, i ? 0xbbbbbb : 0xff0000);
        lv_obj_align(btn, LV_ALIGN_TOP_LEFT, i * (ACTION_W + ACTION_GAP), 0);
        label(btn, i ? TR("取消", "Cancel", "취소", "キャンセル") : TR("删除", "Delete", "삭제", "削除"), ACTION_W - 4, 0, WHITE);
    }
}

static void album_tap(int x, int y)
{
    if (!album_controls || media_pending || deleting_id) return;
    if (in_album_button(CANCEL_X, x, y)) {
        back();
        return;
    }
    if (delete_press_id && delete_press_id == shown_id && shown_id == selected_id &&
        !media_pending && !deleting_id && in_album_button(DELETE_X, x, y)) {
        if (a100_album_delete(shown_id)) deleting_id = shown_id;
        else settings_hint(TR("删除失败", "Delete failed", "삭제 실패", "削除失敗"));
    }
}

static void album_poll(void)
{
    a100_album_state_t fresh = a100_album_state();
    if (fresh.revision != album.revision) {
        bool changed = gallery() && (fresh.count[animated_group()] != album.count[animated_group()] ||
                                     (deleting_id && fresh.removed == deleting_id && !fresh.failed));
        // Only a validated, committed App transfer changes latest. Boot scans and
        // deletions must not undo a manual selection.
        if (fresh.latest && fresh.latest != album.latest) {
            bool gif = (fresh.latest & 1u) != 0;
            if (fresh.count[gif] && a100_album_at(gif, fresh.count[gif] - 1) == fresh.latest) {
                // Same-group appends keep the current frame, timer and prefetch.
                if (page() == HOME)
                    changed = ui.animation != gif || !album.count[gif] || fresh.count[gif] <= album.count[gif];
                select_carousel(gif);
                PR_NOTICE("A100 carousel app id=%u animation=%d", fresh.latest, gif);
            }
        }
        album = fresh;
        if (deleting_id && fresh.removed == deleting_id) {
            deleting_id = 0;
            if (fresh.failed && manager()) {
                settings_hint(TR("删除失败", "Delete failed", "삭제 실패", "削除失敗"));
                ui.dirty = true;
            }
        }
        if (page() == ABOUT) ui.dirty = true;
        if (changed && !ui.dirty) {
            album_select(0);
        }
    }
    if (page() != HOME || ui.dirty || media_pending || !ui.autoplay || album.count[ui.animation] < 2)
        return;
    // Decode one frame ahead. The timer controls presentation, not the start of Flash I/O.
    if (!prefetched_id && role_image) {
        unsigned next = (album_pos[ui.animation] + 1) % album.count[ui.animation];
        prefetched_id = a100_album_at(ui.animation, next);
        if (prefetched_id) a100_media_request(prefetched_id, MEDIA_HOME);
    }
    if (!ui.pressed && lv_tick_elaps(shown_at) >= ui.seconds * 1000u) album_select(1);
}


static void clear_panel(void)
{
    media_pending = false;
    home_frame_visible = false;
    prefetched_id = 0;
    album_controls = NULL;
    delete_press_id = 0;
    ui.subtitle = NULL;
    sleep_check = NULL;
    language_title = language_exit = NULL;
    ui.battery = ui.battery_unknown = NULL;
    ui.wifi_icon = ui.wifi_text = NULL;
    ui.frame = ui.volume_bar = ui.volume_text = ui.about_ip = ui.about_memory = NULL;
    carousel_buttons[0] = carousel_buttons[1] = NULL;
    lv_obj_clean(ui.panel);
    role_placeholder = NULL;
    panda_visible = false;
    release_role_image();
    while (used) {
        lv_image_dsc_t *img = &images[--used];
        lv_image_cache_drop(img);
        tal_psram_free((void *)img->data);
    }
}

static void request_chat(void)
{
    media_pending = true;
    int kind = ui.chat == 3 ? MEDIA_SPEAK : ui.chat == 2 ? MEDIA_THINK : MEDIA_LISTEN;
    a100_media_request(role_present(roles.current) ? (int)roles.current : -1, kind);
}

static void chat_hint(void)
{
    if (ui.chat != 1 && ui.chat != 2) return;
    bool en = english();
    if (active_language >= A100_KR) {
        const char *message = ui.chat == 1 ? TR("聆听中", "Listening", "듣고 있어요", "聞き取り中") : TR("思考中", "Thinking", "생각하고 있어요", "考え中");
        lv_obj_t *caption = label(ui.panel, message, 220, 0, WHITE);
        lv_obj_align(caption, LV_ALIGN_BOTTOM_MID, 0, -20);
        return;
    }
    lv_obj_t *hint = lv_image_create(ui.panel);
    lv_image_set_src(hint, ui.chat == 1 ? (en ? &hint_listen_text_en : &hint_listen_text_cn)
                                        : (en ? &hint_think_text_en : &hint_think_text_cn));
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -20);
}

static lv_obj_t *full_frame(lv_obj_t *parent, a100_media_t *image, lv_image_dsc_t *descriptor)
{
    *descriptor = (lv_image_dsc_t){
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_ARGB8888,
                   .w = image->width, .h = image->height, .stride = image->width * 4},
        .data = (const uint8_t *)image->pixels, .data_size = image->width * image->height * 4,
    };
    lv_obj_t *widget = lv_image_create(parent);
    lv_image_set_src(widget, descriptor);
    unsigned shorter = image->width < image->height ? image->width : image->height;
    // Center-crop both the role preview and chat without stretching.
    unsigned scale = (360u * 256 + shorter - 1) / shorter;
    lv_image_set_scale(widget, scale);
    lv_obj_center(widget);
    lv_obj_remove_flag(widget, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return widget;
}

static struct {
    lv_obj_t *layer, *widget;
    a100_media_t *image;
    lv_image_dsc_t descriptor;
    unsigned slot;
    uint32_t started, next;
} shake;

static void close_shake(void)
{
    if (!shake.layer) return;
    lv_obj_delete(shake.layer);
    lv_image_cache_drop(&shake.descriptor);
    a100_media_free(shake.image);
    shake.image = NULL;
    shake.layer = shake.widget = NULL;
}

static void shake_tick(void)
{
    unsigned slot = 0;
    a100_media_t *image = a100_shake_take(&slot);
    bool allowed = !ui.chat && page() != TALK && page() != POWER && !reset_in_progress &&
                   role_present(roles.current);
    if (shake.layer && (!allowed || roles.current != shake.slot || lv_tick_elaps(shake.started) >= 5000))
        close_shake();
    if (image && (!allowed || slot != roles.current)) {
        a100_media_free(image);
        return;
    }
    if (image) {
        close_shake();
        shake.image = image;
        shake.slot = slot;
        shake.layer = box(lv_screen_active(), 360, 360, 0, 0x221a15);
        lv_obj_set_style_bg_opa(shake.layer, LV_OPA_80, 0);
        lv_obj_add_flag(shake.layer, LV_OBJ_FLAG_CLICKABLE);
        shake.widget = full_frame(shake.layer, image, &shake.descriptor);
        shake.started = lv_tick_get();
        shake.next = shake.started + 100;
        a100_idle_activity();
        a100_shake_sound();
        PR_NOTICE("A100 shake play slot=%u", slot + 1);
    } else if (shake.layer && (int32_t)(lv_tick_get() - shake.next) >= 0) {
        int delay = a100_media_next(shake.image);
        if (delay <= 0) { close_shake(); return; }
        shake.next = lv_tick_get() + delay;
        lv_image_cache_drop(&shake.descriptor);
        lv_obj_invalidate(shake.widget);
    }
}

static void update_role_image(void)
{
    if (page() == TALK && (ui.chat == 4 || home_network != HOME_ONLINE)) return;
    if (page() == ROLE && !ui.online) return;
    if (page() != ROLE && page() != TALK && !gallery()) return;
    bool missing = false;
    a100_media_t *image = prefetched_id ? NULL : a100_media_take(&missing);
    // Keep the previous scene live until a complete first frame or a confirmed miss.
    if (!image && missing && media_pending) {
        media_pending = false;
        if (gallery()) {
            clear_panel();
            shown_id = selected_id;
            shown_at = lv_tick_get();
            lv_obj_set_style_bg_color(ui.panel, lv_color_hex(0), 0);
            label(ui.panel, TR("加载失败", "Load failed", "불러오기 실패", "ロード失敗"), 240, 0, WHITE);
            if (manager()) album_actions();
        } else if (page() == TALK) {
            clear_panel();
            panda_visible = true;
            conversation();
        } else if (role_placeholder) {
            if (role_widget) lv_obj_delete(role_widget);
            release_role_image();
            bool loading = a100_preview_configured(preview);
            lv_label_set_text(role_placeholder, loading ?
                TR("加载中...", "Loading...", "로딩 중...", "読み込み中...") :
                TR("暂无图片", "No image", "사진 없음", "画像なし"));
            lv_obj_remove_flag(role_placeholder, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }
    if (image) {
        media_pending = false;
        if (gallery()) {
            clear_panel();
            shown_id = selected_id;
            shown_at = lv_tick_get();
            lv_obj_set_style_bg_color(ui.panel, lv_color_hex(0), 0);
            if (manager()) album_actions();
        } else if (page() == TALK) {
            clear_panel();
            chat_hint();
        } else {
            if (role_widget) lv_obj_delete(role_widget);
            release_role_image();
            if (role_placeholder) lv_obj_add_flag(role_placeholder, LV_OBJ_FLAG_HIDDEN);
        }
        role_image = image;
        role_widget = full_frame(ui.panel, image, &role_descriptor);
        lv_obj_move_to_index(role_widget, 0);
        if (page() == HOME) {
            home_frame_visible = true;
            update_warning(a100_power_snapshot());
        }
        next_frame = lv_tick_get() + 100;
    } else if (role_image && role_image->animation && (int32_t)(lv_tick_get() - next_frame) >= 0) {
        int delay = a100_media_next(role_image);
        next_frame = lv_tick_get() + (delay > 0 ? delay : 1000);
        lv_image_cache_drop(&role_descriptor);
        lv_obj_invalidate(role_widget);
    }
}

enum { ROLE_BUTTON_W = 124, ROLE_BUTTON_H = 46, ROLE_BUTTON_Y = 268 };
static bool role_tap_candidate;

static bool inside_role_button(int x, int y)
{
    return x >= 180 - ROLE_BUTTON_W / 2 && x < 180 + ROLE_BUTTON_W / 2 &&
           y >= ROLE_BUTTON_Y && y < ROLE_BUTTON_Y + ROLE_BUTTON_H;
}

static void role_picker(void)
{
    const char *status = NULL;
    switch (roles.status) {
    case ROLE_SWITCHING: status = TR("切换中", "Switching...", "변경...", "切替中..."); break;
    case ROLE_SUCCESS: status = TR("切换成功", "Switched", "변경 완료", "切替完了"); break;
    case ROLE_FAILED: status = TR("切换失败", "Switch failed", "변경 실패", "切替失敗"); break;
    case ROLE_OFFLINE: status = TR("未联网", "Offline", "오프라인", "オフライン"); break;
    case ROLE_CHAT: status = TR("请先退出对话", "Exit chat first", "먼저 대화를 끝내세요", "会話を終了してください"); break;
    case ROLE_SAVING: status = TR("保存中", "Saving...", "저장...", "保存中"); break;
    case ROLE_SYNCING: status = TR("同步中", "Sync pending", "동기화 대기", "同期中"); break;
    default: break;
    }
    if (status) {
        lv_obj_t *notice = box(ui.panel, 200, 40, 54, 0x161616);
        lv_obj_set_style_bg_opa(notice, LV_OPA_80, 0);
        lv_obj_set_style_radius(notice, 16, 0);
        label(notice, status, 192, 0, roles.status == ROLE_SUCCESS ? 0x47d5a0 : WHITE);
    }
    if (!role_present(preview)) {
        label(ui.panel, TR("暂无角色", "No roles", "친구 없음", "ロールなし"), 220, 0, 0xaaaaaa);
        base_text_at(TR("退出", "Exit", "나가기", "終了"), 332, 132);
        return;
    }

    a100_media_request(preview, MEDIA_PREVIEW);
    role_placeholder = label(ui.panel, "", 190, 0, 0x9c9c9c);
    lv_obj_add_flag(role_placeholder, LV_OBJ_FLAG_HIDDEN);
    media_pending = true;
    bool current = preview == roles.current;
    bool busy = roles.status == ROLE_SWITCHING;
    lv_obj_t *button = box(ui.panel, ROLE_BUTTON_W, ROLE_BUTTON_H, ROLE_BUTTON_Y, current || busy ? 0x2a2a2a : 0x62c1ff);
    lv_obj_set_style_bg_opa(button, LV_OPA_70, 0);
    lv_obj_set_style_radius(button, 16, 0);
    label(button, busy ? TR("切换中", "Switching...", "변경...", "切替中...") :
          current ? TR("当前", "Current", "현재", "現在") : TR("确认", "Confirm", "확인", "確認"), ROLE_BUTTON_W - 8, 0, current ? 0x9c9c9c : WHITE);
}

static void role_tap(int x, int y)
{
    if (!ui.online) return;
    if (!roles.occupied) {
        if (y >= 306) back();
        return;
    }
    if (roles.status == ROLE_SWITCHING) return;
    if (!media_pending && inside_role_button(x, y) && role_present(preview)) {
        if (preview == roles.current) {
            back();
            return;
        }
        a100_role_pick_t pick = {.revision = roles.revision, .slot = preview};
        ai_ui_notify_action(AI_UI_ACT_A100_ROLE, (uint8_t *)&pick, sizeof(pick));
        roles.status = ROLE_SWITCHING;
        role_feedback_at = lv_tick_get();
        ui.dirty = true;
    }
}

static void draw(void)
{
    page_t p = page();
    ui.dirty = ui.pressed = chat_tap = false;
    static page_t previous_page;
    bool same_page = previous_page == p;
    previous_page = p;
    // The warning is a screen sibling, so panel cleanup cannot hide it.
    if (!same_page) {
        home_frame_visible = false;
        if (p == HOME) empty_home = false;
        update_warning(a100_power_snapshot());
    }
    if (same_page && p == ROLE && ui.online && role_image && role_present(preview)) {
        // Child zero is the current full-screen image. Replace only the controls.
        while (lv_obj_get_child_count(ui.panel) > 1)
            lv_obj_delete(lv_obj_get_child(ui.panel, -1));
        role_picker();
        return;
    }
    if (same_page && p == TALK && ui.chat != 4 && home_network == HOME_ONLINE) {
        request_chat();
        return;
    }
    PR_NOTICE("A100 UI page=%d chat=%d", p, ui.chat);
    if (p != HOME) lv_obj_add_flag(status_bar, LV_OBJ_FLAG_HIDDEN);
    if (p == HOME) {
        // Keep the outgoing scene until update_role_image can swap in the first
        // decoded frame. album_select handles the actual empty-album artwork.
        album_select(0);
        if (!same_page && media_pending) {
            // Block old page controls without taking a second framebuffer.
            lv_obj_t *shield = box(ui.panel, 360, 360, 0, 0);
            lv_obj_set_style_bg_opa(shield, LV_OPA_TRANSP, 0);
            lv_obj_add_flag(shield, LV_OBJ_FLAG_CLICKABLE);
        }
        return;
    }
    clear_panel();
    a100_media_request(-1, -1);
    if (p == ROLE && !ui.online) {
        lv_obj_set_style_bg_color(ui.panel, lv_color_hex(WHITE), 0);
        show_connection_issue();
        return;
    }
    uint32_t bg = (p == TALK || p == GUIDE || p == NO_NETWORK) ? WHITE : 0;
    lv_obj_set_style_bg_color(ui.panel, lv_color_hex(bg), 0);
    switch (p) {
    case POWER:
        image_at(&art_Power_off_2, 90, 90);
        return;
    case PICTURES:
    case ANIMATIONS:
        album_select(0);
        return;
    case NO_NETWORK:
        show_connection_issue();
        return;
    case RESET_CONFIRM:
        reset_confirmation();
        return;
    case HOME: // Handled before clearing the outgoing scene.
        return;
    case TALK:
        if (home_network != HOME_ONLINE) {
            show_connection_issue();
            return;
        }
        if (ui.chat == 4) {
            label(ui.panel, TR("语音连接中…", "Connecting to voice…", "음성 연결 중…", "音声接続中…"), 310, 0, 0x303030);
            return;
        }
        request_chat();
        return;
    case SETTINGS:
        base_text_at(TR("设置", "Settings", "설정", "設定"), 39, 184);
        menu();
        break;
    case QUICK:
        shortcuts();
        return;
    case ROLE:
        role_picker();
        return;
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
        const char *url = active_language == A100_CN ? "https://tuyaopen.ai/zh/docs/quick-start/device-network-configuration#add-device" :
                             "https://tuyaopen.ai/docs/quick-start/device-network-configuration";
        label(ui.panel, TR("扫码查看配网教程", "Scan for guide", "QR 안내", "QRコードをスキャン"), 220, -123, 0);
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
    lv_obj_t *exit_label = base_text_at(TR("退出", "Exit", "나가기", "終了"), 332, 132);
    if (p == LANGUAGE) language_exit = exit_label;
    if (p == GUIDE) {
        lv_obj_set_style_text_color(exit_label, lv_color_black(), 0);
    }
}

static bool in_chat_button(int x, int y)
{
    const int margin = 12;
    return x >= START_X - margin && x < START_X + START_W + margin &&
           y >= START_Y - margin && y < START_Y + START_H + margin;
}

static void tap(int x, int y)
{
    page_t p = page();
    if (chat_tap && chat_available() && in_chat_button(x, y)) {
        guided_wechat_device_state_t net;
        guided_wechat_state_read(&net);
        if (home_connection(&net) != HOME_UNPAIRED)
            ai_ui_notify_action(AI_UI_ACT_A100_START_CHAT, NULL, 0);
    } else if (p == QUICK) {
        if (y >= 64 && y < 116 && ((x >= 30 && x < 150) || (x >= 188 && x < 308))) {
            if (ui.animation == (x >= 188)) {
                return;
            }
            select_carousel(x >= 188);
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
        if (y >= RESET_BUTTON_Y && y < RESET_BUTTON_Y + RESET_BUTTON_HEIGHT) {
            if (x >= 188 && x < 308) {
                back();
            } else if (x >= 50 && x < 170) {
                if (reset_in_progress) return;
                reset_in_progress = true;
                ui.dirty = true;
                ai_ui_notify_action(AI_UI_ACT_A100_SYSTEM_RESET, NULL, 0);
            }
        }
    } else if (manager()) {
        if (y >= 315) back();
        else album_tap(x, y);
    } else if (p == ROLE) {
        role_tap(x, y);
    } else if (y >= 306 && ui.depth) {
        back();
    } else if (p == SETTINGS) {
        const page_t items[] = {ROLE, PLAY, SYSTEM, ABOUT};
        if (x >= 56 && x < 304 && (x < 172 || x >= 188) &&
            ((y >= 80 && y < 170) || (y >= 190 && y < 280))) {
            push(items[(y >= 190) * 2 + (x >= 188)]);
            if (page() == ROLE) {
                focus_role();
                ai_ui_notify_action(AI_UI_ACT_A100_ROLE, NULL, 0);
            }
        }
    }
}

static void touch(lv_event_t *event)
{
    lv_indev_t *input = lv_indev_active();
    if (!input || ui.dirty || reset_in_progress || (pending_language && page() == LANGUAGE) || page() == POWER || ui.priority >= 2) {
        ui.pressed = false;
        return;
    }
    lv_point_t point;
    lv_indev_get_point(input, &point);
    if (lv_event_get_code(event) == LV_EVENT_PRESSED) {
        // Only a tap that began on the same visible item can delete it.
        delete_press_id = manager() && album_controls && !media_pending && !deleting_id &&
                          in_album_button(DELETE_X, point.x, point.y) ? shown_id : 0;
        role_tap_candidate = inside_role_button(point.x, point.y);
        chat_tap = chat_available() && in_chat_button(point.x, point.y);
        ui.origin = point;
        ui.pressed = true;
        return;
    }
    if (!ui.pressed) {
        return;
    }
    int dx = point.x - ui.origin.x, dy = point.y - ui.origin.y;
    if (delete_press_id && (abs(dx) > 8 || abs(dy) > 8 || !in_album_button(DELETE_X, point.x, point.y)))
        delete_press_id = 0;
    if (page() == ROLE && (abs(dx) > 8 || abs(dy) > 8 || !inside_role_button(point.x, point.y))) {
        // A drag that returns to the button must not become a confirmation.
        role_tap_candidate = false;
    }
    if (lv_event_get_code(event) == LV_EVENT_PRESSING) return;
    ui.pressed = false;
    if (gallery() && abs(dx) >= 48 && abs(dx) > abs(dy)) {
        if (!deleting_id && album.count[animated_group()] > 1)
            album_select(dx < 0 ? 1 : -1);
        return;
    }
    if (page() == ROLE && dy <= -32 && -dy > abs(dx)) {
        back();
        return;
    }
    if (page() == ROLE && abs(dx) >= 48 && abs(dx) > abs(dy)) {
        if (ui.online) browse_role(dx < 0 ? 1 : -1);
        return;
    }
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
    } else if (page() == HOME && empty_home && abs(dx) <= 22 && abs(dy) <= 22) {
        tap(point.x, point.y);
    } else if (abs(dx) <= 12 && abs(dy) <= 12) {
        if (page() != ROLE || !roles.occupied || role_tap_candidate) tap(point.x, point.y);
    }
}
static void refresh_network(void)
{
    guided_wechat_device_state_t net;
    guided_wechat_state_read(&net);
    home_network_t next = home_connection(&net);
    if (next != home_network) {
        chat_tap = false;
        if (page() == TALK) ui.dirty = true;
        if (page() == ROLE) ui.dirty = true;
        if (page() == NO_NETWORK) {
            if (next == HOME_ONLINE) back();
            else ui.dirty = true;
        }
        home_network = next;
    }
    bool online = next == HOME_ONLINE;
    // Provisioning runs in the background. Network changes never replace the home screen.
    if (online && ui.priority == 2) {
        ui.priority = 0;
        lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
    }
    if (page() != POWER) {
        if (!online && ui.online && ui.chat) {
            bool was_talking = page() == TALK;
            ui.chat = 0;
            ui.depth = 0;
            ui.dirty = true;
            if (was_talking && next != HOME_ONLINE) {
                ui.offline_at = lv_tick_get();
                push(NO_NETWORK);
            }
        } else if (online && !ui.online && ui.chat && !ui.depth) {
            push(TALK);
        }
    }
    if (page() == ROLE && online != ui.online) {
        if (online) {
            focus_role();
            ai_ui_notify_action(AI_UI_ACT_A100_ROLE, NULL, 0);
        }
        ui.dirty = true;
    }
    ui.online = online;
    refresh_about_ip();
    signal_level = wifi_level(&net);
    quick_wifi(&net);
}

// Only the LVGL thread creates fonts. The TTF data stays in PSRAM for its lifetime.
// The original locale key stores CN as 0 and EN as 1, opposite to the menu.
static unsigned locale_index(unsigned language)
{
    return language <= 1 ? 1 - language : language;
}

static void apply_font(lv_font_t *font, uint8_t *bytes, size_t size, uint8_t language)
{
    lv_font_t *previous = external_font;
    uint8_t *old_bytes = font_bytes;
    // Language rows are images. Keep them and the scroll position while loading.
    bool keep_list = language_title && page() == LANGUAGE && pending_language;
    if (keep_list) {
        if (language_exit) {
            lv_obj_delete(language_exit);
            language_exit = NULL;
        }
        lv_label_set_text(language_title, "...");
        lv_obj_set_style_text_font(language_title, ai_ui_get_text_font(), 0);
    } else if (previous) clear_panel();
    active_language = language;
    external_font = font;
    font_bytes = bytes;
    font_size = size;
    if (charger.caption) {
        lv_obj_set_style_text_font(charger.caption, page_font(), 0);
        lv_label_set_text(charger.caption, charger_text());
    }
    lv_obj_set_style_text_font(date_text, page_font(), 0);
    lv_obj_set_style_text_font(start_caption, page_font(), 0);
    lv_obj_set_style_text_font(lv_obj_get_child(warning, 0), page_font(), 0);
    if (protection.caption) lv_obj_set_style_text_font(protection.caption, page_font(), 0);
    lv_obj_set_style_text_font(ui.message, page_font(), 0);
    lv_obj_set_height(ui.message, page_font()->line_height);
    if (external_font_24) {
        lv_tiny_ttf_destroy(external_font_24);
        external_font_24 = NULL;
    }
    if (previous) {
        lv_tiny_ttf_destroy(previous);
        tal_psram_free(old_bytes);
    }
    if (!keep_list) ui.dirty = true;
}

static void select_language(unsigned language, bool persist)
{
    if (language == active_language || language == A100_EN) {
        if (language != active_language) apply_font(NULL, NULL, 0, A100_EN);
        if (persist) ai_ui_locale_set_index(locale_index(language));
        if (persist && page() == LANGUAGE) back();
        return;
    }
    // Detach every label before releasing the old face. Keep only one TTF in PSRAM.
    pending_language = language;
    if (external_font || page() == LANGUAGE) apply_font(NULL, NULL, 0, A100_EN);
    if (!a100_font_request(language)) {
        pending_language = 0;
        ui.dirty = true;
        settings_hint(TR("加载失败", "Load failed", "불러오기 실패", "ロード失敗"));
        return;
    }
    save_language = persist;
}

static void service_language(void)
{
    if (selected_language >= 0) {
        select_language((unsigned)selected_language, true);
        selected_language = -1;
    }
    a100_font_data_t file;
    if (!a100_font_take(&file)) return;
    if (file.available) {
        available_languages = file.available;
        unsigned preferred = locale_index(ai_ui_locale_index());
        if (available_languages & (1u << preferred)) select_language(preferred, false);
        ui.dirty = true;
        return;
    }
    pending_language = 0;
    ui.dirty = true;
    if (!file.data) {
        settings_hint(TR("加载失败", "Load failed", "불러오기 실패", "ロード失敗"));
        return;
    }
    const uint8_t *data = file.data;
    bool valid = file.size >= 12 && ((!data[0] && data[1] == 1 && !data[2] && !data[3]) ||
                                     !memcmp(data, "OTTO", 4));
    unsigned tables = valid ? (data[4] << 8) + data[5] : 0;
    valid = tables && tables <= (file.size - 12) / 16;
    for (unsigned i = 0; valid && i < tables; ++i) {
        const uint8_t *p = data + 12 + 16*i + 8;
        uint32_t off = 0, len = 0;
        for (unsigned j = 0; j < 4; ++j) {
            off = (off << 8) | p[j];
            len = (len << 8) | p[j+4];
        }
        if (off > file.size || len > file.size - off) valid = false;
    }
    lv_font_t *font = valid ? lv_tiny_ttf_create_data(data, file.size, 18) : NULL;
    lv_font_glyph_dsc_t glyph = {0};
    const uint32_t sample[] = {0, 0x4e2d, 0xd55c, 0x3042};
    if (!font || !lv_font_get_glyph_dsc(font, &glyph, sample[file.language], 0) || glyph.is_placeholder) {
        if (font) lv_tiny_ttf_destroy(font);
        tal_psram_free(file.data);
        settings_hint(TR("加载失败", "Load failed", "불러오기 실패", "ロード失敗"));
        PR_WARN("A100 invalid font lang=%u", file.language);
        return;
    }
    font->fallback = ai_ui_get_text_font();
    apply_font(font, file.data, file.size, file.language);
    if (save_language) {
        ai_ui_locale_set_index(locale_index(file.language));
        if (page() == LANGUAGE) back();
    }
    PR_NOTICE("A100 font loaded lang=%u bytes=%u", file.language, file.size);
}

static void poll_sleep(void)
{
    uint32_t generation = __atomic_load_n(&idle_generation, __ATOMIC_RELAXED);
    uint32_t delay = sleep_minutes[sleep_index] * 60000u;
    if (!delay || page() == POWER || protection.layer || ui.chat || pending_language || (page() == ROLE && roles.status == ROLE_SWITCHING) ||
        deleting_id || a100_font_busy() || generation != idle_seen) {
        idle_since = lv_tick_get();
        idle_seen = generation;
        return;
    }
    // LVGL records touch activity even inside nested lists and sliders.
    if (lv_tick_elaps(idle_since) < delay || lv_display_get_inactive_time(NULL) < delay) return;
    idle_since = lv_tick_get();
    ai_ui_notify_action(AI_UI_ACT_A100_SLEEP, (uint8_t *)&generation, sizeof(generation));
}

static void tick(lv_timer_t *timer)
{
    (void)timer;
    service_language();
    update_protection(a100_power_snapshot());
    charger_tick();
    if (lv_display_get_inactive_time(NULL) < 60) a100_idle_activity();
    if ((page() == ROLE && ui.dirty) || lv_tick_elaps(ui.poll_at) >= 500) {
        ui.poll_at = lv_tick_get();
        poll_sleep();
        refresh_about_memory();
        refresh_network();
        status_update();
        quick_battery();
    }
    if (page() == ROLE) {
        uint32_t elapsed = lv_tick_elaps(role_feedback_at);
        if (roles.status == ROLE_SWITCHING && elapsed >= 15000) {
            // Refresh if the action or UI queue was saturated. Never resubmit a switch here.
            role_feedback_at = lv_tick_get();
            ai_ui_notify_action(AI_UI_ACT_A100_ROLE, NULL, 0);
        } else if ((roles.status == ROLE_SUCCESS && elapsed >= 1500) ||
                   ((roles.status == ROLE_FAILED || roles.status == ROLE_OFFLINE || roles.status == ROLE_CHAT) &&
                    elapsed >= 2000)) {
            roles.status = ROLE_READY;
            ui.dirty = true;
        }
    }
    if (page() == NO_NETWORK && lv_tick_elaps(ui.offline_at) >= 2200) {
        back();
    }
    if (ui.priority && lv_tick_elaps(ui.toast_at) >= (ui.priority == 3 ? 6000 : 2200)) {
        lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
        ui.priority = 0;
    }

    album_poll();
    if (ui.dirty) {
        draw();
    }
    shake_tick();
    if (!shake.layer) update_role_image();
    if (page() == CHEER && ui.cheer_mode) {
        cheer_refresh();
    }
    if (ui.frame && lv_tick_elaps(ui.frame_at) >= 750) {
        ui.frame_at = lv_tick_get();
        ui.frame_index ^= 1;
        lv_image_set_src(ui.frame, frames[ui.frame_index]);
    }
}

void a100_ui_low_power(bool show)
{
    lv_vendor_disp_lock();
    if (ui.panel && low_power_screen != show) {
        low_power_screen = show;
        if (!show && ((a100_power_snapshot() >> 8) & 255u) > 1u) low_charge_cancel = true;
        if (show) {
            hide_charger();
            lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
            ui.priority = 0;
        }
        // Keep the underlying page stack intact, even at maximum depth.
        ui.dirty = true;
        unsigned state = a100_power_snapshot();
        update_protection(state);
        update_warning(state);
        if (show) draw();
    }
    lv_vendor_disp_unlock();
}

void a100_ui_reset_failed(void)
{
    lv_vendor_disp_lock();
    reset_in_progress = false;
    ui.dirty = true;
    settings_hint(TR("还原未完成，请重试", "Reset incomplete. Retry", "초기화 실패", "初期化失敗"));
    lv_vendor_disp_unlock();
}

void a100_ui_message(uint32_t type, const uint8_t *data, int len)
{
    lv_vendor_disp_lock();
    if (reset_in_progress) {
        lv_vendor_disp_unlock();
        return;
    }
    if (type == AI_UI_DISP_A100_ROLES && data && len == sizeof(roles)) {
        uint8_t previous = roles.current;
        uint32_t previous_revision = roles.revision;
        memcpy(&roles, data, sizeof(roles));
        if (page() == TALK && (previous_revision != roles.revision || previous != roles.current)) ui.dirty = true;
        if (page() == ROLE) {
            if (!role_present(preview) || previous != roles.current || roles.status == ROLE_SUCCESS) focus_role();
            role_feedback_at = lv_tick_get();
            ui.dirty = true;
        }
    } else if (type == AI_UI_DISP_A100_OFFLINE && page() != POWER) {
        guided_wechat_device_state_t net;
        guided_wechat_state_read(&net);
        home_network = home_connection(&net);
        signal_level = wifi_level(&net);
        chat_tap = false;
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
            settings_hint(TR("切换失败", "Mode change failed", "변경 실패", "切替失敗"));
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
        a100_idle_activity();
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
        if (charger.layer) {
            hide_charger();
        } else if (ui.chat || (data && len && data[0]) || page() == QUICK) {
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
        if (ui.charge == 1 || ui.charge == 2) update_protection(a100_power_snapshot());
        charger_update(ui.charge);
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
        hide_charger();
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
    load_sleep();
    lv_vendor_disp_lock();
    ui.panel = box(lv_screen_active(), 360, 360, 0, 0);
    lv_obj_add_flag(ui.panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ui.panel, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(ui.panel, touch, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(ui.panel, touch, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(ui.panel, touch, LV_EVENT_RELEASED, NULL);
    status_init();
    lv_obj_add_flag(status_bar, LV_OBJ_FLAG_HIDDEN);
    ui.toast = box(lv_screen_active(), 260, 58, 90, SLATE);
    ui.message = label(ui.toast, "", 234, 0, WHITE);
    lv_label_set_long_mode(ui.message, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_height(ui.message, page_font()->line_height);
    lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
    album = a100_album_state();
    ui.pages[0] = HOME;
    ui.poll_at = lv_tick_get();
    refresh_network();
    draw();
    status_update();
    lv_timer_t *timer = lv_timer_create(tick, 50, NULL);
    lv_vendor_disp_unlock();
    return timer ? OPRT_OK : OPRT_COM_ERROR;
}
#endif
