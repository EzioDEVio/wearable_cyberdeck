/*
 * page_recon.c  —  Navigator-app glue: wire the recon client to the C6 and open
 * the Recon tool as a FULL-SCREEN layer from the TOOLS (Utilities) tab.
 *
 * This is the ONLY deck-coupled file; recon_ui.c itself stays deck-agnostic.
 * It uses the app's own ui.h helpers (ui_fullscreen, ui_btn, ui_label, ui_toast,
 * COL_*, FONT_STENCIL_M). This version is verified building in p4_navigator
 * (ESP-IDF 5.5.4, esp32p4).
 *
 * Two deliberate safety choices, both load-bearing:
 *  1) BACK HIDES the layer, it does not delete it. recon_ui has no destroy hook
 *     and its 80 ms lv_timer keeps pointers into the page objects; deleting the
 *     layer would leave the timer dereferencing freed memory. We build the layer
 *     once and toggle its hidden flag.
 *  2) page_recon_open() refuses (toast) until page_recon_link_init() has run,
 *     because recon_ui calls into recon_client whose lock is NULL before init.
 */
#include "lvgl.h"
#include "ui.h"              /* deck palette + helpers */
#include "recon_ui.h"
#include "recon_client.h"
#include "recon_host_link.h"
#include "recon_ble_p4.h"    /* P4-side BLE recon (shares the NimBLE host) */
#include "recon_c6flash.h"   /* one-tap C6 firmware update (Phase 2) */
#include "app_config.h"      /* SD_ROOT ("/sdcard") */

static lv_obj_t *s_layer;    /* built once, then shown/hidden */
static bool      s_link_ready;

/* recon_client -> UI: thread-safe dirty flag consumed on the LVGL task. */
static void on_recon_update(void) { recon_ui_mark_dirty(); }

/* Called once from net_task after esp_wifi_init() (esp-hosted link is up). */
void page_recon_link_init(void)
{
    if (s_link_ready) return;
    recon_client_config_t cc = {
        .link_write  = recon_host_link_writer(),   /* host -> C6 custom-data */
        .on_update   = on_recon_update,
        .capture_dir = SD_ROOT "/captures",         /* SD mount, created on init */
    };
    if (recon_client_init(&cc) != ESP_OK) return;
    recon_host_link_attach();                       /* register C6 -> host callback */
    recon_ble_p4_init();                            /* register P4 NimBLE scanner */
    s_link_ready = true;

#ifdef RECON_C6_AUTOFLASH
    /* Unattended first-boot C6 update: pings the C6 for recon caps and only
     * flashes (safe probe -> spare slot -> rollback) if it is still stock. No-op
     * once the C6 runs our firmware. Compiled in only for the autoflash build. */
    recon_c6flash_autorun_if_stock();
#endif
}

/* One-tap C6 firmware update. Spawns a background task (probe -> flash -> log);
 * watch the serial monitor (tag "recon.c6flash") for progress. Self-gates on the
 * safe probe and aborts without writing if the C6 has no spare slot. */
static void c6_update_cb(lv_event_t *e)
{
    (void)e;
    /* If the C6 already answers recon caps it is already running our firmware,
     * so don't re-flash — a re-flash restarts the P4 (the flasher host-restarts
     * after staging), which looked like a crash. Only flash a stock C6. */
    recon_caps_t caps;
    if (recon_client_caps(&caps)) {
        ui_toast("C6 already up to date");
        return;
    }
    if (recon_c6flash_start_task())
        ui_toast("C6 update started - watch the serial log");
    else
        ui_toast(recon_c6flash_busy() ? "C6 update already running"
                                      : "C6 update could not start");
}

/* Back: leave recon mode (C6 returns to NORMAL Wi-Fi), then hide the layer. */
static void recon_back_cb(lv_event_t *e)
{
    (void)e;
    recon_client_set_mode(RECON_MODE_NORMAL);
    recon_client_stop();
    if (s_layer) lv_obj_add_flag(s_layer, LV_OBJ_FLAG_HIDDEN);
}

static void build_layer(void)
{
    s_layer = ui_fullscreen();                 /* child of lv_layer_top() */
    lv_obj_set_flex_flow(s_layer, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(s_layer, 0, 0);
    lv_obj_set_style_pad_row(s_layer, 0, 0);

    /* hazard-tape header: [< BACK]   ⚠ RECON
     * (height clears the BTN_H=54 BACK button; ui_hazard() stripes optional). */
    lv_obj_t *hdr = lv_obj_create(s_layer);
    lv_obj_remove_style_all(hdr);
    lv_obj_set_width(hdr, lv_pct(100));
    lv_obj_set_height(hdr, BTN_H + 8);
    lv_obj_set_style_bg_color(hdr, COL_YELLOW, 0);
    lv_obj_set_style_bg_opa(hdr, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(hdr, 8, 0);
    lv_obj_set_style_pad_gap(hdr, 10, 0);

    ui_btn(hdr, LV_SYMBOL_LEFT " BACK", recon_back_cb, NULL);
    /* LV_SYMBOL_WARNING renders in the symbol font; raw U+26A0 is missing in
     * Montserrat and would show as a tofu box. */
    lv_obj_t *title = ui_label(hdr, FONT_STENCIL_M, COL_BG, LV_SYMBOL_WARNING " RECON");
    (void)title;

    /* body: the deck-agnostic recon page (mode bar + tables + radar) */
    lv_obj_t *body = lv_obj_create(s_layer);
    lv_obj_remove_style_all(body);
    lv_obj_set_width(body, lv_pct(100));
    lv_obj_set_flex_grow(body, 1);
    recon_ui_create(body);

    /* footer: one-tap C6 firmware update (Phase 2). Only meaningful when the app
     * was built with the recon_c6flash component (embedded C6 image). */
    lv_obj_t *foot = lv_obj_create(s_layer);
    lv_obj_remove_style_all(foot);
    lv_obj_set_width(foot, lv_pct(100));
    lv_obj_set_height(foot, BTN_H + 8);
    lv_obj_set_flex_flow(foot, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(foot, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(foot, 8, 0);
    lv_obj_set_style_pad_gap(foot, 10, 0);
    ui_btn_red(foot, LV_SYMBOL_DOWNLOAD " UPDATE C6 FW", c6_update_cb, NULL);
    ui_label(foot, FONT_TINY, COL_DIM, "probe + write C6 spare slot; stock kept");
}

/* Called by the RECON button on the TOOLS tab. */
void page_recon_open(void)
{
    if (!s_link_ready) { ui_toast("Recon: C6 link not ready yet"); return; }
    if (!s_layer) build_layer();
    else {
        lv_obj_clear_flag(s_layer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_layer);
    }
}
