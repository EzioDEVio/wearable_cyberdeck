/* LORA: Meshtastic chats (one per channel and per person, unread counts, delivery ticks,
 * history kept on the SD card), full node list, trace route, quick messages, SOS */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "ui.h"
#include "map_view.h"
#include "mesh.h"
#include "gps.h"
#include "geo.h"
#include "settings.h"
#include "sfx.h"

static lv_obj_t *ta_msg, *msg_box, *node_list, *conv_list, *l_title, *b_trace, *l_link, *l_nodesum;
static lv_obj_t *v_chat, *v_nodes, *b_tab_chat, *b_tab_nodes;
static uint32_t s_msg_rev = UINT32_MAX, s_node_rev = UINT32_MAX, s_trace_rev;
static uint32_t s_last_share_ms, s_last_nodes_ms;
static mesh_node_t s_nodes[MESH_MAX_NODES];
static mesh_msg_t *s_msgs;            /* PSRAM copy of the radio's message ring */
static int s_msg_n;
static char s_chan_sig[128];
static char s_chan_names[8][16];
static int s_unread;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* ------------------------------------------------------------------ conversations */
typedef struct {
    bool     dm;
    uint32_t key;          /* channel index, or the other node's number */
    uint8_t  ch;           /* channel used to send */
    uint32_t last_seq;
    int      unread;
} conv_t;
#define MAX_CONV 40
static conv_t s_conv[MAX_CONV];
static int s_conv_n;
static bool s_cur_dm;
static uint32_t s_cur_key;            /* channel 0 by default */
static uint8_t s_cur_ch;

typedef struct {
    bool dm;
    uint32_t key, seen;
} seen_t;
static seen_t s_seen[64];
static int s_seen_n;

static uint32_t seen_get(bool dm, uint32_t key)
{
    for (int i = 0; i < s_seen_n; i++) {
        if (s_seen[i].dm == dm && s_seen[i].key == key) {
            return s_seen[i].seen;
        }
    }
    return 0;
}

static void seen_set(bool dm, uint32_t key, uint32_t seq)
{
    for (int i = 0; i < s_seen_n; i++) {
        if (s_seen[i].dm == dm && s_seen[i].key == key) {
            if (seq > s_seen[i].seen) {
                s_seen[i].seen = seq;
            }
            return;
        }
    }
    if (s_seen_n < 64) {
        s_seen[s_seen_n++] = (seen_t) {dm, key, seq};
    }
}

static bool msg_in(const mesh_msg_t *m, bool dm, uint32_t key)
{
    if (!dm) {
        return m->to == MESH_BROADCAST && m->channel == key;
    }
    return m->to != MESH_BROADCAST && (m->outgoing ? m->to : m->from) == key;
}

static conv_t *conv_find(bool dm, uint32_t key)
{
    for (int i = 0; i < s_conv_n; i++) {
        if (s_conv[i].dm == dm && s_conv[i].key == key) {
            return &s_conv[i];
        }
    }
    return NULL;
}

static conv_t *conv_add(bool dm, uint32_t key, uint8_t ch)
{
    conv_t *c = conv_find(dm, key);
    if (!c && s_conv_n < MAX_CONV) {
        c = &s_conv[s_conv_n++];
        *c = (conv_t) {dm, key, ch, 0, 0};
    }
    return c;
}

static int conv_cmp(const void *a, const void *b)
{
    const conv_t *x = a, *y = b;
    if (x->dm != y->dm) {
        return x->dm - y->dm;                   /* channels first */
    }
    if (!x->dm) {
        return (int)x->key - (int)y->key;
    }
    return (y->last_seq > x->last_seq) - (y->last_seq < x->last_seq);   /* newest chat first */
}

static void build_convs(void)
{
    s_conv_n = 0;
    for (int i = 0; i < 8; i++) {
        if (i == 0 || s_chan_names[i][0]) {
            conv_add(false, i, i);
        }
    }
    s_unread = 0;
    for (int i = 0; i < s_msg_n; i++) {
        mesh_msg_t *m = &s_msgs[i];
        bool dm = m->to != MESH_BROADCAST;
        uint32_t key = dm ? (m->outgoing ? m->to : m->from) : m->channel;
        conv_t *c = conv_add(dm, key, m->channel);
        if (!c) {
            continue;
        }
        c->last_seq = m->seq;
        c->ch = m->channel;
        if (m->history) {
            seen_set(dm, key, m->seq);
        }
    }
    if (s_cur_dm) {
        conv_add(true, s_cur_key, s_cur_ch);
    }
    bool active = ui_active_tab() == TAB_MESH && !lv_obj_has_flag(v_chat, LV_OBJ_FLAG_HIDDEN);
    for (int k = 0; k < s_conv_n; k++) {
        conv_t *c = &s_conv[k];
        if (active && c->dm == s_cur_dm && c->key == s_cur_key) {
            seen_set(c->dm, c->key, c->last_seq);
        }
        uint32_t seen = seen_get(c->dm, c->key);
        c->unread = 0;
        for (int i = 0; i < s_msg_n; i++) {
            mesh_msg_t *m = &s_msgs[i];
            if (!m->outgoing && !m->history && m->seq > seen && msg_in(m, c->dm, c->key)) {
                c->unread++;
            }
        }
        s_unread += c->unread;
    }
    qsort(s_conv, s_conv_n, sizeof(conv_t), conv_cmp);
}

int page_mesh_unread(void)
{
    return s_unread;
}

