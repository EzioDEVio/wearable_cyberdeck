/*
 * Live offline map: slippy tiles from the SD card, GPS marker with heading, breadcrumb
 * trail, waypoints, mesh nodes and nav target. Drag to pan, +/- to zoom, FOLLOW to recentre.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "ui.h"
#include "esp_log.h"
#include "nvs.h"
#include "tracklog.h"
#include "places.h"
#include "sightings.h"
#include "esp_timer.h"
#include "app_config.h"
#include "map_view.h"
#include "maptiles.h"
#include "gps.h"
#include "mesh.h"
#include "geo.h"
#include "settings.h"
#include "sfx.h"
#include "net.h"

#define D2R (M_PI / 180.0)

static lv_obj_t *s_map, *l_coord, *l_zoom, *b_follow, *l_dl, *s_dl_modal, *l_tgt;
static int s_z = 4;
static bool s_first_fix = true;
static lv_obj_t *s_full, *s_home_parent;
static double s_cx, s_cy;            /* view centre in world pixels at zoom s_z */
static bool s_follow = true, s_have_center;
static gps_data_t s_g;
static gps_point_t *s_trk;
static int s_trk_n;
static mesh_node_t *s_nodes;          /* PSRAM, MESH_MAX_NODES */
static int s_node_n;
static uint32_t s_rev;
static lv_point_t s_drag_last;
static bool s_have_last;
static double s_last_lat, s_last_lon;
static int s_pack = -1;              /* selected area pack (-1 = first / all) */
static lv_obj_t *s_pack_modal;
static int s_dbg_ready, s_dbg_missing, s_dbg_total;

static void world_px(double lat, double lon, int z, double *x, double *y)
{
    double n = (double)(1 << z) * MAP_TILE;
    *x = (lon + 180.0) / 360.0 * n;
    double s = sin(lat * D2R);
    *y = (0.5 - log((1 + s) / (1 - s)) / (4 * M_PI)) * n;
}

static void to_latlon(double x, double y, int z, double *lat, double *lon)
{
    double n = (double)(1 << z) * MAP_TILE;
    *lon = x / n * 360.0 - 180.0;
    *lat = atan(sinh(M_PI * (1 - 2 * y / n))) / D2R;
}

static void dot(lv_layer_t *L, int x, int y, int r, lv_color_t c, int glow)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = c;
    d.radius = LV_RADIUS_CIRCLE;
    d.border_color = COL_BLACK;
    d.border_width = 2;
    if (glow) {
        d.shadow_color = c;
        d.shadow_width = glow;
        d.shadow_opa = LV_OPA_80;
    }
    lv_area_t a = {x - r, y - r, x + r, y + r};
    lv_draw_rect(L, &d, &a);
}

static void line(lv_layer_t *L, float x1, float y1, float x2, float y2, lv_color_t c, int w)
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

static void text(lv_layer_t *L, int x, int y, const char *t, lv_color_t c)
{
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.text = t;
    d.text_local = 1;
    d.font = FONT_TINY;
    d.color = c;
    /* dark backing box so labels stay readable on every map style */
    lv_point_t sz;
    lv_text_get_size(&sz, t, FONT_TINY, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_color = COL_BLACK;
    r.bg_opa = LV_OPA_70;
    r.radius = 3;
    lv_area_t ba = {x - 3, y - 9, x + sz.x + 3, y - 8 + sz.y + 1};
    lv_draw_rect(L, &r, &ba);
    lv_area_t a = {x, y - 8, x + sz.x + 2, y + 10};
    lv_draw_label(L, &d, &a);
}

/* LoRa node marker: square "radio" badge, clearly different from the round pins */
static void node_marker(lv_layer_t *L, int x, int y, lv_color_t c)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = COL_BLACK;
    d.radius = 5;
    lv_area_t o = {x - 13, y - 13, x + 13, y + 13};
    lv_draw_rect(L, &d, &o);
    d.bg_color = c;
    d.border_color = lv_color_hex(0xFFFFFF);
    d.border_width = 2;
    d.radius = 4;
    lv_area_t a = {x - 11, y - 11, x + 11, y + 11};
    lv_draw_rect(L, &d, &a);
    lv_draw_label_dsc_t t;
    lv_draw_label_dsc_init(&t);
    t.text = LV_SYMBOL_WIFI;
    t.font = FONT_TINY;
    t.color = COL_BLACK;
    t.align = LV_TEXT_ALIGN_CENTER;
    lv_area_t ta = {x - 10, y - 8, x + 10, y + 9};
    lv_draw_label(L, &t, &ta);
}

/* draw the part of a lower-zoom tile that covers tile (tx,ty) at s_z, enlarged */
static bool draw_ancestor(lv_layer_t *L, int tx, int ty, const lv_area_t *ta, double left, double top, const lv_area_t *a)
{
    for (int k = 1; k <= 8 && s_z - k >= 1; k++) {
        int az = s_z - k;
        /* only already-loaded tiles; asking for every ancestor of every
         * missing tile would thrash the cache and nothing would ever show */
        const lv_image_dsc_t *img = maptiles_peek(az, tx >> k, ty >> k);
        if (!img) {
            if (k == 2) {
                bool miss;
                maptiles_get(az, tx >> k, ty >> k, &miss);   /* fetch one coarse fallback level */
            }
            continue;
        }
        /* screen position of the ancestor's top-left corner, and its scale */
        double ox = (double)(tx >> k) * MAP_TILE * (1 << k) - left + a->x1;
        double oy = (double)(ty >> k) * MAP_TILE * (1 << k) - top + a->y1;
        lv_draw_image_dsc_t d;
        lv_draw_image_dsc_init(&d);
        d.src = img;
        d.scale_x = d.scale_y = LV_SCALE_NONE << k;
        d.pivot.x = 0;
        d.pivot.y = 0;
        d.antialias = 1;
        lv_area_t ia = {(int32_t)ox, (int32_t)oy, (int32_t)ox + MAP_TILE - 1, (int32_t)oy + MAP_TILE - 1};
        /* clip to this tile so neighbours are drawn exactly once */
        lv_area_t saved = L->_clip_area, clip;
        clip.x1 = LV_MAX(saved.x1, ta->x1);
        clip.y1 = LV_MAX(saved.y1, ta->y1);
        clip.x2 = LV_MIN(saved.x2, ta->x2);
        clip.y2 = LV_MIN(saved.y2, ta->y2);
        if (clip.x1 > clip.x2 || clip.y1 > clip.y2) {
            return true;
        }
        L->_clip_area = clip;
        lv_draw_image(L, &d, &ia);
        L->_clip_area = saved;
        return true;
    }
    return false;
}

