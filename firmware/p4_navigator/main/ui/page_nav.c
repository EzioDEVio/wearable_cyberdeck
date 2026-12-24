/* GPS NAV: compass / breadcrumb radar / sky plot, waypoints, go-to target */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "esp_heap_caps.h"
#include "ui.h"
#include "map_view.h"
#include "gps.h"
#include "geo.h"
#include "mesh.h"
#include "settings.h"
#include "tracklog.h"

enum { MODE_COMPASS, MODE_TRACK, MODE_SKY, MODE_MAP };
static int s_mode = MODE_COMPASS;
static lv_obj_t *scope, *mode_btn[4], *s_left, *s_right, *s_maphost;
static lv_obj_t *l_tname, *l_tdist, *l_tbear, *l_teta;
static lv_obj_t *l_spd, *l_crs, *l_alt, *l_dop, *dd_wp, *l_pos, *l_mgrs;
static gps_data_t s_g;
static float s_heading;
static gps_point_t *s_track;
static int s_track_n;
static mesh_node_t s_nodes[MESH_MAX_NODES];
static int s_node_n;
static int s_wp_built = -1;

#define D2R (M_PI / 180.0)

/* ------------------------------------------------------------------ drawing helpers */
static void dline(lv_layer_t *L, float x1, float y1, float x2, float y2, lv_color_t c, int w)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = c;
    d.width = w;
    d.round_start = d.round_end = 1;
    d.p1.x = x1;
    d.p1.y = y1;
    d.p2.x = x2;
    d.p2.y = y2;
    lv_draw_line(L, &d);
}

static void dcircle(lv_layer_t *L, int cx, int cy, int r, lv_color_t c, int w)
{
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.color = c;
    d.width = w;
    d.center.x = cx;
    d.center.y = cy;
    d.radius = r;
    d.start_angle = 0;
    d.end_angle = 360;
    lv_draw_arc(L, &d);
}

static void ddot(lv_layer_t *L, int cx, int cy, int r, lv_color_t c)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = c;
    d.radius = LV_RADIUS_CIRCLE;
    lv_area_t a = {cx - r, cy - r, cx + r, cy + r};
    lv_draw_rect(L, &d, &a);
}

static void dtext(lv_layer_t *L, int x, int y, const char *txt, const lv_font_t *f, lv_color_t c, bool center)
{
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.text = txt;
    d.text_local = 1;
    d.font = f;
    d.color = c;
    if (center) {
        d.align = LV_TEXT_ALIGN_CENTER;
    }
    lv_area_t a = {center ? x - 80 : x, y - lv_font_get_line_height(f) / 2, center ? x + 80 : x + 200, y + lv_font_get_line_height(f)};
    lv_draw_label(L, &d, &a);
}

static void polar(int cx, int cy, float r, float deg, float *x, float *y)
{
    *x = cx + r * sinf(deg * D2R);
    *y = cy - r * cosf(deg * D2R);
}

static void draw_arrow(lv_layer_t *L, int cx, int cy, float r, float deg, lv_color_t c)
{
    float tx, ty, bx, by, lx, ly, rx, ry;
    polar(cx, cy, r, deg, &tx, &ty);
    polar(cx, cy, r * 0.55f, deg + 180, &bx, &by);
    polar(tx, ty, r * 0.28f, deg + 155, &lx, &ly);
    polar(tx, ty, r * 0.28f, deg - 155, &rx, &ry);
    dline(L, bx, by, tx, ty, c, 8);
    dline(L, tx, ty, lx, ly, c, 8);
    dline(L, tx, ty, rx, ry, c, 8);
}

