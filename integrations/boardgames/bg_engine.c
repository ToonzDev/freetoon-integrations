/*
 * bg_engine.c - rules and computer players of dammen, schaken, vier op een
 * rij and reversi. A one-to-one port of the JavaScript engines of the
 * Bordspellen QML app; see bg_engine.h for why the rules must not drift.
 */
#include "bg_engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ======================================================================== */
/* shared helpers                                                           */
/* ======================================================================== */

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* xorshift32, one per search: rand() is not reentrant */
static uint32_t rng_next(uint32_t * s) {
    uint32_t x = *s ? *s : 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

/* a random integer 0 .. n-1 */
static int rng_below(uint32_t * s, int n) {
    return n > 0 ? (int)(rng_next(s) % (uint32_t)n) : 0;
}

/* Math.random() < p */
static int rng_chance(uint32_t * s, double p) {
    return (double)(rng_next(s) & 0xFFFFFF) / (double)0x1000000 < p;
}

static const char * GAME_KEYS[BG_NGAMES]   = { "dammen", "schaak", "vieropeenrij", "reversi" };
static const char * GAME_TITLES[BG_NGAMES] = { "Dammen", "Schaken", "Vier op een rij", "Reversi" };

const char * bg_game_key(int g)   { return (g >= 0 && g < BG_NGAMES) ? GAME_KEYS[g] : ""; }
const char * bg_game_title(int g) { return (g >= 0 && g < BG_NGAMES) ? GAME_TITLES[g] : ""; }

int bg_game_from_key(const char * key) {
    for (int g = 0; key && g < BG_NGAMES; g++)
        if (strcmp(key, GAME_KEYS[g]) == 0) return g;
    return -1;
}

int bg_max_moves(int g) {
    switch (g) {
        case BG_DAMMEN:  return 400;
        case BG_SCHAAK:  return 600;
        case BG_VIER:    return 42;
        default:         return 120;
    }
}

int bg_max_move(int g) {
    switch (g) {
        case BG_DAMMEN:  return (1 << 14) - 1;
        case BG_SCHAAK:  return (1 << 15) - 1;
        case BG_VIER:    return 6;
        default:         return 64;
    }
}

const char * bg_level_name(int g, int level) {
    if (g == BG_DAMMEN)
        return level == BG_LEVEL_EASY ? "makkelijk" : (level == BG_LEVEL_HARD ? "moeilijk" : "normaal");
    return level == BG_LEVEL_EASY ? "Makkelijk" : (level == BG_LEVEL_HARD ? "Moeilijk" : "Normaal");
}

int bg_move_from(int g, int m) { return g == BG_DAMMEN ? (m & 127) : (m & 63); }
int bg_move_to(int g, int m)   { return g == BG_DAMMEN ? ((m >> 7) & 127) : ((m >> 6) & 63); }

/* ======================================================================== */
/* schaken (schaak.js)                                                      */
/* ======================================================================== */

#define C_WHITE   1
#define C_BLACK  (-1)
#define C_EMPTY   0

#define CH_MAX_PLY  48
#define CH_MATE     100000
#define CH_INF      1000000
#define CH_HIST     (BG_MAX_MOVES + CH_MAX_PLY + 8)
#define CH_GEN      (CH_MAX_PLY * 256 + 256)

#define F_CAPTURE 1
#define F_DOUBLE  2
#define F_EP      4
#define F_CASTLE  8
#define F_PROMO   16

/* results */
#define CH_RUNNING    0
#define CH_CHECKMATE  1
#define CH_STALEMATE  2
#define CH_DRAW_REP   3
#define CH_DRAW_FIFTY 4
#define CH_DRAW_MAT   5

typedef struct {
    int      board[64];
    int      side, castle, ep, fifty;
    uint32_t hash;
    int      king_sq[2];
    int      hply;
    int      undo_move[CH_HIST], undo_capture[CH_HIST], undo_castle[CH_HIST];
    int      undo_ep[CH_HIST], undo_fifty[CH_HIST];
    uint32_t undo_hash[CH_HIST];
    int      gen_moves[CH_GEN];
    int      gen_scores[CH_GEN];
    int      first_move[CH_MAX_PLY + 2];
    int      history[4096];
    long     nodes;
    int      stopped;
    int64_t  deadline;
    uint32_t rng;
} chess_t;

static int MAILBOX[120];
static int MAILBOX64[64];
static int CASTLE_MASK[64];
static uint32_t ZOB_PIECE[13][64];
static uint32_t ZOB_CASTLE[16];
static uint32_t ZOB_EP[64];
static uint32_t ZOB_SIDE;
static int s_chess_tables;

static const int OFF_N[8] = { -21, -19, -12, -8, 8, 12, 19, 21 };
static const int OFF_B[4] = { -11, -9, 9, 11 };
static const int OFF_R[4] = { -10, -1, 1, 10 };
static const int OFF_Q[8] = { -11, -10, -9, -1, 1, 9, 10, 11 };
static const int * const OFFSETS[7] = { NULL, NULL, OFF_N, OFF_B, OFF_R, OFF_Q, OFF_Q };
static const int N_OFFSETS[7] = { 0, 0, 8, 4, 4, 8, 8 };
static const int SLIDES[7] = { 0, 0, 0, 1, 1, 1, 0 };
static const int PIECE_VALUE[7] = { 0, 100, 320, 330, 500, 900, 20000 };

static void chess_tables(void) {
    /* idempotent and deterministic: harmless if two threads race into it */
    if (s_chess_tables) return;
    for (int i = 0; i < 120; i++) MAILBOX[i] = -1;
    for (int s = 0; s < 64; s++) {
        int i120 = 21 + (s >> 3) * 10 + (s & 7);
        MAILBOX[i120] = s;
        MAILBOX64[s] = i120;
    }
    for (int s = 0; s < 64; s++) CASTLE_MASK[s] = 15;
    CASTLE_MASK[0] = 13; CASTLE_MASK[7] = 14; CASTLE_MASK[4] = 12;
    CASTLE_MASK[56] = 7; CASTLE_MASK[63] = 11; CASTLE_MASK[60] = 3;
    uint32_t seed = 0x2545F491u;
#define ZRND() (seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5, seed)
    for (int p = 0; p < 13; p++)
        for (int s = 0; s < 64; s++) ZOB_PIECE[p][s] = ZRND();
    for (int c = 0; c < 16; c++) ZOB_CASTLE[c] = ZRND();
    for (int e = 0; e < 64; e++) ZOB_EP[e] = ZRND();
    ZOB_SIDE = ZRND();
#undef ZRND
    s_chess_tables = 1;
}

static uint32_t ch_compute_hash(const chess_t * c) {
    uint32_t h = 0;
    for (int s = 0; s < 64; s++)
        if (c->board[s] != C_EMPTY) h ^= ZOB_PIECE[c->board[s] + 6][s];
    h ^= ZOB_CASTLE[c->castle];
    if (c->ep >= 0) h ^= ZOB_EP[c->ep];
    if (c->side == C_BLACK) h ^= ZOB_SIDE;
    return h;
}

static int ch_square_from_name(const char * n) {
    return (n[1] - '1') * 8 + (n[0] - 'a');
}

static void ch_set_fen(chess_t * c, const char * fen) {
    chess_tables();
    for (int s = 0; s < 64; s++) c->board[s] = C_EMPTY;
    int rank = 7, file = 0;
    const char * p = fen;
    for (; *p && *p != ' '; p++) {
        char ch = *p;
        if (ch == '/') { rank--; file = 0; }
        else if (ch >= '1' && ch <= '8') file += ch - '0';
        else {
            int type = 0;
            switch (ch | 0x20) {
                case 'p': type = BG_PAWN; break;
                case 'n': type = BG_KNIGHT; break;
                case 'b': type = BG_BISHOP; break;
                case 'r': type = BG_ROOK; break;
                case 'q': type = BG_QUEEN; break;
                case 'k': type = BG_KING; break;
            }
            int colour = (ch >= 'a' && ch <= 'z') ? C_BLACK : C_WHITE;
            int sq = rank * 8 + file;
            if (sq >= 0 && sq < 64 && type) {
                c->board[sq] = type * colour;
                if (type == BG_KING) c->king_sq[colour == C_WHITE ? 0 : 1] = sq;
            }
            file++;
        }
    }
    while (*p == ' ') p++;
    c->side = (*p == 'b') ? C_BLACK : C_WHITE;
    while (*p && *p != ' ') p++;
    while (*p == ' ') p++;
    c->castle = 0;
    for (; *p && *p != ' '; p++) {
        if (*p == 'K') c->castle |= 1;
        if (*p == 'Q') c->castle |= 2;
        if (*p == 'k') c->castle |= 4;
        if (*p == 'q') c->castle |= 8;
    }
    while (*p == ' ') p++;
    c->ep = -1;
    if (*p && *p != '-' && p[1]) c->ep = ch_square_from_name(p);
    while (*p && *p != ' ') p++;
    while (*p == ' ') p++;
    c->fifty = *p ? atoi(p) : 0;
    c->hply = 0;
    c->first_move[0] = 0;
    c->hash = ch_compute_hash(c);
}

static const char * INITIAL_FEN = "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1";

static void ch_new_game(chess_t * c) { ch_set_fen(c, INITIAL_FEN); }

static int ch_piece_at120(const chess_t * c, int i120) {
    int s = (i120 >= 0 && i120 < 120) ? MAILBOX[i120] : -1;
    return (s < 0) ? -99 : c->board[s];
}

static int ch_attacked(const chess_t * c, int sq, int by) {
    int i120 = MAILBOX64[sq];
    int pawn = BG_PAWN * by;
    if (by == C_WHITE) {
        if (ch_piece_at120(c, i120 - 11) == pawn || ch_piece_at120(c, i120 - 9) == pawn) return 1;
    } else {
        if (ch_piece_at120(c, i120 + 9) == pawn || ch_piece_at120(c, i120 + 11) == pawn) return 1;
    }
    int knight = BG_KNIGHT * by;
    for (int i = 0; i < 8; i++)
        if (ch_piece_at120(c, i120 + OFF_N[i]) == knight) return 1;
    int king = BG_KING * by;
    for (int i = 0; i < 8; i++)
        if (ch_piece_at120(c, i120 + OFF_Q[i]) == king) return 1;
    int queen = BG_QUEEN * by, bishop = BG_BISHOP * by, rook = BG_ROOK * by;
    for (int i = 0; i < 4; i++) {
        int t = i120 + OFF_B[i];
        int p = ch_piece_at120(c, t);
        while (p == C_EMPTY) { t += OFF_B[i]; p = ch_piece_at120(c, t); }
        if (p == bishop || p == queen) return 1;
    }
    for (int i = 0; i < 4; i++) {
        int t = i120 + OFF_R[i];
        int p = ch_piece_at120(c, t);
        while (p == C_EMPTY) { t += OFF_R[i]; p = ch_piece_at120(c, t); }
        if (p == rook || p == queen) return 1;
    }
    return 0;
}

static int ch_in_check(const chess_t * c) {
    return ch_attacked(c, c->king_sq[c->side == C_WHITE ? 0 : 1], -c->side);
}

static void ch_add_move(chess_t * c, int idx, int from, int to, int promo, int flags) {
    if (idx >= CH_GEN) return;
    c->gen_moves[idx] = from | (to << 6) | (promo << 12) | (flags << 15);
    int score;
    if (flags & F_CAPTURE) {
        int victim = (flags & F_EP) ? BG_PAWN : abs(c->board[to]);
        int attacker = abs(c->board[from]);
        score = 1000000 + victim * 10 - attacker;
    } else if (promo) {
        score = 900000 + promo;
    } else {
        score = c->history[from * 64 + to];
    }
    if (promo) score += promo * 100;
    c->gen_scores[idx] = score;
}

static void ch_gen(chess_t * c, int ply, int captures_only) {
    int idx = c->first_move[ply];
    int us = c->side;
    int promo_rank = (us == C_WHITE) ? 6 : 1;
    int start_rank = (us == C_WHITE) ? 1 : 6;

    for (int sq = 0; sq < 64; sq++) {
        int p = c->board[sq];
        if (p == C_EMPTY || (p > 0) != (us > 0)) continue;
        int type = p * us;
        int i120 = MAILBOX64[sq];

        if (type == BG_PAWN) {
            int rank = sq >> 3;
            int fwd = sq + 8 * us;
            if (fwd >= 0 && fwd < 64 && c->board[fwd] == C_EMPTY) {
                if (rank == promo_rank) {
                    ch_add_move(c, idx++, sq, fwd, BG_QUEEN, F_PROMO);
                    if (!captures_only) {
                        ch_add_move(c, idx++, sq, fwd, BG_ROOK, F_PROMO);
                        ch_add_move(c, idx++, sq, fwd, BG_BISHOP, F_PROMO);
                        ch_add_move(c, idx++, sq, fwd, BG_KNIGHT, F_PROMO);
                    }
                } else if (!captures_only) {
                    ch_add_move(c, idx++, sq, fwd, 0, 0);
                    if (rank == start_rank && c->board[fwd + 8 * us] == C_EMPTY)
                        ch_add_move(c, idx++, sq, fwd + 8 * us, 0, F_DOUBLE);
                }
            }
            for (int d = -1; d <= 1; d += 2) {
                int t = MAILBOX[i120 + 10 * us + d];
                if (t < 0) continue;
                int q = c->board[t];
                if (q != C_EMPTY && (q > 0) != (us > 0)) {
                    if (rank == promo_rank) {
                        ch_add_move(c, idx++, sq, t, BG_QUEEN, F_CAPTURE | F_PROMO);
                        if (!captures_only) {
                            ch_add_move(c, idx++, sq, t, BG_ROOK, F_CAPTURE | F_PROMO);
                            ch_add_move(c, idx++, sq, t, BG_BISHOP, F_CAPTURE | F_PROMO);
                            ch_add_move(c, idx++, sq, t, BG_KNIGHT, F_CAPTURE | F_PROMO);
                        }
                    } else {
                        ch_add_move(c, idx++, sq, t, 0, F_CAPTURE);
                    }
                } else if (t == c->ep) {
                    ch_add_move(c, idx++, sq, t, 0, F_CAPTURE | F_EP);
                }
            }
            continue;
        }

        const int * offs = OFFSETS[type];
        int slide = SLIDES[type];
        for (int o = 0; o < N_OFFSETS[type]; o++) {
            int t120 = i120;
            for (;;) {
                t120 += offs[o];
                int to = (t120 >= 0 && t120 < 120) ? MAILBOX[t120] : -1;
                if (to < 0) break;
                int target = c->board[to];
                if (target == C_EMPTY) {
                    if (!captures_only) ch_add_move(c, idx++, sq, to, 0, 0);
                    if (!slide) break;
                    continue;
                }
                if ((target > 0) != (us > 0)) ch_add_move(c, idx++, sq, to, 0, F_CAPTURE);
                break;
            }
        }
    }

    if (!captures_only) {
        int * b = c->board;
        if (us == C_WHITE) {
            if ((c->castle & 1) && b[5] == C_EMPTY && b[6] == C_EMPTY && b[7] == BG_ROOK && b[4] == BG_KING &&
                !ch_attacked(c, 4, C_BLACK) && !ch_attacked(c, 5, C_BLACK))
                ch_add_move(c, idx++, 4, 6, 0, F_CASTLE);
            if ((c->castle & 2) && b[3] == C_EMPTY && b[2] == C_EMPTY && b[1] == C_EMPTY && b[0] == BG_ROOK && b[4] == BG_KING &&
                !ch_attacked(c, 4, C_BLACK) && !ch_attacked(c, 3, C_BLACK))
                ch_add_move(c, idx++, 4, 2, 0, F_CASTLE);
        } else {
            if ((c->castle & 4) && b[61] == C_EMPTY && b[62] == C_EMPTY && b[63] == -BG_ROOK && b[60] == -BG_KING &&
                !ch_attacked(c, 60, C_WHITE) && !ch_attacked(c, 61, C_WHITE))
                ch_add_move(c, idx++, 60, 62, 0, F_CASTLE);
            if ((c->castle & 8) && b[59] == C_EMPTY && b[58] == C_EMPTY && b[57] == C_EMPTY && b[56] == -BG_ROOK && b[60] == -BG_KING &&
                !ch_attacked(c, 60, C_WHITE) && !ch_attacked(c, 59, C_WHITE))
                ch_add_move(c, idx++, 60, 58, 0, F_CASTLE);
        }
    }
    if (idx > CH_GEN) idx = CH_GEN;
    c->first_move[ply + 1] = idx;
}

static void ch_pick_move(chess_t * c, int i, int end) {
    int best = i;
    for (int j = i + 1; j < end; j++)
        if (c->gen_scores[j] > c->gen_scores[best]) best = j;
    if (best != i) {
        int m = c->gen_moves[i]; c->gen_moves[i] = c->gen_moves[best]; c->gen_moves[best] = m;
        int s = c->gen_scores[i]; c->gen_scores[i] = c->gen_scores[best]; c->gen_scores[best] = s;
    }
}

static void ch_take_back(chess_t * c);

static int ch_make_move(chess_t * c, int m) {
    if (c->hply >= CH_HIST - 1) return 0;
    int from = m & 63, to = (m >> 6) & 63, promo = (m >> 12) & 7, flags = m >> 15;
    int piece = c->board[from];
    int captured = c->board[to];
    int us = c->side;
    int h = c->hply;

    c->undo_move[h] = m;
    c->undo_capture[h] = captured;
    c->undo_castle[h] = c->castle;
    c->undo_ep[h] = c->ep;
    c->undo_fifty[h] = c->fifty;
    c->undo_hash[h] = c->hash;
    c->hply++;

    if (flags & F_CASTLE) {
        int rf, rt;
        if (to == 6)       { rf = 7;  rt = 5; }
        else if (to == 2)  { rf = 0;  rt = 3; }
        else if (to == 62) { rf = 63; rt = 61; }
        else               { rf = 56; rt = 59; }
        int rook = c->board[rf];
        c->board[rf] = C_EMPTY;
        c->board[rt] = rook;
        c->hash ^= ZOB_PIECE[rook + 6][rf] ^ ZOB_PIECE[rook + 6][rt];
    }
    if (flags & F_EP) {
        int cap = to - 8 * us;
        c->hash ^= ZOB_PIECE[c->board[cap] + 6][cap];
        c->board[cap] = C_EMPTY;
    }

    c->hash ^= ZOB_CASTLE[c->castle];
    c->castle &= CASTLE_MASK[from] & CASTLE_MASK[to];
    c->hash ^= ZOB_CASTLE[c->castle];

    if (c->ep >= 0) c->hash ^= ZOB_EP[c->ep];
    c->ep = (flags & F_DOUBLE) ? from + 8 * us : -1;
    if (c->ep >= 0) c->hash ^= ZOB_EP[c->ep];

    if (captured != C_EMPTY || (flags & (F_CAPTURE | F_EP)) || piece == BG_PAWN * us) c->fifty = 0;
    else c->fifty++;

    if (captured != C_EMPTY) c->hash ^= ZOB_PIECE[captured + 6][to];
    c->hash ^= ZOB_PIECE[piece + 6][from];
    c->board[from] = C_EMPTY;
    int placed = promo ? promo * us : piece;
    c->board[to] = placed;
    c->hash ^= ZOB_PIECE[placed + 6][to];

    if (piece == BG_KING * us) c->king_sq[us == C_WHITE ? 0 : 1] = to;

    c->side = -us;
    c->hash ^= ZOB_SIDE;

    if (ch_attacked(c, c->king_sq[us == C_WHITE ? 0 : 1], c->side)) {
        ch_take_back(c);
        return 0;
    }
    return 1;
}

static void ch_take_back(chess_t * c) {
    c->hply--;
    c->side = -c->side;
    int us = c->side;
    int h = c->hply;
    int m = c->undo_move[h];
    int from = m & 63, to = (m >> 6) & 63, promo = (m >> 12) & 7, flags = m >> 15;

    int piece = promo ? BG_PAWN * us : c->board[to];
    c->board[from] = piece;
    c->board[to] = c->undo_capture[h];
    if (piece == BG_KING * us) c->king_sq[us == C_WHITE ? 0 : 1] = from;

    if (flags & F_CASTLE) {
        if (to == 6)       { c->board[7] = c->board[5];   c->board[5] = C_EMPTY; }
        else if (to == 2)  { c->board[0] = c->board[3];   c->board[3] = C_EMPTY; }
        else if (to == 62) { c->board[63] = c->board[61]; c->board[61] = C_EMPTY; }
        else               { c->board[56] = c->board[59]; c->board[59] = C_EMPTY; }
    }
    if (flags & F_EP) c->board[to - 8 * us] = -BG_PAWN * us;

    c->castle = c->undo_castle[h];
    c->ep = c->undo_ep[h];
    c->fifty = c->undo_fifty[h];
    c->hash = c->undo_hash[h];
}

static int ch_repetitions(const chess_t * c) {
    int r = 0;
    int stop = c->hply - c->fifty;
    if (stop < 0) stop = 0;
    for (int i = c->hply - 2; i >= stop; i -= 2)
        if (c->undo_hash[i] == c->hash) r++;
    return r;
}

/* all legal moves; out must hold 256 */
static int ch_legal_moves(chess_t * c, int * out) {
    c->first_move[0] = 0;
    ch_gen(c, 0, 0);
    int n = 0;
    for (int i = c->first_move[0]; i < c->first_move[1]; i++) {
        if (ch_make_move(c, c->gen_moves[i])) {
            ch_take_back(c);
            if (n < 256) out[n++] = c->gen_moves[i];
        }
    }
    return n;
}

static int ch_find_move(chess_t * c, int from, int to, int promo) {
    int moves[256];
    int n = ch_legal_moves(c, moves);
    for (int i = 0; i < n; i++) {
        int m = moves[i];
        if ((m & 63) != from || ((m >> 6) & 63) != to) continue;
        if ((m >> 15) & F_PROMO) {
            if (((m >> 12) & 7) == promo) return m;
        } else {
            return m;
        }
    }
    return -1;
}

static int ch_replay(chess_t * c, const int * moves, int n) {
    ch_new_game(c);
    for (int i = 0; i < n; i++) {
        int m = moves[i];
        int legal = ch_find_move(c, m & 63, (m >> 6) & 63, (m >> 12) & 7);
        if (legal < 0 || !ch_make_move(c, legal)) return 0;
    }
    return 1;
}

static int ch_insufficient(const chess_t * c) {
    int minors[2] = { 0, 0 };
    for (int s = 0; s < 64; s++) {
        int p = c->board[s];
        if (p == C_EMPTY) continue;
        int type = abs(p);
        if (type == BG_PAWN || type == BG_ROOK || type == BG_QUEEN) return 0;
        if (type == BG_KNIGHT || type == BG_BISHOP) minors[p > 0 ? 0 : 1]++;
    }
    return minors[0] <= 1 && minors[1] <= 1;
}

static int ch_game_result(chess_t * c) {
    int moves[256];
    if (ch_legal_moves(c, moves) == 0) return ch_in_check(c) ? CH_CHECKMATE : CH_STALEMATE;
    if (ch_repetitions(c) >= 2) return CH_DRAW_REP;
    if (c->fifty >= 100) return CH_DRAW_FIFTY;
    if (ch_insufficient(c)) return CH_DRAW_MAT;
    return CH_RUNNING;
}

static const char PIECE_LETTER_NL[7] = { 0, 0, 'P', 'L', 'T', 'D', 'K' };

/* "e2-e4", "Pg1-f3", "Lc4xf7", "O-O", "e7-e8D"; before the move is made */
static void ch_move_to_string(const chess_t * c, int m, char * out, size_t n) {
    int from = m & 63, to = (m >> 6) & 63, promo = (m >> 12) & 7, flags = m >> 15;
    if (flags & F_CASTLE) {
        snprintf(out, n, "%s", (to == 6 || to == 62) ? "O-O" : "O-O-O");
        return;
    }
    int type = abs(c->board[from]);
    char pl[2] = { PIECE_LETTER_NL[type], 0 };
    char pp[2] = { promo ? PIECE_LETTER_NL[promo] : 0, 0 };
    snprintf(out, n, "%s%c%c%c%c%c%s", pl,
             'a' + (from & 7), '1' + (from >> 3), (flags & F_CAPTURE) ? 'x' : '-',
             'a' + (to & 7), '1' + (to >> 3), pp);
}

static const int PST_PAWN[64] = {
      0,  0,  0,  0,  0,  0,  0,  0,
     50, 50, 50, 50, 50, 50, 50, 50,
     10, 10, 20, 30, 30, 20, 10, 10,
      5,  5, 10, 25, 25, 10,  5,  5,
      0,  0,  0, 20, 20,  0,  0,  0,
      5, -5,-10,  0,  0,-10, -5,  5,
      5, 10, 10,-20,-20, 10, 10,  5,
      0,  0,  0,  0,  0,  0,  0,  0 };
static const int PST_KNIGHT[64] = {
    -50,-40,-30,-30,-30,-30,-40,-50,
    -40,-20,  0,  0,  0,  0,-20,-40,
    -30,  0, 10, 15, 15, 10,  0,-30,
    -30,  5, 15, 20, 20, 15,  5,-30,
    -30,  0, 15, 20, 20, 15,  0,-30,
    -30,  5, 10, 15, 15, 10,  5,-30,
    -40,-20,  0,  5,  5,  0,-20,-40,
    -50,-40,-30,-30,-30,-30,-40,-50 };
static const int PST_BISHOP[64] = {
    -20,-10,-10,-10,-10,-10,-10,-20,
    -10,  0,  0,  0,  0,  0,  0,-10,
    -10,  0,  5, 10, 10,  5,  0,-10,
    -10,  5,  5, 10, 10,  5,  5,-10,
    -10,  0, 10, 10, 10, 10,  0,-10,
    -10, 10, 10, 10, 10, 10, 10,-10,
    -10,  5,  0,  0,  0,  0,  5,-10,
    -20,-10,-10,-10,-10,-10,-10,-20 };
static const int PST_ROOK[64] = {
      0,  0,  0,  0,  0,  0,  0,  0,
      5, 10, 10, 10, 10, 10, 10,  5,
     -5,  0,  0,  0,  0,  0,  0, -5,
     -5,  0,  0,  0,  0,  0,  0, -5,
     -5,  0,  0,  0,  0,  0,  0, -5,
     -5,  0,  0,  0,  0,  0,  0, -5,
     -5,  0,  0,  0,  0,  0,  0, -5,
      0,  0,  0,  5,  5,  0,  0,  0 };
static const int PST_QUEEN[64] = {
    -20,-10,-10, -5, -5,-10,-10,-20,
    -10,  0,  0,  0,  0,  0,  0,-10,
    -10,  0,  5,  5,  5,  5,  0,-10,
     -5,  0,  5,  5,  5,  5,  0, -5,
      0,  0,  5,  5,  5,  5,  0, -5,
    -10,  5,  5,  5,  5,  5,  0,-10,
    -10,  0,  5,  0,  0,  0,  0,-10,
    -20,-10,-10, -5, -5,-10,-10,-20 };
static const int PST_KING_MIDDLE[64] = {
    -30,-40,-40,-50,-50,-40,-40,-30,
    -30,-40,-40,-50,-50,-40,-40,-30,
    -30,-40,-40,-50,-50,-40,-40,-30,
    -30,-40,-40,-50,-50,-40,-40,-30,
    -20,-30,-30,-40,-40,-30,-30,-20,
    -10,-20,-20,-20,-20,-20,-20,-10,
     20, 20,  0,  0,  0,  0, 20, 20,
     20, 30, 10,  0,  0, 10, 30, 20 };
static const int PST_KING_END[64] = {
    -50,-40,-30,-20,-20,-30,-40,-50,
    -30,-20,-10,  0,  0,-10,-20,-30,
    -30,-10, 20, 30, 30, 20,-10,-30,
    -30,-10, 30, 40, 40, 30,-10,-30,
    -30,-10, 30, 40, 40, 30,-10,-30,
    -30,-10, 20, 30, 30, 20,-10,-30,
    -30,-30,  0,  0,  0,  0,-30,-30,
    -50,-30,-30,-30,-30,-30,-30,-50 };
static const int * const PST[7] = { NULL, PST_PAWN, PST_KNIGHT, PST_BISHOP, PST_ROOK, PST_QUEEN, NULL };

static int ch_evaluate(const chess_t * c) {
    int score = 0, non_pawn = 0;
    for (int s = 0; s < 64; s++) {
        int p = c->board[s];
        if (p == C_EMPTY) continue;
        if (p > 0) {
            if (p != BG_KING) {
                score += PIECE_VALUE[p] + PST[p][s ^ 56];
                if (p != BG_PAWN) non_pawn += PIECE_VALUE[p];
            }
        } else {
            int type = -p;
            if (type != BG_KING) {
                score -= PIECE_VALUE[type] + PST[type][s];
                if (type != BG_PAWN) non_pawn += PIECE_VALUE[type];
            }
        }
    }
    const int * kt = (non_pawn <= 2600) ? PST_KING_END : PST_KING_MIDDLE;
    score += kt[c->king_sq[0] ^ 56];
    score -= kt[c->king_sq[1]];
    return (c->side == C_WHITE) ? score : -score;
}

static void ch_check_time(chess_t * c) {
    c->nodes++;
    if ((c->nodes & 1023) == 0 && now_ms() >= c->deadline) c->stopped = 1;
}

static int ch_quiesce(chess_t * c, int alpha, int beta, int ply) {
    ch_check_time(c);
    if (c->stopped) return 0;
    int stand = ch_evaluate(c);
    if (stand >= beta) return beta;
    if (stand > alpha) alpha = stand;
    if (ply >= CH_MAX_PLY - 1) return alpha;

    ch_gen(c, ply, 1);
    int end = c->first_move[ply + 1];
    for (int i = c->first_move[ply]; i < end; i++) {
        ch_pick_move(c, i, end);
        if (!ch_make_move(c, c->gen_moves[i])) continue;
        int score = -ch_quiesce(c, -beta, -alpha, ply + 1);
        ch_take_back(c);
        if (c->stopped) return 0;
        if (score >= beta) return beta;
        if (score > alpha) alpha = score;
    }
    return alpha;
}

static int ch_negamax(chess_t * c, int depth, int alpha, int beta, int ply) {
    if (depth <= 0) return ch_quiesce(c, alpha, beta, ply);
    ch_check_time(c);
    if (c->stopped) return 0;
    if (ch_repetitions(c) >= 1 || c->fifty >= 100) return 0;
    if (ply >= CH_MAX_PLY - 1) return ch_evaluate(c);

    int check = ch_in_check(c);
    ch_gen(c, ply, 0);
    int end = c->first_move[ply + 1];
    int legal = 0;
    for (int i = c->first_move[ply]; i < end; i++) {
        ch_pick_move(c, i, end);
        int m = c->gen_moves[i];
        if (!ch_make_move(c, m)) continue;
        legal++;
        int score = -ch_negamax(c, depth - 1, -beta, -alpha, ply + 1);
        ch_take_back(c);
        if (c->stopped) return 0;
        if (score > alpha) {
            alpha = score;
            if (alpha >= beta) {
                c->history[(m & 63) * 64 + ((m >> 6) & 63)] += depth * depth;
                return beta;
            }
        }
    }
    if (legal == 0) return check ? -CH_MATE + ply : 0;
    return alpha;
}

static int ch_search(chess_t * c, int * root, int n, int max_depth, int time_ms) {
    c->nodes = 0;
    c->stopped = 0;
    int64_t start = now_ms();
    c->deadline = start + time_ms;
    memset(c->history, 0, sizeof c->history);

    for (int i = n - 1; i > 0; i--) {           /* shuffle */
        int j = rng_below(&c->rng, i + 1);
        int t = root[i]; root[i] = root[j]; root[j] = t;
    }
    int best = root[0];

    for (int depth = 1; depth <= max_depth; depth++) {
        int alpha = -CH_INF;
        int iter_best = -1;
        for (int i = 0; i < n; i++) {
            int m = root[i];
            ch_make_move(c, m);
            int score = -ch_negamax(c, depth - 1, -CH_INF, -alpha, 1);
            ch_take_back(c);
            if (c->stopped) break;
            if (score > alpha) { alpha = score; iter_best = m; }
        }
        if (iter_best != -1) {
            best = iter_best;
            for (int k = 0; k < n; k++) {
                if (root[k] == best) { root[k] = root[0]; root[0] = best; break; }
            }
        }
        if (c->stopped) break;
        if (alpha > CH_MATE - CH_MAX_PLY || alpha < -CH_MATE + CH_MAX_PLY) break;
        if (now_ms() - start > time_ms / 2) break;
    }
    return best;
}

static int ch_easy_move(chess_t * c, int * root, int n) {
    c->nodes = 0;
    c->stopped = 0;
    c->deadline = now_ms() + 3000;
    int scores[256];
    int best_score = -CH_INF;
    for (int i = 0; i < n; i++) {
        ch_make_move(c, root[i]);
        scores[i] = -ch_quiesce(c, -CH_INF, CH_INF, 1);
        ch_take_back(c);
        if (scores[i] > best_score) best_score = scores[i];
    }
    int cand[256], nc = 0;
    for (int j = 0; j < n; j++)
        if (scores[j] >= best_score - 80) cand[nc++] = root[j];
    return nc ? cand[rng_below(&c->rng, nc)] : root[0];
}

static int ch_choose_move(chess_t * c, int level) {
    int moves[256];
    int n = ch_legal_moves(c, moves);
    if (n == 0) return -1;
    if (n == 1) return moves[0];
    switch (level) {
        case BG_LEVEL_EASY: return ch_easy_move(c, moves, n);
        case BG_LEVEL_HARD: return ch_search(c, moves, n, 5, 4000);
        default:            return ch_search(c, moves, n, 3, 1500);
    }
}

static uint64_t ch_perft(chess_t * c, int depth, int ply) {
    if (depth == 0) return 1;
    ch_gen(c, ply, 0);
    uint64_t total = 0;
    int end = c->first_move[ply + 1];
    for (int i = c->first_move[ply]; i < end; i++) {
        if (!ch_make_move(c, c->gen_moves[i])) continue;
        total += ch_perft(c, depth - 1, ply + 1);
        ch_take_back(c);
    }
    return total;
}

uint64_t bg_chess_perft(const char * fen, int depth) {
    chess_t * c = calloc(1, sizeof *c);
    if (!c) return 0;
    ch_set_fen(c, fen);
    uint64_t r = ch_perft(c, depth, 0);
    free(c);
    return r;
}

/* ======================================================================== */
/* dammen (dammen.js)                                                       */
/* ======================================================================== */

#define D_MAN  1
#define D_KING 2

#define DM_RUNNING 0
#define DM_WIN     1
#define DM_DRAW    2

#define DM_BUF 512

typedef struct {
    int m, piece, captured_piece, side, cc, cs;
} dm_undo_t;

typedef struct {
    int       board[100];
    int       side;
    int       hply;
    dm_undo_t undo[BG_MAX_MOVES + 64];
    int       n_undo;
    int       cc;          /* captureContinuation */
    int       cs;          /* continuationSquare */
    uint32_t  rng;
} dam_t;

static int dm_from(int m)     { return m & 127; }
static int dm_to(int m)       { return (m >> 7) & 127; }
static int dm_captured(int m) { return (m >> 14) & 127; }
static int dm_encode(int from, int to, int captured) {
    return from | (to << 7) | ((captured < 0 ? 127 : captured) << 14);
}

static void dm_new_game(dam_t * d) {
    for (int i = 0; i < 100; i++) d->board[i] = 0;
    for (int i = 0; i < 100; i++) {
        int row = i / 10;
        if (((row + (i % 10)) & 1) == 0) {
            if (row < 4) d->board[i] = C_WHITE;
            else if (row >= 6) d->board[i] = C_BLACK;
        }
    }
    d->side = C_WHITE;
    d->hply = 0;
    d->n_undo = 0;
    d->cc = 0;
    d->cs = -1;
}

static int dm_inside(int r, int c)            { return r >= 0 && r < 10 && c >= 0 && c < 10; }
static int dm_belongs(int piece, int colour)  { return piece != 0 && (piece > 0) == (colour > 0); }

static const int DIAG[4][2] = { { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 } };

static int dm_captures_from(const dam_t * d, int sq, int * out, int n) {
    int piece = d->board[sq], row = sq / 10, col = sq % 10;
    if (!dm_belongs(piece, d->side)) return n;
    for (int i = 0; i < 4; i++) {
        int dr = DIAG[i][0], dc = DIAG[i][1];
        int mr = row + dr, mc = col + dc;
        if (abs(piece) == D_KING) {
            while (dm_inside(mr, mc) && d->board[mr * 10 + mc] == 0) { mr += dr; mc += dc; }
            if (dm_inside(mr, mc) && dm_belongs(d->board[mr * 10 + mc], -d->side)) {
                int tr = mr + dr, tc = mc + dc;
                while (dm_inside(tr, tc) && d->board[tr * 10 + tc] == 0) {
                    if (n < DM_BUF) out[n++] = dm_encode(sq, tr * 10 + tc, mr * 10 + mc);
                    tr += dr;
                    tc += dc;
                }
            }
        } else {
            int tr = row + 2 * dr, tc = col + 2 * dc;
            if (dm_inside(tr, tc) && dm_belongs(d->board[mr * 10 + mc], -d->side) && d->board[tr * 10 + tc] == 0)
                if (n < DM_BUF) out[n++] = dm_encode(sq, tr * 10 + tc, mr * 10 + mc);
        }
    }
    return n;
}

static int dm_quiets_from(const dam_t * d, int sq, int * out, int n) {
    int piece = d->board[sq], row = sq / 10, col = sq % 10;
    if (!dm_belongs(piece, d->side)) return n;
    int king = abs(piece) == D_KING;
    for (int i = 0; i < 4; i++) {
        int dr = DIAG[i][0], dc = DIAG[i][1];
        if (!king) {                       /* a man moves forward only */
            if (piece > 0 && dr < 0) continue;
            if (piece < 0 && dr > 0) continue;
        }
        int r = row + dr, c = col + dc;
        while (dm_inside(r, c) && d->board[r * 10 + c] == 0) {
            if (n < DM_BUF) out[n++] = dm_encode(sq, r * 10 + c, -1);
            if (!king) break;
            r += dr;
            c += dc;
        }
    }
    return n;
}

/* the order of the quiet moves matters only for the computer player; it
 * follows dammen.js: kings [-1,-1] [-1,1] [1,-1] [1,1]; white men [1,-1]
 * [1,1]; black men [-1,-1] [-1,1] - the filter above keeps that order */

static int dm_all_moves(dam_t * d, int colour, int * out) {
    int saved = d->side, n = 0;
    d->side = colour;
    if (d->cc && colour == saved) {
        n = dm_captures_from(d, d->cs, out, 0);
        d->side = saved;
        return n;
    }
    for (int sq = 0; sq < 100; sq++)
        if (dm_belongs(d->board[sq], colour)) n = dm_captures_from(d, sq, out, n);
    if (n > 0) { d->side = saved; return n; }
    for (int s = 0; s < 100; s++)
        if (dm_belongs(d->board[s], colour)) n = dm_quiets_from(d, s, out, n);
    d->side = saved;
    return n;
}

static int dm_targets_from(dam_t * d, int sq, int * out) {
    int src[DM_BUF], ns = 0, k = 0;
    if (d->cc) {
        ns = dm_captures_from(d, sq, src, 0);
    } else {
        for (int i = 0; i < 100; i++)
            if (dm_belongs(d->board[i], d->side)) ns = dm_captures_from(d, i, src, ns);
        if (ns == 0) ns = dm_quiets_from(d, sq, src, 0);
    }
    for (int i = 0; i < ns; i++)
        if (dm_from(src[i]) == sq) out[k++] = dm_to(src[i]);
    return k;
}

static int dm_find_move(dam_t * d, int from, int to) {
    int moves[DM_BUF];
    int n = dm_all_moves(d, d->side, moves);
    for (int i = 0; i < n; i++)
        if (dm_from(moves[i]) == from && dm_to(moves[i]) == to) return moves[i];
    return -1;
}

static int dm_make_move(dam_t * d, int m) {
    int from = dm_from(m), to = dm_to(m), captured = dm_captured(m);
    if (from >= 100 || to >= 100) return 0;
    int piece = d->board[from];
    if (piece == 0 || !dm_belongs(piece, d->side) || d->board[to] != 0) return 0;
    if (d->n_undo >= (int)(sizeof d->undo / sizeof d->undo[0])) return 0;
    dm_undo_t * u = &d->undo[d->n_undo++];
    u->m = m;
    u->piece = piece;
    u->captured_piece = captured < 100 ? d->board[captured] : 0;
    u->side = d->side;
    u->cc = d->cc;
    u->cs = d->cs;
    d->board[from] = 0;
    if (captured < 100) d->board[captured] = 0;
    d->board[to] = piece;
    int buf[DM_BUF];
    d->cc = captured < 100 && dm_captures_from(d, to, buf, 0) > 0;
    if (!d->cc) {
        if (piece == C_WHITE && to / 10 == 9) d->board[to] = D_KING;
        else if (piece == C_BLACK && to / 10 == 0) d->board[to] = -D_KING;
        d->side = -d->side;
    }
    d->cs = d->cc ? to : -1;
    d->hply++;
    return 1;
}

static void dm_take_back(dam_t * d) {
    if (!d->n_undo) return;
    dm_undo_t * u = &d->undo[--d->n_undo];
    int from = dm_from(u->m), to = dm_to(u->m), captured = dm_captured(u->m);
    d->board[from] = u->piece;
    d->board[to] = 0;
    if (captured < 100) d->board[captured] = u->captured_piece;
    d->side = u->side;
    d->cc = u->cc;
    d->cs = u->cs;
    d->hply--;
}

static int dm_replay(dam_t * d, const int * moves, int n) {
    dm_new_game(d);
    for (int i = 0; i < n; i++) {
        int m = dm_find_move(d, dm_from(moves[i]), dm_to(moves[i]));
        if (m < 0 || !dm_make_move(d, m)) return 0;
    }
    return 1;
}

static int dm_game_result(dam_t * d) {
    int white = 0, black = 0;
    for (int i = 0; i < 100; i++) { if (d->board[i] > 0) white = 1; if (d->board[i] < 0) black = 1; }
    int buf[DM_BUF];
    if (!white || !black || dm_all_moves(d, d->side, buf) == 0) return DM_WIN;
    return d->hply >= 200 ? DM_DRAW : DM_RUNNING;
}

static void dm_move_to_string(int m, char * out, size_t n) {
    int f = dm_from(m), t = dm_to(m);
    snprintf(out, n, "%c%d%c%c%d", 'a' + f % 10, 1 + f / 10,
             dm_captured(m) < 100 ? 'x' : '-', 'a' + t % 10, 1 + t / 10);
}

static int dm_evaluate(dam_t * d, int root) {
    int score = 0;
    for (int s = 0; s < 100; s++) {
        int p = d->board[s];
        if (p == root) score += 100;
        else if (p == -root) score -= 100;
        else if (p == D_KING * root) score += 300;
        else if (p == -D_KING * root) score -= 300;
    }
    int buf[DM_BUF];
    int moves = dm_all_moves(d, d->side, buf);
    return score + (d->side == root ? moves : -moves) * 2;
}

static int dm_search(dam_t * d, int depth, int root, int alpha, int beta) {
    int moves[DM_BUF];
    int n = dm_all_moves(d, d->side, moves);
    if (depth == 0 || n == 0) return dm_evaluate(d, root);
    int maximizing = d->side == root;
    int best = maximizing ? -1000000 : 1000000;
    for (int i = 0; i < n; i++) {
        dm_make_move(d, moves[i]);
        int score = dm_search(d, depth - 1, root, alpha, beta);
        dm_take_back(d);
        if (maximizing) {
            if (score > best) best = score;
            if (best > alpha) alpha = best;
        } else {
            if (score < best) best = score;
            if (best < beta) beta = best;
        }
        if (beta <= alpha) break;
    }
    return best;
}

static int dm_choose_move(dam_t * d, int level) {
    int moves[DM_BUF];
    int n = dm_all_moves(d, d->side, moves);
    if (!n) return -1;
    if (level == BG_LEVEL_EASY) return moves[rng_below(&d->rng, n)];
    int root = d->side, best = -1, best_score = -1000000;
    for (int i = 0; i < n; i++) {
        dm_make_move(d, moves[i]);
        int score = dm_search(d, level == BG_LEVEL_NORMAL ? 1 : 2, root, -1000000, 1000000);
        dm_take_back(d);
        if (score > best_score || best < 0) { best = moves[i]; best_score = score; }
    }
    return best;
}

/* ======================================================================== */
/* vier op een rij (vieropeenrij.js)                                        */
/* ======================================================================== */

#define V_ROWS 6
#define V_COLS 7
#define V_RED 1
#define V_YELLOW 2
#define V_WIN_SCORE 1000000

static int V_WINDOWS[69][4];
static int s_v_nwin;

static void v_tables(void) {
    if (s_v_nwin) return;
    int n = 0;
    for (int r = 0; r < V_ROWS; r++)
        for (int c = 0; c < V_COLS; c++) {
            int dirs[4][2] = { { 0, 1 }, { 1, 0 }, { 1, 1 }, { 1, -1 } };
            int ok[4] = { c + 3 < V_COLS, r + 3 < V_ROWS, r + 3 < V_ROWS && c + 3 < V_COLS, r + 3 < V_ROWS && c - 3 >= 0 };
            for (int d = 0; d < 4; d++) {
                if (!ok[d] || n >= 69) continue;
                for (int i = 0; i < 4; i++)
                    V_WINDOWS[n][i] = (r + dirs[d][0] * i) * V_COLS + (c + dirs[d][1] * i);
                n++;
            }
        }
    s_v_nwin = n;
}

static int v_other(int p) { return p == V_RED ? V_YELLOW : V_RED; }

int bg_vier_drop_row(const int * b, int col) {
    if (col < 0 || col >= V_COLS) return -1;
    for (int r = V_ROWS - 1; r >= 0; r--)
        if (b[r * V_COLS + col] == 0) return r;
    return -1;
}

static int v_is_full(const int * b) {
    for (int c = 0; c < V_COLS; c++) if (b[c] == 0) return 0;
    return 1;
}

/* the cells of a line of four or more through row/col; count, 0 when none */
static int v_winning_line(const int * b, int row, int col, int * cells) {
    int player = b[row * V_COLS + col];
    if (!player) return 0;
    static const int dirs[4][2] = { { 0, 1 }, { 1, 0 }, { 1, 1 }, { 1, -1 } };
    for (int d = 0; d < 4; d++) {
        int dr = dirs[d][0], dc = dirs[d][1];
        int tmp[8], n = 0;
        tmp[n++] = row * V_COLS + col;
        int r = row + dr, c = col + dc;
        while (r >= 0 && r < V_ROWS && c >= 0 && c < V_COLS && b[r * V_COLS + c] == player) {
            if (n < 8) tmp[n++] = r * V_COLS + c;
            r += dr; c += dc;
        }
        r = row - dr; c = col - dc;
        while (r >= 0 && r < V_ROWS && c >= 0 && c < V_COLS && b[r * V_COLS + c] == player) {
            if (n < 8) tmp[n++] = r * V_COLS + c;
            r -= dr; c -= dc;
        }
        if (n >= 4) {
            if (cells) memcpy(cells, tmp, sizeof(int) * n);
            return n;
        }
    }
    return 0;
}

static int v_evaluate(const int * b, int player) {
    int opp = v_other(player), score = 0;
    for (int i = 0; i < s_v_nwin; i++) {
        int mine = 0, theirs = 0;
        for (int j = 0; j < 4; j++) {
            int v = b[V_WINDOWS[i][j]];
            if (v == player) mine++;
            else if (v == opp) theirs++;
        }
        if (mine > 0 && theirs > 0) continue;
        if (mine == 3) score += 50;
        else if (mine == 2) score += 5;
        else if (mine == 1) score += 1;
        else if (theirs == 3) score -= 60;
        else if (theirs == 2) score -= 5;
        else if (theirs == 1) score -= 1;
    }
    for (int r = 0; r < V_ROWS; r++) {
        int m = b[r * V_COLS + 3];
        if (m == player) score += 3;
        else if (m == opp) score -= 3;
    }
    return score;
}

static const int CENTRE_FIRST[7] = { 3, 2, 4, 1, 5, 0, 6 };

static int v_valid_moves(const int * b, const int * order, int * out) {
    int n = 0;
    for (int i = 0; i < 7; i++) if (b[order[i]] == 0) out[n++] = order[i];
    return n;
}

#define V_NEG_INF (-2000000000)

static int v_negamax(int * b, int depth, int alpha, int beta, int player) {
    int moves[7];
    int n = v_valid_moves(b, CENTRE_FIRST, moves);
    if (n == 0) return 0;
    if (depth == 0) return v_evaluate(b, player);
    int best = V_NEG_INF;
    for (int i = 0; i < n; i++) {
        int col = moves[i];
        int row = bg_vier_drop_row(b, col);
        int cell = row * V_COLS + col;
        b[cell] = player;
        int value;
        if (v_winning_line(b, row, col, NULL)) value = V_WIN_SCORE + depth;
        else value = -v_negamax(b, depth - 1, -beta, -alpha, v_other(player));
        b[cell] = 0;
        if (value > best) best = value;
        if (value > alpha) alpha = value;
        if (alpha >= beta) break;
    }
    return best;
}

static int v_best_move(const int * board, int player, int depth, uint32_t * rng) {
    int work[42];
    memcpy(work, board, sizeof work);
    int order[7] = { 3, 0, 0, 0, 0, 0, 0 }, k = 1;
    static const int pairs[3][2] = { { 2, 4 }, { 1, 5 }, { 0, 6 } };
    for (int i = 0; i < 3; i++) {
        if (rng_chance(rng, 0.5)) { order[k++] = pairs[i][0]; order[k++] = pairs[i][1]; }
        else                      { order[k++] = pairs[i][1]; order[k++] = pairs[i][0]; }
    }
    int moves[7];
    int n = v_valid_moves(work, order, moves);
    if (n == 0) return -1;
    int best_col = moves[0];
    int alpha = V_NEG_INF;
    for (int i = 0; i < n; i++) {
        int col = moves[i];
        int row = bg_vier_drop_row(work, col);
        int cell = row * V_COLS + col;
        work[cell] = player;
        int value;
        if (v_winning_line(work, row, col, NULL)) value = V_WIN_SCORE + depth;
        else value = -v_negamax(work, depth - 1, V_NEG_INF, -alpha, v_other(player));
        work[cell] = 0;
        if (value > alpha) { alpha = value; best_col = col; }
    }
    return best_col;
}

static int v_choose_move(const int * board, int player, int level, uint32_t * rng) {
    int moves[7];
    int n = v_valid_moves(board, CENTRE_FIRST, moves);
    if (n == 0) return -1;
    if (level == BG_LEVEL_EASY && rng_chance(rng, 0.3)) return moves[rng_below(rng, n)];
    int depth = level == BG_LEVEL_EASY ? 2 : (level == BG_LEVEL_HARD ? 6 : 4);
    return v_best_move(board, player, depth, rng);
}

/* ======================================================================== */
/* reversi (reversi.js)                                                     */
/* ======================================================================== */

#define R_BLACK 1
#define R_WHITE 2

static const int R_DIRS[8][2] = {
    { -1, -1 }, { -1, 0 }, { -1, 1 }, { 0, -1 }, { 0, 1 }, { 1, -1 }, { 1, 0 }, { 1, 1 } };

static const int R_WEIGHTS[64] = {
     100, -20,  10,   5,   5,  10, -20,  100,
     -20, -50,  -2,  -2,  -2,  -2, -50,  -20,
      10,  -2,  -1,  -1,  -1,  -1,  -2,   10,
       5,  -2,  -1,   0,   0,  -1,  -2,    5,
       5,  -2,  -1,   0,   0,  -1,  -2,    5,
      10,  -2,  -1,  -1,  -1,  -1,  -2,   10,
     -20, -50,  -2,  -2,  -2,  -2, -50,  -20,
     100, -20,  10,   5,   5,  10, -20,  100 };

static int r_other(int p) { return p == R_BLACK ? R_WHITE : R_BLACK; }

static void r_new_board(int * b) {
    for (int i = 0; i < 64; i++) b[i] = 0;
    b[27] = R_WHITE; b[28] = R_BLACK; b[35] = R_BLACK; b[36] = R_WHITE;
}

static int r_is_legal(const int * b, int sq, int player) {
    if (b[sq] != 0) return 0;
    int row = sq / 8, col = sq % 8, opp = r_other(player);
    for (int d = 0; d < 8; d++) {
        int dr = R_DIRS[d][0], dc = R_DIRS[d][1];
        int r = row + dr, c = col + dc, count = 0;
        while (r >= 0 && r < 8 && c >= 0 && c < 8 && b[r * 8 + c] == opp) { count++; r += dr; c += dc; }
        if (count > 0 && r >= 0 && r < 8 && c >= 0 && c < 8 && b[r * 8 + c] == player) return 1;
    }
    return 0;
}

int bg_reversi_moves(const int * b, int player, int * out) {
    int n = 0;
    for (int sq = 0; sq < 64; sq++)
        if (r_is_legal(b, sq, player)) { if (out) out[n] = sq; n++; }
    return n;
}

/* next = board after the move; 0 when the move flips nothing */
static int r_apply(const int * b, int sq, int player, int * next) {
    memcpy(next, b, sizeof(int) * 64);
    if (sq == BG_PASS) return 1;
    int row = sq / 8, col = sq % 8, opp = r_other(player), any = 0;
    next[sq] = player;
    for (int d = 0; d < 8; d++) {
        int dr = R_DIRS[d][0], dc = R_DIRS[d][1];
        int r = row + dr, c = col + dc, count = 0;
        while (r >= 0 && r < 8 && c >= 0 && c < 8 && b[r * 8 + c] == opp) { count++; r += dr; c += dc; }
        if (count > 0 && r >= 0 && r < 8 && c >= 0 && c < 8 && b[r * 8 + c] == player) {
            any = 1;
            int fr = row + dr, fc = col + dc;
            for (int k = 0; k < count; k++) { next[fr * 8 + fc] = player; fr += dr; fc += dc; }
        }
    }
    return any;
}

static void r_count(const int * b, int * black, int * white) {
    *black = *white = 0;
    for (int i = 0; i < 64; i++) {
        if (b[i] == R_BLACK) (*black)++;
        else if (b[i] == R_WHITE) (*white)++;
    }
}

/* 0 running, 1 black won, 2 white won, 3 draw */
static int r_game_result(const int * b, int to_move) {
    if (bg_reversi_moves(b, to_move, NULL) > 0 || bg_reversi_moves(b, r_other(to_move), NULL) > 0) return 0;
    int bl, wh;
    r_count(b, &bl, &wh);
    if (bl > wh) return 1;
    if (wh > bl) return 2;
    return 3;
}

static int r_evaluate(const int * b, int player) {
    int opp = r_other(player), score = 0, pc = 0, oc = 0, empty = 0;
    for (int i = 0; i < 64; i++) {
        if (b[i] == player) { pc++; score += R_WEIGHTS[i]; }
        else if (b[i] == opp) { oc++; score -= R_WEIGHTS[i]; }
        else empty++;
    }
    if (empty < 14) score += (pc - oc) * 15;
    return score;
}

typedef struct {
    long    nodes;
    int64_t deadline;
    int     stopped;
} r_search_t;

#define R_INF 1000000000

static void r_sort(int * moves, int n) {        /* by weight, best first; stable */
    for (int i = 1; i < n; i++) {
        int m = moves[i], j = i - 1;
        while (j >= 0 && R_WEIGHTS[moves[j]] < R_WEIGHTS[m]) { moves[j + 1] = moves[j]; j--; }
        moves[j + 1] = m;
    }
}

static int r_negamax(r_search_t * s, const int * b, int depth, int alpha, int beta, int player) {
    s->nodes++;
    if ((s->nodes & 63) == 0 && now_ms() >= s->deadline) { s->stopped = 1; return alpha; }
    if (depth <= 0) return r_evaluate(b, player);
    int moves[64];
    int n = bg_reversi_moves(b, player, moves);
    if (n == 0) {
        if (bg_reversi_moves(b, r_other(player), NULL) == 0) {
            int bl, wh;
            r_count(b, &bl, &wh);
            int diff = player == R_BLACK ? bl - wh : wh - bl;
            if (diff > 0) return 10000 + diff;
            if (diff < 0) return -10000 + diff;
            return 0;
        }
        return -r_negamax(s, b, depth - 1, -beta, -alpha, r_other(player));
    }
    r_sort(moves, n);
    int best = -R_INF;
    int next[64];
    for (int i = 0; i < n; i++) {
        r_apply(b, moves[i], player, next);
        int val = -r_negamax(s, next, depth - 1, -beta, -alpha, r_other(player));
        if (s->stopped) return alpha;
        if (val > best) best = val;
        if (val > alpha) alpha = val;
        if (alpha >= beta) break;
    }
    return best;
}

static int r_choose_move(const int * b, int player, int level, uint32_t * rng) {
    int moves[64];
    int n = bg_reversi_moves(b, player, moves);
    if (n == 0) return BG_PASS;
    if (n == 1) return moves[0];
    if (level == BG_LEVEL_EASY && rng_chance(rng, 0.25)) return moves[rng_below(rng, n)];
    int max_depth = level == BG_LEVEL_EASY ? 2 : (level == BG_LEVEL_HARD ? 6 : 4);
    int time_ms = level == BG_LEVEL_EASY ? 400 : (level == BG_LEVEL_HARD ? 2500 : 1200);
    r_sort(moves, n);
    int best_move = moves[0];
    r_search_t s = { 0, 0, 0 };
    int64_t start = now_ms();
    s.deadline = start + time_ms;
    int next[64];
    for (int depth = 1; depth <= max_depth; depth++) {
        int iter_best = best_move, iter_score = -R_INF, alpha = -R_INF;
        for (int i = 0; i < n; i++) {
            r_apply(b, moves[i], player, next);
            int score = -r_negamax(&s, next, depth - 1, -R_INF, -alpha, r_other(player));
            if (s.stopped) break;
            if (score > iter_score) { iter_score = score; iter_best = moves[i]; }
            if (score > alpha) alpha = score;
        }
        if (s.stopped) break;
        best_move = iter_best;
        if (now_ms() - start > time_ms * 6 / 10) break;
    }
    return best_move;
}

static void r_square_name(int sq, char * out, size_t n) {
    if (sq == BG_PASS) { snprintf(out, n, "Pas"); return; }
    if (sq < 0 || sq >= 64) { snprintf(out, n, "?"); return; }
    snprintf(out, n, "%c%d", 'a' + sq % 8, 8 - sq / 8);
}

/* reversi.js replay(): with the implicit pass when the side to move has no
 * move and the list goes on with a real move */
static int r_replay(const int * moves, int n, int * board, int * to_move, int * last_to, char * last_text, size_t lt) {
    r_new_board(board);
    int current = R_BLACK;
    *last_to = -1;
    last_text[0] = 0;
    int next[64];
    for (int i = 0; i < n; i++) {
        int m = moves[i];
        if (m == BG_PASS) {
            *last_to = BG_PASS;
            snprintf(last_text, lt, "%s past", current == R_BLACK ? "Zwart" : "Wit");
            current = r_other(current);
            continue;
        }
        if (m < 0 || m > 63) return 0;
        if (!r_apply(board, m, current, next)) return 0;
        memcpy(board, next, sizeof next);
        *last_to = m;
        r_square_name(m, last_text, lt);
        current = r_other(current);
        if (bg_reversi_moves(board, current, NULL) == 0 && bg_reversi_moves(board, r_other(current), NULL) > 0) {
            if (i + 1 < n && moves[i + 1] != BG_PASS) current = r_other(current);
        }
    }
    *to_move = current;
    return 1;
}

/* ======================================================================== */
/* the generic interface                                                    */
/* ======================================================================== */

static chess_t * chess_new(void) { chess_tables(); return calloc(1, sizeof(chess_t)); }
static dam_t   * dam_new(void)   { return calloc(1, sizeof(dam_t)); }

static void pos_reset(bg_pos_t * r, int cells) {
    memset(r, 0, sizeof *r);
    r->valid = 1;
    r->cells = cells;
    r->to_move = BG_FIRST;
    r->state = BG_RUNNING;
    r->last_from = r->last_to = r->last_cell = -1;
    r->continuation = -1;
}

static int replay_chess(const int * moves, int n, bg_pos_t * r) {
    chess_t * c = chess_new();
    if (!c) { r->valid = 0; return 0; }
    int ok = 1;
    if (n > 0) {
        ok = ch_replay(c, moves, n - 1);
        if (ok) {
            int last = moves[n - 1];
            int full = ch_find_move(c, last & 63, (last >> 6) & 63, (last >> 12) & 7);
            if (full < 0) ok = 0;
            else {
                ch_move_to_string(c, full, r->last_text, sizeof r->last_text);
                if (!ch_make_move(c, full)) ok = 0;
                r->last_from = full & 63;
                r->last_to = (full >> 6) & 63;
            }
        }
    } else {
        ch_new_game(c);
    }
    if (!ok) { free(c); r->valid = 0; return 0; }
    for (int i = 0; i < 64; i++) r->board[i] = c->board[i];
    r->to_move = c->side == C_WHITE ? BG_FIRST : BG_SECOND;
    int res = ch_game_result(c);
    r->in_check = ch_in_check(c);
    switch (res) {
        case CH_CHECKMATE:
            r->state = r->to_move == BG_FIRST ? BG_SECOND_WON : BG_FIRST_WON;
            snprintf(r->result, sizeof r->result, "Schaakmat");
            break;
        case CH_STALEMATE:  r->state = BG_DRAW; snprintf(r->result, sizeof r->result, "Pat"); break;
        case CH_DRAW_REP:   r->state = BG_DRAW; snprintf(r->result, sizeof r->result, "Remise door zetherhaling"); break;
        case CH_DRAW_FIFTY: r->state = BG_DRAW; snprintf(r->result, sizeof r->result, "Remise, vijftig zetten regel"); break;
        case CH_DRAW_MAT:   r->state = BG_DRAW; snprintf(r->result, sizeof r->result, "Remise, te weinig materiaal"); break;
    }
    free(c);
    return 1;
}

static int replay_dammen(const int * moves, int n, bg_pos_t * r) {
    dam_t * d = dam_new();
    if (!d) { r->valid = 0; return 0; }
    int ok = 1;
    if (n > 0) {
        ok = dm_replay(d, moves, n - 1);
        if (ok) {
            int last = moves[n - 1];
            int full = dm_find_move(d, dm_from(last), dm_to(last));
            if (full < 0) ok = 0;
            else {
                dm_move_to_string(full, r->last_text, sizeof r->last_text);
                if (!dm_make_move(d, full)) ok = 0;
                r->last_from = dm_from(full);
                r->last_to = dm_to(full);
            }
        }
    } else {
        dm_new_game(d);
    }
    if (!ok) { free(d); r->valid = 0; return 0; }
    for (int i = 0; i < 100; i++) r->board[i] = d->board[i];
    r->to_move = d->side == C_WHITE ? BG_FIRST : BG_SECOND;
    r->continuation = d->cc ? d->cs : -1;
    int res = dm_game_result(d);
    if (res == DM_WIN) {
        r->state = r->to_move == BG_FIRST ? BG_SECOND_WON : BG_FIRST_WON;
        snprintf(r->result, sizeof r->result, "Geen zetten meer");
    } else if (res == DM_DRAW) {
        r->state = BG_DRAW;
        snprintf(r->result, sizeof r->result, "Remise");
    }
    free(d);
    return 1;
}

static int replay_vier(const int * moves, int n, bg_pos_t * r) {
    v_tables();
    int current = V_RED;
    for (int i = 0; i < n; i++) {
        int col = moves[i];
        if (r->state != BG_RUNNING || col < 0 || col >= V_COLS) { r->valid = 0; return 0; }
        int row = bg_vier_drop_row(r->board, col);
        if (row < 0) { r->valid = 0; return 0; }
        r->board[row * V_COLS + col] = current;
        r->last_cell = row * V_COLS + col;
        int cells[8];
        int nw = v_winning_line(r->board, row, col, cells);
        if (nw) {
            memcpy(r->win_cells, cells, sizeof(int) * nw);
            r->n_win = nw;
            r->state = current == V_RED ? BG_FIRST_WON : BG_SECOND_WON;
            snprintf(r->result, sizeof r->result, "Vier op een rij");
        } else if (v_is_full(r->board)) {
            r->state = BG_DRAW;
            snprintf(r->result, sizeof r->result, "Gelijkspel");
        } else {
            current = v_other(current);
        }
    }
    r->to_move = current == V_RED ? BG_FIRST : BG_SECOND;
    return 1;
}

static int replay_reversi(const int * moves, int n, bg_pos_t * r) {
    int to_move = R_BLACK, last_to = -1;
    if (!r_replay(moves, n, r->board, &to_move, &last_to, r->last_text, sizeof r->last_text)) {
        r->valid = 0;
        return 0;
    }
    r->to_move = to_move == R_BLACK ? BG_FIRST : BG_SECOND;
    r->last_from = -1;
    r->last_to = last_to;
    switch (r_game_result(r->board, to_move)) {
        case 1: r->state = BG_FIRST_WON;  snprintf(r->result, sizeof r->result, "Zwart wint"); break;
        case 2: r->state = BG_SECOND_WON; snprintf(r->result, sizeof r->result, "Wit wint"); break;
        case 3: r->state = BG_DRAW;       snprintf(r->result, sizeof r->result, "Gelijkspel"); break;
    }
    return 1;
}

int bg_replay(int g, const int * moves, int n, bg_pos_t * out) {
    if (n < 0 || n > BG_MAX_MOVES) { pos_reset(out, 0); out->valid = 0; return 0; }
    switch (g) {
        case BG_SCHAAK:  pos_reset(out, 64);  return replay_chess(moves, n, out);
        case BG_DAMMEN:  pos_reset(out, 100); return replay_dammen(moves, n, out);
        case BG_VIER:    pos_reset(out, 42);  return replay_vier(moves, n, out);
        case BG_REVERSI: pos_reset(out, 64);  return replay_reversi(moves, n, out);
    }
    pos_reset(out, 0);
    out->valid = 0;
    return 0;
}

int bg_targets_from(int g, const int * moves, int n, int from, int * out) {
    if (g == BG_SCHAAK) {
        chess_t * c = chess_new();
        if (!c) return 0;
        int k = 0;
        if (ch_replay(c, moves, n)) {
            int legal[256], seen[64] = { 0 };
            int nl = ch_legal_moves(c, legal);
            for (int i = 0; i < nl; i++) {
                if ((legal[i] & 63) != from) continue;
                int to = (legal[i] >> 6) & 63;
                if (!seen[to]) { seen[to] = 1; out[k++] = to; }
            }
        }
        free(c);
        return k;
    }
    if (g == BG_DAMMEN) {
        dam_t * d = dam_new();
        if (!d) return 0;
        int k = dm_replay(d, moves, n) ? dm_targets_from(d, from, out) : 0;
        free(d);
        return k;
    }
    return 0;
}

int bg_find_move(int g, const int * moves, int n, int from, int to, int promo) {
    if (g == BG_SCHAAK) {
        chess_t * c = chess_new();
        if (!c) return -1;
        int m = ch_replay(c, moves, n) ? ch_find_move(c, from, to, promo) : -1;
        free(c);
        return m < 0 ? -1 : (m & 32767);
    }
    if (g == BG_DAMMEN) {
        dam_t * d = dam_new();
        if (!d) return -1;
        int m = dm_replay(d, moves, n) ? dm_find_move(d, from, to) : -1;
        free(d);
        return m < 0 ? -1 : (dm_from(m) | (dm_to(m) << 7));
    }
    return -1;
}

int bg_choose_move(int g, const int * moves, int n, int level, uint32_t seed) {
    uint32_t rng = seed ? seed : 0x12345678u;
    if (g == BG_SCHAAK) {
        chess_t * c = chess_new();
        if (!c) return -1;
        c->rng = rng;
        int m = ch_replay(c, moves, n) ? ch_choose_move(c, level) : -1;
        free(c);
        return m < 0 ? -1 : (m & 32767);
    }
    if (g == BG_DAMMEN) {
        dam_t * d = dam_new();
        if (!d) return -1;
        d->rng = rng;
        int m = dm_replay(d, moves, n) ? dm_choose_move(d, level) : -1;
        free(d);
        return m < 0 ? -1 : (dm_from(m) | (dm_to(m) << 7));
    }
    bg_pos_t p;
    if (!bg_replay(g, moves, n, &p)) return -1;
    if (g == BG_VIER) {
        v_tables();
        return v_choose_move(p.board, p.to_move == BG_FIRST ? V_RED : V_YELLOW, level, &rng);
    }
    if (g == BG_REVERSI)
        return r_choose_move(p.board, p.to_move == BG_FIRST ? R_BLACK : R_WHITE, level, &rng);
    return -1;
}
