/* Cyberdeck look: black + circuit traces, hazard stripes, stencil type */
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "ui.h"
#include "sfx.h"

static const char *TAG = "theme";

extern const uint8_t stencil_ttf_start[] asm("_binary_stencil_ttf_start");
extern const uint8_t stencil_ttf_end[]   asm("_binary_stencil_ttf_end");
extern const uint8_t wallpaper_start[]   asm("_binary_wallpaper_rgb565_start");

#define WALL_W 800
#define WALL_H 480

const lv_font_t *FONT_STENCIL_S;
const lv_font_t *FONT_STENCIL_M;
const lv_font_t *FONT_STENCIL_XL;

static lv_image_dsc_t s_wall_dsc;
static lv_image_dsc_t s_stripe_dsc;
#define STRIPE 40
static uint16_t s_stripe_px[STRIPE * STRIPE];

static lv_style_t st_panel, st_btn, st_btn_pr, st_btn_red, st_list, st_list_btn;

static const lv_font_t *make_stencil(int px, const lv_font_t *fallback)
{
#if LV_USE_TINY_TTF
    lv_font_t *f = lv_tiny_ttf_create_data(stencil_ttf_start, stencil_ttf_end - stencil_ttf_start, px);
    if (f) {
        f->fallback = fallback;     /* LV_SYMBOL icons come from Montserrat */
        return f;
    }
#endif
    ESP_LOGW(TAG, "stencil font unavailable, using Montserrat");
    return fallback;
}

static uint16_t rgb565(lv_color_t c)
{
    return (uint16_t)(((c.red >> 3) << 11) | ((c.green >> 2) << 5) | (c.blue >> 3));
}

void ui_theme_init(void)
{
    FONT_STENCIL_S  = make_stencil(26, &lv_font_montserrat_24);
    FONT_STENCIL_M  = make_stencil(40, &lv_font_montserrat_40);
    FONT_STENCIL_XL = make_stencil(100, &lv_font_montserrat_48);

    /* hazard stripe tile (45 degree, yellow / black) */
    uint16_t y = rgb565(COL_YELLOW), k = rgb565(lv_color_hex(0x111108));
    for (int py = 0; py < STRIPE; py++) {
        for (int px = 0; px < STRIPE; px++) {
            int d = (px + py) % STRIPE;
            s_stripe_px[py * STRIPE + px] = d < STRIPE / 2 ? y : k;
        }
    }
    s_stripe_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_stripe_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s_stripe_dsc.header.w = STRIPE;
    s_stripe_dsc.header.h = STRIPE;
    s_stripe_dsc.header.stride = STRIPE * 2;
    s_stripe_dsc.data = (const uint8_t *)s_stripe_px;
    s_stripe_dsc.data_size = sizeof(s_stripe_px);

    s_wall_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_wall_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s_wall_dsc.header.w = WALL_W;
    s_wall_dsc.header.h = WALL_H;
    s_wall_dsc.header.stride = WALL_W * 2;
    s_wall_dsc.data = wallpaper_start;
    s_wall_dsc.data_size = WALL_W * WALL_H * 2;

    lv_style_init(&st_panel);
    lv_style_set_bg_color(&st_panel, COL_PANEL);
    lv_style_set_bg_opa(&st_panel, LV_OPA_80);
    lv_style_set_border_width(&st_panel, 2);
    lv_style_set_border_color(&st_panel, COL_YELLOW_DK);
    lv_style_set_border_width(&st_panel, 1);
    lv_style_set_radius(&st_panel, 4);
    lv_style_set_pad_all(&st_panel, 8);
    lv_style_set_pad_row(&st_panel, 6);
    lv_style_set_pad_column(&st_panel, 6);
    lv_style_set_text_color(&st_panel, COL_TEXT);

    lv_style_init(&st_btn);
    lv_style_set_bg_color(&st_btn, COL_YELLOW);
    lv_style_set_bg_opa(&st_btn, LV_OPA_COVER);
    lv_style_set_text_color(&st_btn, COL_BLACK);
    lv_style_set_radius(&st_btn, 3);
    lv_style_set_shadow_width(&st_btn, 0);
    lv_style_set_border_width(&st_btn, 0);
    lv_style_set_pad_hor(&st_btn, 16);
    lv_style_set_pad_ver(&st_btn, 10);
    lv_style_set_min_height(&st_btn, BTN_H);
    lv_style_set_min_width(&st_btn, BTN_H);
    lv_style_set_text_font(&st_btn, FONT_BODY);

    lv_style_init(&st_btn_pr);
    lv_style_set_bg_color(&st_btn_pr, COL_TEXT);

    lv_style_init(&st_btn_red);
    lv_style_set_bg_color(&st_btn_red, COL_RED);
    lv_style_set_text_color(&st_btn_red, COL_TEXT);

    lv_style_init(&st_list);
    lv_style_set_bg_color(&st_list, COL_BG);
    lv_style_set_bg_opa(&st_list, LV_OPA_70);
    lv_style_set_border_width(&st_list, 0);
    lv_style_set_pad_all(&st_list, 2);
    lv_style_set_pad_row(&st_list, 2);
    lv_style_set_radius(&st_list, 0);

    lv_style_init(&st_list_btn);
    lv_style_set_bg_color(&st_list_btn, COL_PANEL2);
    lv_style_set_bg_opa(&st_list_btn, LV_OPA_COVER);
    lv_style_set_text_color(&st_list_btn, COL_TEXT);
    lv_style_set_border_side(&st_list_btn, LV_BORDER_SIDE_LEFT);
    lv_style_set_border_color(&st_list_btn, COL_YELLOW);
    lv_style_set_border_width(&st_list_btn, 3);
    lv_style_set_pad_ver(&st_list_btn, 12);
    lv_style_set_border_width(&st_list_btn, 5);
    lv_style_set_text_font(&st_list_btn, FONT_BODY);
    lv_style_set_radius(&st_list_btn, 0);
}

