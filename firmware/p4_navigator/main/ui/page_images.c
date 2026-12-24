/* FILES: SD card file manager - browse folders, view images / text / hex, play audio, delete */
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "jpeg_decoder.h"
#include "imgdec.h"
#include "pdftext.h"
#include "usbdrive.h"
#include "sfx.h"
#include "bsp_board_extra.h"
#include "app_config.h"
#include "storage.h"
#include "music.h"
#include "ui.h"
#include "src/misc/cache/instance/lv_image_cache.h"

#define MAX_ENTRIES 300
#define TEXT_MAX    60000

typedef enum { FT_DIR, FT_IMAGE, FT_GIF, FT_TEXT, FT_MD, FT_PDF, FT_AUDIO, FT_OTHER } ftype_t;
typedef struct {
    char    name[64];
    ftype_t type;
    uint32_t size;
} entry_t;

static entry_t *s_ent;
static int s_n, s_sel = -1;
static char s_dir[160] = SD_ROOT;
static bool s_scanned;
static lv_obj_t *l_path, *f_list, *pv, *l_info, *b_open, *b_del, *b_mount;
static char s_lvpath[200];
static void jpeg_release(void);
static void jpeg_poll(lv_timer_t *t);

static const char *ext(const char *n)
{
    const char *e = strrchr(n, '.');
    return e ? e : "";
}

static ftype_t classify(const char *n)
{
    const char *e = ext(n);
    static const char *img[] = {".jpg", ".jpeg", ".png", ".bmp"};
    static const char *txt[] = {".txt", ".md", ".csv", ".log", ".json", ".gpx", ".nmea", ".ini", ".cfg", ".conf",
                                ".c", ".h", ".py", ".sh", ".xml", ".html", ".yaml", ".yml", ".kml"
                               };
    static const char *aud[] = {".mp3", ".wav"};
    for (size_t i = 0; i < sizeof(img) / sizeof(img[0]); i++) {
        if (!strcasecmp(e, img[i])) {
            return FT_IMAGE;
        }
    }
    if (!strcasecmp(e, ".gif")) {
        return FT_GIF;
    }
    if (!strcasecmp(e, ".md") || !strcasecmp(e, ".markdown")) {
        return FT_MD;
    }
    if (!strcasecmp(e, ".pdf")) {
        return FT_PDF;
    }
    for (size_t i = 0; i < sizeof(txt) / sizeof(txt[0]); i++) {
        if (!strcasecmp(e, txt[i])) {
            return FT_TEXT;
        }
    }
    for (size_t i = 0; i < sizeof(aud) / sizeof(aud[0]); i++) {
        if (!strcasecmp(e, aud[i])) {
            return FT_AUDIO;
        }
    }
    return FT_OTHER;
}

static const char *icon(ftype_t t)
{
    switch (t) {
    case FT_DIR:   return LV_SYMBOL_DIRECTORY;
    case FT_IMAGE:
    case FT_GIF:   return LV_SYMBOL_IMAGE;
    case FT_AUDIO: return LV_SYMBOL_AUDIO;
    case FT_MD:
    case FT_PDF:   return LV_SYMBOL_EDIT;
    default:       return LV_SYMBOL_FILE;
    }
}

static void fmt_size(char *b, int len, uint32_t s)
{
    if (s < 1024) {
        snprintf(b, len, "%lu B", (unsigned long)s);
    } else if (s < 1024 * 1024) {
        snprintf(b, len, "%.1f KB", s / 1024.0);
    } else {
        snprintf(b, len, "%.1f MB", s / 1048576.0);
    }
}

static int cmp_ent(const void *a, const void *b)
{
    const entry_t *x = a, *y = b;
    if ((x->type == FT_DIR) != (y->type == FT_DIR)) {
        return x->type == FT_DIR ? -1 : 1;
    }
    return strcasecmp(x->name, y->name);
}

static void full_path(char *out, int len, const char *name)
{
    snprintf(out, len, "%s/%s", s_dir, name);
}

/* ------------------------------------------------------------------ preview */
static void clear_preview(void)
{
    jpeg_release();
    lv_obj_clean(pv);
    lv_image_cache_drop(NULL);
}

/* ---- background JPEG decode (scaled by 1/2..1/8 while decoding) ---- */
static volatile int s_jstate;          /* 0 idle, 1 busy, 2 done, 3 failed */
static char s_jpath[200];
static uint8_t *s_jpix;                /* decoded RGB565 */
static uint16_t s_jw, s_jh;
static lv_image_dsc_t s_jdsc;
static lv_obj_t *s_jimg, *s_jwait, *s_full;
static lv_timer_t *s_jtimer;