/* ------------------------------------------------------------------ modes */
static void draw_compass(lv_layer_t *L, int cx, int cy, int R)
{
    char b[24];
    dcircle(L, cx, cy, R, COL_YELLOW, 3);
    dcircle(L, cx, cy, R - 46, COL_YELLOW_DK, 1);
    for (int d = 0; d < 360; d += 10) {
        float a = d - s_heading, x1, y1, x2, y2;
        int len = d % 30 ? 8 : 16;
        polar(cx, cy, R - 2, a, &x1, &y1);
        polar(cx, cy, R - 2 - len, a, &x2, &y2);
        dline(L, x1, y1, x2, y2, d % 90 ? COL_DIM : COL_YELLOW, d % 30 ? 1 : 2);
    }
    static const char *card[] = {"N", "E", "S", "W"};
    for (int i = 0; i < 4; i++) {
        float x, y;
        polar(cx, cy, R - 32, i * 90 - s_heading, &x, &y);
        dtext(L, (int)x, (int)y, card[i], FONT_STENCIL_S, i == 0 ? COL_RED : COL_TEXT, true);
    }
    /* fixed heading index at top */
    dline(L, cx, cy - R - 12, cx - 10, cy - R + 4, COL_RED, 3);
    dline(L, cx, cy - R - 12, cx + 10, cy - R + 4, COL_RED, 3);

    if (g_nav_target.active && s_g.fix) {
        double brg = geo_bearing_deg(s_g.lat, s_g.lon, g_nav_target.lat, g_nav_target.lon);
        draw_arrow(L, cx, cy, R - 60, (float)(brg - s_heading), COL_RED);
        double dist = geo_distance_m(s_g.lat, s_g.lon, g_nav_target.lat, g_nav_target.lon);
        geo_fmt_distance(b, sizeof(b), dist, g_settings.metric);
        dtext(L, cx, cy + R / 3, b, FONT_MED, COL_TEXT, true);
    } else {
        dline(L, cx, cy - (R - 70), cx, cy + (R - 70), COL_YELLOW_DK, 2);
    }
    snprintf(b, sizeof(b), "%03.0f\xC2\xB0", s_heading);
    dtext(L, cx, cy, b, FONT_STENCIL_M, COL_YELLOW, true);
    if (s_g.fix) {
        geo_fmt_speed(b, sizeof(b), s_g.speed_kmh, g_settings.metric);
        dtext(L, cx, cy + 38, b, FONT_BODY, COL_TEXT, true);
    }
}

static void proj(double lat, double lon, double scale, int cx, int cy, float *x, float *y)
{
    double mx = (lon - s_g.lon) * cos(s_g.lat * D2R) * 111320.0;
    double my = (lat - s_g.lat) * 110540.0;
    *x = cx + (float)(mx * scale);
    *y = cy - (float)(my * scale);
}

static void draw_track(lv_layer_t *L, int cx, int cy, int R, const lv_area_t *clip)
{
    char b[32];
    if (!s_g.fix) {
        dtext(L, cx, cy, "WAITING FOR FIX", FONT_STENCIL_S, COL_RED, true);
        return;
    }
    /* auto range: farthest item within 50 km */
    double maxd = 50;
    for (int i = 0; i < s_track_n; i++) {
        maxd = fmax(maxd, geo_distance_m(s_g.lat, s_g.lon, s_track[i].lat, s_track[i].lon));
    }
    for (int i = 0; i < g_waypoints.count; i++) {
        double d = geo_distance_m(s_g.lat, s_g.lon, g_waypoints.wp[i].lat, g_waypoints.wp[i].lon);
        if (d < 50000) {
            maxd = fmax(maxd, d);
        }
    }
    for (int i = 0; i < s_node_n; i++) {
        if (s_nodes[i].has_pos) {
            double d = geo_distance_m(s_g.lat, s_g.lon, s_nodes[i].lat, s_nodes[i].lon);
            if (d < 50000) {
                maxd = fmax(maxd, d);
            }
        }
    }
    static const double nice[] = {50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000, 50000};
    double range = nice[9];
    for (int i = 0; i < 10; i++) {
        if (maxd * 1.1 <= nice[i]) {
            range = nice[i];
            break;
        }
    }
    double scale = R / range;
    for (int k = 1; k <= 2; k++) {
        dcircle(L, cx, cy, R * k / 2, COL_YELLOW_DK, 1);
    }
    dline(L, cx - R, cy, cx + R, cy, COL_TRACE, 1);
    dline(L, cx, cy - R, cx, cy + R, COL_TRACE, 1);
    geo_fmt_distance(b, sizeof(b), range, g_settings.metric);
    dtext(L, cx + 6, cy - R + 10, b, FONT_SMALL, COL_DIM, false);
    dtext(L, cx, cy - R - 2, "N", FONT_STENCIL_S, COL_RED, true);

    float px = 0, py = 0;
    for (int i = 0; i < s_track_n; i++) {
        float x, y;
        proj(s_track[i].lat, s_track[i].lon, scale, cx, cy, &x, &y);
        if (i) {
            dline(L, px, py, x, y, COL_GREEN, 2);
        }
        px = x;
        py = y;
    }
    for (int i = 0; i < g_waypoints.count; i++) {
        float x, y;
        proj(g_waypoints.wp[i].lat, g_waypoints.wp[i].lon, scale, cx, cy, &x, &y);
        if (fabsf(x - cx) < R && fabsf(y - cy) < R) {
            ddot(L, (int)x, (int)y, 5, COL_YELLOW);
            dtext(L, (int)x + 8, (int)y, g_waypoints.wp[i].name, FONT_SMALL, COL_YELLOW, false);
        }
    }
    for (int i = 0; i < s_node_n; i++) {
        if (!s_nodes[i].has_pos) {
            continue;
        }
        float x, y;
        proj(s_nodes[i].lat, s_nodes[i].lon, scale, cx, cy, &x, &y);
        if (fabsf(x - cx) < R && fabsf(y - cy) < R) {
            ddot(L, (int)x, (int)y, 5, COL_RED);
            dtext(L, (int)x + 8, (int)y, s_nodes[i].short_name, FONT_SMALL, COL_RED, false);
        }
    }
    if (g_nav_target.active) {
        float x, y;
        proj(g_nav_target.lat, g_nav_target.lon, scale, cx, cy, &x, &y);
        if (fabsf(x - cx) < R && fabsf(y - cy) < R) {
            dcircle(L, (int)x, (int)y, 10, COL_RED, 2);
            dline(L, cx, cy, x, y, COL_RED, 1);
        }
    }
    /* own position + heading */
    ddot(L, cx, cy, 7, COL_TEXT);
    float hx, hy;
    polar(cx, cy, 22, s_heading, &hx, &hy);
    dline(L, cx, cy, hx, hy, COL_TEXT, 3);
}

