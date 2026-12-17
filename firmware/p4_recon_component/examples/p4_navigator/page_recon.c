/*
 * page_recon.c  —  Navigator-app glue: open the Recon tool as a FULL-SCREEN
 * layer from the TOOLS (Utilities) tab, in the deck's look.
 *
 * Drop this into the Navigator app's main/ui/ next to the other page_*.c files
 * and add a "RECON" button to page_utils.c (see README, "Full-screen from
 * TOOLS"). It depends on the deck's own ui.h helpers (ui_fullscreen, COL_*,
 * FONT_*). recon_ui.c stays deck-agnostic; this file is the only deck coupling.
 *
 * VERIFY the exact ui.h signatures against the app before building:
 *   - lv_obj_t *ui_fullscreen(void);    // full-screen layer above the shell
 *   - COL_BG / COL_YELLOW / COL_TEXT, FONT_STENCIL_M / FONT_TINY
 * If a helper name differs, adjust the three call sites below — nothing else.
 */
#include "lvgl.h"
#include "ui.h"              /* deck palette + helpers (ui_fullscreen, COL_*, FONT_*) */
#include "recon_ui.h"
#include "recon_client.h"

static lv_obj_t *s_layer;    /* the open full-screen layer, or NULL */

/* Back: leave recon mode (C6 returns to NORMAL Wi-Fi) and close the layer. */
static void recon_back_cb(lv_event_t *e)
{
    (void)e;
    recon_client_set_mode(RECON_MODE_NORMAL);
    recon_client_stop();
    if (s_layer) { lv_obj_del(s_layer); s_layer = NULL; }
}

/* Called by the RECON button on the TOOLS tab. */
void page_recon_open(void)
{
    if (s_layer) return;                     /* already open */

    s_layer = ui_fullscreen();               /* full-screen layer above the tabs */
    lv_obj_set_style_bg_color(s_layer, COL_BG, 0);
    lv_obj_set_style_bg_opa(s_layer, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(s_layer, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(s_layer, 0, 0);
    lv_obj_set_style_pad_row(s_layer, 0, 0);

    /* --- hazard-tape header: [< BACK]  ⚠ RECON  ------------------------- */
    lv_obj_t *hdr = lv_obj_create(s_layer);
    lv_obj_remove_style_all(hdr);
    lv_obj_set_width(hdr, lv_pct(100));
    lv_obj_set_height(hdr, 40);
    lv_obj_set_style_bg_color(hdr, COL_YELLOW, 0);
    lv_obj_set_style_bg_opa(hdr, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(hdr, 8, 0);
    lv_obj_set_style_pad_gap(hdr, 10, 0);

    lv_obj_t *back = lv_btn_create(hdr);
    lv_obj_set_height(back, 30);
    lv_obj_set_style_bg_color(back, COL_BG, 0);
    lv_obj_set_style_radius(back, 2, 0);
    lv_obj_add_event_cb(back, recon_back_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *bl = lv_label_create(back);
    lv_label_set_text(bl, LV_SYMBOL_LEFT " BACK");
    lv_obj_set_style_text_color(bl, COL_YELLOW, 0);
    lv_obj_center(bl);

    lv_obj_t *title = lv_label_create(hdr);
    lv_label_set_text(title, "\xE2\x9A\xA0 RECON");
    lv_obj_set_style_text_color(title, COL_BG, 0);
#ifdef FONT_STENCIL_M
    lv_obj_set_style_text_font(title, FONT_STENCIL_M, 0);
#endif

    /* --- body: the deck-agnostic recon page (mode bar + tables + radar) --- */
    lv_obj_t *body = lv_obj_create(s_layer);
    lv_obj_remove_style_all(body);
    lv_obj_set_width(body, lv_pct(100));
    lv_obj_set_flex_grow(body, 1);
    recon_ui_create(body);
}