static void map_draw(lv_event_t *e)
{
    lv_layer_t *L = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(s_map, &a);
    int w = lv_area_get_width(&a), h = lv_area_get_height(&a);
    double left = s_cx - w / 2.0, top = s_cy - h / 2.0;
    int tx0 = (int)floor(left / MAP_TILE), ty0 = (int)floor(top / MAP_TILE);
    int tx1 = (int)floor((left + w) / MAP_TILE), ty1 = (int)floor((top + h) / MAP_TILE);
    int ready = 0, missing = 0;
    for (int ty = ty0; ty <= ty1; ty++) {
        for (int tx = tx0; tx <= tx1; tx++) {
            int sx = a.x1 + (int)lround(tx * (double)MAP_TILE - left);
            int sy = a.y1 + (int)lround(ty * (double)MAP_TILE - top);
            lv_area_t ta = {sx, sy, sx + MAP_TILE - 1, sy + MAP_TILE - 1};
            bool miss;
            const lv_image_dsc_t *img = maptiles_get(s_z, tx, ty, &miss);
            if (img) {
                lv_draw_image_dsc_t d;
                lv_draw_image_dsc_init(&d);
                d.src = img;
                lv_draw_image(L, &d, &ta);
                ready++;
            } else if (draw_ancestor(L, tx, ty, &ta, left, top, &a)) {
                ready++;
            } else {
                /* placeholder: dark tile with a faint grid */
                lv_draw_rect_dsc_t r;
                lv_draw_rect_dsc_init(&r);
                r.bg_color = lv_color_hex(0x0C0E0A);
                r.border_color = COL_TRACE;
                r.border_width = 1;
                lv_draw_rect(L, &r, &ta);
                missing += miss;
            }
        }
    }

    /* HUD: faint grid, centre crosshair, corner brackets */
    {
        lv_draw_line_dsc_t g;
        lv_draw_line_dsc_init(&g);
        g.color = COL_GREEN;
        g.width = 1;
        g.opa = LV_OPA_20;
        for (int gx = a.x1 + 64; gx < a.x2; gx += 64) {
            g.p1.x = gx; g.p1.y = a.y1; g.p2.x = gx; g.p2.y = a.y2;
            lv_draw_line(L, &g);
        }
        for (int gy = a.y1 + 64; gy < a.y2; gy += 64) {
            g.p1.x = a.x1; g.p1.y = gy; g.p2.x = a.x2; g.p2.y = gy;
            lv_draw_line(L, &g);
        }
    }
    {
        int cx = (a.x1 + a.x2) / 2, cy = (a.y1 + a.y2) / 2;
        line(L, cx - 14, cy, cx - 5, cy, COL_GREEN, 2);
        line(L, cx + 5, cy, cx + 14, cy, COL_GREEN, 2);
        line(L, cx, cy - 14, cx, cy - 5, COL_GREEN, 2);
        line(L, cx, cy + 5, cx, cy + 14, COL_GREEN, 2);
        int m = 10, k2 = 28;
        line(L, a.x1 + m, a.y1 + m, a.x1 + m + k2, a.y1 + m, COL_GREEN, 3);
        line(L, a.x1 + m, a.y1 + m, a.x1 + m, a.y1 + m + k2, COL_GREEN, 3);
        line(L, a.x2 - m, a.y2 - m, a.x2 - m - k2, a.y2 - m, COL_GREEN, 3);
        line(L, a.x2 - m, a.y2 - m, a.x2 - m, a.y2 - m - k2, COL_GREEN, 3);
    }

    /* saved trail from the SD card (survives reboots), thinned to ~3 px steps */
    {
        int tn;
        const gps_point_t *tp = tracklog_lock(&tn);
        double qx = 0, qy = 0;
        bool have_q = false;
        lv_draw_line_dsc_t td;
        lv_draw_line_dsc_init(&td);
        td.color = lv_color_hex(0xFF3DB8);
        td.width = 4;
        td.opa = LV_OPA_80;
        td.round_start = td.round_end = 1;
        for (int i = 0; tp && i < tn; i++) {
            double x, y;
            world_px(tp[i].lat, tp[i].lon, s_z, &x, &y);
            x = a.x1 + x - left;
            y = a.y1 + y - top;
            if (have_q && fabs(x - qx) + fabs(y - qy) < 3) {
                continue;
            }
            bool vis = !((x < a.x1 - 50 && qx < a.x1 - 50) || (x > a.x2 + 50 && qx > a.x2 + 50) ||
                         (y < a.y1 - 50 && qy < a.y1 - 50) || (y > a.y2 + 50 && qy > a.y2 + 50));
            if (have_q && vis && fabs(x - qx) + fabs(y - qy) < 2000) {
                td.p1.x = qx; td.p1.y = qy; td.p2.x = x; td.p2.y = y;
                lv_draw_line(L, &td);
            }
            qx = x;
            qy = y;
            have_q = true;
        }
        tracklog_unlock();
    }
    /* live breadcrumb (only once there is a real fix) */
    double px = 0, py = 0;
    for (int i = 0; i < (s_g.fix ? s_trk_n : 0); i++) {
        double x, y;
        world_px(s_trk[i].lat, s_trk[i].lon, s_z, &x, &y);
        x = a.x1 + x - left;
        y = a.y1 + y - top;
        if (i) {
            line(L, px, py, x, y, COL_GREEN, 4);
        }
        px = x;
        py = y;
    }
    /* waypoints, mesh nodes, target */
    for (int i = 0; i < g_waypoints.count; i++) {
        double x, y;
        world_px(g_waypoints.wp[i].lat, g_waypoints.wp[i].lon, s_z, &x, &y);
        dot(L, a.x1 + x - left, a.y1 + y - top, 6, COL_YELLOW, 0);
        text(L, a.x1 + x - left + 9, a.y1 + y - top, g_waypoints.wp[i].name, COL_YELLOW);
    }
    for (int i = 0; i < s_node_n; i++) {
        if (!s_nodes[i].has_pos) {
            continue;
        }
        double x, y;
        world_px(s_nodes[i].lat, s_nodes[i].lon, s_z, &x, &y);
        uint32_t age_min = (uint32_t)((esp_timer_get_time() / 1000 - s_nodes[i].heard_ms) / 60000);
        bool stale = s_nodes[i].heard_ms == 0 || age_min > 30;
        lv_color_t nc = stale ? lv_color_hex(0xC9A0DC) : lv_color_hex(0xFF2BD6);
        int nx = a.x1 + x - left, ny = a.y1 + y - top;
        node_marker(L, nx, ny, nc);
        char nl[48], dd[16] = "";
        double rl = s_g.fix ? s_g.lat : s_last_lat, ro = s_g.fix ? s_g.lon : s_last_lon;
        if (s_g.fix || s_have_last) {
            geo_fmt_distance(dd, sizeof(dd), geo_distance_m(rl, ro, s_nodes[i].lat, s_nodes[i].lon), g_settings.metric);
        }
        if (s_nodes[i].heard_ms == 0) {
            snprintf(nl, sizeof(nl), "%s %s", s_nodes[i].short_name, dd);
        } else if (age_min < 60) {
            snprintf(nl, sizeof(nl), "%s %s %lum", s_nodes[i].short_name, dd, (unsigned long)age_min);
        } else {
            snprintf(nl, sizeof(nl), "%s %s %luh", s_nodes[i].short_name, dd, (unsigned long)(age_min / 60));
        }
        text(L, nx + 17, ny - 4, nl, nc);
    }
    /* recon sightings (drones, trackers, WiFi/BLE, ALPR) where they were detected */
    {
        static sighting_t *sg;
        if (!sg) {
            sg = heap_caps_malloc(sizeof(sighting_t) * SIGHT_MAX, MALLOC_CAP_SPIRAM);
        }
        int sn = sg ? sightings_get(sg, SIGHT_MAX) : 0;
        for (int i = sn - 1; i >= 0; i--) {
            lv_color_t c;
            switch (sg[i].type) {
            case 'D': c = lv_color_hex(0xFF2020); break;
            case 'T': c = lv_color_hex(0xFF8C00); break;
            case 'F': c = lv_color_hex(0xFFE000); break;
            case 'W': c = lv_color_hex(0x3D8BFF); break;
            case 'B': c = lv_color_hex(0x9B5CFF); break;
            default:  c = lv_color_hex(0xC0C0C0); break;
            }
            if ((sg[i].type == 'W' || sg[i].type == 'B') && s_z < 16) {
                continue;            /* plain WiFi/BLE only when zoomed in, they are many */
            }
            double x, y;
            world_px(sg[i].lat, sg[i].lon, s_z, &x, &y);
            int sx = a.x1 + x - left, sy = a.y1 + y - top;
            if (sx < a.x1 - 20 || sx > a.x2 + 20 || sy < a.y1 - 20 || sy > a.y2 + 20) {
                continue;
            }
            /* diamond */
            line(L, sx, sy - 8, sx + 8, sy, c, 3);
            line(L, sx + 8, sy, sx, sy + 8, c, 3);
            line(L, sx, sy + 8, sx - 8, sy, c, 3);
            line(L, sx - 8, sy, sx, sy - 8, c, 3);
            if (sg[i].type == 'D' || sg[i].type == 'T' || sg[i].type == 'F' || s_z >= 17) {
                text(L, sx + 11, sy - 4, sg[i].label, c);
            }
        }
    }
    if (g_nav_target.active && (s_g.fix || s_have_last)) {
        double x0, y0, x1, y1;
        world_px(s_g.fix ? s_g.lat : s_last_lat, s_g.fix ? s_g.lon : s_last_lon, s_z, &x0, &y0);
        world_px(g_nav_target.lat, g_nav_target.lon, s_z, &x1, &y1);
        lv_draw_line_dsc_t ld;
        lv_draw_line_dsc_init(&ld);
        ld.color = COL_RED;
        ld.width = 3;
        ld.dash_width = 10;
        ld.dash_gap = 8;
        ld.p1.x = a.x1 + x0 - left; ld.p1.y = a.y1 + y0 - top;
        ld.p2.x = a.x1 + x1 - left; ld.p2.y = a.y1 + y1 - top;
        lv_draw_line(L, &ld);
    }
    if (g_nav_target.active) {
        double x, y;
        world_px(g_nav_target.lat, g_nav_target.lon, s_z, &x, &y);
        lv_draw_arc_dsc_t ad;
        lv_draw_arc_dsc_init(&ad);
        ad.color = COL_RED;
        ad.width = 3;
        ad.radius = 12;
        ad.center.x = a.x1 + x - left;
        ad.center.y = a.y1 + y - top;
        ad.start_angle = 0;
        ad.end_angle = 360;
        lv_draw_arc(L, &ad);
    }
    /* own position: glowing marker + heading */
    if (s_g.fix) {
        double x, y;
        world_px(s_g.lat, s_g.lon, s_z, &x, &y);
        int mx = a.x1 + (int)(x - left), my = a.y1 + (int)(y - top);
        if (s_g.speed_kmh > 2.0f) {
            float hx = mx + 26 * sinf(s_g.course_deg * D2R), hy = my - 26 * cosf(s_g.course_deg * D2R);
            line(L, mx, my, hx, hy, lv_color_hex(0x00E5FF), 6);
        }
        /* pulsing halo + black/white outlined cyan dot: readable on every map style */
        uint32_t ph = lv_tick_get() % 1500;
        lv_draw_arc_dsc_t ring;
        lv_draw_arc_dsc_init(&ring);
        ring.color = lv_color_hex(0x00E5FF);
        ring.width = 3;
        ring.opa = (lv_opa_t)(LV_OPA_80 - ph * LV_OPA_80 / 1500);
        ring.radius = 14 + ph * 22 / 1500;
        ring.center.x = mx;
        ring.center.y = my;
        ring.start_angle = 0;
        ring.end_angle = 360;
        lv_draw_arc(L, &ring);
        dot(L, mx, my, 15, lv_color_hex(0x000000), 0);
        dot(L, mx, my, 13, lv_color_hex(0xFFFFFF), 0);
        dot(L, mx, my, 9, lv_color_hex(0x00E5FF), 0);
        text(L, mx + 18, my - 4, "YOU", lv_color_hex(0x00E5FF));
    } else if (s_have_last) {
        /* no fix right now: hollow grey marker at the last known position */
        double x, y;
        world_px(s_last_lat, s_last_lon, s_z, &x, &y);
        int mx = a.x1 + (int)(x - left), my = a.y1 + (int)(y - top);
        lv_draw_arc_dsc_t ring;
        lv_draw_arc_dsc_init(&ring);
        ring.color = lv_color_hex(0xFFFFFF);
        ring.width = 4;
        ring.radius = 11;
        ring.center.x = mx;
        ring.center.y = my;
        ring.start_angle = 0;
        ring.end_angle = 360;
        lv_draw_arc(L, &ring);
        dot(L, mx, my, 4, lv_color_hex(0x9AA0A6), 0);
        text(L, mx + 16, my - 4, "LAST FIX", lv_color_hex(0xFFFFFF));
    }
    /* scale bar */
    double lat = s_g.fix ? s_g.lat : 0;
    if (!s_g.fix) {
        double lo;
        to_latlon(s_cx, s_cy, s_z, &lat, &lo);
    }
    double mpp = 156543.03392 * cos(lat * D2R) / (1 << s_z);
    static const double steps[] = {10, 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000, 50000};
    double len_m = steps[0];
    for (int i = 0; i < 12; i++) {
        if (steps[i] / mpp <= 140) {
            len_m = steps[i];
        }
    }
    int bar = (int)(len_m / mpp);
    int bx = a.x1 + 12, by = a.y2 - 14;
    line(L, bx, by, bx + bar, by, COL_BLACK, 7);
    line(L, bx, by, bx + bar, by, COL_YELLOW, 3);
    char b[24];
    geo_fmt_distance(b, sizeof(b), len_m, g_settings.metric);
    text(L, bx, by - 14, b, COL_YELLOW);

    s_dbg_ready = ready;
    s_dbg_missing = missing;
    s_dbg_total = (tx1 - tx0 + 1) * (ty1 - ty0 + 1);
    if (!ready && tx1 >= tx0) {
        text(L, a.x1 + w / 2 - 110, a.y1 + h / 2 + 40, "No map tiles here - copy /maps or use download", COL_RED);
    }
}

