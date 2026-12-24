/* UI shell: status bar, hazard divider, left tab rail, keyboard, toasts, dimming */
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>
#include "esp_log.h"
#include "bsp/esp-bsp.h"
#include "app_config.h"
#include "settings.h"
#include "gps.h"
#include "mesh.h"
#include "net.h"
#include "power.h"
#include "music.h"
#include "ui.h"
#include "sfx.h"
#include "geo.h"
#include "map_view.h"

nav_target_t g_nav_target;

static lv_display_t *s_disp;
static lv_obj_t *s_tabview;
static lv_obj_t *s_kb;
static lv_obj_t *s_kb_prev;     /* copy of the text being typed, shown above the keyboard when it hides the field */
static lv_obj_t *s_toast;
static lv_timer_t *s_toast_timer;
static lv_obj_t *sb_title, *sb_gps, *sb_mesh, *sb_wifi, *sb_batt, *sb_time;
static bool s_dimmed;

#define FRAME 14       /* hazard tape frame thickness */
#define TOPBAR_H 72

static const char *TAB_NAMES[TAB_COUNT] = {
    "HOME", "LORA MESH", "GPS NAV", "MUSIC", "FILES", "GAMES", "NETWORK", "UTILITIES", "PI KEYBOARD", "SETTINGS"
};
static const char *TAB_ICONS[TAB_COUNT] = {
    LV_SYMBOL_HOME, LV_SYMBOL_ENVELOPE, LV_SYMBOL_GPS, LV_SYMBOL_AUDIO, LV_SYMBOL_DIRECTORY,
    LV_SYMBOL_PLAY, LV_SYMBOL_WIFI, LV_SYMBOL_LIST, LV_SYMBOL_KEYBOARD, LV_SYMBOL_SETTINGS,
};
static const char *TAB_SHORT[TAB_COUNT] = {
    "HOME", "LORA", "NAV", "MUSIC", "FILES", "GAMES", "NET", "TOOLS", "KEYS", "SETUP"
};

/* ------------------------------------------------------------------ time */
static void local_tm(struct tm *out)
{
    time_t t = time(NULL) + g_settings.tz_min * 60;
    gmtime_r(&t, out);
}

void ui_format_time(char *buf, int len, bool sec)
{
    struct tm tm;
    local_tm(&tm);
    if (time(NULL) < 1700000000) {
        snprintf(buf, len, sec ? "--:--:--" : "--:--");
        return;
    }
    int h = tm.tm_hour;
    if (!g_settings.h24) {
        h = h % 12 ? h % 12 : 12;
    }
    if (sec) {
        snprintf(buf, len, "%02d:%02d:%02d", h, tm.tm_min, tm.tm_sec);
    } else {
        snprintf(buf, len, "%02d:%02d", h, tm.tm_min);
    }
}

void ui_format_date(char *buf, int len)
{
    static const char *dn[] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
    static const char *mn[] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
    struct tm tm;
    local_tm(&tm);
    if (time(NULL) < 1700000000) {
        snprintf(buf, len, "NO TIME FIX");
        return;
    }
    snprintf(buf, len, "%s %02d %s %04d", dn[tm.tm_wday], tm.tm_mday, mn[tm.tm_mon], tm.tm_year + 1900);
}

/* ------------------------------------------------------------------ toast */
static void toast_hide(lv_timer_t *t)
{
    lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    lv_timer_pause(t);
}

void ui_toast(const char *fmt, ...)
{
    char buf[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    lv_label_set_text(lv_obj_get_child(s_toast, 0), buf);
    lv_obj_remove_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_toast);
    lv_timer_reset(s_toast_timer);
    lv_timer_resume(s_toast_timer);
}