static void conv_name(const conv_t *c, char *b, size_t n)
{
    if (c->dm) {
        char nm[16];
        mesh_node_label(c->key, nm, sizeof(nm));
        snprintf(b, n, LV_SYMBOL_ENVELOPE " %s", nm);
    } else {
        snprintf(b, n, "# %lu %s", (unsigned long)c->key, s_chan_names[c->key][0] ? s_chan_names[c->key] : "");
    }
}

/* ------------------------------------------------------------------ send */
static uint32_t cur_dest(void)
{
    return s_cur_dm ? s_cur_key : MESH_BROADCAST;
}

static uint8_t cur_channel(void)
{
    return s_cur_dm ? s_cur_ch : (uint8_t)s_cur_key;
}

static void do_send(void)
{
    const char *txt = lv_textarea_get_text(ta_msg);
    if (!txt || !*txt) {
        return;
    }
    if (mesh_send_text(txt, cur_dest(), cur_channel())) {
        lv_textarea_set_text(ta_msg, "");
    } else {
        ui_toast("Send failed - radio not linked?");
    }
}

static void send_cb(lv_event_t *e)
{
    do_send();
}

static void ta_ready_cb(lv_event_t *e)
{
    do_send();
}

static void share_cb(lv_event_t *e)
{
    static gps_data_t g;
    gps_get(&g);
    if (!g.fix) {
        ui_toast("No GPS fix yet");
        return;
    }
    if (mesh_send_position(g.lat, g.lon, (int32_t)g.alt_m, s_cur_dm ? g_settings.mesh_channel : cur_channel())) {
        ui_toast("Position sent to mesh");
    }
}

/* ------------------------------------------------------------------ quick messages + SOS */
static void pos_suffix(char *b, size_t n)
{
    static gps_data_t g;
    gps_get(&g);
    if (g.fix) {
        char mg[32];
        geo_mgrs(mg, sizeof(mg), g.lat, g.lon);
        snprintf(b, n, " @%.5f,%.5f MGRS %s", g.lat, g.lon, mg);
    } else {
        b[0] = 0;
    }
}

static const char *QUICK[] = {"OK", "MOVING", "AT RALLY POINT", "NEED HELP"};
static const char *QUICK_BTN[] = {"OK", "MOVING", "RALLY", "HELP"};
static void quick_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    char m[MESH_TEXT_MAX + 1], sfx[64] = "";
    if (i >= 1) {
        pos_suffix(sfx, sizeof(sfx));
    }
    snprintf(m, sizeof(m), "%s%s", QUICK[i], sfx);
    if (mesh_send_text(m, cur_dest(), cur_channel())) {
        ui_toast("Sent: %s", QUICK[i]);
    } else {
        ui_toast("Send failed - radio not linked?");
    }
}

/* SOS: broadcast text + position on the primary channel now and every 60 s until cancelled */
static lv_timer_t *s_sos_timer;
static lv_obj_t *s_sos_btn, *s_sos_modal;
static int s_sos_count;
static void sos_send(void)
{
    char m[MESH_TEXT_MAX + 1], sfx[64] = "";
    static gps_data_t g;
    pos_suffix(sfx, sizeof(sfx));
    snprintf(m, sizeof(m), "SOS! NEED HELP%s", sfx[0] ? sfx : " (no GPS fix)");
    mesh_send_text(m, MESH_BROADCAST, 0);
    gps_get(&g);
    if (g.fix) {
        mesh_send_position(g.lat, g.lon, (int32_t)g.alt_m, 0);
    }
    s_sos_count++;
    if (s_sos_btn) {
        lv_label_set_text_fmt(lv_obj_get_child(s_sos_btn, 0), "SOS ON (%d)", s_sos_count);
    }
}
static void sos_tick(lv_timer_t *t)
{
    sos_send();
}
static void sos_go_cb(lv_event_t *e)
{
    if (s_sos_modal) {
        ui_modal_close(s_sos_modal);
        s_sos_modal = NULL;
    }
    s_sos_count = 0;
    sos_send();
    s_sos_timer = lv_timer_create(sos_tick, 60000, NULL);
    sfx_play(SFX_ERROR);
    ui_toast("SOS sent. Repeating every 60 s");
}
static void sos_cb(lv_event_t *e)
{
    if (s_sos_timer) {
        lv_timer_delete(s_sos_timer);
        s_sos_timer = NULL;
        lv_label_set_text(lv_obj_get_child(s_sos_btn, 0), LV_SYMBOL_WARNING " SOS");
        ui_toast("SOS stopped after %d sends", s_sos_count);
        mesh_send_text("SOS cancelled - I am OK", MESH_BROADCAST, 0);
        return;
    }
    lv_obj_t *c;
    s_sos_modal = ui_modal("SEND SOS?", &c);
    ui_label(c, FONT_BODY, COL_TEXT, "Broadcasts \"SOS! NEED HELP\" with your GPS position and MGRS to every LoRa node on the primary channel, then repeats every 60 s until you tap SOS again.");
    lv_obj_t *b = ui_btn_red(c, LV_SYMBOL_WARNING " SEND SOS NOW", sos_go_cb, NULL);
    lv_obj_set_width(b, LV_PCT(100));
}

