/*
 * GAMES: Snake, Mine Field, Tile Merge, Paddle Duel, X/O, Signal Memory.
 * Each game runs full screen inside the hazard frame with an EXIT button.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <math.h>
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ui.h"
#include "sfx.h"

#define RND(n) ((int)(esp_random() % (uint32_t)(n)))

typedef struct {
    const char *icon, *name, *hint;
    void (*start)(lv_obj_t *area);
    void (*stop)(void);
} game_t;

static lv_obj_t *s_overlay, *s_area, *s_score, *s_msg;
static lv_timer_t *s_timer;
static int s_best[6];  /* 0 snake, 1 chess wins, 2 stack ops */
static int s_cur_game = -1;
static lv_obj_t *s_best_lbl[3];

static void set_score(const char *fmt, ...)
{
    char b[64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    lv_label_set_text(s_score, b);
}

static void show_msg(const char *t)
{
    if (!t) {
        lv_obj_add_flag(s_msg, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_label_set_text(lv_obj_get_child(s_msg, 0), t);
    lv_obj_remove_flag(s_msg, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_msg);
}

static void stop_timer(void)
{
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
}

static void record_best(int game, int score, bool lower_is_better)
{
    if (!s_best[game] || (lower_is_better ? score < s_best[game] : score > s_best[game])) {
        s_best[game] = score;
    }
}

static lv_obj_t *draw_area(lv_obj_t *parent, lv_event_cb_t draw_cb)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(o, COL_BLACK, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(o, draw_cb, LV_EVENT_DRAW_MAIN_END, NULL);
    return o;
}

static void fill_rect(lv_layer_t *L, int x1, int y1, int x2, int y2, lv_color_t c, int radius)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = c;
    d.radius = radius;
    lv_area_t a = {x1, y1, x2, y2};
    lv_draw_rect(L, &d, &a);
}

/* ================================================================== SNAKE */
#define SN_CELL 22
#define SN_MAX  600
static int sn_cols, sn_rows, sn_len, sn_dx, sn_dy, sn_ndx, sn_ndy, sn_score, sn_fx, sn_fy;
static int16_t sn_x[SN_MAX], sn_y[SN_MAX];
static bool sn_dead;
static lv_obj_t *sn_obj;

static void sn_food(void)
{
    for (int tries = 0; tries < 1000; tries++) {
        sn_fx = RND(sn_cols);
        sn_fy = RND(sn_rows);
        bool hit = false;
        for (int i = 0; i < sn_len; i++) {
            if (sn_x[i] == sn_fx && sn_y[i] == sn_fy) {
                hit = true;
            }
        }
        if (!hit) {
            return;
        }
    }
}

static void sn_reset(void)
{
    sn_len = 4;
    for (int i = 0; i < sn_len; i++) {
        sn_x[i] = sn_cols / 2 - i;
        sn_y[i] = sn_rows / 2;
    }
    sn_dx = sn_ndx = 1;
    sn_dy = sn_ndy = 0;
    sn_score = 0;
    sn_dead = false;
    sn_food();
    set_score("SCORE 0");
    show_msg(NULL);
}

static void sn_draw(lv_event_t *e)
{
    lv_layer_t *L = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(sn_obj, &a);
    int ox = a.x1 + (lv_area_get_width(&a) - sn_cols * SN_CELL) / 2;
    int oy = a.y1 + (lv_area_get_height(&a) - sn_rows * SN_CELL) / 2;
    lv_draw_rect_dsc_t bd;
    lv_draw_rect_dsc_init(&bd);
    bd.bg_opa = LV_OPA_TRANSP;
    bd.border_color = COL_YELLOW_DK;
    bd.border_width = 2;
    lv_area_t fa = {ox - 3, oy - 3, ox + sn_cols * SN_CELL + 2, oy + sn_rows * SN_CELL + 2};
    lv_draw_rect(L, &bd, &fa);
    /* glowing food */
    lv_draw_rect_dsc_t fd;
    lv_draw_rect_dsc_init(&fd);
    fd.bg_color = COL_RED;
    fd.radius = LV_RADIUS_CIRCLE;
    fd.shadow_color = COL_RED;
    fd.shadow_width = 18;
    fd.shadow_opa = LV_OPA_80;
    lv_area_t fa2 = {ox + sn_fx * SN_CELL + 3, oy + sn_fy * SN_CELL + 3, ox + sn_fx * SN_CELL + SN_CELL - 4, oy + sn_fy * SN_CELL + SN_CELL - 4};
    lv_draw_rect(L, &fd, &fa2);
    /* body fades from yellow head to green tail */
    for (int i = sn_len - 1; i >= 0; i--) {
        lv_color_t c = lv_color_mix(COL_YELLOW, COL_GREEN, (lv_opa_t)(255 - (i * 255) / (sn_len > 1 ? sn_len : 1)));
        lv_draw_rect_dsc_t bd2;
        lv_draw_rect_dsc_init(&bd2);
        bd2.bg_color = c;
        bd2.radius = i == 0 ? 7 : 5;
        if (i == 0) {
            bd2.shadow_color = COL_YELLOW;
            bd2.shadow_width = 14;
            bd2.shadow_opa = LV_OPA_70;
        }
        lv_area_t ba = {ox + sn_x[i] * SN_CELL + 1, oy + sn_y[i] * SN_CELL + 1, ox + sn_x[i] * SN_CELL + SN_CELL - 2, oy + sn_y[i] * SN_CELL + SN_CELL - 2};
        lv_draw_rect(L, &bd2, &ba);
    }
}

static void sn_tick(lv_timer_t *t)
{
    if (sn_dead) {
        return;
    }
    if (!(sn_ndx == -sn_dx && sn_ndy == -sn_dy)) {
        sn_dx = sn_ndx;
        sn_dy = sn_ndy;
    }
    int nx = sn_x[0] + sn_dx, ny = sn_y[0] + sn_dy;
    bool hit = nx < 0 || ny < 0 || nx >= sn_cols || ny >= sn_rows;
    for (int i = 0; i < sn_len - 1 && !hit; i++) {
        if (sn_x[i] == nx && sn_y[i] == ny) {
            hit = true;
        }
    }
    if (hit) {
        sn_dead = true;
        sfx_play(SFX_ERROR);
        record_best(0, sn_score, false);
        show_msg("GAME OVER\ntap to play again");
        return;
    }
    bool eat = nx == sn_fx && ny == sn_fy;
    if (eat && sn_len < SN_MAX) {
        sn_len++;
    }
    memmove(&sn_x[1], &sn_x[0], (sn_len - 1) * sizeof(int16_t));
    memmove(&sn_y[1], &sn_y[0], (sn_len - 1) * sizeof(int16_t));
    sn_x[0] = nx;
    sn_y[0] = ny;
    if (eat) {
        sn_score += 10;
        sfx_play(SFX_BLIP);
        set_score("SCORE %d", sn_score);
        sn_food();
        uint32_t p = 140 - (sn_score / 50) * 8;
        lv_timer_set_period(t, p < 60 ? 60 : p);
    }
    lv_obj_invalidate(sn_obj);
}

static void sn_input(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_GESTURE) {
        lv_dir_t d = lv_indev_get_gesture_dir(lv_indev_active());
        if (d == LV_DIR_LEFT) {
            sn_ndx = -1, sn_ndy = 0;
        } else if (d == LV_DIR_RIGHT) {
            sn_ndx = 1, sn_ndy = 0;
        } else if (d == LV_DIR_TOP) {
            sn_ndx = 0, sn_ndy = -1;
        } else if (d == LV_DIR_BOTTOM) {
            sn_ndx = 0, sn_ndy = 1;
        }
        lv_indev_wait_release(lv_indev_active());
    } else if (c == LV_EVENT_CLICKED) {
        if (sn_dead) {
            sn_reset();
            return;
        }
        /* tap relative to the head turns towards the tap */
        lv_point_t p;
        lv_indev_get_point(lv_indev_active(), &p);
        lv_area_t a;
        lv_obj_get_coords(sn_obj, &a);
        int ox = a.x1 + (lv_area_get_width(&a) - sn_cols * SN_CELL) / 2;
        int oy = a.y1 + (lv_area_get_height(&a) - sn_rows * SN_CELL) / 2;
        int hx = ox + sn_x[0] * SN_CELL + SN_CELL / 2, hy = oy + sn_y[0] * SN_CELL + SN_CELL / 2;
        if (sn_dx != 0) {
            sn_ndx = 0;
            sn_ndy = p.y < hy ? -1 : 1;
        } else {
            sn_ndy = 0;
            sn_ndx = p.x < hx ? -1 : 1;
        }
    }
}

static void snake_start(lv_obj_t *area)
{
    sn_obj = draw_area(area, sn_draw);
    lv_obj_add_event_cb(sn_obj, sn_input, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(sn_obj, sn_input, LV_EVENT_CLICKED, NULL);
    lv_obj_update_layout(area);
    sn_cols = (lv_obj_get_width(area) - 10) / SN_CELL;
    sn_rows = (lv_obj_get_height(area) - 10) / SN_CELL;
    sn_reset();
    s_timer = lv_timer_create(sn_tick, 140, NULL);
}

/* ================================================================== CHESS */
/* Small original engine: 8x8 board, legal move generation (castling, en passant,
 * promotion to queen), alpha-beta search with material + centre tables.
 * The search runs in its own task so the UI stays smooth. */
enum { EMPTY = 0, PAWN = 1, KNIGHT, BISHOP, ROOK, QUEEN, KING };
#define WHITE 8
#define BLACK 16
#define PCOLOR(p) ((p) & 24)
#define PTYPE(p)  ((p) & 7)

typedef struct {
    int8_t from, to, promo, flags;   /* flags: 1 ep capture, 2 castle */
} cmove_t;

typedef struct {
    uint8_t b[64];
    int side;                 /* WHITE / BLACK to move */
    uint8_t castle;           /* 1 WK 2 WQ 4 BK 8 BQ */
    int8_t ep;                /* en-passant target square or -1 */
} cpos_t;

static cpos_t ch_pos, ch_hist[200];
static int ch_hist_n;
static int ch_sel = -1, ch_depth = 2;
static cmove_t ch_legal[128];
static int ch_legal_n;
static lv_obj_t *ch_sq[64], *ch_lbl[64], *ch_dot[64], *ch_status, *ch_level_btn, *ch_board, *ch_mover;
extern const lv_image_dsc_t spr_y_p, spr_y_n, spr_y_b, spr_y_r, spr_y_q, spr_y_k;
extern const lv_image_dsc_t spr_r_p, spr_r_n, spr_r_b, spr_r_r, spr_r_q, spr_r_k;
#define CH_SQ 47
static volatile int ch_ai_state;      /* 0 idle, 1 thinking, 2 move ready */
static cmove_t ch_ai_move;
static int8_t ch_last_from = -1, ch_last_to = -1;
static bool ch_over;

static const int PVAL[7] = {0, 100, 320, 330, 500, 900, 20000};

static void ch_reset(void)
{
    static const uint8_t back[8] = {ROOK, KNIGHT, BISHOP, QUEEN, KING, BISHOP, KNIGHT, ROOK};
    memset(&ch_pos, 0, sizeof(ch_pos));
    for (int f = 0; f < 8; f++) {
        ch_pos.b[f] = back[f] | BLACK;
        ch_pos.b[8 + f] = PAWN | BLACK;
        ch_pos.b[48 + f] = PAWN | WHITE;
        ch_pos.b[56 + f] = back[f] | WHITE;
    }
    ch_pos.side = WHITE;
    ch_pos.castle = 15;
    ch_pos.ep = -1;
    ch_hist_n = 0;
    ch_sel = -1;
    ch_last_from = ch_last_to = -1;
    ch_over = false;
}

static bool ch_attacked(const cpos_t *p, int sq, int by)
{
    int r = sq / 8, f = sq % 8;
    /* pawns */
    int pr = by == WHITE ? r + 1 : r - 1;
    if (pr >= 0 && pr < 8) {
        for (int df = -1; df <= 1; df += 2) {
            int ff = f + df;
            if (ff >= 0 && ff < 8 && p->b[pr * 8 + ff] == (PAWN | by)) {
                return true;
            }
        }
    }
    static const int kn[8][2] = {{1, 2}, {2, 1}, {-1, 2}, {-2, 1}, {1, -2}, {2, -1}, {-1, -2}, {-2, -1}};
    for (int i = 0; i < 8; i++) {
        int rr = r + kn[i][0], ff = f + kn[i][1];
        if (rr >= 0 && rr < 8 && ff >= 0 && ff < 8 && p->b[rr * 8 + ff] == (KNIGHT | by)) {
            return true;
        }
    }
    static const int dirs[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {1, -1}, {-1, 1}, {-1, -1}};
    for (int d = 0; d < 8; d++) {
        int rr = r + dirs[d][0], ff = f + dirs[d][1], dist = 1;
        while (rr >= 0 && rr < 8 && ff >= 0 && ff < 8) {
            uint8_t q = p->b[rr * 8 + ff];
            if (q) {
                if (PCOLOR(q) == by) {
                    int t = PTYPE(q);
                    if (t == QUEEN || (d < 4 && t == ROOK) || (d >= 4 && t == BISHOP) || (dist == 1 && t == KING)) {
                        return true;
                    }
                }
                break;
            }
            rr += dirs[d][0];
            ff += dirs[d][1];
            dist++;
        }
    }
    return false;
}

static int ch_king_sq(const cpos_t *p, int side)
{
    for (int i = 0; i < 64; i++) {
        if (p->b[i] == (KING | side)) {
            return i;
        }
    }
    return -1;
}

static void ch_apply(cpos_t *p, const cmove_t *m)
{
    uint8_t pc = p->b[m->from];
    int side = PCOLOR(pc);
    p->b[m->to] = pc;
    p->b[m->from] = EMPTY;
    if (m->flags & 1) {                 /* en passant */
        p->b[m->to + (side == WHITE ? 8 : -8)] = EMPTY;
    }
    if (m->flags & 2) {                 /* castle: move rook */
        if (m->to % 8 == 6) {
            p->b[m->to - 1] = p->b[m->to + 1];
            p->b[m->to + 1] = EMPTY;
        } else {
            p->b[m->to + 1] = p->b[m->to - 2];
            p->b[m->to - 2] = EMPTY;
        }
    }
    if (m->promo) {
        p->b[m->to] = m->promo | side;
    }
    p->ep = -1;
    if (PTYPE(pc) == PAWN && abs(m->to - m->from) == 16) {
        p->ep = (m->to + m->from) / 2;
    }
    if (PTYPE(pc) == KING) {
        p->castle &= side == WHITE ? ~3 : ~12;
    }
    if (m->from == 63 || m->to == 63) {
        p->castle &= ~1;
    }
    if (m->from == 56 || m->to == 56) {
        p->castle &= ~2;
    }
    if (m->from == 7 || m->to == 7) {
        p->castle &= ~4;
    }
    if (m->from == 0 || m->to == 0) {
        p->castle &= ~8;
    }
    p->side = side == WHITE ? BLACK : WHITE;
}

static void ch_add(cmove_t *ml, int *n, int from, int to, int flags, int promo)
{
    ml[*n].from = from;
    ml[*n].to = to;
    ml[*n].flags = flags;
    ml[*n].promo = promo;
    (*n)++;
}

/* pseudo-legal generation */
static int ch_gen(const cpos_t *p, cmove_t *ml)
{
    int n = 0, us = p->side, them = us == WHITE ? BLACK : WHITE;
    static const int kn[8][2] = {{1, 2}, {2, 1}, {-1, 2}, {-2, 1}, {1, -2}, {2, -1}, {-1, -2}, {-2, -1}};
    static const int dirs[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {1, -1}, {-1, 1}, {-1, -1}};
    for (int sq = 0; sq < 64; sq++) {
        uint8_t pc = p->b[sq];
        if (!pc || PCOLOR(pc) != us) {
            continue;
        }
        int r = sq / 8, f = sq % 8, t = PTYPE(pc);
        if (t == PAWN) {
            int dir = us == WHITE ? -1 : 1, start = us == WHITE ? 6 : 1, last = us == WHITE ? 0 : 7;
            int r1 = r + dir;
            if (r1 >= 0 && r1 < 8 && !p->b[r1 * 8 + f]) {
                ch_add(ml, &n, sq, r1 * 8 + f, 0, r1 == last ? QUEEN : 0);
                if (r == start && !p->b[(r + 2 * dir) * 8 + f]) {
                    ch_add(ml, &n, sq, (r + 2 * dir) * 8 + f, 0, 0);
                }
            }
            for (int df = -1; df <= 1; df += 2) {
                int ff = f + df;
                if (ff < 0 || ff > 7 || r1 < 0 || r1 > 7) {
                    continue;
                }
                int to = r1 * 8 + ff;
                if (p->b[to] && PCOLOR(p->b[to]) == them) {
                    ch_add(ml, &n, sq, to, 0, r1 == last ? QUEEN : 0);
                } else if (to == p->ep) {
                    ch_add(ml, &n, sq, to, 1, 0);
                }
            }
        } else if (t == KNIGHT || t == KING) {
            for (int i = 0; i < 8; i++) {
                int rr = r + (t == KNIGHT ? kn[i][0] : dirs[i][0]), ff = f + (t == KNIGHT ? kn[i][1] : dirs[i][1]);
                if (rr < 0 || rr > 7 || ff < 0 || ff > 7) {
                    continue;
                }
                int to = rr * 8 + ff;
                if (!p->b[to] || PCOLOR(p->b[to]) == them) {
                    ch_add(ml, &n, sq, to, 0, 0);
                }
            }
            if (t == KING) {
                int home = us == WHITE ? 60 : 4;
                uint8_t ks = us == WHITE ? 1 : 4, qs = us == WHITE ? 2 : 8;
                if (sq == home && !ch_attacked(p, sq, them)) {
                    if ((p->castle & ks) && !p->b[sq + 1] && !p->b[sq + 2] && !ch_attacked(p, sq + 1, them) && !ch_attacked(p, sq + 2, them)) {
                        ch_add(ml, &n, sq, sq + 2, 2, 0);
                    }
                    if ((p->castle & qs) && !p->b[sq - 1] && !p->b[sq - 2] && !p->b[sq - 3] && !ch_attacked(p, sq - 1, them) && !ch_attacked(p, sq - 2, them)) {
                        ch_add(ml, &n, sq, sq - 2, 2, 0);
                    }
                }
            }
        } else {
            int d0 = t == BISHOP ? 4 : 0, d1 = t == ROOK ? 4 : 8;
            for (int d = d0; d < d1; d++) {
                int rr = r + dirs[d][0], ff = f + dirs[d][1];
                while (rr >= 0 && rr < 8 && ff >= 0 && ff < 8) {
                    int to = rr * 8 + ff;
                    if (p->b[to]) {
                        if (PCOLOR(p->b[to]) == them) {
                            ch_add(ml, &n, sq, to, 0, 0);
                        }
                        break;
                    }
                    ch_add(ml, &n, sq, to, 0, 0);
                    rr += dirs[d][0];
                    ff += dirs[d][1];
                }
            }
        }
    }
    return n;
}

static int ch_legal_moves(const cpos_t *p, cmove_t *out)
{
    cmove_t ml[128];
    int n = ch_gen(p, ml), k = 0;
    for (int i = 0; i < n; i++) {
        cpos_t q = *p;
        ch_apply(&q, &ml[i]);
        int ksq = ch_king_sq(&q, p->side);
        if (ksq >= 0 && !ch_attacked(&q, ksq, q.side)) {
            out[k++] = ml[i];
        }
    }
    return k;
}

static int ch_eval(const cpos_t *p)
{
    int s = 0;
    for (int i = 0; i < 64; i++) {
        uint8_t pc = p->b[i];
        if (!pc) {
            continue;
        }
        int r = i / 8, f = i % 8, t = PTYPE(pc);
        int v = PVAL[t];
        int centre = 7 - (abs(2 * r - 7) + abs(2 * f - 7)) / 2;   /* 0..6 */
        if (t == KNIGHT || t == BISHOP) {
            v += centre * 6;
        } else if (t == PAWN) {
            v += (PCOLOR(pc) == WHITE ? 6 - r : r - 1) * 8 + (f >= 2 && f <= 5 ? centre * 3 : 0);
        } else if (t == QUEEN) {
            v += centre * 2;
        }
        s += PCOLOR(pc) == p->side ? v : -v;
    }
    return s;
}

static int64_t ch_deadline;
static volatile bool ch_timeout;
static uint32_t ch_nodes;
static TaskHandle_t ch_worker;

static int ch_search(cpos_t *p, int depth, int alpha, int beta)
{
    if ((++ch_nodes & 255) == 0 && esp_timer_get_time() > ch_deadline) {
        ch_timeout = true;
    }
    if (ch_timeout) {
        return 0;
    }
    cmove_t ml[128];
    int n = ch_legal_moves(p, ml);
    if (n == 0) {
        int k = ch_king_sq(p, p->side);
        return ch_attacked(p, k, p->side == WHITE ? BLACK : WHITE) ? -30000 - depth : 0;
    }
    if (depth == 0) {
        return ch_eval(p);
    }
    /* captures first */
    for (int i = 0, j = 0; i < n; i++) {
        if (p->b[ml[i].to] || ml[i].promo) {
            cmove_t t = ml[j];
            ml[j++] = ml[i];
            ml[i] = t;
        }
    }
    for (int i = 0; i < n; i++) {
        cpos_t q = *p;
        ch_apply(&q, &ml[i]);
        int v = -ch_search(&q, depth - 1, -beta, -alpha);
        if (v >= beta) {
            return beta;
        }
        if (v > alpha) {
            alpha = v;
        }
    }
    return alpha;
}

/* iterative deepening with a time budget: always answers on time */
static void ch_think(void)
{
    static const int budget_ms[4] = {0, 350, 1200, 2500};
    static const int max_depth[4] = {0, 2, 4, 6};
    cmove_t ml[128];
    int score[128];
    cpos_t root = ch_pos;
    int n = ch_legal_moves(&root, ml);
    if (!n) {
        ch_ai_state = 0;
        return;
    }
    ch_deadline = esp_timer_get_time() + budget_ms[ch_depth] * 1000LL;
    ch_timeout = false;
    ch_nodes = 0;
    int best_i = RND(n);
    for (int depth = 1; depth <= max_depth[ch_depth]; depth++) {
        int alpha = -100000, cur_best = -1;
        for (int i = 0; i < n; i++) {
            cpos_t q = root;
            ch_apply(&q, &ml[i]);
            int v = -ch_search(&q, depth - 1, -100000, -alpha) + RND(4);
            if (ch_timeout) {
                break;
            }
            score[i] = v;
            if (v > alpha) {
                alpha = v;
                cur_best = i;
            }
        }
        if (ch_timeout) {
            break;
        }
        if (cur_best >= 0) {
            best_i = cur_best;
            /* search the best move first next iteration */
            cmove_t tm = ml[0];
            ml[0] = ml[best_i];
            ml[best_i] = tm;
            int ts = score[0];
            score[0] = score[best_i];
            score[best_i] = ts;
            best_i = 0;
        }
        if (alpha > 20000) {
            break;                       /* found a mate */
        }
    }
    ch_ai_move = ml[best_i];
    ch_ai_state = 2;
}

static void ch_worker_task(void *arg)
{
    while (1) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        ch_think();
    }
}

static const lv_image_dsc_t *ch_sprite(uint8_t pc)
{
    static const lv_image_dsc_t *yw[7] = {NULL, &spr_y_p, &spr_y_n, &spr_y_b, &spr_y_r, &spr_y_q, &spr_y_k};
    static const lv_image_dsc_t *rd[7] = {NULL, &spr_r_p, &spr_r_n, &spr_r_b, &spr_r_r, &spr_r_q, &spr_r_k};
    if (!pc) {
        return NULL;
    }
    return PCOLOR(pc) == WHITE ? yw[PTYPE(pc)] : rd[PTYPE(pc)];
}

static void ch_paint(void)
{
    for (int i = 0; i < 64; i++) {
        bool dark = ((i / 8) + (i % 8)) & 1;
        lv_color_t c1 = dark ? lv_color_hex(0x2A2C20) : lv_color_hex(0x62664A);
        lv_color_t c2 = dark ? lv_color_hex(0x17180F) : lv_color_hex(0x46492F);
        if (i == ch_last_from || i == ch_last_to) {
            c1 = dark ? lv_color_hex(0x6E5C10) : lv_color_hex(0x9A8420);
            c2 = dark ? lv_color_hex(0x40350A) : lv_color_hex(0x6E5C10);
        }
        if (i == ch_sel) {
            c1 = lv_color_hex(0xFFE36A);
            c2 = COL_YELLOW;
        }
        lv_obj_set_style_bg_color(ch_sq[i], c1, 0);
        lv_obj_set_style_bg_grad_color(ch_sq[i], c2, 0);
        lv_obj_add_flag(ch_dot[i], LV_OBJ_FLAG_HIDDEN);
        const lv_image_dsc_t *sp = ch_sprite(ch_pos.b[i]);
        if (sp) {
            lv_image_set_src(ch_lbl[i], sp);
            lv_obj_remove_flag(ch_lbl[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(ch_lbl[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (ch_sel >= 0) {
        for (int k = 0; k < ch_legal_n; k++) {
            if (ch_legal[k].from == ch_sel) {
                int t = ch_legal[k].to;
                lv_obj_remove_flag(ch_dot[t], LV_OBJ_FLAG_HIDDEN);
                lv_obj_set_size(ch_dot[t], ch_pos.b[t] ? 40 : 16, ch_pos.b[t] ? 40 : 16);
                lv_obj_center(ch_dot[t]);
            }
        }
    }
}

static void ch_after_move(void)
{
    ch_legal_n = ch_legal_moves(&ch_pos, ch_legal);
    int k = ch_king_sq(&ch_pos, ch_pos.side);
    bool check = ch_attacked(&ch_pos, k, ch_pos.side == WHITE ? BLACK : WHITE);
    if (ch_legal_n == 0) {
        ch_over = true;
        if (check) {
            bool you_won = ch_pos.side == BLACK;
            if (you_won) {
                s_best[1]++;
            }
            sfx_play(you_won ? SFX_SUCCESS : SFX_ERROR);
            show_msg(you_won ? "CHECKMATE - YOU WIN" : "CHECKMATE - CPU WINS");
        } else {
            show_msg("STALEMATE");
        }
    }
    lv_label_set_text(ch_status, ch_over ? "GAME OVER" : ch_pos.side == WHITE ? (check ? "CHECK! YOUR MOVE" : "YOUR MOVE")
                      : "CPU THINKING...");
    ch_paint();
}

static void ch_scale_cb(void *obj, int32_t v)
{
    lv_obj_set_style_transform_scale(obj, v * 256 / 100, 0);
}

static void ch_x_cb(void *obj, int32_t v)
{
    lv_obj_set_x(obj, v);
}
static void ch_y_cb(void *obj, int32_t v)
{
    lv_obj_set_y(obj, v);
}

static int8_t ch_anim_to = -1;
static void ch_slide_done(lv_anim_t *a)
{
    if (ch_mover) {
        lv_obj_delete(ch_mover);
        ch_mover = NULL;
    }
    if (ch_anim_to >= 0) {
        lv_obj_set_style_opa(ch_lbl[ch_anim_to], LV_OPA_COVER, 0);
        lv_anim_t p;
        lv_anim_init(&p);
        lv_anim_set_var(&p, ch_lbl[ch_anim_to]);
        lv_anim_set_values(&p, 125, 100);
        lv_anim_set_duration(&p, 150);
        lv_anim_set_exec_cb(&p, ch_scale_cb);
        lv_anim_start(&p);
        ch_anim_to = -1;
    }
}

/* glide the moving piece from its square to the destination */
static void ch_slide(const lv_image_dsc_t *sp, int from, int to)
{
    if (ch_mover) {
        lv_obj_delete(ch_mover);
    }
    ch_mover = lv_image_create(ch_board);
    lv_image_set_src(ch_mover, sp);
    lv_obj_remove_flag(ch_mover, LV_OBJ_FLAG_CLICKABLE);
    int fx = (from % 8) * CH_SQ, fy = (from / 8) * CH_SQ, tx = (to % 8) * CH_SQ, ty = (to / 8) * CH_SQ;
    lv_obj_set_pos(ch_mover, fx, fy);
    lv_obj_set_style_opa(ch_lbl[to], LV_OPA_TRANSP, 0);
    ch_anim_to = to;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, ch_mover);
    lv_anim_set_duration(&a, 260);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_values(&a, fx, tx);
    lv_anim_set_exec_cb(&a, ch_x_cb);
    lv_anim_start(&a);
    lv_anim_set_values(&a, fy, ty);
    lv_anim_set_exec_cb(&a, ch_y_cb);
    lv_anim_set_completed_cb(&a, ch_slide_done);
    lv_anim_start(&a);
}

static void ch_do_move(const cmove_t *m)
{
    if (ch_hist_n < 200) {
        ch_hist[ch_hist_n++] = ch_pos;
    }
    bool capture = ch_pos.b[m->to] != EMPTY || (m->flags & 1);
    const lv_image_dsc_t *sp = ch_sprite(ch_pos.b[m->from]);
    ch_apply(&ch_pos, m);
    ch_last_from = m->from;
    ch_last_to = m->to;
    sfx_play(capture ? SFX_EXIT : SFX_BLIP);
    ch_after_move();
    if (sp) {
        ch_slide(m->promo ? ch_sprite(ch_pos.b[m->to]) : sp, m->from, m->to);
    }
}

static void ch_tick(lv_timer_t *t)
{
    if (ch_over) {
        return;
    }
    if (ch_pos.side == BLACK && ch_ai_state == 0) {
        if (ch_worker) {
            ch_ai_state = 1;
            xTaskNotifyGive(ch_worker);
        }
    } else if (ch_ai_state == 2) {
        ch_ai_state = 0;
        cmove_t m = ch_ai_move;
        ch_do_move(&m);
    }
}

static void ch_square_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (ch_over || ch_pos.side != WHITE || ch_ai_state) {
        return;
    }
    if (ch_sel >= 0) {
        for (int k = 0; k < ch_legal_n; k++) {
            if (ch_legal[k].from == ch_sel && ch_legal[k].to == i) {
                ch_sel = -1;
                ch_do_move(&ch_legal[k]);
                return;
            }
        }
    }
    if (ch_pos.b[i] && PCOLOR(ch_pos.b[i]) == WHITE) {
        ch_sel = i;
        sfx_play(SFX_TAP);
    } else {
        ch_sel = -1;
    }
    ch_paint();
}

static void ch_btn_cb(lv_event_t *e)
{
    int v = (int)(intptr_t)lv_event_get_user_data(e);
    if (ch_ai_state == 1) {
        return;
    }
    if (v == 0) {                    /* new game */
        ch_reset();
        show_msg(NULL);
    } else if (v == 1) {             /* undo: back to before the player's last move */
        if (ch_hist_n >= 2) {
            ch_hist_n -= 2;
            ch_pos = ch_hist[ch_hist_n];
            ch_over = false;
            ch_last_from = ch_last_to = -1;
            show_msg(NULL);
        }
    } else {                         /* level */
        ch_depth = ch_depth % 3 + 1;
        static const char *lv[] = {"", "LEVEL: EASY", "LEVEL: NORMAL", "LEVEL: HARD"};
        lv_label_set_text(lv_obj_get_child(ch_level_btn, 0), lv[ch_depth]);
    }
    ch_ai_state = 0;
    ch_sel = -1;
    ch_after_move();
}

static void chess_start(lv_obj_t *area)
{
    lv_obj_t *bd = lv_obj_create(area);
    lv_obj_remove_style_all(bd);
    lv_obj_set_size(bd, 8 * CH_SQ + 12, 8 * CH_SQ + 12);
    lv_obj_align(bd, LV_ALIGN_LEFT_MID, 24, 0);
    lv_obj_set_style_bg_color(bd, lv_color_hex(0x0A0A08), 0);
    lv_obj_set_style_bg_opa(bd, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(bd, COL_YELLOW, 0);
    lv_obj_set_style_border_width(bd, 2, 0);
    lv_obj_set_style_radius(bd, 10, 0);
    lv_obj_set_style_shadow_color(bd, COL_YELLOW, 0);
    lv_obj_set_style_shadow_width(bd, 24, 0);
    lv_obj_set_style_shadow_opa(bd, LV_OPA_30, 0);
    lv_obj_set_style_pad_all(bd, 4, 0);
    lv_obj_remove_flag(bd, LV_OBJ_FLAG_SCROLLABLE);
    ch_board = bd;
    ch_mover = NULL;
    for (int i = 0; i < 64; i++) {
        lv_obj_t *s = lv_obj_create(bd);
        lv_obj_remove_style_all(s);
        lv_obj_set_size(s, CH_SQ, CH_SQ);
        lv_obj_set_pos(s, (i % 8) * CH_SQ, (i / 8) * CH_SQ);
        lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_grad_dir(s, LV_GRAD_DIR_VER, 0);
        lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(s, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(s, ch_square_cb, LV_EVENT_PRESSED, (void *)(intptr_t)i);
        lv_obj_t *dot = lv_obj_create(s);
        lv_obj_remove_style_all(dot);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, COL_GREEN, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_50, 0);
        lv_obj_set_style_border_color(dot, COL_GREEN, 0);
        lv_obj_set_style_border_width(dot, 2, 0);
        lv_obj_set_style_shadow_color(dot, COL_GREEN, 0);
        lv_obj_set_style_shadow_width(dot, 12, 0);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(dot, LV_OBJ_FLAG_HIDDEN);
        lv_obj_t *l = lv_image_create(s);
        lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_transform_pivot_x(l, 23, 0);
        lv_obj_set_style_transform_pivot_y(l, 23, 0);
        lv_obj_center(l);
        ch_sq[i] = s;
        ch_lbl[i] = l;
        ch_dot[i] = dot;
    }
    lv_obj_t *side = lv_obj_create(area);
    lv_obj_remove_style_all(side);
    lv_obj_set_size(side, 300, 370);
    lv_obj_align(side, LV_ALIGN_RIGHT_MID, -20, 0);
    lv_obj_set_flex_flow(side, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(side, 12, 0);
    ch_status = ui_label(side, FONT_STENCIL_S, COL_YELLOW, "YOUR MOVE");
    ui_label(side, FONT_SMALL, COL_DIM, "You play YELLOW.\nTap a piece, then a\nglowing green target.");
    lv_obj_t *b = ui_btn(side, LV_SYMBOL_REFRESH " NEW GAME", ch_btn_cb, (void *)0);
    lv_obj_set_width(b, LV_PCT(100));
    b = ui_btn(side, LV_SYMBOL_LEFT " UNDO", ch_btn_cb, (void *)1);
    lv_obj_set_width(b, LV_PCT(100));
    ch_level_btn = ui_btn_red(side, "LEVEL: NORMAL", ch_btn_cb, (void *)2);
    lv_obj_set_width(ch_level_btn, LV_PCT(100));
    ch_reset();
    ch_after_move();
    set_score("WINS %d", s_best[1]);
    s_timer = lv_timer_create(ch_tick, 120, NULL);
}

/* ================================================================== STACK OPS (falling blocks) */
#define SO_W 10
#define SO_H 18
#define SO_C 21
static uint8_t so_grid[SO_H][SO_W];
static int so_piece, so_rot, so_x, so_y, so_next, so_score, so_lines, so_level;
static bool so_over;
static lv_obj_t *so_obj, *so_info, *so_next_obj;
static uint32_t so_flash_rows, so_flash_ticks;
static const uint32_t SO_COL[8] = {0, 0xE8C21E, 0xC8301C, 0x58D36A, 0x40A0FF, 0xF08030, 0xC060E0, 0x40E0D0};
/* 7 shapes x 4 rotations, 4 cells each (x,y in a 4x4 box) */
static const uint8_t SO_SHAPES[7][4][4][2] = {
    {{{0, 1}, {1, 1}, {2, 1}, {3, 1}}, {{2, 0}, {2, 1}, {2, 2}, {2, 3}}, {{0, 2}, {1, 2}, {2, 2}, {3, 2}}, {{1, 0}, {1, 1}, {1, 2}, {1, 3}}},
    {{{1, 0}, {2, 0}, {1, 1}, {2, 1}}, {{1, 0}, {2, 0}, {1, 1}, {2, 1}}, {{1, 0}, {2, 0}, {1, 1}, {2, 1}}, {{1, 0}, {2, 0}, {1, 1}, {2, 1}}},
    {{{1, 0}, {0, 1}, {1, 1}, {2, 1}}, {{1, 0}, {1, 1}, {2, 1}, {1, 2}}, {{0, 1}, {1, 1}, {2, 1}, {1, 2}}, {{1, 0}, {0, 1}, {1, 1}, {1, 2}}},
    {{{1, 0}, {2, 0}, {0, 1}, {1, 1}}, {{1, 0}, {1, 1}, {2, 1}, {2, 2}}, {{1, 1}, {2, 1}, {0, 2}, {1, 2}}, {{0, 0}, {0, 1}, {1, 1}, {1, 2}}},
    {{{0, 0}, {1, 0}, {1, 1}, {2, 1}}, {{2, 0}, {1, 1}, {2, 1}, {1, 2}}, {{0, 1}, {1, 1}, {1, 2}, {2, 2}}, {{1, 0}, {0, 1}, {1, 1}, {0, 2}}},
    {{{0, 0}, {0, 1}, {1, 1}, {2, 1}}, {{1, 0}, {2, 0}, {1, 1}, {1, 2}}, {{0, 1}, {1, 1}, {2, 1}, {2, 2}}, {{1, 0}, {1, 1}, {0, 2}, {1, 2}}},
    {{{2, 0}, {0, 1}, {1, 1}, {2, 1}}, {{1, 0}, {1, 1}, {1, 2}, {2, 2}}, {{0, 1}, {1, 1}, {2, 1}, {0, 2}}, {{0, 0}, {1, 0}, {1, 1}, {1, 2}}},
};

static bool so_fits(int p, int r, int x, int y)
{
    for (int i = 0; i < 4; i++) {
        int cx = x + SO_SHAPES[p][r][i][0], cy = y + SO_SHAPES[p][r][i][1];
        if (cx < 0 || cx >= SO_W || cy >= SO_H) {
            return false;
        }
        if (cy >= 0 && so_grid[cy][cx]) {
            return false;
        }
    }
    return true;
}

static void so_info_update(void)
{
    lv_label_set_text_fmt(so_info, "SCORE\n%d\n\nLINES\n%d\n\nLEVEL\n%d", so_score, so_lines, so_level);
    set_score("STACK OPS  -  BEST %d", s_best[2] > so_score ? s_best[2] : so_score);
}

static void so_spawn(void)
{
    so_piece = so_next;
    so_next = RND(7);
    so_rot = 0;
    so_x = 3;
    so_y = -1;
    if (!so_fits(so_piece, so_rot, so_x, so_y)) {
        so_over = true;
        record_best(2, so_score, false);
        sfx_play(SFX_ERROR);
        show_msg("STACK OVERFLOW\ntap to restart");
    }
}

static void so_lock(void)
{
    for (int i = 0; i < 4; i++) {
        int cx = so_x + SO_SHAPES[so_piece][so_rot][i][0], cy = so_y + SO_SHAPES[so_piece][so_rot][i][1];
        if (cy >= 0) {
            so_grid[cy][cx] = so_piece + 1;
        }
    }
    int cleared = 0;
    so_flash_rows = 0;
    for (int y = SO_H - 1; y >= 0; y--) {
        bool full = true;
        for (int x = 0; x < SO_W; x++) {
            if (!so_grid[y][x]) {
                full = false;
            }
        }
        if (full) {
            so_flash_rows |= 1u << y;
            cleared++;
        }
    }
    if (cleared) {
        so_flash_ticks = 3;              /* flash, then collapse */
        static const int pts[5] = {0, 100, 300, 500, 800};
        so_score += pts[cleared] * so_level;
        so_lines += cleared;
        so_level = 1 + so_lines / 10;
        sfx_play(cleared >= 4 ? SFX_SUCCESS : SFX_TAB);
    } else {
        sfx_play(SFX_KEY);
        so_spawn();
    }
    so_info_update();
    if (so_next_obj) {
        lv_obj_invalidate(so_next_obj);
    }
}

static void so_collapse(void)
{
    uint8_t ng[SO_H][SO_W];
    memset(ng, 0, sizeof(ng));
    int dst = SO_H - 1;
    for (int y = SO_H - 1; y >= 0; y--) {
        if (!(so_flash_rows & (1u << y))) {
            memcpy(ng[dst--], so_grid[y], SO_W);
        }
    }
    memcpy(so_grid, ng, sizeof(ng));
    so_flash_rows = 0;
    so_spawn();
}

static void so_cell(lv_layer_t *L, int ox, int oy, int x, int y, uint32_t col, lv_opa_t opa)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(col);
    d.bg_opa = opa;
    d.radius = 3;
    d.border_color = lv_color_lighten(lv_color_hex(col), 110);
    d.border_width = 2;
    d.border_side = LV_BORDER_SIDE_TOP | LV_BORDER_SIDE_LEFT;
    d.border_opa = opa;
    lv_area_t a = {ox + x * SO_C + 1, oy + y * SO_C + 1, ox + x * SO_C + SO_C - 2, oy + y * SO_C + SO_C - 2};
    lv_draw_rect(L, &d, &a);
}

static void so_draw(lv_event_t *e)
{
    lv_layer_t *L = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(so_obj, &a);
    int ox = a.x1 + 3, oy = a.y1 + 3;
    for (int y = 0; y < SO_H; y++) {
        bool flash = so_flash_rows & (1u << y);
        for (int x = 0; x < SO_W; x++) {
            if (so_grid[y][x]) {
                so_cell(L, ox, oy, x, y, flash ? 0xFFFFFF : SO_COL[so_grid[y][x]], LV_OPA_COVER);
            }
        }
    }
    if (!so_over && !so_flash_rows) {
        int gy = so_y;
        while (so_fits(so_piece, so_rot, so_x, gy + 1)) {
            gy++;
        }
        for (int i = 0; i < 4; i++) {        /* ghost piece */
            int cx = so_x + SO_SHAPES[so_piece][so_rot][i][0], cy = gy + SO_SHAPES[so_piece][so_rot][i][1];
            if (cy >= 0) {
                so_cell(L, ox, oy, cx, cy, SO_COL[so_piece + 1], LV_OPA_20);
            }
        }
        for (int i = 0; i < 4; i++) {
            int cx = so_x + SO_SHAPES[so_piece][so_rot][i][0], cy = so_y + SO_SHAPES[so_piece][so_rot][i][1];
            if (cy >= 0) {
                so_cell(L, ox, oy, cx, cy, SO_COL[so_piece + 1], LV_OPA_COVER);
            }
        }
    }
}

static void so_next_draw(lv_event_t *e)
{
    lv_layer_t *L = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(so_next_obj, &a);
    for (int i = 0; i < 4; i++) {
        so_cell(L, a.x1 + 6, a.y1 + 10, SO_SHAPES[so_next][0][i][0], SO_SHAPES[so_next][0][i][1], SO_COL[so_next + 1], LV_OPA_COVER);
    }
}

static void so_tick(lv_timer_t *t)
{
    if (so_over) {
        return;
    }
    if (so_flash_rows) {
        if (--so_flash_ticks == 0) {
            so_collapse();
        }
        lv_obj_invalidate(so_obj);
        return;
    }
    static int fall;
    int speed = 18 - so_level * 2;      /* ticks per row (tick = 33 ms) */
    if (++fall >= (speed < 3 ? 3 : speed)) {
        fall = 0;
        if (so_fits(so_piece, so_rot, so_x, so_y + 1)) {
            so_y++;
        } else {
            so_lock();
        }
        lv_obj_invalidate(so_obj);
    }
}

static void so_reset(void)
{
    memset(so_grid, 0, sizeof(so_grid));
    so_score = so_lines = 0;
    so_level = 1;
    so_over = false;
    so_flash_rows = 0;
    so_next = RND(7);
    so_spawn();
    so_info_update();
    show_msg(NULL);
}

static void so_act(int a)
{
    if (so_over || so_flash_rows) {
        return;
    }
    switch (a) {
    case 0: if (so_fits(so_piece, so_rot, so_x - 1, so_y)) so_x--; break;
    case 1: if (so_fits(so_piece, so_rot, so_x + 1, so_y)) so_x++; break;
    case 2: {
        int nr = (so_rot + 1) & 3;
        for (int kick = 0; kick < 3; kick++) {        /* simple wall kicks */
            int dx = kick == 0 ? 0 : kick == 1 ? -1 : 1;
            if (so_fits(so_piece, nr, so_x + dx, so_y)) {
                so_rot = nr;
                so_x += dx;
                break;
            }
        }
        sfx_play(SFX_KEY);
        break;
    }
    case 3: if (so_fits(so_piece, so_rot, so_x, so_y + 1)) so_y++; break;
    case 4:
        while (so_fits(so_piece, so_rot, so_x, so_y + 1)) {
            so_y++;
            so_score += 2;
        }
        sfx_play(SFX_SWIPE);
        so_lock();
        break;
    }
    lv_obj_invalidate(so_obj);
}

static void so_btn(lv_event_t *e)
{
    so_act((int)(intptr_t)lv_event_get_user_data(e));
}

static void so_input(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_GESTURE) {
        lv_dir_t d = lv_indev_get_gesture_dir(lv_indev_active());
        so_act(d == LV_DIR_LEFT ? 0 : d == LV_DIR_RIGHT ? 1 : d == LV_DIR_BOTTOM ? 4 : 2);
        lv_indev_wait_release(lv_indev_active());
    } else if (c == LV_EVENT_SHORT_CLICKED) {
        if (so_over) {
            so_reset();
        } else {
            so_act(2);
        }
    }
}

static void stack_start(lv_obj_t *area)
{
    lv_obj_set_style_bg_color(area, lv_color_hex(0x050608), 0);
    lv_obj_set_style_bg_opa(area, LV_OPA_COVER, 0);
    lv_obj_add_flag(area, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(area, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(area, so_input, LV_EVENT_GESTURE, NULL);

    /* the well: a small object, so each frame only repaints this area */
    so_obj = lv_obj_create(area);
    lv_obj_remove_style_all(so_obj);
    lv_obj_set_size(so_obj, SO_W * SO_C + 6, SO_H * SO_C + 6);
    lv_obj_align(so_obj, LV_ALIGN_CENTER, -40, 0);
    lv_obj_set_style_bg_color(so_obj, lv_color_hex(0x08090C), 0);
    lv_obj_set_style_bg_opa(so_obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(so_obj, COL_YELLOW, 0);
    lv_obj_set_style_border_width(so_obj, 2, 0);
    lv_obj_set_style_radius(so_obj, 6, 0);
    lv_obj_set_style_shadow_color(so_obj, COL_YELLOW, 0);
    lv_obj_set_style_shadow_width(so_obj, 22, 0);
    lv_obj_set_style_shadow_opa(so_obj, LV_OPA_30, 0);
    lv_obj_add_flag(so_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(so_obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(so_obj, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(so_obj, so_draw, LV_EVENT_DRAW_MAIN_END, NULL);
    lv_obj_add_event_cb(so_obj, so_input, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(so_obj, so_input, LV_EVENT_SHORT_CLICKED, NULL);

    so_info = ui_label(area, FONT_STENCIL_S, COL_YELLOW, "");
    lv_obj_align(so_info, LV_ALIGN_TOP_LEFT, 30, 20);
    lv_obj_t *nl = ui_label(area, FONT_SMALL, COL_DIM, "NEXT");
    lv_obj_align_to(nl, so_obj, LV_ALIGN_OUT_RIGHT_TOP, 20, 0);
    so_next_obj = lv_obj_create(area);
    lv_obj_remove_style_all(so_next_obj);
    lv_obj_set_size(so_next_obj, 4 * SO_C + 12, 3 * SO_C + 16);
    lv_obj_align_to(so_next_obj, so_obj, LV_ALIGN_OUT_RIGHT_TOP, 16, 24);
    lv_obj_set_style_border_color(so_next_obj, COL_YELLOW_DK, 0);
    lv_obj_set_style_border_width(so_next_obj, 1, 0);
    lv_obj_set_style_radius(so_next_obj, 6, 0);
    lv_obj_add_event_cb(so_next_obj, so_next_draw, LV_EVENT_DRAW_MAIN_END, NULL);

    /* thumb controls */
    lv_obj_t *b;
    b = ui_btn(area, LV_SYMBOL_LEFT, so_btn, (void *)0);
    lv_obj_set_size(b, 96, 76);
    lv_obj_align(b, LV_ALIGN_BOTTOM_LEFT, 20, -20);
    b = ui_btn(area, LV_SYMBOL_RIGHT, so_btn, (void *)1);
    lv_obj_set_size(b, 96, 76);
    lv_obj_align(b, LV_ALIGN_BOTTOM_LEFT, 126, -20);
    b = ui_btn(area, LV_SYMBOL_REFRESH, so_btn, (void *)2);
    lv_obj_set_size(b, 96, 76);
    lv_obj_align(b, LV_ALIGN_BOTTOM_RIGHT, -126, -20);
    b = ui_btn_red(area, LV_SYMBOL_DOWN, so_btn, (void *)4);
    lv_obj_set_size(b, 96, 76);
    lv_obj_align(b, LV_ALIGN_BOTTOM_RIGHT, -20, -20);
    so_reset();
    s_timer = lv_timer_create(so_tick, 33, NULL);
}

/* ================================================================== shell */
#define NGAMES 3
static const game_t GAMES[NGAMES] = {
    {LV_SYMBOL_EYE_OPEN, "CHESS", "You vs CPU - 3 levels, undo", chess_start, NULL},
    {LV_SYMBOL_SHUFFLE, "SNAKE", "Swipe or tap to steer", snake_start, NULL},
    {LV_SYMBOL_DOWNLOAD, "STACK OPS", "Drop, rotate, clear lines", stack_start, NULL},
};

static void best_text(int i, char *b, int len)
{
    switch (i) {
    case 0: snprintf(b, len, "WINS %d", s_best[1]); break;
    case 1: snprintf(b, len, "BEST %d", s_best[0]); break;
    default: snprintf(b, len, "BEST %d", s_best[2]); break;
    }
}

static void exit_cb(lv_event_t *e)
{
    sfx_play(SFX_EXIT);
    stop_timer();
    if (s_cur_game == 0) {
        while (ch_ai_state == 1) {       /* let a running chess search finish */
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        ch_ai_state = 0;
    }
    if (s_cur_game >= 0) {
        char b[32];
        best_text(s_cur_game, b, sizeof(b));
        lv_label_set_text(s_best_lbl[s_cur_game], b);
    }
    s_cur_game = -1;
    lv_obj_delete(s_overlay);
    s_overlay = NULL;
}

static void launch_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    sfx_play(SFX_TAB);
    s_cur_game = i;
    s_overlay = ui_fullscreen();
    lv_obj_set_flex_flow(s_overlay, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(s_overlay, 4, 0);
    lv_obj_set_style_pad_row(s_overlay, 4, 0);

    lv_obj_t *bar = lv_obj_create(s_overlay);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, LV_PCT(100), 50);
    lv_obj_set_style_bg_color(bar, COL_BLACK, 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(bar, 10, 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bar, 16, 0);
    ui_label(bar, FONT_STENCIL_S, COL_YELLOW, GAMES[i].name);
    s_score = ui_label(bar, FONT_MED, COL_TEXT, "");
    lv_obj_set_flex_grow(s_score, 1);
    lv_obj_t *x = ui_btn_red(bar, LV_SYMBOL_CLOSE " EXIT", exit_cb, NULL);
    lv_obj_set_style_min_height(x, 42, 0);
    lv_obj_set_style_pad_ver(x, 4, 0);

    s_area = lv_obj_create(s_overlay);
    lv_obj_remove_style_all(s_area);
    lv_obj_set_width(s_area, LV_PCT(100));
    lv_obj_set_flex_grow(s_area, 1);
    lv_obj_remove_flag(s_area, LV_OBJ_FLAG_SCROLLABLE);

    s_msg = lv_obj_create(s_overlay);
    lv_obj_add_flag(s_msg, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_size(s_msg, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_align(s_msg, LV_ALIGN_CENTER, 0, 20);
    lv_obj_set_style_bg_color(s_msg, COL_BLACK, 0);
    lv_obj_set_style_bg_opa(s_msg, LV_OPA_90, 0);
    lv_obj_set_style_border_color(s_msg, COL_YELLOW, 0);
    lv_obj_set_style_border_width(s_msg, 3, 0);
    lv_obj_set_style_pad_all(s_msg, 16, 0);
    lv_obj_remove_flag(s_msg, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *ml = ui_label(s_msg, FONT_STENCIL_S, COL_YELLOW, "");
    lv_obj_set_style_text_align(ml, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_flag(s_msg, LV_OBJ_FLAG_HIDDEN);

    GAMES[i].start(s_area);
}

void page_games_create(lv_obj_t *tab)
{
    xTaskCreate(ch_worker_task, "chess_ai", 12288, NULL, 2, &ch_worker);
    lv_obj_remove_flag(tab, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(tab, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tab, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    static const uint32_t accent[NGAMES] = {0xE8C21E, 0x58D36A, 0xC8301C};
    for (int i = 0; i < NGAMES; i++) {
        lv_color_t ac = lv_color_hex(accent[i]);
        lv_obj_t *c = lv_obj_create(tab);
        lv_obj_remove_style_all(c);
        lv_obj_set_size(c, 228, 300);
        lv_obj_set_style_bg_color(c, lv_color_hex(0x0B0C0E), 0);
        lv_obj_set_style_bg_opa(c, LV_OPA_90, 0);
        lv_obj_set_style_bg_grad_color(c, lv_color_hex(0x1E2016), 0);
        lv_obj_set_style_bg_grad_dir(c, LV_GRAD_DIR_VER, 0);
        lv_obj_set_style_border_color(c, ac, 0);
        lv_obj_set_style_border_width(c, 2, 0);
        lv_obj_set_style_radius(c, 16, 0);
        lv_obj_set_style_shadow_color(c, ac, 0);
        lv_obj_set_style_shadow_width(c, 20, 0);
        lv_obj_set_style_shadow_opa(c, LV_OPA_30, 0);
        lv_obj_set_style_shadow_opa(c, LV_OPA_80, LV_STATE_PRESSED);
        lv_obj_set_style_transform_scale(c, 245, LV_STATE_PRESSED);
        lv_obj_set_style_transform_pivot_x(c, 114, 0);
        lv_obj_set_style_transform_pivot_y(c, 150, 0);
        lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(c, launch_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        if (i == 0) {
            extern const lv_image_dsc_t spr_y_k;
            lv_obj_t *im = lv_image_create(c);
            lv_image_set_src(im, &spr_y_k);
            lv_image_set_scale(im, 512);
            lv_obj_align(im, LV_ALIGN_TOP_MID, 0, 40);
        } else {
            lv_obj_t *ic = ui_label(c, FONT_HUGE, ac, GAMES[i].icon);
            lv_obj_align(ic, LV_ALIGN_TOP_MID, 0, 40);
        }
        lv_obj_t *n = ui_label(c, FONT_STENCIL_M, COL_TEXT, GAMES[i].name);
        lv_obj_align(n, LV_ALIGN_TOP_MID, 0, 140);
        lv_obj_t *h = ui_label(c, FONT_SMALL, COL_DIM, GAMES[i].hint);
        lv_obj_set_width(h, 200);
        lv_obj_set_style_text_align(h, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(h, LV_LABEL_LONG_WRAP);
        lv_obj_align(h, LV_ALIGN_TOP_MID, 0, 196);
        char b[32];
        best_text(i, b, sizeof(b));
        s_best_lbl[i] = ui_label(c, FONT_MED, ac, b);
        lv_obj_align(s_best_lbl[i], LV_ALIGN_BOTTOM_MID, 0, -18);
    }
}
