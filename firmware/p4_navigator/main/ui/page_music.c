/* MUSIC: MP3/WAV player for /sdcard/music */
#include <stdio.h>
#include "esp_random.h"
#include "ui.h"
#include "music.h"
#include "settings.h"

#include "storage.h"

#define EQ_BARS 18
static lv_obj_t *pl_list, *l_title, *l_state, *b_play, *sl_vol, *l_vol, *eq[EQ_BARS];
static lv_obj_t *b_shuf, *b_rep;
static int s_built_count = -1, s_hl = -2;

static void track_cb(lv_event_t *e)
{
    music_play((int)(intptr_t)lv_event_get_user_data(e));
}
static void prev_cb(lv_event_t *e)
{
    music_prev();
}
static void next_cb(lv_event_t *e)
{
    music_next();
}
static void play_cb(lv_event_t *e)
{
    music_toggle();
}
static void stop_cb(lv_event_t *e)
{
    music_stop();
}

static void toggle_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_target_obj(e);
    bool on = lv_obj_has_state(b, LV_STATE_CHECKED);
    if (b == b_shuf) {
        music_set_shuffle(on);
    } else {
        music_set_repeat(on);
    }
}

static void vol_cb(lv_event_t *e)
{
    int v = lv_slider_get_value(sl_vol);
    g_settings.volume = v;
    music_set_volume(v);
    lv_label_set_text_fmt(l_vol, LV_SYMBOL_VOLUME_MAX " %d%%", v);
}

static void vol_save_cb(lv_event_t *e)
{
    settings_save();
}

static lv_obj_t *toggle_btn(lv_obj_t *parent, const char *txt)
{
    lv_obj_t *b = ui_btn(parent, txt, NULL, NULL);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CHECKABLE);
    lv_obj_set_style_bg_color(b, COL_PANEL2, 0);
    lv_obj_set_style_text_color(b, COL_DIM, 0);
    lv_obj_set_style_bg_color(b, COL_YELLOW, LV_STATE_CHECKED);
    lv_obj_set_style_text_color(b, COL_BLACK, LV_STATE_CHECKED);
    lv_obj_add_event_cb(b, toggle_cb, LV_EVENT_VALUE_CHANGED, NULL);
    return b;
}

