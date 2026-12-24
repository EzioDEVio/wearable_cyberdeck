/* PI KEYBOARD: full-screen Bluetooth keyboard + touchpad for the cyberdeck's Raspberry Pi.
 * iPhone-style keys: even sizes, gaps, rounded caps, pop-up preview, repeat on hold. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "ui.h"
#include "ble_kbd.h"
#include "sfx.h"
#include "app_config.h"

static lv_obj_t *l_state, *l_peer;
static lv_obj_t *s_kb_overlay, *s_kb_status, *s_popup;
static lv_obj_t *s_pad_overlay;
static uint8_t s_mods;
static bool s_caps, s_fn;

enum { K_CHAR, K_SPEC, K_SHIFT, K_CAPS, K_CTRL, K_ALT, K_FN, K_PI, K_PAD };

typedef struct {
    const char *lo, *up, *fn;   /* labels: normal, shifted, Fn layer */
    uint8_t usage, fn_usage;    /* HID usage for special keys / Fn layer */
    uint8_t w;                  /* width in quarter units (row = 60) */
    uint8_t type;
    bool repeat;
} keydef_t;

#define CH(l, u, w) {l, u, NULL, 0, 0, w, K_CHAR, false}
#define CHF(l, u, f, fu, w) {l, u, f, 0, fu, w, K_CHAR, false}
#define SP(l, us, w, rep) {l, l, NULL, us, 0, w, K_SPEC, rep}
#define SPF(l, us, f, fu, w, rep) {l, l, f, us, fu, w, K_SPEC, rep}
#define MOD(l, t, w) {l, l, NULL, 0, 0, w, t, false}

static const keydef_t ROW0[] = {
    SPF("esc", 0x29, "`", 0, 4, false),
    CHF("1", "!", "F1", 0x3A, 4), CHF("2", "@", "F2", 0x3B, 4), CHF("3", "#", "F3", 0x3C, 4), CHF("4", "$", "F4", 0x3D, 4),
    CHF("5", "%", "F5", 0x3E, 4), CHF("6", "^", "F6", 0x3F, 4), CHF("7", "&", "F7", 0x40, 4), CHF("8", "*", "F8", 0x41, 4),
    CHF("9", "(", "F9", 0x42, 4), CHF("0", ")", "F10", 0x43, 4), CHF("-", "_", "F11", 0x44, 4), CHF("=", "+", "F12", 0x45, 4),
    SP(LV_SYMBOL_BACKSPACE, 0x2A, 8, true),
};
static const keydef_t ROW1[] = {
    SP("tab", 0x2B, 6, false),
    CH("q", "Q", 4), CH("w", "W", 4), CH("e", "E", 4), CH("r", "R", 4), CH("t", "T", 4),
    CH("y", "Y", 4), CH("u", "U", 4), CH("i", "I", 4), CH("o", "O", 4), CH("p", "P", 4),
    CH("[", "{", 4), CH("]", "}", 4), CH("\\", "|", 6),
};
static const keydef_t ROW2[] = {
    MOD("caps", K_CAPS, 7),
    CH("a", "A", 4), CH("s", "S", 4), CH("d", "D", 4), CH("f", "F", 4), CH("g", "G", 4),
    CH("h", "H", 4), CH("j", "J", 4), CH("k", "K", 4), CH("l", "L", 4),
    CH(";", ":", 4), CH("'", "\"", 4),
    SP("enter", 0x28, 9, false),
};
static const keydef_t ROW3[] = {
    MOD("shift", K_SHIFT, 9),
    CH("z", "Z", 4), CH("x", "X", 4), CH("c", "C", 4), CH("v", "V", 4), CH("b", "B", 4), CH("n", "N", 4), CH("m", "M", 4),
    CH(",", "<", 4), CH(".", ">", 4), CH("/", "?", 4),
    SPF(LV_SYMBOL_UP, 0x52, "pgup", 0x4B, 4, true),
    SP("del", 0x4C, 7, true),
};
static const keydef_t ROW4[] = {
    MOD("ctrl", K_CTRL, 5), MOD("alt", K_ALT, 5), MOD(LV_SYMBOL_HOME, K_PI, 5), MOD("fn", K_FN, 5),
    SP(" ", 0x2C, 24, true),
    SPF(LV_SYMBOL_LEFT, 0x50, "home", 0x4A, 4, true),
    SPF(LV_SYMBOL_DOWN, 0x51, "pgdn", 0x4E, 4, true),
    SPF(LV_SYMBOL_RIGHT, 0x4F, "end", 0x4D, 4, true),
    MOD(LV_SYMBOL_GPS, K_PAD, 4),
};
static const struct {
    const keydef_t *k;
    int n;
} ROWS[5] = {
    {ROW0, sizeof(ROW0) / sizeof(keydef_t)}, {ROW1, sizeof(ROW1) / sizeof(keydef_t)},
    {ROW2, sizeof(ROW2) / sizeof(keydef_t)}, {ROW3, sizeof(ROW3) / sizeof(keydef_t)},
    {ROW4, sizeof(ROW4) / sizeof(keydef_t)},
};

