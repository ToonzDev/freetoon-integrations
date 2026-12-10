/* host test of bg_net.c; with an argument (server URL) also a game through the relay server */
#include "../bg_net.h"
#include "../minijson.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static bg_game_t A, B, T;     /* big: static */

static void post(const char * base, const char * room, const char * player, bg_game_t * mine) {
    char url[512], body[8192], * resp = NULL;
    snprintf(url, sizeof url, "%s?room=%s&game=%s&player=%s", base, room, bg_game_key(mine->game), player);
    CHECK(bg_game_to_json(mine, body, sizeof body) > 0, "json");
    int st = bg_http("POST", url, body, 6000, &resp);
    CHECK(st == 200, "POST status %d", st);
    if (st == 200 && bg_game_parse(resp, &T)) {
        bg_game_t m;
        if (bg_merge(mine, &T, &m)) *mine = m;
    }
    free(resp);
}

static void poll_(const char * base, const char * room, const char * player, bg_game_t * mine) {
    char url[512], * resp = NULL;
    snprintf(url, sizeof url, "%s?room=%s&game=%s&player=%s&t=1", base, room, bg_game_key(mine->game), player);
    int st = bg_http("GET", url, NULL, 6000, &resp);
    CHECK(st == 200, "GET status %d", st);
    if (st == 200 && bg_game_parse(resp, &T)) {
        bg_game_t m;
        if (bg_merge(mine, &T, &m)) *mine = m;
    }
    free(resp);
}

