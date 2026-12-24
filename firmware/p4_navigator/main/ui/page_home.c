/* HOME: wallpaper shows through; big stencil clock and live status cards */
#include <stdio.h>
#include "ui.h"
#include "sfx.h"
#include "gps.h"
#include "mesh.h"
#include "net.h"
#include "power.h"
#include "music.h"
#include "ble_kbd.h"
#include "settings.h"

#include "storage.h"

static lv_obj_t *l_clock, *l_sec, *l_date, *l_mode, *l_pwr;
static lv_obj_t *t_gps, *t_mesh, *t_net, *t_aux;

static void card_click(lv_event_t *e)
{
    ui_goto_tab((int)(intptr_t)lv_event_get_user_data(e));
}

static lv_obj_t *card(lv_obj_t *parent, const char *icon, const char *name, int tab)
{
    lv_obj_t *t = lv_obj_create(parent);
    lv_obj_remove_style_all(t);
    lv_obj_set_size(t, LV_PCT(100), 74);
    lv_obj_set_style_bg_color(t, lv_color_hex(0x0A0A08), 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_80, 0);
    lv_obj_set_style_border_side(t, LV_BORDER_SIDE_LEFT, 0);
    lv_obj_set_style_border_width(t, 6, 0);
    lv_obj_set_style_border_color(t, COL_YELLOW, 0);
    lv_obj_set_style_pad_left(t, 14, 0);
    lv_obj_set_style_bg_color(t, COL_PANEL2, LV_STATE_PRESSED);
    lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(t, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(t, card_click, LV_EVENT_CLICKED, (void *)(intptr_t)tab);
    lv_obj_add_event_cb(t, ui_sfx_tap_cb, LV_EVENT_PRESSED, NULL);

    lv_obj_t *ic = ui_label(t, FONT_BIG, COL_YELLOW, icon);
    lv_obj_align(ic, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *n = ui_label(t, FONT_SMALL, COL_DIM, name);
    lv_obj_align(n, LV_ALIGN_TOP_LEFT, 50, 10);
    lv_obj_t *v = ui_label(t, FONT_BODY, COL_TEXT, "--");
    lv_obj_align(v, LV_ALIGN_BOTTOM_LEFT, 50, -10);
    lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
    lv_obj_set_width(v, 300);
    return v;
}

void page_home_create(lv_obj_t *tab)
{
    lv_obj_remove_flag(tab, LV_OBJ_FLAG_SCROLLABLE);

    l_clock = ui_label(tab, FONT_STENCIL_XL, COL_YELLOW, "--:--");
    lv_obj_set_pos(l_clock, 12, 10);
    lv_obj_set_style_text_opa(l_clock, LV_OPA_COVER, 0);
    l_sec = ui_label(tab, FONT_STENCIL_M, COL_RED, "");
    l_date = ui_label(tab, FONT_STENCIL_S, COL_TEXT, "");
    lv_obj_set_pos(l_date, 16, 140);
    l_mode = ui_label(tab, FONT_STENCIL_S, COL_RED, "");
    lv_obj_set_pos(l_mode, 16, 182);
    l_pwr = ui_label(tab, FONT_BODY, COL_TEXT, "");
    lv_obj_set_pos(l_pwr, 16, 240);

    lv_obj_t *col = lv_obj_create(tab);
    lv_obj_remove_style_all(col);
    lv_obj_set_size(col, 370, LV_PCT(100));
    lv_obj_align(col, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 8, 0);
    lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE);

    t_gps  = card(col, LV_SYMBOL_GPS, "GPS / BDS", TAB_NAV);
    t_mesh = card(col, LV_SYMBOL_ENVELOPE, "MESHTASTIC", TAB_MESH);
    t_net  = card(col, LV_SYMBOL_WIFI, "NETWORK", TAB_NET);
    t_aux  = card(col, LV_SYMBOL_KEYBOARD, "PI KEYBOARD / AUDIO", TAB_KEYS);
}

void page_home_update(void)
{
    static gps_data_t g;
    char buf[96];

    ui_format_time(buf, sizeof(buf), false);
    lv_label_set_text(l_clock, buf);
    ui_format_time(buf, sizeof(buf), true);
    lv_label_set_text(l_sec, buf[0] == '-' ? "" : buf + 6);
    lv_obj_align_to(l_sec, l_clock, LV_ALIGN_OUT_RIGHT_BOTTOM, 6, -14);
    ui_format_date(buf, sizeof(buf));
    lv_label_set_text(l_date, buf);

    gps_get(&g);
    if (!g.connected) {
        lv_label_set_text(t_gps, "NO DATA - check wiring");
    } else if (!g.fix) {
        snprintf(buf, sizeof(buf), "Searching... %d in view", g.sats_view);
        lv_label_set_text(t_gps, buf);
    } else {
        snprintf(buf, sizeof(buf), "%s fix  %d sats  %.4f,%.4f", g.fix_type == 3 ? "3D" : "2D", g.sats_used, g.lat, g.lon);
        lv_label_set_text(t_gps, buf);
    }
    lv_obj_set_style_text_color(t_gps, !g.connected ? COL_RED : g.fix ? COL_GREEN : COL_TEXT, 0);

    mesh_status_t m;
    mesh_get_status(&m);
    if (!m.link_up) {
        lv_label_set_text(t_mesh, "Radio offline");
        lv_obj_set_style_text_color(t_mesh, COL_RED, 0);
    } else {
        snprintf(buf, sizeof(buf), "%s  %d nodes  %d new", m.my_short[0] ? m.my_short : "linked",
                 m.node_count > 0 ? m.node_count - 1 : 0, page_mesh_unread());
        lv_label_set_text(t_mesh, buf);
        lv_obj_set_style_text_color(t_mesh, COL_TEXT, 0);
    }

    net_status_t n;
    net_get_status(&n);
    switch (n.state) {
    case NET_CONNECTED:  snprintf(buf, sizeof(buf), "%s  %s", n.ssid, n.ip); break;
    case NET_CONNECTING: snprintf(buf, sizeof(buf), "Connecting to %s", n.ssid); break;
    case NET_OFF:        snprintf(buf, sizeof(buf), "Radio off"); break;
    case NET_FAILED:     snprintf(buf, sizeof(buf), "Failed: %s", n.ssid); break;
    default:             snprintf(buf, sizeof(buf), "Not connected"); break;
    }
    lv_label_set_text(t_net, buf);
    lv_label_set_text(l_mode, n.state == NET_CONNECTED ? "// ONLINE - SURVIVAL OPS" : "// OFFLINE MODE - SURVIVAL OPS");

    blek_state_t bs = ble_kbd_state();
    const char *kb = bs == BLEK_CONNECTED ? "Pi connected" : bs == BLEK_ADVERTISING ? "Ready to pair" :
                     bs == BLEK_ERROR ? "Bluetooth error" : "Starting...";
    if (music_state() == MUSIC_PLAYING && music_current() >= 0) {
        snprintf(buf, sizeof(buf), "%s  " LV_SYMBOL_PLAY " %s", kb, music_name(music_current()));
    } else {
        snprintf(buf, sizeof(buf), "%s  |  %d tracks", kb, music_count());
    }
    lv_label_set_text(t_aux, buf);

    float v = power_battery_volts();
    int pct = power_battery_percent(v);
    if (pct < 0) {
        snprintf(buf, sizeof(buf), LV_SYMBOL_USB " USB power   " LV_SYMBOL_SD_CARD " SD %s", g_sd_mounted ? "OK" : "missing");
    } else {
        snprintf(buf, sizeof(buf), LV_SYMBOL_BATTERY_FULL " %d%%  %.2f V   " LV_SYMBOL_SD_CARD " SD %s", pct, v, g_sd_mounted ? "OK" : "missing");
    }
    lv_label_set_text(l_pwr, buf);
}
