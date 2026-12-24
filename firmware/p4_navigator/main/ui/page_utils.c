/* UTILITIES: stopwatch, countdown, flashlight, SOS beacon, position formats, system monitor */
#include <stdio.h>
#include <string.h>
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_chip_info.h"
#include "bsp/esp-bsp.h"
#include "app_config.h"
#include "ui.h"
#include "gps.h"
#include "geo.h"
#include "mesh.h"
#include "power.h"
#include "settings.h"
#include "page_recon.h"

enum { T_STOPWATCH, T_TIMER, T_LIGHT, T_SOS, T_POS, T_SYS, T_COUNT };
static const char *TOOL_NAMES[T_COUNT] = {
    LV_SYMBOL_REFRESH " Stopwatch", LV_SYMBOL_BELL " Countdown", LV_SYMBOL_EYE_OPEN " Flashlight",
    LV_SYMBOL_WARNING " SOS beacon", LV_SYMBOL_GPS " Position", LV_SYMBOL_SETTINGS " System"
};

static lv_obj_t *tool_btn[T_COUNT], *area;
static int s_tool = -1;
static lv_obj_t *v[10];          /* value labels of the active tool */
static lv_timer_t *s_fast;

/* stopwatch */
static int64_t sw_start, sw_acc;
static bool sw_run;
static lv_obj_t *sw_laps;
/* countdown */
static int cd_set_s = 300;
static int64_t cd_end;
static int cd_left_ms = -1;
static bool cd_run;
/* overlays */
static lv_obj_t *s_overlay;
static lv_timer_t *s_sos_timer;
static int s_sos_step;

static int64_t now_us(void)
{
    return esp_timer_get_time();
}

static void fmt_ms(char *b, int len, int64_t ms, bool tenths)
{
    int m = (int)(ms / 60000), s = (int)(ms / 1000 % 60), t = (int)(ms / 100 % 10);
    if (tenths) {
        snprintf(b, len, "%02d:%02d.%d", m, s, t);
    } else {
        snprintf(b, len, "%02d:%02d", m, s);
    }
}

/* ------------------------------------------------------------------ overlays */
static void overlay_close(lv_event_t *e)
{
    if (s_sos_timer) {
        lv_timer_delete(s_sos_timer);
        s_sos_timer = NULL;
    }
    lv_obj_delete(s_overlay);
    s_overlay = NULL;
    ui_apply_brightness();
}

static lv_obj_t *overlay(lv_color_t c)
{
    s_overlay = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_overlay);
    lv_obj_set_size(s_overlay, SCR_W, SCR_H);
    lv_obj_set_style_bg_color(s_overlay, c, 0);
    lv_obj_set_style_bg_opa(s_overlay, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_overlay, overlay_close, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = ui_label(s_overlay, FONT_SMALL, lv_color_hex(0x808080), "tap to close");
    lv_obj_align(l, LV_ALIGN_BOTTOM_MID, 0, -6);
    bsp_display_brightness_set(100);
    return s_overlay;
}

static void light_cb(lv_event_t *e)
{
    overlay((int)(intptr_t)lv_event_get_user_data(e) ? lv_color_hex(0xFF0000) : lv_color_hex(0xFFFFFF));
}

/* S O S = ... --- ... ; unit 200 ms; pattern in units (on>0 / off<0) */
static const int8_t SOS[] = {1, -1, 1, -1, 1, -3, 3, -1, 3, -1, 3, -3, 1, -1, 1, -1, 1, -7};
static int s_sos_units;
static void sos_tick(lv_timer_t *t)
{
    if (!s_overlay) {
        return;
    }
    if (--s_sos_units > 0) {
        return;
    }
    s_sos_step = (s_sos_step + 1) % (int)sizeof(SOS);
    int8_t u = SOS[s_sos_step];
    s_sos_units = u > 0 ? u : -u;
    lv_obj_set_style_bg_color(s_overlay, u > 0 ? lv_color_hex(0xFFFFFF) : COL_BLACK, 0);
}

static void sos_cb(lv_event_t *e)
{
    overlay(COL_BLACK);
    s_sos_step = -1;
    s_sos_units = 1;
    s_sos_timer = lv_timer_create(sos_tick, 200, NULL);
}

/* ------------------------------------------------------------------ stopwatch */
static int64_t sw_elapsed_ms(void)
{
    return (sw_acc + (sw_run ? now_us() - sw_start : 0)) / 1000;
}

