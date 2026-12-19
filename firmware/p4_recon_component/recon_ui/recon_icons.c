/*
 * recon_icons.c  --  animated vector icons for the Recon page.  See header.
 * Receive/decode-only UI dressing; draws nothing to any radio.
 */
#include "recon_icons.h"
#include "esp_heap_caps.h"
#include <math.h>
#include <string.h>

#define IC_BG     lv_color_hex(0x0B0C09)
#define IC_GREEN  lv_color_hex(0x27d07a)
#define IC_DGREEN lv_color_hex(0x0d5a38)
#define IC_YELLOW lv_color_hex(0xE8C21E)
#define IC_RED    lv_color_hex(0xff4040)
#define IC_CYAN   lv_color_hex(0x35d7d7)
#define IC_TEAL2  lv_color_hex(0x1d7d60)

#define MAX_ICONS 12

typedef struct {
    lv_obj_t    *cv;
    recon_icon_t type;
    lv_color_t  *buf;
    int          sz;
} icon_t;

static icon_t  g[MAX_ICONS];
static int     g_n;

/* ---- primitive helpers (all filled/solid where it matters) --------------- */
static void fdisc(lv_layer_t *L, int x, int y, int r, lv_color_t c, lv_opa_t o)
{
    if (r < 1) r = 1;
    lv_draw_rect_dsc_t d; lv_draw_rect_dsc_init(&d);
    d.bg_color = c; d.bg_opa = o; d.radius = LV_RADIUS_CIRCLE;
    lv_area_t a = { x - r, y - r, x + r, y + r };
    lv_draw_rect(L, &d, &a);
}
static void frect(lv_layer_t *L, int x0, int y0, int x1, int y1, int rad,
                  lv_color_t c, lv_color_t border, int bw)
{
    lv_draw_rect_dsc_t d; lv_draw_rect_dsc_init(&d);
    d.bg_color = c; d.bg_opa = LV_OPA_COVER; d.radius = rad;
    d.border_color = border; d.border_width = bw;
    d.border_opa = bw ? LV_OPA_COVER : LV_OPA_TRANSP;
    lv_area_t a = { x0, y0, x1, y1 };
    lv_draw_rect(L, &d, &a);
}
static void ring(lv_layer_t *L, int x, int y, int r, int w, int a0, int a1,
                 lv_color_t c, lv_opa_t o)
{
    if (r < 1) return;
    lv_draw_arc_dsc_t d; lv_draw_arc_dsc_init(&d);
    d.color = c; d.width = w; d.center.x = x; d.center.y = y; d.radius = r;
    d.start_angle = a0; d.end_angle = a1; d.opa = o;
    lv_draw_arc(L, &d);
}
static void seg(lv_layer_t *L, int x1, int y1, int x2, int y2, int w,
                lv_color_t c, lv_opa_t o)
{
    lv_draw_line_dsc_t d; lv_draw_line_dsc_init(&d);
    d.color = c; d.width = w; d.opa = o;
    d.p1.x = x1; d.p1.y = y1; d.p2.x = x2; d.p2.y = y2;
    lv_draw_line(L, &d);
}

/* ---- per-type drawing (coords scaled from sz) --------------------------- */
static void draw_sys(lv_layer_t *L, int sz, uint32_t f)
{
    int c = sz / 2;
    float b = 0.5f + 0.5f * sinf(f * 0.30f);
    ring(L, c, c, (int)(sz * 0.42f), 2, 0, 360, IC_TEAL2, (lv_opa_t)(60 + 150 * b));
    ring(L, c, c, (int)(sz * 0.26f), 2, 0, 360, IC_GREEN, (lv_opa_t)(60 + 150 * (1.0f - b)));
    fdisc(L, c, c, (int)(sz * 0.09f), IC_GREEN, LV_OPA_COVER);
}

static void draw_wifi(lv_layer_t *L, int sz, uint32_t f)
{
    int cx = sz / 2, cy = (int)(sz * 0.72f);
    fdisc(L, cx, cy, (int)(sz * 0.07f), IC_GREEN, LV_OPA_COVER);
    /* three nested arcs opening up; LVGL arc: 270deg = top, so span 225..315 */
    for (int k = 1; k <= 3; k++) {
        int r = (int)(sz * (0.15f + 0.145f * k));
        float ph = 0.5f + 0.5f * sinf(f * 0.35f - k * 0.9f);
        lv_opa_t o = (lv_opa_t)(40 + 200 * ph);
        ring(L, cx, cy, r, 2, 225, 315, IC_GREEN, o);
    }
}

static void draw_ble(lv_layer_t *L, int sz, uint32_t f)
{
    int c = sz / 2;
    /* expanding ping ring */
    float ph = fmodf(f * 0.06f, 1.0f);
    ring(L, c, c, (int)(ph * sz * 0.46f), 2, 0, 360, IC_TEAL2,
         (lv_opa_t)(LV_OPA_COVER * (1.0f - ph)));
    /* bluetooth glyph */
    int top = (int)(sz * 0.18f), bot = (int)(sz * 0.82f);
    int q1 = (int)(sz * 0.37f), q3 = (int)(sz * 0.63f), mid = c;
    int cR = c + (int)(sz * 0.22f), cL = c - (int)(sz * 0.22f);
    seg(L, c,  top, c,  bot, 2, IC_CYAN, LV_OPA_COVER);
    seg(L, c,  top, cR, q1,  2, IC_CYAN, LV_OPA_COVER);
    seg(L, cR, q1,  cL, mid, 2, IC_CYAN, LV_OPA_COVER);
    seg(L, cL, mid, cR, q3,  2, IC_CYAN, LV_OPA_COVER);
    seg(L, cR, q3,  c,  bot, 2, IC_CYAN, LV_OPA_COVER);
}