/* keep zoom and pan inside the areas that are on the SD card (no empty boxes) */
static void constrain(void)
{
    const map_area_t *ar;
    int n = maptiles_areas(&ar);
    if (!n || !s_map) {
        return;
    }
    const map_area_t *m = &ar[(s_pack >= 0 && s_pack < n) ? s_pack : 0];
    int w = lv_obj_get_width(s_map), h = lv_obj_get_height(s_map);
    if (w < 50 || h < 50) {
        w = SCR_W - 28;
        h = SCR_H - 28;
    }
    double lat, lon;
    to_latlon(s_cx, s_cy, s_z, &lat, &lon);
    /* smallest zoom at which the main area still fills the screen */
    int zmin = m->zmin;
    for (; zmin < m->zmax; zmin++) {
        double x0, y0, x1, y1;
        world_px(m->n, m->w, zmin, &x0, &y0);
        world_px(m->s, m->e, zmin, &x1, &y1);
        if (x1 - x0 >= w && y1 - y0 >= h) {
            break;
        }
    }
    /* deepest zoom: the main area's, or deeper inside a detail area */
    int zmax = m->zmax;
    for (int i = 0; i < n && s_pack < 0; i++) {
        if (lat >= ar[i].s && lat <= ar[i].n && lon >= ar[i].w && lon <= ar[i].e && ar[i].zmax > zmax) {
            zmax = ar[i].zmax;
        }
    }
    int nz = s_z < zmin ? zmin : s_z > zmax ? zmax : s_z;
    if (nz != s_z) {
        s_z = nz;
        world_px(lat, lon, s_z, &s_cx, &s_cy);
    }
    double x0, y0, x1, y1;
    world_px(m->n, m->w, s_z, &x0, &y0);
    world_px(m->s, m->e, s_z, &x1, &y1);
    if (x1 - x0 > w) {
        s_cx = s_cx < x0 + w / 2.0 ? x0 + w / 2.0 : s_cx > x1 - w / 2.0 ? x1 - w / 2.0 : s_cx;
    } else {
        s_cx = (x0 + x1) / 2;
    }
    if (y1 - y0 > h) {
        s_cy = s_cy < y0 + h / 2.0 ? y0 + h / 2.0 : s_cy > y1 - h / 2.0 ? y1 - h / 2.0 : s_cy;
    } else {
        s_cy = (y0 + y1) / 2;
    }
}