const lv_image_dsc_t *ui_wallpaper(void)
{
    return &s_wall_dsc;
}

void ui_hazard(lv_obj_t *obj)
{
    lv_obj_set_style_bg_image_src(obj, &s_stripe_dsc, 0);
    lv_obj_set_style_bg_image_tiled(obj, true, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(obj, COL_YELLOW, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 0, 0);
}

/* deterministic PRNG so the board looks the same every boot */
static uint32_t s_seed = 0xC0FFEE;
static int rnd(int n)
{
    s_seed = s_seed * 1103515245u + 12345u;
    return (int)((s_seed >> 8) % (uint32_t)n);
}

lv_obj_t *ui_circuit_background(lv_obj_t *parent, int32_t w, int32_t h)
{
    size_t sz = LV_CANVAS_BUF_SIZE(w, h, 16, LV_DRAW_BUF_STRIDE_ALIGN);
    void *buf = heap_caps_malloc(sz, MALLOC_CAP_SPIRAM);
    lv_obj_t *cv = lv_canvas_create(parent);
    if (!buf) {
        lv_obj_set_size(cv, w, h);
        return cv;
    }
    lv_canvas_set_buffer(cv, buf, w, h, LV_COLOR_FORMAT_RGB565);
    lv_canvas_fill_bg(cv, COL_BG, LV_OPA_COVER);

    lv_layer_t layer;
    lv_canvas_init_layer(cv, &layer);

    lv_draw_line_dsc_t ld;
    lv_draw_line_dsc_init(&ld);
    ld.color = COL_TRACE;
    ld.width = 2;
    ld.round_start = 1;
    ld.round_end = 1;

    lv_draw_arc_dsc_t ad;
    lv_draw_arc_dsc_init(&ad);
    ad.color = COL_TRACE;
    ad.width = 2;
    ad.start_angle = 0;
    ad.end_angle = 360;
    ad.radius = 4;

    for (int t = 0; t < 46; t++) {
        int x = rnd(w), yy = rnd(h);
        int segs = 2 + rnd(3);
        ad.center.x = x;
        ad.center.y = yy;
        lv_draw_arc(&layer, &ad);
        for (int s = 0; s < segs; s++) {
            int len = 30 + rnd(120);
            int dir = rnd(4);   /* 0 horizontal, 1 vertical, 2/3 diagonal */
            int sign = rnd(2) ? 1 : -1;
            int nx = x, ny = yy;
            if (dir == 0) {
                nx += sign * len;
            } else if (dir == 1) {
                ny += sign * len;
            } else {
                nx += sign * len * 7 / 10;
                ny += (dir == 2 ? 1 : -1) * len * 7 / 10;
            }
            ld.p1.x = x;
            ld.p1.y = yy;
            ld.p2.x = nx;
            ld.p2.y = ny;
            lv_draw_line(&layer, &ld);
            x = nx;
            yy = ny;
        }
        ad.center.x = x;
        ad.center.y = yy;
        lv_draw_arc(&layer, &ad);
    }
    lv_canvas_finish_layer(cv, &layer);
    lv_obj_remove_flag(cv, LV_OBJ_FLAG_CLICKABLE);
    return cv;
}

lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_label_set_text(l, text ? text : "");
    return l;
}