void page_music_create(lv_obj_t *tab)
{
    lv_obj_remove_flag(tab, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(tab, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(tab, 8, 0);

    lv_obj_t *lc;
    lv_obj_t *lp = ui_panel(tab, NULL, &lc);
    lv_obj_set_size(lp, 300, LV_PCT(100));
    pl_list = lv_list_create(lc);
    ui_style_list(pl_list);
    lv_obj_set_width(pl_list, LV_PCT(100));
    lv_obj_set_flex_grow(pl_list, 1);

    lv_obj_t *nc;
    lv_obj_t *np = ui_panel(tab, NULL, &nc);
    lv_obj_set_flex_grow(np, 1);
    lv_obj_set_height(np, LV_PCT(100));
    lv_obj_set_flex_align(nc, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    /* fake spectrum visualiser */
    lv_obj_t *eqbox = lv_obj_create(nc);
    lv_obj_remove_style_all(eqbox);
    lv_obj_set_size(eqbox, LV_PCT(100), 70);
    lv_obj_set_flex_flow(eqbox, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(eqbox, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(eqbox, 4, 0);
    for (int i = 0; i < EQ_BARS; i++) {
        eq[i] = lv_obj_create(eqbox);
        lv_obj_remove_style_all(eq[i]);
        lv_obj_set_size(eq[i], 12, 6);
        lv_obj_set_style_bg_opa(eq[i], LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(eq[i], i % 3 == 0 ? COL_RED : COL_YELLOW, 0);
    }

    l_title = ui_label(nc, FONT_STENCIL_S, COL_YELLOW, "NO TRACK");
    lv_label_set_long_mode(l_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(l_title, LV_PCT(100));
    lv_obj_set_style_text_align(l_title, LV_TEXT_ALIGN_CENTER, 0);
    l_state = ui_label(nc, FONT_SMALL, COL_DIM, "");

    lv_obj_t *ctl = lv_obj_create(nc);
    lv_obj_remove_style_all(ctl);
    lv_obj_set_size(ctl, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(ctl, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ctl, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(ctl, 12, 0);
    lv_obj_set_style_pad_ver(ctl, 2, 0);
    ui_btn(ctl, LV_SYMBOL_PREV, prev_cb, NULL);
    b_play = ui_btn(ctl, LV_SYMBOL_PLAY, play_cb, NULL);
    lv_obj_set_style_text_font(b_play, FONT_BIG, 0);
    lv_obj_set_style_pad_hor(b_play, 26, 0);
    ui_btn(ctl, LV_SYMBOL_NEXT, next_cb, NULL);
    ui_btn_red(ctl, LV_SYMBOL_STOP, stop_cb, NULL);

    lv_obj_t *tg = lv_obj_create(nc);
    lv_obj_remove_style_all(tg);
    lv_obj_set_size(tg, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(tg, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tg, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(tg, 12, 0);
    b_shuf = toggle_btn(tg, LV_SYMBOL_SHUFFLE " Shuffle");
    b_rep = toggle_btn(tg, LV_SYMBOL_LOOP " Repeat");

    l_vol = ui_label(nc, FONT_BODY, COL_TEXT, "");
    sl_vol = lv_slider_create(nc);
    lv_obj_set_width(sl_vol, LV_PCT(85));
    lv_slider_set_range(sl_vol, 0, 100);
    lv_slider_set_value(sl_vol, g_settings.volume, LV_ANIM_OFF);
    lv_obj_add_event_cb(sl_vol, vol_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(sl_vol, vol_save_cb, LV_EVENT_RELEASED, NULL);
    lv_label_set_text_fmt(l_vol, LV_SYMBOL_VOLUME_MAX " %d%%", g_settings.volume);

}

static void build_playlist(void)
{
    lv_obj_clean(pl_list);
    int n = music_count();
    s_built_count = n;
    s_hl = -2;
    if (!g_sd_mounted) {
        lv_list_add_text(pl_list, "SD card not inserted");
        return;
    }
    if (n == 0) {
        lv_list_add_text(pl_list, "No tracks in /sdcard/music");
        return;
    }
    for (int i = 0; i < n; i++) {
        lv_obj_t *b = lv_list_add_button(pl_list, LV_SYMBOL_AUDIO, music_name(i));
        ui_style_list_btn(b);
        lv_obj_add_event_cb(b, track_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
}

void page_music_update(void)
{
    static int rescan_ticks;
    if (g_sd_mounted && !music_available() && ++rescan_ticks >= 10) {
        rescan_ticks = 0;
        music_rescan();
    }
    if (music_count() != s_built_count) {
        build_playlist();
    }
    int cur = music_current();
    music_state_t st = music_state();
    if (cur != s_hl && s_built_count > 0) {
        for (int i = 0; i < s_built_count; i++) {
            lv_obj_t *b = lv_obj_get_child(pl_list, i);
            if (!b) {
                break;
            }
            lv_obj_set_style_bg_color(b, i == cur ? COL_YELLOW_DK : COL_PANEL2, 0);
        }
        s_hl = cur;
    }
    lv_label_set_text(l_title, cur >= 0 ? music_name(cur) : "NO TRACK");
    lv_label_set_text(lv_obj_get_child(b_play, 0), st == MUSIC_PLAYING ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    lv_label_set_text(l_state, st == MUSIC_PLAYING ? "PLAYING" : st == MUSIC_PAUSED ? "PAUSED" : "STOPPED");
    for (int i = 0; i < EQ_BARS; i++) {
        int h = st == MUSIC_PLAYING ? 8 + (int)(esp_random() % 60) : 6;
        lv_obj_set_height(eq[i], h);
    }
}
