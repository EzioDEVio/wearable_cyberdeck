/* NETWORK: WiFi (through the ESP32-C6) scan / connect, offline mode, SNTP */
#include <stdio.h>
#include <string.h>
#include "ui.h"
#include "net.h"
#include "settings.h"

static lv_obj_t *sw_wifi, *l_state, *l_ip, *l_rssi, *l_time, *ap_list, *b_scan;
static uint32_t s_scan_rev = UINT32_MAX;
static net_ap_t s_aps[NET_MAX_AP];
static int s_ap_n;
static lv_obj_t *s_modal, *s_pass_ta;
static char s_sel_ssid[33];

static void wifi_sw_cb(lv_event_t *e)
{
    net_set_enabled(lv_obj_has_state(sw_wifi, LV_STATE_CHECKED));
}

static void scan_cb(lv_event_t *e)
{
    net_scan();
    ui_toast("Scanning...");
}

static void do_connect(void)
{
    net_connect(s_sel_ssid, lv_textarea_get_text(s_pass_ta));
    ui_modal_close(s_modal);
    ui_toast("Connecting to %s", s_sel_ssid);
}

static void connect_cb(lv_event_t *e)
{
    do_connect();
}

static void show_pw_cb(lv_event_t *e)
{
    lv_obj_t *cb = lv_event_get_target_obj(e);
    lv_textarea_set_password_mode(s_pass_ta, !lv_obj_has_state(cb, LV_STATE_CHECKED));
}

static void ap_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i >= s_ap_n) {
        return;
    }
    snprintf(s_sel_ssid, sizeof(s_sel_ssid), "%s", s_aps[i].ssid);
    if (!s_aps[i].secure) {
        net_connect(s_sel_ssid, "");
        ui_toast("Connecting to %s", s_sel_ssid);
        return;
    }
    lv_obj_t *c;
    char t[48];
    snprintf(t, sizeof(t), "JOIN %s", s_sel_ssid);
    s_modal = ui_modal(t, &c);
    s_pass_ta = lv_textarea_create(c);
    lv_textarea_set_one_line(s_pass_ta, true);
    lv_textarea_set_password_mode(s_pass_ta, true);
    lv_textarea_set_max_length(s_pass_ta, 64);
    lv_textarea_set_placeholder_text(s_pass_ta, "Password");
    if (!strcmp(g_settings.wifi_ssid, s_sel_ssid)) {
        lv_textarea_set_text(s_pass_ta, g_settings.wifi_pass);
    }
    lv_obj_set_width(s_pass_ta, LV_PCT(100));
    ui_keyboard_attach(s_pass_ta);
    lv_obj_add_event_cb(s_pass_ta, connect_cb, LV_EVENT_READY, NULL);
    lv_obj_t *cb = lv_checkbox_create(c);
    lv_checkbox_set_text(cb, "Show password");
    lv_obj_set_style_text_color(cb, COL_TEXT, 0);
    lv_obj_add_event_cb(cb, show_pw_cb, LV_EVENT_VALUE_CHANGED, NULL);
    ui_btn(c, LV_SYMBOL_OK " Connect", connect_cb, NULL);
    lv_obj_send_event(s_pass_ta, LV_EVENT_FOCUSED, NULL);
}

static void disc_cb(lv_event_t *e)
{
    net_disconnect(false);
}

static void forget_cb(lv_event_t *e)
{
    net_disconnect(true);
    ui_toast("Network forgotten");
}