static void recenter(void)
{
    if (s_g.fix) {
        world_px(s_g.lat, s_g.lon, s_z, &s_cx, &s_cy);
        s_have_center = true;
    }
}

static void zoom_by(int dz)
{
    int nz = s_z + dz;
    if (nz < 2 || nz > 18) {
        return;
    }
    /* keep the same geographic centre */
    double lat, lon;
    to_latlon(s_cx, s_cy, s_z, &lat, &lon);
    int before = s_z;
    s_z = nz;
    world_px(lat, lon, s_z, &s_cx, &s_cy);
    constrain();
    sfx_play(s_z == before ? SFX_ERROR : SFX_BLIP);     /* buzz at the detail limit */
    lv_obj_invalidate(s_map);
}

static void zoom_cb(lv_event_t *e)
{
    zoom_by((int)(intptr_t)lv_event_get_user_data(e));
}

static void follow_set(bool on)
{
    s_follow = on;
    if (on) {
        lv_obj_add_state(b_follow, LV_STATE_CHECKED);
        recenter();
        lv_obj_invalidate(s_map);
    } else {
        lv_obj_remove_state(b_follow, LV_STATE_CHECKED);
    }
}

static void follow_cb(lv_event_t *e)
{
    follow_set(!s_follow);
}

static int s_drag_total;
static void pin_at(double lat, double lon)
{
    char name[16];
    snprintf(name, sizeof(name), "PIN%02d", g_waypoints.count + 1);
    if (waypoint_add(name, lat, lon)) {
        ui_toast("%s saved  (NAV tab: rename / GO)", name);
    } else {
        ui_toast("Waypoint list full (24)");
    }
    lv_obj_invalidate(s_map);
}

/* long press: nearest waypoint / LoRa node becomes the target, else a pin is dropped there */
static void long_press(lv_point_t p)
{
    lv_area_t a;
    lv_obj_get_coords(s_map, &a);
    double wx = s_cx - lv_area_get_width(&a) / 2.0 + (p.x - a.x1);
    double wy = s_cy - lv_area_get_height(&a) / 2.0 + (p.y - a.y1);
    double best = 40 * 40;
    int bw = -1, bn = -1;
    for (int i = 0; i < g_waypoints.count; i++) {
        double x, y;
        world_px(g_waypoints.wp[i].lat, g_waypoints.wp[i].lon, s_z, &x, &y);
        double d = (x - wx) * (x - wx) + (y - wy) * (y - wy);
        if (d < best) {
            best = d, bw = i, bn = -1;
        }
    }
    for (int i = 0; i < s_node_n; i++) {
        if (!s_nodes[i].has_pos) {
            continue;
        }
        double x, y;
        world_px(s_nodes[i].lat, s_nodes[i].lon, s_z, &x, &y);
        double d = (x - wx) * (x - wx) + (y - wy) * (y - wy);
        if (d < best) {
            best = d, bn = i, bw = -1;
        }
    }
    if (bw >= 0) {
        ui_nav_set_target(g_waypoints.wp[bw].name, g_waypoints.wp[bw].lat, g_waypoints.wp[bw].lon, 0);
        ui_toast("Target: %s", g_waypoints.wp[bw].name);
    } else if (bn >= 0) {
        ui_nav_set_target(s_nodes[bn].short_name, s_nodes[bn].lat, s_nodes[bn].lon, s_nodes[bn].num);
        ui_toast("Target: %s (LoRa)", s_nodes[bn].short_name);
    } else {
        double lat, lon;
        to_latlon(wx, wy, s_z, &lat, &lon);
        pin_at(lat, lon);
    }
    lv_obj_invalidate(s_map);
}

/* tap on a LoRa node (marker or its label): open its details and actions */
static bool tap_node(lv_point_t p)
{
    lv_area_t a;
    lv_obj_get_coords(s_map, &a);
    double wx = s_cx - lv_area_get_width(&a) / 2.0 + (p.x - a.x1);
    double wy = s_cy - lv_area_get_height(&a) / 2.0 + (p.y - a.y1);
    double best = 1e18;
    int bn = -1;
    for (int i = 0; i < s_node_n; i++) {
        if (!s_nodes[i].has_pos) {
            continue;
        }
        double x, y;
        world_px(s_nodes[i].lat, s_nodes[i].lon, s_z, &x, &y);
        double dx = wx - x, dy = wy - y;
        double d = dx * dx + dy * dy;
        bool on_label = dx > 10 && dx < 150 && dy > -18 && dy < 14;
        if ((d < 38 * 38 || on_label) && d < best) {
            best = d;
            bn = i;
        }
    }
    if (bn < 0) {
        return false;
    }
    page_mesh_node_dialog(s_nodes[bn].num);
    return true;
}

static void drag_cb(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    lv_point_t p;
    lv_indev_get_point(lv_indev_active(), &p);
    if (c == LV_EVENT_SHORT_CLICKED) {
        if (s_drag_total < 12) {
            tap_node(p);
        }
        return;
    }
    if (c == LV_EVENT_LONG_PRESSED) {
        if (s_drag_total < 12) {
            long_press(p);
        }
        return;
    }
    if (c == LV_EVENT_PRESSED) {
        s_drag_last = p;
        s_drag_total = 0;
    } else if (c == LV_EVENT_PRESSING) {
        int dx = p.x - s_drag_last.x, dy = p.y - s_drag_last.y;
        s_drag_total += abs(dx) + abs(dy);
        if (dx || dy) {
            if (s_follow && (abs(dx) + abs(dy)) > 2) {
                follow_set(false);
            }
            s_cx -= dx;
            s_cy -= dy;
            constrain();
            s_drag_last = p;
            lv_obj_invalidate(s_map);
        }
    }
}

