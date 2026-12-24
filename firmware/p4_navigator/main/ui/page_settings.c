/* SETTINGS: display, audio, time, units, GPS module, mesh radio */
#include <stdio.h>
#include <string.h>
#include "bsp/esp-bsp.h"
#include "app_config.h"
#include "ui.h"
#include "settings.h"
#include "gps.h"
#include "mesh.h"
#include "music.h"
#include "sfx.h"

static lv_obj_t *sl_bright, *l_bright, *sl_vol, *l_vol;
static lv_obj_t *dd_tz, *dd_gmode, *dd_grate, *dd_ch, *dd_share;
static const uint8_t SHARE_MIN[] = {0, 5, 10, 15, 30, 60};

static void save(void)
{
    settings_save();
}

static lv_obj_t *section(lv_obj_t *parent, const char *title)
{
    lv_obj_t *c;
    lv_obj_t *p = ui_panel(parent, title, &c);
    lv_obj_set_size(p, LV_PCT(100), LV_SIZE_CONTENT);
    return c;
}

static lv_obj_t *srow(lv_obj_t *parent, const char *label)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(r, 40, 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 10, 0);
    lv_obj_t *l = ui_label(r, FONT_BODY, COL_TEXT, label);
    lv_obj_set_width(l, 200);
    return r;
}

static lv_obj_t *sw(lv_obj_t *row, bool on, lv_event_cb_t cb)
{
    lv_obj_t *s = lv_switch_create(row);
    if (on) {
        lv_obj_add_state(s, LV_STATE_CHECKED);
    }
    lv_obj_add_event_cb(s, cb, LV_EVENT_VALUE_CHANGED, NULL);
    return s;
}

static lv_obj_t *dd(lv_obj_t *row, const char *opts, int sel, lv_event_cb_t cb)
{
    lv_obj_t *d = lv_dropdown_create(row);
    lv_dropdown_set_options(d, opts);
    lv_dropdown_set_selected(d, sel);
    lv_obj_set_width(d, 220);
    ui_style_dropdown(d);
    if (cb) {
        lv_obj_add_event_cb(d, cb, LV_EVENT_VALUE_CHANGED, NULL);
    }
    return d;
}

/* ------------------------------------------------------------------ callbacks */
static void bright_cb(lv_event_t *e)
{
    g_settings.brightness = lv_slider_get_value(sl_bright);
    ui_apply_brightness();
    lv_label_set_text_fmt(l_bright, "%d%%", g_settings.brightness);
}
static void vol_cb(lv_event_t *e)
{
    g_settings.volume = lv_slider_get_value(sl_vol);
    music_set_volume(g_settings.volume);
    lv_label_set_text_fmt(l_vol, "%d%%", g_settings.volume);
}
static lv_obj_t *sl_sfx;
static void sfx_sw_cb(lv_event_t *e)
{
    g_settings.sfx_on = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    settings_save();
    sfx_play(SFX_BLIP);
}
static void sfx_vol_cb(lv_event_t *e)
{
    g_settings.sfx_vol = lv_slider_get_value(sl_sfx);
}
static void sfx_rel_cb(lv_event_t *e)
{
    settings_save();
    sfx_play(SFX_TAB);
}
static void released_cb(lv_event_t *e)
{
    save();
}
static void dim_cb(lv_event_t *e)
{
    g_settings.dim_idx = lv_dropdown_get_selected(lv_event_get_target_obj(e));
    save();
}
static void flip_cb(lv_event_t *e)
{
    g_settings.rot_flip = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    ui_set_rotation(g_settings.rot_flip);
    save();
}
static void h24_cb(lv_event_t *e)
{
    g_settings.h24 = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    save();
}
static void night_cb(lv_event_t *e)
{
    g_settings.night_off = !lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    save();
    ui_night_check(true);
}
static void metric_cb(lv_event_t *e)
{
    g_settings.metric = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    save();
}
static void tz_cb(lv_event_t *e)
{
    g_settings.tz_min = ((int)lv_dropdown_get_selected(dd_tz) - 24) * 30;
    save();
}
static void gps_apply_cb(lv_event_t *e)
{
    g_settings.gps_mode = lv_dropdown_get_selected(dd_gmode);
    g_settings.gps_rate = lv_dropdown_get_selected(dd_grate);
    save();
    gps_apply_config(g_settings.gps_mode, g_settings.gps_rate);
    ui_toast("Sent to GPS module");
}
static void gps_cold_cb(lv_event_t *e)
{
    gps_cold_start();
    ui_toast("GPS cold start - fix may take ~1 min");
}
static void ch_cb(lv_event_t *e)
{
    g_settings.mesh_channel = lv_dropdown_get_selected(dd_ch);
    save();
}
static void share_cb(lv_event_t *e)
{
    g_settings.pos_share_min = SHARE_MIN[lv_dropdown_get_selected(dd_share)];
    save();
}
static void resync_cb(lv_event_t *e)
{
    mesh_request_config();
    ui_toast("Requesting node database from radio");
}