static void sw_start_cb(lv_event_t *e)
{
    if (sw_run) {
        sw_acc += now_us() - sw_start;
        sw_run = false;
    } else {
        sw_start = now_us();
        sw_run = true;
    }
}

static void sw_lap_cb(lv_event_t *e)
{
    char b[24];
    fmt_ms(b, sizeof(b), sw_elapsed_ms(), true);
    char l[40];
    snprintf(l, sizeof(l), "LAP %d   %s", (int)lv_obj_get_child_count(sw_laps) + 1, b);
    lv_obj_t *lb = ui_label(sw_laps, FONT_BODY, COL_TEXT, l);
    lv_obj_move_to_index(lb, 0);
}

static void sw_reset_cb(lv_event_t *e)
{
    sw_run = false;
    sw_acc = 0;
    lv_obj_clean(sw_laps);
}

/* ------------------------------------------------------------------ countdown */
static void cd_adj_cb(lv_event_t *e)
{
    if (cd_run) {
        return;
    }
    cd_set_s += (int)(intptr_t)lv_event_get_user_data(e);
    if (cd_set_s < 10) {
        cd_set_s = 10;
    }
    if (cd_set_s > 99 * 60) {
        cd_set_s = 99 * 60;
    }
    cd_left_ms = -1;
}

static void cd_start_cb(lv_event_t *e)
{
    if (cd_run) {
        cd_left_ms = (int)((cd_end - now_us()) / 1000);
        cd_run = false;
    } else {
        int ms = cd_left_ms > 0 ? cd_left_ms : cd_set_s * 1000;
        cd_end = now_us() + (int64_t)ms * 1000;
        cd_run = true;
    }
}

static void cd_reset_cb(lv_event_t *e)
{
    cd_run = false;
    cd_left_ms = -1;
}

/* ------------------------------------------------------------------ tool views */
static lv_obj_t *row(lv_obj_t *p)
{
    lv_obj_t *r = lv_obj_create(p);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 10, 0);
    return r;
}

static void fast_tick(lv_timer_t *t)
{
    char b[24];
    if (s_tool == T_STOPWATCH) {
        fmt_ms(b, sizeof(b), sw_elapsed_ms(), true);
        lv_label_set_text(v[0], b);
        lv_label_set_text(lv_obj_get_child(v[1], 0), sw_run ? LV_SYMBOL_PAUSE " Stop" : LV_SYMBOL_PLAY " Start");
    } else if (s_tool == T_TIMER) {
        int ms = cd_run ? (int)((cd_end - now_us()) / 1000) : (cd_left_ms > 0 ? cd_left_ms : cd_set_s * 1000);
        if (ms < 0) {
            ms = 0;
        }
        fmt_ms(b, sizeof(b), ms, false);
        lv_label_set_text(v[0], b);
        lv_label_set_text(lv_obj_get_child(v[1], 0), cd_run ? LV_SYMBOL_PAUSE " Pause" : LV_SYMBOL_PLAY " Start");
    }
}

