/* PC LVGL render harness: build the Recon page, select a tab, run a few ticks,
 * dump the 800x480 framebuffer as raw RGB565 for conversion to PNG. */
#include "lvgl.h"
#include "recon_ui.h"
#include "recon_client.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 800
#define H 480

void sim_advance_us(int64_t d);
void sim_set_drone_count(int n);
void recon_ui__sim_select(int uv);
void recon_ui__sim_tick(void);

static uint16_t fb[W*H];

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    /* FULL render mode: px is the whole frame in RGB565 */
    memcpy(fb, px, (size_t)W*H*2);
    lv_display_flush_ready(d);
}

int main(int argc, char **argv)
{
    int view = 3;              /* UV_DRONE */
    int drones = 1;
    const char *out = "frame.rgb565";
    if (argc>1) view   = atoi(argv[1]);
    if (argc>2) drones = atoi(argv[2]);
    if (argc>3) out    = argv[3];

    lv_init();
    lv_tick_set_cb(NULL);      /* we advance ticks manually */

    static uint8_t buf[W*H*2];
    lv_display_t *disp = lv_display_create(W, H);
    lv_display_set_buffers(disp, buf, NULL, sizeof(buf), LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(disp, flush_cb);

    sim_set_drone_count(drones);
    recon_client_init(NULL);
    recon_ui_set_own_pos((int32_t)(37.4300*1e7), (int32_t)(-122.0850*1e7), true);

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x05080a), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    recon_ui_create(scr);
    recon_ui__sim_select(view);

    /* advance several 80ms ticks so animations + live stats settle */
    for (int i=0;i<8;i++){
        sim_advance_us(80000);
        lv_tick_inc(80);
        recon_ui__sim_tick();
        lv_timer_handler();
    }
    lv_refr_now(disp);

    FILE *f = fopen(out, "wb");
    if (!f){ fprintf(stderr,"cannot open %s\n", out); return 1; }
    fwrite(fb, 2, W*H, f);
    fclose(f);
    fprintf(stderr,"wrote %s (%dx%d RGB565)\n", out, W, H);
    return 0;
}
