/*
 * recon_ui.c  --  P4 "Recon" LVGL 9 page with an animated drone radar.
 *
 * All LVGL work happens on the LVGL task (the refresh timer). The recon_client
 * runs on its own task and only sets a dirty flag via recon_ui_mark_dirty().
 *
 * Drone Radar view (DRONE_ID mode) is the showpiece:
 *   - cached static scope (range rings + compass N/E/S/W + range labels),
 *     memcpy'd each frame so per-frame cost is only the moving parts;
 *   - rotating sweep with a smooth multi-step fading trail;
 *   - a "sonar" detection ping that expands from the centre on every new/updated
 *     contact;
 *   - blips that breathe (pulsing radius) with a translucent glow halo;
 *   - a red targeting reticle (corner brackets + pulsing ring) + heading vector
 *     on the newest contact;
 *   - an operator/pilot marker (diamond, dashed tie-line) when the drone sends a
 *     System message with the operator location;
 *   - a live stats strip (CONTACTS / CLOSEST / SIGNAL) and a flashing alert;
 *   - detailed per-drone cards (ID, UA type, source, RSSI bar, dist, alt, spd,
 *     heading, age).
 * Everything is receive/decode-only -- nothing is transmitted.
 */
#include "recon_ui.h"
#include "recon_icons.h"
#include "recon_client.h"
#include <string.h>
#include <stdio.h>
#include <math.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"

#define TAG "recon.ui"

/* bold tab font (vendored, generated from Montserrat 700 -- see recon_font_bold.c) */
LV_FONT_DECLARE(recon_font_bold);

/* bump this on every UI change so we can see on-device/serial exactly which
 * build is running (catches stale incremental builds / duplicate page copies). */
#define RECON_UI_BUILD "r5 dronestats"

/* deck palette -- matches the Navigator app's ui.h (COL_BG / COL_YELLOW) so the
 * full-screen Recon layer reads as a native page. */
#define COL_BG      lv_color_hex(0x0B0C09)
#define COL_GREEN   lv_color_hex(0x27d07a)
#define COL_DGREEN  lv_color_hex(0x0d5a38)
#define COL_YELLOW  lv_color_hex(0xE8C21E)
#define COL_RED     lv_color_hex(0xff4040)
#define COL_CYAN    lv_color_hex(0x35d7d7)
#define COL_GREY    lv_color_hex(0x606060)
#define COL_TILE    lv_color_hex(0x121510)
#define COL_PANEL   lv_color_hex(0x0e130d)
/* tab bar: dark inactive, raised bright-green active with a yellow cap edge */
#define COL_TABOFF  lv_color_hex(0x0f1d16)
#define COL_TABOFFB lv_color_hex(0x163026)
#define COL_TABON   lv_color_hex(0x163a2a)
#define COL_TABONB  lv_color_hex(0x1e6a49)
#define COL_TXTOFF  lv_color_hex(0x4f9e7a)
#define COL_TXTON   lv_color_hex(0xd6ffe9)

#define RADAR_SZ      300
#define RADAR_RANGE_M 2000.0f   /* edge of scope = 2 km */
#define PING_FRAMES   13        /* sonar ping lifetime (frames, ~1 s @80ms) */

enum { UV_NORMAL=0, UV_WIFI, UV_BLE, UV_DRONE, UV_FLOCK, UV_COUNT };

static struct {
    lv_obj_t *root, *banner;
    lv_obj_t *btn[UV_COUNT];
    lv_obj_t *btn_lb[UV_COUNT];
    lv_obj_t *view_normal, *view_wifi, *view_ble, *view_drone, *view_flock;
    lv_obj_t *ap_table, *ble_table, *drone_list, *drone_alert, *wifi_counts;
    lv_obj_t *flock_list, *flock_alert;
    lv_obj_t *wifi_v[5];     /* APs / Beacons / Probes / EAPOL / Channel */
    lv_obj_t *ble_v[3];      /* Devices / Named / Strongest */
    lv_obj_t *flock_sv[3];   /* HIGH / MED / LOW count labels */
    lv_obj_t *stat_val[3];       /* CONTACTS / CLOSEST / SIGNAL value labels */
    lv_obj_t *drone_sv[6];       /* SCAN STATUS panel value labels */
    int64_t   drone_t0;          /* ms when Drone scan was entered (uptime base) */
    int       drone_peak;        /* peak concurrent contacts this session */
    lv_obj_t *radar;
    lv_color_t *radar_buf;       /* live canvas buffer */
    lv_color_t *radar_bg;        /* pre-rendered static scope (memcpy source) */
    size_t      radar_bytes;
    lv_timer_t *timer;
    uint32_t   frame;
    int        sweep_deg;
    volatile bool dirty;
    int32_t    own_lat, own_lon; bool own_valid;
    int        last_drone_count;
    int64_t    ping_src_ms;      /* last_ms of the contact we last pinged for */
    int        ping_frame;       /* 0..PING_FRAMES-1 while active, else -1 */
    int        uv;               /* current UI view (UV_*) */
} u;

/* ---- helpers ------------------------------------------------------------ */
static const char *enc_str(uint8_t e)
{
    switch (e){case 0:return "OPEN";case 1:return "WEP";case 2:return "WPA";
               case 3:return "WPA2";case 4:return "WPA3";case 5:return "WPA2/3";default:return "?";}
}
static void mac_str(const uint8_t m[6], char *o){ sprintf(o,"%02X:%02X:%02X:%02X:%02X:%02X",m[0],m[1],m[2],m[3],m[4],m[5]); }

static const char *ua_type_str(uint8_t t)
{
    switch (t){
        case 1: return "Aeroplane";  case 2: return "Rotorcraft";
        case 3: return "Gyroplane";  case 4: return "Hybrid";
        case 5: return "Ornithopter";case 6: return "Glider";
        case 7: return "Kite";       case 8: return "Balloon";
        case 9: return "Balloon";    case 10:return "Airship";
        case 11:return "Parachute";  case 12:return "Rocket";
        case 13:return "Tethered";   case 14:return "Ground";
        default: return "Unknown";
    }
}
static const char *src_str(uint8_t s)
{
    switch (s){ case RECON_RID_SRC_WIFI_BEACON: return "WiFi";
                case RECON_RID_SRC_WIFI_NAN:    return "WiFi-NAN";
                case RECON_RID_SRC_BLE_LEGACY:  return "BLE";
                case RECON_RID_SRC_BLE_LONG:    return "BLE-L";
                default: return "?"; }
}

void recon_ui_set_own_pos(int32_t lat,int32_t lon,bool v){ u.own_lat=lat; u.own_lon=lon; u.own_valid=v; }
void recon_ui_mark_dirty(void){ u.dirty = true; }