static void build_tool(int t)
{
    lv_obj_clean(area);
    memset(v, 0, sizeof(v));
    s_tool = t;
    for (int i = 0; i < T_COUNT; i++) {
        if (i == t) {
            lv_obj_add_state(tool_btn[i], LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(tool_btn[i], LV_STATE_CHECKED);
        }
    }
    lv_obj_set_flex_align(area, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    switch (t) {
    case T_STOPWATCH: {
        ui_label(area, FONT_STENCIL_S, COL_RED, "STOPWATCH");
        v[0] = ui_label(area, FONT_STENCIL_XL, COL_YELLOW, "00:00.0");
        lv_obj_t *r = row(area);
        v[1] = ui_btn(r, LV_SYMBOL_PLAY " Start", sw_start_cb, NULL);
        ui_btn(r, LV_SYMBOL_PLUS " Lap", sw_lap_cb, NULL);
        ui_btn_red(r, LV_SYMBOL_REFRESH " Reset", sw_reset_cb, NULL);
        sw_laps = lv_obj_create(area);
        lv_obj_set_width(sw_laps, LV_PCT(80));
        lv_obj_set_flex_grow(sw_laps, 1);
        lv_obj_set_flex_flow(sw_laps, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_bg_opa(sw_laps, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(sw_laps, 0, 0);
        break;
    }
    case T_TIMER: {
        ui_label(area, FONT_STENCIL_S, COL_RED, "COUNTDOWN");
        v[0] = ui_label(area, FONT_STENCIL_XL, COL_YELLOW, "05:00");
        lv_obj_t *r = row(area);
        ui_btn(r, "-1 m", cd_adj_cb, (void *)(intptr_t)-60);
        ui_btn(r, "-10 s", cd_adj_cb, (void *)(intptr_t)-10);
        ui_btn(r, "+10 s", cd_adj_cb, (void *)(intptr_t)10);
        ui_btn(r, "+1 m", cd_adj_cb, (void *)(intptr_t)60);
        ui_btn(r, "+10 m", cd_adj_cb, (void *)(intptr_t)600);
        lv_obj_t *r2 = row(area);
        v[1] = ui_btn(r2, LV_SYMBOL_PLAY " Start", cd_start_cb, NULL);
        ui_btn_red(r2, LV_SYMBOL_REFRESH " Reset", cd_reset_cb, NULL);
        ui_label(area, FONT_SMALL, COL_DIM, "The screen flashes red when time is up.");
        break;
    }
    case T_LIGHT: {
        ui_label(area, FONT_STENCIL_S, COL_RED, "FLASHLIGHT");
        ui_label(area, FONT_BODY, COL_TEXT, "Full-screen light at maximum backlight.");
        lv_obj_t *r = row(area);
        ui_btn(r, LV_SYMBOL_EYE_OPEN " White light", light_cb, (void *)0);
        ui_btn_red(r, LV_SYMBOL_EYE_OPEN " Red (night vision)", light_cb, (void *)1);
        break;
    }
    case T_SOS: {
        ui_label(area, FONT_STENCIL_S, COL_RED, "SOS BEACON");
        ui_label(area, FONT_BODY, COL_TEXT, "Flashes ... --- ... in Morse with the screen.");
        ui_btn_red(area, LV_SYMBOL_WARNING " START SOS", sos_cb, NULL);
        break;
    }
    case T_POS: {
        ui_label(area, FONT_STENCIL_S, COL_RED, "POSITION FORMATS");
        lv_obj_t *box = lv_obj_create(area);
        lv_obj_remove_style_all(box);
        lv_obj_set_size(box, LV_PCT(90), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(box, 10, 0);
        ui_kv(box, "DECIMAL", &v[0]);
        ui_kv(box, "DMS LAT", &v[1]);
        ui_kv(box, "DMS LON", &v[2]);
        ui_kv(box, "MAIDENHEAD", &v[3]);
        ui_kv(box, "ALTITUDE", &v[4]);
        ui_kv(box, "UTC (GPS)", &v[5]);
        break;
    }
    case T_SYS: {
        ui_label(area, FONT_STENCIL_S, COL_RED, "SYSTEM");
        lv_obj_t *box = lv_obj_create(area);
        lv_obj_remove_style_all(box);
        lv_obj_set_size(box, LV_PCT(95), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(box, 6, 0);
        ui_kv(box, "UPTIME", &v[0]);
        ui_kv(box, "INTERNAL RAM FREE", &v[1]);
        ui_kv(box, "PSRAM FREE", &v[2]);
        ui_kv(box, "BATTERY", &v[3]);
        ui_kv(box, "CHIP", &v[4]);
        ui_kv(box, "GPS UART", &v[5]);
        ui_kv(box, "MESH UART", &v[6]);
        ui_label(box, FONT_SMALL, COL_DIM, "LAST NMEA:");
        v[7] = ui_label(box, FONT_SMALL, COL_GREEN, "");
        lv_label_set_long_mode(v[7], LV_LABEL_LONG_DOT);
        lv_obj_set_width(v[7], LV_PCT(100));
        break;
    }
    }
    page_utils_update();
}

static void recon_cb(lv_event_t *e)
{
    page_recon_open();
}

static void tool_cb(lv_event_t *e)
{
    build_tool((int)(intptr_t)lv_event_get_user_data(e));
}

void page_utils_create(lv_obj_t *tab)
{
    lv_obj_remove_flag(tab, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(tab, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(tab, 8, 0);

    lv_obj_t *lc;
    lv_obj_t *lp = ui_panel(tab, NULL, &lc);
    lv_obj_set_size(lp, 230, LV_PCT(100));
    lv_obj_add_flag(lp, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_row(lp, 5, 0);
    for (int i = 0; i < T_COUNT; i++) {
        tool_btn[i] = ui_btn(lc, TOOL_NAMES[i], tool_cb, (void *)(intptr_t)i);
        lv_obj_set_width(tool_btn[i], LV_PCT(100));
        lv_obj_set_style_bg_color(tool_btn[i], COL_PANEL2, 0);
        lv_obj_set_style_text_color(tool_btn[i], COL_TEXT, 0);
        lv_obj_set_style_bg_color(tool_btn[i], COL_YELLOW, LV_STATE_CHECKED);
        lv_obj_set_style_text_color(tool_btn[i], COL_BLACK, LV_STATE_CHECKED);
        lv_obj_set_style_text_align(lv_obj_get_child(tool_btn[i], 0), LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_align(lv_obj_get_child(tool_btn[i], 0), LV_ALIGN_LEFT_MID, 0, 0);
    }
    /* RECON opens its own full-screen layer (page_recon.c), not a tool view */
    lv_obj_t *rb = ui_btn_red(lc, LV_SYMBOL_WARNING " RECON", recon_cb, NULL);
    lv_obj_set_width(rb, LV_PCT(100));
    lv_obj_set_style_text_align(lv_obj_get_child(rb, 0), LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_align(lv_obj_get_child(rb, 0), LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t *p = ui_panel(tab, NULL, &area);
    lv_obj_set_flex_grow(p, 1);
    lv_obj_set_height(p, LV_PCT(100));
    lv_obj_set_style_pad_row(area, 10, 0);
    lv_obj_add_flag(area, LV_OBJ_FLAG_SCROLLABLE);

    s_fast = lv_timer_create(fast_tick, 100, NULL);
    build_tool(T_STOPWATCH);
}

void page_utils_update(void)
{
    char b[64];
    /* countdown runs in the background; alarm on any tab */
    if (cd_run && now_us() >= cd_end) {
        cd_run = false;
        cd_left_ms = -1;
        if (!s_overlay) {
            lv_obj_t *o = overlay(COL_RED);
            lv_obj_t *l = ui_label(o, FONT_STENCIL_M, COL_BLACK, "TIME IS UP");
            lv_obj_center(l);
        }
        ui_goto_tab(TAB_UTILS);
    }
    if (s_tool == T_POS && v[0]) {
        static gps_data_t g;
        gps_get(&g);
        if (!g.fix) {
            lv_label_set_text(v[0], "NO FIX");
            for (int i = 1; i <= 4; i++) {
                lv_label_set_text(v[i], "--");
            }
        } else {
            lv_label_set_text_fmt(v[0], "%.6f, %.6f", g.lat, g.lon);
            geo_fmt_dms(b, sizeof(b), g.lat, true);
            lv_label_set_text(v[1], b);
            geo_fmt_dms(b, sizeof(b), g.lon, false);
            lv_label_set_text(v[2], b);
            geo_maidenhead(b, sizeof(b), g.lat, g.lon);
            lv_label_set_text(v[3], b);
            lv_label_set_text_fmt(v[4], "%.1f m", g.alt_m);
        }
        if (g.time_valid) {
            lv_label_set_text_fmt(v[5], "%04d-%02d-%02d %02d:%02d:%02d", g.year, g.month, g.day, g.hour, g.min, g.sec);
        } else {
            lv_label_set_text(v[5], "--");
        }
    } else if (s_tool == T_SYS && v[0]) {
        int64_t s = now_us() / 1000000;
        lv_label_set_text_fmt(v[0], "%lldh %02lldm %02llds", s / 3600, s / 60 % 60, s % 60);
        lv_label_set_text_fmt(v[1], "%u KB (min %u KB)", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                              (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024));
        lv_label_set_text_fmt(v[2], "%u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
        float bv = power_battery_volts();
        int pct = power_battery_percent(bv);
        if (pct < 0) {
            lv_label_set_text(v[3], "no battery (USB)");
        } else {
            lv_label_set_text_fmt(v[3], "%.2f V  %d%%", bv, pct);
        }
        esp_chip_info_t ci;
        esp_chip_info(&ci);
        lv_label_set_text_fmt(v[4], "ESP32-P4 rev v%d.%d, %d cores, fw " FW_VERSION, ci.revision / 100, ci.revision % 100, ci.cores);
        static gps_data_t g;
        gps_get(&g);
        lv_label_set_text_fmt(v[5], "%lu baud, %lu sentences, %lu errors", (unsigned long)g.baud,
                              (unsigned long)g.sentences, (unsigned long)g.cksum_err);
        mesh_status_t m;
        mesh_get_status(&m);
        lv_label_set_text_fmt(v[6], "rx %lu  tx %lu  %s", (unsigned long)m.rx_frames, (unsigned long)m.tx_frames,
                              m.link_up ? "LINKED" : "NO LINK");
        gps_last_line(b, sizeof(b));
        lv_label_set_text(v[7], b);
    }
}