static void draw_sky(lv_layer_t *L, int cx, int cy, int R)
{
    char b[16];
    dcircle(L, cx, cy, R, COL_YELLOW, 2);
    dcircle(L, cx, cy, R * 2 / 3, COL_YELLOW_DK, 1);
    dcircle(L, cx, cy, R / 3, COL_YELLOW_DK, 1);
    dline(L, cx - R, cy, cx + R, cy, COL_TRACE, 1);
    dline(L, cx, cy - R, cx, cy + R, COL_TRACE, 1);
    dtext(L, cx, cy - R - 2, "N", FONT_STENCIL_S, COL_RED, true);
    dtext(L, cx + R + 10, cy, "E", FONT_SMALL, COL_DIM, true);
    dtext(L, cx - R - 10, cy, "W", FONT_SMALL, COL_DIM, true);
    dtext(L, cx, cy + R + 10, "S", FONT_SMALL, COL_DIM, true);
    for (int i = 0; i < s_g.sv_count; i++) {
        gps_sv_t *s = &s_g.sv[i];
        if (s->elev > 90) {
            continue;
        }
        float x, y;
        polar(cx, cy, R * (90 - s->elev) / 90.0f, s->az, &x, &y);
        lv_color_t c = s->used ? COL_GREEN : (s->snr ? COL_YELLOW : COL_DIM);
        ddot(L, (int)x, (int)y, s->used ? 8 : 6, c);
        snprintf(b, sizeof(b), "%c%d", s->sys == 'B' ? 'C' : s->sys == 'P' ? 'G' : s->sys, s->prn);
        dtext(L, (int)x + 10, (int)y, b, FONT_SMALL, c, false);
    }
    snprintf(b, sizeof(b), "%d/%d used", s_g.sats_used, s_g.sv_count);
    dtext(L, cx - R, cy + R - 4, b, FONT_SMALL, COL_TEXT, false);
}

