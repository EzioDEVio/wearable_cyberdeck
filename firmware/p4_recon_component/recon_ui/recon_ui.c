/*
 * recon_ui.c  —  P4 "Recon" LVGL 9 page with an animated drone radar.
 *
 * All LVGL work happens on the LVGL task (the refresh timer). The recon_client
 * runs on its own task and only sets a dirty flag via recon_ui_mark_dirty().
 */
#include "recon_ui.h"
#include "recon_client.h"
#include <string.h>
#include <stdio.h>
#include <math.h>
#include "esp_heap_caps.h"
#include "esp_log.h"

#define TAG "recon.ui"

/* deck palette — matches the Navigator app's ui.h (COL_BG / COL_YELLOW) so the
 * full-screen Recon layer reads as a native page. */
#define COL_BG      lv_color_hex(0x0B0C09)
#define COL_GREEN   lv_color_hex(0x27d07a)
#define COL_DGREEN  lv_color_hex(0x0d5a38)
#define COL_YELLOW  lv_color_hex(0xE8C21E)
#define COL_RED     lv_color_hex(0xff4040)
#define COL_GREY    lv_color_hex(0x606060)

#define RADAR_SZ    220
#define RADAR_RANGE_M 2000.0f   /* edge of scope = 2 km */

static struct {
    lv_obj_t *root, *banner;
    lv_obj_t *btn[4];
    lv_obj_t *view_wifi, *view_ble, *view_drone;
    lv_obj_t *ap_table, *ble_table, *drone_list, *drone_alert, *wifi_counts;
    lv_obj_t *radar;
    lv_color_t *radar_buf;
    lv_timer_t *timer;
    int        sweep_deg;
    volatile bool dirty;
    int32_t    own_lat, own_lon; bool own_valid;
    int        last_drone_count;
    recon_mode_t view_mode;
} u;

/* ---- helpers ------------------------------------------------------------ */
static const char *enc_str(uint8_t e)
{
    switch (e){case 0:return "OPEN";case 1:return "WEP";case 2:return "WPA";
               case 3:return "WPA2";case 4:return "WPA3";case 5:return "WPA2/3";default:return "?";}
}
static void mac_str(const uint8_t m[6], char *o){ sprintf(o,"%02X:%02X:%02X:%02X:%02X:%02X",m[0],m[1],m[2],m[3],m[4],m[5]); }

void recon_ui_set_own_pos(int32_t lat,int32_t lon,bool v){ u.own_lat=lat; u.own_lon=lon; u.own_valid=v; }
void recon_ui_mark_dirty(void){ u.dirty = true; }