/* ---- view switching ----------------------------------------------------- */
static void show_view(int uv)
{
    u.uv = uv;
    lv_obj_add_flag(u.view_normal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(u.view_wifi,  LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(u.view_ble,   LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(u.view_drone, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(u.view_flock, LV_OBJ_FLAG_HIDDEN);
    if (uv == UV_NORMAL) lv_obj_clear_flag(u.view_normal, LV_OBJ_FLAG_HIDDEN);
    if (uv == UV_WIFI)  lv_obj_clear_flag(u.view_wifi,  LV_OBJ_FLAG_HIDDEN);
    if (uv == UV_BLE)   lv_obj_clear_flag(u.view_ble,   LV_OBJ_FLAG_HIDDEN);
    if (uv == UV_DRONE) lv_obj_clear_flag(u.view_drone, LV_OBJ_FLAG_HIDDEN);
    if (uv == UV_FLOCK) lv_obj_clear_flag(u.view_flock, LV_OBJ_FLAG_HIDDEN);

    if (uv == UV_NORMAL) {
        lv_obj_add_flag(u.banner, LV_OBJ_FLAG_HIDDEN);
    } else if (uv == UV_BLE) {
        /* BLE runs on the P4's NimBLE host; the C6 radio stays in NORMAL. */
        lv_label_set_text(u.banner, "BLE SCANNING ON P4  \xE2\x80\xA2  Wi-Fi unaffected  \xE2\x80\xA2  keyboard still active");
        lv_obj_clear_flag(u.banner, LV_OBJ_FLAG_HIDDEN);
    } else if (uv == UV_FLOCK) {
        lv_label_set_text(u.banner, "FLOCK DETECTOR  \xE2\x80\xA2  passive Wi-Fi + BLE signature scan  \xE2\x80\xA2  nothing transmitted");
        lv_obj_clear_flag(u.banner, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_label_set_text(u.banner, "RADIO IN RECON MODE  \xE2\x80\xA2  normal Wi-Fi suspended  \xE2\x80\xA2  GPS & LoRa live");
        lv_obj_clear_flag(u.banner, LV_OBJ_FLAG_HIDDEN);
    }
    for (int i=0;i<UV_COUNT;i++){
        bool on=(i==uv);
        lv_obj_set_style_bg_color(u.btn[i], on?COL_TABON:COL_TABOFF, 0);
        lv_obj_set_style_border_color(u.btn[i], on?COL_TABONB:COL_TABOFFB, 0);
        /* active tab gets a bright hazard-yellow top cap; inactive a thin frame */
        if (on){
            lv_obj_set_style_border_side(u.btn[i],
                LV_BORDER_SIDE_FULL | LV_BORDER_SIDE_TOP, 0);
            lv_obj_set_style_outline_width(u.btn[i], 0, 0);
            lv_obj_set_style_border_width(u.btn[i], 1, 0);
            /* yellow cap drawn as a top outline so it reads as a raised edge */
            lv_obj_set_style_outline_color(u.btn[i], COL_YELLOW, 0);
            lv_obj_set_style_outline_width(u.btn[i], 2, 0);
            lv_obj_set_style_outline_pad(u.btn[i], -2, 0);
        } else {
            lv_obj_set_style_border_side(u.btn[i], LV_BORDER_SIDE_FULL, 0);
            lv_obj_set_style_border_width(u.btn[i], 1, 0);
            lv_obj_set_style_outline_width(u.btn[i], 0, 0);
        }
        if (u.btn_lb[i])
            lv_obj_set_style_text_color(u.btn_lb[i], on?COL_TXTON:COL_TXTOFF, 0);
    }
    u.dirty = true;   /* repopulate the view we just switched to (tables/lists/placeholder) */
}

static void mode_btn_cb(lv_event_t *e)
{
    int uv = (int)(intptr_t)lv_event_get_user_data(e);
    /* clear any prior local-BLE scan; re-armed below for the modes that use it */
    recon_client_local_ble(false);
    switch (uv) {
    case UV_WIFI:
        recon_client_set_mode(RECON_MODE_WIFI_SNIFF);
        recon_client_channel_hop(true, 300);
        recon_client_sniff(true, RECON_SNIFF_ALL);
        break;
    case UV_BLE:
        /* BLE lives on the P4; keep the C6 radio in NORMAL (Wi-Fi unaffected). */
        recon_client_set_mode(RECON_MODE_NORMAL);
        recon_client_local_ble(true);
        break;
    case UV_DRONE:
        /* C6 decodes Wi-Fi Remote ID; the P4 decodes BLE Remote ID. */
        recon_client_set_mode(RECON_MODE_DRONE_ID);
        recon_client_drone(true);
        recon_client_local_ble(true);
        u.drone_t0 = esp_timer_get_time()/1000;   /* start uptime clock */
        u.drone_peak = 0;
        break;
    case UV_FLOCK:
        /* Passive Flock detect: C6 sniffs all Wi-Fi (beacons + probes), the P4
         * scans BLE. recon_client matches both against the Flock signatures. */
        recon_client_set_mode(RECON_MODE_WIFI_SNIFF);
        recon_client_channel_hop(true, 300);
        recon_client_sniff(true, RECON_SNIFF_ALL);
        recon_client_local_ble(true);
        break;
    default: /* NORMAL */
        recon_client_set_mode(RECON_MODE_NORMAL);
        recon_client_stop();
        break;
    }
    show_view(uv);
}

/* ---- geo ---------------------------------------------------------------- */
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

/* polar (bearing deg, radius px) -> canvas point, North up, clockwise. */
static inline void polar(int cx,int cy,float br_deg,float r,int *px,int *py)
{
    float rad=br_deg*(float)M_PI/180.0f;
    *px = cx + (int)(r*sinf(rad));
    *py = cy - (int)(r*cosf(rad));
}

/* ---- static scope background (drawn once, memcpy'd each frame) ----------- */
static void radar_render_static(void)
{
    const int cx=RADAR_SZ/2, cy=RADAR_SZ/2, rmax=RADAR_SZ/2-10;
    lv_canvas_fill_bg(u.radar, COL_BG, LV_OPA_COVER);
    lv_layer_t layer; lv_canvas_init_layer(u.radar, &layer);

    /* soft HUD glow: translucent filled discs fading outward so the scope reads
     * as a lit display rather than thin line-art */
    for (int k=3;k>=1;k--){
        lv_draw_rect_dsc_t g; lv_draw_rect_dsc_init(&g);
        g.bg_color=COL_GREEN; g.radius=LV_RADIUS_CIRCLE;
        g.bg_opa=(lv_opa_t)(10 + (3-k)*9);     /* brighter toward centre */
        int rr=rmax*k/3;
        lv_area_t ga={cx-rr,cy-rr,cx+rr,cy+rr};
        lv_draw_rect(&layer,&g,&ga);
    }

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

    const lv_font_t *font = lv_obj_get_style_text_font(u.root, LV_PART_MAIN);

    /* compass letters */
    lv_draw_label_dsc_t t; lv_draw_label_dsc_init(&t);
    t.font=font; t.color=COL_GREEN;
    struct { const char *s; int x,y; } comp[4] = {
        {"N", cx-4,      2},
        {"S", cx-4,      RADAR_SZ-18},
        {"E", RADAR_SZ-14, cy-9},
        {"W", 3,         cy-9},
    };
    for (int i=0;i<4;i++){
        t.text=comp[i].s;
        lv_area_t ar={comp[i].x,comp[i].y,comp[i].x+16,comp[i].y+16};
        lv_draw_label(&layer,&t,&ar);
    }

    /* range labels up the north axis (0.7k / 1.3k / 2k) */
    t.color=COL_GREY;
    static const char *rl[3]={"0.7k","1.3k","2k"};
    for (int k=1;k<=3;k++){
        int ry=cy-rmax*k/3;
        t.text=rl[k-1];
        lv_area_t ar={cx+3, ry-2, cx+40, ry+14};
        lv_draw_label(&layer,&t,&ar);
    }

    lv_canvas_finish_layer(u.radar, &layer);
    if (u.radar_bg) memcpy(u.radar_bg, u.radar_buf, u.radar_bytes);
}

/* solid little drone sprite on the scope: filled body + arms + rotor discs with
 * spinning blade bars (not line-art). col red when it's the newest contact. */
static void draw_drone_sprite(lv_layer_t *L,int px,int py,lv_color_t col,bool alert,uint32_t f)
{
    int arm = alert?9:7;
    int hub[4][2] = {{px-arm,py-arm},{px+arm,py-arm},{px-arm,py+arm},{px+arm,py+arm}};
    lv_draw_line_dsc_t l; lv_draw_line_dsc_init(&l); l.color=col; l.width=2;
    for (int i=0;i<4;i++){ l.p1.x=px; l.p1.y=py; l.p2.x=hub[i][0]; l.p2.y=hub[i][1]; lv_draw_line(L,&l); }
    /* filled body */
    lv_draw_rect_dsc_t bd; lv_draw_rect_dsc_init(&bd);
    bd.bg_color=col; bd.bg_opa=LV_OPA_COVER; bd.radius=2;
    int bw=alert?5:4;
    lv_area_t ba={px-bw,py-bw+1,px+bw,py+bw-1}; lv_draw_rect(L,&bd,&ba);
    /* filled rotor discs + spinning blades */
    int rr=alert?4:3;
    for (int i=0;i<4;i++){
        lv_draw_rect_dsc_t rd; lv_draw_rect_dsc_init(&rd);
        rd.bg_color=col; rd.bg_opa=LV_OPA_50; rd.radius=LV_RADIUS_CIRCLE;
        lv_area_t a={hub[i][0]-rr,hub[i][1]-rr,hub[i][0]+rr,hub[i][1]+rr};
        lv_draw_rect(L,&rd,&a);
        float ang=f*0.9f + i*1.2f;
        int bx=(int)(rr*cosf(ang)), by=(int)(rr*sinf(ang));
        lv_draw_line_dsc_t bl; lv_draw_line_dsc_init(&bl); bl.color=col; bl.width=1;
        bl.p1.x=hub[i][0]-bx; bl.p1.y=hub[i][1]-by; bl.p2.x=hub[i][0]+bx; bl.p2.y=hub[i][1]+by;
        lv_draw_line(L,&bl);
    }
}

/* ---- live radar frame --------------------------------------------------- */
static void draw_radar(void)
{
    if (!u.radar_buf) return;
    const int cx=RADAR_SZ/2, cy=RADAR_SZ/2, rmax=RADAR_SZ/2-10;

    /* start from the cached static scope (or redraw it if the cache alloc
     * failed, so the rings/compass still show) */
    if (u.radar_bg) memcpy(u.radar_buf, u.radar_bg, u.radar_bytes);
    else            radar_render_static();

    lv_layer_t layer; lv_canvas_init_layer(u.radar, &layer);

    /* sonar detection ping: expanding ring from centre */
    if (u.ping_frame >= 0){
        float ph = (float)u.ping_frame/(float)PING_FRAMES;   /* 0..1 */
        lv_draw_arc_dsc_t pa; lv_draw_arc_dsc_init(&pa);
        pa.color=COL_CYAN; pa.width=2; pa.center.x=cx; pa.center.y=cy;
        pa.radius=(int)(ph*rmax); pa.start_angle=0; pa.end_angle=360;
        pa.opa=(lv_opa_t)(LV_OPA_COVER*(1.0f-ph));
        if (pa.radius>2) lv_draw_arc(&layer,&pa);
    }

    /* sweep line + fading trail (finer steps for a smooth comet tail) */
    for (int tdeg=0; tdeg<=48; tdeg+=6){
        int ang=(u.sweep_deg - tdeg + 360)%360;
        lv_draw_line_dsc_t sl; lv_draw_line_dsc_init(&sl);
        sl.color=COL_GREEN; sl.width=(tdeg==0)?2:1;
        sl.opa=(lv_opa_t)(LV_OPA_COVER - tdeg*5);
        int ex,ey; polar(cx,cy,(float)ang,(float)rmax,&ex,&ey);
        sl.p1.x=cx; sl.p1.y=cy; sl.p2.x=ex; sl.p2.y=ey;
        lv_draw_line(&layer,&sl);
    }

    /* drones */
    rc_drone_t dr[RC_DRONE_MAX];
    int n = recon_client_get_drones(dr, RC_DRONE_MAX);
    int64_t newest=-1; int newest_i=-1;
    for (int i=0;i<n;i++) if (dr[i].last_ms>newest){ newest=dr[i].last_ms; newest_i=i; }

    /* breathing factor shared by all blips */
    float breathe = 0.5f + 0.5f*sinf(u.frame*0.35f);

    for (int i=0;i<n;i++){
        bool alert=(i==newest_i);
        float br, dist; bool real=false;
        if ((dr[i].drone.have & 2) && bearing_dist(dr[i].drone.uav_lat_1e7, dr[i].drone.uav_lon_1e7, &br,&dist))
            real=true;
        float r;
        if (real){ r = fminf(dist/RADAR_RANGE_M,1.0f)*rmax; }
        else {
            int rssi = dr[i].drone.rssi ? dr[i].drone.rssi : -90;
            float frac = (rssi + 100)/60.0f; if(frac<0)frac=0; if(frac>1)frac=1;
            r = (1.0f-frac)*rmax;                 /* stronger = closer */
            uint32_t h=0; for(int k=0;k<6;k++) h=h*31+dr[i].drone.mac[k];
            br = (float)(h%360);
        }
        int px,py; polar(cx,cy,br,r,&px,&py);
        lv_color_t col = alert?COL_RED:COL_YELLOW;

        /* operator (pilot) marker + tie-line, when a System msg carried it */
        if ((dr[i].drone.have & 4) && u.own_valid){
            float obr,odist;
            if (bearing_dist(dr[i].drone.op_lat_1e7, dr[i].drone.op_lon_1e7, &obr,&odist)){
                float orr=fminf(odist/RADAR_RANGE_M,1.0f)*rmax;
                int ox,oy; polar(cx,cy,obr,orr,&ox,&oy);
                lv_draw_line_dsc_t tl; lv_draw_line_dsc_init(&tl);
                tl.color=COL_CYAN; tl.width=1; tl.opa=LV_OPA_60; tl.dash_width=3; tl.dash_gap=3;
                tl.p1.x=px; tl.p1.y=py; tl.p2.x=ox; tl.p2.y=oy; lv_draw_line(&layer,&tl);
                /* diamond */
                lv_draw_line_dsc_t dl; lv_draw_line_dsc_init(&dl); dl.color=COL_CYAN; dl.width=1;
                int d=4;
                dl.p1.x=ox;   dl.p1.y=oy-d; dl.p2.x=ox+d; dl.p2.y=oy;   lv_draw_line(&layer,&dl);
                dl.p1.x=ox+d; dl.p1.y=oy;   dl.p2.x=ox;   dl.p2.y=oy+d; lv_draw_line(&layer,&dl);
                dl.p1.x=ox;   dl.p1.y=oy+d; dl.p2.x=ox-d; dl.p2.y=oy;   lv_draw_line(&layer,&dl);
                dl.p1.x=ox-d; dl.p1.y=oy;   dl.p2.x=ox;   dl.p2.y=oy-d; lv_draw_line(&layer,&dl);
            }
        }

        /* glow halo (translucent, breathing) */
        lv_draw_arc_dsc_t gl; lv_draw_arc_dsc_init(&gl);
        gl.color=col; gl.width=3; gl.center.x=px; gl.center.y=py;
        gl.radius=(int)(9 + breathe*4); gl.start_angle=0; gl.end_angle=360;
        gl.opa=(lv_opa_t)(alert?LV_OPA_50:LV_OPA_30);
        lv_draw_arc(&layer,&gl);

        /* heading vector (location known) */
        if (dr[i].drone.have & 2){
            int hx,hy; polar(px,py,(float)dr[i].drone.heading_deg,16.0f,&hx,&hy);
            lv_draw_line_dsc_t hv; lv_draw_line_dsc_init(&hv);
            hv.color=col; hv.width=2; hv.p1.x=px; hv.p1.y=py; hv.p2.x=hx; hv.p2.y=hy;
            lv_draw_line(&layer,&hv);
        }

        /* solid drone sprite (replaces the old dot blip) */
        draw_drone_sprite(&layer,px,py,col,alert,u.frame);

        /* targeting reticle on the newest contact (corner brackets + ring) */
        if (alert){
            int b=12, a2=5;
            lv_draw_line_dsc_t br_; lv_draw_line_dsc_init(&br_); br_.color=COL_RED; br_.width=2;
            int corx[4]={-1,1,-1,1}, cory[4]={-1,-1,1,1};
            for (int c=0;c<4;c++){
                int qx=px+corx[c]*b, qy=py+cory[c]*b;
                br_.p1.x=qx; br_.p1.y=qy; br_.p2.x=qx-corx[c]*a2; br_.p2.y=qy; lv_draw_line(&layer,&br_);
                br_.p1.x=qx; br_.p1.y=qy; br_.p2.x=qx; br_.p2.y=qy-cory[c]*a2; lv_draw_line(&layer,&br_);
            }
            lv_draw_arc_dsc_t ra; lv_draw_arc_dsc_init(&ra);
            ra.color=COL_RED; ra.width=1; ra.center.x=px; ra.center.y=py;
            ra.radius=(int)(13+breathe*3); ra.start_angle=0; ra.end_angle=360;
            ra.opa=LV_OPA_70; lv_draw_arc(&layer,&ra);
        }

        if (!real){  /* dashed ring = bearing estimated from RSSI, not GPS-true */
            lv_draw_arc_dsc_t ea; lv_draw_arc_dsc_init(&ea);
            ea.color=COL_GREY; ea.width=1; ea.center.x=px; ea.center.y=py; ea.radius=10;
            ea.start_angle=0; ea.end_angle=360; lv_draw_arc(&layer,&ea);
        }
    }
    lv_canvas_finish_layer(u.radar, &layer);
    /* We paint by memcpy'ing the cached scope into the buffer (not fill_bg,
     * which used to invalidate for us), so tell LVGL to repaint the widget --
     * without this the canvas shows a frozen first frame (no animation). */
    lv_obj_invalidate(u.radar);

    /* alert banner above radar -- flashes red while contacts are present */
    if (n > 0){
        char t[64];
        snprintf(t,sizeof(t),LV_SYMBOL_WARNING " %d DRONE%s DETECTED", n, n==1?"":"S");
        lv_label_set_text(u.drone_alert, t);
        bool on = (u.frame/4)&1;
        lv_obj_set_style_text_color(u.drone_alert, on?COL_RED:COL_YELLOW, 0);
    } else {
        /* animated scanning dots */
        static const char *dots[4]={"",".","..","..."};
        char t[48];
        snprintf(t,sizeof(t),"scanning for Remote ID%s", dots[(u.frame/4)&3]);
        lv_label_set_text(u.drone_alert, t);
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
    char v[16];
    snprintf(v,sizeof(v),"%d",n);                              lv_label_set_text(u.wifi_v[0],v);
    snprintf(v,sizeof(v),"%lu",(unsigned long)c.beacons);      lv_label_set_text(u.wifi_v[1],v);
    snprintf(v,sizeof(v),"%lu",(unsigned long)c.probes);       lv_label_set_text(u.wifi_v[2],v);
    snprintf(v,sizeof(v),"%lu",(unsigned long)c.eapol);        lv_label_set_text(u.wifi_v[3],v);
    snprintf(v,sizeof(v),"%u",c.channel);                      lv_label_set_text(u.wifi_v[4],v);
    if (u.wifi_counts){
        char buf[48]; snprintf(buf,sizeof(buf),LV_SYMBOL_WIFI " ACCESS POINTS \xC2\xB7 %d",n);
        lv_label_set_text(u.wifi_counts,buf);
    }
}

static void refresh_ble(void)
{
    rc_ble_t b[RC_BLE_MAX];
    int n=recon_client_get_bles(b,RC_BLE_MAX);
    lv_table_set_row_cnt(u.ble_table, n+1);
    lv_table_set_cell_value(u.ble_table,0,0,"NAME");
    lv_table_set_cell_value(u.ble_table,0,1,"RSSI");
    lv_table_set_cell_value(u.ble_table,0,2,"ADDR");
    int named=0, best=-127; bool have=false;
    for (int i=0;i<n;i++){
        char addr[18]; mac_str(b[i].ble.addr,addr);
        char rs[6]; snprintf(rs,sizeof(rs),"%d",b[i].ble.rssi);
        lv_table_set_cell_value(u.ble_table,i+1,0,b[i].ble.name_len?b[i].ble.name:"<no name>");
        lv_table_set_cell_value(u.ble_table,i+1,1,rs);
        lv_table_set_cell_value(u.ble_table,i+1,2,addr);
        if (b[i].ble.name_len) named++;
        if (b[i].ble.rssi){ if(b[i].ble.rssi>best) best=b[i].ble.rssi; have=true; }
    }
    char v[16];
    snprintf(v,sizeof(v),"%d",n);      lv_label_set_text(u.ble_v[0],v);
    snprintf(v,sizeof(v),"%d",named);  lv_label_set_text(u.ble_v[1],v);
    if (have) snprintf(v,sizeof(v),"%ddBm",best); else strcpy(v,"--");
    lv_label_set_text(u.ble_v[2],v);
}

/* one detailed drone card */
static void add_drone_card(int i, const rc_drone_t *d, bool newest, int64_t now_ms)
{
    lv_obj_t *card=lv_obj_create(u.drone_list);
    lv_obj_remove_style_all(card);
    lv_obj_set_width(card, lv_pct(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(card, 5, 0);
    lv_obj_set_style_pad_row(card, 1, 0);
    lv_obj_set_style_margin_bottom(card, 4, 0);
    lv_obj_set_style_radius(card, 4, 0);
    lv_obj_set_style_bg_color(card, COL_TILE, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, newest?2:1, 0);
    lv_obj_set_style_border_color(card, newest?COL_RED:COL_DGREEN, 0);

    char id[22]; memcpy(id,d->drone.uas_id,21); id[21]=0;
    if (!id[0]) strcpy(id,"(no id)");
    char l1[96];
    snprintf(l1,sizeof(l1),"%s%s  %s  [%s]", newest?LV_SYMBOL_WARNING " ":"",
             id, ua_type_str(d->drone.ua_type), src_str(d->drone.src));
    lv_obj_t *t1=lv_label_create(card);
    lv_label_set_long_mode(t1, LV_LABEL_LONG_DOT);
    lv_obj_set_width(t1, lv_pct(100));
    lv_label_set_text(t1,l1);
    lv_obj_set_style_text_color(t1, newest?COL_RED:COL_YELLOW, 0);

    /* RSSI bar: -100..-30 dBm -> 0..100% */
    int rssi=d->drone.rssi;
    int pct=(rssi+100)*100/70; if(pct<0)pct=0; if(pct>100)pct=100;
    char bar[11]; int filled=pct/10;
    for(int k=0;k<10;k++) bar[k]=(k<filled)?'|':'.';
    bar[10]=0;

    char l2[128];
    int age=(int)((now_ms - d->last_ms)/1000); if(age<0)age=0;
    if (d->drone.have & 2)
        snprintf(l2,sizeof(l2),"%s %ddBm  %.4f,%.4f  %dm  %dkm/h  hdg %u  %ds",
                 bar, rssi, d->drone.uav_lat_1e7/1e7, d->drone.uav_lon_1e7/1e7,
                 (int)d->drone.uav_alt_m, (int)(d->drone.speed_cms*36/1000),
                 d->drone.heading_deg, age);
    else
        snprintf(l2,sizeof(l2),"%s %ddBm  (no GPS yet)  %ds", bar, rssi, age);
    lv_obj_t *t2=lv_label_create(card);
    lv_label_set_long_mode(t2, LV_LABEL_LONG_DOT);
    lv_obj_set_width(t2, lv_pct(100));
    lv_label_set_text(t2,l2);
    lv_obj_set_style_text_color(t2, COL_GREEN, 0);
}

/* Live stats strip — recomputed every frame (not just on data change) so the
 * DRONES/CLOSEST/SIGNAL tiles stay current. Only re-sets a label when its text
 * actually changes, to avoid needless invalidation. */
static void update_drone_stats(void)
{
    rc_drone_t d[RC_DRONE_MAX];
    int n=recon_client_get_drones(d,RC_DRONE_MAX);
    float best_dist=1e9f; bool have_dist=false; int best_rssi=-127; bool have_rssi=false;
    for (int i=0;i<n;i++){
        if (d[i].drone.rssi){ if(d[i].drone.rssi>best_rssi) best_rssi=d[i].drone.rssi; have_rssi=true; }
        float br,dist;
        if ((d[i].drone.have & 2) && bearing_dist(d[i].drone.uav_lat_1e7,d[i].drone.uav_lon_1e7,&br,&dist)){
            if (dist<best_dist) best_dist=dist;
            have_dist=true;
        }
    }
    char v[16];
    snprintf(v,sizeof(v),"%d",n);
    if (strcmp(lv_label_get_text(u.stat_val[0]),v)) lv_label_set_text(u.stat_val[0], v);

    if (have_dist){
        if (best_dist>=1000.0f) snprintf(v,sizeof(v),"%.1fkm",best_dist/1000.0f);
        else                    snprintf(v,sizeof(v),"%dm",(int)best_dist);
    } else strcpy(v, u.own_valid?"--":"no GPS");
    if (strcmp(lv_label_get_text(u.stat_val[1]),v)) lv_label_set_text(u.stat_val[1], v);

    if (have_rssi) snprintf(v,sizeof(v),"%ddBm",best_rssi); else strcpy(v,"--");
    if (strcmp(lv_label_get_text(u.stat_val[2]),v)) lv_label_set_text(u.stat_val[2], v);

    /* --- SCAN STATUS panel: all live, no placeholders --- */
    if (!u.drone_sv[0]) return;
    int64_t now_ms = esp_timer_get_time()/1000;

    /* per-source contact split + strongest contact's basic-ID */
    int wifi_n=0, ble_n=0, strongest_i=-1; int strongest_rssi=-127;
    int64_t newest=-1;
    for (int i=0;i<n;i++){
        uint8_t s=d[i].drone.src;
        if (s==RECON_RID_SRC_BLE_LEGACY || s==RECON_RID_SRC_BLE_LONG) ble_n++; else wifi_n++;
        if (d[i].drone.rssi && d[i].drone.rssi>strongest_rssi){ strongest_rssi=d[i].drone.rssi; strongest_i=i; }
        if (d[i].last_ms>newest) newest=d[i].last_ms;
    }
    if (n>u.drone_peak) u.drone_peak=n;

    /* uptime mm:ss */
    if (u.drone_t0){
        int sec=(int)((now_ms-u.drone_t0)/1000); if(sec<0)sec=0;
        snprintf(v,sizeof(v),"%d:%02d",sec/60,sec%60);
    } else strcpy(v,"--");
    if (strcmp(lv_label_get_text(u.drone_sv[0]),v)) lv_label_set_text(u.drone_sv[0], v);

    snprintf(v,sizeof(v),"%d",wifi_n);
    if (strcmp(lv_label_get_text(u.drone_sv[1]),v)) lv_label_set_text(u.drone_sv[1], v);
    snprintf(v,sizeof(v),"%d",ble_n);
    if (strcmp(lv_label_get_text(u.drone_sv[2]),v)) lv_label_set_text(u.drone_sv[2], v);
    snprintf(v,sizeof(v),"%d",u.drone_peak);
    if (strcmp(lv_label_get_text(u.drone_sv[3]),v)) lv_label_set_text(u.drone_sv[3], v);

    /* last contact age */
    if (newest>=0){
        int age=(int)((now_ms-newest)/1000); if(age<0)age=0;
        if (age<1) strcpy(v,"now");
        else if (age<60) snprintf(v,sizeof(v),"%ds ago",age);
        else snprintf(v,sizeof(v),"%dm ago",age/60);
    } else strcpy(v,"none");
    if (strcmp(lv_label_get_text(u.drone_sv[4]),v)) lv_label_set_text(u.drone_sv[4], v);

    /* strongest contact basic-ID (or its MAC tail if no ID yet) */
    char idv[20];
    if (strongest_i>=0){
        if (d[strongest_i].drone.uas_id[0])
            snprintf(idv,sizeof(idv),"%.18s",d[strongest_i].drone.uas_id);
        else {
            const uint8_t *m=d[strongest_i].drone.mac;
            snprintf(idv,sizeof(idv),"%02X:%02X:%02X",m[3],m[4],m[5]);
        }
    } else strcpy(idv,"--");
    if (strcmp(lv_label_get_text(u.drone_sv[5]),idv)) lv_label_set_text(u.drone_sv[5], idv);
}

static void refresh_drone_list(void)
{
    rc_drone_t d[RC_DRONE_MAX];
    int n=recon_client_get_drones(d,RC_DRONE_MAX);
    int64_t now_ms=esp_timer_get_time()/1000;
    int newest_i=-1; int64_t newest=-1;
    for (int i=0;i<n;i++) if (d[i].last_ms>newest){ newest=d[i].last_ms; newest_i=i; }

    lv_obj_clean(u.drone_list);
    if (n==0){
        lv_obj_t *ph=lv_label_create(u.drone_list);
        lv_label_set_long_mode(ph, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(ph, lv_pct(100));
        lv_obj_set_style_text_color(ph, COL_GREY, 0);
        lv_label_set_text(ph, "No Remote-ID contacts yet.\n\nScanning Wi-Fi (C6) + BLE (P4) for drone broadcasts. Any drone that broadcasts Remote ID shows here with its ID, type, distance, altitude, speed and bearing, and as a live sprite on the scope.");
    }
    for (int i=0;i<n;i++) add_drone_card(i,&d[i], i==newest_i, now_ms);
    update_drone_stats();
}

/* ---- Flock detector list ------------------------------------------------ */
static void refresh_flock(void)
{
    rc_flock_t f[RC_FLOCK_MAX];
    int n=recon_client_get_flock(f,RC_FLOCK_MAX);
    int64_t now_ms=esp_timer_get_time()/1000;
    lv_obj_clean(u.flock_list);

    int high=0,med=0,low=0;
    for(int i=0;i<n;i++){ if(f[i].conf>=3) high++; else if(f[i].conf==2) med++; else low++; }
    char sv[8];
    snprintf(sv,sizeof(sv),"%d",high); lv_label_set_text(u.flock_sv[0],sv);
    snprintf(sv,sizeof(sv),"%d",med);  lv_label_set_text(u.flock_sv[1],sv);
    snprintf(sv,sizeof(sv),"%d",low);  lv_label_set_text(u.flock_sv[2],sv);
    if (n>0){
        char t[64];
        snprintf(t,sizeof(t),LV_SYMBOL_WARNING " %d FLOCK DEVICE%s  (%d high-confidence)",
                 n, n==1?"":"S", high);
        lv_label_set_text(u.flock_alert, t);
        lv_obj_set_style_text_color(u.flock_alert, high?COL_RED:COL_YELLOW, 0);
    } else {
        lv_label_set_text(u.flock_alert, "no Flock signatures -- area clear");
        lv_obj_set_style_text_color(u.flock_alert, COL_GREEN, 0);
    }

    for (int i=0;i<n;i++){
        lv_obj_t *card=lv_obj_create(u.flock_list);
        lv_obj_remove_style_all(card);
        lv_obj_set_width(card, lv_pct(100)); lv_obj_set_height(card, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_all(card,5,0); lv_obj_set_style_pad_row(card,1,0);
        lv_obj_set_style_margin_bottom(card,4,0); lv_obj_set_style_radius(card,4,0);
        lv_obj_set_style_bg_color(card, COL_TILE, 0); lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
        bool hot=(f[i].conf>=3);
        lv_obj_set_style_border_width(card, hot?2:1, 0);
        lv_obj_set_style_border_color(card, hot?COL_RED:COL_DGREEN, 0);

        char addr[18]; mac_str(f[i].mac,addr);
        char l1[96];
        snprintf(l1,sizeof(l1),"%s%s  [%s]  %s", hot?LV_SYMBOL_WARNING " ":"",
                 addr, f[i].band?"BLE":"WiFi", f[i].reason);
        lv_obj_t *t1=lv_label_create(card);
        lv_label_set_long_mode(t1, LV_LABEL_LONG_DOT); lv_obj_set_width(t1, lv_pct(100));
        lv_label_set_text(t1,l1);
        lv_obj_set_style_text_color(t1, hot?COL_RED:COL_YELLOW, 0);

        /* proximity from RSSI (no GPS for fixed cameras) */
        const char *prox = f[i].rssi>=-55?"VERY CLOSE": f[i].rssi>=-70?"CLOSE": f[i].rssi>=-85?"NEARBY":"FAR";
        int pct=(f[i].rssi+100)*100/70; if(pct<0)pct=0; if(pct>100)pct=100;
        char bar[11]; int fill=pct/10;
        for(int k=0;k<10;k++) bar[k]=(k<fill)?'|':'.';
        bar[10]=0;
        int age=(int)((now_ms-f[i].last_ms)/1000); if(age<0)age=0;
        char l2[96];
        snprintf(l2,sizeof(l2),"%s %ddBm  %s  conf %s  x%d  %ds",
                 bar, f[i].rssi, prox,
                 f[i].conf>=3?"HIGH":f[i].conf==2?"MED":"LOW", f[i].hits, age);
        lv_obj_t *t2=lv_label_create(card);
        lv_label_set_long_mode(t2, LV_LABEL_LONG_DOT); lv_obj_set_width(t2, lv_pct(100));
        lv_label_set_text(t2,l2);
        lv_obj_set_style_text_color(t2, COL_GREEN, 0);
    }
}

/* ---- periodic UI timer (LVGL task) -------------------------------------- */
static void ui_tick(lv_timer_t *t)
{
    (void)t;
    u.frame++;
    recon_icons_tick(u.frame);       /* keep every animated icon alive */
    if (u.uv == UV_DRONE){
        u.sweep_deg = (u.sweep_deg + 6) % 360;

        /* trigger a sonar ping when a new/updated newest contact appears */
        rc_drone_t dr[RC_DRONE_MAX];
        int n=recon_client_get_drones(dr,RC_DRONE_MAX);
        int64_t newest=-1; for(int i=0;i<n;i++) if(dr[i].last_ms>newest) newest=dr[i].last_ms;
        if (n>0 && newest!=u.ping_src_ms){ u.ping_src_ms=newest; u.ping_frame=0; }
        if (u.ping_frame>=0){ if(++u.ping_frame>=PING_FRAMES) u.ping_frame=-1; }

        draw_radar();
        update_drone_stats();        /* keep CONTACTS/CLOSEST/SIGNAL live */
    } else if (u.uv == UV_FLOCK){
        /* flash the alert label while high-confidence Flock devices are present */
        rc_flock_t f[RC_FLOCK_MAX];
        int n=recon_client_get_flock(f,RC_FLOCK_MAX);
        int high=0; for(int i=0;i<n;i++) if(f[i].conf>=3) high++;
        if (high){ bool on=(u.frame/4)&1; lv_obj_set_style_text_color(u.flock_alert, on?COL_RED:COL_YELLOW, 0); }
    }
    if (u.dirty){
        u.dirty=false;
        if (u.uv==UV_WIFI)       refresh_wifi();
        else if (u.uv==UV_BLE)   refresh_ble();
        else if (u.uv==UV_DRONE) refresh_drone_list();
        else if (u.uv==UV_FLOCK) refresh_flock();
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

/* a small stat tile: caption on top, big value below. Returns the value label. */
static lv_obj_t *make_stat_tile(lv_obj_t *parent, const char *caption)
{
    lv_obj_t *tile=lv_obj_create(parent);
    lv_obj_remove_style_all(tile);
    lv_obj_set_flex_grow(tile,1);
    lv_obj_set_height(tile, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(tile, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(tile,4,0);
    lv_obj_set_style_radius(tile,3,0);
    lv_obj_set_style_bg_color(tile, COL_TILE, 0);
    lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
    /* tactical accent: thin green frame + brighter top edge */
    lv_obj_set_style_border_width(tile,1,0);
    lv_obj_set_style_border_color(tile, COL_DGREEN, 0);
    lv_obj_t *cap=lv_label_create(tile);
    lv_label_set_text(cap,caption);
    lv_obj_set_style_text_color(cap, COL_GREY, 0);
    lv_obj_t *val=lv_label_create(tile);
    lv_label_set_text(val,"--");
    lv_obj_set_style_text_color(val, COL_YELLOW, 0);
    return val;
}

/* a framed panel with a coloured title bar; returns the scrollable body. */
static lv_obj_t *make_panel(lv_obj_t *parent, const char *title, bool cyan, int grow)
{
    lv_obj_t *p=lv_obj_create(parent);
    lv_obj_remove_style_all(p);
    lv_obj_set_flex_grow(p,grow);
    lv_obj_set_height(p, lv_pct(100));
    lv_obj_set_flex_flow(p, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_bg_color(p, COL_PANEL, 0); lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(p,1,0); lv_obj_set_style_border_color(p, COL_DGREEN, 0);
    lv_obj_set_style_radius(p,4,0);
    lv_obj_set_style_pad_all(p,0,0);

    lv_obj_t *h=lv_label_create(p);
    lv_obj_set_width(h, lv_pct(100));
    lv_label_set_text(h, title);
    lv_obj_set_style_text_color(h, COL_BG, 0);
    lv_obj_set_style_bg_color(h, cyan?COL_CYAN:COL_YELLOW, 0);
    lv_obj_set_style_bg_opa(h, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(h,5,0); lv_obj_set_style_pad_ver(h,2,0);

    lv_obj_t *b=lv_obj_create(p);
    lv_obj_remove_style_all(b);
    lv_obj_set_width(b, lv_pct(100)); lv_obj_set_flex_grow(b,1);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(b,5,0); lv_obj_set_style_pad_row(b,3,0);
    lv_obj_set_scroll_dir(b, LV_DIR_VER);
    return b;
}

/* a "key .......... value" row inside a panel body; returns the value label. */
static lv_obj_t *make_kv(lv_obj_t *parent, const char *key)
{
    lv_obj_t *row=lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, lv_pct(100)); lv_obj_set_height(row, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *k=lv_label_create(row); lv_label_set_text(k,key);
    lv_obj_set_style_text_color(k, COL_GREY, 0);
    lv_obj_t *v=lv_label_create(row); lv_label_set_text(v,"--");
    lv_obj_set_style_text_color(v, COL_GREEN, 0);
    return v;
}

/* a mode row for the NORMAL dashboard: animated icon + name + description. */
static void mode_row(lv_obj_t *parent, recon_icon_t ic, const char *name, const char *desc)
{
    lv_obj_t *row=lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, lv_pct(100)); lv_obj_set_height(row, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row,8,0);
    recon_icon_create(row, ic, 26);
    lv_obj_t *txt=lv_obj_create(row);
    lv_obj_remove_style_all(txt);
    lv_obj_set_flex_grow(txt,1); lv_obj_set_height(txt, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(txt, LV_FLEX_FLOW_COLUMN);
    lv_obj_t *nm=lv_label_create(txt); lv_label_set_text(nm,name);
    lv_obj_set_style_text_color(nm, COL_YELLOW, 0);
    lv_obj_t *ds=lv_label_create(txt); lv_label_set_text(ds,desc);
    lv_obj_set_style_text_color(ds, COL_GREY, 0);
}

lv_obj_t *recon_ui_create(lv_obj_t *parent)
{
    u.ping_frame = -1;
    recon_icons_reset();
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
    static const char *names[UV_COUNT]={"NORMAL","WiFi","BLE","Drone","Flock"};
    for (int i=0;i<UV_COUNT;i++){
        u.btn[i]=lv_btn_create(bar);
        lv_obj_set_flex_grow(u.btn[i],1); lv_obj_set_height(u.btn[i],40);
        lv_obj_set_style_bg_color(u.btn[i], COL_TABOFF, 0);
        lv_obj_set_style_bg_opa(u.btn[i], LV_OPA_COVER, 0);
        lv_obj_set_style_radius(u.btn[i], 4, 0);
        lv_obj_set_style_border_width(u.btn[i], 1, 0);
        lv_obj_set_style_border_color(u.btn[i], COL_TABOFFB, 0);
        lv_obj_set_style_shadow_width(u.btn[i], 0, 0);
        lv_obj_add_event_cb(u.btn[i], mode_btn_cb, LV_EVENT_CLICKED, (void*)(intptr_t)i);
        lv_obj_t *lb=lv_label_create(u.btn[i]);
        lv_label_set_text(lb, names[i]);
        lv_obj_set_style_text_font(lb, &recon_font_bold, 0);   /* bold */
        lv_obj_set_style_text_color(lb, COL_TXTOFF, 0);
        lv_obj_center(lb);
        u.btn_lb[i]=lb;
    }

    /* suspended banner */
    u.banner=lv_label_create(u.root);
    lv_obj_set_style_text_color(u.banner, COL_YELLOW, 0);
    lv_label_set_long_mode(u.banner, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(u.banner, lv_pct(100));
    lv_obj_add_flag(u.banner, LV_OBJ_FLAG_HIDDEN);

    /* --- NORMAL view: system dashboard + mode guide (fills the old blank tab) --- */
    u.view_normal=lv_obj_create(u.root);
    lv_obj_remove_style_all(u.view_normal);
    lv_obj_set_width(u.view_normal, lv_pct(100)); lv_obj_set_flex_grow(u.view_normal,1);
    lv_obj_set_flex_flow(u.view_normal, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(u.view_normal,6,0);
    {
        lv_obj_t *sb=make_panel(u.view_normal,"SYSTEM STATUS",false,1);
        lv_label_set_text(make_kv(sb,"C6 link"),     "ONLINE");
        lv_label_set_text(make_kv(sb,"Co-proc fw"),  "recon");
        lv_label_set_text(make_kv(sb,"Transport"),   "SDIO");
        lv_label_set_text(make_kv(sb,"GPS"),         u.own_valid?"fix":"no fix");
        lv_label_set_text(make_kv(sb,"Captures"),    "/sdcard");
        lv_label_set_text(make_kv(sb,"TX"),          "receive-only");
        lv_obj_t *bld = make_kv(sb,"UI build");
        lv_label_set_text(bld, RECON_UI_BUILD);
        lv_obj_set_style_text_color(bld, COL_GREY, 0);   /* subtle */

        lv_obj_t *mb=make_panel(u.view_normal,"MODES",true,1);
        mode_row(mb, RECON_ICON_WIFI,  "WiFi Sniff",  "APs / probes / EAPOL");
        mode_row(mb, RECON_ICON_BLE,   "BLE Scan",    "passive discovery");
        mode_row(mb, RECON_ICON_DRONE, "Drone Radar", "Remote-ID bearing scope");
        mode_row(mb, RECON_ICON_CAM,   "Flock",       "ALPR camera signatures");
    }

    /* --- WiFi view: AP table (left) + live traffic panel (right) --- */
    u.view_wifi=lv_obj_create(u.root);
    lv_obj_remove_style_all(u.view_wifi);
    lv_obj_set_width(u.view_wifi, lv_pct(100)); lv_obj_set_flex_grow(u.view_wifi,1);
    lv_obj_set_flex_flow(u.view_wifi, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(u.view_wifi,6,0);
    {
        lv_obj_t *lp=make_panel(u.view_wifi,"ACCESS POINTS",false,3);
        u.wifi_counts=NULL;   /* panel title carries the count instead */
        u.ap_table=make_table(lp,4);
        lv_table_set_col_width(u.ap_table,0,186);  /* SSID */
        lv_table_set_col_width(u.ap_table,1,52);   /* CH   */
        lv_table_set_col_width(u.ap_table,2,66);   /* RSSI */
        lv_table_set_col_width(u.ap_table,3,92);   /* ENC  */
        lv_obj_t *rp=make_panel(u.view_wifi,"TRAFFIC",true,2);
        recon_icon_create(rp, RECON_ICON_WIFI, 30);
        u.wifi_v[0]=make_kv(rp,"APs");
        u.wifi_v[1]=make_kv(rp,"Beacons");
        u.wifi_v[2]=make_kv(rp,"Probes");
        u.wifi_v[3]=make_kv(rp,"EAPOL");
        u.wifi_v[4]=make_kv(rp,"Channel");
    }

    /* --- BLE view: device table (left) + stats panel (right) --- */
    u.view_ble=lv_obj_create(u.root);
    lv_obj_remove_style_all(u.view_ble);
    lv_obj_set_width(u.view_ble, lv_pct(100)); lv_obj_set_flex_grow(u.view_ble,1);
    lv_obj_set_flex_flow(u.view_ble, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(u.view_ble,6,0);
    {
        lv_obj_t *lp=make_panel(u.view_ble,"BLE DEVICES",false,3);
        u.ble_table=make_table(lp,3);
        lv_obj_t *rp=make_panel(u.view_ble,"STATS",true,2);
        recon_icon_create(rp, RECON_ICON_BLE, 30);
        u.ble_v[0]=make_kv(rp,"Devices");
        u.ble_v[1]=make_kv(rp,"Named");
        u.ble_v[2]=make_kv(rp,"Strongest");
        lv_label_set_text(make_kv(rp,"Scan"), "passive");
        lv_obj_t *note=lv_label_create(rp);
        lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(note, lv_pct(100));
        lv_obj_set_style_text_color(note, COL_GREY, 0);
        lv_label_set_text(note, "Observer-only -- no connect / no SCAN_REQ. Keyboard unaffected.");
    }

    /* --- Drone view: radar + stats (left) + card list (right) --- */
    u.view_drone=lv_obj_create(u.root);
    lv_obj_remove_style_all(u.view_drone);
    lv_obj_set_width(u.view_drone, lv_pct(100)); lv_obj_set_flex_grow(u.view_drone,1);
    lv_obj_set_flex_flow(u.view_drone, LV_FLEX_FLOW_ROW);

    lv_obj_t *left=lv_obj_create(u.view_drone);
    lv_obj_remove_style_all(left);
    lv_obj_set_size(left, RADAR_SZ+8, lv_pct(100));
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(left,4,0);

    u.drone_alert=lv_label_create(left);
    lv_obj_set_style_text_color(u.drone_alert, COL_GREEN, 0);
    lv_label_set_text(u.drone_alert,"scanning for Remote ID");

    u.radar=lv_canvas_create(left);
    u.radar_bytes = (size_t)RADAR_SZ*RADAR_SZ*2;
    size_t bufsz = u.radar_bytes + 64;
    u.radar_buf = heap_caps_malloc(bufsz, MALLOC_CAP_SPIRAM);
    if (!u.radar_buf) u.radar_buf = heap_caps_malloc(bufsz, MALLOC_CAP_8BIT);
    u.radar_bg  = heap_caps_malloc(u.radar_bytes, MALLOC_CAP_SPIRAM);
    if (u.radar_buf) {
        lv_canvas_set_buffer(u.radar, u.radar_buf, RADAR_SZ, RADAR_SZ, LV_COLOR_FORMAT_RGB565);
        lv_canvas_fill_bg(u.radar, COL_BG, LV_OPA_COVER);
        radar_render_static();          /* pre-render the scope once */
    } else ESP_LOGE(TAG,"radar buffer alloc failed");

    lv_obj_t *right=lv_obj_create(u.view_drone);
    lv_obj_remove_style_all(right);
    lv_obj_set_flex_grow(right,1); lv_obj_set_height(right, lv_pct(100));
    lv_obj_set_flex_flow(right, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_left(right,6,0);
    lv_obj_set_style_pad_row(right,4,0);

    /* stats strip at the top of the right column (DRONES / CLOSEST / SIGNAL) --
     * moved here out of the radar column so it can never clip the scope */
    lv_obj_t *stats=lv_obj_create(right);
    lv_obj_remove_style_all(stats);
    lv_obj_set_width(stats, lv_pct(100)); lv_obj_set_height(stats, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(stats, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_gap(stats,4,0);
    u.stat_val[0]=make_stat_tile(stats,"DRONES");
    u.stat_val[1]=make_stat_tile(stats,"CLOSEST");
    u.stat_val[2]=make_stat_tile(stats,"SIGNAL");

    /* SCAN STATUS panel -- live session telemetry, fills the right column so the
     * tab reads full even with zero contacts. Every row is driven by real data
     * in update_drone_stats() (no placeholders). */
    {
        lv_obj_t *sp=lv_obj_create(right);
        lv_obj_remove_style_all(sp);
        lv_obj_set_width(sp, lv_pct(100)); lv_obj_set_height(sp, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(sp, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_bg_color(sp, COL_PANEL, 0); lv_obj_set_style_bg_opa(sp, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(sp,1,0); lv_obj_set_style_border_color(sp, COL_DGREEN, 0);
        lv_obj_set_style_radius(sp,4,0); lv_obj_set_style_pad_all(sp,0,0);

        lv_obj_t *sph=lv_label_create(sp);
        lv_obj_set_width(sph, lv_pct(100));
        lv_label_set_text(sph, "SCAN STATUS");
        lv_obj_set_style_text_color(sph, COL_BG, 0);
        lv_obj_set_style_bg_color(sph, COL_CYAN, 0); lv_obj_set_style_bg_opa(sph, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_hor(sph,5,0); lv_obj_set_style_pad_ver(sph,2,0);

        lv_obj_t *spb=lv_obj_create(sp);
        lv_obj_remove_style_all(spb);
        lv_obj_set_width(spb, lv_pct(100)); lv_obj_set_height(spb, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(spb, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_all(spb,5,0); lv_obj_set_style_pad_row(spb,2,0);
        u.drone_sv[0]=make_kv(spb,"Uptime");
        u.drone_sv[1]=make_kv(spb,"Wi-Fi RID");
        u.drone_sv[2]=make_kv(spb,"BLE RID");
        u.drone_sv[3]=make_kv(spb,"Peak contacts");
        u.drone_sv[4]=make_kv(spb,"Last contact");
        u.drone_sv[5]=make_kv(spb,"Strongest ID");
    }

    /* section header as a tactical bar */
    lv_obj_t *dh=lv_label_create(right);
    lv_obj_set_width(dh, lv_pct(100));
    lv_label_set_text(dh, LV_SYMBOL_GPS " DETECTED DRONES");
    lv_obj_set_style_text_color(dh, COL_BG, 0);
    lv_obj_set_style_bg_color(dh, COL_YELLOW, 0);
    lv_obj_set_style_bg_opa(dh, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(dh, 4, 0);
    lv_obj_set_style_pad_ver(dh, 2, 0);
    lv_obj_set_style_radius(dh, 2, 0);
    u.drone_list=lv_obj_create(right);
    lv_obj_remove_style_all(u.drone_list);
    lv_obj_set_width(u.drone_list, lv_pct(100)); lv_obj_set_flex_grow(u.drone_list,1);
    lv_obj_set_flex_flow(u.drone_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_top(u.drone_list,4,0);
    lv_obj_set_scroll_dir(u.drone_list, LV_DIR_VER);

    /* --- Flock detector view: alert header + detection card list --- */
    u.view_flock=lv_obj_create(u.root);
    lv_obj_remove_style_all(u.view_flock);
    lv_obj_set_width(u.view_flock, lv_pct(100)); lv_obj_set_flex_grow(u.view_flock,1);
    lv_obj_set_flex_flow(u.view_flock, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(u.view_flock,4,0);
    /* header row: animated camera icon + flashing alert */
    lv_obj_t *fhdr=lv_obj_create(u.view_flock);
    lv_obj_remove_style_all(fhdr);
    lv_obj_set_width(fhdr, lv_pct(100)); lv_obj_set_height(fhdr, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(fhdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(fhdr, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(fhdr,8,0);
    recon_icon_create(fhdr, RECON_ICON_CAM, 30);
    u.flock_alert=lv_label_create(fhdr);
    lv_label_set_long_mode(u.flock_alert, LV_LABEL_LONG_DOT);
    lv_obj_set_flex_grow(u.flock_alert,1);
    lv_obj_set_style_text_color(u.flock_alert, COL_GREEN, 0);
    lv_label_set_text(u.flock_alert,"no Flock signatures -- area clear");

    /* confidence stat strip */
    lv_obj_t *fstats=lv_obj_create(u.view_flock);
    lv_obj_remove_style_all(fstats);
    lv_obj_set_width(fstats, lv_pct(100)); lv_obj_set_height(fstats, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(fstats, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(fstats, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_gap(fstats,4,0);
    lv_obj_set_style_margin_bottom(fstats,2,0);
    u.flock_sv[0]=make_stat_tile(fstats,"HIGH");
    u.flock_sv[1]=make_stat_tile(fstats,"MED");
    u.flock_sv[2]=make_stat_tile(fstats,"LOW");
    lv_obj_set_style_text_color(u.flock_sv[0], COL_RED, 0);

    lv_obj_t *fhint=lv_label_create(u.view_flock);
    lv_label_set_long_mode(fhint, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(fhint, lv_pct(100));
    lv_obj_set_style_text_color(fhint, COL_GREY, 0);
    lv_label_set_text(fhint,"Passive ALPR-camera watch. Matches Wi-Fi + BLE signatures "
                            "(Flock OUIs, Flock-* SSIDs, Penguin-*/FS Ext Battery names). "
                            "Community lists -- treat MED/LOW as hints, not proof.");
    u.flock_list=lv_obj_create(u.view_flock);
    lv_obj_remove_style_all(u.flock_list);
    lv_obj_set_width(u.flock_list, lv_pct(100)); lv_obj_set_flex_grow(u.flock_list,1);
    lv_obj_set_flex_flow(u.flock_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(u.flock_list, LV_DIR_VER);

    u.timer=lv_timer_create(ui_tick, 80, NULL);
    show_view(UV_NORMAL);
    recon_client_get_caps();
    ESP_LOGI(TAG,"recon page created  [UI build: %s, RADAR_SZ=%d]", RECON_UI_BUILD, RADAR_SZ);
    return u.root;
}