/* incoming SOS / position in a message: alert, offer to navigate */
static double s_alert_lat, s_alert_lon;
static char s_alert_from[16];
static lv_obj_t *s_alert_modal;
static uint32_t s_alert_seq;
static bool parse_pos(const char *t, double *la, double *lo)
{
    const char *at = strchr(t, '@');
    return at && sscanf(at + 1, "%lf,%lf", la, lo) == 2 && *la > -90 && *la < 90 && *lo > -180 && *lo < 180;
}
static void alert_nav_cb(lv_event_t *e)
{
    ui_nav_set_target(s_alert_from, s_alert_lat, s_alert_lon, 0);
    if (s_alert_modal) {
        ui_modal_close(s_alert_modal);
        s_alert_modal = NULL;
    }
    ui_toast("Target: %s - see NAV / MAP", s_alert_from);
}
static void msg_click_cb(lv_event_t *e)
{
    uint32_t seq = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    for (int i = 0; i < s_msg_n; i++) {
        double la, lo;
        if (s_msgs[i].seq == seq && parse_pos(s_msgs[i].text, &la, &lo)) {
            mesh_node_label(s_msgs[i].from, s_alert_from, sizeof(s_alert_from));
            ui_nav_set_target(s_alert_from, la, lo, 0);
            ui_toast("Target: %s - see NAV / MAP", s_alert_from);
        }
    }
}

static void check_sos(void)
{
    mesh_msg_t *hit = NULL;
    for (int i = 0; i < s_msg_n; i++) {
        mesh_msg_t *m = &s_msgs[i];
        if (m->seq > s_alert_seq && !m->outgoing && !m->history && !strncmp(m->text, "SOS!", 4)) {
            hit = m;
        }
    }
    if (s_msg_n) {
        s_alert_seq = s_msgs[s_msg_n - 1].seq;
    }
    if (!hit) {
        return;
    }
    sfx_play(SFX_ERROR);
    mesh_node_label(hit->from, s_alert_from, sizeof(s_alert_from));
    lv_obj_t *c;
    if (s_alert_modal) {
        ui_modal_close(s_alert_modal);
    }
    s_alert_modal = ui_modal("INCOMING SOS", &c);
    char b[96];
    snprintf(b, sizeof(b), "From %s", s_alert_from);
    ui_label(c, FONT_MED, COL_RED, b);
    lv_obj_t *t = ui_label(c, FONT_BODY, COL_TEXT, hit->text);
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(t, LV_PCT(100));
    if (parse_pos(hit->text, &s_alert_lat, &s_alert_lon)) {
        lv_obj_t *nb = ui_btn_red(c, LV_SYMBOL_GPS " NAVIGATE TO THEM", alert_nav_cb, NULL);
        lv_obj_set_width(nb, LV_PCT(100));
    }
}

/* ------------------------------------------------------------------ views */
static void rebuild_convs(void);
static void rebuild_messages(void);