/* ------------------------------------------------------------------ keyboard */
static void kb_preview_sync(lv_obj_t *ta)
{
    if (!s_kb_prev) {
        return;
    }
    if (!ta || lv_obj_has_flag(s_kb, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(s_kb_prev, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_area_t a;
    lv_obj_get_coords(ta, &a);
    lv_obj_update_layout(s_kb);
    if (a.y2 < lv_obj_get_y(s_kb) - 4) {          /* field visible above the keyboard: no copy needed */
        lv_obj_add_flag(s_kb_prev, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_textarea_set_password_mode(s_kb_prev, lv_textarea_get_password_mode(ta));
    const char *ph = lv_textarea_get_placeholder_text(ta);
    lv_textarea_set_placeholder_text(s_kb_prev, ph ? ph : "");
    lv_textarea_set_text(s_kb_prev, lv_textarea_get_text(ta));
    lv_textarea_set_cursor_pos(s_kb_prev, lv_textarea_get_cursor_pos(ta));
    lv_obj_remove_flag(s_kb_prev, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_kb_prev);
}

static void ta_changed(lv_event_t *e)
{
    lv_obj_t *ta = lv_event_get_target_obj(e);
    if (s_kb && lv_keyboard_get_textarea(s_kb) == ta) {
        kb_preview_sync(ta);
    }
}

static void kb_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY || code == LV_EVENT_CANCEL) {
        lv_obj_t *ta = lv_keyboard_get_textarea(s_kb);
        lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
        if (ta) {
            lv_obj_remove_state(ta, LV_STATE_FOCUSED);
            if (code == LV_EVENT_READY) {
                lv_obj_send_event(ta, LV_EVENT_READY, NULL);
            }
        }
        lv_keyboard_set_textarea(s_kb, NULL);
        kb_preview_sync(NULL);
    }
}

static void ta_event(lv_event_t *e)
{
    lv_obj_t *ta = lv_event_get_target_obj(e);
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_FOCUSED || code == LV_EVENT_CLICKED) {
        if (lv_obj_has_flag(s_kb, LV_OBJ_FLAG_HIDDEN)) {
            sfx_play(SFX_SWIPE);
        }
        lv_keyboard_set_textarea(s_kb, ta);
        lv_obj_remove_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_kb);
        kb_preview_sync(ta);
    }
}

void ui_keyboard_attach(lv_obj_t *ta)
{
    lv_obj_add_event_cb(ta, ta_event, LV_EVENT_FOCUSED, NULL);
    lv_obj_add_event_cb(ta, ta_event, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(ta, ta_changed, LV_EVENT_VALUE_CHANGED, NULL);
}

/* ------------------------------------------------------------------ modal */
static void modal_close_cb(lv_event_t *e)
{
    ui_modal_close(lv_event_get_user_data(e));
}

lv_obj_t *ui_modal(const char *title, lv_obj_t **content)
{
    lv_obj_t *bg = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(bg);
    lv_obj_set_size(bg, SCR_W, SCR_H);
    lv_obj_set_style_bg_color(bg, COL_BLACK, 0);
    lv_obj_set_style_bg_opa(bg, LV_OPA_70, 0);
    lv_obj_add_flag(bg, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *box;
    lv_obj_t *p = ui_panel(bg, title, &box);
    lv_obj_set_size(p, 560, LV_SIZE_CONTENT);
    lv_obj_align(p, LV_ALIGN_TOP_MID, 0, 16);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(p, COL_YELLOW, 0);
    lv_obj_set_style_border_width(p, 2, 0);

    lv_obj_t *x = ui_btn_red(bg, LV_SYMBOL_CLOSE, modal_close_cb, bg);
    lv_obj_align_to(x, p, LV_ALIGN_OUT_RIGHT_TOP, 8, 0);
    if (content) {
        *content = box;
    }
    if (s_kb) {
        lv_obj_move_foreground(s_kb);
    }
    return bg;
}

void ui_modal_close(lv_obj_t *modal)
{
    sfx_play(SFX_EXIT);
    if (s_kb) {
        lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
        lv_keyboard_set_textarea(s_kb, NULL);
        kb_preview_sync(NULL);
    }
    lv_obj_delete_async(modal);
}

lv_obj_t *ui_fullscreen(void)
{
    lv_obj_t *o = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, FRAME, FRAME);
    lv_obj_set_size(o, SCR_W - 2 * FRAME, SCR_H - 2 * FRAME);
    lv_obj_set_style_bg_color(o, COL_BG, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    if (s_kb) {
        lv_obj_move_foreground(s_kb);
    }
    if (s_toast) {
        lv_obj_move_foreground(s_toast);
    }
    return o;
}

/* ------------------------------------------------------------------ misc */
void ui_set_rotation(bool flip)
{
    lv_display_set_rotation(s_disp, flip ? LV_DISPLAY_ROTATION_270 : LV_DISPLAY_ROTATION_90);
}

void ui_goto_tab(int idx)
{
    lv_tabview_set_active(s_tabview, idx, LV_ANIM_OFF);
}

int ui_active_tab(void)
{
    return (int)lv_tabview_get_tab_active(s_tabview);
}

void ui_nav_set_target(const char *name, double lat, double lon, uint32_t mesh_node)
{
    g_nav_target.active = true;
    snprintf(g_nav_target.name, sizeof(g_nav_target.name), "%s", name);
    g_nav_target.lat = lat;
    g_nav_target.lon = lon;
    g_nav_target.mesh_node = mesh_node;
}

/* ------------------------------------------------------------------ status bar */
static void statusbar_update(void)
{
    static gps_data_t g;
    mesh_status_t m;
    net_status_t n;
    gps_get(&g);
    mesh_get_status(&m);
    net_get_status(&n);
    char buf[48];

    lv_label_set_text(sb_title, TAB_NAMES[ui_active_tab()]);

    if (!g.connected) {
        lv_label_set_text(sb_gps, LV_SYMBOL_GPS " --");
        lv_obj_set_style_text_color(sb_gps, COL_RED, 0);
    } else {
        snprintf(buf, sizeof(buf), LV_SYMBOL_GPS " %s %d", g.fix ? (g.fix_type == 3 ? "3D" : "2D") : "NO FIX", g.sats_used);
        lv_label_set_text(sb_gps, buf);
        lv_obj_set_style_text_color(sb_gps, g.fix ? COL_GREEN : COL_YELLOW, 0);
    }

    int unread = page_mesh_unread();
    if (unread) {
        snprintf(buf, sizeof(buf), LV_SYMBOL_ENVELOPE " %d new", unread);
    } else {
        snprintf(buf, sizeof(buf), LV_SYMBOL_ENVELOPE " %d", m.node_count > 0 ? m.node_count - 1 : 0);
    }
    lv_label_set_text(sb_mesh, buf);
    lv_obj_set_style_text_color(sb_mesh, unread ? COL_YELLOW : (m.link_up ? COL_GREEN : COL_RED), 0);

    if (n.state == NET_CONNECTED) {
        snprintf(buf, sizeof(buf), LV_SYMBOL_WIFI " %d", n.rssi);
        lv_obj_set_style_text_color(sb_wifi, COL_GREEN, 0);
    } else {
        snprintf(buf, sizeof(buf), LV_SYMBOL_WIFI " %s", n.state == NET_OFF ? "OFF" : "--");
        lv_obj_set_style_text_color(sb_wifi, n.state == NET_OFF ? COL_DIM : COL_RED, 0);
    }
    lv_label_set_text(sb_wifi, buf);

    float v = power_battery_volts();
    int pct = power_battery_percent(v);
    if (pct < 0) {
        lv_label_set_text(sb_batt, LV_SYMBOL_USB);
        lv_obj_set_style_text_color(sb_batt, COL_DIM, 0);
    } else {
        const char *sym = pct > 80 ? LV_SYMBOL_BATTERY_FULL : pct > 55 ? LV_SYMBOL_BATTERY_3 :
                          pct > 30 ? LV_SYMBOL_BATTERY_2 : pct > 10 ? LV_SYMBOL_BATTERY_1 : LV_SYMBOL_BATTERY_EMPTY;
        snprintf(buf, sizeof(buf), "%s %d%%", sym, pct);
        lv_label_set_text(sb_batt, buf);
        lv_obj_set_style_text_color(sb_batt, pct > 20 ? COL_TEXT : COL_RED, 0);
    }

    ui_format_time(buf, sizeof(buf), false);
    lv_label_set_text(sb_time, buf);
}

static lv_obj_t *sb_item(lv_obj_t *parent)
{
    lv_obj_t *l = ui_label(parent, FONT_BODY, COL_TEXT, "");
    return l;
}

static void build_statusbar(lv_obj_t *scr)
{
    lv_obj_t *sb = lv_obj_create(scr);
    lv_obj_remove_style_all(sb);
    lv_obj_set_size(sb, SCR_W - 2 * FRAME, STATUSBAR_H);
    lv_obj_set_pos(sb, FRAME, FRAME);
    lv_obj_set_style_bg_color(sb, COL_BLACK, 0);
    lv_obj_set_style_bg_opa(sb, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(sb, 10, 0);
    lv_obj_set_flex_flow(sb, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(sb, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(sb, 16, 0);
    lv_obj_remove_flag(sb, LV_OBJ_FLAG_SCROLLABLE);

    ui_label(sb, FONT_STENCIL_S, COL_RED, "CYBERDECK");
    sb_title = ui_label(sb, FONT_STENCIL_S, COL_YELLOW, "");
    lv_obj_set_flex_grow(sb_title, 1);
    sb_gps = sb_item(sb);
    sb_mesh = sb_item(sb);
    sb_wifi = sb_item(sb);
    sb_batt = sb_item(sb);
    sb_time = ui_label(sb, FONT_STENCIL_S, COL_YELLOW, "--:--");
}

static void hazard_strip(int x, int y, int w, int h)
{
    lv_obj_t *o = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    ui_hazard(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
}

/* ------------------------------------------------------------------ periodic */
static bool s_night_ui;
void ui_apply_brightness(void)
{
    uint8_t b = g_settings.brightness;
    if (s_night_ui && b > 25) {
        b = 25;
    }
    bsp_display_brightness_set(s_dimmed ? 5 : b);
}

/* auto night mode: after sunset the map turns Night Ops and the screen dims to 25 % */
void ui_night_check(bool force)
{
    static uint32_t last;
    if (!force && last && lv_tick_elaps(last) < 60000) {
        return;
    }
    last = lv_tick_get();
    time_t now = time(NULL);
    if (now < 1735689600) {          /* clock not set yet (no GPS time / NTP) */
        return;
    }
    double la = 39.8, lo = -98.6;   /* continental US centre, until the map or GPS knows better */
    map_view_ref_pos(&la, &lo);
    double el = geo_sun_elevation(la, lo, (long long)now);
    bool night = g_settings.night_off ? false : (s_night_ui ? el < 1.0 : el < -1.0);
    if (night != s_night_ui) {
        s_night_ui = night;
        ESP_LOGI("night", "%s (sun %.1f deg)", night ? "night mode ON" : "night mode OFF", el);
        map_view_set_night(night);
        ui_apply_brightness();
    }
}

static void dim_check(void)
{
    uint32_t dim_s = settings_dim_seconds();
    uint32_t idle = lv_display_get_inactive_time(s_disp);
    if (dim_s && idle > dim_s * 1000) {
        if (!s_dimmed) {
            s_dimmed = true;
            bsp_display_brightness_set(5);
        }
    } else if (s_dimmed) {
        s_dimmed = false;
        ui_apply_brightness();
    }
}

static void tick_500ms(lv_timer_t *t)
{
    statusbar_update();
    music_tick();
    dim_check();
    ui_night_check(false);
    page_mesh_update();       /* always: tracks unread + node list */
    if (ui_active_tab() != TAB_UTILS) {
        page_utils_update();  /* countdown alarm works from any tab */
    }
    switch (ui_active_tab()) {
    case TAB_HOME:     page_home_update(); break;
    case TAB_MUSIC:    page_music_update(); break;
    case TAB_IMAGES:   page_images_update(); break;
    case TAB_NAV:      page_nav_update(); break;
    case TAB_NET:      page_net_update(); break;
    case TAB_UTILS:    page_utils_update(); break;
    case TAB_KEYS:     page_keys_update(); break;
    case TAB_SETTINGS: page_settings_update(); break;
    default: break;
    }
}

static void tab_changed(lv_event_t *e)
{
    sfx_play(ui_active_tab() == TAB_HOME ? SFX_HOME : SFX_TAB);
    if (ui_active_tab() == TAB_KEYS) {
        page_keys_open();
    }
    tick_500ms(NULL);
}

/* ------------------------------------------------------------------ init */
void ui_init(lv_display_t *disp)
{
    s_disp = disp;
    ui_theme_init();

    lv_theme_t *th = lv_theme_default_init(disp, COL_YELLOW, COL_RED, true, FONT_BODY);
    lv_display_set_theme(disp, th);

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, COL_BG, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *wall = lv_image_create(scr);
    lv_image_set_src(wall, ui_wallpaper());
    lv_obj_set_pos(wall, 0, 0);
    lv_obj_remove_flag(wall, LV_OBJ_FLAG_CLICKABLE);

    build_statusbar(scr);

    s_tabview = lv_tabview_create(scr);
    lv_obj_set_pos(s_tabview, FRAME, FRAME + STATUSBAR_H);
    lv_obj_set_size(s_tabview, SCR_W - 2 * FRAME, SCR_H - 2 * FRAME - STATUSBAR_H);
    lv_tabview_set_tab_bar_position(s_tabview, LV_DIR_TOP);
    lv_tabview_set_tab_bar_size(s_tabview, TOPBAR_H);
    lv_obj_set_style_bg_opa(s_tabview, LV_OPA_TRANSP, 0);

    lv_obj_t *content = lv_tabview_get_content(s_tabview);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(content, LV_OBJ_FLAG_SCROLLABLE);   /* switch tabs only via the bar */

    lv_obj_t *tabs[TAB_COUNT];
    for (int i = 0; i < TAB_COUNT; i++) {
        tabs[i] = lv_tabview_add_tab(s_tabview, TAB_SHORT[i]);
        lv_obj_set_style_pad_all(tabs[i], 8, 0);
        lv_obj_set_style_bg_opa(tabs[i], LV_OPA_TRANSP, 0);
    }

    lv_obj_t *bar = lv_tabview_get_tab_bar(s_tabview);
    lv_obj_set_style_bg_color(bar, COL_BLACK, 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(bar, COL_YELLOW, 0);
    lv_obj_set_style_border_width(bar, 4, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_set_style_pad_column(bar, 0, 0);
    uint32_t n = lv_obj_get_child_count(bar);
    for (uint32_t i = 0; i < n && i < TAB_COUNT; i++) {
        lv_obj_t *b = lv_obj_get_child(bar, i);
        lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(b, COL_DIM, 0);
        lv_obj_set_style_text_font(b, FONT_TINY, 0);
        lv_obj_set_style_border_width(b, 0, 0);
        lv_obj_set_style_radius(b, 0, 0);
        lv_obj_set_style_pad_all(b, 2, 0);
        lv_obj_set_style_bg_color(b, COL_YELLOW, LV_STATE_CHECKED);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_CHECKED);
        lv_obj_set_style_text_color(b, COL_BLACK, LV_STATE_CHECKED);
        lv_obj_set_style_text_color(b, COL_YELLOW, LV_STATE_PRESSED);
        lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(b, 4, 0);
        lv_obj_t *icon = lv_label_create(b);
        lv_label_set_text(icon, TAB_ICONS[i]);
        lv_obj_set_style_text_font(icon, FONT_BIG, 0);
        lv_obj_move_to_index(icon, 0);
    }
    lv_obj_add_event_cb(s_tabview, tab_changed, LV_EVENT_VALUE_CHANGED, NULL);

    /* keyboard + toast live on the top layer */
    s_kb = lv_keyboard_create(lv_layer_top());
    lv_obj_set_size(s_kb, SCR_W - 2 * FRAME, 250);
    lv_obj_align(s_kb, LV_ALIGN_BOTTOM_MID, 0, -FRAME);
    lv_obj_set_style_text_font(s_kb, FONT_MED, 0);
    lv_obj_set_style_bg_color(s_kb, COL_BLACK, 0);
    lv_obj_set_style_border_side(s_kb, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_color(s_kb, COL_YELLOW, 0);
    lv_obj_set_style_border_width(s_kb, 3, 0);
    lv_obj_set_style_bg_color(s_kb, COL_PANEL2, LV_PART_ITEMS);
    lv_obj_set_style_text_color(s_kb, COL_TEXT, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(s_kb, COL_YELLOW, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(s_kb, COL_BLACK, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_add_event_cb(s_kb, kb_event, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(s_kb, ui_sfx_tap_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);

    s_kb_prev = lv_textarea_create(lv_layer_top());
    lv_textarea_set_one_line(s_kb_prev, false);
    lv_obj_set_size(s_kb_prev, SCR_W - 2 * FRAME, 64);
    lv_obj_align_to(s_kb_prev, s_kb, LV_ALIGN_OUT_TOP_MID, 0, 0);
    lv_obj_set_style_text_font(s_kb_prev, FONT_MED, 0);
    lv_obj_set_style_bg_color(s_kb_prev, COL_BLACK, 0);
    lv_obj_set_style_bg_opa(s_kb_prev, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(s_kb_prev, COL_TEXT, 0);
    lv_obj_set_style_border_color(s_kb_prev, COL_YELLOW, 0);
    lv_obj_set_style_border_width(s_kb_prev, 2, 0);
    lv_obj_remove_flag(s_kb_prev, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_state(s_kb_prev, LV_STATE_FOCUSED);        /* shows the cursor */
    lv_obj_add_flag(s_kb_prev, LV_OBJ_FLAG_HIDDEN);

    s_toast = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_toast, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(s_toast, COL_BLACK, 0);
    lv_obj_set_style_border_color(s_toast, COL_YELLOW, 0);
    lv_obj_set_style_border_width(s_toast, 2, 0);
    lv_obj_set_style_pad_all(s_toast, 10, 0);
    lv_obj_align(s_toast, LV_ALIGN_BOTTOM_MID, 0, -30);
    ui_label(s_toast, FONT_BODY, COL_YELLOW, "");
    lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    s_toast_timer = lv_timer_create(toast_hide, 2500, NULL);
    lv_timer_pause(s_toast_timer);

    page_home_create(tabs[TAB_HOME]);
    page_mesh_create(tabs[TAB_MESH]);
    page_nav_create(tabs[TAB_NAV]);
    page_music_create(tabs[TAB_MUSIC]);
    page_images_create(tabs[TAB_IMAGES]);
    page_games_create(tabs[TAB_GAMES]);
    page_net_create(tabs[TAB_NET]);
    page_utils_create(tabs[TAB_UTILS]);
    page_keys_create(tabs[TAB_KEYS]);
    page_settings_create(tabs[TAB_SETTINGS]);

    /* thick hazard-tape frame around the whole screen (always on top, never clickable) */
    hazard_strip(0, 0, SCR_W, FRAME);
    hazard_strip(0, SCR_H - FRAME, SCR_W, FRAME);
    hazard_strip(0, FRAME, FRAME, SCR_H - 2 * FRAME);
    hazard_strip(SCR_W - FRAME, FRAME, FRAME, SCR_H - 2 * FRAME);

    lv_timer_create(tick_500ms, 500, NULL);
    tick_500ms(NULL);
}