lv_obj_t *ui_panel(lv_obj_t *parent, const char *title, lv_obj_t **content)
{
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_remove_style_all(p);
    lv_obj_add_style(p, &st_panel, 0);
    lv_obj_set_flex_flow(p, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    if (title) {
        lv_obj_t *hdr = lv_obj_create(p);
        lv_obj_remove_style_all(hdr);
        lv_obj_set_size(hdr, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(hdr, 8, 0);
        lv_obj_t *bar = lv_obj_create(hdr);
        lv_obj_set_size(bar, 22, 22);
        ui_hazard(bar);
        ui_label(hdr, FONT_STENCIL_S, COL_RED, title);
    }
    if (content) {
        *content = p;
    }
    return p;
}

lv_obj_t *ui_btn(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *user)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_add_style(b, &st_btn, 0);
    lv_obj_add_style(b, &st_btn_pr, LV_STATE_PRESSED);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    if (cb) {
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);
    }
    lv_obj_add_event_cb(b, ui_sfx_tap_cb, LV_EVENT_PRESSED, NULL);
    return b;
}

lv_obj_t *ui_btn_red(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *user)
{
    lv_obj_t *b = ui_btn(parent, text, cb, user);
    lv_obj_add_style(b, &st_btn_red, 0);
    lv_obj_add_style(b, &st_btn_pr, LV_STATE_PRESSED);
    return b;
}

lv_obj_t *ui_kv(lv_obj_t *parent, const char *key, lv_obj_t **value_out)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    ui_label(row, FONT_SMALL, COL_DIM, key);
    lv_obj_t *v = ui_label(row, FONT_BODY, COL_TEXT, "--");
    if (value_out) {
        *value_out = v;
    }
    return row;
}

void ui_style_list(lv_obj_t *list)
{
    lv_obj_add_style(list, &st_list, 0);
}

void ui_sfx_tap_cb(lv_event_t *e)
{
    sfx_play(SFX_TAP);
}

void ui_style_list_btn(lv_obj_t *btn)
{
    lv_obj_add_style(btn, &st_list_btn, 0);
    lv_obj_add_event_cb(btn, ui_sfx_tap_cb, LV_EVENT_PRESSED, NULL);
}

void ui_style_dropdown(lv_obj_t *dd)
{
    lv_obj_set_style_bg_color(dd, COL_PANEL2, 0);
    lv_obj_set_style_text_color(dd, COL_TEXT, 0);
    lv_obj_set_style_border_color(dd, COL_YELLOW_DK, 0);
    lv_obj_set_style_radius(dd, 3, 0);
    lv_obj_t *list = lv_dropdown_get_list(dd);
    lv_obj_set_style_bg_color(list, COL_PANEL2, 0);
    lv_obj_set_style_text_color(list, COL_TEXT, 0);
    lv_obj_set_style_bg_color(list, COL_YELLOW, LV_PART_SELECTED | LV_STATE_CHECKED);
    lv_obj_add_event_cb(dd, ui_sfx_tap_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_set_style_text_color(list, COL_BLACK, LV_PART_SELECTED | LV_STATE_CHECKED);
    lv_obj_set_style_max_height(list, 300, 0);
    lv_obj_set_style_text_font(list, FONT_BODY, 0);
    lv_obj_set_style_pad_ver(dd, 12, 0);
}
