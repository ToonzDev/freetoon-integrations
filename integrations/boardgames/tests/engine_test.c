/* host test of bg_engine.c: chess perft, replays, computer moves */
#include "../bg_engine.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void perft(const char * fen, int depth, uint64_t want) {
    uint64_t got = bg_chess_perft(fen, depth);
    CHECK(got == want, "perft %s d%d = %llu, want %llu", fen, depth, (unsigned long long)got, (unsigned long long)want);
}

/* plays a whole game computer against computer and checks every move replays */
static void selfplay(int g, int level, uint32_t seed) {
    int moves[BG_MAX_MOVES], n = 0;
    bg_pos_t p;
    for (;;) {
        CHECK(bg_replay(g, moves, n, &p), "%s replay at %d", bg_game_key(g), n);
        if (!p.valid || p.state != BG_RUNNING || n >= bg_max_moves(g)) break;
        int m = bg_choose_move(g, moves, n, level, seed + n);
        CHECK(m >= 0, "%s no move at %d", bg_game_key(g), n);
        if (m < 0) break;
        moves[n++] = m;
    }
    printf("%s level %d: %d moves, state %d (%s)\n", bg_game_key(g), level, n, p.state, p.result);
}

int main(void) {
    perft("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1", 4, 197281);
    perft("r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", 3, 97862);
    perft("8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1", 5, 674624);
    perft("r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1", 4, 422333);
    perft("rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8", 3, 62379);

    /* replay: e2-e4 e7-e5 Pg1-f3 */
    int ch[3] = { 12 | 28 << 6, 52 | 36 << 6, 6 | 21 << 6 };
    bg_pos_t p;
    CHECK(bg_replay(BG_SCHAAK, ch, 3, &p) && p.to_move == BG_SECOND, "chess replay");
    CHECK(strcmp(p.last_text, "Pg1-f3") == 0, "chess text %s", p.last_text);
    int bad[1] = { 12 | 36 << 6 };
    CHECK(!bg_replay(BG_SCHAAK, bad, 1, &p), "illegal chess move accepted");

    /* fool's mate */
    int fm[4] = { 13 | 21 << 6, 52 | 36 << 6, 14 | 30 << 6, 59 | 31 << 6 };
    CHECK(bg_replay(BG_SCHAAK, fm, 4, &p) && p.state == BG_SECOND_WON && p.in_check, "fool's mate %d %s", p.state, p.result);

    /* dammen: white starts, man a4? square 30 = row 3 col 0 is dark (3+0 odd? no) */
    int dm[1];
    int t[64];
    int nt = bg_targets_from(BG_DAMMEN, dm, 0, 31, t);
    CHECK(nt == 2, "dammen targets from 31: %d", nt);
    dm[0] = bg_find_move(BG_DAMMEN, dm, 0, 31, 42, 0);
    CHECK(dm[0] >= 0 && bg_replay(BG_DAMMEN, dm, 1, &p) && p.to_move == BG_SECOND, "dammen first move");
    CHECK(strcmp(p.last_text, "b4-c5") == 0, "dammen text %s", p.last_text);

    /* vier op een rij: red wins vertically */
    int v[7] = { 3, 2, 3, 2, 3, 2, 3 };
    CHECK(bg_replay(BG_VIER, v, 7, &p) && p.state == BG_FIRST_WON && p.n_win == 4, "vier win");
    int v2[8] = { 3, 2, 3, 2, 3, 2, 3, 1 };
    CHECK(!bg_replay(BG_VIER, v2, 8, &p), "vier move after win accepted");

    /* reversi: black d3 (19) is legal */
    int rv[1] = { 19 };
    CHECK(bg_replay(BG_REVERSI, rv, 1, &p) && p.to_move == BG_SECOND && strcmp(p.last_text, "d6") == 0, "reversi %s", p.last_text);
    int rb[1] = { 0 };
    CHECK(!bg_replay(BG_REVERSI, rb, 1, &p), "reversi illegal accepted");

    for (int g = 0; g < BG_NGAMES; g++)
        for (int lv = 1; lv <= 3; lv++) {
            if (g == BG_SCHAAK && lv == 3) continue;     /* 4 s a move */
            selfplay(g, lv, 1234 + lv);
        }
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