void page_net_create(lv_obj_t *tab)
{
    lv_obj_remove_flag(tab, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(tab, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(tab, 8, 0);

    lv_obj_t *sc;
    lv_obj_t *sp = ui_panel(tab, NULL, &sc);
    lv_obj_set_size(sp, 330, LV_PCT(100));
    lv_obj_add_flag(sp, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *r = lv_obj_create(sc);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    ui_label(r, FONT_BODY, COL_TEXT, "WiFi radio");
    sw_wifi = lv_switch_create(r);
    if (g_settings.wifi_enabled) {
        lv_obj_add_state(sw_wifi, LV_STATE_CHECKED);
    }
    lv_obj_add_event_cb(sw_wifi, wifi_sw_cb, LV_EVENT_VALUE_CHANGED, NULL);

    l_state = ui_label(sc, FONT_STENCIL_S, COL_YELLOW, "");
    ui_kv(sc, "IP ADDRESS", &l_ip);
    ui_kv(sc, "SIGNAL", &l_rssi);
    ui_kv(sc, "TIME SYNC", &l_time);

    lv_obj_t *sp2 = lv_obj_create(sc);
    lv_obj_remove_style_all(sp2);
    lv_obj_set_flex_grow(sp2, 1);

    ui_label(sc, FONT_SMALL, COL_DIM, "WiFi runs on the on-board ESP32-C6.\nTurn it off for OFFLINE MODE: GPS, mesh,\nmusic and maps keep working.");
    lv_obj_t *br = lv_obj_create(sc);
    lv_obj_remove_style_all(br);
    lv_obj_set_size(br, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(br, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(br, 8, 0);
    lv_obj_t *b1 = ui_btn(br, LV_SYMBOL_CLOSE " DROP", disc_cb, NULL);
    lv_obj_set_flex_grow(b1, 1);
    lv_obj_t *b2 = ui_btn_red(br, LV_SYMBOL_TRASH " FORGET", forget_cb, NULL);
    lv_obj_set_flex_grow(b2, 1);

    lv_obj_t *lc;
    lv_obj_t *lp = ui_panel(tab, NULL, &lc);
    lv_obj_set_flex_grow(lp, 1);
    lv_obj_set_height(lp, LV_PCT(100));
    ap_list = lv_list_create(lc);
    ui_style_list(ap_list);
    lv_obj_set_width(ap_list, LV_PCT(100));
    lv_obj_set_flex_grow(ap_list, 1);
    lv_list_add_text(ap_list, "Tap SCAN to search");
    b_scan = ui_btn(lc, LV_SYMBOL_REFRESH " SCAN", scan_cb, NULL);
    lv_obj_set_width(b_scan, LV_PCT(100));
}

void page_net_update(void)
{
    net_status_t n;
    net_get_status(&n);
    static const char *st[] = {"RADIO OFF", "NOT CONNECTED", "CONNECTING...", "ONLINE", "CONNECT FAILED"};
    if (!n.ready) {
        lv_label_set_text(l_state, "STARTING C6...");
    } else if (n.state == NET_CONNECTED || n.state == NET_CONNECTING || n.state == NET_FAILED) {
        lv_label_set_text_fmt(l_state, "%s\n%s", st[n.state], n.ssid);
    } else {
        lv_label_set_text(l_state, st[n.state]);
    }
    lv_obj_set_style_text_color(l_state, n.state == NET_CONNECTED ? COL_GREEN : n.state == NET_FAILED ? COL_RED : COL_YELLOW, 0);
    lv_label_set_text(l_ip, n.ip[0] ? n.ip : "--");
    if (n.state == NET_CONNECTED) {
        lv_label_set_text_fmt(l_rssi, "%d dBm", n.rssi);
    } else {
        lv_label_set_text(l_rssi, "--");
    }
    lv_label_set_text(l_time, n.time_synced ? "NTP OK" : "GPS / none");
    lv_label_set_text(lv_obj_get_child(b_scan, 0), n.scanning ? "SCANNING..." : LV_SYMBOL_REFRESH " SCAN");

    if (n.scan_rev != s_scan_rev) {
        s_scan_rev = n.scan_rev;
        if (n.scan_rev == 0) {
            return;
        }
        s_ap_n = net_get_scan(s_aps, NET_MAX_AP);
        lv_obj_clean(ap_list);
        if (!s_ap_n) {
            lv_list_add_text(ap_list, "No networks found");
        }
        char b[64];
        for (int i = 0; i < s_ap_n; i++) {
            snprintf(b, sizeof(b), "%s  %s%d dBm", s_aps[i].ssid, s_aps[i].secure ? LV_SYMBOL_EYE_CLOSE " " : "", s_aps[i].rssi);
            lv_obj_t *btn = lv_list_add_button(ap_list, LV_SYMBOL_WIFI, b);
            ui_style_list_btn(btn);
            lv_obj_add_event_cb(btn, ap_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        }
    }
}