static void show_view(bool chat)
{
    if (chat) {
        lv_obj_remove_flag(v_chat, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(v_nodes, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_state(b_tab_chat, LV_STATE_CHECKED);
        lv_obj_remove_state(b_tab_nodes, LV_STATE_CHECKED);
    } else {
        lv_obj_add_flag(v_chat, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(v_nodes, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_state(b_tab_nodes, LV_STATE_CHECKED);
        lv_obj_remove_state(b_tab_chat, LV_STATE_CHECKED);
        s_node_rev = UINT32_MAX;          /* refresh the node list now */
    }
}

static bool chat_visible(void)
{
    return !lv_obj_has_flag(v_chat, LV_OBJ_FLAG_HIDDEN);
}

static void open_conv(bool dm, uint32_t key, uint8_t ch)
{
    s_cur_dm = dm;
    s_cur_key = key;
    s_cur_ch = ch;
    show_view(true);
    build_convs();
    rebuild_convs();
    rebuild_messages();
}

static void conv_click_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i >= 0 && i < s_conv_n) {
        open_conv(s_conv[i].dm, s_conv[i].key, s_conv[i].ch);
    }
}

static void tab_chat_cb(lv_event_t *e)
{
    show_view(true);
    build_convs();
    rebuild_convs();
}

static void tab_nodes_cb(lv_event_t *e)
{
    show_view(false);
    rebuild_convs();
}

/* ------------------------------------------------------------------ trace route */
static lv_obj_t *s_trace_modal, *s_trace_lbl;
static void hop_name(uint32_t num, char *h, size_t n)
{
    if (num == MESH_BROADCAST) {
        snprintf(h, n, "?");
    } else {
        mesh_node_label(num, h, n);
    }
}

static void trace_render(void)
{
    if (!s_trace_modal) {
        return;
    }
    mesh_trace_t t;
    mesh_get_trace(&t);
    char b[600], nm[16], h[16];
    int l = 0;
    mesh_node_label(t.dest, nm, sizeof(nm));
    if (t.state == 1) {
        snprintf(b, sizeof(b), "Asking %s which nodes carry our messages...\n(can take up to a minute)", nm);
    } else if (t.state == 3) {
        snprintf(b, sizeof(b), "No answer from %s.\nIt may be out of range or asleep, or the mesh is limiting trace requests (one per 30 s).", nm);
    } else if (t.state == 2) {
        l += snprintf(b + l, sizeof(b) - l, "OUT:  ME");
        for (int i = 0; i < t.n_fwd; i++) {
            hop_name(t.fwd[i], h, sizeof(h));
            l += snprintf(b + l, sizeof(b) - l, "  >  %s (%.1f dB)", h, t.snr_fwd[i]);
        }
        l += snprintf(b + l, sizeof(b) - l, "  >  %s (%.1f dB)\n", nm, t.snr_fwd[t.n_fwd]);
        if (t.has_back) {
            l += snprintf(b + l, sizeof(b) - l, "BACK: %s", nm);
            for (int i = 0; i < t.n_back; i++) {
                hop_name(t.back[i], h, sizeof(h));
                l += snprintf(b + l, sizeof(b) - l, "  >  %s (%.1f dB)", h, t.snr_back[i]);
            }
            l += snprintf(b + l, sizeof(b) - l, "  >  ME (%.1f dB)\n", t.snr_back[t.n_back]);
        }
        snprintf(b + l, sizeof(b) - l, "\n%s", t.n_fwd == 0 ? "Direct link: no relays in between." :
                 "Each name is a node that relayed the message. dB = signal quality at that hop (higher is better).");
    } else {
        snprintf(b, sizeof(b), "-");
    }
    lv_label_set_text(s_trace_lbl, b);
}

static void trace_close_cb(lv_event_t *e)
{
    lv_obj_t *m = s_trace_modal;
    s_trace_modal = NULL;
    if (m) {
        ui_modal_close(m);
    }
}

static void start_trace(uint32_t dest, uint8_t ch)
{
    if (!mesh_traceroute(dest, ch)) {
        ui_toast("Radio not linked");
        return;
    }
    lv_obj_t *c;
    char nm[16], t[32];
    mesh_node_label(dest, nm, sizeof(nm));
    snprintf(t, sizeof(t), "TRACE ROUTE %s", nm);
    s_trace_modal = ui_modal(t, &c);
    s_trace_lbl = ui_label(c, FONT_BODY, COL_TEXT, "");
    lv_label_set_long_mode(s_trace_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_trace_lbl, LV_PCT(100));
    lv_obj_t *b = ui_btn(c, "CLOSE", trace_close_cb, NULL);
    lv_obj_set_width(b, LV_PCT(100));
    trace_render();
}

static void trace_cb(lv_event_t *e)
{
    if (s_cur_dm) {
        start_trace(s_cur_key, s_cur_ch);
    }
}

/* ------------------------------------------------------------------ node dialog */
static lv_obj_t *s_node_modal;
static mesh_node_t s_sel_node;

static void node_nav_cb(lv_event_t *e)
{
    if (s_sel_node.has_pos) {
        ui_nav_set_target(s_sel_node.short_name, s_sel_node.lat, s_sel_node.lon, s_sel_node.num);
        ui_modal_close(s_node_modal);
        ui_goto_tab(TAB_NAV);
    } else {
        ui_toast("This node has not shared a position");
    }
}

static void node_map_cb(lv_event_t *e)
{
    if (s_sel_node.has_pos) {
        ui_modal_close(s_node_modal);
        ui_goto_tab(TAB_NAV);
        map_view_show_at(s_sel_node.lat, s_sel_node.lon);
    } else {
        ui_toast("This node has not shared a position");
    }
}

static void node_dm_cb(lv_event_t *e)
{
    ui_modal_close(s_node_modal);
    map_view_close_fullscreen();
    ui_goto_tab(TAB_MESH);
    open_conv(true, s_sel_node.num, 0);
}

static void node_trace_cb(lv_event_t *e)
{
    ui_modal_close(s_node_modal);
    start_trace(s_sel_node.num, 0);
}

static void fmt_age(char *b, size_t n, const mesh_node_t *nd)
{
    if (!nd->heard_ms) {
        snprintf(b, n, "never");
        return;
    }
    uint32_t s = (now_ms() - nd->heard_ms) / 1000;
    if (s < 60) {
        snprintf(b, n, "%lus ago", (unsigned long)s);
    } else if (s < 3600) {
        snprintf(b, n, "%lum ago", (unsigned long)(s / 60));
    } else if (s < 86400) {
        snprintf(b, n, "%luh ago", (unsigned long)(s / 3600));
    } else {
        snprintf(b, n, "%lud ago", (unsigned long)(s / 86400));
    }
}

static const char *signal_word(const mesh_node_t *nd)
{
    if (nd->snr == 0 && nd->rssi == 0) {
        return "no signal data";
    }
    if (nd->snr >= 5) {
        return "strong";
    }
    if (nd->snr >= -5) {
        return "good";
    }
    if (nd->snr >= -12) {
        return "weak";
    }
    return "very weak";
}

static void fmt_batt(char *b, size_t n, const mesh_node_t *nd)
{
    if (nd->battery == 0) {
        snprintf(b, n, "batt ?");
    } else if (nd->battery > 100) {
        snprintf(b, n, "powered");
    } else {
        snprintf(b, n, "batt %d%%", nd->battery);
    }
}

static void node_click_cb(lv_event_t *e)
{
    page_mesh_node_dialog((uint32_t)(uintptr_t)lv_event_get_user_data(e));
}

void page_mesh_node_dialog(uint32_t num)
{
    if (!mesh_get_node(num, &s_sel_node)) {
        return;
    }
    char buf[96];
    lv_obj_t *c;
    snprintf(buf, sizeof(buf), "NODE %s", s_sel_node.short_name);
    s_node_modal = ui_modal(buf, &c);
    lv_obj_t *l;
    ui_kv(c, "Name", &l);
    lv_label_set_text_fmt(l, "%s  (!%08lx)", s_sel_node.long_name[0] ? s_sel_node.long_name : "-", (unsigned long)s_sel_node.num);
    ui_kv(c, "Signal", &l);
    lv_label_set_text_fmt(l, "%s  SNR %.1f dB  RSSI %ld dBm", signal_word(&s_sel_node), s_sel_node.snr, (long)s_sel_node.rssi);
    ui_kv(c, "Hops", &l);
    if (s_sel_node.hops < 0) {
        lv_label_set_text(l, "unknown");
    } else {
        lv_label_set_text_fmt(l, "%d %s", s_sel_node.hops, s_sel_node.hops == 0 ? "(heard directly)" : "relay(s) away");
    }
    char bt[24], ag[24];
    fmt_batt(bt, sizeof(bt), &s_sel_node);
    fmt_age(ag, sizeof(ag), &s_sel_node);
    ui_kv(c, "Battery", &l);
    if (s_sel_node.battery && s_sel_node.voltage > 0) {
        lv_label_set_text_fmt(l, "%s  %.2f V   heard %s", bt, s_sel_node.voltage, ag);
    } else {
        lv_label_set_text_fmt(l, "%s   heard %s", bt, ag);
    }
    ui_kv(c, "Position", &l);
    double rl, ro;
    if (s_sel_node.has_pos) {
        if (map_view_ref_pos(&rl, &ro)) {
            char d[24];
            geo_fmt_distance(d, sizeof(d), geo_distance_m(rl, ro, s_sel_node.lat, s_sel_node.lon), g_settings.metric);
            snprintf(buf, sizeof(buf), "%.5f, %.5f  (%s %s)", s_sel_node.lat, s_sel_node.lon, d,
                     geo_cardinal(geo_bearing_deg(rl, ro, s_sel_node.lat, s_sel_node.lon)));
        } else {
            snprintf(buf, sizeof(buf), "%.5f, %.5f", s_sel_node.lat, s_sel_node.lon);
        }
        lv_label_set_text(l, buf);
    } else {
        lv_label_set_text(l, "not shared (turn on position sharing on that node)");
    }
    lv_obj_t *row = lv_obj_create(c);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(row, 8, 0);
    lv_obj_set_style_pad_row(row, 8, 0);
    lv_obj_set_style_pad_top(row, 8, 0);
    ui_btn(row, LV_SYMBOL_ENVELOPE " MESSAGE", node_dm_cb, NULL);
    ui_btn(row, LV_SYMBOL_GPS " NAVIGATE", node_nav_cb, NULL);
    ui_btn(row, LV_SYMBOL_IMAGE " MAP", node_map_cb, NULL);
    ui_btn(row, LV_SYMBOL_SHUFFLE " TRACE", node_trace_cb, NULL);
}

static void show_all_cb(lv_event_t *e)
{
    ui_goto_tab(TAB_NAV);
    map_view_show_nodes();
}

/* ------------------------------------------------------------------ build */
static lv_obj_t *small_btn(lv_obj_t *parent, const char *t, lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = ui_btn(parent, t, cb, ud);
    lv_obj_set_style_min_height(b, 40, 0);
    lv_obj_set_style_pad_ver(b, 6, 0);
    lv_obj_set_style_pad_hor(b, 10, 0);
    lv_obj_set_style_text_font(b, FONT_SMALL, 0);
    return b;
}

static lv_obj_t *seg_btn(lv_obj_t *parent, const char *t, lv_event_cb_t cb)
{
    lv_obj_t *b = small_btn(parent, t, cb, NULL);
    lv_obj_set_flex_grow(b, 1);
    lv_obj_set_style_bg_color(b, COL_PANEL2, 0);
    lv_obj_set_style_text_color(b, COL_YELLOW, 0);
    lv_obj_set_style_bg_color(b, COL_YELLOW, LV_STATE_CHECKED);
    lv_obj_set_style_text_color(b, COL_BLACK, LV_STATE_CHECKED);
    return b;
}

static lv_obj_t *hrow(lv_obj_t *parent, int gap)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, gap, 0);
    return r;
}