int main(int argc, char ** argv) {
    uint32_t rng = 42;
    bg_player_t h = { "aaaa1111", "Toon \"woon\"kamer" }, g = { "bbbb2222", "Anna" };
    bg_new_game(BG_SCHAAK, &h, 1, NULL, 60, 1725970000000LL, &rng, &A);
    A.moves[0] = 12 | 28 << 6; A.n = 1;
    char js[8192];
    CHECK(bg_game_to_json(&A, js, sizeof js) > 0, "to json");
    CHECK(bg_game_parse(js, &B) && bg_same_state(&A, &B), "roundtrip: %s", js);

    bg_new_game(BG_VIER, &h, 0, &g, 0, 1725970000001LL, &rng, &A);
    A.moves[0] = 3; A.moves[1] = 4; A.n = 2;
    bg_game_to_json(&A, js, sizeof js);
    CHECK(strstr(js, "\"moves\":\"34\"") != NULL, "vier moves %s", js);
    CHECK(bg_game_parse(js, &B) && bg_same_state(&A, &B), "vier roundtrip");

    /* shapes the server and old clients send */
    CHECK(bg_game_parse("{\"game\":\"dammen\",\"id\":\"x\",\"ts\":5,\"moves\":[1,2],\"lastMoveTs\":1.7e12,\"forfeit\":2,\"hostStarts\":false,\"roomWaiting\":{}}", &B)
          && B.n == 2 && B.forfeit == 2 && !B.host_starts && B.last_move_ts == 1700000000000LL, "server shape");
    CHECK(!bg_game_parse("{\"roomWaiting\":{},\"serverWaiting\":{}}", &B), "empty room accepted");
    CHECK(!bg_game_parse("{\"game\":\"vieropeenrij\",\"id\":\"x\",\"ts\":5,\"moves\":\"37\"}", &B), "bad vier move accepted");
    CHECK(!bg_game_parse("{\"game\":\"schaak\",\"id\":\"x\",\"ts\":5,\"moves\":[1.5]}", &B), "fraction accepted");
    CHECK(!bg_game_parse("{\"game\":\"schaak\",\"id\":\"\",\"ts\":5,\"moves\":[]}", &B), "empty id accepted");
    CHECK(bg_game_parse("{\"game\":\"reversi\",\"id\":\"x\",\"ts\":\"7\",\"moves\":[64],\"turnSeconds\":99999}", &B)
          && B.ts == 7 && B.turn_seconds == 86400 && B.host_starts, "string ts, turn cap");

    /* merge */
    bg_new_game(BG_SCHAAK, &h, 1, NULL, 0, 1000, &rng, &A);
    B = A; strcpy(B.guest.id, g.id); strcpy(B.guest.name, g.name); B.last_move_ts = 2000;
    bg_game_t M;
    CHECK(bg_merge(&A, &B, &M) && !strcmp(M.guest.id, g.id) && M.last_move_ts == 2000, "guest joins");
    A = M; B = A; B.moves[0] = 12 | 28 << 6; B.n = 1; B.last_move_ts = 3000;
    CHECK(bg_merge(&A, &B, &M) && M.n == 1 && M.last_move_ts == 3000, "move arrives");
    CHECK(!bg_merge(&M, &A, &T), "older list ignored");
    B = M; B.forfeit = 2;
    CHECK(bg_merge(&M, &B, &T) && T.forfeit == 2, "forfeit claim");
    B = A; B.ts = A.ts + 1; strcpy(B.id, "new");
    CHECK(bg_merge(&A, &B, &M) && !strcmp(M.id, "new"), "newer game wins");

    char buf[64];
    bg_clock_text(65000, buf, sizeof buf); CHECK(!strcmp(buf, "1:05"), "clock %s", buf);
    bg_clock_text(8100, buf, sizeof buf);  CHECK(!strcmp(buf, "0:09"), "clock %s", buf);

    if (argc > 1) {
        const char * base = argv[1];
        char room[32];
        snprintf(room, sizeof room, "test%u", (unsigned)(bg_wall_ms() % 100000));
        bg_new_game(BG_DAMMEN, &h, 1, NULL, 0, bg_wall_ms(), &rng, &A);
        post(base, room, h.id, &A);
        bg_empty_game(BG_DAMMEN, &B);
        poll_(base, room, g.id, &B);
        CHECK(!strcmp(B.id, A.id), "guest sees the game");
        strcpy(B.guest.id, g.id); strcpy(B.guest.name, g.name); B.last_move_ts = bg_wall_ms();
        post(base, room, g.id, &B);
        poll_(base, room, h.id, &A);
        CHECK(!strcmp(A.guest.id, g.id), "host sees the guest");
        /* play 20 moves each way through the server */
        for (int i = 0; i < 20; i++) {
            bg_game_t * me = (i % 2) ? &B : &A;
            bg_game_t * other = (i % 2) ? &A : &B;
            const char * myid = (i % 2) ? g.id : h.id, * oid = (i % 2) ? h.id : g.id;
            bg_pos_t p;
            CHECK(bg_replay(BG_DAMMEN, me->moves, me->n, &p), "replay %d", i);
            if (p.state != BG_RUNNING) break;
            int m = bg_choose_move(BG_DAMMEN, me->moves, me->n, 2, 99 + i);
            me->moves[me->n++] = m;
            me->last_move_ts = bg_wall_ms();
            post(base, room, myid, me);
            poll_(base, room, oid, other);
            CHECK(bg_same_state(me, other), "in step after move %d (%d vs %d)", i, me->n, other->n);
            /* a dammen capture chain keeps the turn: let the same side go on */
            bg_replay(BG_DAMMEN, me->moves, me->n, &p);
        }
        char url[512], * resp = NULL;
        snprintf(url, sizeof url, "%s?action=list&player=zz", base);
        int st = bg_http("GET", url, NULL, 6000, &resp);
        CHECK(st == 200 && resp && strstr(resp, "\"dammen\""), "list: %d %s", st, resp ? resp : "");
        free(resp);
        snprintf(url, sizeof url, "%s?action=match&game=reversi&player=cc&name=C&room=toon", base);
        st = bg_http("GET", url, NULL, 6000, &resp);
        char r2[64] = "";
        CHECK(st == 200 && mj_str(resp, "room", r2, sizeof r2) && !strncmp(r2, "rnd_", 4), "match: %s", resp ? resp : "");
        free(resp);
        printf("server game: %d moves in room %s\n", A.n, room);
    }
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