#define MAX_KEYS 72
static lv_obj_t *s_key[MAX_KEYS];
static const keydef_t *s_def[MAX_KEYS];
static int s_nkeys;

static bool shifted(void)
{
    return s_caps ^ ((s_mods & KMOD_SHIFT) != 0);
}

static const char *key_label(const keydef_t *d)
{
    if (s_fn && d->fn) {
        return d->fn;
    }
    if (d->type == K_CHAR && shifted()) {
        return d->up;
    }
    return d->lo;
}

static void refresh_keys(void)
{
    for (int i = 0; i < s_nkeys; i++) {
        const keydef_t *d = s_def[i];
        lv_label_set_text(lv_obj_get_child(s_key[i], 0), key_label(d));
        bool on = (d->type == K_SHIFT && (s_mods & KMOD_SHIFT)) || (d->type == K_CAPS && s_caps) ||
                  (d->type == K_CTRL && (s_mods & KMOD_CTRL)) || (d->type == K_ALT && (s_mods & KMOD_ALT)) ||
                  (d->type == K_FN && s_fn);
        if (on) {
            lv_obj_add_state(s_key[i], LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(s_key[i], LV_STATE_CHECKED);
        }
    }
}

static void open_pad(void);

static void send_key(const keydef_t *d)
{
    if (s_fn && d->fn) {
        if (d->fn_usage) {
            ble_kbd_tap(s_mods, d->fn_usage);
        } else {
            uint8_t u;
            bool sh;
            if (ble_kbd_ascii(d->fn[0], &u, &sh)) {
                ble_kbd_tap(s_mods | (sh ? KMOD_SHIFT : 0), u);
            }
        }
        return;
    }
    if (d->type == K_SPEC) {
        ble_kbd_tap(s_mods, d->usage);
        return;
    }
    const char *t = key_label(d);
    uint8_t u;
    bool sh;
    if (t[0] && !t[1] && ble_kbd_ascii(t[0], &u, &sh)) {
        ble_kbd_tap((s_mods & ~KMOD_SHIFT) | (sh ? KMOD_SHIFT : 0), u);
    }
}

static void popup_show(lv_obj_t *key, const keydef_t *d)
{
    if (d->type != K_CHAR || (s_fn && d->fn)) {
        return;
    }
    lv_area_t a, o;
    lv_obj_get_coords(key, &a);
    lv_obj_get_coords(s_kb_overlay, &o);
    int w = lv_area_get_width(&a) + 28;
    lv_obj_set_size(s_popup, w, 86);
    lv_obj_set_pos(s_popup, a.x1 - o.x1 - 14, a.y1 - o.y1 - 92 < 0 ? 0 : a.y1 - o.y1 - 92);
    lv_label_set_text(lv_obj_get_child(s_popup, 0), key_label(d));
    lv_obj_remove_flag(s_popup, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_popup);
}

static void key_event(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    lv_obj_t *k = lv_event_get_current_target_obj(e);
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    const keydef_t *d = s_def[i];

    if (c == LV_EVENT_PRESSED) {
        sfx_play(SFX_KEY);
        popup_show(k, d);
        return;
    }
    if (c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST) {
        lv_obj_add_flag(s_popup, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (c == LV_EVENT_LONG_PRESSED_REPEAT) {
        if (d->repeat) {
            send_key(d);
        }
        return;
    }
    if (c != LV_EVENT_CLICKED) {
        return;
    }
    switch (d->type) {
    case K_SHIFT: s_mods ^= KMOD_SHIFT; refresh_keys(); return;
    case K_CAPS:  s_caps = !s_caps; ble_kbd_tap(0, 0x39); refresh_keys(); return;
    case K_CTRL:  s_mods ^= KMOD_CTRL; refresh_keys(); return;
    case K_ALT:   s_mods ^= KMOD_ALT; refresh_keys(); return;
    case K_FN:    s_fn = !s_fn; refresh_keys(); return;
    case K_PAD:   open_pad(); return;
    case K_PI:    ble_kbd_tap(KMOD_GUI | s_mods, 0); break;
    default:      send_key(d); break;
    }
    if (s_mods) {           /* one-shot modifiers */
        s_mods = 0;
        refresh_keys();
    }
}

static void status_text(char *b, int len)
{
    switch (ble_kbd_state()) {
    case BLEK_CONNECTED:   snprintf(b, len, LV_SYMBOL_BLUETOOTH " CONNECTED %s", ble_kbd_peer()); break;
    case BLEK_ADVERTISING: snprintf(b, len, LV_SYMBOL_BLUETOOTH " WAITING - pair \"Cyberdeck Keys\""); break;
    case BLEK_STARTING:    snprintf(b, len, LV_SYMBOL_BLUETOOTH " STARTING..."); break;
    case BLEK_ERROR:       snprintf(b, len, LV_SYMBOL_WARNING " BLUETOOTH ERROR - see log"); break;
    default:               snprintf(b, len, LV_SYMBOL_BLUETOOTH " OFF"); break;
    }
}

static void close_kb_cb(lv_event_t *e)
{
    sfx_play(SFX_EXIT);
    lv_obj_delete(s_kb_overlay);
    s_kb_overlay = NULL;
    s_nkeys = 0;
}

static lv_obj_t *top_bar(lv_obj_t *parent, const char *title, lv_obj_t **status, lv_event_cb_t close_cb)
{
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, LV_PCT(100), 46);
    lv_obj_set_style_bg_color(bar, COL_BLACK, 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(bar, 10, 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bar, 14, 0);
    ui_label(bar, FONT_STENCIL_S, COL_YELLOW, title);
    *status = ui_label(bar, FONT_SMALL, COL_GREEN, "");
    lv_obj_set_flex_grow(*status, 1);
    lv_label_set_long_mode(*status, LV_LABEL_LONG_DOT);
    lv_obj_t *x = ui_btn_red(bar, LV_SYMBOL_CLOSE " EXIT", close_cb, NULL);
    lv_obj_set_style_min_height(x, 40, 0);
    lv_obj_set_style_pad_ver(x, 4, 0);
    return bar;
}

void page_keys_open(void)
{
    if (s_kb_overlay) {
        return;
    }
    s_kb_overlay = ui_fullscreen();
    lv_obj_set_style_bg_color(s_kb_overlay, lv_color_hex(0x050505), 0);
    lv_obj_t *bar = top_bar(s_kb_overlay, "PI KEYBOARD", &s_kb_status, close_kb_cb);
    lv_obj_set_pos(bar, 0, 0);

    const int W = SCR_W - 28, H = SCR_H - 28;
    const int GAP = 7, TOP = 46 + GAP, SIDE = 4;
    const int key_h = (H - TOP - SIDE - 4 * GAP) / 5;
    const float unit = (float)(W - 2 * SIDE + GAP) / 60.0f;
    s_nkeys = 0;
    for (int r = 0; r < 5; r++) {
        int acc = 0;
        for (int k = 0; k < ROWS[r].n && s_nkeys < MAX_KEYS; k++) {
            const keydef_t *d = &ROWS[r].k[k];
            int x = SIDE + (int)(acc * unit + 0.5f);
            int w = (int)((acc + d->w) * unit + 0.5f) - (int)(acc * unit + 0.5f) - GAP;
            acc += d->w;
            lv_obj_t *b = lv_button_create(s_kb_overlay);
            lv_obj_remove_style_all(b);
            lv_obj_set_pos(b, x, TOP + r * (key_h + GAP));
            lv_obj_set_size(b, w, key_h);
            bool modkey = d->type != K_CHAR && !(d->type == K_SPEC && d->w == 24);
            lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
            lv_obj_set_style_bg_color(b, modkey ? lv_color_hex(0x15160F) : lv_color_hex(0x2A2B20), 0);
            lv_obj_set_style_radius(b, 9, 0);
            lv_obj_set_style_shadow_width(b, 0, 0);
            lv_obj_set_style_border_side(b, LV_BORDER_SIDE_BOTTOM, 0);
            lv_obj_set_style_border_width(b, 3, 0);
            lv_obj_set_style_border_color(b, lv_color_hex(0x000000), 0);
            lv_obj_set_style_bg_color(b, COL_YELLOW, LV_STATE_PRESSED);
            lv_obj_set_style_bg_color(b, COL_YELLOW, LV_STATE_CHECKED);
            lv_obj_set_style_text_color(b, modkey ? COL_YELLOW : COL_TEXT, 0);
            lv_obj_set_style_text_color(b, COL_BLACK, LV_STATE_PRESSED);
            lv_obj_set_style_text_color(b, COL_BLACK, LV_STATE_CHECKED);
            lv_obj_set_style_text_font(b, d->type == K_CHAR ? FONT_MED : FONT_SMALL, 0);
            lv_obj_t *l = lv_label_create(b);
            lv_obj_center(l);
            lv_obj_add_event_cb(b, key_event, LV_EVENT_ALL, (void *)(intptr_t)s_nkeys);
            s_key[s_nkeys] = b;
            s_def[s_nkeys] = d;
            s_nkeys++;
        }
    }

    /* pop-up preview bubble */
    s_popup = lv_obj_create(s_kb_overlay);
    lv_obj_remove_style_all(s_popup);
    lv_obj_set_style_bg_color(s_popup, COL_YELLOW, 0);
    lv_obj_set_style_bg_opa(s_popup, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_popup, 12, 0);
    lv_obj_set_style_shadow_width(s_popup, 18, 0);
    lv_obj_set_style_shadow_color(s_popup, COL_BLACK, 0);
    lv_obj_remove_flag(s_popup, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *pl = ui_label(s_popup, FONT_HUGE, COL_BLACK, "");
    lv_obj_center(pl);
    lv_obj_add_flag(s_popup, LV_OBJ_FLAG_HIDDEN);

    refresh_keys();
    page_keys_update();
}

/* ------------------------------------------------------------------ touchpad */
static lv_obj_t *s_pad_status;
static lv_point_t s_last, s_start;
static bool s_moved;

static int8_t clamp8(int v)
{
    return v > 127 ? 127 : v < -127 ? -127 : (int8_t)v;
}

static void pad_cb(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    lv_point_t p;
    lv_indev_get_point(lv_indev_active(), &p);
    if (c == LV_EVENT_PRESSED) {
        s_last = s_start = p;
        s_moved = false;
    } else if (c == LV_EVENT_PRESSING) {
        int dx = (p.x - s_last.x) * 2, dy = (p.y - s_last.y) * 2;
        if (dx || dy) {
            ble_kbd_mouse(clamp8(dx), clamp8(dy), 0, 0);
            s_last = p;
        }
        if (abs(p.x - s_start.x) > 10 || abs(p.y - s_start.y) > 10) {
            s_moved = true;
        }
    } else if (c == LV_EVENT_RELEASED && !s_moved) {
        ble_kbd_mouse(0, 0, 0, 1);
        ble_kbd_mouse(0, 0, 0, 0);
    }
}

static void mbtn_cb(lv_event_t *e)
{
    int v = (int)(intptr_t)lv_event_get_user_data(e);
    if (v == 1 || v == 2) {
        ble_kbd_mouse(0, 0, 0, v);
        ble_kbd_mouse(0, 0, 0, 0);
    } else {
        ble_kbd_mouse(0, 0, v == 3 ? 2 : -2, 0);
    }
}

static void close_pad_cb(lv_event_t *e)
{
    sfx_play(SFX_EXIT);
    lv_obj_delete(s_pad_overlay);
    s_pad_overlay = NULL;
}

static void open_pad(void)
{
    if (s_pad_overlay) {
        return;
    }
    s_pad_overlay = ui_fullscreen();
    lv_obj_set_flex_flow(s_pad_overlay, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(s_pad_overlay, 4, 0);
    lv_obj_set_style_pad_row(s_pad_overlay, 6, 0);
    top_bar(s_pad_overlay, "TOUCHPAD", &s_pad_status, close_pad_cb);

    lv_obj_t *row = lv_obj_create(s_pad_overlay);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_flex_grow(row, 1);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 6, 0);

    lv_obj_t *pad = lv_obj_create(row);
    lv_obj_set_height(pad, LV_PCT(100));
    lv_obj_set_flex_grow(pad, 1);
    lv_obj_set_style_bg_color(pad, COL_PANEL, 0);
    lv_obj_set_style_border_color(pad, COL_YELLOW_DK, 0);
    lv_obj_set_style_border_width(pad, 2, 0);
    lv_obj_remove_flag(pad, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(pad, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(pad, pad_cb, LV_EVENT_ALL, NULL);
    lv_obj_t *hint = ui_label(pad, FONT_BODY, COL_DIM, "drag to move  -  tap to click");
    lv_obj_center(hint);

    lv_obj_t *side = lv_obj_create(row);
    lv_obj_remove_style_all(side);
    lv_obj_set_size(side, 110, LV_PCT(100));
    lv_obj_set_flex_flow(side, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(side, 6, 0);
    lv_obj_t *b;
    b = ui_btn(side, LV_SYMBOL_UP, mbtn_cb, (void *)3);
    lv_obj_set_size(b, LV_PCT(100), 0);
    lv_obj_set_flex_grow(b, 1);
    b = ui_btn(side, LV_SYMBOL_DOWN, mbtn_cb, (void *)4);
    lv_obj_set_size(b, LV_PCT(100), 0);
    lv_obj_set_flex_grow(b, 1);

    lv_obj_t *brow = lv_obj_create(s_pad_overlay);
    lv_obj_remove_style_all(brow);
    lv_obj_set_size(brow, LV_PCT(100), 70);
    lv_obj_set_flex_flow(brow, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(brow, 6, 0);
    b = ui_btn(brow, "LEFT CLICK", mbtn_cb, (void *)1);
    lv_obj_set_height(b, LV_PCT(100));
    lv_obj_set_flex_grow(b, 2);
    b = ui_btn(brow, "RIGHT CLICK", mbtn_cb, (void *)2);
    lv_obj_set_height(b, LV_PCT(100));
    lv_obj_set_flex_grow(b, 1);
    page_keys_update();
}

/* ------------------------------------------------------------------ tab page */
static void open_cb(lv_event_t *e)
{
    page_keys_open();
}
static void pad_open_cb(lv_event_t *e)
{
    open_pad();
}
static void pair_cb(lv_event_t *e)
{
    ble_kbd_pair_mode();
    ui_toast("Advertising as \"Cyberdeck Keys\"");
}
static void forget_cb(lv_event_t *e)
{
    ble_kbd_forget_all();
    ui_toast("Pairings cleared - re-pair from the Pi");
}

void page_keys_create(lv_obj_t *tab)
{
    lv_obj_set_flex_flow(tab, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(tab, 8, 0);
    lv_obj_t *c;
    lv_obj_t *p = ui_panel(tab, "RASPBERRY PI KEYBOARD", &c);
    lv_obj_set_size(p, LV_PCT(100), LV_PCT(100));
    l_state = ui_label(c, FONT_MED, COL_YELLOW, "");
    l_peer = ui_label(c, FONT_SMALL, COL_DIM, "");
    ui_label(c, FONT_SMALL, COL_TEXT,
             "First time: on the Pi open Bluetooth > Add Device and pick \"Cyberdeck Keys\".\n"
             "It reconnects by itself after that. Works with the Pi desktop and the console.");
    lv_obj_t *r = lv_obj_create(c);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(r, 10, 0);
    lv_obj_set_style_pad_top(r, 8, 0);
    ui_btn(r, LV_SYMBOL_KEYBOARD " KEYBOARD", open_cb, NULL);
    ui_btn(r, LV_SYMBOL_GPS " TOUCHPAD", pad_open_cb, NULL);
    ui_btn(r, LV_SYMBOL_BLUETOOTH " PAIR", pair_cb, NULL);
    ui_btn_red(r, LV_SYMBOL_TRASH " FORGET", forget_cb, NULL);
}

void page_keys_update(void)
{
    char b[96];
    status_text(b, sizeof(b));
    lv_label_set_text(l_state, b);
    lv_obj_set_style_text_color(l_state, ble_kbd_state() == BLEK_CONNECTED ? COL_GREEN :
                                ble_kbd_state() == BLEK_ERROR ? COL_RED : COL_YELLOW, 0);
    lv_label_set_text(l_peer, ble_kbd_state() == BLEK_CONNECTED ? "Typing goes straight to the Pi." : "");
    if (s_kb_overlay && s_kb_status) {
        lv_label_set_text(s_kb_status, b);
    }
    if (s_pad_overlay && s_pad_status) {
        lv_label_set_text(s_pad_status, b);
    }
}