void page_mesh_create(lv_obj_t *tab)
{
    s_msgs = heap_caps_calloc(MESH_MAX_MSGS, sizeof(mesh_msg_t), MALLOC_CAP_SPIRAM);
    lv_obj_remove_flag(tab, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(tab, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(tab, 8, 0);

    /* left column: CHATS/NODES switch, chat list, radio state, share + SOS */
    lv_obj_t *lc;
    lv_obj_t *lp = ui_panel(tab, NULL, &lc);
    lv_obj_set_size(lp, 214, LV_PCT(100));
    lv_obj_set_style_pad_row(lc, 6, 0);
    lv_obj_t *seg = hrow(lc, 4);
    b_tab_chat = seg_btn(seg, "CHATS", tab_chat_cb);
    b_tab_nodes = seg_btn(seg, "NODES", tab_nodes_cb);
    conv_list = lv_list_create(lc);
    ui_style_list(conv_list);
    lv_obj_set_width(conv_list, LV_PCT(100));
    lv_obj_set_flex_grow(conv_list, 1);
    l_link = ui_label(lc, FONT_TINY, COL_DIM, "");
    lv_label_set_long_mode(l_link, LV_LABEL_LONG_DOT);
    lv_obj_set_width(l_link, LV_PCT(100));
    lv_obj_t *br = hrow(lc, 4);
    lv_obj_t *sb = small_btn(br, LV_SYMBOL_GPS " POS", share_cb, NULL);
    lv_obj_set_flex_grow(sb, 1);
    s_sos_btn = ui_btn_red(br, LV_SYMBOL_WARNING " SOS", sos_cb, NULL);
    lv_obj_set_style_min_height(s_sos_btn, 40, 0);
    lv_obj_set_style_pad_ver(s_sos_btn, 6, 0);
    lv_obj_set_style_pad_hor(s_sos_btn, 8, 0);
    lv_obj_set_style_text_font(s_sos_btn, FONT_SMALL, 0);
    lv_obj_set_flex_grow(s_sos_btn, 1);

    /* right: chat view */
    lv_obj_t *rp = ui_panel(tab, NULL, &v_chat);
    lv_obj_set_flex_grow(rp, 1);
    lv_obj_set_height(rp, LV_PCT(100));
    lv_obj_set_style_pad_row(v_chat, 6, 0);
    lv_obj_t *hdr = hrow(v_chat, 4);
    l_title = ui_label(hdr, FONT_BODY, COL_YELLOW, "# 0");
    lv_label_set_long_mode(l_title, LV_LABEL_LONG_DOT);
    lv_obj_set_flex_grow(l_title, 1);
    b_trace = small_btn(hdr, LV_SYMBOL_SHUFFLE " TRACE", trace_cb, NULL);
    for (int i = 0; i < 4; i++) {
        small_btn(hdr, QUICK_BTN[i], quick_cb, (void *)(intptr_t)i);
    }

    msg_box = lv_obj_create(v_chat);
    lv_obj_set_width(msg_box, LV_PCT(100));
    lv_obj_set_flex_grow(msg_box, 1);
    lv_obj_set_flex_flow(msg_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(msg_box, 4, 0);
    lv_obj_set_style_pad_row(msg_box, 6, 0);
    lv_obj_set_style_bg_color(msg_box, COL_BLACK, 0);
    lv_obj_set_style_bg_opa(msg_box, LV_OPA_60, 0);
    lv_obj_set_style_border_width(msg_box, 0, 0);
    lv_obj_set_style_radius(msg_box, 0, 0);
    lv_obj_set_scroll_dir(msg_box, LV_DIR_VER);

    lv_obj_t *in = hrow(v_chat, 6);
    ta_msg = lv_textarea_create(in);
    lv_textarea_set_one_line(ta_msg, true);
    lv_textarea_set_max_length(ta_msg, MESH_TEXT_MAX);
    lv_textarea_set_placeholder_text(ta_msg, "Message...");
    lv_obj_set_style_text_font(ta_msg, FONT_BODY, 0);
    lv_obj_set_flex_grow(ta_msg, 1);
    lv_obj_add_event_cb(ta_msg, ta_ready_cb, LV_EVENT_READY, NULL);
    ui_keyboard_attach(ta_msg);
    small_btn(in, LV_SYMBOL_UPLOAD " SEND", send_cb, NULL);

    /* right: node view (same slot, shown instead of the chat) */
    lv_obj_t *np = ui_panel(tab, NULL, &v_nodes);
    lv_obj_set_flex_grow(np, 1);
    lv_obj_set_height(np, LV_PCT(100));
    lv_obj_set_style_pad_row(v_nodes, 6, 0);
    lv_obj_t *nh = hrow(v_nodes, 6);
    l_nodesum = ui_label(nh, FONT_SMALL, COL_TEXT, "");
    lv_obj_set_flex_grow(l_nodesum, 1);
    small_btn(nh, LV_SYMBOL_IMAGE " SHOW ALL ON MAP", show_all_cb, NULL);
    node_list = lv_obj_create(v_nodes);
    lv_obj_remove_style_all(node_list);
    lv_obj_set_width(node_list, LV_PCT(100));
    lv_obj_set_flex_grow(node_list, 1);
    lv_obj_set_flex_flow(node_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(node_list, 4, 0);
    lv_obj_set_scroll_dir(node_list, LV_DIR_VER);
    lv_obj_add_flag(node_list, LV_OBJ_FLAG_SCROLLABLE);

    show_view(true);
}

/* ------------------------------------------------------------------ rebuild */
static void rebuild_convs(void)
{
    lv_obj_clean(conv_list);
    bool chat = chat_visible();
    char b[48];
    for (int i = 0; i < s_conv_n; i++) {
        conv_t *c = &s_conv[i];
        conv_name(c, b, sizeof(b));
        lv_obj_t *btn = lv_list_add_button(conv_list, NULL, b);
        ui_style_list_btn(btn);
        lv_obj_set_style_pad_ver(btn, 8, 0);
        bool sel = chat && c->dm == s_cur_dm && c->key == s_cur_key;
        if (sel) {
            lv_obj_set_style_bg_color(btn, COL_YELLOW, 0);
            lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
            lv_obj_set_style_text_color(btn, COL_BLACK, 0);
        }
        if (c->unread) {
            lv_obj_t *bd = lv_label_create(btn);
            lv_label_set_text_fmt(bd, "%d", c->unread);
            lv_obj_set_style_text_font(bd, FONT_TINY, 0);
            lv_obj_set_style_text_color(bd, COL_TEXT, 0);
            lv_obj_set_style_bg_color(bd, COL_RED, 0);
            lv_obj_set_style_bg_opa(bd, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(bd, 10, 0);
            lv_obj_set_style_pad_hor(bd, 7, 0);
            lv_obj_set_style_pad_ver(bd, 2, 0);
        }
        lv_obj_add_event_cb(btn, conv_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
    conv_t cur = {s_cur_dm, s_cur_key, s_cur_ch, 0, 0};
    conv_name(&cur, b, sizeof(b));
    if (s_cur_dm) {
        char t[64];
        snprintf(t, sizeof(t), "%s  (private)", b);
        lv_label_set_text(l_title, t);
        lv_obj_remove_flag(b_trace, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_label_set_text(l_title, b);
        lv_obj_add_flag(b_trace, LV_OBJ_FLAG_HIDDEN);
    }
}

static void tick_text(const mesh_msg_t *m, char *b, size_t n, lv_color_t *col)
{
    *col = COL_YELLOW;
    switch (m->status) {
    case MSG_ST_SENDING:
        snprintf(b, n, "  sending...");
        *col = COL_DIM;
        break;
    case MSG_ST_RELAYED:
        snprintf(b, n, "%s", m->to == MESH_BROADCAST ? "  " LV_SYMBOL_OK " sent" : "  " LV_SYMBOL_OK " relayed");
        break;
    case MSG_ST_DELIVERED:
        snprintf(b, n, "  " LV_SYMBOL_OK LV_SYMBOL_OK " delivered");
        *col = COL_GREEN;
        break;
    case MSG_ST_FAILED:
        snprintf(b, n, "  " LV_SYMBOL_CLOSE " not delivered");
        *col = COL_RED;
        break;
    default:
        b[0] = 0;
        break;
    }
}

static void rebuild_messages(void)
{
    lv_obj_clean(msg_box);
    /* newest 50 of this conversation */
    int idx[50], k = 0;
    for (int i = s_msg_n - 1; i >= 0 && k < 50; i--) {
        if (msg_in(&s_msgs[i], s_cur_dm, s_cur_key)) {
            idx[k++] = i;
        }
    }
    if (k == 0) {
        lv_obj_t *e = ui_label(msg_box, FONT_SMALL, COL_DIM, s_cur_dm ? "No messages with this node yet. Type below to send a private message."
                               : "No messages on this channel yet. Messages sent here go to everyone on the channel.");
        lv_label_set_long_mode(e, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(e, LV_PCT(100));
    }
    char from[16], hdr[96], tk[32];
    for (int j = k - 1; j >= 0; j--) {
        mesh_msg_t *m = &s_msgs[idx[j]];
        lv_obj_t *b = lv_obj_create(msg_box);
        lv_obj_set_size(b, 400, LV_SIZE_CONTENT);
        lv_obj_set_style_pad_all(b, 6, 0);
        lv_obj_set_style_radius(b, 2, 0);
        lv_obj_set_style_bg_color(b, m->outgoing ? COL_PANEL2 : COL_PANEL, 0);
        lv_obj_set_style_border_side(b, m->outgoing ? LV_BORDER_SIDE_RIGHT : LV_BORDER_SIDE_LEFT, 0);
        lv_obj_set_style_border_width(b, 3, 0);
        lv_obj_set_style_border_color(b, m->outgoing ? COL_YELLOW : COL_RED, 0);
        lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(b, 2, 0);
        lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
        if (m->outgoing) {
            lv_obj_set_style_margin_left(b, 100, 0);   /* push own messages right */
        }
        char tbuf[16] = "";
        if (m->time > 1700000000) {
            time_t t = m->time + g_settings.tz_min * 60;
            struct tm tm;
            gmtime_r(&t, &tm);
            time_t nowt = time(NULL) + g_settings.tz_min * 60;
            struct tm tn;
            gmtime_r(&nowt, &tn);
            if (tn.tm_yday == tm.tm_yday && tn.tm_year == tm.tm_year) {
                snprintf(tbuf, sizeof(tbuf), "%02d:%02d", tm.tm_hour, tm.tm_min);
            } else {
                snprintf(tbuf, sizeof(tbuf), "%02d/%02d %02d:%02d", tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
            }
        }
        lv_color_t tc = COL_YELLOW;
        tk[0] = 0;
        if (m->outgoing) {
            tick_text(m, tk, sizeof(tk), &tc);
            snprintf(hdr, sizeof(hdr), "ME  %s", tbuf);
        } else {
            mesh_node_label(m->from, from, sizeof(from));
            if (m->snr != 0) {
                snprintf(hdr, sizeof(hdr), "%s  %s  %.1fdB", from, tbuf, m->snr);
            } else {
                snprintf(hdr, sizeof(hdr), "%s  %s", from, tbuf);
            }
        }
        lv_obj_t *hr = lv_obj_create(b);
        lv_obj_remove_style_all(hr);
        lv_obj_set_size(hr, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(hr, LV_FLEX_FLOW_ROW);
        ui_label(hr, FONT_SMALL, m->outgoing ? COL_YELLOW : COL_RED, hdr);
        if (tk[0]) {
            ui_label(hr, FONT_SMALL, tc, tk);
        }
        double pla, plo;
        bool has_pos = parse_pos(m->text, &pla, &plo);
        if (has_pos) {
            lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(b, msg_click_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)m->seq);
        }
        if (!strncmp(m->text, "SOS!", 4)) {
            lv_obj_set_style_bg_color(b, lv_color_hex(0x5A0000), 0);
        }
        lv_obj_t *t = ui_label(b, FONT_BODY, COL_TEXT, m->text);
        lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(t, LV_PCT(100));
        if (has_pos && !m->outgoing) {
            ui_label(b, FONT_TINY, COL_YELLOW, LV_SYMBOL_GPS " tap to navigate there");
        }
    }
    lv_obj_update_layout(msg_box);
    lv_obj_scroll_to_y(msg_box, LV_COORD_MAX, LV_ANIM_OFF);
}

static void rebuild_nodes(void)
{
    int n = mesh_get_nodes(s_nodes, MESH_MAX_NODES);
    lv_obj_clean(node_list);
    int withpos = 0;
    double rl, ro;
    bool ref = map_view_ref_pos(&rl, &ro);
    for (int i = 0; i < n; i++) {
        mesh_node_t *nd = &s_nodes[i];
        withpos += nd->has_pos;
        lv_obj_t *r = lv_obj_create(node_list);
        lv_obj_remove_style_all(r);
        lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(r, COL_PANEL2, 0);
        lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(r, COL_YELLOW_DK, LV_STATE_PRESSED);
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_LEFT, 0);
        lv_obj_set_style_border_width(r, 4, 0);
        bool fresh = nd->heard_ms && now_ms() - nd->heard_ms < 30 * 60000;
        lv_obj_set_style_border_color(r, fresh ? COL_GREEN : COL_DIM, 0);
        lv_obj_set_style_pad_all(r, 6, 0);
        lv_obj_set_flex_flow(r, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(r, 2, 0);
        lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(r, node_click_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)nd->num);
        lv_obj_add_event_cb(r, ui_sfx_tap_cb, LV_EVENT_PRESSED, NULL);

        char l1[80], l2[200], ag[20], bt[16], ds[40] = "no position";
        snprintf(l1, sizeof(l1), "%s   %s", nd->short_name, nd->long_name);
        lv_obj_t *t1 = ui_label(r, FONT_BODY, COL_YELLOW, l1);
        lv_label_set_long_mode(t1, LV_LABEL_LONG_DOT);
        lv_obj_set_width(t1, LV_PCT(100));
        fmt_age(ag, sizeof(ag), nd);
        fmt_batt(bt, sizeof(bt), nd);
        if (nd->has_pos && ref) {
            char d[20];
            geo_fmt_distance(d, sizeof(d), geo_distance_m(rl, ro, nd->lat, nd->lon), g_settings.metric);
            snprintf(ds, sizeof(ds), LV_SYMBOL_GPS " %s %s", d, geo_cardinal(geo_bearing_deg(rl, ro, nd->lat, nd->lon)));
        } else if (nd->has_pos) {
            snprintf(ds, sizeof(ds), LV_SYMBOL_GPS " on map");
        }
        char hp[16];
        if (nd->hops < 0) {
            snprintf(hp, sizeof(hp), "hops ?");
        } else if (nd->hops == 0) {
            snprintf(hp, sizeof(hp), "direct");
        } else {
            snprintf(hp, sizeof(hp), "%d hop%s", nd->hops, nd->hops == 1 ? "" : "s");
        }
        if (nd->snr != 0 || nd->rssi != 0) {
            snprintf(l2, sizeof(l2), "%s %.1fdB %lddBm  |  %s  |  %s  |  %s  |  %s", signal_word(nd), nd->snr, (long)nd->rssi, bt, hp, ds, ag);
        } else {
            snprintf(l2, sizeof(l2), "%s  |  %s  |  %s  |  %s", bt, hp, ds, ag);
        }
        lv_obj_t *t2 = ui_label(r, FONT_TINY, nd->has_pos ? COL_TEXT : COL_DIM, l2);
        lv_label_set_long_mode(t2, LV_LABEL_LONG_DOT);
        lv_obj_set_width(t2, LV_PCT(100));
    }
    if (n == 0) {
        ui_label(node_list, FONT_SMALL, COL_DIM, "No nodes heard yet.");
    }
    lv_label_set_text_fmt(l_nodesum, "%d nodes, %d with position", n, withpos);
}

void page_mesh_update(void)
{
    mesh_status_t st;
    mesh_get_status(&st);
    bool active = ui_active_tab() == TAB_MESH;

    /* channel names from the radio */
    char sig[128];
    int sl = 0;
    for (int i = 0; i < 8; i++) {
        sl += snprintf(sig + sl, sizeof(sig) - sl, "%s|", st.channel_names[i]);
    }
    bool chan_changed = strcmp(sig, s_chan_sig) != 0;
    if (chan_changed) {
        strcpy(s_chan_sig, sig);
        memcpy(s_chan_names, st.channel_names, sizeof(s_chan_names));
    }

    static bool was_active;
    bool opened = active && !was_active;
    if (st.msg_rev != s_msg_rev || chan_changed || opened) {
        bool msgs_changed = st.msg_rev != s_msg_rev;
        s_msg_rev = st.msg_rev;
        s_msg_n = s_msgs ? mesh_get_messages(s_msgs, MESH_MAX_MSGS) : 0;
        build_convs();
        if (msgs_changed) {
            check_sos();
        }
        rebuild_convs();
        rebuild_messages();
    }
    was_active = active;

    if (st.trace_rev != s_trace_rev) {
        s_trace_rev = st.trace_rev;
        trace_render();
    } else if (s_trace_modal) {
        static uint32_t last;
        if (now_ms() - last > 2000) {       /* shows the timeout */
            last = now_ms();
            trace_render();
        }
    }

    /* automatic position beacons */
    static gps_data_t g;
    gps_get(&g);
    uint32_t t = now_ms();
    if (g_settings.pos_share_min && g.fix && st.link_up &&
            t - s_last_share_ms > g_settings.pos_share_min * 60000u) {
        s_last_share_ms = t;
        mesh_send_position(g.lat, g.lon, (int32_t)g.alt_m, g_settings.mesh_channel);
    }

    if (!active) {
        return;
    }
    if (!chat_visible() && (st.node_rev != s_node_rev || t - s_last_nodes_ms > 15000)) {
        s_node_rev = st.node_rev;
        s_last_nodes_ms = t;
        rebuild_nodes();
    }
    if (st.link_up) {
        lv_label_set_text_fmt(l_link, "Radio %s  %d nodes", st.my_short[0] ? st.my_short : "linked",
                              st.node_count > 0 ? st.node_count - 1 : 0);
        lv_obj_set_style_text_color(l_link, COL_GREEN, 0);
    } else {
        lv_label_set_text(l_link, "Radio offline");
        lv_obj_set_style_text_color(l_link, COL_RED, 0);
    }
}
