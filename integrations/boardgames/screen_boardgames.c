/*
 * screen_boardgames.c - the screens of the Bordspellen app (boardgames_ui.so):
 * a game page per game (board on the left, information and buttons on the
 * right), the game menu and the settings. Port of the QML app's screens;
 * the logic lives in bg_app.c.
 *
 * One LVGL screen holds whichever page is showing; the pages keep their own
 * back history. Boards are drawn by one object each (no object per square).
 */
#include "lvgl/lvgl.h"
#include "screens.h"
#include "settings.h"
#include "theme.h"
#include "plugin_abi.h"
#include "bg_app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

FT_PLUGIN_DECLARE_ABI(
    FT_SETTINGS_FIELD(home_light_mode));

/* ======================================================================== */
/* basics                                                                   */
/* ======================================================================== */

enum { P_GAME, P_MENU, P_SETTINGS };

static int T1;                                  /* Toon 1: 800x480 */
#define PX(nxt, t1) (T1 ? (t1) : (nxt))

static lv_obj_t   * s_scr;
static lv_obj_t   * s_page;
static lv_timer_t * s_timer;
static int          s_kind = P_GAME;
static int          s_hist[8];
static int          s_nhist;
static uint32_t     s_shown_at;                 /* moves animate once the page has been up 400 ms */

static const char * base_dir(void) {
    const char * d = getenv("BG_DIR");
    return d && d[0] ? d : "/mnt/data/integrations/boardgames";
}

static const lv_font_t * F(int px) {
    if (px <= 12) return &lv_font_montserrat_12;
    if (px <= 14) return &lv_font_montserrat_14;
    if (px <= 16) return &lv_font_montserrat_16;
    if (px <= 18) return &lv_font_montserrat_18;
    if (px <= 20) return &lv_font_montserrat_20;
    if (px <= 22) return &lv_font_montserrat_22;
    if (px <= 24) return &lv_font_montserrat_24;
    return &lv_font_montserrat_28;
}

static lv_color_t C(uint32_t rgb) { return lv_color_hex(rgb); }