/* ---------------- download area dialog */
typedef struct {
    const char *name;
    double radius_km;     /* 0 = whole lower-48 overview */
    int zmin, zmax;
} dl_opt_t;
static const dl_opt_t DL_OPTS[] = {
    {"HERE - 5 km, street detail", 5, 10, 16},
    {"HERE - 15 km, street detail", 15, 10, 15},
    {"HERE - 60 km, town detail", 60, 8, 13},
    {"WHOLE US - overview", 0, 3, 9},
};

static void dl_box(const dl_opt_t *o, double *s, double *w, double *n, double *e)
{
    if (o->radius_km <= 0) {
        *s = 24.5;
        *w = -125.0;
        *n = 49.5;
        *e = -66.9;
        return;
    }
    double lat, lon;
    to_latlon(s_cx, s_cy, s_z, &lat, &lon);     /* centre of the view (= you while following) */
    double dlat = o->radius_km / 110.574, dlon = o->radius_km / (111.320 * cos(lat * D2R));
    *s = lat - dlat;
    *n = lat + dlat;
    *w = lon - dlon;
    *e = lon + dlon;
}

static void dl_close(void)
{
    if (s_dl_modal) {
        ui_modal_close(s_dl_modal);
        s_dl_modal = NULL;
    }
}

static void dl_go_cb(lv_event_t *e)
{
    const dl_opt_t *o = &DL_OPTS[(int)(intptr_t)lv_event_get_user_data(e)];
    double s, w, n, ea;
    dl_box(o, &s, &w, &n, &ea);
    int total = maptiles_prefetch(s, w, n, ea, o->zmin, o->zmax);
    dl_close();
    if (total < 0) {
        ui_toast("A download is already running");
    } else {
        ui_toast("Downloading %d tiles to the SD card", total);
    }
}

static void dl_cancel_cb(lv_event_t *e)
{
    maptiles_prefetch_cancel();
    dl_close();
    ui_toast("Download stopped - tiles so far are kept");
}

static void dl_cb(lv_event_t *e)
{
    lv_obj_t *c;
    s_dl_modal = ui_modal("SAVE MAP TO SD CARD", &c);
    uint32_t done, total, fresh, failed;
    if (maptiles_prefetch_status(&done, &total, &fresh, &failed)) {
        lv_obj_t *l = ui_label(c, FONT_BODY, COL_TEXT, "");
        lv_label_set_text_fmt(l, "Downloading: %lu / %lu checked, %lu new", (unsigned long)done, (unsigned long)total, (unsigned long)fresh);
        ui_btn_red(c, LV_SYMBOL_STOP " STOP DOWNLOAD", dl_cancel_cb, NULL);
        return;
    }
    net_status_t ns;
    net_get_status(&ns);
    if (ns.state != NET_CONNECTED) {
        ui_label(c, FONT_BODY, COL_RED, "Connect to WiFi first (NET tab).");
        return;
    }
    ui_label(c, FONT_SMALL, COL_DIM, "USGS satellite imagery, saved straight to the SD card.\nTiles already on the card are skipped.");
    for (int i = 0; i < (int)(sizeof(DL_OPTS) / sizeof(DL_OPTS[0])); i++) {
        double s, w, n, ea;
        dl_box(&DL_OPTS[i], &s, &w, &n, &ea);
        uint32_t cnt = maptiles_prefetch_estimate(s, w, n, ea, DL_OPTS[i].zmin, DL_OPTS[i].zmax);
        char b[96];
        snprintf(b, sizeof(b), "%s  (~%lu tiles, %lu MB)", DL_OPTS[i].name, (unsigned long)cnt, (unsigned long)(cnt * 20 / 1024 + 1));
        lv_obj_t *btn = ui_btn(c, b, dl_go_cb, (void *)(intptr_t)i);
        lv_obj_set_width(btn, LV_PCT(100));
    }
}

/* ---------------- area pack picker */
static void pack_pick_cb(lv_event_t *e)
{
    const map_area_t *ar;
    int n = maptiles_areas(&ar);
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i < 0 || i >= n) {
        return;
    }
    s_pack = i;
    maptiles_set_pack(i);
    nvs_handle_t h;
    if (nvs_open("deck", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i8(h, "mappack", (int8_t)i);
        nvs_commit(h);
        nvs_close(h);
    }
    follow_set(false);
    s_z = ar[i].zmin + 1 > ar[i].zmax ? ar[i].zmax : ar[i].zmin + 1;
    world_px((ar[i].s + ar[i].n) / 2, (ar[i].w + ar[i].e) / 2, s_z, &s_cx, &s_cy);
    constrain();
    if (s_pack_modal) {
        ui_modal_close(s_pack_modal);
        s_pack_modal = NULL;
    }
    lv_obj_invalidate(s_map);
}

static void pack_cb(lv_event_t *e)
{
    const map_area_t *ar;
    int n = maptiles_areas(&ar);
    lv_obj_t *c;
    s_pack_modal = ui_modal("MAP AREA", &c);
    if (!n) {
        ui_label(c, FONT_BODY, COL_RED, "No map areas on the SD card (maps/areas.txt).");
        return;
    }
    for (int i = 0; i < n; i++) {
        char b[64];
        snprintf(b, sizeof(b), "%s%s", i == s_pack || (s_pack < 0 && i == 0) ? LV_SYMBOL_OK "  " : "", ar[i].name);
        for (char *p = b; *p; p++) {
            if (*p == '_') {
                *p = ' ';
            }
        }
        lv_obj_t *btn = ui_btn(c, b, pack_pick_cb, (void *)(intptr_t)i);
        lv_obj_set_width(btn, LV_PCT(100));
    }
}

static void style_label_ext(void);
/* ---------------- PIN: drop a waypoint at the map centre (works without a fix) */
static void pin_cb(lv_event_t *e)
{
    double lat, lon;
    to_latlon(s_cx, s_cy, s_z, &lat, &lon);
    pin_at(lat, lon);
}

/* ---------------- FIND: offline search of streets, towns and services */
static lv_obj_t *s_find_modal, *s_find_ta, *s_find_list;
static place_t *s_res;
static int s_res_n;

/* show a point: the most detailed area that holds it, street zoom */
static void show_point(double lat, double lon)
{
    const map_area_t *ar;
    int n = maptiles_areas(&ar);
    int best = -1;
    for (int i = 0; i < n; i++) {
        if (lat >= ar[i].s && lat <= ar[i].n && lon >= ar[i].w && lon <= ar[i].e &&
            (best < 0 || ar[i].zmax > ar[best].zmax)) {
            best = i;
        }
    }
    follow_set(false);
    if (best >= 0) {
        s_pack = best;
        maptiles_set_pack(best);
        s_z = ar[best].zmax > 15 ? 15 : ar[best].zmax;
    }
    world_px(lat, lon, s_z, &s_cx, &s_cy);
    s_have_center = true;
    constrain();
    lv_obj_invalidate(s_map);
}

static void find_pick_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i < 0 || i >= s_res_n) {
        return;
    }
    place_t *p = &s_res[i];
    char nm[24];
    snprintf(nm, sizeof(nm), "%s", p->name);
    ui_nav_set_target(nm, p->lat, p->lon, 0);
    show_point(p->lat, p->lon);
    if (s_find_modal) {
        ui_modal_close(s_find_modal);
        s_find_modal = NULL;
    }
    ui_toast("Target: %s", p->name);
}