static void draw_drone(lv_layer_t *L, int sz, uint32_t f)
{
    int c = sz / 2;
    int bob = (int)(1.5f * sinf(f * 0.40f));
    int cy = c + bob;
    int arm = (int)(sz * 0.30f);
    int hub[4][2] = { { c - arm, cy - arm }, { c + arm, cy - arm },
                      { c - arm, cy + arm }, { c + arm, cy + arm } };
    for (int i = 0; i < 4; i++)
        seg(L, c, cy, hub[i][0], hub[i][1], 2, IC_GREEN, LV_OPA_COVER);
    /* solid body */
    int bw = (int)(sz * 0.19f), bh = (int)(sz * 0.14f);
    frect(L, c - bw, cy - bh, c + bw, cy + bh, 2, IC_DGREEN, IC_GREEN, 1);
    fdisc(L, c, cy, (int)(sz * 0.05f), IC_CYAN, LV_OPA_COVER);
    /* solid rotor discs + spinning blade bars */
    int rr = (int)(sz * 0.11f); if (rr < 2) rr = 2;
    for (int i = 0; i < 4; i++) {
        fdisc(L, hub[i][0], hub[i][1], rr, IC_DGREEN, LV_OPA_COVER);
        ring(L, hub[i][0], hub[i][1], rr, 1, 0, 360, IC_YELLOW, LV_OPA_COVER);
        float ang = f * 0.9f + i * 1.2f;
        int bx = (int)(rr * cosf(ang)), by = (int)(rr * sinf(ang));
        seg(L, hub[i][0] - bx, hub[i][1] - by, hub[i][0] + bx, hub[i][1] + by,
            1, IC_YELLOW, LV_OPA_COVER);
    }
}

static void draw_cam(lv_layer_t *L, int sz, uint32_t f)
{
    /* body + mount */
    frect(L, (int)(sz * 0.14f), (int)(sz * 0.30f),
             (int)(sz * 0.74f), (int)(sz * 0.78f), 2, IC_DGREEN, IC_CYAN, 1);
    frect(L, (int)(sz * 0.74f), (int)(sz * 0.44f),
             (int)(sz * 0.90f), (int)(sz * 0.64f), 1, IC_TEAL2, IC_TEAL2, 0);
    int lx = (int)(sz * 0.40f), ly = (int)(sz * 0.54f);
    fdisc(L, lx, ly, (int)(sz * 0.17f), IC_BG, LV_OPA_COVER);
    ring(L, lx, ly, (int)(sz * 0.17f), 2, 0, 360, IC_CYAN, LV_OPA_COVER);
    /* pulsing iris */
    float b = 0.5f + 0.5f * sinf(f * 0.33f);
    ring(L, lx, ly, (int)(sz * (0.06f + 0.05f * b)), 2, 0, 360, IC_YELLOW, LV_OPA_COVER);
    /* rotating scan line in the lens */
    float ang = f * 0.25f;
    seg(L, lx, ly, lx + (int)(sz * 0.14f * cosf(ang)), ly + (int)(sz * 0.14f * sinf(ang)),
        1, IC_GREEN, LV_OPA_COVER);
    /* blinking REC dot */
    if ((f / 5) & 1)
        fdisc(L, (int)(sz * 0.64f), (int)(sz * 0.24f), (int)(sz * 0.05f), IC_RED, LV_OPA_COVER);
}

/* ---- public ------------------------------------------------------------- */
lv_obj_t *recon_icon_create(lv_obj_t *parent, recon_icon_t type, int sz)
{
    lv_obj_t *cv = lv_canvas_create(parent);
    lv_obj_set_size(cv, sz, sz);
    size_t bytes = (size_t)sz * sz * 2;
    lv_color_t *buf = heap_caps_malloc(bytes + 64, MALLOC_CAP_SPIRAM);
    if (!buf) buf = heap_caps_malloc(bytes + 64, MALLOC_CAP_8BIT);
    if (buf) {
        lv_canvas_set_buffer(cv, buf, sz, sz, LV_COLOR_FORMAT_RGB565);
        lv_canvas_fill_bg(cv, IC_BG, LV_OPA_COVER);
    }
    if (g_n < MAX_ICONS) {
        g[g_n].cv = cv; g[g_n].type = type; g[g_n].buf = buf; g[g_n].sz = sz;
        g_n++;
    }
    return cv;
}

void recon_icons_tick(uint32_t f)
{
    for (int i = 0; i < g_n; i++) {
        if (!g[i].buf) continue;
        lv_canvas_fill_bg(g[i].cv, IC_BG, LV_OPA_COVER);
        lv_layer_t L; lv_canvas_init_layer(g[i].cv, &L);
        switch (g[i].type) {
            case RECON_ICON_SYS:   draw_sys(&L, g[i].sz, f);   break;
            case RECON_ICON_WIFI:  draw_wifi(&L, g[i].sz, f);  break;
            case RECON_ICON_BLE:   draw_ble(&L, g[i].sz, f);   break;
            case RECON_ICON_DRONE: draw_drone(&L, g[i].sz, f); break;
            case RECON_ICON_CAM:   draw_cam(&L, g[i].sz, f);   break;
            default: break;
        }
        lv_canvas_finish_layer(g[i].cv, &L);
        lv_obj_invalidate(g[i].cv);
    }
}

void recon_icons_reset(void)
{
    for (int i = 0; i < g_n; i++)
        if (g[i].buf) heap_caps_free(g[i].buf);
    memset(g, 0, sizeof(g));
    g_n = 0;
}
