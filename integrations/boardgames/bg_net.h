/*
 * bg_net.h - a board game as exchanged between two Toons, a Toon and the
 * relay server, or the web page; port of boardgames.js (protocol 2).
 *
 *   { v: 2, game: "schaak" | "dammen" | "vieropeenrij" | "reversi",
 *     id: "1725970000000-4f2a", ts: 1725970000000,
 *     host: {id, name}, guest: {id, name},     guest "" while the seat is free
 *     hostStarts: true,                         host plays the colour that moves first
 *     moves: [1234, 2345] | "3341" (vieropeenrij),
 *     turnSeconds: 60, lastMoveTs: ..., forfeit: 0 }
 *
 * The merge rule is the same in the QML app, the web page and the server, so
 * all parties converge; see bg_merge().
 */
#ifndef BG_NET_H
#define BG_NET_H

#include <stddef.h>
#include <stdint.h>
#include "bg_engine.h"

#define BG_PROTOCOL_VERSION 2
#define BG_DEFAULT_SERVER   "http://158.178.156.110/boardgames/api/"
#define BG_MAX_TURN_SECONDS 86400

/* opponent modes */
#define BG_MODE_COMPUTER 0
#define BG_MODE_PEER     1
#define BG_MODE_SERVER   2
#define BG_MODE_LOCAL    3

typedef struct {
    char id[33];
    char name[33];
} bg_player_t;

typedef struct {
    int         game;                    /* BG_DAMMEN ... */
    char        id[41];                  /* "" = no game */
    int64_t     ts;
    bg_player_t host, guest;
    int         host_starts;
    int         moves[BG_MAX_MOVES];
    int         n;
    int         turn_seconds;
    int64_t     last_move_ts;
    int         forfeit;                 /* 0, BG_FIRST or BG_SECOND: that colour lost on time / resigned */
} bg_game_t;

int64_t bg_wall_ms(void);                /* Date.now() */
void    bg_random_id(char * out, int len, uint32_t * rng);

void bg_empty_game(int g, bg_game_t * out);
void bg_new_game(int g, const bg_player_t * host, int host_starts, const bg_player_t * guest,
                 int turn_seconds, int64_t now, uint32_t * rng, bg_game_t * out);
int  bg_clean_turn_seconds(double raw);

/* JSON of the game (no trailing newline); length, or -1 when it does not fit */
int  bg_game_to_json(const bg_game_t * g, char * out, size_t n);

/* checks a state received from the network (or read from the settings file);
 * 1 and a clean copy in out, 0 when it is unusable. Only the shape is
 * checked; the caller replays the moves with the engine. */
int  bg_game_parse(const char * json, bg_game_t * out);

int  bg_same_game(const bg_game_t * a, const bg_game_t * b);
int  bg_same_state(const bg_game_t * a, const bg_game_t * b);
int  bg_extends_moves(const bg_game_t * longer, const bg_game_t * shorter);

/* what to keep when 'local' meets a clean 'remote': 1 and the result in out
 * when something changes, 0 when nothing does */
int  bg_merge(const bg_game_t * local, const bg_game_t * remote, bg_game_t * out);

int                 bg_colour_of(const bg_game_t * g, const char * player_id);
const bg_player_t * bg_player_of(const bg_game_t * g, int colour);

int     bg_clock_runs(const bg_game_t * g);
int64_t bg_time_left(const bg_game_t * g, int64_t now);   /* -1 when no clock runs */
void    bg_clock_text(int64_t ms, char * out, size_t n);  /* "1:05" */
void    bg_turn_time_name(int seconds, char * out, size_t n);

/* JSON string escaping; length written (out always terminated) */
size_t bg_json_escape(const char * in, char * out, size_t n);

/* URL encoding of a query value */
void bg_url_encode(const char * in, char * out, size_t n);

/* HTTP request. Returns the status (200 ...) with the body in *resp
 * (malloc'd, NUL-terminated; free it), or -1 when the request failed or took
 * longer than timeout_ms. http:// directly; https:// through curl. */
int bg_http(const char * method, const char * url, const char * body, int timeout_ms, char ** resp);

#endif
