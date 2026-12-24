/* Cyberdeck UI - shared theme, helpers and page entry points */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

/* ---- palette (matches the cyberdeck wallpaper) ---- */
#define COL_BG        lv_color_hex(0x0B0C09)
#define COL_PANEL     lv_color_hex(0x16170F)
#define COL_PANEL2    lv_color_hex(0x202116)
#define COL_YELLOW    lv_color_hex(0xE8C21E)
#define COL_YELLOW_DK lv_color_hex(0x6E5C10)
#define COL_RED       lv_color_hex(0xC8301C)
#define COL_TRACE     lv_color_hex(0x173A20)
#define COL_GREEN     lv_color_hex(0x58D36A)
#define COL_TEXT      lv_color_hex(0xE9E4D0)
#define COL_DIM       lv_color_hex(0x8E8B76)
#define COL_BLACK     lv_color_hex(0x000000)

/* ---- fonts ---- */
extern const lv_font_t *FONT_STENCIL_S;   /* ~26 px headings */
extern const lv_font_t *FONT_STENCIL_M;   /* ~34 px */
extern const lv_font_t *FONT_STENCIL_XL;  /* ~72 px clock */
#define FONT_TINY   (&lv_font_montserrat_14)
#define FONT_SMALL  (&lv_font_montserrat_16)
#define FONT_BODY   (&lv_font_montserrat_20)
#define FONT_MED    (&lv_font_montserrat_24)
#define FONT_BIG    (&lv_font_montserrat_32)
#define FONT_HUGE   (&lv_font_montserrat_48)
#define BTN_H       54

/* ---- theme / helpers (ui_theme.c) ---- */
void        ui_theme_init(void);
lv_obj_t   *ui_circuit_background(lv_obj_t *parent, int32_t w, int32_t h);
void        ui_hazard(lv_obj_t *obj);                 /* tiled yellow/black stripes */
const lv_image_dsc_t *ui_wallpaper(void);
lv_obj_t   *ui_panel(lv_obj_t *parent, const char *title, lv_obj_t **content);
lv_obj_t   *ui_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text);
lv_obj_t   *ui_btn(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *user);
lv_obj_t   *ui_btn_red(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *user);
lv_obj_t   *ui_kv(lv_obj_t *parent, const char *key, lv_obj_t **value_out);  /* key/value row */
void        ui_style_list(lv_obj_t *list);
void        ui_style_list_btn(lv_obj_t *btn);
void        ui_sfx_tap_cb(lv_event_t *e);           /* event cb that plays the tap sound */
void        ui_style_dropdown(lv_obj_t *dd);

/* ---- shell (ui_main.c) ---- */
void        ui_init(lv_display_t *disp);
void        ui_toast(const char *fmt, ...);
void        ui_apply_brightness(void);          /* settings brightness, capped at night, 5 % when dimmed */
void        ui_night_check(bool force);         /* auto night mode (Night Ops map + dim) after sunset */
void        ui_keyboard_attach(lv_obj_t *textarea);
void        ui_set_rotation(bool flip);
void        ui_goto_tab(int idx);
lv_obj_t   *ui_modal(const char *title, lv_obj_t **content);   /* full-screen dimmed dialog */
void        ui_modal_close(lv_obj_t *modal);
int         ui_active_tab(void);
void        ui_format_time(char *buf, int len, bool with_seconds);
void        ui_format_date(char *buf, int len);

enum { TAB_HOME, TAB_MESH, TAB_NAV, TAB_MUSIC, TAB_IMAGES, TAB_GAMES, TAB_NET, TAB_UTILS, TAB_KEYS, TAB_SETTINGS, TAB_COUNT };

/* ---- navigation target shared between pages ---- */
typedef struct {
    bool   active;
    char   name[24];
    double lat, lon;
    uint32_t mesh_node;      /* != 0 when following a mesh node */
} nav_target_t;
extern nav_target_t g_nav_target;
void ui_nav_set_target(const char *name, double lat, double lon, uint32_t mesh_node);

/* ---- pages ---- */
void page_home_create(lv_obj_t *tab);
void page_home_update(void);
void page_mesh_create(lv_obj_t *tab);
void page_mesh_update(void);
int  page_mesh_unread(void);
void page_mesh_node_dialog(uint32_t num);   /* node details + MESSAGE / NAVIGATE / MAP / TRACE */
void page_music_create(lv_obj_t *tab);
void page_music_update(void);
void page_images_create(lv_obj_t *tab);
void page_images_update(void);
void page_nav_create(lv_obj_t *tab);
void page_nav_update(void);
void page_net_create(lv_obj_t *tab);
void page_net_update(void);
void page_utils_create(lv_obj_t *tab);
void page_utils_update(void);
void page_games_create(lv_obj_t *tab);
void page_keys_create(lv_obj_t *tab);
void page_keys_update(void);
void page_keys_open(void);
lv_obj_t *ui_fullscreen(void);                 /* full-screen layer above the shell */
void page_settings_create(lv_obj_t *tab);
void page_settings_update(void);