static void scope_draw_cb(lv_event_t *e)
{
    lv_layer_t *L = lv_event_get_layer(e);
    lv_obj_t *o = lv_event_get_target_obj(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int cx = (a.x1 + a.x2) / 2, cy = (a.y1 + a.y2) / 2;
    int R = LV_MIN(lv_area_get_width(&a), lv_area_get_height(&a)) / 2 - 22;
    switch (s_mode) {
    case MODE_COMPASS: draw_compass(L, cx, cy, R); break;
    case MODE_TRACK:   draw_track(L, cx, cy, R, &a); break;
    case MODE_SKY:     draw_sky(L, cx, cy, R); break;
    }
}

/* ------------------------------------------------------------------ controls */
static void mode_cb(lv_event_t *e)
{
    int m = (int)(intptr_t)lv_event_get_user_data(e);
    if (m == MODE_MAP) {
        map_view_open_fullscreen();      /* full-screen map, its EXIT button comes back here */
        return;
    }
    s_mode = m;
    for (int i = 0; i < 3; i++) {
        if (i == s_mode) {
            lv_obj_add_state(mode_btn[i], LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(mode_btn[i], LV_STATE_CHECKED);
        }
    }
    lv_obj_invalidate(scope);
}

static void rebuild_wp_dd(void)
{
    static char opts[MAX_WAYPOINTS * 18 + 16];
    int l = 0;
    opts[0] = 0;
    for (int i = 0; i < g_waypoints.count; i++) {
        l += snprintf(opts + l, sizeof(opts) - l, "%s%s", i ? "\n" : "", g_waypoints.wp[i].name);
    }
    lv_dropdown_set_options(dd_wp, g_waypoints.count ? opts : "(no waypoints)");
    s_wp_built = g_waypoints.count;
}

static lv_obj_t *s_mark_modal, *s_mark_ta;
static void mark_save_cb(lv_event_t *e)
{
    const char *n = lv_textarea_get_text(s_mark_ta);
    if (waypoint_add(n && *n ? n : "WP", s_g.lat, s_g.lon)) {
        ui_toast("Waypoint saved");
    } else {
        ui_toast("Waypoint list full");
    }
    rebuild_wp_dd();
    ui_modal_close(s_mark_modal);
}

static void mark_cb(lv_event_t *e)
{
    if (!s_g.fix) {
        ui_toast("No GPS fix");
        return;
    }
    lv_obj_t *c;
    s_mark_modal = ui_modal("MARK WAYPOINT", &c);
    char name[16];
    snprintf(name, sizeof(name), "WP%02d", g_waypoints.count + 1);
    s_mark_ta = lv_textarea_create(c);
    lv_textarea_set_one_line(s_mark_ta, true);
    lv_textarea_set_max_length(s_mark_ta, 15);
    lv_textarea_set_text(s_mark_ta, name);
    lv_obj_set_width(s_mark_ta, LV_PCT(100));
    ui_keyboard_attach(s_mark_ta);
    lv_obj_add_event_cb(s_mark_ta, mark_save_cb, LV_EVENT_READY, NULL);
    char b[64];
    snprintf(b, sizeof(b), "%.6f, %.6f", s_g.lat, s_g.lon);
    ui_label(c, FONT_BODY, COL_DIM, b);
    ui_btn(c, LV_SYMBOL_SAVE " Save", mark_save_cb, NULL);
}

static void go_cb(lv_event_t *e)
{
    int i = lv_dropdown_get_selected(dd_wp);
    if (i < g_waypoints.count) {
        ui_nav_set_target(g_waypoints.wp[i].name, g_waypoints.wp[i].lat, g_waypoints.wp[i].lon, 0);
    }
}

static void del_cb(lv_event_t *e)
{
    int i = lv_dropdown_get_selected(dd_wp);
    if (i < g_waypoints.count) {
        waypoint_delete(i);
        rebuild_wp_dd();
    }
}

static void clear_cb(lv_event_t *e)
{
    g_nav_target.active = false;
}

static void clear_track_cb(lv_event_t *e)
{
    gps_track_clear();
    tracklog_clear();
    ui_toast("Trail cleared (still kept in /tracks on the SD card)");
}

static void gpx_cb(lv_event_t *e)
{
    char path[64];
    int n = tracklog_export_gpx(path, sizeof(path));
    if (n < 0) {
        ui_toast("GPX export failed - SD card?");
    } else {
        ui_toast("Saved %s (%d trail points, %d waypoints)", path + 8, n, g_waypoints.count);
    }
}

static lv_obj_t *btn_row(lv_obj_t *parent)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(r, 6, 0);
    return r;
}

void page_nav_create(lv_obj_t *tab)
{
    s_track = heap_caps_malloc(sizeof(gps_point_t) * GPS_TRACK_LEN, MALLOC_CAP_SPIRAM);
    lv_obj_remove_flag(tab, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(tab, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(tab, 8, 0);

    lv_obj_t *left = lv_obj_create(tab);
    lv_obj_remove_style_all(left);
    lv_obj_set_size(left, 340, LV_PCT(100));
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(left, 6, 0);

    lv_obj_t *mr = btn_row(left);
    s_left = left;
    static const char *names[4] = {"COMPASS", "RADAR", "SKY", LV_SYMBOL_GPS " MAP"};
    lv_obj_set_style_pad_column(mr, 4, 0);
    for (int i = 0; i < 4; i++) {
        mode_btn[i] = ui_btn(mr, names[i], mode_cb, (void *)(intptr_t)i);
        lv_obj_set_flex_grow(mode_btn[i], 1);
        lv_obj_set_style_bg_color(mode_btn[i], COL_PANEL2, 0);
        lv_obj_set_style_text_color(mode_btn[i], COL_DIM, 0);
        lv_obj_set_style_bg_color(mode_btn[i], COL_YELLOW, LV_STATE_CHECKED);
        lv_obj_set_style_text_color(mode_btn[i], COL_BLACK, LV_STATE_CHECKED);
    }
    lv_obj_add_state(mode_btn[0], LV_STATE_CHECKED);

    scope = lv_obj_create(left);
    lv_obj_set_width(scope, LV_PCT(100));
    lv_obj_set_flex_grow(scope, 1);
    lv_obj_set_style_bg_color(scope, COL_BLACK, 0);
    lv_obj_set_style_bg_opa(scope, LV_OPA_70, 0);
    lv_obj_set_style_border_color(scope, COL_YELLOW_DK, 0);
    lv_obj_set_style_radius(scope, 4, 0);
    lv_obj_remove_flag(scope, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scope, scope_draw_cb, LV_EVENT_DRAW_MAIN_END, NULL);

    /* right: target + stats */
    s_maphost = lv_obj_create(left);
    lv_obj_remove_style_all(s_maphost);
    lv_obj_set_width(s_maphost, LV_PCT(100));
    lv_obj_set_flex_grow(s_maphost, 1);
    map_view_create(s_maphost);
    lv_obj_add_flag(s_maphost, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *col = lv_obj_create(tab);
    s_right = col;
    lv_obj_remove_style_all(col);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_PCT(100));
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 6, 0);
    lv_obj_add_flag(col, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(col, LV_DIR_VER);

    lv_obj_t *tc;
    lv_obj_t *tp = ui_panel(col, NULL, &tc);
    lv_obj_set_size(tp, LV_PCT(100), LV_SIZE_CONTENT);
    l_tname = ui_label(tc, FONT_STENCIL_S, COL_YELLOW, "NONE");
    l_tdist = ui_label(tc, FONT_STENCIL_M, COL_TEXT, "--");
    l_tbear = ui_label(tc, FONT_BODY, COL_TEXT, "");
    l_teta = ui_label(tc, FONT_SMALL, COL_DIM, "");

    lv_obj_t *wc;
    lv_obj_t *wp = ui_panel(col, NULL, &wc);
    lv_obj_set_size(wp, LV_PCT(100), LV_SIZE_CONTENT);
    dd_wp = lv_dropdown_create(wc);
    lv_obj_set_width(dd_wp, LV_PCT(100));
    ui_style_dropdown(dd_wp);
    lv_obj_t *r1 = btn_row(wc);
    ui_btn(r1, LV_SYMBOL_PLUS " MARK", mark_cb, NULL);
    ui_btn(r1, LV_SYMBOL_GPS " GO", go_cb, NULL);
    ui_btn_red(r1, LV_SYMBOL_TRASH, del_cb, NULL);
    ui_btn_red(r1, LV_SYMBOL_CLOSE, clear_cb, NULL);
    ui_btn_red(r1, LV_SYMBOL_REFRESH, clear_track_cb, NULL);
    lv_obj_set_flex_flow(r1, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_row(r1, 6, 0);
    ui_btn(r1, LV_SYMBOL_SAVE " GPX", gpx_cb, NULL);

    lv_obj_t *sc;
    lv_obj_t *sp = ui_panel(col, NULL, &sc);
    lv_obj_set_width(sp, LV_PCT(100));
    lv_obj_set_flex_grow(sp, 1);
    ui_kv(sc, "SPEED", &l_spd);
    ui_kv(sc, "COURSE", &l_crs);
    ui_kv(sc, "ALTITUDE", &l_alt);
    ui_kv(sc, "SATS / HDOP", &l_dop);
    ui_kv(sc, "LAT / LON", &l_pos);
    ui_kv(sc, "MGRS", &l_mgrs);
}

void page_nav_update(void)
{
    char b[48];
    gps_get(&s_g);
    if (s_g.fix && s_g.speed_kmh > 2.0f) {
        s_heading = s_g.course_deg;
    }
    s_track_n = s_track ? gps_track_get(s_track, GPS_TRACK_LEN) : 0;
    s_node_n = mesh_get_nodes(s_nodes, MESH_MAX_NODES);
    if (s_wp_built != g_waypoints.count) {
        rebuild_wp_dd();
    }

    /* follow a moving mesh node */
    if (g_nav_target.active && g_nav_target.mesh_node) {
        mesh_node_t n;
        if (mesh_get_node(g_nav_target.mesh_node, &n) && n.has_pos) {
            g_nav_target.lat = n.lat;
            g_nav_target.lon = n.lon;
        }
    }

    if (!g_nav_target.active) {
        lv_label_set_text(l_tname, "NO TARGET");
        lv_label_set_text(l_tdist, "--");
        lv_label_set_text(l_tbear, "Pick a waypoint or a mesh node");
        lv_label_set_text(l_teta, "");
    } else {
        lv_label_set_text_fmt(l_tname, "%s%s", g_nav_target.mesh_node ? LV_SYMBOL_ENVELOPE " " : "", g_nav_target.name);
        if (s_g.fix) {
            double d = geo_distance_m(s_g.lat, s_g.lon, g_nav_target.lat, g_nav_target.lon);
            double brg = geo_bearing_deg(s_g.lat, s_g.lon, g_nav_target.lat, g_nav_target.lon);
            geo_fmt_distance(b, sizeof(b), d, g_settings.metric);
            lv_label_set_text(l_tdist, b);
            lv_label_set_text_fmt(l_tbear, "Bearing %03.0f\xC2\xB0 %s", brg, geo_cardinal(brg));
            if (s_g.speed_kmh > 1.0f) {
                int mins = (int)(d / 1000.0 / s_g.speed_kmh * 60.0);
                lv_label_set_text_fmt(l_teta, "ETA %dh %02dm at current speed", mins / 60, mins % 60);
            } else {
                lv_label_set_text(l_teta, "ETA -- (not moving)");
            }
        } else {
            lv_label_set_text(l_tdist, "NO FIX");
            lv_label_set_text_fmt(l_tbear, "%.5f, %.5f", g_nav_target.lat, g_nav_target.lon);
            lv_label_set_text(l_teta, "");
        }
    }

    geo_fmt_speed(b, sizeof(b), s_g.speed_kmh, g_settings.metric);
    lv_label_set_text(l_spd, s_g.fix ? b : "--");
    lv_label_set_text_fmt(l_crs, "%03.0f\xC2\xB0 %s", s_g.course_deg, geo_cardinal(s_g.course_deg));
    if (g_settings.metric) {
        lv_label_set_text_fmt(l_alt, "%.0f m", s_g.alt_m);
    } else {
        lv_label_set_text_fmt(l_alt, "%.0f ft", s_g.alt_m * 3.28084f);
    }
    lv_label_set_text_fmt(l_dop, "%d / %.1f", s_g.sats_used, s_g.hdop);
    double pla, plo;
    if (map_view_ref_pos(&pla, &plo)) {
        char mg[32];
        geo_mgrs(mg, sizeof(mg), pla, plo);
        lv_label_set_text_fmt(l_pos, "%s%.5f, %.5f", s_g.fix ? "" : "last ", pla, plo);
        lv_label_set_text(l_mgrs, mg);
    } else {
        lv_label_set_text(l_pos, "--");
        lv_label_set_text(l_mgrs, "--");
    }
    if (map_view_is_fullscreen()) {
        map_view_update();         /* follows the GPS fix every 500 ms */
        return;
    }
    lv_obj_invalidate(scope);
}