static void find_run_cb(lv_event_t *e)
{
    if (!s_res) {
        s_res = heap_caps_malloc(sizeof(place_t) * PLACES_MAX_RESULTS, MALLOC_CAP_SPIRAM);
        if (!s_res) {
            return;
        }
    }
    double rl, ro;
    if (s_g.fix) {
        rl = s_g.lat, ro = s_g.lon;
    } else {
        to_latlon(s_cx, s_cy, s_z, &rl, &ro);
    }
    lv_obj_clean(s_find_list);
    s_res_n = places_search(lv_textarea_get_text(s_find_ta), s_res, PLACES_MAX_RESULTS, rl, ro);
    if (s_res_n < 0) {
        ui_label(s_find_list, FONT_BODY, COL_RED, "No search index on the SD card (maps/places.txt).");
        s_res_n = 0;
        return;
    }
    if (!s_res_n) {
        ui_label(s_find_list, FONT_BODY, COL_DIM, "Nothing found. Try part of the name, e.g. \"dale mabry\".");
        return;
    }
    for (int i = 0; i < s_res_n; i++) {
        char b[128], ds[16];
        geo_fmt_distance(ds, sizeof(ds), s_res[i].dist_m, g_settings.metric);
        snprintf(b, sizeof(b), "%s  -  %s%s%s  -  %s", s_res[i].name, places_kind_name(s_res[i].kind),
                 s_res[i].near[0] ? ", " : "", s_res[i].near, ds);
        lv_obj_t *btn = ui_btn(s_find_list, b, find_pick_cb, (void *)(intptr_t)i);
        lv_obj_set_width(btn, LV_PCT(100));
        lv_obj_set_style_text_align(btn, LV_TEXT_ALIGN_LEFT, 0);
    }
}

static void find_cb(lv_event_t *e)
{
    lv_obj_t *c;
    s_find_modal = ui_modal("FIND PLACE", &c);
    s_find_ta = lv_textarea_create(c);
    lv_textarea_set_one_line(s_find_ta, true);
    lv_textarea_set_max_length(s_find_ta, 40);
    lv_textarea_set_placeholder_text(s_find_ta, "street, town, hospital, fuel...");
    lv_obj_set_width(s_find_ta, LV_PCT(100));
    lv_obj_add_event_cb(s_find_ta, find_run_cb, LV_EVENT_READY, NULL);
    ui_btn(c, "SEARCH", find_run_cb, NULL);
    s_find_list = lv_obj_create(c);
    lv_obj_remove_style_all(s_find_list);
    lv_obj_set_size(s_find_list, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_find_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_find_list, 4, 0);
    ui_keyboard_attach(s_find_ta);
}

/* ---------------- night mode: Night Ops style while it is dark */
static bool s_night;
void map_view_set_night(bool night)
{
    if (night == s_night) {
        return;
    }
    s_night = night;
    if (night) {
        maptiles_set_style(1);
    } else {
        int8_t v = 0;
        nvs_handle_t h;
        if (nvs_open("deck", NVS_READONLY, &h) == ESP_OK) {
            nvs_get_i8(h, "mapstyle", &v);
            nvs_close(h);
        }
        maptiles_set_style(v);
    }
    style_label_ext();
    if (s_map) {
        lv_obj_invalidate(s_map);
    }
}

bool map_view_ref_pos(double *lat, double *lon)
{
    if (s_g.fix) {
        *lat = s_g.lat;
        *lon = s_g.lon;
        return true;
    }
    if (s_have_last) {
        *lat = s_last_lat;
        *lon = s_last_lon;
        return true;
    }
    return false;
}

/* zoom to fit every LoRa node that shared a position (plus you) */
void map_view_show_nodes(void)
{
    if (!s_map) {
        return;
    }
    map_view_open_fullscreen();
    lv_obj_update_layout(s_map);
    s_node_n = s_nodes ? mesh_get_nodes(s_nodes, MESH_MAX_NODES) : 0;
    double s = 90, n = -90, w = 180, e = -180;
    int cnt = 0;
    for (int i = 0; i < s_node_n; i++) {
        if (!s_nodes[i].has_pos) {
            continue;
        }
        double la = s_nodes[i].lat, lo = s_nodes[i].lon;
        s = la < s ? la : s, n = la > n ? la : n, w = lo < w ? lo : w, e = lo > e ? lo : e;
        cnt++;
    }
    if (!cnt) {
        ui_toast(s_node_n ? "%d nodes heard, but none has shared a position yet" : "No LoRa nodes heard yet", s_node_n);
        return;
    }
    double rl, ro;
    if (map_view_ref_pos(&rl, &ro)) {
        s = rl < s ? rl : s, n = rl > n ? rl : n, w = ro < w ? ro : w, e = ro > e ? ro : e;
    }
    /* the most detailed pack holding every point, else the pack holding the most */
    const map_area_t *ar;
    int na = maptiles_areas(&ar), best = -1, best_in = -1;
    for (int i = 0; i < na; i++) {
        bool all = s >= ar[i].s && n <= ar[i].n && w >= ar[i].w && e <= ar[i].e;
        int in = 0;
        for (int k = 0; k < s_node_n; k++) {
            if (s_nodes[k].has_pos && s_nodes[k].lat >= ar[i].s && s_nodes[k].lat <= ar[i].n &&
                    s_nodes[k].lon >= ar[i].w && s_nodes[k].lon <= ar[i].e) {
                in++;
            }
        }
        int score = (all ? 1000 : 0) + in * 10 + ar[i].zmax;
        if (score > best_in) {
            best_in = score;
            best = i;
        }
    }
    follow_set(false);
    int zmax = 16, zmin = 3;
    if (best >= 0) {
        s_pack = best;
        maptiles_set_pack(best);
        zmax = ar[best].zmax > 16 ? 16 : ar[best].zmax;
        zmin = ar[best].zmin;
    }
    int W = lv_obj_get_width(s_map) - 180, H = lv_obj_get_height(s_map) - 90;
    int z = zmax;
    for (; z > zmin; z--) {
        double x0, y0, x1, y1;
        world_px(n, w, z, &x0, &y0);
        world_px(s, e, z, &x1, &y1);
        if (x1 - x0 <= W && y1 - y0 <= H) {
            break;
        }
    }
    s_z = z;
    world_px((s + n) / 2, (w + e) / 2, s_z, &s_cx, &s_cy);
    s_have_center = true;
    constrain();
    lv_obj_invalidate(s_map);
    ui_toast("%d of %d nodes have a position", cnt, s_node_n);
}

void map_view_show_at(double lat, double lon)
{
    if (!s_map) {
        return;
    }
    map_view_open_fullscreen();
    lv_obj_update_layout(s_map);
    show_point(lat, lon);
}

static void nodes_cb(lv_event_t *e)
{
    map_view_show_nodes();
}

static lv_obj_t *mbtn(lv_obj_t *parent, const char *t, lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = ui_btn(parent, t, cb, ud);
    lv_obj_set_size(b, 58, 54);
    lv_obj_set_style_bg_opa(b, LV_OPA_80, 0);
    return b;
}

