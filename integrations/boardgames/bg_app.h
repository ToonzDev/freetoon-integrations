/*
 * bg_app.h - the Bordspellen app without its screens: the four games
 * (GameController.qml) and the settings and network play they share
 * (BoardgamesApp.qml). Runs in the LVGL thread; the computer player and the
 * HTTP requests run in worker threads and come back through bg_app_tick().
 *
 * The settings file is the QML app's own (boardgames.userSettings.json), so
 * a Toon that ran the QML app keeps its player id, name, scores and games.
 */
#ifndef BG_APP_H
#define BG_APP_H

#include "bg_engine.h"
#include "bg_net.h"

#define BG_MAX_STRANGERS 8

typedef struct {
    int     game;

    /* kept in the settings file */
    int     level;                  /* 1 makkelijk, 2 normaal, 3 moeilijk */
    int     human_starts;           /* next game: I take the colour that moves first */
    int     turn_seconds;           /* next game I create: time per move, 0 = none */
    int     wins, losses, draws;
    int     net_wins, net_losses, net_draws;
    char    scored_id[41];
    bg_game_t net;                  /* the game as exchanged; against Toon the guest is "toon" */

    /* derived from net by apply_state() (or by a replay step) */
    bg_pos_t pos;
    int     state;                  /* BG_RUNNING ... including a forfeit */
    char    result_text[48];

    int     replay_step;            /* -1: not replaying */
    int     hint_from, hint_to, hint_cell;
    int     pending_from, pending_to, pending_cell;   /* the opponent's move being shown */
    int     has_pending_net;
    bg_game_t pending_net;
    int     pending_move;           /* computer move waiting for the reveal, -1 none */
    int     selected;
    int     targets[64];
    int     n_targets;
    int     promo_pending, promo_from, promo_to;
    int     thinking;
    int     search_seq;
    int     hint_seq;
    int64_t time_left;              /* ms for the side to move, -1 when no clock runs */

    int64_t reveal_at, rematch_at, autopass_at, next_clock;
    int     anim_seq;               /* +1 whenever one new move lands (the screens animate it) */
} bg_ctrl_t;

typedef struct {
    char room[40];
    char host[33];
} bg_stranger_t;

/* events for the screens; they clear them when shown */
typedef struct {
    int  rematch;                   /* the rematch question, for game 'rematch_game' */
    int  rematch_game;
    char rematch_text[160];
    int  rematch_win, rematch_draw;
    int  choice;                    /* a yes/no question about the current game */
    char choice_title[48], choice_msg[200], choice_yes[48], choice_no[48];
    int  open_game;                 /* -1, or a game screen to show */
} bg_events_t;

typedef struct {
    int     mode;                   /* BG_MODE_* */
    char    player_id[33];
    char    player_name[33];
    char    peer[64];
    char    server[160];
    char    room[40];
    int     current;                /* the game on the tile; the network works on this one */
    bg_ctrl_t ctrl[BG_NGAMES];

    int     screen_visible;         /* 0 closed, 1 menu / settings, 2 a game screen: poll fast */
    char    net_status[120];
    int     net_sev;                /* 0 info, 1 fine, 2 busy / waiting, 3 a real problem */
    int     matchmaking_busy, joining_stranger;

    int     waiting_game;           /* -1 */
    char    waiting_host[33], waiting_room[40], waiting_type[8];   /* "room" / "server" */

    char    pending_choice[12];     /* "join" / "escalate" / "" */
    int     prompt_game;            /* -1 */
    char    escalated_id[41];
    int64_t lone_since;

    bg_stranger_t strangers[BG_NGAMES][BG_MAX_STRANGERS];
    int     n_strangers[BG_NGAMES];
    int     stranger_count, strangers_loaded;
    int64_t next_strangers;

    /* the one game request in flight */
    int     req_busy, req_seq, req_is_publish, req_failures;
    int64_t req_started, publish_retry_at, next_poll;

    bg_events_t ev;
    int     dirty;                  /* something changed: the screens refresh */
    uint32_t rng;
} bg_app_t;

extern bg_app_t bg;

/* files (environment overrides for the simulator and tests) */
const char * bg_settings_path(void);

void bg_app_start(void);            /* once: load settings, start the games */
void bg_app_resume(int visible);    /* a screen opened */
void bg_app_suspend(void);          /* the screens closed */
void bg_app_tick(void);             /* every ~100 ms from the screen's timer */
void bg_app_save(void);

/* derived state */
int  bg_my_colour(const bg_ctrl_t * c);
int  bg_is_local2p(void);
int  bg_network_mode(void);
int  bg_net_configured(void);
int  bg_is_random_room(void);
int  bg_opponent_joined(const bg_ctrl_t * c);
int  bg_my_turn(const bg_ctrl_t * c);
int  bg_must_pass(const bg_ctrl_t * c);
int  bg_can_hint(const bg_ctrl_t * c);
int  bg_can_resign(const bg_ctrl_t * c);
int  bg_clock_running(const bg_ctrl_t * c);
int  bg_clock_urgent(const bg_ctrl_t * c);
int  bg_replaying(const bg_ctrl_t * c);
int  bg_total_moves(const bg_ctrl_t * c);
int  bg_can_undo(const bg_ctrl_t * c);
const char * bg_colour_name(const bg_ctrl_t * c, int colour);
const char * bg_mode_name(int mode);
void bg_status_text(const bg_ctrl_t * c, char * out, size_t n);
void bg_legend_text(const bg_ctrl_t * c, char * out, size_t n);
void bg_score_text(const bg_ctrl_t * c, char * out, size_t n);
void bg_net_message(char * out, size_t n, int * severity);
const char * bg_effective_server(void);
void bg_mobile_url(int game, char * out, size_t n);
void bg_local_address(char * out, size_t n);

/* a game */
void bg_new_game_pressed(bg_ctrl_t * c);
void bg_rematch(bg_ctrl_t * c);
void bg_tap_square(bg_ctrl_t * c, int sq);
void bg_tap_column(bg_ctrl_t * c, int col);
void bg_tap_reversi(bg_ctrl_t * c, int sq);
void bg_choose_promotion(bg_ctrl_t * c, int piece);
void bg_cancel_promotion(bg_ctrl_t * c);
void bg_resign(bg_ctrl_t * c);
void bg_undo(bg_ctrl_t * c);
void bg_request_hint(bg_ctrl_t * c);
void bg_cycle_level(bg_ctrl_t * c);
void bg_cycle_turn_time(bg_ctrl_t * c);
void bg_toggle_starter(bg_ctrl_t * c);
void bg_reset_score(bg_ctrl_t * c);
void bg_replay_first(bg_ctrl_t * c);
void bg_replay_prev(bg_ctrl_t * c);
void bg_replay_next(bg_ctrl_t * c);
void bg_replay_last(bg_ctrl_t * c);
void bg_replay_to(bg_ctrl_t * c, int step);
void bg_stop_replay(bg_ctrl_t * c);

/* the app */
void bg_open_game(int game);        /* makes it the current game and asks for its screen */
void bg_set_mode(int mode);
void bg_cycle_mode(void);
void bg_set_player_name(const char * name);
void bg_set_peer(const char * addr);
void bg_set_server(const char * url);
void bg_set_room(const char * room);
void bg_find_random_room(int game);
void bg_join_stranger(int game, const char * room);
void bg_join_waiting_game(void);
void bg_refresh_strangers(void);
void bg_choice_answer(int yes);
void bg_play_on_mobile(int game, char * url, size_t n);
void bg_poll_now(void);

#endif