static TaskHandle_t s_jworker;
static char s_jerr[96];
static volatile int s_jkind;           /* 0 image, 1 pdf */
static int s_pdf_pages;
static ftype_t s_doc_type;
static lv_obj_t *s_jdoc;               /* container waiting for PDF text */
static void render_doc(lv_obj_t *parent, const char *text, ftype_t t, bool big);

static void jpeg_job(void)
{
    uint8_t *in = NULL, *out = NULL;
    long len = 0;
    s_jerr[0] = 0;
    FILE *f = fopen(s_jpath, "rb");
    if (!f) {
        snprintf(s_jerr, sizeof(s_jerr), "cannot open file");
        goto fail;
    }
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len <= 0 || len > 16 * 1024 * 1024) {
        fclose(f);
        goto fail;
    }
    in = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    if (!in || fread(in, 1, len, f) != (size_t)len) {
        fclose(f);
        snprintf(s_jerr, sizeof(s_jerr), "read failed (%ld bytes)", len);
        goto fail;
    }
    fclose(f);
    {
        const char *x = strrchr(s_jpath, '.');
        bool is_jpg = x && (!strcasecmp(x, ".jpg") || !strcasecmp(x, ".jpeg"));
        if (!is_jpg) {
            goto fallback;
        }
    }
    esp_jpeg_image_cfg_t cfg = {
        .indata = in, .indata_size = len,
        .out_format = JPEG_IMAGE_FORMAT_RGB565, .out_scale = JPEG_IMAGE_SCALE_0,
    };
    esp_jpeg_image_output_t info;
    if (esp_jpeg_get_image_info(&cfg, &info) != ESP_OK) {
        goto fallback;
    }
    /* smallest decode that still fills the 772x452 screen area */
    int sc = 0;
    while (sc < 3 && (info.width >> (sc + 1)) >= 772 && (info.height >> (sc + 1)) >= 452) {
        sc++;
    }
    while (sc < 3 && (size_t)(info.width >> sc) * (info.height >> sc) * 2 > 4 * 1024 * 1024) {
        sc++;
    }
    cfg.out_scale = (esp_jpeg_image_scale_t)sc;
    size_t ow = info.width >> sc, oh = info.height >> sc;
    out = heap_caps_malloc(ow * oh * 2 + 64, MALLOC_CAP_SPIRAM);
    if (!out) {
        goto fail;
    }
    cfg.outbuf = out;
    cfg.outbuf_size = ow * oh * 2 + 64;
    esp_jpeg_image_output_t res;
    if (esp_jpeg_decode(&cfg, &res) != ESP_OK) {
        free(out);
        out = NULL;
        goto fallback;
    }
    free(in);
    s_jpix = out;
    s_jw = res.width;
    s_jh = res.height;
    s_jstate = 2;
    return;
fallback:
    /* progressive JPEG / PNG / BMP: full decoder + downscale */
    {
        uint8_t *px = NULL;
        uint16_t w = 0, h = 0;
        if (in && imgdec_load_fit(in, len, 772, 452, &px, &w, &h)) {
            free(in);
            s_jpix = px;
            s_jw = w;
            s_jh = h;
            s_jstate = 2;
            return;
        }
    }
    if (in && !s_jerr[0]) {
        snprintf(s_jerr, sizeof(s_jerr), "not decodable - header %02X %02X %02X %02X (%s)", in[0], in[1], in[2], in[3],
                 (in[0] == 0xFF && in[1] == 0xD8) ? "JPEG" : (in[4] == 'f' && in[5] == 't' && in[6] == 'y' && in[7] == 'p') ? "HEIC/MP4" :
                 (in[0] == 0x89 && in[1] == 'P') ? "PNG" : "unknown");
    }
fail:
    free(in);
    free(out);
    s_jstate = 3;
}

/* one decoder task for the whole session (created at boot while RAM is plentiful) */
static char *s_text;
static void pdf_job(void)
{
    s_jerr[0] = 0;
    FILE *f = fopen(s_jpath, "rb");
    if (!f) {
        snprintf(s_jerr, sizeof(s_jerr), "cannot open file");
        s_jstate = 3;
        return;
    }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *in = (len > 0 && len < 24 * 1024 * 1024) ? heap_caps_malloc(len, MALLOC_CAP_SPIRAM) : NULL;
    if (!in || fread(in, 1, len, f) != (size_t)len) {
        fclose(f);
        free(in);
        snprintf(s_jerr, sizeof(s_jerr), "file too big or unreadable");
        s_jstate = 3;
        return;
    }
    fclose(f);
    if (!s_text) {
        s_text = heap_caps_malloc(TEXT_MAX + 64, MALLOC_CAP_SPIRAM);
    }
    bool ok = s_text && pdf_extract_text(in, len, s_text, TEXT_MAX, &s_pdf_pages);
    free(in);
    if (!ok) {
        snprintf(s_jerr, sizeof(s_jerr), "no readable text (scanned or image-only PDF)");
        s_jstate = 3;
        return;
    }
    s_jstate = 2;
}