void page_settings_create(lv_obj_t *tab)
{
    lv_obj_set_flex_flow(tab, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(tab, 8, 0);
    lv_obj_set_scroll_dir(tab, LV_DIR_VER);
    lv_obj_t *r;

    /* display */
    lv_obj_t *c = section(tab, "DISPLAY");
    r = srow(c, "Brightness");
    sl_bright = lv_slider_create(r);
    lv_slider_set_range(sl_bright, 5, 100);
    lv_slider_set_value(sl_bright, g_settings.brightness, LV_ANIM_OFF);
    lv_obj_set_flex_grow(sl_bright, 1);
    lv_obj_add_event_cb(sl_bright, bright_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(sl_bright, released_cb, LV_EVENT_RELEASED, NULL);
    l_bright = ui_label(r, FONT_BODY, COL_YELLOW, "");
    lv_label_set_text_fmt(l_bright, "%d%%", g_settings.brightness);
    r = srow(c, "Dim screen after");
    dd(r, DIM_OPTIONS, g_settings.dim_idx, dim_cb);
    r = srow(c, "Rotate 180\xC2\xB0");
    sw(r, g_settings.rot_flip, flip_cb);

    /* audio */
    c = section(tab, "AUDIO");
    r = srow(c, "Volume");
    sl_vol = lv_slider_create(r);
    lv_slider_set_range(sl_vol, 0, 100);
    lv_slider_set_value(sl_vol, g_settings.volume, LV_ANIM_OFF);
    lv_obj_set_flex_grow(sl_vol, 1);
    lv_obj_add_event_cb(sl_vol, vol_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(sl_vol, released_cb, LV_EVENT_RELEASED, NULL);
    l_vol = ui_label(r, FONT_BODY, COL_YELLOW, "");
    lv_label_set_text_fmt(l_vol, "%d%%", g_settings.volume);
    r = srow(c, "Sci-fi UI sounds");
    sw(r, g_settings.sfx_on, sfx_sw_cb);
    r = srow(c, "Sound effect level");
    sl_sfx = lv_slider_create(r);
    lv_slider_set_range(sl_sfx, 5, 100);
    lv_slider_set_value(sl_sfx, g_settings.sfx_vol, LV_ANIM_OFF);
    lv_obj_set_flex_grow(sl_sfx, 1);
    lv_obj_add_event_cb(sl_sfx, sfx_vol_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(sl_sfx, sfx_rel_cb, LV_EVENT_RELEASED, NULL);

    /* time + units */
    c = section(tab, "TIME & UNITS");
    static char tz_opts[60 * 12];
    int l = 0;
    for (int i = 0; i <= 52; i++) {
        int m = (i - 24) * 30;
        l += snprintf(tz_opts + l, sizeof(tz_opts) - l, "%sUTC%c%02d:%02d", i ? "\n" : "", m < 0 ? '-' : '+', (m < 0 ? -m : m) / 60, (m < 0 ? -m : m) % 60);
    }
    r = srow(c, "Time zone");
    int tz_idx = g_settings.tz_min / 30 + 24;
    dd_tz = dd(r, tz_opts, tz_idx < 0 ? 24 : tz_idx > 52 ? 24 : tz_idx, tz_cb);
    r = srow(c, "24-hour clock");
    sw(r, g_settings.h24, h24_cb);
    r = srow(c, "Metric units");
    sw(r, g_settings.metric, metric_cb);
    r = srow(c, "Night mode at sunset");
    sw(r, !g_settings.night_off, night_cb);

    /* gps */
    c = section(tab, "GPS MODULE (ATGM336H)");
    r = srow(c, "Constellations");
    dd_gmode = dd(r, GPS_MODE_OPTIONS, g_settings.gps_mode, NULL);
    r = srow(c, "Update rate");
    dd_grate = dd(r, GPS_RATE_OPTIONS, g_settings.gps_rate, NULL);
    r = srow(c, "");
    ui_btn(r, LV_SYMBOL_OK " Apply to module", gps_apply_cb, NULL);
    ui_btn_red(r, LV_SYMBOL_REFRESH " Cold start", gps_cold_cb, NULL);

    /* mesh */
    c = section(tab, "MESHTASTIC RADIO");
    r = srow(c, "Default channel");
    dd_ch = dd(r, "0\n1\n2\n3\n4\n5\n6\n7", g_settings.mesh_channel, ch_cb);
    r = srow(c, "Auto-share position");
    int si = 0;
    for (int i = 0; i < 6; i++) {
        if (SHARE_MIN[i] == g_settings.pos_share_min) {
            si = i;
        }
    }
    dd_share = dd(r, "Off\nEvery 5 min\nEvery 10 min\nEvery 15 min\nEvery 30 min\nEvery 60 min", si, share_cb);
    r = srow(c, "Node database");
    ui_btn(r, LV_SYMBOL_REFRESH " Re-sync", resync_cb, NULL);

    /* about */
    c = section(tab, "ABOUT");
    ui_label(c, FONT_BODY, COL_TEXT, "CYBERDECK P4 NAVIGATOR  v" FW_VERSION);
    ui_label(c, FONT_SMALL, COL_DIM, "Guition JC4880P443C (ESP32-P4 + C6) / ATGM336H GPS+BDS /\nXIAO ESP32S3 + Wio-SX1262 Meshtastic / LVGL 9");
}

void page_settings_update(void)
{
}