/* ---------------- map style switch: amber terminal -> night ops -> clean street */
static const char *STYLE_SHORT[MAP_STYLE_N] = {"AMB", "OPS", "STR"};
static lv_obj_t *b_style;

static void style_label(void)
{
    if (b_style) {
        lv_obj_t *l = lv_obj_get_child(b_style, 0);
        if (l) {
            lv_label_set_text(l, STYLE_SHORT[maptiles_get_style()]);
        }
    }
}

static void style_label_ext(void)
{
    style_label();
}

static void style_cb(lv_event_t *e)
{
    int st = (maptiles_get_style() + 1) % MAP_STYLE_N;
    maptiles_set_style(st);
    nvs_handle_t h;
    if (nvs_open("deck", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i8(h, "mapstyle", (int8_t)st);
        nvs_commit(h);
        nvs_close(h);
    }
    style_label();
    lv_obj_invalidate(s_map);
}

static void exit_full_cb(lv_event_t *e)
{
    map_view_close_fullscreen();
}

void map_view_open_fullscreen(void)
{
    if (s_full || !s_map) {
        return;
    }
    sfx_play(SFX_SWIPE);
    s_full = ui_fullscreen();
    lv_obj_set_parent(s_map, s_full);
    lv_obj_remove_flag(s_map, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(s_map, LV_PCT(100), LV_PCT(100));
    map_view_update();
}

void map_view_close_fullscreen(void)
{
    if (!s_full) {
        return;
    }
    sfx_play(SFX_EXIT);
    lv_obj_set_parent(s_map, s_home_parent);
    lv_obj_delete(s_full);
    s_full = NULL;
}

bool map_view_is_fullscreen(void)
{
    return s_full != NULL;
}

#ifdef MAP_SELFTEST
static void selftest_cb(lv_timer_t *t)
{
    ESP_LOGW("mapview", "SELFTEST: opening map");
    ui_goto_tab(TAB_NAV);
    map_view_open_fullscreen();
}
#endif

static void poll_timer_cb(lv_timer_t *t)
{
    map_view_poll_tiles();
}

lv_obj_t *map_view_create(lv_obj_t *parent)
{
    lv_timer_create(poll_timer_cb, 120, NULL);
#ifdef MAP_SELFTEST
    lv_timer_set_repeat_count(lv_timer_create(selftest_cb, 8000, NULL), 1);
#endif
    maptiles_init();
    s_trk = heap_caps_malloc(sizeof(gps_point_t) * GPS_TRACK_LEN, MALLOC_CAP_SPIRAM);
    s_nodes = heap_caps_calloc(MESH_MAX_NODES, sizeof(mesh_node_t), MALLOC_CAP_SPIRAM);
    s_home_parent = parent;
    nvs_handle_t nh;
    if (nvs_open("deck", NVS_READONLY, &nh) == ESP_OK) {
        int8_t v;
        if (nvs_get_i8(nh, "mappack", &v) == ESP_OK) {
            s_pack = v;
        }
        if (nvs_get_i8(nh, "mapstyle", &v) == ESP_OK) {
            maptiles_set_style(v);
        }
        int32_t la, lo;
        if (nvs_get_i32(nh, "lastlat", &la) == ESP_OK && nvs_get_i32(nh, "lastlon", &lo) == ESP_OK) {
            s_have_last = true;
            s_last_lat = la / 1e6;
            s_last_lon = lo / 1e6;
        }
        nvs_close(nh);
    }
    s_map = lv_obj_create(parent);
    lv_obj_remove_style_all(s_map);
    lv_obj_set_size(s_map, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_map, lv_color_hex(0x0C0E0A), 0);
    lv_obj_set_style_bg_opa(s_map, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_map, COL_YELLOW_DK, 0);
    lv_obj_set_style_border_width(s_map, 2, 0);
    lv_obj_set_style_clip_corner(s_map, true, 0);
    lv_obj_set_style_radius(s_map, 6, 0);
    lv_obj_add_flag(s_map, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_map, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_map, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(s_map, map_draw, LV_EVENT_DRAW_MAIN_END, NULL);
    lv_obj_add_event_cb(s_map, drag_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_map, drag_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_map, drag_cb, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_add_event_cb(s_map, drag_cb, LV_EVENT_SHORT_CLICKED, NULL);

    /* zoom / follow controls on the right edge */
    lv_obj_t *col = lv_obj_create(s_map);
    lv_obj_remove_style_all(col);
    lv_obj_set_size(col, 62, LV_SIZE_CONTENT);
    lv_obj_align(col, LV_ALIGN_TOP_RIGHT, -6, 6);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 6, 0);
    lv_obj_t *x = mbtn(col, LV_SYMBOL_CLOSE, exit_full_cb, NULL);
    lv_obj_set_style_bg_color(x, COL_RED, 0);
    lv_obj_set_style_text_color(x, COL_TEXT, 0);
    mbtn(col, LV_SYMBOL_PLUS, zoom_cb, (void *)1);
    mbtn(col, LV_SYMBOL_MINUS, zoom_cb, (void *)-1);
    b_follow = mbtn(col, LV_SYMBOL_GPS, follow_cb, NULL);
    lv_obj_add_flag(b_follow, LV_OBJ_FLAG_CHECKABLE);
    lv_obj_set_style_bg_color(b_follow, COL_PANEL2, 0);
    lv_obj_set_style_text_color(b_follow, COL_YELLOW, 0);
    lv_obj_set_style_bg_color(b_follow, COL_GREEN, LV_STATE_CHECKED);
    lv_obj_set_style_text_color(b_follow, COL_BLACK, LV_STATE_CHECKED);
    lv_obj_add_state(b_follow, LV_STATE_CHECKED);
    mbtn(col, LV_SYMBOL_LIST, pack_cb, NULL);
    b_style = mbtn(col, "AMB", style_cb, NULL);
    style_label();

    lv_obj_t *col2 = lv_obj_create(s_map);
    lv_obj_remove_style_all(col2);
    lv_obj_set_size(col2, 62, LV_SIZE_CONTENT);
    lv_obj_align(col2, LV_ALIGN_TOP_RIGHT, -72, 6);
    lv_obj_set_flex_flow(col2, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col2, 6, 0);
    mbtn(col2, "FIND", find_cb, NULL);
    mbtn(col2, "PIN", pin_cb, NULL);
    lv_obj_t *nb = mbtn(col2, LV_SYMBOL_WIFI, nodes_cb, NULL);
    lv_obj_set_style_bg_color(nb, lv_color_hex(0xFF2BD6), 0);

    /* readout strip */
    lv_obj_t *strip = lv_obj_create(s_map);
    lv_obj_remove_style_all(strip);
    lv_obj_set_size(strip, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_align(strip, LV_ALIGN_TOP_LEFT, 6, 6);
    lv_obj_set_style_bg_color(strip, COL_BLACK, 0);
    lv_obj_set_style_bg_opa(strip, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(strip, COL_YELLOW_DK, 0);
    lv_obj_set_style_border_width(strip, 1, 0);
    lv_obj_set_style_radius(strip, 4, 0);
    lv_obj_set_style_pad_all(strip, 6, 0);
    lv_obj_set_flex_flow(strip, LV_FLEX_FLOW_COLUMN);
    l_coord = ui_label(strip, FONT_SMALL, COL_GREEN, "NO FIX");
    l_zoom = ui_label(strip, FONT_TINY, COL_DIM, "");
    l_dl = ui_label(strip, FONT_TINY, COL_YELLOW, "");
    l_tgt = ui_label(strip, FONT_SMALL, COL_RED, "");
    lv_obj_add_flag(l_tgt, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(l_dl, LV_OBJ_FLAG_HIDDEN);
    return s_map;
}

void map_view_update(void)
{
    if (!s_map || lv_obj_has_flag(s_map, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    gps_get(&s_g);
    if (s_g.fix) {
        s_have_last = true;
        s_last_lat = s_g.lat;
        s_last_lon = s_g.lon;
        static uint32_t saved_ms;
        uint32_t now = lv_tick_get();
        if (!saved_ms || now - saved_ms > 120000) {
            saved_ms = now ? now : 1;
            nvs_handle_t h;
            if (nvs_open("deck", NVS_READWRITE, &h) == ESP_OK) {
                nvs_set_i32(h, "lastlat", (int32_t)(s_g.lat * 1e6));
                nvs_set_i32(h, "lastlon", (int32_t)(s_g.lon * 1e6));
                nvs_commit(h);
                nvs_close(h);
            }
        }
    }
    s_trk_n = s_trk ? gps_track_get(s_trk, GPS_TRACK_LEN) : 0;
    s_node_n = s_nodes ? mesh_get_nodes(s_nodes, MESH_MAX_NODES) : 0;
    if (s_g.fix && s_first_fix) {
        /* first fix: jump in close (lower-zoom tiles are enlarged until better ones exist) */
        s_first_fix = false;
        /* if the fix is outside the selected pack, switch to the most detailed pack that holds it */
        const map_area_t *far;
        int fn = maptiles_areas(&far);
        int cur = (s_pack >= 0 && s_pack < fn) ? s_pack : 0;
        bool inside = fn > 0 && s_g.lat >= far[cur].s && s_g.lat <= far[cur].n && s_g.lon >= far[cur].w && s_g.lon <= far[cur].e;
        if (fn > 0 && !inside) {
            int best = -1;
            for (int i = 0; i < fn; i++) {
                if (s_g.lat >= far[i].s && s_g.lat <= far[i].n && s_g.lon >= far[i].w && s_g.lon <= far[i].e &&
                    (best < 0 || far[i].zmax > far[best].zmax)) {
                    best = i;
                }
            }
            if (best >= 0) {
                s_pack = best;
                maptiles_set_pack(best);
            }
        }
        s_z = 16;                       /* constrain() trims to the deepest zoom on the card here */
        s_have_center = false;
    }
    if (s_follow || !s_have_center) {
        recenter();
    }
    if (!s_have_center) {
        /* no fix yet: show a waypoint, else the whole US */
        const map_area_t *ar;
        int na = maptiles_areas(&ar);
        if (na > 0) {
            /* no fix yet: open on the most detailed area (home) at street level */
            const map_area_t *best = &ar[(s_pack >= 0 && s_pack < na) ? s_pack : 0];
            s_z = best->zmax > 15 ? 15 : best->zmax;
            world_px((best->s + best->n) / 2, (best->w + best->e) / 2, s_z, &s_cx, &s_cy);
        } else if (g_waypoints.count) {
            world_px(g_waypoints.wp[0].lat, g_waypoints.wp[0].lon, s_z, &s_cx, &s_cy);
        } else {
            world_px(39.5, -98.35, s_z, &s_cx, &s_cy);
        }
        s_have_center = true;            /* free to pan/zoom until the first fix */
    }
    {
        const map_area_t *par;
        int pn = maptiles_areas(&par);
        maptiles_set_pack((s_pack >= 0 && s_pack < pn) ? s_pack : 0);
    }
    constrain();
    if (s_g.fix) {
        char spd[24];
        geo_fmt_speed(spd, sizeof(spd), s_g.speed_kmh, g_settings.metric);
        lv_label_set_text_fmt(l_coord, "%.5f, %.5f  %s", s_g.lat, s_g.lon, spd);
        lv_obj_set_style_text_color(l_coord, COL_GREEN, 0);
    } else {
        lv_label_set_text(l_coord, s_g.connected ? "SEARCHING FOR FIX..." : "GPS NOT CONNECTED");
        lv_obj_set_style_text_color(l_coord, COL_RED, 0);
    }
    const map_area_t *zar;
    int zn = maptiles_areas(&zar);
    if (zn > 0) {
        const map_area_t *m = &zar[(s_pack >= 0 && s_pack < zn) ? s_pack : 0];
        char nm[24];
        snprintf(nm, sizeof(nm), "%s", m->name);
        for (char *q = nm; *q; q++) {
            if (*q == '_') {
                *q = ' ';
            }
        }
        lv_label_set_text_fmt(l_zoom, "%s  ZOOM %d (%d-%d)", nm, s_z, m->zmin, m->zmax);
    } else {
        lv_label_set_text_fmt(l_zoom, "ZOOM %d  - no /maps folder on SD", s_z);
    }
    if (g_nav_target.active) {
        lv_obj_remove_flag(l_tgt, LV_OBJ_FLAG_HIDDEN);
        if (s_g.fix || s_have_last) {
            double rl = s_g.fix ? s_g.lat : s_last_lat, ro = s_g.fix ? s_g.lon : s_last_lon;
            double d = geo_distance_m(rl, ro, g_nav_target.lat, g_nav_target.lon);
            double brg = geo_bearing_deg(rl, ro, g_nav_target.lat, g_nav_target.lon);
            char ds[16];
            geo_fmt_distance(ds, sizeof(ds), d, g_settings.metric);
            lv_label_set_text_fmt(l_tgt, LV_SYMBOL_RIGHT " %s  %s  %03.0f\xC2\xB0 %s", g_nav_target.name, ds, brg, geo_cardinal(brg));
        } else {
            lv_label_set_text_fmt(l_tgt, LV_SYMBOL_RIGHT " %s", g_nav_target.name);
        }
    } else {
        lv_obj_add_flag(l_tgt, LV_OBJ_FLAG_HIDDEN);
    }
    static int dbg_n;
    if (++dbg_n % 10 == 0) {
        double la, lo;
        to_latlon(s_cx, s_cy, s_z, &la, &lo);
        ESP_LOGI("mapview", "z%d centre %.4f,%.4f tiles drawn %d/%d missing %d", s_z, la, lo, s_dbg_ready, s_dbg_total, s_dbg_missing);
    }
    uint32_t done, total, fresh, failed;
    bool running = maptiles_prefetch_status(&done, &total, &fresh, &failed);
    if (running || (total && done)) {
        lv_obj_remove_flag(l_dl, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text_fmt(l_dl, "%s %lu/%lu  +%lu new", running ? LV_SYMBOL_DOWNLOAD " SAVING" : LV_SYMBOL_OK " SAVED",
                              (unsigned long)done, (unsigned long)total, (unsigned long)fresh);
    }
    s_rev = maptiles_rev();
    lv_obj_invalidate(s_map);
}

void map_view_poll_tiles(void)
{
    if (s_map && !lv_obj_has_flag(s_map, LV_OBJ_FLAG_HIDDEN) && maptiles_rev() != s_rev) {
        s_rev = maptiles_rev();
        lv_obj_invalidate(s_map);
    }
}