static void jpeg_worker(void *arg)
{
    while (1) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (s_jkind == 1) {
            pdf_job();
        } else {
            jpeg_job();
        }
    }
}

/* scale an image object so the picture fills its box (keeps aspect ratio) */
static void fit_image(lv_obj_t *img, int box_w, int box_h)
{
    if (!s_jw || !s_jh) {
        return;
    }
    int sx = box_w * 256 / s_jw, sy = box_h * 256 / s_jh;
    int sc = sx < sy ? sx : sy;
    lv_image_set_inner_align(img, LV_IMAGE_ALIGN_CENTER);
    lv_image_set_scale(img, sc);
}

static void full_close_cb(lv_event_t *e)
{
    sfx_play(SFX_EXIT);
    lv_obj_delete(s_full);
    s_full = NULL;
}

static void img_tap_cb(lv_event_t *e)
{
    if (s_full || !s_jpix) {
        return;
    }
    sfx_play(SFX_SWIPE);
    s_full = ui_fullscreen();
    lv_obj_set_style_bg_color(s_full, COL_BLACK, 0);
    lv_obj_t *im = lv_image_create(s_full);
    lv_obj_set_size(im, LV_PCT(100), LV_PCT(100));
    lv_image_set_src(im, &s_jdsc);
    fit_image(im, SCR_W - 28, SCR_H - 28);
    lv_obj_add_flag(im, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(im, full_close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *h = ui_label(s_full, FONT_SMALL, COL_DIM, "tap to close");
    lv_obj_align(h, LV_ALIGN_BOTTOM_MID, 0, -4);
}

static void jpeg_poll(lv_timer_t *t)
{
    if (s_jstate == 1) {
        return;
    }
    lv_timer_pause(t);
    if (s_jkind == 1) {                /* PDF text ready */
        if (s_jdoc) {
            if (s_jstate == 2) {
                lv_label_set_text_fmt(l_info, "%s   %d page%s (text only)", s_ent[s_sel].name, s_pdf_pages, s_pdf_pages == 1 ? "" : "s");
                render_doc(s_jdoc, s_text, FT_PDF, false);
                lv_obj_remove_flag(b_open, LV_OBJ_FLAG_HIDDEN);
            } else {
                ui_label(s_jdoc, FONT_BODY, COL_RED, s_jerr);
            }
            if (s_jwait) {
                lv_obj_add_flag(s_jwait, LV_OBJ_FLAG_HIDDEN);
            }
        }
        return;
    }
    if (!s_jimg) {
        return;
    }
    if (s_jstate == 2) {
        memset(&s_jdsc, 0, sizeof(s_jdsc));
        s_jdsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        s_jdsc.header.cf = LV_COLOR_FORMAT_RGB565;
        s_jdsc.header.w = s_jw;
        s_jdsc.header.h = s_jh;
        s_jdsc.header.stride = s_jw * 2;
        s_jdsc.data = s_jpix;
        s_jdsc.data_size = s_jw * s_jh * 2;
        lv_image_set_src(s_jimg, &s_jdsc);
        lv_obj_update_layout(pv);
        fit_image(s_jimg, lv_obj_get_content_width(pv), lv_obj_get_content_height(pv));
        if (s_jwait) {
            lv_obj_add_flag(s_jwait, LV_OBJ_FLAG_HIDDEN);
        }
    } else if (s_jwait) {
        lv_label_set_text_fmt(s_jwait, "Cannot show image:\n%s", s_jerr);
    }
}

static void jpeg_release(void)
{
    if (s_full) {
        lv_obj_delete(s_full);
        s_full = NULL;
    }
    s_jimg = NULL;
    s_jwait = NULL;
    s_jdoc = NULL;
    while (s_jstate == 1) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (s_jpix) {
        free(s_jpix);
        s_jpix = NULL;
    }
    s_jstate = 0;
}

static void show_jpeg(const char *fp)
{
    s_jimg = lv_image_create(pv);
    lv_obj_set_size(s_jimg, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(s_jimg, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_jimg, img_tap_cb, LV_EVENT_CLICKED, NULL);
    s_jwait = ui_label(pv, FONT_MED, COL_YELLOW, LV_SYMBOL_REFRESH " LOADING...");
    lv_obj_center(s_jwait);
    snprintf(s_jpath, sizeof(s_jpath), "%s", fp);
    s_jkind = 0;
    s_jstate = 1;
    if (s_jworker) {
        xTaskNotifyGive(s_jworker);
    } else {
        snprintf(s_jerr, sizeof(s_jerr), "decoder task not running");
        s_jstate = 3;
    }
    if (!s_jtimer) {
        s_jtimer = lv_timer_create(jpeg_poll, 60, NULL);
    }
    lv_timer_resume(s_jtimer);
}

static void show_image(const entry_t *e)
{
    char fp[200];
    full_path(fp, sizeof(fp), e->name);
    const char *x = ext(e->name);
    if (e->type == FT_IMAGE) {         /* jpg / png / bmp: decoded off the UI thread */
        show_jpeg(fp);
        return;
    }
    snprintf(s_lvpath, sizeof(s_lvpath), "S:%s", fp + strlen(SD_ROOT));   /* "S:" maps to /sdcard */
#if LV_USE_GIF
    if (e->type == FT_GIF) {
        lv_obj_t *g = lv_gif_create(pv);
        lv_gif_set_src(g, s_lvpath);
        lv_obj_center(g);
        return;
    }
#endif
    lv_obj_t *img = lv_image_create(pv);
    lv_obj_set_size(img, LV_PCT(100), LV_PCT(100));
    lv_image_set_inner_align(img, LV_IMAGE_ALIGN_CONTAIN);
    lv_image_set_src(img, s_lvpath);
}

/* inline markdown: **bold** -> yellow, `code` -> green */
static void md_inline(lv_obj_t *parent, const char *t, const lv_font_t *font, lv_color_t col)
{
    lv_obj_t *sg = lv_spangroup_create(parent);
    lv_obj_set_width(sg, LV_PCT(100));
    lv_obj_set_style_text_font(sg, font, 0);
    lv_obj_set_style_text_color(sg, col, 0);
    char seg[512];
    int n = 0, mode = 0;                   /* 0 plain, 1 bold, 2 code */
    for (const char *p = t;; p++) {
        bool flush = !*p || (p[0] == '*' && p[1] == '*') || *p == '`';
        if (flush && n) {
            seg[n] = 0;
            lv_span_t *sp = lv_spangroup_add_span(sg);
            lv_span_set_text(sp, seg);
            if (mode == 1) {
                lv_style_set_text_color(lv_span_get_style(sp), COL_YELLOW);
            } else if (mode == 2) {
                lv_style_set_text_color(lv_span_get_style(sp), COL_GREEN);
            }
            n = 0;
        }
        if (!*p) {
            break;
        }
        if (p[0] == '*' && p[1] == '*') {
            mode = mode == 1 ? 0 : 1;
            p++;
            continue;
        }
        if (*p == '`') {
            mode = mode == 2 ? 0 : 2;
            continue;
        }
        if (n < (int)sizeof(seg) - 1) {
            seg[n++] = *p;
        }
    }
    lv_spangroup_refresh(sg);
}

static void render_doc(lv_obj_t *parent, const char *text, ftype_t t, bool big)
{
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_set_size(box, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_pad_all(box, big ? 16 : 8, 0);
    lv_obj_set_style_pad_row(box, 4, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(box, LV_DIR_VER);
    const lv_font_t *body = big ? FONT_MED : FONT_BODY;
    if (t != FT_MD) {
        lv_obj_t *l = ui_label(box, body, COL_TEXT, text);
        lv_obj_set_width(l, LV_PCT(100));
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        return;
    }
    /* markdown, line by line */
    char line[600];
    bool code = false;
    const char *p = text;
    int blocks = 0;
    while (*p && blocks < 400) {
        int n = 0;
        while (*p && *p != '\n' && n < (int)sizeof(line) - 1) {
            line[n++] = *p++;
        }
        line[n] = 0;
        if (*p == '\n') {
            p++;
        }
        blocks++;
        const char *l = line;
        if (!strncmp(l, "```", 3)) {
            code = !code;
            continue;
        }
        if (code) {
            lv_obj_t *c = ui_label(box, FONT_SMALL, COL_GREEN, l);
            lv_obj_set_width(c, LV_PCT(100));
            lv_obj_set_style_bg_color(c, COL_BLACK, 0);
            lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
            lv_obj_set_style_pad_hor(c, 8, 0);
            continue;
        }
        while (*l == ' ' && l - line < 8) {
            l++;
        }
        if (!*l) {
            lv_obj_t *sp = lv_obj_create(box);
            lv_obj_remove_style_all(sp);
            lv_obj_set_size(sp, 1, 6);
            continue;
        }
        int h = 0;
        while (l[h] == '#') {
            h++;
        }
        if (h && l[h] == ' ') {
            const lv_font_t *f = h == 1 ? FONT_STENCIL_M : h == 2 ? FONT_STENCIL_S : (big ? FONT_BIG : FONT_MED);
            lv_obj_t *hl = ui_label(box, f, h == 2 ? COL_RED : COL_YELLOW, l + h + 1);
            lv_obj_set_width(hl, LV_PCT(100));
            lv_label_set_long_mode(hl, LV_LABEL_LONG_WRAP);
            if (h == 1) {
                lv_obj_t *bar = lv_obj_create(box);
                lv_obj_set_size(bar, LV_PCT(100), 6);
                ui_hazard(bar);
            }
            continue;
        }
        if (!strncmp(l, "---", 3) || !strncmp(l, "***", 3)) {
            lv_obj_t *hr = lv_obj_create(box);
            lv_obj_remove_style_all(hr);
            lv_obj_set_size(hr, LV_PCT(100), 2);
            lv_obj_set_style_bg_color(hr, COL_YELLOW_DK, 0);
            lv_obj_set_style_bg_opa(hr, LV_OPA_COVER, 0);
            continue;
        }
        if (*l == '>') {
            lv_obj_t *q = lv_obj_create(box);
            lv_obj_remove_style_all(q);
            lv_obj_set_size(q, LV_PCT(100), LV_SIZE_CONTENT);
            lv_obj_set_style_border_side(q, LV_BORDER_SIDE_LEFT, 0);
            lv_obj_set_style_border_width(q, 4, 0);
            lv_obj_set_style_border_color(q, COL_RED, 0);
            lv_obj_set_style_pad_left(q, 12, 0);
            md_inline(q, l + 1 + (l[1] == ' '), body, COL_DIM);
            continue;
        }
        char tmp[620];
        if ((l[0] == '-' || l[0] == '*' || l[0] == '+') && l[1] == ' ') {
            snprintf(tmp, sizeof(tmp), "  \xE2\x80\xA2  %s", l + 2);
            if (!strncmp(l + 2, "[ ] ", 4) || !strncmp(l + 2, "[x] ", 4)) {
                snprintf(tmp, sizeof(tmp), "  %s  %s", l[3] == 'x' ? LV_SYMBOL_OK : LV_SYMBOL_STOP, l + 6);
            }
            md_inline(box, tmp, body, COL_TEXT);
            continue;
        }
        md_inline(box, l, body, COL_TEXT);
    }
}

static void read_close_cb(lv_event_t *e)
{
    sfx_play(SFX_EXIT);
    lv_obj_delete(s_full);
    s_full = NULL;
}

/* full-screen reader for txt / md / pdf */
static void open_reader(void)
{
    if (s_full || !s_text || s_sel < 0) {
        return;
    }
    sfx_play(SFX_SWIPE);
    s_full = ui_fullscreen();
    lv_obj_set_flex_flow(s_full, LV_FLEX_FLOW_COLUMN);
    lv_obj_t *bar = lv_obj_create(s_full);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, LV_PCT(100), 50);
    lv_obj_set_style_bg_color(bar, COL_BLACK, 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(bar, 10, 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *t = ui_label(bar, FONT_STENCIL_S, COL_YELLOW, s_ent[s_sel].name);
    lv_obj_set_flex_grow(t, 1);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_t *x = ui_btn_red(bar, LV_SYMBOL_CLOSE " CLOSE", read_close_cb, NULL);
    lv_obj_set_style_min_height(x, 40, 0);
    lv_obj_t *body = lv_obj_create(s_full);
    lv_obj_remove_style_all(body);
    lv_obj_set_width(body, LV_PCT(100));
    lv_obj_set_flex_grow(body, 1);
    render_doc(body, s_text, s_doc_type, true);
}

static void show_text(const entry_t *e)
{
    char fp[200];
    full_path(fp, sizeof(fp), e->name);
    s_doc_type = e->type;
    if (e->type == FT_PDF) {
        s_jdoc = lv_obj_create(pv);
        lv_obj_remove_style_all(s_jdoc);
        lv_obj_set_size(s_jdoc, LV_PCT(100), LV_PCT(100));
        s_jwait = ui_label(pv, FONT_MED, COL_YELLOW, LV_SYMBOL_REFRESH " READING PDF...");
        lv_obj_center(s_jwait);
        snprintf(s_jpath, sizeof(s_jpath), "%s", fp);
        s_jkind = 1;
        s_jstate = 1;
        if (s_jworker) {
            xTaskNotifyGive(s_jworker);
        } else {
            s_jstate = 3;
        }
        if (!s_jtimer) {
            s_jtimer = lv_timer_create(jpeg_poll, 60, NULL);
        }
        lv_timer_resume(s_jtimer);
        return;
    }
    FILE *f = fopen(fp, "rb");
    if (!f) {
        ui_label(pv, FONT_BODY, COL_RED, "Cannot open file");
        return;
    }
    if (!s_text) {
        s_text = heap_caps_malloc(TEXT_MAX + 64, MALLOC_CAP_SPIRAM);
    }
    size_t n = fread(s_text, 1, TEXT_MAX, f);
    fclose(f);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s_text[i];
        if (c == '\r' || (c < 32 && c != '\n' && c != '\t')) {
            s_text[i] = ' ';
        }
    }
    s_text[n] = 0;
    if (e->size > TEXT_MAX) {
        strcat(s_text, "\n\n... (file truncated)");
    }
    render_doc(pv, s_text, e->type, false);
    lv_obj_remove_flag(b_open, LV_OBJ_FLAG_HIDDEN);
}

static void show_hex(const entry_t *e)
{
    char fp[200];
    full_path(fp, sizeof(fp), e->name);
    FILE *f = fopen(fp, "rb");
    if (!f) {
        ui_label(pv, FONT_BODY, COL_RED, "Cannot open file");
        return;
    }
    uint8_t buf[192];
    size_t n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    static char out[24 * 48 + 16];
    int o = 0;
    for (size_t i = 0; i < n; i += 8) {
        o += snprintf(out + o, sizeof(out) - o, "%04X  ", (unsigned)i);
        for (size_t k = 0; k < 8; k++) {
            o += i + k < n ? snprintf(out + o, sizeof(out) - o, "%02X ", buf[i + k]) : snprintf(out + o, sizeof(out) - o, "   ");
        }
        out[o++] = ' ';
        for (size_t k = 0; k < 8 && i + k < n; k++) {
            out[o++] = (buf[i + k] >= 32 && buf[i + k] < 127) ? buf[i + k] : '.';
        }
        out[o++] = '\n';
        out[o] = 0;
    }
    ui_label(pv, FONT_TINY, COL_GREEN, out);
}

static void select_entry(int i)
{
    s_sel = i;
    clear_preview();
    const entry_t *e = &s_ent[i];
    char sz[24];
    fmt_size(sz, sizeof(sz), e->size);
    lv_label_set_text_fmt(l_info, "%s   %s", e->name, sz);
    lv_obj_remove_flag(b_del, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(b_open, LV_OBJ_FLAG_HIDDEN);
    switch (e->type) {
    case FT_IMAGE:
    case FT_GIF:
        show_image(e);
        break;
    case FT_TEXT:
    case FT_MD:
    case FT_PDF:
        lv_label_set_text(lv_obj_get_child(b_open, 0), LV_SYMBOL_EYE_OPEN " READ");
        show_text(e);
        break;
    case FT_AUDIO: {
        lv_label_set_text(lv_obj_get_child(b_open, 0), LV_SYMBOL_PLAY " PLAY");
        lv_obj_t *l = ui_label(pv, FONT_HUGE, COL_YELLOW, LV_SYMBOL_AUDIO);
        lv_obj_center(l);
        lv_obj_remove_flag(b_open, LV_OBJ_FLAG_HIDDEN);
        break;
    }
    default:
        show_hex(e);
        break;
    }
}

/* ------------------------------------------------------------------ list */
static void scan(void);

static void item_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i < 0) {                         /* ".." */
        char *p = strrchr(s_dir, '/');
        if (p && strcmp(s_dir, SD_ROOT)) {
            *p = 0;
        }
        scan();
        return;
    }
    if (s_ent[i].type == FT_DIR) {
        size_t l = strlen(s_dir);
        snprintf(s_dir + l, sizeof(s_dir) - l, "/%s", s_ent[i].name);
        scan();
        return;
    }
    select_entry(i);
}

static void scan(void)
{
    s_scanned = true;
    s_n = 0;
    s_sel = -1;
    lv_obj_clean(f_list);
    clear_preview();
    lv_obj_add_flag(b_del, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(b_open, LV_OBJ_FLAG_HIDDEN);
    if (!s_ent) {
        s_ent = heap_caps_calloc(MAX_ENTRIES, sizeof(entry_t), MALLOC_CAP_SPIRAM);
    }
    if (!g_sd_mounted || !s_ent) {
        lv_label_set_text(l_path, "NO SD CARD");
        lv_label_set_text_fmt(l_info, "SD: %s - insert a FAT32 card, tap MOUNT", storage_info());
        lv_obj_remove_flag(b_mount, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_add_flag(b_mount, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(l_path, strcmp(s_dir, SD_ROOT) ? s_dir + strlen(SD_ROOT) : "/");
    DIR *d = opendir(s_dir);
    if (!d) {
        lv_list_add_text(f_list, "cannot open folder");
        return;
    }
    struct dirent *de;
    char fp[256];
    while ((de = readdir(d)) && s_n < MAX_ENTRIES) {
        if (de->d_name[0] == '.' || strlen(de->d_name) >= 63) {
            continue;
        }
        entry_t *e = &s_ent[s_n];
        strcpy(e->name, de->d_name);
        e->type = de->d_type == DT_DIR ? FT_DIR : classify(de->d_name);
        e->size = 0;
        if (e->type != FT_DIR) {
            struct stat st;
            snprintf(fp, sizeof(fp), "%s/%s", s_dir, de->d_name);
            if (stat(fp, &st) == 0) {
                e->size = st.st_size;
            }
        }
        s_n++;
    }
    closedir(d);
    qsort(s_ent, s_n, sizeof(entry_t), cmp_ent);
    if (strcmp(s_dir, SD_ROOT)) {
        lv_obj_t *b = lv_list_add_button(f_list, LV_SYMBOL_UP, "..");
        ui_style_list_btn(b);
        lv_obj_add_event_cb(b, item_cb, LV_EVENT_CLICKED, (void *)(intptr_t) - 1);
    }
    for (int i = 0; i < s_n; i++) {
        lv_obj_t *b = lv_list_add_button(f_list, icon(s_ent[i].type), s_ent[i].name);
        ui_style_list_btn(b);
        if (s_ent[i].type == FT_DIR) {
            lv_obj_set_style_text_color(b, COL_YELLOW, 0);
        }
        lv_obj_add_event_cb(b, item_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
    lv_label_set_text_fmt(l_info, "%d items  -  %s", s_n, storage_info());
}

/* ------------------------------------------------------------------ actions */
static void mount_cb(lv_event_t *e)
{
    storage_unmount();
    if (storage_mount()) {
        music_rescan();
        ui_toast("SD card mounted");
    } else {
        ui_toast("SD: %s", storage_info());
    }
    strcpy(s_dir, SD_ROOT);
    scan();
}

static void refresh_cb(lv_event_t *e)
{
    if (!g_sd_mounted) {
        mount_cb(e);
    } else {
        scan();
    }
}

static void open_cb(lv_event_t *e)
{
    if (s_sel >= 0 && (s_ent[s_sel].type == FT_TEXT || s_ent[s_sel].type == FT_MD || s_ent[s_sel].type == FT_PDF)) {
        open_reader();
        return;
    }
    if (s_sel < 0 || s_ent[s_sel].type != FT_AUDIO) {
        return;
    }
    char fp[200];
    full_path(fp, sizeof(fp), s_ent[s_sel].name);
    if (bsp_extra_player_play_file(fp) == ESP_OK) {
        ui_toast("Playing %s", s_ent[s_sel].name);
    } else {
        ui_toast("Cannot play this file");
    }
}

static lv_obj_t *s_confirm;
static void del_yes_cb(lv_event_t *e)
{
    char fp[200];
    full_path(fp, sizeof(fp), s_ent[s_sel].name);
    ui_toast(unlink(fp) == 0 ? "File deleted" : "Delete failed");
    ui_modal_close(s_confirm);
    scan();
}

static void del_cb(lv_event_t *e)
{
    if (s_sel < 0) {
        return;
    }
    lv_obj_t *c;
    s_confirm = ui_modal("DELETE FILE?", &c);
    ui_label(c, FONT_BODY, COL_TEXT, s_ent[s_sel].name);
    ui_label(c, FONT_SMALL, COL_DIM, "This permanently removes it from the SD card.");
    ui_btn_red(c, LV_SYMBOL_TRASH " DELETE", del_yes_cb, NULL);
}

/* ---------------- USB drive mode screen */
static lv_obj_t *s_usb_ov, *s_usb_state;
static lv_timer_t *s_usb_timer;

static void usb_tick(lv_timer_t *t)
{
    if (!s_usb_state) {
        return;
    }
    if (usbdrive_host_connected()) {
        lv_label_set_text(s_usb_state, LV_SYMBOL_OK "  PC CONNECTED - drive is open on the computer");
        lv_obj_set_style_text_color(s_usb_state, COL_GREEN, 0);
    } else {
        lv_label_set_text(s_usb_state, LV_SYMBOL_USB "  WAITING FOR PC...");
        lv_obj_set_style_text_color(s_usb_state, COL_YELLOW, 0);
    }
}

static void usb_done_cb(lv_event_t *e)
{
    sfx_play(SFX_EXIT);
    if (s_usb_timer) {
        lv_timer_delete(s_usb_timer);
        s_usb_timer = NULL;
    }
    usbdrive_stop();
    lv_obj_delete(s_usb_ov);
    s_usb_ov = NULL;
    s_usb_state = NULL;
    strcpy(s_dir, SD_ROOT);
    scan();
    ui_toast("SD card is back on the deck");
}

static void usb_cb(lv_event_t *e)
{
    if (s_usb_ov) {
        return;
    }
    jpeg_release();
    esp_err_t err = usbdrive_start();
    if (err != ESP_OK) {
        ui_toast(err == ESP_ERR_NOT_FOUND ? "No SD card found" : "USB drive mode failed");
        scan();
        return;
    }
    sfx_play(SFX_SWIPE);
    s_usb_ov = ui_fullscreen();
    lv_obj_set_flex_flow(s_usb_ov, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_usb_ov, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_usb_ov, 14, 0);
    ui_label(s_usb_ov, FONT_HUGE, COL_YELLOW, LV_SYMBOL_USB);
    ui_label(s_usb_ov, FONT_STENCIL_M, COL_TEXT, "SD CARD IS A USB DRIVE");
    lv_obj_t *h = ui_label(s_usb_ov, FONT_BODY, COL_DIM,
                           "1. Plug a USB-C cable into the deck's HIGH-SPEED USB-C port.\n"
                           "2. Copy files (e.g. the maps folder) to the drive on your PC.\n"
                           "3. Eject the drive on the PC, then tap DONE.");
    lv_obj_set_style_text_align(h, LV_TEXT_ALIGN_LEFT, 0);
    s_usb_state = ui_label(s_usb_ov, FONT_MED, COL_YELLOW, "");
    lv_obj_t *b = ui_btn(s_usb_ov, LV_SYMBOL_OK "  DONE - GIVE CARD BACK TO THE DECK", usb_done_cb, NULL);
    lv_obj_set_width(b, 520);
    usb_tick(NULL);
    s_usb_timer = lv_timer_create(usb_tick, 500, NULL);
}

void page_images_create(lv_obj_t *tab)
{
    xTaskCreate(jpeg_worker, "imgdec", 16384, NULL, 3, &s_jworker);
    lv_obj_remove_flag(tab, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(tab, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(tab, 8, 0);

    lv_obj_t *lc;
    lv_obj_t *lp = ui_panel(tab, NULL, &lc);
    lv_obj_set_size(lp, 300, LV_PCT(100));
    lv_obj_t *top = lv_obj_create(lc);
    lv_obj_remove_style_all(top);
    lv_obj_set_size(top, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(top, 6, 0);
    l_path = ui_label(top, FONT_STENCIL_S, COL_YELLOW, "/");
    lv_obj_set_flex_grow(l_path, 1);
    lv_label_set_long_mode(l_path, LV_LABEL_LONG_DOT);
    ui_btn(top, LV_SYMBOL_REFRESH, refresh_cb, NULL);
    ui_btn(top, LV_SYMBOL_USB, usb_cb, NULL);
    f_list = lv_list_create(lc);
    ui_style_list(f_list);
    lv_obj_set_width(f_list, LV_PCT(100));
    lv_obj_set_flex_grow(f_list, 1);

    lv_obj_t *vc;
    lv_obj_t *vp = ui_panel(tab, NULL, &vc);
    lv_obj_set_flex_grow(vp, 1);
    lv_obj_set_height(vp, LV_PCT(100));
    pv = lv_obj_create(vc);
    lv_obj_remove_style_all(pv);
    lv_obj_set_width(pv, LV_PCT(100));
    lv_obj_set_flex_grow(pv, 1);
    lv_obj_set_style_bg_color(pv, COL_BLACK, 0);
    lv_obj_set_style_bg_opa(pv, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(pv, 4, 0);
    lv_obj_remove_flag(pv, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_clip_corner(pv, true, 0);

    lv_obj_t *row = lv_obj_create(vc);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 8, 0);
    l_info = ui_label(row, FONT_SMALL, COL_TEXT, "");
    lv_obj_set_flex_grow(l_info, 1);
    lv_label_set_long_mode(l_info, LV_LABEL_LONG_DOT);
    b_mount = ui_btn(row, LV_SYMBOL_SD_CARD " MOUNT", mount_cb, NULL);
    b_open = ui_btn(row, LV_SYMBOL_PLAY " PLAY", open_cb, NULL);
    b_del = ui_btn_red(row, LV_SYMBOL_TRASH, del_cb, NULL);
}

void page_images_update(void)
{
    if (!s_scanned) {
        scan();
    }
}