/* ---- view switching ----------------------------------------------------- */
static void show_view(recon_mode_t m)
{
    u.view_mode = m;
    lv_obj_add_flag(u.view_wifi,  LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(u.view_ble,   LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(u.view_drone, LV_OBJ_FLAG_HIDDEN);
    if (m == RECON_MODE_WIFI_SNIFF) lv_obj_clear_flag(u.view_wifi,  LV_OBJ_FLAG_HIDDEN);
    if (m == RECON_MODE_BLE_SCAN)   lv_obj_clear_flag(u.view_ble,   LV_OBJ_FLAG_HIDDEN);
    if (m == RECON_MODE_DRONE_ID)   lv_obj_clear_flag(u.view_drone, LV_OBJ_FLAG_HIDDEN);

    if (m == RECON_MODE_NORMAL) {
        lv_obj_add_flag(u.banner, LV_OBJ_FLAG_HIDDEN);
    } else if (m == RECON_MODE_BLE_SCAN) {
        /* BLE runs on the P4's NimBLE host; the C6 radio stays in NORMAL. */
        lv_label_set_text(u.banner, "BLE SCANNING ON P4  \xE2\x80\xA2  Wi-Fi unaffected  \xE2\x80\xA2  keyboard still active");
        lv_obj_clear_flag(u.banner, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_label_set_text(u.banner, "RADIO IN RECON MODE  \xE2\x80\xA2  normal Wi-Fi suspended  \xE2\x80\xA2  GPS & LoRa live");
        lv_obj_clear_flag(u.banner, LV_OBJ_FLAG_HIDDEN);
    }
    for (int i=0;i<4;i++)
        lv_obj_set_style_bg_color(u.btn[i], (i==(int)m)?COL_GREEN:COL_DGREEN, 0);
}

static void mode_btn_cb(lv_event_t *e)
{
    recon_mode_t m = (recon_mode_t)(intptr_t)lv_event_get_user_data(e);
    /* clear any prior local-BLE scan; re-armed below for the modes that use it */
    recon_client_local_ble(false);
    switch (m) {
    case RECON_MODE_WIFI_SNIFF:
        recon_client_set_mode(m);
        recon_client_channel_hop(true, 300);
        recon_client_sniff(true, RECON_SNIFF_ALL);
        break;
    case RECON_MODE_BLE_SCAN:
        /* BLE lives on the P4; keep the C6 radio in NORMAL (Wi-Fi unaffected). */
        recon_client_set_mode(RECON_MODE_NORMAL);
        recon_client_local_ble(true);
        break;
    case RECON_MODE_DRONE_ID:
        /* C6 decodes Wi-Fi Remote ID; the P4 decodes BLE Remote ID. */
        recon_client_set_mode(m);
        recon_client_drone(true);
        recon_client_local_ble(true);
        break;
    default: /* NORMAL */
        recon_client_set_mode(RECON_MODE_NORMAL);
        recon_client_stop();
        break;
    }
    show_view(m);
}

/* ---- radar drawing ------------------------------------------------------ */
/* equirectangular bearing/distance from own pos to a point (both 1e7 deg). */
static bool bearing_dist(int32_t lat2,int32_t lon2,float *bearing_deg,float *dist_m)
{
    if (!u.own_valid) return false;
    double lat1 = u.own_lat/1e7*M_PI/180.0, lon1=u.own_lon/1e7*M_PI/180.0;
    double la2 = lat2/1e7*M_PI/180.0, lo2=lon2/1e7*M_PI/180.0;
    double x = (lo2-lon1)*cos((lat1+la2)/2.0);
    double y = (la2-lat1);
    *dist_m = (float)(sqrt(x*x+y*y)*6371000.0);
    double br = atan2(x,y)*180.0/M_PI; if (br<0) br+=360.0;
    *bearing_deg = (float)br;
    return true;
}

static void draw_radar(void)
{
    if (!u.radar_buf) return;
    lv_canvas_fill_bg(u.radar, COL_BG, LV_OPA_COVER);
    int cx=RADAR_SZ/2, cy=RADAR_SZ/2, rmax=RADAR_SZ/2-6;

    lv_layer_t layer;
    lv_canvas_init_layer(u.radar, &layer);

    /* range rings */
    lv_draw_arc_dsc_t a; lv_draw_arc_dsc_init(&a);
    a.color=COL_DGREEN; a.width=1; a.center.x=cx; a.center.y=cy;
    a.start_angle=0; a.end_angle=360;
    for (int k=1;k<=3;k++){ a.radius=rmax*k/3; lv_draw_arc(&layer,&a); }

    /* crosshair */
    lv_draw_line_dsc_t l; lv_draw_line_dsc_init(&l);
    l.color=COL_DGREEN; l.width=1;
    l.p1.x=cx-rmax; l.p1.y=cy; l.p2.x=cx+rmax; l.p2.y=cy; lv_draw_line(&layer,&l);
    l.p1.x=cx; l.p1.y=cy-rmax; l.p2.x=cx; l.p2.y=cy+rmax; lv_draw_line(&layer,&l);

    /* sweep line + a couple of fading trail lines */
    for (int tdeg=0; tdeg<30; tdeg+=10){
        int ang=(u.sweep_deg - tdeg + 360)%360;
        float rad=ang*M_PI/180.0f;
        lv_draw_line_dsc_t sl; lv_draw_line_dsc_init(&sl);
        sl.color=COL_GREEN; sl.width=(tdeg==0)?2:1;
        sl.opa=(lv_opa_t)(LV_OPA_COVER - tdeg*7);
        sl.p1.x=cx; sl.p1.y=cy;
        sl.p2.x=cx + (int)(rmax*sinf(rad));
        sl.p2.y=cy - (int)(rmax*cosf(rad));
        lv_draw_line(&layer,&sl);
    }

    /* drones */
    rc_drone_t dr[RC_DRONE_MAX];
    int n = recon_client_get_drones(dr, RC_DRONE_MAX);
    int64_t newest=-1; int newest_i=-1;
    for (int i=0;i<n;i++) if (dr[i].last_ms>newest){ newest=dr[i].last_ms; newest_i=i; }

    for (int i=0;i<n;i++){
        float br, dist; bool real=false;
        if ((dr[i].drone.have & 2) && bearing_dist(dr[i].drone.uav_lat_1e7, dr[i].drone.uav_lon_1e7, &br,&dist))
            real=true;
        float r;
        if (real){ r = fminf(dist/RADAR_RANGE_M,1.0f)*rmax; }
        else {
            /* no position: place by RSSI, stable angle from MAC so it doesn't jump */
            int rssi = dr[i].drone.rssi ? dr[i].drone.rssi : -90;
            float frac = (rssi + 100)/60.0f; if(frac<0)frac=0; if(frac>1)frac=1;
            r = (1.0f-frac)*rmax;                 /* stronger = closer */
            uint32_t h=0; for(int k=0;k<6;k++) h=h*31+dr[i].drone.mac[k];
            br = (float)(h%360);
        }
        float rad=br*M_PI/180.0f;
        int px=cx+(int)(r*sinf(rad)), py=cy-(int)(r*cosf(rad));

        /* blip: filled dot (red = newest alert, yellow otherwise) */
        lv_draw_rect_dsc_t rd; lv_draw_rect_dsc_init(&rd);
        rd.bg_color=(i==newest_i)?COL_RED:COL_YELLOW; rd.bg_opa=LV_OPA_COVER; rd.radius=LV_RADIUS_CIRCLE;
        int sz=(i==newest_i)?9:6;
        lv_area_t ar={px-sz/2,py-sz/2,px+sz/2,py+sz/2};
        lv_draw_rect(&layer,&rd,&ar);

        /* tiny quad-rotor icon: 2 short crossing lines over the blip */
        lv_draw_line_dsc_t q; lv_draw_line_dsc_init(&q);
        q.color=(i==newest_i)?COL_RED:COL_YELLOW; q.width=2;
        q.p1.x=px-6; q.p1.y=py-6; q.p2.x=px+6; q.p2.y=py+6; lv_draw_line(&layer,&q);
        q.p1.x=px-6; q.p1.y=py+6; q.p2.x=px+6; q.p2.y=py-6; lv_draw_line(&layer,&q);

        if (!real){  /* dashed ring = bearing estimated, not GPS-true */
            lv_draw_arc_dsc_t ea; lv_draw_arc_dsc_init(&ea);
            ea.color=COL_GREY; ea.width=1; ea.center.x=px; ea.center.y=py; ea.radius=10;
            ea.start_angle=0; ea.end_angle=360; lv_draw_arc(&layer,&ea);
        }
    }
    lv_canvas_finish_layer(u.radar, &layer);

    /* alert banner above radar */
    if (n > 0){
        char t[64];
        snprintf(t,sizeof(t),LV_SYMBOL_WARNING " %d DRONE%s DETECTED", n, n==1?"":"S");
        lv_label_set_text(u.drone_alert, t);
        lv_obj_set_style_text_color(u.drone_alert, COL_RED, 0);
    } else {
        lv_label_set_text(u.drone_alert, "scanning for Remote ID\xE2\x80\xA6");
        lv_obj_set_style_text_color(u.drone_alert, COL_GREEN, 0);
    }
}

/* ---- table refreshers --------------------------------------------------- */
static void refresh_wifi(void)
{
    rc_ap_t aps[RC_AP_MAX];
    int n=recon_client_get_aps(aps,RC_AP_MAX);
    lv_table_set_row_cnt(u.ap_table, n+1);
    lv_table_set_cell_value(u.ap_table,0,0,"SSID");
    lv_table_set_cell_value(u.ap_table,0,1,"CH");
    lv_table_set_cell_value(u.ap_table,0,2,"RSSI");
    lv_table_set_cell_value(u.ap_table,0,3,"ENC");
    for (int i=0;i<n;i++){
        char ssid[33]; int l=aps[i].ap.ssid_len; if(l>32)l=32; memcpy(ssid,aps[i].ap.ssid,l); ssid[l]=0;
        if (!l) strcpy(ssid,"<hidden>");
        char ch[4],rs[6];
        snprintf(ch,sizeof(ch),"%u",aps[i].ap.channel);
        snprintf(rs,sizeof(rs),"%d",aps[i].ap.rssi);
        lv_table_set_cell_value(u.ap_table,i+1,0,ssid);
        lv_table_set_cell_value(u.ap_table,i+1,1,ch);
        lv_table_set_cell_value(u.ap_table,i+1,2,rs);
        lv_table_set_cell_value(u.ap_table,i+1,3,enc_str(aps[i].ap.enc));
    }
    recon_pkt_evt_t c; recon_client_counters(&c);
    char buf[96];
    snprintf(buf,sizeof(buf),"APs:%d  beacons:%lu  probes:%lu  EAPOL:%lu  ch:%u",
             n,(unsigned long)c.beacons,(unsigned long)c.probes,(unsigned long)c.eapol,c.channel);
    lv_label_set_text(u.wifi_counts,buf);
}

static void refresh_ble(void)
{
    rc_ble_t b[RC_BLE_MAX];
    int n=recon_client_get_bles(b,RC_BLE_MAX);
    lv_table_set_row_cnt(u.ble_table, n+1);
    lv_table_set_cell_value(u.ble_table,0,0,"NAME");
    lv_table_set_cell_value(u.ble_table,0,1,"RSSI");
    lv_table_set_cell_value(u.ble_table,0,2,"ADDR");
    for (int i=0;i<n;i++){
        char addr[18]; mac_str(b[i].ble.addr,addr);
        char rs[6]; snprintf(rs,sizeof(rs),"%d",b[i].ble.rssi);
        lv_table_set_cell_value(u.ble_table,i+1,0,b[i].ble.name_len?b[i].ble.name:"<no name>");
        lv_table_set_cell_value(u.ble_table,i+1,1,rs);
        lv_table_set_cell_value(u.ble_table,i+1,2,addr);
    }
}

static void refresh_drone_list(void)
{
    rc_drone_t d[RC_DRONE_MAX];
    int n=recon_client_get_drones(d,RC_DRONE_MAX);
    lv_obj_clean(u.drone_list);
    for (int i=0;i<n;i++){
        char line[128], id[21]; memcpy(id,d[i].drone.uas_id,20); id[20]=0;
        if (!id[0]) strcpy(id,"(no id)");
        if (d[i].drone.have & 2)
            snprintf(line,sizeof(line),"%s  %.5f,%.5f  %dm  %dkm/h",
                     id, d[i].drone.uav_lat_1e7/1e7, d[i].drone.uav_lon_1e7/1e7,
                     (int)d[i].drone.uav_alt_m, (int)(d[i].drone.speed_cms*36/1000));
        else
            snprintf(line,sizeof(line),"%s  rssi %d  (no GPS yet)", id, d[i].drone.rssi);
        lv_obj_t *lbl=lv_label_create(u.drone_list);
        lv_label_set_text(lbl,line);
        lv_obj_set_style_text_color(lbl, (i==0)?COL_YELLOW:COL_GREEN, 0);
    }
}

/* ---- periodic UI timer (LVGL task) -------------------------------------- */
static void ui_tick(lv_timer_t *t)
{
    (void)t;
    if (u.view_mode == RECON_MODE_DRONE_ID){
        u.sweep_deg = (u.sweep_deg + 6) % 360;   /* ~ sweep */
        draw_radar();
    }
    if (u.dirty){
        u.dirty=false;
        if (u.view_mode==RECON_MODE_WIFI_SNIFF) refresh_wifi();
        else if (u.view_mode==RECON_MODE_BLE_SCAN) refresh_ble();
        else if (u.view_mode==RECON_MODE_DRONE_ID) refresh_drone_list();
    }
}

/* ---- construction ------------------------------------------------------- */
static lv_obj_t *make_table(lv_obj_t *parent, int cols)
{
    lv_obj_t *tb=lv_table_create(parent);
    lv_obj_set_width(tb, lv_pct(100));
    lv_obj_set_flex_grow(tb,1);
    lv_obj_set_style_bg_color(tb, COL_BG, LV_PART_ITEMS);
    lv_obj_set_style_text_color(tb, COL_GREEN, LV_PART_ITEMS);
    lv_obj_set_style_border_color(tb, COL_DGREEN, LV_PART_ITEMS);
    lv_table_set_col_cnt(tb, cols);
    return tb;
}

lv_obj_t *recon_ui_create(lv_obj_t *parent)
{
    u.root=lv_obj_create(parent);
    lv_obj_remove_style_all(u.root);
    lv_obj_set_size(u.root, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(u.root, COL_BG, 0);
    lv_obj_set_style_bg_opa(u.root, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(u.root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(u.root, 4, 0);

    /* mode bar */
    lv_obj_t *bar=lv_obj_create(u.root);
    lv_obj_remove_style_all(bar);
    lv_obj_set_width(bar, lv_pct(100)); lv_obj_set_height(bar, 44);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_gap(bar, 4, 0);
    static const char *names[4]={"NORMAL","WiFi Sniff","BLE Scan","Drone Radar"};
    for (int i=0;i<4;i++){
        u.btn[i]=lv_btn_create(bar);
        lv_obj_set_flex_grow(u.btn[i],1); lv_obj_set_height(u.btn[i],40);
        lv_obj_set_style_bg_color(u.btn[i], COL_DGREEN, 0);
        lv_obj_set_style_radius(u.btn[i], 3, 0);
        lv_obj_add_event_cb(u.btn[i], mode_btn_cb, LV_EVENT_CLICKED, (void*)(intptr_t)i);
        lv_obj_t *lb=lv_label_create(u.btn[i]);
        lv_label_set_text(lb, names[i]);
        lv_obj_set_style_text_color(lb, COL_BG, 0);
        lv_obj_center(lb);
    }

    /* suspended banner */
    u.banner=lv_label_create(u.root);
    lv_obj_set_style_text_color(u.banner, COL_YELLOW, 0);
    lv_label_set_long_mode(u.banner, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(u.banner, lv_pct(100));
    lv_obj_add_flag(u.banner, LV_OBJ_FLAG_HIDDEN);

    /* --- WiFi view --- */
    u.view_wifi=lv_obj_create(u.root);
    lv_obj_remove_style_all(u.view_wifi);
    lv_obj_set_width(u.view_wifi, lv_pct(100)); lv_obj_set_flex_grow(u.view_wifi,1);
    lv_obj_set_flex_flow(u.view_wifi, LV_FLEX_FLOW_COLUMN);
    u.wifi_counts=lv_label_create(u.view_wifi);
    lv_obj_set_style_text_color(u.wifi_counts, COL_GREEN, 0);
    lv_label_set_text(u.wifi_counts,"APs:0");
    u.ap_table=make_table(u.view_wifi,4);

    /* --- BLE view --- */
    u.view_ble=lv_obj_create(u.root);
    lv_obj_remove_style_all(u.view_ble);
    lv_obj_set_width(u.view_ble, lv_pct(100)); lv_obj_set_flex_grow(u.view_ble,1);
    lv_obj_set_flex_flow(u.view_ble, LV_FLEX_FLOW_COLUMN);
    u.ble_table=make_table(u.view_ble,3);

    /* --- Drone view: radar canvas (left) + list (right) --- */
    u.view_drone=lv_obj_create(u.root);
    lv_obj_remove_style_all(u.view_drone);
    lv_obj_set_width(u.view_drone, lv_pct(100)); lv_obj_set_flex_grow(u.view_drone,1);
    lv_obj_set_flex_flow(u.view_drone, LV_FLEX_FLOW_ROW);

    lv_obj_t *left=lv_obj_create(u.view_drone);
    lv_obj_remove_style_all(left);
    lv_obj_set_size(left, RADAR_SZ+8, lv_pct(100));
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    u.drone_alert=lv_label_create(left);
    lv_obj_set_style_text_color(u.drone_alert, COL_GREEN, 0);
    lv_label_set_text(u.drone_alert,"scanning for Remote ID\xE2\x80\xA6");
    u.radar=lv_canvas_create(left);
    size_t bufsz = (size_t)RADAR_SZ*RADAR_SZ*2 + 64;
    u.radar_buf = heap_caps_malloc(bufsz, MALLOC_CAP_SPIRAM);
    if (!u.radar_buf) u.radar_buf = heap_caps_malloc(bufsz, MALLOC_CAP_8BIT);
    if (u.radar_buf) {
        lv_canvas_set_buffer(u.radar, u.radar_buf, RADAR_SZ, RADAR_SZ, LV_COLOR_FORMAT_RGB565);
        lv_canvas_fill_bg(u.radar, COL_BG, LV_OPA_COVER);
    } else ESP_LOGE(TAG,"radar buffer alloc failed");

    lv_obj_t *right=lv_obj_create(u.view_drone);
    lv_obj_remove_style_all(right);
    lv_obj_set_flex_grow(right,1); lv_obj_set_height(right, lv_pct(100));
    lv_obj_set_flex_flow(right, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_left(right,6,0);
    lv_obj_t *dh=lv_label_create(right);
    lv_obj_set_style_text_color(dh, COL_YELLOW, 0);
    lv_label_set_text(dh,"DETECTED DRONES");
    u.drone_list=lv_obj_create(right);
    lv_obj_remove_style_all(u.drone_list);
    lv_obj_set_width(u.drone_list, lv_pct(100)); lv_obj_set_flex_grow(u.drone_list,1);
    lv_obj_set_flex_flow(u.drone_list, LV_FLEX_FLOW_COLUMN);

    u.timer=lv_timer_create(ui_tick, 80, NULL);
    show_view(RECON_MODE_NORMAL);
    recon_client_get_caps();
    ESP_LOGI(TAG,"recon page created");
    return u.root;
}