static lv_obj_t * box(lv_obj_t * parent, int x, int y, int w, int h, uint32_t bg, int radius) {
    lv_obj_t * o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    if (bg != 0xFFFFFFFFu) {
        lv_obj_set_style_bg_color(o, C(bg), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t * label(lv_obj_t * parent, const char * txt, int px, uint32_t col) {
    lv_obj_t * l = lv_label_create(parent);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, F(px), 0);
    lv_obj_set_style_text_color(l, C(col), 0);
    return l;
}

enum { B_NORMAL, B_PRIMARY, B_DANGER };

static lv_obj_t * button(lv_obj_t * parent, const char * txt, int w, int h, int variant,
                         lv_event_cb_t cb, void * ud) {
    lv_obj_t * b = lv_btn_create(parent);
    lv_obj_set_size(b, w, h);
    uint32_t bgc = variant == B_PRIMARY ? 0x2563eb : variant == B_DANGER ? 0xb0301c : THEME_BTN_BG;
    uint32_t fg = variant == B_NORMAL ? THEME_TEXT_HI : 0xffffff;
    lv_obj_set_style_bg_color(b, C(bgc), 0);
    lv_obj_set_style_radius(b, PX(8, 6), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 2, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_set_style_text_opa(b, LV_OPA_50, LV_STATE_DISABLED);
    lv_obj_t * l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, F(PX(18, 14)), 0);
    lv_obj_set_style_text_color(l, C(fg), 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_style_max_width(l, w - 8, 0);
    lv_obj_center(l);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    return b;
}

static void btn_text(lv_obj_t * b, const char * txt) {
    if (!b) return;
    lv_obj_t * l = lv_obj_get_child(b, 0);
    if (l && strcmp(lv_label_get_text(l), txt)) lv_label_set_text(l, txt);
}

static void btn_enable(lv_obj_t * b, int on) {
    if (!b) return;
    if (on) lv_obj_clear_state(b, LV_STATE_DISABLED); else lv_obj_add_state(b, LV_STATE_DISABLED);
}

static void set_text(lv_obj_t * l, const char * t) {
    if (l && strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t);
}

static void show(lv_obj_t * o, int on) {
    if (!o) return;
    if (on) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static uint32_t sev_colour(int sev) {
    switch (sev) {
        case 1: return 0x3c8a3c;
        case 2: return 0xb7791f;
        case 3: return 0xb0301c;
        default: return THEME_TEXT_DIM;
    }
}

/* ======================================================================== */
/* chess pieces: the PNGs scaled once to each size and kept                 */
/* ======================================================================== */

#define PIECE_SIZES 6
static lv_img_dsc_t * s_pieces[PIECE_SIZES][13];
static int s_piece_px[PIECE_SIZES];

static const lv_img_dsc_t * piece_img(int piece, int px) {
    if (!piece || abs(piece) > 6) return NULL;
    int slot = -1;
    for (int i = 0; i < PIECE_SIZES; i++) {
        if (s_piece_px[i] == px) { slot = i; break; }
        if (!s_piece_px[i]) { s_piece_px[i] = px; slot = i; break; }
    }
    if (slot < 0) return NULL;
    lv_img_dsc_t ** f = &s_pieces[slot][piece + 6];
    if (*f) return *f;
    /* pieces/<px>/ holds them scaled beforehand (tools/scale_pieces.py); the
     * 64 px originals are zoomed only for a size that is not there */
    static const char names[] = " pnbrqk";
    char path[320];
    snprintf(path, sizeof path, "%s/pieces/%d/%c%c.png", base_dir(), px, piece > 0 ? 'w' : 'b', names[abs(piece)]);
    int scaled = access(path, R_OK) == 0;
    if (!scaled)
        snprintf(path, sizeof path, "%s/pieces/%c%c.png", base_dir(), piece > 0 ? 'w' : 'b', names[abs(piece)]);
    char src[330];
    snprintf(src, sizeof src, "S:%s", path);
    lv_obj_t * scr = lv_obj_create(NULL);           /* never shown */
    lv_obj_t * im = lv_img_create(scr);
    lv_img_set_src(im, src);
    if (!scaled) {
        lv_img_set_antialias(im, true);
        lv_img_set_pivot(im, 0, 0);
        lv_img_set_zoom(im, (uint16_t)(px * 256 / 64));
    }
    lv_obj_set_size(im, px, px);                    /* the snapshot is exactly px x px */
    lv_obj_update_layout(scr);
    *f = lv_snapshot_take(im, LV_IMG_CF_TRUE_COLOR_ALPHA);
    lv_obj_del(scr);
    return *f;
}

/* ======================================================================== */
/* board geometry and drawing                                               */
/* ======================================================================== */

typedef struct {
    int cols, rows, cell, piece, frame_w, frame_h, gx, gy, framed;
} geo_t;

static void geo_for(int game, geo_t * g) {
    memset(g, 0, sizeof *g);
    switch (game) {
        case BG_DAMMEN:
            g->cols = g->rows = 10; g->cell = PX(48, 35); g->piece = PX(38, 27); g->framed = 1; break;
        case BG_VIER:
            g->cols = 7; g->rows = 6; g->cell = PX(66, 52); g->piece = g->cell - 2 * PX(7, 5); break;
        case BG_REVERSI:
            g->cols = g->rows = 8; g->cell = PX(58, 44); g->piece = PX(50, 38); g->framed = 1; break;
        default:
            g->cols = g->rows = 8; g->cell = PX(58, 44); g->piece = PX(52, 40); g->framed = 1; break;
    }
    if (g->framed) {
        g->frame_w = g->cols * g->cell + PX(32, 24);
        g->frame_h = g->frame_w;
        g->gx = g->frame_w - PX(10, 7) - g->cols * g->cell;
        g->gy = PX(10, 7);
    } else {                                   /* vier: half a column to spare on each side for the finger */
        g->frame_w = g->cols * g->cell + g->cell;
        g->frame_h = g->rows * g->cell;
        g->gx = g->cell / 2;
        g->gy = 0;
    }
}

static int flipped_for(const bg_ctrl_t * c) {
    return (c->game == BG_SCHAAK || c->game == BG_DAMMEN) && bg_my_colour(c) == BG_SECOND;
}

/* board square shown in grid cell row/col (counted from the top left) */
static int square_at(int game, int flipped, int row, int col) {
    switch (game) {
        case BG_SCHAAK:  return flipped ? row * 8 + (7 - col) : (7 - row) * 8 + col;
        case BG_DAMMEN:  return flipped ? row * 10 + (9 - col) : (9 - row) * 10 + col;
        case BG_REVERSI: return row * 8 + col;
        default:         return row * 7 + col;
    }
}

static void cell_of(int game, int flipped, int sq, int * row, int * col) {
    switch (game) {
        case BG_SCHAAK:  *row = flipped ? sq / 8 : 7 - sq / 8;   *col = flipped ? 7 - sq % 8 : sq % 8; break;
        case BG_DAMMEN:  *row = flipped ? sq / 10 : 9 - sq / 10; *col = flipped ? 9 - sq % 10 : sq % 10; break;
        case BG_REVERSI: *row = sq / 8; *col = sq % 8; break;
        default:         *row = sq / 7; *col = sq % 7; break;
    }
}

/* ---- move animations ------------------------------------------------------ */

enum { A_NONE, A_SLIDE, A_DROP, A_FLIP };

static struct {
    int      kind, game, dur;
    uint32_t start;
    int      to_sq, piece;
    int      fx, fy, tx, ty;                    /* slide: piece top-left in grid pixels */
    int      cell, row;                         /* drop */
    int      old_board[64];                     /* flip: the colours before the move */
    int      delay[64];
} A;

static int s_seen_anim[BG_NGAMES];
static int s_shown_board[BG_NGAMES][100];
static int s_have_shown[BG_NGAMES];
static lv_obj_t * s_board;                      /* the board object on the game page */

static float anim_t(void) {
    if (A.kind == A_NONE) return 1;
    uint32_t el = lv_tick_elaps(A.start);
    return el >= (uint32_t)A.dur ? 1.0f : (float)el / (float)A.dur;
}

static float ease_out(float t) { return 1 - (1 - t) * (1 - t); }

static float bounce(float t) {                  /* OutBounce */
    if (t < 1 / 2.75f) return 7.5625f * t * t;
    if (t < 2 / 2.75f) { t -= 1.5f / 2.75f; return 7.5625f * t * t + 0.75f; }
    if (t < 2.5f / 2.75f) { t -= 2.25f / 2.75f; return 7.5625f * t * t + 0.9375f; }
    t -= 2.625f / 2.75f;
    return 7.5625f * t * t + 0.984375f;
}

static void start_anim_for(bg_ctrl_t * c) {
    geo_t g;
    geo_for(c->game, &g);
    int fl = flipped_for(c);
    A.kind = A_NONE;
    A.game = c->game;
    A.start = lv_tick_get();
    if (c->game == BG_SCHAAK || c->game == BG_DAMMEN) {
        int from = c->pos.last_from, to = c->pos.last_to;
        if (from < 0 || to < 0 || from >= c->pos.cells || to >= c->pos.cells || !c->pos.board[to]) return;
        int fr, fc, tr, tc;
        cell_of(c->game, fl, from, &fr, &fc);
        cell_of(c->game, fl, to, &tr, &tc);
        int pad = (g.cell - g.piece) / 2;
        A.fx = fc * g.cell + pad; A.fy = fr * g.cell + pad;
        A.tx = tc * g.cell + pad; A.ty = tr * g.cell + pad;
        A.to_sq = to;
        A.piece = c->pos.board[to];
        A.dur = 170;
        A.kind = A_SLIDE;
    } else if (c->game == BG_VIER) {
        if (c->pos.last_cell < 0) return;
        A.cell = c->pos.last_cell;
        A.row = c->pos.last_cell / 7;
        A.dur = 240 + A.row * 35;
        A.kind = A_DROP;
    } else {
        if (!s_have_shown[c->game]) return;
        int last = c->pos.last_to, any = 0, maxd = 0;
        for (int s = 0; s < 64; s++) {
            A.old_board[s] = s_shown_board[c->game][s];
            A.delay[s] = 0;
            if (last >= 0 && last < 64) {
                int dr = abs(s / 8 - last / 8), dc = abs(s % 8 - last % 8);
                A.delay[s] = (dr > dc ? dr : dc) * 28;
            }
            if (A.old_board[s] != c->pos.board[s]) { any = 1; if (A.delay[s] > maxd) maxd = A.delay[s]; }
        }
        if (!any) return;
        A.to_sq = last;
        A.dur = maxd + 200;
        A.kind = A_FLIP;
    }
}

/* ---- drawing ---------------------------------------------------------------- */

static void fill(lv_draw_ctx_t * dc, int x, int y, int w, int h, uint32_t col, lv_opa_t opa, int radius) {
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = C(col);
    d.bg_opa = opa;
    d.radius = radius;
    lv_area_t a = { x, y, x + w - 1, y + h - 1 };
    lv_draw_rect(dc, &d, &a);
}

static void ring(lv_draw_ctx_t * dc, int x, int y, int w, int h, int bw, uint32_t col, lv_opa_t opa, int radius) {
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_opa = LV_OPA_TRANSP;
    d.border_width = bw;
    d.border_color = C(col);
    d.border_opa = opa;
    d.radius = radius;
    lv_area_t a = { x, y, x + w - 1, y + h - 1 };
    lv_draw_rect(dc, &d, &a);
}

static void disc(lv_draw_ctx_t * dc, int cx, int cy, int w, int h, uint32_t col, int bw, uint32_t bcol, lv_opa_t opa) {
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = C(col);
    d.bg_opa = opa;
    d.radius = LV_RADIUS_CIRCLE;
    d.border_width = bw;
    d.border_color = C(bcol);
    d.border_opa = opa;
    lv_area_t a = { cx - w / 2, cy - h / 2, cx - w / 2 + w - 1, cy - h / 2 + h - 1 };
    lv_draw_rect(dc, &d, &a);
}

static void text_at(lv_draw_ctx_t * dc, int cx, int cy, const char * t, int px, uint32_t col) {
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.font = F(px);
    d.color = C(col);
    d.align = LV_TEXT_ALIGN_CENTER;
    int h = lv_font_get_line_height(d.font);
    lv_area_t a = { cx - 20, cy - h / 2, cx + 20, cy + h / 2 + 1 };
    lv_draw_label(dc, &d, &a, t, NULL);
}

static void draw_piece_img(lv_draw_ctx_t * dc, int piece, int px, int x, int y, int boxw) {
    const lv_img_dsc_t * im = piece_img(piece, px);
    if (!im) return;
    lv_draw_img_dsc_t d;
    lv_draw_img_dsc_init(&d);
    int w = im->header.w, h = im->header.h;
    lv_area_t a = { x + (boxw - w) / 2, y + (boxw - h) / 2, 0, 0 };
    a.x2 = a.x1 + w - 1;
    a.y2 = a.y1 + h - 1;
    lv_draw_img(dc, &d, &a, im);
}

static void draw_dam(lv_draw_ctx_t * dc, int cx, int cy, int size, int piece, int bw) {
    disc(dc, cx, cy, size, size, piece > 0 ? 0xf4f0e5 : 0x252525, bw, piece > 0 ? 0x9b8b72 : 0x111111, LV_OPA_COVER);
    if (abs(piece) == 2) {
        int in = size * 48 / 100;
        disc(dc, cx, cy, in, in, piece > 0 ? 0xf4f0e5 : 0x252525, 2, piece > 0 ? 0xc7b99f : 0x666666, LV_OPA_COVER);
    }
}

static lv_opa_t pulse_opa(int lo) {                 /* 0.5 .. 1 every 520 ms */
    uint32_t t = lv_tick_get() % 520;
    int v = t < 260 ? (int)t : (int)(520 - t);
    return (lv_opa_t)(lo + (255 - lo) * v / 260);
}

static int in_list(const int * l, int n, int v) {
    for (int i = 0; i < n; i++) if (l[i] == v) return 1;
    return 0;
}

static int s_pressed_col = -1;

/* the full board of a game page; ox/oy = the grid's top left on screen */
static void draw_board(lv_draw_ctx_t * dc, bg_ctrl_t * c, const geo_t * g, int ox, int oy) {
    int game = c->game, fl = flipped_for(c), cs = g->cell;
    const bg_pos_t * p = &c->pos;
    int replay = bg_replaying(c);
    float t = A.kind != A_NONE && A.game == game ? anim_t() : 1;
    int animating = A.kind != A_NONE && A.game == game && t < 1;

    if (game == BG_VIER) {
        fill(dc, ox, oy, 7 * cs, 6 * cs, 0x1f4e9c, LV_OPA_COVER, PX(10, 8));
        if (s_pressed_col >= 0) fill(dc, ox + s_pressed_col * cs, oy, cs, 6 * cs, 0xffffff, 0x22, 0);
        int dm = cs - 2 * PX(7, 5);
        lv_area_t board = { ox, oy, ox + 7 * cs - 1, oy + 6 * cs - 1 }, saved = *dc->clip_area, clip;
        for (int i = 0; i < 42; i++) {
            int row = i / 7, col = i % 7;
            int cx = ox + col * cs + cs / 2, cy = oy + row * cs + cs / 2;
            int v = p->board[i];
            uint32_t colr = v == 1 ? 0xe2001a : v == 2 ? 0xf7c600 : 0xf4f4f4;
            int win = in_list(p->win_cells, p->n_win, i);
            int bw = 0;
            uint32_t bc = 0x333333;
            lv_opa_t opa = LV_OPA_COVER;
            if (win) { bw = PX(5, 4); bc = 0xffffff; }
            else if (i == c->pending_cell) { bw = 4; bc = 0x4fc3f7; opa = pulse_opa(102); }
            else if (i == c->hint_cell && !replay) { bw = 4; bc = 0xffd54f; }
            else if (i == p->last_cell) { bw = 3; }
            if (animating && A.kind == A_DROP && i == A.cell) {
                disc(dc, cx, cy, dm, dm, 0xf4f4f4, 0, 0, LV_OPA_COVER);            /* the hole behind it */
                int dy = (int)(-(A.row + 1) * cs * (1 - bounce(t)));
                if (_lv_area_intersect(&clip, &saved, &board)) {
                    dc->clip_area = &clip;
                    disc(dc, cx, cy + dy, dm, dm, colr, bw, bc, opa);
                    dc->clip_area = &saved;
                }
                continue;
            }
            disc(dc, cx, cy, dm, dm, colr, bw, bc, opa);
        }
        return;
    }

    /* the frame's labels */
    int lab_px = PX(13, 11);
    uint32_t lab_col = game == BG_REVERSI ? 0x85b892 : 0xdfcaa7;
    char t2[4];
    for (int i = 0; i < g->rows; i++) {
        int n = game == BG_REVERSI ? 8 - i : (fl ? i + 1 : g->rows - i);
        snprintf(t2, sizeof t2, "%d", n);
        text_at(dc, ox - g->gx + PX(4, 3) + PX(7, 5), oy + i * cs + cs / 2, t2, lab_px, lab_col);
    }
    for (int i = 0; i < g->cols; i++) {
        char ch = game == BG_REVERSI ? (char)('a' + i) : (char)(fl ? 'a' + g->cols - 1 - i : 'a' + i);
        snprintf(t2, sizeof t2, "%c", ch);
        text_at(dc, ox + i * cs + cs / 2, oy + g->rows * cs + PX(8, 6), t2, lab_px, lab_col);
    }

    int legal[64], nlegal = 0;
    if (game == BG_REVERSI && bg_my_turn(c) && !replay && c->state == BG_RUNNING)
        nlegal = bg_reversi_moves(p->board, p->to_move, legal);

    const lv_area_t * clip = dc->clip_area;
    for (int row = 0; row < g->rows; row++) {
        for (int col = 0; col < g->cols; col++) {
            int x = ox + col * cs, y = oy + row * cs;
            if (x > clip->x2 || y > clip->y2 || x + cs <= clip->x1 || y + cs <= clip->y1) continue;
            int sq = square_at(game, fl, row, col);
            int piece = p->board[sq];

            if (game == BG_REVERSI) {
                fill(dc, x, y, cs, cs, 0x246835, LV_OPA_COVER, 0);
                ring(dc, x, y, cs, cs, 1, 0x3d8354, LV_OPA_COVER, 0);
                if (sq == p->last_to) fill(dc, x, y, cs, cs, 0xcddc39, 0x55, 0);
                if (sq == c->hint_to && !replay) ring(dc, x, y, cs, cs, PX(4, 3), 0xffd54f, LV_OPA_COVER, 0);
                if (sq == c->pending_cell) ring(dc, x, y, cs, cs, PX(4, 3), 0x4fc3f7, pulse_opa(128), 0);
                if (!piece && in_list(legal, nlegal, sq)) {
                    int d = PX(12, 9);
                    disc(dc, x + cs / 2, y + cs / 2, d, d, p->to_move == BG_FIRST ? 0x000000 : 0xffffff, 0, 0, 0x88);
                }
                int shown = piece;
                int wscale = 256;
                if (animating && A.kind == A_FLIP) {
                    int el = (int)(t * A.dur);
                    if (sq == A.to_sq) {
                        wscale = el >= 170 ? 256 : el * 256 / 170;
                    } else if (A.old_board[sq] != piece && A.old_board[sq]) {
                        int e = el - A.delay[sq];
                        if (e < 0) shown = A.old_board[sq];
                        else if (e < 90) { shown = A.old_board[sq]; wscale = 256 - e * 256 / 90; }
                        else if (e < 180) wscale = (e - 90) * 256 / 90;
                    }
                }
                if (shown) {
                    int w = g->piece * wscale / 256;
                    if (w > 0)
                        disc(dc, x + cs / 2, y + cs / 2, w, g->piece, shown == 1 ? 0x141414 : 0xf2f2f2,
                             PX(2, 1), shown == 1 ? 0x2b2b2b : 0xc4c4c4, LV_OPA_COVER);
                }
                continue;
            }

            /* schaak and dammen */
            int light = game == BG_SCHAAK ? (((sq >> 3) + (sq & 7)) % 2 == 1) : (((sq / 10) + (sq % 10)) & 1);
            fill(dc, x, y, cs, cs, light ? 0xf0d9b5 : 0xb58863, LV_OPA_COVER, 0);
            int king_check = game == BG_SCHAAK && p->in_check && piece == BG_KING * (p->to_move == BG_FIRST ? 1 : -1);
            if (sq == c->selected) fill(dc, x, y, cs, cs, 0xf7ec3f, 0x99, 0);
            else if (king_check) fill(dc, x, y, cs, cs, 0xe53935, 0x99, 0);
            else if (sq == p->last_from || sq == p->last_to) fill(dc, x, y, cs, cs, 0xcddc39, 0x66, 0);
            if ((sq == c->hint_from || sq == c->hint_to) && !replay) ring(dc, x, y, cs, cs, PX(4, 3), 0xffd54f, LV_OPA_COVER, 0);
            if (sq == c->pending_from || sq == c->pending_to) ring(dc, x, y, cs, cs, PX(4, 3), 0x0d47a1, pulse_opa(128), 0);
            int target = in_list(c->targets, c->n_targets, sq);
            if (target && (!piece || game == BG_DAMMEN)) disc(dc, x + cs / 2, y + cs / 2, cs / 3, cs / 3, 0x000000, 0, 0, 0x55);
            if (target && piece && game == BG_SCHAAK) ring(dc, x, y, cs, cs, PX(5, 4), 0x000000, 0x77, 0);
            int hidden = animating && A.kind == A_SLIDE && sq == A.to_sq;
            if (piece && !hidden) {
                if (game == BG_SCHAAK) draw_piece_img(dc, piece, g->piece, x, y, cs);
                else draw_dam(dc, x + cs / 2, y + cs / 2, g->piece, piece, PX(3, 2));
            }
            if (sq == c->pending_to) {
                if (!piece || game == BG_DAMMEN) disc(dc, x + cs / 2, y + cs / 2, cs / 3, cs / 3, 0x000000, 0, 0, 0x55);
                else ring(dc, x, y, cs, cs, PX(5, 4), 0x000000, 0x77, 0);
            }
        }
    }
    if (game == BG_REVERSI) {                       /* the four guide dots of an Othello board */
        static const int gd[4][2] = { { 2, 2 }, { 6, 2 }, { 2, 6 }, { 6, 6 } };
        for (int i = 0; i < 4; i++) {
            int d = PX(7, 5);
            disc(dc, ox + gd[i][0] * cs, oy + gd[i][1] * cs, d, d, 0xa8cdb4, 0, 0, 0x99);
        }
    }
    if (animating && A.kind == A_SLIDE) {
        float e = ease_out(t);
        int x = ox + A.fx + (int)((A.tx - A.fx) * e), y = oy + A.fy + (int)((A.ty - A.fy) * e);
        if (game == BG_SCHAAK) draw_piece_img(dc, A.piece, g->piece, x, y, g->piece);
        else draw_dam(dc, x + g->piece / 2, y + g->piece / 2, g->piece, A.piece, PX(3, 2));
    }
}

/* ======================================================================== */
/* the game page                                                            */
/* ======================================================================== */

static struct {
    int game;
    geo_t g;
    lv_obj_t * frame, * promo, * replay_bar, * replay_lbl, * replay_slider;
    lv_obj_t * btn_back, * title;
    lv_obj_t * panel, * turn, * turn_disc, * turn_ring, * status, * legend, * extra, * extra_lbl1, * extra_lbl2;
    lv_obj_t * pass_note, * captured, * last_move, * net_text, * banner, * banner_lbl, * score_lbl;
    lv_obj_t * b_new, * b_next, * b_hint, * b_level, * b_undo, * b_other, * b_resign;
    int pulse_on;
} G;

static lv_obj_t * s_popup;                          /* rematch / choice / QR / keyboard */
static int s_popup_kind;
enum { POP_NONE, POP_REMATCH, POP_CHOICE, POP_QR, POP_KB };

static void go(int kind, int game);
static void go_back(void);
static void close_popup(void);

static bg_ctrl_t * cur(void) { return &bg.ctrl[G.game]; }

static void frame_draw_cb(lv_event_t * e) {
    lv_obj_t * o = lv_event_get_target(e);
    lv_draw_ctx_t * dc = lv_event_get_draw_ctx(e);
    draw_board(dc, cur(), &G.g, o->coords.x1 + G.g.gx, o->coords.y1 + G.g.gy);
}

static int touch_cell(lv_obj_t * o, int * row, int * col) {
    lv_point_t p;
    lv_indev_t * in = lv_indev_get_act();
    if (!in) return 0;
    lv_indev_get_point(in, &p);
    int x = p.x - o->coords.x1 - G.g.gx, y = p.y - o->coords.y1 - G.g.gy;
    *col = x < 0 ? -1 : x / G.g.cell;
    *row = y < 0 ? -1 : y / G.g.cell;
    return 1;
}

static void frame_touch_cb(lv_event_t * e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t * o = lv_event_get_target(e);
    bg_ctrl_t * c = cur();
    if (bg_replaying(c) || c->promo_pending) return;
    int row, col;
    if (!touch_cell(o, &row, &col)) return;
    if (c->game == BG_VIER) {
        /* the column follows the finger; the disc drops on release (also beside the board) */
        lv_point_t p;
        lv_indev_get_point(lv_indev_get_act(), &p);
        int x = p.x - o->coords.x1 - G.g.gx;
        int cc = x < 0 ? 0 : x / G.g.cell;
        if (cc > 6) cc = 6;
        if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
            if (cc != s_pressed_col) { s_pressed_col = cc; lv_obj_invalidate(o); }
        } else if (code == LV_EVENT_RELEASED) {
            int pc = s_pressed_col;
            s_pressed_col = -1;
            lv_obj_invalidate(o);
            if (pc >= 0) bg_tap_column(c, pc);
        } else if (code == LV_EVENT_PRESS_LOST) {
            s_pressed_col = -1;
            lv_obj_invalidate(o);
        }
        return;
    }
    if (code != LV_EVENT_CLICKED) return;
    if (row < 0 || col < 0 || row >= G.g.rows || col >= G.g.cols) return;
    int sq = square_at(c->game, flipped_for(c), row, col);
    if (c->game == BG_REVERSI) bg_tap_reversi(c, sq);
    else bg_tap_square(c, sq);
}

/* ---- buttons ---------------------------------------------------------------- */

static void on_new(lv_event_t * e)    { (void)e; bg_new_game_pressed(cur()); }
static void on_next(lv_event_t * e)   { (void)e; bg_toggle_starter(cur()); }
static void on_hint(lv_event_t * e)   { (void)e; bg_request_hint(cur()); }
static void on_resign(lv_event_t * e) { (void)e; bg_resign(cur()); }
static void on_other(lv_event_t * e)  { (void)e; go(P_MENU, -1); }
static void on_settings(lv_event_t * e) { (void)e; go(P_SETTINGS, -1); }
static void on_back(lv_event_t * e)   { (void)e; go_back(); }
static void on_close(lv_event_t * e)  { (void)e; ui_pop(); }

static void on_level(lv_event_t * e) {
    (void)e;
    if (bg_network_mode()) go(P_SETTINGS, -1);
    else bg_cycle_level(cur());
}

static void on_undo(lv_event_t * e) {
    (void)e;
    if (bg.mode == BG_MODE_SERVER) bg_find_random_room(G.game);
    else bg_undo(cur());
}

static void on_banner(lv_event_t * e) { (void)e; bg_join_waiting_game(); }

static void on_replay(lv_event_t * e) {
    int k = (int)(intptr_t)lv_event_get_user_data(e);
    bg_ctrl_t * c = cur();
    if (k == 0) bg_replay_first(c);
    else if (k == 1) bg_replay_prev(c);
    else if (k == 2) bg_replay_next(c);
    else bg_replay_last(c);
}

static void on_replay_slider(lv_event_t * e) {
    bg_replay_to(cur(), lv_slider_get_value(lv_event_get_target(e)));
}

static void on_promo(lv_event_t * e) {
    int piece = (int)(intptr_t)lv_event_get_user_data(e);
    if (piece) bg_choose_promotion(cur(), piece);
    else bg_cancel_promotion(cur());
}

/* ---- turn indicator ------------------------------------------------------- */

static void turn_pulse_cb(void * var, int32_t v) {
    lv_obj_t * d = var;
    lv_obj_set_size(d, v, v);
    lv_obj_center(d);
}

static void turn_colours(int first, uint32_t * fill_c, uint32_t * border) {
    switch (G.game) {
        case BG_VIER:    *fill_c = first ? 0xe2001a : 0xf7c600; *border = first ? 0xa30014 : 0xb08c00; break;
        case BG_REVERSI: *fill_c = first ? 0x141414 : 0xf2f2f2; *border = first ? 0x2b2b2b : 0xc4c4c4; break;
        default:         *fill_c = first ? 0xf4f0e5 : 0x252525; *border = first ? 0x9b8b72 : 0x111111; break;
    }
}

/* ---- refresh ----------------------------------------------------------------- */

static void refresh_game(void) {
    bg_ctrl_t * c = cur();
    char b[200];
    int net = bg_network_mode();
    int ds = PX(32, 24);

    /* turn indicator */
    int show_turn = c->state != BG_DRAW && c->net.id[0];
    show(G.turn, show_turn);
    if (show_turn) {
        uint32_t fc, bc;
        turn_colours(c->pos.to_move == BG_FIRST, &fc, &bc);
        lv_obj_set_style_bg_color(G.turn_disc, C(fc), 0);
        lv_obj_set_style_border_color(G.turn_disc, C(bc), 0);
        int pulse = bg_my_turn(c) && c->state == BG_RUNNING;
        if (pulse != G.pulse_on) {
            G.pulse_on = pulse;
            lv_anim_del(G.turn_disc, turn_pulse_cb);
            if (pulse) {
                lv_anim_t a;
                lv_anim_init(&a);
                lv_anim_set_var(&a, G.turn_disc);
                lv_anim_set_exec_cb(&a, turn_pulse_cb);
                lv_anim_set_values(&a, ds, ds * 113 / 100);
                lv_anim_set_time(&a, 620);
                lv_anim_set_playback_time(&a, 620);
                lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
                lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
                lv_anim_start(&a);
            } else {
                turn_pulse_cb(G.turn_disc, ds);
            }
        }
        int ring_on = bg_clock_running(c) && c->net.turn_seconds > 0;
        show(G.turn_ring, ring_on);
        if (ring_on) {
            int64_t total = (int64_t)c->net.turn_seconds * 1000;
            int frac = (int)(c->time_left * 360 / (total ? total : 1));
            if (frac < 0) frac = 0;
            if (frac > 360) frac = 360;
            lv_arc_set_angles(G.turn_ring, 0, (uint16_t)frac);
            lv_obj_set_style_arc_color(G.turn_ring, C(bg_clock_urgent(c) ? 0xb0301c : 0x3c8a3c), LV_PART_INDICATOR);
        }
    }

    bg_status_text(c, b, sizeof b);
    set_text(G.status, b);
    lv_obj_set_style_text_color(G.status, C(bg_clock_urgent(c) ? 0xb0301c : THEME_TEXT_HI), 0);
    bg_legend_text(c, b, sizeof b);
    set_text(G.legend, b);

    /* game specific lines */
    if (G.game == BG_REVERSI) {
        int bl = 0, wh = 0;
        for (int i = 0; i < 64; i++) { if (c->pos.board[i] == 1) bl++; else if (c->pos.board[i] == 2) wh++; }
        snprintf(b, sizeof b, "Zwart: %d", bl);
        set_text(G.extra_lbl1, b);
        snprintf(b, sizeof b, "Wit: %d", wh);
        set_text(G.extra_lbl2, b);
        show(G.pass_note, bg_must_pass(c) && !bg_replaying(c));
    }
    if (G.game == BG_SCHAAK && G.captured) lv_obj_invalidate(G.captured);

    if (G.last_move) {
        if (c->pos.last_text[0]) snprintf(b, sizeof b, "Laatste zet: %s", c->pos.last_text);
        else snprintf(b, sizeof b, "Nog geen zet gedaan");
        set_text(G.last_move, b);
    }
    int sev;
    bg_net_message(b, sizeof b, &sev);
    set_text(G.net_text, b);
    show(G.net_text, b[0] != 0);
    lv_obj_set_style_text_color(G.net_text, C(bg_net_configured() ? sev_colour(sev) : THEME_TEXT_DIM), 0);

    int banner = net && bg.waiting_game >= 0 && bg.waiting_game != G.game &&
                 (!bg_opponent_joined(c) || c->state != BG_RUNNING || bg_total_moves(c) == 0);
    show(G.banner, banner);
    if (banner) {
        snprintf(b, sizeof b, "%s wacht op %s! Tik om mee te spelen", bg.waiting_host, bg_game_title(bg.waiting_game));
        set_text(G.banner_lbl, b);
    }

    bg_score_text(c, b, sizeof b);
    set_text(G.score_lbl, b);

    snprintf(b, sizeof b, "Volgend spel: %s", bg_colour_name(c, c->human_starts ? BG_FIRST : BG_SECOND));
    btn_text(G.b_next, b);
    btn_enable(G.b_hint, bg_can_hint(c));
    if (net) snprintf(b, sizeof b, "Tegen: %s", bg_mode_name(bg.mode));
    else snprintf(b, sizeof b, "Niveau: %s", bg_level_name(G.game, c->level));
    btn_text(G.b_level, b);
    if (bg.mode == BG_MODE_SERVER) {
        btn_text(G.b_undo, bg_is_random_room() ? "Andere speler" : "Zoek speler");
        btn_enable(G.b_undo, !bg.matchmaking_busy);
    } else {
        btn_text(G.b_undo, "Zet terug");
        btn_enable(G.b_undo, bg_can_undo(c));
    }
    btn_enable(G.b_resign, bg_can_resign(c));

    /* replay bar under the board once the game is over */
    int total = bg_total_moves(c);
    int rb = c->state != BG_RUNNING && total > 0;
    show(G.replay_bar, rb);
    if (rb) {
        int step = bg_replaying(c) ? c->replay_step : total;
        snprintf(b, sizeof b, "Zet %d / %d", step, total);
        set_text(G.replay_lbl, b);
        lv_slider_set_range(G.replay_slider, 0, total);
        if (lv_slider_get_value(G.replay_slider) != step) lv_slider_set_value(G.replay_slider, step, LV_ANIM_OFF);
    }

    show(G.promo, c->promo_pending);

    /* a new move: animate it once the page has been up a moment */
    if (c->anim_seq != s_seen_anim[G.game]) {
        s_seen_anim[G.game] = c->anim_seq;
        if (lv_tick_elaps(s_shown_at) > 400 && !bg_replaying(c)) start_anim_for(c);
    }
    if (!bg_replaying(c)) {
        memcpy(s_shown_board[G.game], c->pos.board, sizeof(int) * 100);
        s_have_shown[G.game] = 1;
    }
    lv_obj_invalidate(G.frame);
}

/* captured chess pieces, drawn small in a row */
static void captured_draw_cb(lv_event_t * e) {
    lv_obj_t * o = lv_event_get_target(e);
    lv_draw_ctx_t * dc = lv_event_get_draw_ctx(e);
    bg_ctrl_t * c = cur();
    static const int initial[6] = { 0, 8, 2, 2, 2, 1 };
    static const int order[5] = { 5, 4, 3, 2, 1 };
    int white = bg_my_colour(c) != BG_SECOND;
    int count[7] = { 0 };
    for (int i = 0; i < 64; i++) {
        int p = c->pos.board[i];
        if (white && p > 0 && p <= 5) count[p]++;
        else if (!white && p < 0 && -p <= 5) count[-p]++;
    }
    int sz = PX(22, 17), x = o->coords.x1;
    for (int j = 0; j < 5; j++) {
        int t = order[j];
        for (int k = 0; k < initial[t] - count[t]; k++) {
            draw_piece_img(dc, white ? t : -t, sz, x, o->coords.y1, sz);
            x += sz + 2;
        }
    }
}

static void build_game(int game) {
    memset(&G, 0, sizeof G);
    G.game = game;
    geo_t * g = &G.g;
    geo_for(game, g);
    bg_ctrl_t * c = cur();
    int W = LV_HOR_RES, H = LV_VER_RES;

    int fx, fy, panel_w, gap;
    switch (game) {
        case BG_DAMMEN: fx = PX(24, 18); fy = PX(16, 12); panel_w = PX(458, 366); gap = PX(26, 18); break;
        case BG_VIER:   fx = PX(32, 24) - g->gx; fy = PX(20, 16); panel_w = PX(400, 305); gap = PX(40, 30); break;
        default:        fx = PX(24, 18); fy = PX(16, 12); panel_w = PX(458, 366); gap = PX(30, 22); break;
    }
    if (game == BG_VIER) gap -= g->gx;             /* measured from the board, not the touch margin */

    G.frame = box(s_page, fx, fy, g->frame_w, g->frame_h, g->framed ? (game == BG_REVERSI ? 0x153d1f : 0x5d4037) : 0xFFFFFFFFu, 4);
    lv_obj_add_flag(G.frame, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(G.frame, frame_draw_cb, LV_EVENT_DRAW_MAIN_END, NULL);
    lv_obj_add_event_cb(G.frame, frame_touch_cb, LV_EVENT_ALL, NULL);
    s_board = G.frame;

    /* promotion choice over the board */
    G.promo = box(s_page, fx + g->gx, fy + g->gy, g->cols * g->cell, g->rows * g->cell, 0x000000, 0);
    lv_obj_set_style_bg_opa(G.promo, 0xd0, 0);
    lv_obj_add_flag(G.promo, LV_OBJ_FLAG_CLICKABLE);
    {
        lv_obj_t * l = label(G.promo, "Kies promotie:", PX(20, 16), 0xffffff);
        lv_obj_align(l, LV_ALIGN_CENTER, 0, -PX(70, 54));
        static const int pieces[4] = { BG_QUEEN, BG_KNIGHT, BG_ROOK, BG_BISHOP };
        int bw = PX(68, 52), sp = PX(10, 8), total = 4 * bw + 3 * sp;
        int colour = bg_my_colour(c) == BG_SECOND || (bg_is_local2p() && c->pos.to_move == BG_SECOND) ? -1 : 1;
        for (int i = 0; i < 4; i++) {
            lv_obj_t * pb = box(G.promo, (g->cols * g->cell - total) / 2 + i * (bw + sp), (g->rows * g->cell - bw) / 2,
                                bw, bw, 0xf0d9b5, 6);
            lv_obj_set_style_border_width(pb, 2, 0);
            lv_obj_set_style_border_color(pb, C(0x5d4037), 0);
            lv_obj_add_flag(pb, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(pb, on_promo, LV_EVENT_CLICKED, (void *)(intptr_t)pieces[i]);
            lv_obj_t * im = lv_img_create(pb);
            const lv_img_dsc_t * d = piece_img(pieces[i] * colour, PX(58, 42));
            if (d) lv_img_set_src(im, d);
            lv_obj_center(im);
        }
        lv_obj_t * cb = button(G.promo, "Annuleren", PX(140, 110), PX(44, 36), B_NORMAL, on_promo, (void *)0);
        lv_obj_align(cb, LV_ALIGN_CENTER, 0, PX(80, 62));
    }
    show(G.promo, 0);

    /* replay bar */
    int rb_h = PX(44, 36);
    int board_x = fx + (game == BG_VIER ? g->gx : 0), board_w = game == BG_VIER ? 7 * g->cell : g->frame_w;
    uint32_t bar = game == BG_VIER ? 0xe8eff7 : 0xebe5de, border = game == BG_VIER ? 0xc0d4ec : 0xc2b8ad;
    uint32_t track = game == BG_VIER ? 0xc7d6ea : 0xcfc8bf, fillc = game == BG_VIER ? 0x5a7ca8 : 0x8a7c6c;
    G.replay_bar = box(s_page, board_x, fy + g->frame_h + PX(game == BG_VIER ? 10 : 8, game == BG_VIER ? 8 : 6), board_w, rb_h, bar, 4);
    lv_obj_set_style_border_width(G.replay_bar, 1, 0);
    lv_obj_set_style_border_color(G.replay_bar, C(border), 0);
    {
        int bw = PX(62, 50), bh = PX(34, 28), pad = PX(5, 4);
        static const char * sym[4] = { LV_SYMBOL_PREV, LV_SYMBOL_LEFT, LV_SYMBOL_RIGHT, LV_SYMBOL_NEXT };
        int xs[4] = { pad, pad + bw + pad, board_w - 2 * (bw + pad), board_w - bw - pad };
        for (int i = 0; i < 4; i++) {
            lv_obj_t * rbtn = lv_btn_create(G.replay_bar);
            lv_obj_set_size(rbtn, bw, bh);
            lv_obj_set_pos(rbtn, xs[i], (rb_h - bh) / 2);
            lv_obj_set_style_bg_color(rbtn, C(0xffffff), 0);
            lv_obj_set_style_radius(rbtn, 4, 0);
            lv_obj_set_style_shadow_width(rbtn, 0, 0);
            lv_obj_t * l = label(rbtn, sym[i], PX(16, 14), 0x565656);
            lv_obj_center(l);
            lv_obj_add_event_cb(rbtn, on_replay, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        }
        int mx = 2 * (bw + pad) + pad, mw = board_w - 2 * mx;
        G.replay_lbl = label(G.replay_bar, "", PX(15, 12), 0x565656);
        lv_obj_set_pos(G.replay_lbl, mx, PX(2, 1));
        lv_obj_set_width(G.replay_lbl, mw);
        lv_obj_set_style_text_align(G.replay_lbl, LV_TEXT_ALIGN_CENTER, 0);
        G.replay_slider = lv_slider_create(G.replay_bar);
        lv_obj_set_size(G.replay_slider, mw - 12, PX(6, 5));
        lv_obj_set_pos(G.replay_slider, mx + 6, rb_h - PX(13, 11));
        lv_obj_set_style_bg_color(G.replay_slider, C(track), LV_PART_MAIN);
        lv_obj_set_style_bg_color(G.replay_slider, C(fillc), LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(G.replay_slider, C(fillc), LV_PART_KNOB);
        lv_obj_set_style_pad_all(G.replay_slider, PX(5, 4), LV_PART_KNOB);
        lv_obj_set_ext_click_area(G.replay_slider, PX(14, 12));
        lv_obj_add_event_cb(G.replay_slider, on_replay_slider, LV_EVENT_VALUE_CHANGED, NULL);
    }
    show(G.replay_bar, 0);

    /* right column: header, then the panel */
    int px0 = fx + g->frame_w + gap;
    if (W - 8 - px0 > panel_w || game == BG_VIER) panel_w = W - 8 - px0 < PX(458, 366) ? W - 8 - px0 : PX(458, 366);
    int hh = PX(44, 38), bw0 = PX(54, 46);
    /* X at the top right corner of the screen (closes the app), the settings
     * gear beside it; a back arrow on the left only when there is a page to
     * go back to */
    lv_obj_t * bx = button(s_page, LV_SYMBOL_CLOSE, bw0, hh, B_NORMAL, on_close, NULL);
    lv_obj_set_pos(bx, W - PX(12, 8) - bw0, fy);
    lv_obj_t * bs = button(s_page, LV_SYMBOL_SETTINGS, bw0, hh, B_NORMAL, on_settings, NULL);
    lv_obj_set_pos(bs, W - PX(12, 8) - 2 * bw0 - PX(10, 8), fy);
    int tx = px0;
    if (s_nhist) {
        G.btn_back = button(s_page, LV_SYMBOL_LEFT, bw0, hh, B_NORMAL, on_back, NULL);
        lv_obj_set_pos(G.btn_back, px0, fy);
        tx = px0 + bw0 + PX(10, 8);
    }
    G.title = label(s_page, bg_game_title(game), PX(24, 20), THEME_TEXT_HI);
    lv_label_set_long_mode(G.title, LV_LABEL_LONG_DOT);
    lv_obj_set_width(G.title, W - PX(12, 8) - 2 * bw0 - PX(10, 8) - tx - PX(10, 8));
    lv_obj_set_pos(G.title, tx, fy + (hh - lv_font_get_line_height(F(PX(24, 20)))) / 2);

    int py = fy + hh + PX(10, 6);
    G.panel = lv_obj_create(s_page);
    lv_obj_remove_style_all(G.panel);
    lv_obj_set_pos(G.panel, px0, py);
    lv_obj_set_size(G.panel, panel_w, H - py - 2);
    lv_obj_set_flex_flow(G.panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(G.panel, PX(7, 5), 0);
    lv_obj_set_scrollbar_mode(G.panel, LV_SCROLLBAR_MODE_OFF);

    /* status row: turn disc (with the clock ring) and the status text */
    lv_obj_t * row = box(G.panel, 0, 0, panel_w, LV_SIZE_CONTENT, 0xFFFFFFFFu, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, PX(12, 8), 0);
    int ds = PX(32, 24), rw = PX(5, 4), rg = PX(4, 3), ts = ds + 2 * (rw + rg);
    G.turn = box(row, 0, 0, ts, ts, 0xFFFFFFFFu, 0);
    G.turn_ring = lv_arc_create(G.turn);
    lv_obj_set_size(G.turn_ring, ts, ts);
    lv_obj_center(G.turn_ring);
    lv_arc_set_rotation(G.turn_ring, 270);
    lv_arc_set_bg_angles(G.turn_ring, 0, 360);
    lv_obj_set_style_arc_opa(G.turn_ring, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_width(G.turn_ring, rw, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(G.turn_ring, false, LV_PART_INDICATOR);
    lv_obj_remove_style(G.turn_ring, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(G.turn_ring, LV_OBJ_FLAG_CLICKABLE);
    G.turn_disc = box(G.turn, 0, 0, ds, ds, 0xffffff, LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_width(G.turn_disc, PX(3, 2), 0);
    lv_obj_center(G.turn_disc);
    G.status = label(row, "", PX(22, 18), THEME_TEXT_HI);
    lv_label_set_long_mode(G.status, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(G.status, panel_w - ts - PX(12, 8));
    lv_obj_set_flex_grow(G.status, 1);
    lv_obj_set_style_max_height(G.status, 2 * lv_font_get_line_height(F(PX(22, 18))) + 2, 0);

    G.legend = label(G.panel, "", PX(18, 15), THEME_TEXT_DIM);
    lv_label_set_long_mode(G.legend, LV_LABEL_LONG_DOT);
    lv_obj_set_width(G.legend, panel_w);

    if (game == BG_SCHAAK) {
        G.captured = box(G.panel, 0, 0, panel_w, PX(22, 17), 0xFFFFFFFFu, 0);
        lv_obj_add_event_cb(G.captured, captured_draw_cb, LV_EVENT_DRAW_MAIN_END, NULL);
    }
    if (game == BG_REVERSI) {
        G.extra = box(G.panel, 0, 0, panel_w, PX(38, 30), 0xf5f5f5, 4);
        int dd = PX(18, 14);
        lv_obj_t * d1 = box(G.extra, PX(14, 10), (PX(38, 30) - dd) / 2, dd, dd, 0x141414, LV_RADIUS_CIRCLE);
        (void)d1;
        G.extra_lbl1 = label(G.extra, "", PX(17, 14), 0x333333);
        lv_obj_set_pos(G.extra_lbl1, PX(14, 10) + dd + 8, (PX(38, 30) - lv_font_get_line_height(F(PX(17, 14)))) / 2);
        lv_obj_t * d2 = box(G.extra, panel_w / 2, (PX(38, 30) - dd) / 2, dd, dd, 0xf2f2f2, LV_RADIUS_CIRCLE);
        lv_obj_set_style_border_width(d2, 1, 0);
        lv_obj_set_style_border_color(d2, C(0xc4c4c4), 0);
        G.extra_lbl2 = label(G.extra, "", PX(17, 14), 0x333333);
        lv_obj_set_pos(G.extra_lbl2, panel_w / 2 + dd + 8, (PX(38, 30) - lv_font_get_line_height(F(PX(17, 14)))) / 2);
        G.pass_note = label(G.panel, "Geen zetten mogelijk - beurt gaat over", PX(16, 13), 0xb7791f);
        show(G.pass_note, 0);
    }
    if (game != BG_VIER) {
        G.last_move = label(G.panel, "", PX(16, 13), THEME_TEXT_DIM);
        lv_label_set_long_mode(G.last_move, LV_LABEL_LONG_DOT);
        lv_obj_set_width(G.last_move, panel_w);
    }
    G.net_text = label(G.panel, "", PX(16, 13), THEME_TEXT_DIM);
    lv_label_set_long_mode(G.net_text, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(G.net_text, panel_w);

    G.banner = box(G.panel, 0, 0, panel_w, PX(46, 36), 0xdbeafe, PX(6, 4));
    lv_obj_set_style_border_width(G.banner, 1, 0);
    lv_obj_set_style_border_color(G.banner, C(0x3b82f6), 0);
    lv_obj_set_style_bg_color(G.banner, C(0xbfdbfe), LV_STATE_PRESSED);
    lv_obj_add_flag(G.banner, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(G.banner, on_banner, LV_EVENT_CLICKED, NULL);
    G.banner_lbl = label(G.banner, "", PX(16, 13), 0x1e40af);
    lv_label_set_long_mode(G.banner_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(G.banner_lbl, panel_w - 16);
    lv_obj_set_style_text_align(G.banner_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(G.banner_lbl);
    show(G.banner, 0);

    lv_obj_t * score = box(G.panel, 0, 0, panel_w, PX(56, 42), THEME_CARD_BG, 3);
    G.score_lbl = label(score, "", PX(20, 16), THEME_TEXT_HI);
    lv_obj_center(G.score_lbl);

    lv_obj_t * grid = box(G.panel, 0, 0, panel_w, LV_SIZE_CONTENT, 0xFFFFFFFFu, 0);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_row(grid, PX(10, 7), 0);
    lv_obj_set_style_pad_column(grid, 10, 0);
    lv_obj_set_style_pad_top(grid, PX(4, 2), 0);
    int bw = (panel_w - 10) / 2, bh = PX(44, 34);
    G.b_new    = button(grid, "Nieuw spel", bw, bh, B_PRIMARY, on_new, NULL);
    G.b_next   = button(grid, "", bw, bh, B_NORMAL, on_next, NULL);
    G.b_hint   = button(grid, "Hint", bw, bh, B_NORMAL, on_hint, NULL);
    G.b_level  = button(grid, "", bw, bh, B_NORMAL, on_level, NULL);
    G.b_undo   = button(grid, "", bw, bh, B_NORMAL, on_undo, NULL);
    G.b_other  = button(grid, "Ander spel", bw, bh, B_NORMAL, on_other, NULL);
    G.b_resign = button(grid, "Geef op", bw, bh, B_DANGER, on_resign, NULL);

    s_seen_anim[game] = c->anim_seq;
    A.kind = A_NONE;
    refresh_game();
}

/* ======================================================================== */
/* popups                                                                   */
/* ======================================================================== */

static void close_popup(void) {
    if (s_popup) lv_obj_del(s_popup);
    s_popup = NULL;
    s_popup_kind = POP_NONE;
}

static void on_popup_close(lv_event_t * e) { (void)e; close_popup(); }

static lv_obj_t * popup_card(int kind, int w, int h, int tap_outside_closes) {
    close_popup();
    s_popup_kind = kind;
    s_popup = box(s_scr, 0, 0, LV_HOR_RES, LV_VER_RES, 0x000000, 0);
    lv_obj_set_style_bg_opa(s_popup, 0xaa, 0);
    lv_obj_add_flag(s_popup, LV_OBJ_FLAG_CLICKABLE);
    if (tap_outside_closes) lv_obj_add_event_cb(s_popup, on_popup_close, LV_EVENT_CLICKED, NULL);
    lv_obj_t * card = box(s_popup, 0, 0, w, h, THEME_CARD_BG, PX(12, 9));
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, C(THEME_BORDER), 0);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);     /* taps on the card stay on it */
    lv_obj_center(card);
    return card;
}

static lv_obj_t * centered(lv_obj_t * card, const char * txt, int px, uint32_t col, int y, int w) {
    lv_obj_t * l = label(card, txt, px, col);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, w);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, y);
    return l;
}

static int s_rematch_game;

static void on_rematch(lv_event_t * e) {
    int yes = (int)(intptr_t)lv_event_get_user_data(e);
    close_popup();
    if (yes) bg_rematch(&bg.ctrl[s_rematch_game]);
}

static void show_rematch(void) {
    int w = PX(500, 400), h = PX(260, 210);
    lv_obj_t * card = popup_card(POP_REMATCH, w, h, 1);
    s_rematch_game = bg.ev.rematch_game;
    centered(card, "Partij afgelopen", PX(18, 15), THEME_TEXT_DIM, PX(22, 16), w - 40);
    uint32_t col = bg.ev.rematch_win ? 0x16a34a : (bg.ev.rematch_draw ? THEME_TEXT_HI : 0xb0301c);
    centered(card, bg.ev.rematch_text, PX(24, 19), col, PX(56, 44), w - 40);
    centered(card, "Wil je revanche spelen?", PX(18, 15), THEME_TEXT_DIM, PX(124, 100), w - 40);
    int bw = PX(180, 140), bh = PX(44, 36);
    lv_obj_t * y = button(card, "Revanche", bw, bh, B_PRIMARY, on_rematch, (void *)1);
    lv_obj_align(y, LV_ALIGN_BOTTOM_LEFT, (w - 2 * bw - 20) / 2, -PX(22, 16));
    lv_obj_t * n = button(card, "Bord bekijken", bw, bh, B_NORMAL, on_rematch, (void *)0);
    lv_obj_align(n, LV_ALIGN_BOTTOM_RIGHT, -(w - 2 * bw - 20) / 2, -PX(22, 16));
}

static void on_choice(lv_event_t * e) {
    int yes = (int)(intptr_t)lv_event_get_user_data(e);
    close_popup();
    bg_choice_answer(yes);
}

static void show_choice(void) {
    int w = PX(560, 440), h = PX(250, 200);
    lv_obj_t * card = popup_card(POP_CHOICE, w, h, 0);
    centered(card, bg.ev.choice_title, PX(18, 15), THEME_TEXT_DIM, PX(22, 16), w - 40);
    centered(card, bg.ev.choice_msg, PX(20, 16), THEME_TEXT_HI, PX(58, 44), w - PX(48, 36));
    int bw = PX(220, 175), bh = PX(44, 36);
    lv_obj_t * y = button(card, bg.ev.choice_yes, bw, bh, B_PRIMARY, on_choice, (void *)1);
    lv_obj_align(y, LV_ALIGN_BOTTOM_LEFT, (w - 2 * bw - 20) / 2, -PX(22, 16));
    lv_obj_t * n = button(card, bg.ev.choice_no, bw, bh, B_NORMAL, on_choice, (void *)0);
    lv_obj_align(n, LV_ALIGN_BOTTOM_RIGHT, -(w - 2 * bw - 20) / 2, -PX(22, 16));
}

static void show_qr(const char * url) {
    int w = PX(560, 450), h = PX(510, 420), qs = PX(250, 210);
    if (h > LV_VER_RES - 20) h = LV_VER_RES - 20;
    lv_obj_t * card = popup_card(POP_QR, w, h, 1);
    centered(card, "Speel mee op smartphone", PX(22, 18), THEME_TEXT_HI, PX(18, 12), w - 40);
    centered(card, "Scan met je camera om mee te spelen vanaf de bank:", PX(16, 13), THEME_TEXT_DIM, PX(52, 40), w - 40);
    lv_obj_t * frame = box(card, 0, 0, qs + PX(16, 12), qs + PX(16, 12), 0xffffff, 4);
    lv_obj_align(frame, LV_ALIGN_TOP_MID, 0, PX(86, 66));
    lv_obj_t * qr = lv_qrcode_create(frame, qs, lv_color_black(), lv_color_white());
    lv_qrcode_update(qr, url, (uint32_t)strlen(url));
    lv_obj_center(qr);
    lv_obj_t * ub = box(card, 0, 0, w - PX(60, 40), PX(32, 26), THEME_ROW_BG, 4);
    lv_obj_align(ub, LV_ALIGN_TOP_MID, 0, PX(86, 66) + qs + PX(28, 20));
    lv_obj_t * ul = label(ub, url, PX(14, 12), THEME_ACCENT_BLUE);
    lv_label_set_long_mode(ul, LV_LABEL_LONG_DOT);
    lv_obj_set_width(ul, w - PX(76, 56));
    lv_obj_set_style_text_align(ul, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(ul);
    lv_obj_t * cb = button(card, "Sluiten", PX(160, 120), PX(44, 36), B_NORMAL, on_popup_close, NULL);
    lv_obj_align(cb, LV_ALIGN_BOTTOM_MID, 0, -PX(16, 10));
}

/* ---- keyboard -------------------------------------------------------------- */

static void (*s_kb_save)(const char *);
static lv_obj_t * s_kb_ta;
static void refresh_page(void);

static void on_kb(lv_event_t * e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) {
        char b[200];
        snprintf(b, sizeof b, "%s", lv_textarea_get_text(s_kb_ta));
        void (*save)(const char *) = s_kb_save;
        close_popup();
        if (save) save(b);
        refresh_page();
    } else if (code == LV_EVENT_CANCEL) {
        close_popup();
    }
}

static void open_keyboard(const char * title, const char * value, int numeric, void (*save)(const char *)) {
    close_popup();
    s_popup_kind = POP_KB;
    s_kb_save = save;
    s_popup = box(s_scr, 0, 0, LV_HOR_RES, LV_VER_RES, THEME_BG, 0);
    lv_obj_add_flag(s_popup, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t * l = label(s_popup, title, PX(22, 18), THEME_TEXT_HI);
    lv_obj_set_pos(l, PX(24, 16), PX(16, 10));
    s_kb_ta = lv_textarea_create(s_popup);
    lv_textarea_set_one_line(s_kb_ta, true);
    lv_textarea_set_text(s_kb_ta, value);
    lv_obj_set_style_text_font(s_kb_ta, F(PX(22, 18)), 0);
    lv_obj_set_width(s_kb_ta, LV_HOR_RES - PX(48, 32));
    lv_obj_set_pos(s_kb_ta, PX(24, 16), PX(56, 42));
    lv_obj_t * kb = lv_keyboard_create(s_popup);
    lv_obj_set_size(kb, LV_HOR_RES, T1 ? 260 : 320);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_mode(kb, numeric ? LV_KEYBOARD_MODE_NUMBER : LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_keyboard_set_textarea(kb, s_kb_ta);
    lv_obj_add_event_cb(kb, on_kb, LV_EVENT_ALL, NULL);
}

/* ======================================================================== */
/* the menu                                                                 */
/* ======================================================================== */

static struct {
    lv_obj_t * card[BG_NGAMES], * mini[BG_NGAMES], * line[BG_NGAMES], * dot[BG_NGAMES];
    lv_obj_t * join[BG_NGAMES], * score[BG_NGAMES], * info;
    int img;
} M;

static int mini_cell(int game, int img) {
    if (game == BG_DAMMEN) return (img - 2) / 10;
    if (game == BG_VIER) return img / 7;
    return (img - 2) / 8;
}

static void mini_draw_cb(lv_event_t * e) {
    lv_obj_t * o = lv_event_get_target(e);
    lv_draw_ctx_t * dc = lv_event_get_draw_ctx(e);
    int game = (int)(intptr_t)lv_event_get_user_data(e);
    bg_ctrl_t * c = &bg.ctrl[game];
    int cs = mini_cell(game, M.img);
    int cols = game == BG_DAMMEN ? 10 : game == BG_VIER ? 7 : 8, rows = game == BG_DAMMEN ? 10 : game == BG_VIER ? 6 : 8;
    int framed = game != BG_VIER;
    int w = cols * cs + (framed ? 2 : 0), h = rows * cs + (framed ? 2 : 0);
    int x0 = o->coords.x1 + (lv_obj_get_width(o) - w) / 2, y0 = o->coords.y1 + (lv_obj_get_height(o) - h) / 2;
    fill(dc, x0, y0, w, h, game == BG_VIER ? 0x1f4e9c : game == BG_REVERSI ? 0x1b4d27 : 0x5d4037, LV_OPA_COVER, game == BG_SCHAAK ? 0 : 3);
    int ox = x0 + (framed ? 1 : 0), oy = y0 + (framed ? 1 : 0);
    int fl = flipped_for(c);
    const int * b = c->pos.board;
    for (int r = 0; r < rows; r++)
        for (int k = 0; k < cols; k++) {
            int x = ox + k * cs, y = oy + r * cs;
            int sq = square_at(game, fl, r, k);
            int p = b[sq];
            if (game == BG_SCHAAK) {
                fill(dc, x, y, cs, cs, (((sq >> 3) + (sq & 7)) % 2 == 1) ? 0xf0d9b5 : 0xb58863, LV_OPA_COVER, 0);
                if (p) draw_piece_img(dc, p, cs - 1, x, y, cs);
            } else if (game == BG_DAMMEN) {
                fill(dc, x, y, cs, cs, (((sq / 10) + (sq % 10)) & 1) ? 0xf0d9b5 : 0xb58863, LV_OPA_COVER, 0);
                if (p) disc(dc, x + cs / 2, y + cs / 2, cs - 2, cs - 2, p > 0 ? 0xf4f0e5 : 0x252525, 1, p > 0 ? 0x9b8b72 : 0x111111, LV_OPA_COVER);
            } else if (game == BG_REVERSI) {
                ring(dc, x, y, cs, cs, 1, 0x3d8354, LV_OPA_COVER, 0);
                if (p) disc(dc, x + cs / 2, y + cs / 2, cs - 3, cs - 3, p == 1 ? 0x141414 : 0xf2f2f2, 0, 0, LV_OPA_COVER);
            } else {
                disc(dc, x + cs / 2, y + cs / 2, cs - 3, cs - 3, p == 1 ? 0xe2001a : p == 2 ? 0xf7c600 : 0xf4f4f4, 0, 0, LV_OPA_COVER);
            }
        }
}

static void on_card(lv_event_t * e) {
    int game = (int)(intptr_t)lv_event_get_user_data(e);
    if (bg.waiting_game == game && bg_network_mode()) bg_join_waiting_game();
    else bg_open_game(game);
}

static void on_join(lv_event_t * e) {
    int game = (int)(intptr_t)lv_event_get_user_data(e);
    if (bg.n_strangers[game] > 0) bg_join_stranger(game, bg.strangers[game][0].room);
}

static void refresh_menu(void) {
    char b[200];
    int server = bg.mode == BG_MODE_SERVER;
    for (int g = 0; g < BG_NGAMES; g++) {
        bg_ctrl_t * c = &bg.ctrl[g];
        int cur_game = bg.current == g;
        lv_obj_set_style_border_width(M.card[g], cur_game ? 2 : 1, 0);
        lv_obj_set_style_border_color(M.card[g], C(cur_game ? 0x60a5fa : THEME_BORDER), 0);
        int my_turn = bg_network_mode() && bg_my_turn(c);
        int busy = c->net.id[0] && c->state == BG_RUNNING && bg_total_moves(c) > 0;
        int finished = c->net.id[0] && c->state != BG_RUNNING;
        int room_waiter = bg.waiting_game == g && !strcmp(bg.waiting_type, "room");
        int show_pool = server && !my_turn && !room_waiter && bg.n_strangers[g] > 0;
        uint32_t col = THEME_TEXT_DIM;
        b[0] = 0;
        if (my_turn) { snprintf(b, sizeof b, "Jouw beurt!"); col = 0xe2001a; }
        else if (show_pool) {
            if (bg.n_strangers[g] > 1) snprintf(b, sizeof b, "%s +%d wacht", bg.strangers[g][0].host, bg.n_strangers[g] - 1);
            else snprintf(b, sizeof b, "%s wacht", bg.strangers[g][0].host);
            col = 0x2563eb;
        } else if (bg_network_mode() && bg.waiting_game == g) {
            snprintf(b, sizeof b, "%s%swacht!", bg.waiting_host, bg.waiting_host[0] ? " " : "");
            col = 0x2563eb;
        } else if (busy) snprintf(b, sizeof b, "Bezig - zet %d", bg_total_moves(c));
        else if (finished) snprintf(b, sizeof b, "Partij afgelopen");
        set_text(M.line[g], b);
        lv_obj_set_style_text_color(M.line[g], C(col), 0);
        show(M.dot[g], my_turn || (bg_network_mode() && bg.waiting_game == g && !show_pool));
        lv_obj_set_style_bg_color(M.dot[g], C(my_turn ? 0xe2001a : 0x2563eb), 0);
        show(M.join[g], show_pool);
        btn_enable(M.join[g], !bg.joining_stranger);
        bg_score_text(c, b, sizeof b);
        set_text(M.score[g], b);
        lv_obj_invalidate(M.mini[g]);
    }
    int o = snprintf(b, sizeof b, "Tegenstander: %s", bg_mode_name(bg.mode));
    if (bg_network_mode())
        o += snprintf(b + o, sizeof b - o, "   -   kamer %s%s   -   naam %s", bg.room, bg_is_random_room() ? " (willekeurig)" : "", bg.player_name);
    if (server && bg.strangers_loaded) {
        if (bg.stranger_count == 0) snprintf(b + o, sizeof b - o, "   -   niemand wacht op de server");
        else if (bg.stranger_count == 1) snprintf(b + o, sizeof b - o, "   -   1 speler wacht op de server");
        else snprintf(b + o, sizeof b - o, "   -   %d spelers wachten op de server", bg.stranger_count);
    }
    set_text(M.info, b);
}

static void header(const char * title, const char * right, lv_event_cb_t right_cb) {
    int hh = PX(44, 38), y = PX(12, 8), bw0 = PX(54, 46), m = PX(12, 8);
    lv_obj_t * bx = button(s_page, LV_SYMBOL_CLOSE, bw0, hh, B_NORMAL, on_close, NULL);
    lv_obj_set_pos(bx, LV_HOR_RES - m - bw0, y);
    int tx = PX(16, 10);
    if (s_nhist) {
        lv_obj_t * bk = button(s_page, LV_SYMBOL_LEFT, bw0, hh, B_NORMAL, on_back, NULL);
        lv_obj_set_pos(bk, PX(16, 10), y);
        tx = PX(16, 10) + bw0 + PX(14, 10);
    }
    lv_obj_t * t = label(s_page, title, PX(24, 20), THEME_TEXT_HI);
    lv_obj_set_pos(t, tx, y + (hh - lv_font_get_line_height(F(PX(24, 20)))) / 2);
    if (right) {
        lv_obj_t * rb = button(s_page, right, PX(160, 130), hh, B_NORMAL, right_cb, NULL);
        lv_obj_set_pos(rb, LV_HOR_RES - m - bw0 - PX(10, 8) - PX(160, 130), y);
    }
}

static void build_menu(void) {
    memset(&M, 0, sizeof M);
    header("Bordspellen", "Instellingen", on_settings);
    int W = LV_HOR_RES;
    int cw = PX(430, 340), ch = PX(170, 135), sp = PX(20, 14);
    M.img = PX(135, 110);
    lv_obj_t * q = label(s_page, "Welk spel wil je spelen?", PX(24, 19), THEME_TEXT_HI);
    lv_obj_align(q, LV_ALIGN_TOP_MID, 0, PX(68, 56));
    int x0 = (W - 2 * cw - sp) / 2, y0 = PX(108, 86);
    static const int order[4] = { BG_DAMMEN, BG_SCHAAK, BG_VIER, BG_REVERSI };
    for (int i = 0; i < 4; i++) {
        int g = order[i];
        lv_obj_t * card = box(s_page, x0 + (i % 2) * (cw + sp), y0 + (i / 2) * (ch + sp), cw, ch, THEME_CARD_BG, PX(10, 8));
        lv_obj_set_style_bg_color(card, C(THEME_BTN_ACCENT), LV_STATE_PRESSED);
        lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(card, on_card, LV_EVENT_CLICKED, (void *)(intptr_t)g);
        M.card[g] = card;
        int m = PX(14, 10);
        M.mini[g] = box(card, m, (ch - M.img) / 2, M.img, M.img, 0xFFFFFFFFu, 0);
        lv_obj_clear_flag(M.mini[g], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(M.mini[g], mini_draw_cb, LV_EVENT_DRAW_MAIN_END, (void *)(intptr_t)g);
        int tx = m + M.img + PX(18, 14), tw = cw - tx - m;
        lv_obj_t * t = label(card, bg_game_title(g), PX(24, 19), THEME_TEXT_HI);
        lv_obj_set_pos(t, tx, PX(18, 12));
        int ly = PX(56, 42), dd = PX(10, 8);
        M.dot[g] = box(card, tx, ly + (lv_font_get_line_height(F(PX(16, 13))) - dd) / 2, dd, dd, 0xe2001a, LV_RADIUS_CIRCLE);
        M.line[g] = label(card, "", PX(16, 13), THEME_TEXT_DIM);
        lv_label_set_long_mode(M.line[g], LV_LABEL_LONG_DOT);
        lv_obj_set_pos(M.line[g], tx + dd + 6, ly);
        lv_obj_set_width(M.line[g], tw - dd - 6 - PX(116, 92));
        M.join[g] = button(card, "Meedoen", PX(110, 88), PX(34, 28), B_PRIMARY, on_join, (void *)(intptr_t)g);
        lv_obj_set_pos(M.join[g], cw - m - PX(110, 88), ly + PX(26, 20));
        M.score[g] = label(card, "", PX(15, 12), THEME_TEXT_DIM);
        lv_label_set_long_mode(M.score[g], LV_LABEL_LONG_DOT);
        lv_obj_set_width(M.score[g], tw);
        lv_obj_set_pos(M.score[g], tx, ch - PX(34, 26));
    }
    M.info = label(s_page, "", PX(16, 13), THEME_TEXT_DIM);
    lv_label_set_long_mode(M.info, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(M.info, PX(700, 540));
    lv_obj_set_style_text_align(M.info, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(M.info, LV_ALIGN_BOTTOM_MID, 0, -PX(20, 12));
    refresh_menu();
    if (bg.mode == BG_MODE_SERVER) bg_refresh_strangers();
    bg.next_strangers = 0;
}

/* ======================================================================== */
/* settings                                                                 */
/* ======================================================================== */

static struct {
    lv_obj_t * mode, * help, * name_row, * peer_row, * server_row, * room_row, * name_val, * peer_val, * server_val, * room_val;
    lv_obj_t * random, * status, * qr, * for_title, * turn_time, * reset;
    int mode_at_show;
} S;

static void kb_name(const char * t)   { bg_set_player_name(t); }
static void kb_peer(const char * t)   { bg_set_peer(t); }
static void kb_server(const char * t) { bg_set_server(t); }
static void kb_room(const char * t)   { bg_set_room(t); }

static void on_edit(lv_event_t * e) {
    int k = (int)(intptr_t)lv_event_get_user_data(e);
    switch (k) {
        case 0: open_keyboard("Naam die de tegenstander ziet", bg.player_name, 0, kb_name); break;
        case 1: open_keyboard("IP adres van de andere Toon (bijv. 192.168.1.20)", bg.peer, 1, kb_peer); break;
        case 2: open_keyboard("Adres van de server (leeg = standaard server)", bg_effective_server(), 0, kb_server); break;
        case 3: open_keyboard("Naam van de kamer", bg.room, 0, kb_room); break;
    }
}

static void on_mode(lv_event_t * e)   { (void)e; bg_cycle_mode(); }
static void on_random(lv_event_t * e) { (void)e; bg_find_random_room(bg.current); }
static void on_turn_time(lv_event_t * e) { (void)e; bg_cycle_turn_time(&bg.ctrl[bg.current]); }
static void on_reset(lv_event_t * e)  { (void)e; bg_reset_score(&bg.ctrl[bg.current]); }

static void on_qr(lv_event_t * e) {
    (void)e;
    char url[300];
    bg_play_on_mobile(bg.current, url, sizeof url);
    S.mode_at_show = BG_MODE_SERVER;           /* the QR code chose the server: no search on the way out */
    show_qr(url);
}

static lv_obj_t * edit_row(int y, const char * left, int k, lv_obj_t ** val) {
    int w = PX(600, 480), h = PX(44, 35), lw = PX(260, 210);
    lv_obj_t * row = box(s_page, PX(38, 30), y, w, h, THEME_ROW_BG, 6);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(row, C(THEME_BTN_ACCENT), LV_STATE_PRESSED);
    lv_obj_add_event_cb(row, on_edit, LV_EVENT_CLICKED, (void *)(intptr_t)k);
    lv_obj_t * l = label(row, left, PX(18, 15), THEME_TEXT_DIM);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 10, 0);
    *val = label(row, "", PX(18, 15), THEME_TEXT_HI);
    lv_label_set_long_mode(*val, LV_LABEL_LONG_DOT);
    lv_obj_set_width(*val, w - lw - 20 - PX(30, 24));
    lv_obj_align(*val, LV_ALIGN_LEFT_MID, lw, 0);
    lv_obj_t * pen = label(row, LV_SYMBOL_EDIT, PX(18, 15), THEME_TEXT_DIM);
    lv_obj_align(pen, LV_ALIGN_RIGHT_MID, -10, 0);
    return row;
}

static void refresh_settings(void) {
    char b[300];
    snprintf(b, sizeof b, "Tegenstander: %s", bg_mode_name(bg.mode));
    btn_text(S.mode, b);
    char ip[32];
    switch (bg.mode) {
        case BG_MODE_PEER:
            bg_local_address(ip, sizeof ip);
            snprintf(b, sizeof b, "Twee Toons in hetzelfde netwerk spelen tegen elkaar. Vul hieronder het IP adres van de andere Toon in, en op de andere Toon dit adres: %s",
                     ip[0] ? ip : "(onbekend)");
            break;
        case BG_MODE_SERVER:
            snprintf(b, sizeof b, "Speel via de server op internet tegen iedereen die dezelfde kamer kiest, ook vanuit de browser. Het standaard server adres staat al ingevuld; leegmaken zet het terug. Elke kamer heeft een spel van elke soort.");
            break;
        case BG_MODE_LOCAL:
            snprintf(b, sizeof b, "Twee spelers spelen om de beurt op dit Toon-scherm. Ideaal om gezellig samen aan tafel of op de bank te spelen!");
            break;
        default:
            snprintf(b, sizeof b, "Je speelt tegen Toon. Het niveau kies je op het spelscherm.");
    }
    set_text(S.help, b);
    lv_obj_update_layout(S.help);
    int y = lv_obj_get_y(S.help) + lv_obj_get_height(S.help) + PX(20, 12);
    int rh = PX(44, 35) + 6;
    lv_obj_set_y(S.name_row, y);
    set_text(S.name_val, bg.player_name);
    y += rh;
    show(S.peer_row, bg.mode == BG_MODE_PEER);
    show(S.server_row, bg.mode == BG_MODE_SERVER);
    show(S.room_row, bg.mode == BG_MODE_SERVER);
    show(S.random, bg.mode == BG_MODE_SERVER);
    if (bg.mode == BG_MODE_PEER) { lv_obj_set_y(S.peer_row, y); y += rh; set_text(S.peer_val, bg.peer); }
    if (bg.mode == BG_MODE_SERVER) {
        lv_obj_set_y(S.server_row, y); y += rh; set_text(S.server_val, bg_effective_server());
        lv_obj_set_y(S.room_row, y); y += rh; set_text(S.room_val, bg.room);
        lv_obj_set_y(S.random, y + PX(4, 2)); y += PX(4, 2) + PX(44, 36);
        btn_enable(S.random, !bg.matchmaking_busy);
    }
    show(S.status, bg_network_mode());
    if (bg_network_mode()) {
        set_text(S.status, bg.net_status[0] ? bg.net_status : (bg_net_configured() ? "Verbinding in orde" : ""));
        lv_obj_set_style_text_color(S.status, C(bg.net_status[0] ? sev_colour(bg.net_sev ? bg.net_sev : 3) : 0x3c8a3c), 0);
        lv_obj_set_y(S.status, y + PX(12, 8));
        y += PX(12, 8) + lv_font_get_line_height(F(PX(18, 15)));
    }
    lv_obj_set_y(S.qr, y + PX(16, 10));
    bg_ctrl_t * c = &bg.ctrl[bg.current];
    snprintf(b, sizeof b, "Voor %s", bg_game_title(bg.current));
    set_text(S.for_title, b);
    char tn[24];
    bg_turn_time_name(c->turn_seconds, tn, sizeof tn);
    snprintf(b, sizeof b, "Bedenktijd: %s", tn);
    btn_text(S.turn_time, b);
}

static void build_settings(void) {
    memset(&S, 0, sizeof S);
    S.mode_at_show = bg.mode;
    header("Instellingen Bordspellen", NULL, NULL);
    int x = PX(38, 30), y = PX(70, 56);
    lv_obj_t * t = label(s_page, "Tegen wie wil je spelen? (geldt voor alle spellen)", PX(22, 18), THEME_TEXT_HI);
    lv_obj_set_pos(t, x, y);
    y += lv_font_get_line_height(F(PX(22, 18))) + PX(8, 6);
    S.mode = button(s_page, "", PX(460, 370), PX(44, 36), B_NORMAL, on_mode, NULL);
    lv_obj_set_pos(S.mode, x, y);
    y += PX(44, 36) + PX(10, 8);
    S.help = label(s_page, "", PX(18, 15), THEME_TEXT_DIM);
    lv_label_set_long_mode(S.help, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(S.help, LV_HOR_RES - 2 * x);
    lv_obj_set_pos(S.help, x, y);
    S.name_row = edit_row(0, "Mijn naam:", 0, &S.name_val);
    S.peer_row = edit_row(0, "IP adres andere Toon:", 1, &S.peer_val);
    S.server_row = edit_row(0, "Server adres:", 2, &S.server_val);
    S.room_row = edit_row(0, "Kamer:", 3, &S.room_val);
    S.random = button(s_page, "Willekeurige tegenstander", PX(340, 270), PX(44, 36), B_NORMAL, on_random, NULL);
    lv_obj_set_x(S.random, x);
    S.status = label(s_page, "", PX(18, 15), 0x3c8a3c);
    lv_label_set_long_mode(S.status, LV_LABEL_LONG_DOT);
    lv_obj_set_width(S.status, PX(600, 480));
    lv_obj_set_x(S.status, x);
    S.qr = button(s_page, "Speel op smartphone (QR-code)", PX(340, 270), PX(44, 36), B_NORMAL, on_qr, NULL);
    lv_obj_set_x(S.qr, x);

    /* settings of the game you came from */
    int rx = LV_HOR_RES - PX(40, 24) - PX(270, 205);
    S.for_title = label(s_page, "", PX(20, 16), THEME_TEXT_HI);
    S.turn_time = button(s_page, "", PX(270, 205), PX(44, 36), B_NORMAL, on_turn_time, NULL);
    S.reset = button(s_page, "Score wissen", PX(270, 205), PX(44, 36), B_NORMAL, on_reset, NULL);
    lv_obj_update_layout(s_page);
    refresh_settings();
    lv_obj_update_layout(S.help);
    int ry = lv_obj_get_y(S.help) + lv_obj_get_height(S.help) + PX(20, 12);
    lv_obj_set_pos(S.for_title, rx, ry);
    lv_obj_set_pos(S.turn_time, rx, ry + lv_font_get_line_height(F(PX(20, 16))) + PX(10, 8));
    lv_obj_set_pos(S.reset, rx, ry + lv_font_get_line_height(F(PX(20, 16))) + PX(10, 8) + PX(44, 36) + PX(8, 6));
}

/* leaving the settings after switching to the server starts a search, as
 * "Willekeurige tegenstander" would (not for a room picked by hand) */
static void leaving_settings(void) {
    if (bg.mode == BG_MODE_SERVER && S.mode_at_show != BG_MODE_SERVER && !bg.matchmaking_busy &&
        (!strcmp(bg.room, "toon") || bg_is_random_room()))
        bg_find_random_room(bg.current);
}

/* ======================================================================== */
/* navigation                                                               */
/* ======================================================================== */

static void refresh_page(void) {
    if (!s_page) return;
    if (s_kind == P_GAME) refresh_game();
    else if (s_kind == P_MENU) refresh_menu();
    else refresh_settings();
}

static void build(int kind, int game) {
    if (s_kind == P_SETTINGS && s_page && kind != P_SETTINGS) leaving_settings();
    close_popup();
    if (s_page) lv_obj_del(s_page);
    s_board = NULL;
    s_pressed_col = -1;
    s_kind = kind;
    s_page = box(s_scr, 0, 0, LV_HOR_RES, LV_VER_RES, 0xFFFFFFFFu, 0);
    s_shown_at = lv_tick_get();
    bg.screen_visible = kind == P_SETTINGS ? 1 : 2;
    if (kind == P_GAME) build_game(game);
    else if (kind == P_MENU) build_menu();
    else build_settings();
    bg.dirty = 0;
}

static void go(int kind, int game) {
    if (game < 0) game = bg.current;
    if (s_nhist < 8) s_hist[s_nhist++] = s_kind == P_GAME ? G.game : -1 - s_kind;
    build(kind, game);
}

static void go_back(void) {
    if (!s_nhist) { ui_pop(); return; }
    int h = s_hist[--s_nhist];
    if (h >= 0) build(P_GAME, bg.current);           /* back to the game: the current one */
    else build(-1 - h, bg.current);
}

/* a game was picked (menu, matchmaking, joining): its page, with the menu
 * dropped from the history */
static void open_game_page(int game) {
    while (s_nhist && s_hist[s_nhist - 1] < 0 && -1 - s_hist[s_nhist - 1] == P_MENU) s_nhist--;
    if (s_nhist && s_hist[s_nhist - 1] >= 0) s_nhist--;
    build(P_GAME, game);
}

static void on_timer(lv_timer_t * t) {
    (void)t;
    if (!s_scr) return;
    bg_app_tick();

    if (bg.ev.open_game >= 0) {
        int g = bg.ev.open_game;
        bg.ev.open_game = -1;
        if (s_popup_kind != POP_KB) open_game_page(g);
    }
    if (s_kind == P_GAME && s_popup_kind == POP_NONE) {
        if (bg.ev.choice && G.game == bg.current) { show_choice(); bg.ev.choice = 0; }
        else if (bg.ev.rematch && bg.ev.rematch_game == G.game) { show_rematch(); bg.ev.rematch = 0; }
    }
    if (bg.ev.rematch && (s_kind != P_GAME || bg.ev.rematch_game != G.game)) bg.ev.rematch = 0;

    if (s_kind == P_MENU && bg.mode == BG_MODE_SERVER) {
        uint32_t now = lv_tick_get();
        if (!bg.next_strangers || (int32_t)(now - (uint32_t)bg.next_strangers) >= 0) {
            bg.next_strangers = now + 5000;
            bg_refresh_strangers();
        }
    }

    if (bg.dirty) {
        bg.dirty = 0;
        refresh_page();
    }

    /* the pulse of the opponent's move and the running move animation */
    if (s_kind == P_GAME && G.frame) {
        bg_ctrl_t * c = cur();
        int anim = A.kind != A_NONE && A.game == G.game;
        if (anim && anim_t() >= 1) { A.kind = A_NONE; lv_obj_invalidate(G.frame); }
        else if (anim) lv_obj_invalidate(G.frame);
        else if (c->pending_from >= 0 || c->pending_to >= 0 || c->pending_cell >= 0) lv_obj_invalidate(G.frame);
    }
}

static void on_deleted(lv_event_t * e) {
    (void)e;
    if (s_timer) { lv_timer_del(s_timer); s_timer = NULL; }
    if (s_kind == P_SETTINGS) leaving_settings();
    s_scr = s_page = s_popup = s_board = NULL;
    s_popup_kind = POP_NONE;
    memset(&G, 0, sizeof G);
    s_nhist = 0;
    bg_app_suspend();
}

__attribute__((visibility("default")))
lv_obj_t * screen_create(void) {
    T1 = LV_VER_RES < 600;
    bg_app_resume(2);
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, C(THEME_BG), 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_scr, on_deleted, LV_EVENT_DELETE, NULL);
    s_nhist = 0;
    s_kind = P_GAME;
    s_page = NULL;
    bg.ev.open_game = -1;
    const char * start = getenv("BG_SIM_PAGE");          /* simulator: menu / settings */
    if (start && !strcmp(start, "menu")) build(P_MENU, bg.current);
    else if (start && !strcmp(start, "settings")) build(P_SETTINGS, bg.current);
    else build(P_GAME, bg.current);
    s_timer = lv_timer_create(on_timer, 100, NULL);
    return s_scr;
}
