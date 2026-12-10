/*
 * bg_app.c - the Bordspellen app logic: a port of GameController.qml and
 * BoardgamesApp.qml (1.7.1). Function names follow the QML ones so the two
 * can be read side by side.
 */
#include "bg_app.h"
#include "minijson.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

bg_app_t bg;

static int s_started;

/* ======================================================================== */
/* small helpers                                                            */
/* ======================================================================== */

static int64_t mono(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void scopy(char * dst, size_t n, const char * src) {
    if (!n) return;
    size_t l = src ? strlen(src) : 0;
    if (l >= n) l = n - 1;
    if (l) memcpy(dst, src, l);
    dst[l] = 0;
}

static void set_net_status(const char * text, int sev) {
    scopy(bg.net_status, sizeof bg.net_status, text);
    bg.net_sev = sev;
    bg.dirty = 1;
}

const char * bg_settings_path(void) {
    const char * e = getenv("BG_SETTINGS");
    return e && e[0] ? e : "/mnt/data/tsc/boardgames.userSettings.json";
}

static const char * www_dir(void) {
    const char * e = getenv("BG_WWW");
    return e && e[0] ? e : "/qmf/www";
}

const char * bg_mode_name(int mode) {
    switch (mode) {
        case BG_MODE_PEER:   return "Andere Toon";
        case BG_MODE_SERVER: return "Server";
        case BG_MODE_LOCAL:  return "2 Spelers (Lokaal)";
        default:             return "Toon (computer)";
    }
}

int bg_network_mode(void) { return bg.mode == BG_MODE_PEER || bg.mode == BG_MODE_SERVER; }
int bg_is_local2p(void)   { return bg.mode == BG_MODE_LOCAL; }
int bg_is_random_room(void) { return strncmp(bg.room, "rnd_", 4) == 0; }

const char * bg_effective_server(void) {
    return bg.server[0] ? bg.server : BG_DEFAULT_SERVER;
}

int bg_net_configured(void) {
    return (bg.mode == BG_MODE_PEER && bg.peer[0]) || (bg.mode == BG_MODE_SERVER && bg_effective_server()[0]);
}

static bg_player_t me(void) {
    bg_player_t p;
    scopy(p.id, sizeof p.id, bg.player_id);
    scopy(p.name, sizeof p.name, bg.player_name);
    return p;
}

/* ======================================================================== */
/* worker threads                                                           */
/* ======================================================================== */

enum { K_POLL, K_PUBLISH, K_MATCH, K_LIST, K_JOIN, K_FIRE, K_MOVE, K_HINT };

typedef struct bg_result {
    struct bg_result * next;
    int    kind, seq, game, status, move, n;
    char * body;
    char   room[40];
} bg_result_t;

typedef struct {
    int    kind, seq, game, n, level;
    char   method[8];
    char * url;
    char * body;
    int  * moves;
    uint32_t seed;
    char   room[40];
} job_t;

static pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;
static bg_result_t * s_head, * s_tail;

static void push_result(bg_result_t * r) {
    pthread_mutex_lock(&s_mu);
    r->next = NULL;
    if (s_tail) s_tail->next = r; else s_head = r;
    s_tail = r;
    pthread_mutex_unlock(&s_mu);
}

static bg_result_t * pop_result(void) {
    pthread_mutex_lock(&s_mu);
    bg_result_t * r = s_head;
    if (r) { s_head = r->next; if (!s_head) s_tail = NULL; }
    pthread_mutex_unlock(&s_mu);
    return r;
}

static void job_free(job_t * j) {
    free(j->url);
    free(j->body);
    free(j->moves);
    free(j);
}

static void * job_thread(void * arg) {
    job_t * j = arg;
    bg_result_t * r = calloc(1, sizeof *r);
    if (r) {
        r->kind = j->kind;
        r->seq = j->seq;
        r->game = j->game;
        r->n = j->n;
        scopy(r->room, sizeof r->room, j->room);
        if (j->kind == K_MOVE || j->kind == K_HINT) {
            r->move = bg_choose_move(j->game, j->moves, j->n, j->level, j->seed);
        } else {
            r->status = bg_http(j->method, j->url, j->body, 6000, &r->body);
        }
        if (j->kind == K_FIRE) { free(r->body); free(r); }
        else push_result(r);
    }
    job_free(j);
    return NULL;
}

static void start_job(job_t * j) {
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 256 * 1024);
    if (pthread_create(&t, &at, job_thread, j) != 0) {
        /* no thread: answer as a failed request / no move */
        bg_result_t * r = calloc(1, sizeof *r);
        if (r && j->kind != K_FIRE) {
            r->kind = j->kind; r->seq = j->seq; r->game = j->game; r->status = -1; r->move = -1; r->n = j->n;
            scopy(r->room, sizeof r->room, j->room);
            push_result(r);
        } else free(r);
        job_free(j);
    }
    pthread_attr_destroy(&at);
}

static void http_job(int kind, int seq, int game, const char * method, const char * url, const char * body, const char * room) {
    job_t * j = calloc(1, sizeof *j);
    if (!j) return;
    j->kind = kind; j->seq = seq; j->game = game;
    scopy(j->method, sizeof j->method, method);
    j->url = strdup(url);
    j->body = body ? strdup(body) : NULL;
    scopy(j->room, sizeof j->room, room ? room : "");
    start_job(j);
}

static void ai_job(int kind, bg_ctrl_t * c, int level, int seq) {
    job_t * j = calloc(1, sizeof *j);
    if (!j) return;
    j->kind = kind; j->seq = seq; j->game = c->game; j->level = level; j->n = c->net.n;
    j->seed = (uint32_t)mono() ^ (uint32_t)(c->game * 7919) ^ (uint32_t)rand();
    j->moves = malloc(sizeof(int) * (c->net.n + 1));
    if (!j->moves) { free(j); return; }
    memcpy(j->moves, c->net.moves, sizeof(int) * c->net.n);
    start_job(j);
}

/* base URL with the query separator */
static void server_url(char * out, size_t n, const char * query) {
    const char * s = bg_effective_server();
    snprintf(out, n, "%s%s%s", s, strchr(s, '?') ? "&" : "?", query);
}

/* ======================================================================== */
/* the controllers (GameController.qml)                                     */
/* ======================================================================== */

static void publish(void);
static void start_computer_move(bg_ctrl_t * c);
static void find_random_room(int game);
static void cancel_hosted_game(const char * room, int game);

int bg_my_colour(const bg_ctrl_t * c) { return bg_colour_of(&c->net, bg.player_id); }

int bg_opponent_joined(const bg_ctrl_t * c) { return c->net.host.id[0] && c->net.guest.id[0]; }

int bg_clock_running(const bg_ctrl_t * c) { return c->time_left >= 0 && c->state == BG_RUNNING; }

int bg_clock_urgent(const bg_ctrl_t * c) { return bg_clock_running(c) && c->time_left < 10000; }

int bg_replaying(const bg_ctrl_t * c) { return c->replay_step >= 0; }

int bg_total_moves(const bg_ctrl_t * c) { return c->net.n; }

int bg_my_turn(const bg_ctrl_t * c) {
    int mine = bg_my_colour(c);
    return c->state == BG_RUNNING && !c->thinking && c->net.id[0]
        && !(bg_clock_running(c) && c->time_left <= 0)
        && (bg_is_local2p() || (mine != 0 && c->pos.to_move == mine));
}

int bg_must_pass(const bg_ctrl_t * c) {
    if (c->game != BG_REVERSI || c->state != BG_RUNNING || !bg_my_turn(c) || c->thinking) return 0;
    return bg_reversi_moves(c->pos.board, c->pos.to_move, NULL) == 0;
}

int bg_can_hint(const bg_ctrl_t * c) {
    return bg_my_turn(c) && c->state == BG_RUNNING && !bg_replaying(c) && !bg_must_pass(c);
}

int bg_can_resign(const bg_ctrl_t * c) {
    return c->state == BG_RUNNING && c->net.id[0] && (bg_is_local2p() || bg_my_colour(c) != 0);
}

int bg_can_undo(const bg_ctrl_t * c) {
    return !bg_network_mode() && c->state == BG_RUNNING && c->net.n > 0;
}

const char * bg_colour_name(const bg_ctrl_t * c, int colour) {
    if (c->game == BG_REVERSI) return colour == BG_FIRST ? "zwart" : "wit";
    if (c->game == BG_SCHAAK || c->game == BG_DAMMEN) return colour == BG_FIRST ? "wit" : "zwart";
    return colour == BG_FIRST ? "rood" : "geel";
}

static const char * opponent_name(const bg_ctrl_t * c) {
    if (bg_is_local2p()) return bg_colour_name(c, BG_SECOND);
    if (!bg_network_mode()) return "Toon";
    const bg_player_t * seat = bg_my_colour(c) == BG_SECOND ? bg_player_of(&c->net, BG_FIRST) : bg_player_of(&c->net, BG_SECOND);
    return seat->name[0] ? seat->name : "Tegenstander";
}

static void cap_first(char * s) { if (s[0] >= 'a' && s[0] <= 'z') s[0] -= 32; }

void bg_status_text(const bg_ctrl_t * c, char * out, size_t n) {
    char clock[24] = "";
    if (bg_replaying(c)) {
        snprintf(out, n, "Partij terugkijken (Zet %d van %d)", c->replay_step, bg_total_moves(c));
        return;
    }
    int mine = bg_my_colour(c);
    if (bg_is_local2p()) {
        if (c->state == BG_FIRST_WON || c->state == BG_SECOND_WON) {
            int winner = c->state == BG_FIRST_WON ? BG_FIRST : BG_SECOND;
            snprintf(out, n, "%s%s%s wint!", c->result_text, c->result_text[0] ? ", " : "", bg_colour_name(c, winner));
            if (!c->result_text[0]) cap_first(out);
            return;
        }
        if (c->state == BG_DRAW) { snprintf(out, n, "%s", c->result_text[0] ? c->result_text : "Gelijkspel"); return; }
        if (!c->net.id[0]) { snprintf(out, n, "Druk op Nieuw spel"); return; }
        if (bg_must_pass(c)) { snprintf(out, n, "%s kan niet zetten: pas beurt", bg_colour_name(c, c->pos.to_move)); cap_first(out); return; }
        snprintf(out, n, "%sBeurt aan %s", c->pos.in_check ? "Schaak! " : "", bg_colour_name(c, c->pos.to_move));
        return;
    }
    if (c->state == BG_FIRST_WON || c->state == BG_SECOND_WON) {
        int winner = c->state == BG_FIRST_WON ? BG_FIRST : BG_SECOND;
        char prefix[64] = "";
        if (c->result_text[0]) snprintf(prefix, sizeof prefix, "%s, ", c->result_text);
        if (winner == mine) {
            if (prefix[0]) snprintf(out, n, "%sje hebt gewonnen!", prefix);
            else snprintf(out, n, "Je hebt gewonnen!");
        } else if (mine == 0) {
            const char * w = bg_player_of(&c->net, winner)->name;
            snprintf(out, n, "%s%s heeft gewonnen", prefix, w[0] ? w : bg_colour_name(c, winner));
        } else {
            snprintf(out, n, "%s%s heeft gewonnen", prefix, opponent_name(c));
        }
        return;
    }
    if (c->state == BG_DRAW) { snprintf(out, n, "%s", c->result_text[0] ? c->result_text : "Gelijkspel"); return; }
    if (c->thinking) { snprintf(out, n, "Toon denkt na..."); return; }
    if (!c->net.id[0]) { snprintf(out, n, "Druk op Nieuw spel"); return; }
    if (bg_clock_running(c)) {
        char t[16];
        bg_clock_text(c->time_left, t, sizeof t);
        snprintf(clock, sizeof clock, "  (%s)", t);
    }
    if (bg_network_mode() && mine == 0) { snprintf(out, n, "Je kijkt mee%s", clock); return; }
    if (bg_my_turn(c)) {
        if (bg_must_pass(c)) { snprintf(out, n, "Geen zetten mogelijk: je past%s", clock); return; }
        snprintf(out, n, "%s%s", c->pos.in_check ? "Schaak! Jouw beurt" : "Jouw beurt", clock);
        return;
    }
    if (bg_network_mode() && !bg_opponent_joined(c)) { snprintf(out, n, "Wachten op tegenstander..."); return; }
    snprintf(out, n, "Wachten op %s%s", opponent_name(c), clock);
}

void bg_legend_text(const bg_ctrl_t * c, char * out, size_t n) {
    int mine = bg_my_colour(c);
    if (bg_is_local2p()) {
        snprintf(out, n, "2 Spelers op Toon: %s tegen %s", bg_colour_name(c, BG_FIRST), bg_colour_name(c, BG_SECOND));
        return;
    }
    if (!bg_network_mode()) {
        snprintf(out, n, "Jij speelt %s, Toon speelt %s", bg_colour_name(c, mine ? mine : BG_FIRST),
                 bg_colour_name(c, mine == BG_SECOND ? BG_FIRST : BG_SECOND));
        return;
    }
    if (!c->net.id[0]) { snprintf(out, n, "Nog geen spel"); return; }
    if (mine) {
        snprintf(out, n, "Jij speelt %s, %s speelt %s", bg_colour_name(c, mine), opponent_name(c),
                 bg_colour_name(c, mine == BG_FIRST ? BG_SECOND : BG_FIRST));
        return;
    }
    const char * a = bg_player_of(&c->net, BG_FIRST)->name, * b = bg_player_of(&c->net, BG_SECOND)->name;
    snprintf(out, n, "%s (%s) tegen %s (%s)", a[0] ? a : "?", bg_colour_name(c, BG_FIRST), b[0] ? b : "?", bg_colour_name(c, BG_SECOND));
}

void bg_score_text(const bg_ctrl_t * c, char * out, size_t n) {
    if (bg_is_local2p()) {
        char a[8], b[8];
        scopy(a, sizeof a, bg_colour_name(c, BG_FIRST));
        scopy(b, sizeof b, bg_colour_name(c, BG_SECOND));
        cap_first(a); cap_first(b);
        snprintf(out, n, "%s %d  -  %s %d  -  Gelijk %d", a, c->wins, b, c->losses, c->draws);
    } else if (bg_network_mode()) {
        snprintf(out, n, "Jij %d  -  Anderen %d  -  Gelijk %d", c->net_wins, c->net_losses, c->net_draws);
    } else {
        snprintf(out, n, "Jij %d  -  Toon %d  -  Gelijk %d", c->wins, c->losses, c->draws);
    }
}

void bg_net_message(char * out, size_t n, int * severity) {
    *severity = 0;
    out[0] = 0;
    if (!bg_network_mode()) return;
    if (!bg_net_configured()) {
        snprintf(out, n, "%s", bg.mode == BG_MODE_PEER ? "Vul het IP adres van de andere Toon in bij Instellingen"
                                                         : "Vul het server adres in bij Instellingen");
        return;
    }
    snprintf(out, n, "%s", bg.net_status);
    *severity = bg.net_sev;
}

static void clear_hint(bg_ctrl_t * c) { c->hint_from = c->hint_to = c->hint_cell = -1; c->hint_seq++; }

static void clear_pending(bg_ctrl_t * c) { c->pending_from = c->pending_to = c->pending_cell = -1; }

static void cancel_search(bg_ctrl_t * c) {
    c->search_seq++;
    c->reveal_at = c->autopass_at = c->rematch_at = 0;
    clear_pending(c);
    c->has_pending_net = 0;
    c->pending_move = -1;
    c->thinking = 0;
    bg.dirty = 1;
}

/* refreshes the time left; when it has run out, the side to move loses.
 * Either player may record that (a spectator does not); against the
 * computer only the human can lose on time. Returns 1 when it set a forfeit. */
static int update_clock(bg_ctrl_t * c) {
    int64_t left = bg_time_left(&c->net, bg_wall_ms());
    int64_t old = c->time_left;
    c->time_left = (left < 0 && !bg_clock_runs(&c->net)) ? -1 : (left > 0 ? left : 0);
    if (old / 1000 != c->time_left / 1000) bg.dirty = 1;
    if (!bg_clock_runs(&c->net) || c->state != BG_RUNNING || left > 0) return 0;
    int mine = bg_my_colour(c);
    if (mine == 0) return 0;
    if (!bg_network_mode() && c->pos.to_move != mine) return 0;
    c->net.forfeit = c->pos.to_move;
    return 1;
}

/* rebuilds everything from the move list and scores a game that just ended */
static void apply_state(bg_ctrl_t * c) {
    int old_n = c->pos.valid ? -1 : -1;
    static char last_id[BG_NGAMES][41];
    static int last_n[BG_NGAMES];
    (void)old_n;
    for (int pass = 0; pass < 2; pass++) {
        if (!bg_replay(c->game, c->net.moves, c->net.n, &c->pos)) {
            bg_empty_game(c->game, &c->net);       /* cannot happen for a checked state */
            bg_replay(c->game, c->net.moves, c->net.n, &c->pos);
        }
        c->state = c->pos.state;
        scopy(c->result_text, sizeof c->result_text, c->pos.result);
        if (c->state == BG_RUNNING && c->net.forfeit) {
            c->state = c->net.forfeit == BG_FIRST ? BG_SECOND_WON : BG_FIRST_WON;
            if (c->net.turn_seconds > 0 && bg_time_left(&c->net, bg_wall_ms()) <= 0) scopy(c->result_text, sizeof c->result_text, "Tijd verstreken");
            else c->result_text[0] = 0;
        }
        if (!update_clock(c)) break;
        /* the clock ran out: forfeit set, apply once more, then tell the other side */
        bg_app_save();
        if (bg_network_mode()) publish();
    }
    c->selected = -1;
    c->n_targets = 0;
    c->promo_pending = 0;

    /* one new move in the same game: the screens animate it */
    if (!strcmp(last_id[c->game], c->net.id) && c->net.n == last_n[c->game] + 1) c->anim_seq++;
    scopy(last_id[c->game], sizeof last_id[c->game], c->net.id);
    last_n[c->game] = c->net.n;

    int mine = bg_my_colour(c);
    if (c->state != BG_RUNNING && c->net.id[0] && strcmp(c->scored_id, c->net.id) && mine != 0) {
        int won = (c->state == BG_FIRST_WON && mine == BG_FIRST) || (c->state == BG_SECOND_WON && mine == BG_SECOND);
        int net = bg_network_mode();
        if (c->state == BG_DRAW) { if (net) c->net_draws++; else c->draws++; }
        else if (won)            { if (net) c->net_wins++;  else c->wins++; }
        else                     { if (net) c->net_losses++; else c->losses++; }
        scopy(c->scored_id, sizeof c->scored_id, c->net.id);
        if (!bg_replaying(c)) c->rematch_at = mono() + 800;
    }
    bg.dirty = 1;
}

static void apply_replay_step(bg_ctrl_t * c) {
    bg_pos_t r;
    if (bg_replay(c->game, c->net.moves, c->replay_step, &r)) c->pos = r;
    bg.dirty = 1;
}

static void start_replay(bg_ctrl_t * c) {
    if (bg_total_moves(c) == 0) return;
    c->replay_step = bg_total_moves(c);
    apply_replay_step(c);
}

void bg_stop_replay(bg_ctrl_t * c) {
    if (c->replay_step < 0) return;
    c->replay_step = -1;
    apply_state(c);
}

void bg_replay_first(bg_ctrl_t * c) { if (!bg_replaying(c)) start_replay(c); if (!bg_replaying(c)) return; c->replay_step = 0; apply_replay_step(c); }
void bg_replay_prev(bg_ctrl_t * c)  { if (!bg_replaying(c)) start_replay(c); if (c->replay_step > 0) { c->replay_step--; apply_replay_step(c); } }
void bg_replay_next(bg_ctrl_t * c)  { if (!bg_replaying(c)) start_replay(c); if (bg_replaying(c) && c->replay_step < bg_total_moves(c)) { c->replay_step++; apply_replay_step(c); } }
void bg_replay_last(bg_ctrl_t * c)  { if (!bg_replaying(c)) start_replay(c); if (!bg_replaying(c)) return; c->replay_step = bg_total_moves(c); apply_replay_step(c); }

void bg_replay_to(bg_ctrl_t * c, int step) {
    if (bg_total_moves(c) == 0) return;
    if (!bg_replaying(c)) start_replay(c);
    if (step < 0) step = 0;
    if (step > bg_total_moves(c)) step = bg_total_moves(c);
    if (step == c->replay_step) return;
    c->replay_step = step;
    apply_replay_step(c);
}

/* creates and publishes a fresh game with us as host */
static void create_game(bg_ctrl_t * c) {
    cancel_search(c);
    bg_stop_replay(c);
    clear_hint(c);
    bg_player_t guest = { "", "" }, host = me();
    const bg_player_t * gp = NULL;
    if (!bg_network_mode()) {
        if (bg_is_local2p()) { scopy(guest.id, sizeof guest.id, "speler2"); scopy(guest.name, sizeof guest.name, "Speler 2"); }
        else                 { scopy(guest.id, sizeof guest.id, "toon");    scopy(guest.name, sizeof guest.name, "Toon"); }
        gp = &guest;
    }
    bg_new_game(c->game, &host, c->human_starts, gp, c->turn_seconds, bg_wall_ms(), &bg.rng, &c->net);
    apply_state(c);
    bg_app_save();
    if (bg_network_mode()) publish();
    else if (!bg_is_local2p() && c->pos.to_move != bg_my_colour(c)) start_computer_move(c);
}

/* "Nieuw spel" as the user presses it: in a random room without an opponent
 * the server pairs us up instead */
void bg_new_game_pressed(bg_ctrl_t * c) {
    if (bg_network_mode() && bg.mode == BG_MODE_SERVER && bg_is_random_room() && !bg_opponent_joined(c)) {
        find_random_room(c->game);
        return;
    }
    create_game(c);
    if (bg_network_mode() && bg.mode == BG_MODE_SERVER) bg.prompt_game = c->game;
}

void bg_rematch(bg_ctrl_t * c) {
    c->rematch_at = 0;
    c->human_starts = !c->human_starts;
    if (bg_network_mode() && c->net.id[0]) {
        cancel_search(c);
        bg_stop_replay(c);
        clear_hint(c);
        const bg_player_t * opp = !strcmp(c->net.host.id, bg.player_id) ? &c->net.guest : &c->net.host;
        bg_player_t o = *opp, host = me();
        bg_new_game(c->game, &host, c->human_starts, o.id[0] ? &o : NULL, c->turn_seconds, bg_wall_ms(), &bg.rng, &c->net);
        apply_state(c);
        bg_app_save();
        publish();
        return;
    }
    bg_new_game_pressed(c);
}

static void play_move(bg_ctrl_t * c, int move) {
    cancel_search(c);
    bg_stop_replay(c);
    clear_hint(c);
    if (c->net.n >= BG_MAX_MOVES) return;
    c->net.moves[c->net.n++] = move;
    c->net.last_move_ts = bg_wall_ms();       /* the opponent's clock starts now */
    apply_state(c);
    bg_app_save();
    if (bg_network_mode()) publish();
    else if (!bg_is_local2p() && c->state == BG_RUNNING && c->pos.to_move != bg_my_colour(c)) start_computer_move(c);
}

/* chess and draughts: first tap selects a piece, second tap moves it */
void bg_tap_square(bg_ctrl_t * c, int sq) {
    clear_hint(c);
    bg.dirty = 1;
    if (!bg_my_turn(c) || (c->game != BG_SCHAAK && c->game != BG_DAMMEN)) return;
    if (sq < 0 || sq >= c->pos.cells) return;
    int piece = c->pos.board[sq];
    /* two players on one Toon: the colour to move is "own" (the QML app used
     * the host's colour here, so the second player could not pick a piece) */
    int colour = bg_is_local2p() ? c->pos.to_move : bg_my_colour(c);
    int own = piece != 0 && ((piece > 0) == (colour == BG_FIRST));

    if (sq == c->selected) { c->selected = -1; c->n_targets = 0; return; }
    if (own) {
        if (c->pos.continuation >= 0 && sq != c->pos.continuation) return;   /* must finish the capture */
        c->selected = sq;
        c->n_targets = bg_targets_from(c->game, c->net.moves, c->net.n, sq, c->targets);
        return;
    }
    if (c->selected < 0) return;

    if (c->game == BG_SCHAAK) {
        int moving = c->pos.board[c->selected];
        int rank = sq / 8;
        if (abs(moving) == BG_PAWN && (rank == 7 || rank == 0) &&
            bg_find_move(BG_SCHAAK, c->net.moves, c->net.n, c->selected, sq, BG_QUEEN) >= 0) {
            c->promo_pending = 1;
            c->promo_from = c->selected;
            c->promo_to = sq;
            c->selected = -1;
            c->n_targets = 0;
            return;
        }
    }
    int full = bg_find_move(c->game, c->net.moves, c->net.n, c->selected, sq, BG_QUEEN);
    c->selected = -1;
    c->n_targets = 0;
    if (full < 0) return;
    play_move(c, full);

    /* a multiple capture continues with the same piece */
    if (c->game == BG_DAMMEN && bg_my_turn(c) && c->pos.continuation >= 0) {
        c->selected = c->pos.continuation;
        c->n_targets = bg_targets_from(c->game, c->net.moves, c->net.n, c->selected, c->targets);
    }
}

void bg_choose_promotion(bg_ctrl_t * c, int piece) {
    if (!c->promo_pending || c->game != BG_SCHAAK) return;
    c->promo_pending = 0;
    int full = bg_find_move(BG_SCHAAK, c->net.moves, c->net.n, c->promo_from, c->promo_to, piece);
    if (full >= 0) play_move(c, full);
    bg.dirty = 1;
}

void bg_cancel_promotion(bg_ctrl_t * c) { c->promo_pending = 0; bg.dirty = 1; }

void bg_resign(bg_ctrl_t * c) {
    if (!bg_can_resign(c)) return;
    cancel_search(c);
    c->promo_pending = 0;
    c->net.forfeit = bg_is_local2p() ? c->pos.to_move : bg_my_colour(c);
    apply_state(c);
    bg_app_save();
    if (bg_network_mode()) publish();
}

static void pass_turn(bg_ctrl_t * c) {
    if (!bg_must_pass(c)) return;
    c->autopass_at = 0;
    play_move(c, BG_PASS);
}

void bg_tap_reversi(bg_ctrl_t * c, int sq) {
    clear_hint(c);
    bg.dirty = 1;
    if (!bg_my_turn(c) || c->game != BG_REVERSI) return;
    if (bg_must_pass(c) || sq == BG_PASS) { pass_turn(c); return; }
    if (sq < 0 || sq >= 64) return;
    int legal[64];
    int n = bg_reversi_moves(c->pos.board, c->pos.to_move, legal);
    for (int i = 0; i < n; i++)
        if (legal[i] == sq) { play_move(c, sq); return; }
}

void bg_tap_column(bg_ctrl_t * c, int col) {
    clear_hint(c);
    bg.dirty = 1;
    if (!bg_my_turn(c) || c->game != BG_VIER) return;
    if (bg_vier_drop_row(c->pos.board, col) < 0) return;
    play_move(c, col);
}

/* takes back the last own move (and Toon's reply); only off the network */
void bg_undo(bg_ctrl_t * c) {
    if (!bg_can_undo(c)) return;
    cancel_search(c);
    clear_hint(c);
    if (bg_is_local2p()) {
        c->net.n--;
    } else {
        bg_pos_t r;
        int mine = bg_my_colour(c);
        do {
            c->net.n--;
            bg_replay(c->game, c->net.moves, c->net.n, &r);
        } while (c->net.n > 0 && r.valid && r.to_move != mine);
    }
    c->net.last_move_ts = bg_wall_ms();
    c->net.forfeit = 0;
    apply_state(c);
    bg_app_save();
    /* back at the start with Toon to open: let it (the QML app stood still here) */
    if (!bg_is_local2p() && c->state == BG_RUNNING && c->pos.to_move != bg_my_colour(c)) start_computer_move(c);
}

void bg_request_hint(bg_ctrl_t * c) {
    if (!bg_can_hint(c)) return;
    clear_hint(c);
    ai_job(K_HINT, c, BG_LEVEL_HARD, c->hint_seq);
}

/* marks the piece / field / column a move touches, on the position before it */
static void set_pending_indicators(bg_ctrl_t * c, int move) {
    if (c->game == BG_SCHAAK || c->game == BG_DAMMEN) {
        c->pending_from = bg_move_from(c->game, move);
        c->pending_to = bg_move_to(c->game, move);
    } else if (c->game == BG_VIER) {
        int row = bg_vier_drop_row(c->pos.board, move);
        c->pending_cell = row >= 0 ? row * 7 + move : -1;
    } else {
        c->pending_cell = move < 64 ? move : -1;
    }
    bg.dirty = 1;
}

static void reveal_and_play(bg_ctrl_t * c, int move) {
    set_pending_indicators(c, move);
    c->pending_move = move;
    c->reveal_at = mono() + 1500;
}

static void start_computer_move(bg_ctrl_t * c) {
    c->thinking = 1;
    c->search_seq++;
    ai_job(K_MOVE, c, c->level, c->search_seq);
    bg.dirty = 1;
}

void bg_cycle_level(bg_ctrl_t * c)  { c->level = c->level >= 3 ? 1 : c->level + 1; bg_app_save(); bg.dirty = 1; }
void bg_toggle_starter(bg_ctrl_t * c) { c->human_starts = !c->human_starts; bg_app_save(); bg.dirty = 1; }

void bg_cycle_turn_time(bg_ctrl_t * c) {
    static const int choices[] = { 0, 30, 60, 120, 300, 600 };
    int i = 0;
    while (i < 6 && choices[i] != c->turn_seconds) i++;
    c->turn_seconds = choices[(i + 1) % 6];
    bg_app_save();
    bg.dirty = 1;
}

void bg_reset_score(bg_ctrl_t * c) {
    if (bg_network_mode()) c->net_wins = c->net_losses = c->net_draws = 0;
    else c->wins = c->losses = c->draws = 0;
    bg_app_save();
    bg.dirty = 1;
}

/* the update adds exactly one move, made by the opponent: that move (to show
 * first), else -1 (a new game, several moves to catch up on, a seat ...) */
static int opponent_move_to_reveal(const bg_ctrl_t * c, const bg_game_t * next) {
    int mine = bg_my_colour(c);
    if (bg_is_local2p() || mine == 0) return -1;
    if (!c->net.id[0] || strcmp(next->id, c->net.id)) return -1;
    if (c->pos.to_move == mine) return -1;
    if (!bg_extends_moves(next, &c->net)) return -1;
    if (next->n - c->net.n != 1) return -1;
    return next->moves[c->net.n];
}

static bg_game_t s_tmp_merged, s_tmp_remote;

/* merges a state from the other side; 1 when something changed */
static int accept_remote(bg_ctrl_t * c, const bg_game_t * remote) {
    if (!remote) return 0;
    bg_game_t * merged = &s_tmp_merged;
    if (!bg_merge(&c->net, remote, merged)) return 0;
    bg_pos_t check;
    if (!bg_replay(c->game, merged->moves, merged->n, &check)) return 0;
    if (bg_network_mode() && strcmp(merged->host.id, bg.player_id) && !merged->guest.id[0]) {
        merged->guest = me();                    /* a free seat in someone else's game: take it */
        merged->last_move_ts = bg_wall_ms();
    }
    if (c->has_pending_net && bg_same_state(&c->pending_net, merged)) return 0;
    int reveal = opponent_move_to_reveal(c, merged);
    if (reveal >= 0) {
        c->pending_net = *merged;
        c->has_pending_net = 1;
        set_pending_indicators(c, reveal);
        c->reveal_at = mono() + 1500;
    } else {
        c->net = *merged;
        apply_state(c);
    }
    return 1;
}

static int ahead_of(const bg_ctrl_t * c, const bg_game_t * remote_or_null) {
    if (c->has_pending_net) return 0;
    return c->net.id[0] && !bg_same_state(&c->net, remote_or_null);
}

static void rename_player(bg_ctrl_t * c, const bg_player_t * p) {
    if (!c->net.id[0] || bg_my_colour(c) == 0) return;
    if (!strcmp(c->net.host.id, p->id)) c->net.host = *p;
    else if (!strcmp(c->net.guest.id, p->id)) c->net.guest = *p;
}

static void clear_game(bg_ctrl_t * c) {
    cancel_search(c);
    c->replay_step = -1;
    bg_empty_game(c->game, &c->net);
    apply_state(c);
}

static void ctrl_init(bg_ctrl_t * c, int g) {
    memset(c, 0, sizeof *c);
    c->game = g;
    c->level = 2;
    c->human_starts = 1;
    c->replay_step = -1;
    c->time_left = -1;
    c->pending_move = -1;
    c->selected = -1;
    clear_hint(c);
    clear_pending(c);
    bg_empty_game(g, &c->net);
}

/* ======================================================================== */
/* settings file                                                            */
/* ======================================================================== */

typedef struct { char * b; size_t len, cap; int fail; } sbuf_t;

static void sb_add(sbuf_t * s, const char * fmt, ...) {
    if (s->fail) return;
    for (;;) {
        va_list ap;
        va_start(ap, fmt);
        int w = vsnprintf(s->b + s->len, s->cap - s->len, fmt, ap);
        va_end(ap);
        if (w < 0) { s->fail = 1; return; }
        if (s->len + (size_t)w < s->cap) { s->len += (size_t)w; return; }
        size_t nc = s->cap * 2 + (size_t)w;
        char * nb = realloc(s->b, nc);
        if (!nb) { s->fail = 1; return; }
        s->b = nb;
        s->cap = nc;
    }
}

void bg_app_save(void) {
    sbuf_t s = { malloc(16384), 0, 16384, 0 };
    if (!s.b) return;
    char name[80], id[80], peer[140], server[330], room[90];
    bg_json_escape(bg.player_name, name, sizeof name);
    bg_json_escape(bg.player_id, id, sizeof id);
    bg_json_escape(bg.peer, peer, sizeof peer);
    bg_json_escape(bg_effective_server(), server, sizeof server);
    bg_json_escape(bg.room, room, sizeof room);
    sb_add(&s, "{\"opponentMode\":%d,\"playerId\":\"%s\",\"playerName\":\"%s\",\"peerAddress\":\"%s\","
               "\"serverUrl\":\"%s\",\"roomName\":\"%s\",\"currentGame\":\"%s\",\"games\":{",
           bg.mode, id, name, peer, server, room, bg_game_key(bg.current));
    char * gj = malloc(8192);
    for (int g = 0; g < BG_NGAMES; g++) {
        bg_ctrl_t * c = &bg.ctrl[g];
        char sid[100];
        bg_json_escape(c->scored_id, sid, sizeof sid);
        sb_add(&s, "%s\"%s\":{\"level\":%d,\"humanStarts\":%s,\"turnSeconds\":%d,\"wins\":%d,\"losses\":%d,\"draws\":%d,"
                   "\"netWins\":%d,\"netLosses\":%d,\"netDraws\":%d,\"scoredGameId\":\"%s\",\"netGame\":",
               g ? "," : "", bg_game_key(g), c->level, c->human_starts ? "true" : "false", c->turn_seconds,
               c->wins, c->losses, c->draws, c->net_wins, c->net_losses, c->net_draws, sid);
        if (c->net.id[0] && gj && bg_game_to_json(&c->net, gj, 8192) > 0) sb_add(&s, "%s}", gj);
        else sb_add(&s, "null}");
    }
    free(gj);
    sb_add(&s, "}}\n");
    if (!s.fail) {
        const char * path = bg_settings_path();
        char dir[256], tmp[300];
        scopy(dir, sizeof dir, path);
        char * sl = strrchr(dir, '/');
        if (sl) { *sl = 0; mkdir(dir, 0755); }
        snprintf(tmp, sizeof tmp, "%s.tmp", path);
        FILE * f = fopen(tmp, "w");
        if (f) {
            size_t w = fwrite(s.b, 1, s.len, f);
            int ok = w == s.len && fflush(f) == 0;
            ok = (fclose(f) == 0) && ok;
            if (ok) rename(tmp, path); else unlink(tmp);
        }
    }
    free(s.b);
}

static char * read_file(const char * path) {
    FILE * f = fopen(path, "r");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > 4 * 1024 * 1024) { fclose(f); return NULL; }
    char * b = malloc((size_t)n + 1);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    if (b) b[n] = 0;
    fclose(f);
    return b;
}

static int jint(const char * j, const char * key, int * out) {
    double d;
    if (!mj_find(j, key, NULL) || !mj_num(j, key, &d)) return 0;
    *out = (int)d;
    return 1;
}

static void load_settings(void) {
    char * j = read_file(bg_settings_path());
    if (!j) return;
    int v;
    char b[200];
    const char * p;
    if ((p = mj_find(j, "opponentMode", NULL)) && *p >= '0' && *p <= '3') bg.mode = *p - '0';
    if ((p = mj_find(j, "playerId", NULL)) && *p == '"') { mj_str(j, "playerId", b, sizeof b); scopy(bg.player_id, sizeof bg.player_id, b); }
    if ((p = mj_find(j, "playerName", NULL)) && *p == '"' && mj_str(j, "playerName", b, sizeof b) && b[0]) scopy(bg.player_name, sizeof bg.player_name, b);
    if ((p = mj_find(j, "peerAddress", NULL)) && *p == '"') { mj_str(j, "peerAddress", b, sizeof b); scopy(bg.peer, sizeof bg.peer, b); }
    if ((p = mj_find(j, "serverUrl", NULL)) && *p == '"' && mj_str(j, "serverUrl", b, sizeof b)) {
        char * t = b;
        while (*t == ' ') t++;
        scopy(bg.server, sizeof bg.server, t[0] ? t : BG_DEFAULT_SERVER);
    }
    if ((p = mj_find(j, "roomName", NULL)) && *p == '"' && mj_str(j, "roomName", b, sizeof b) && b[0]) scopy(bg.room, sizeof bg.room, b);
    if ((p = mj_find(j, "currentGame", NULL)) && *p == '"' && mj_str(j, "currentGame", b, sizeof b)) {
        int g = bg_game_from_key(b);
        if (g >= 0) bg.current = g;
    }
    for (int g = 0; g < BG_NGAMES; g++) {
        char path[40];
        snprintf(path, sizeof path, "games.%s", bg_game_key(g));
        const char * s = mj_find(j, path, NULL);
        if (!s || *s != '{') continue;
        bg_ctrl_t * c = &bg.ctrl[g];
        if (jint(s, "level", &v) && v >= 1 && v <= 3) c->level = v;
        if ((p = mj_find(s, "humanStarts", NULL)) && (!strncmp(p, "true", 4) || !strncmp(p, "false", 5))) c->human_starts = *p == 't';
        double d;
        if ((p = mj_find(s, "turnSeconds", NULL)) && mj_num(s, "turnSeconds", &d)) c->turn_seconds = bg_clean_turn_seconds(d);
        if (jint(s, "wins", &v)) c->wins = v;
        if (jint(s, "losses", &v)) c->losses = v;
        if (jint(s, "draws", &v)) c->draws = v;
        if (jint(s, "netWins", &v)) c->net_wins = v;
        if (jint(s, "netLosses", &v)) c->net_losses = v;
        if (jint(s, "netDraws", &v)) c->net_draws = v;
        if ((p = mj_find(s, "scoredGameId", NULL)) && *p == '"') { mj_str(s, "scoredGameId", b, sizeof b); scopy(c->scored_id, sizeof c->scored_id, b); }
        const char * ng = mj_find(s, "netGame", NULL);
        bg_game_t * saved = &s_tmp_remote;
        bg_pos_t chk;
        if (ng && *ng == '{' && bg_game_parse(ng, saved) && saved->game == g && bg_replay(g, saved->moves, saved->n, &chk))
            c->net = *saved;
    }
    free(j);
}

/* ======================================================================== */
/* network                                                                  */
/* ======================================================================== */

static void request(const char * method, const char * url, const char * body, int game) {
    int64_t now = mono();
    int is_poll = !strcmp(method, "GET");
    if (is_poll && bg.req_busy && now - bg.req_started < 10000) return;
    if (bg.req_busy) ++bg.req_seq;              /* its answer is ignored */
    bg.req_busy = 1;
    bg.req_started = now;
    bg.req_is_publish = !is_poll;
    http_job(is_poll ? K_POLL : K_PUBLISH, ++bg.req_seq, game, method, url, body, NULL);
}

static void room_url(char * out, size_t n, int game) {
    char room[120], pid[120], q[300];
    bg_url_encode(bg.room, room, sizeof room);
    bg_url_encode(bg.player_id, pid, sizeof pid);
    snprintf(q, sizeof q, "room=%s&game=%s&player=%s", room, bg_game_key(game), pid);
    server_url(out, n, q);
}

static void remote_name(char * out, size_t n) {
    snprintf(out, n, "%s", bg.mode == BG_MODE_PEER ? bg.peer : "de server");
}

/* makes our current game visible to the other side */
static void publish(void) {
    if (!bg_network_mode()) return;
    bg_ctrl_t * c = &bg.ctrl[bg.current];
    if (!c->net.id[0] && bg.mode == BG_MODE_SERVER) return;
    char * body = malloc(8192);
    if (!body) return;
    if (bg_game_to_json(&c->net, body, 8192) < 0) { free(body); return; }
    if (bg.mode == BG_MODE_PEER) {
        /* lighttpd serves /qmf/www: the other Toon fetches http://<us>/boardgames-<game>.json */
        char path[300], tmp[310];
        snprintf(path, sizeof path, "%s/boardgames-%s.json", www_dir(), bg_game_key(c->game));
        snprintf(tmp, sizeof tmp, "%s.tmp", path);
        FILE * f = fopen(tmp, "w");
        if (f) {
            fputs(body, f);
            if (fclose(f) == 0) rename(tmp, path); else unlink(tmp);
        }
    } else {
        char url[600];
        room_url(url, sizeof url, c->game);
        request("POST", url, body, c->game);
    }
    free(body);
}

static void poll_game(void) {
    if (!bg_network_mode() || !bg_net_configured()) return;
    char url[600];
    if (bg.mode == BG_MODE_PEER) {
        snprintf(url, sizeof url, "http://%s/boardgames-%s.json?t=%lld", bg.peer, bg_game_key(bg.current), (long long)bg_wall_ms());
    } else {
        char base[560];
        room_url(base, sizeof base, bg.current);
        snprintf(url, sizeof url, "%s&t=%lld", base, (long long)bg_wall_ms());
    }
    request("GET", url, NULL, bg.current);
}

void bg_poll_now(void) {
    bg.next_poll = mono() + (bg.screen_visible ? 2000 : 15000);
    poll_game();
}

static void request_failed(int was_publish) {
    bg.req_failures++;
    char rn[80], t[120];
    remote_name(rn, sizeof rn);
    if (bg.req_failures >= 3) { snprintf(t, sizeof t, "Geen verbinding met %s", rn); set_net_status(t, 3); }
    else set_net_status("Verbinding traag, opnieuw proberen...", 2);
    if (was_publish && bg.mode == BG_MODE_SERVER) bg.publish_retry_at = mono() + 1000;
}

static void update_waiting_state(const char * resp) {
    const char * rw = mj_find(resp, "roomWaiting", NULL);
    const char * sw = mj_find(resp, "serverWaiting", NULL);
    char b[64];
    if (rw && *rw == '{') {
        for (int g = 0; g < BG_NGAMES; g++) {
            char path[64], hid[40] = "", hname[40] = "";
            snprintf(path, sizeof path, "%s.host.id", bg_game_key(g));
            if (!mj_str(rw, path, hid, sizeof hid) || !hid[0] || !strcmp(hid, bg.player_id)) continue;
            snprintf(path, sizeof path, "%s.host.name", bg_game_key(g));
            mj_str(rw, path, hname, sizeof hname);
            bg.waiting_game = g;
            scopy(bg.waiting_host, sizeof bg.waiting_host, hname[0] ? hname : "Tegenstander");
            scopy(bg.waiting_room, sizeof bg.waiting_room, bg.room);
            scopy(bg.waiting_type, sizeof bg.waiting_type, "room");
            return;
        }
    }
    if (sw && *sw == '{' && !bg_is_random_room()) {
        for (int g = 0; g < BG_NGAMES; g++) {
            char path[64], hid[40] = "", hname[40] = "", room[40] = "";
            snprintf(path, sizeof path, "%s.host.id", bg_game_key(g));
            mj_str(sw, path, hid, sizeof hid);
            snprintf(path, sizeof path, "%s.room", bg_game_key(g));
            if (!mj_find(sw, path, NULL) || !mj_str(sw, path, room, sizeof room) || !room[0]) continue;
            if (!strcmp(hid, bg.player_id)) continue;
            snprintf(path, sizeof path, "%s.host.name", bg_game_key(g));
            mj_str(sw, path, hname, sizeof hname);
            bg.waiting_game = g;
            scopy(bg.waiting_host, sizeof bg.waiting_host, hname[0] ? hname : "Tegenstander");
            scopy(bg.waiting_room, sizeof bg.waiting_room, room);
            scopy(bg.waiting_type, sizeof bg.waiting_type, "server");
            return;
        }
    }
    (void)b;
    bg.waiting_game = -1;
    bg.waiting_host[0] = bg.waiting_room[0] = bg.waiting_type[0] = 0;
}

static void ask_choice(const char * kind, const char * title, const char * msg, const char * yes, const char * no) {
    scopy(bg.pending_choice, sizeof bg.pending_choice, kind);
    scopy(bg.ev.choice_title, sizeof bg.ev.choice_title, title);
    scopy(bg.ev.choice_msg, sizeof bg.ev.choice_msg, msg);
    scopy(bg.ev.choice_yes, sizeof bg.ev.choice_yes, yes);
    scopy(bg.ev.choice_no, sizeof bg.ev.choice_no, no);
    bg.ev.choice = 1;
    bg.dirty = 1;
}

/* right after "Nieuw spel" in a named room: someone here already waits for another game */
static void maybe_offer_join(void) {
    if (strcmp(bg.waiting_type, "room") || bg.waiting_game < 0 || bg_opponent_joined(&bg.ctrl[bg.current])) return;
    char msg[200], no[48];
    snprintf(msg, sizeof msg, "%s wacht op %s. Meedoen?", bg.waiting_host, bg_game_title(bg.waiting_game));
    snprintf(no, sizeof no, "Toch %s starten", bg_game_title(bg.current));
    ask_choice("join", "Iemand wacht al", msg, "Meedoen", no);
}

static void handle_remote(const char * resp, int is_poll) {
    bg_ctrl_t * c = &bg.ctrl[bg.current];
    bg_game_t * remote = &s_tmp_remote;
    int ok = bg_game_parse(resp, remote) && remote->game == c->game;
    if (!ok || !accept_remote(c, remote)) {
        /* the server has less than we have (a publish that got lost): send ours again */
        if (is_poll && bg.mode == BG_MODE_SERVER && ahead_of(c, ok ? remote : NULL)) publish();
        return;
    }
    bg_app_save();
    publish();
}

static void on_game_answer(bg_result_t * r) {
    if (r->seq != bg.req_seq) return;          /* superseded */
    int was_publish = bg.req_is_publish;
    bg.req_busy = 0;
    if (r->game != bg.current) return;         /* the user switched games meanwhile */
    if (r->status == 404 && bg.mode == BG_MODE_PEER) {
        set_net_status("De andere Toon heeft nog geen spel gepubliceerd", 2);
        return;
    }
    if (r->status != 200 || !r->body) { request_failed(was_publish); return; }
    bg.req_failures = 0;
    bg.publish_retry_at = 0;
    set_net_status("", 0);
    update_waiting_state(r->body);
    handle_remote(r->body, r->kind == K_POLL);
    if (bg.prompt_game >= 0 && r->game == bg.prompt_game) {
        bg.prompt_game = -1;
        maybe_offer_join();
    }
    bg.dirty = 1;
}

static void match_url(char * out, size_t n, int game, const char * target) {
    char pid[120], name[120], room[120], q[600], tg[120] = "";
    bg_url_encode(bg.player_id, pid, sizeof pid);
    bg_url_encode(bg.player_name, name, sizeof name);
    bg_url_encode(bg.room, room, sizeof room);
    if (target) { char t[100]; bg_url_encode(target, t, sizeof t); snprintf(tg, sizeof tg, "&target=%s", t); }
    snprintf(q, sizeof q, "action=match&game=%s&player=%s&name=%s&room=%s%s&t=%lld",
             bg_game_key(game), pid, name, room, tg, (long long)bg_wall_ms());
    server_url(out, n, q);
}

static void cancel_hosted_game(const char * room, int game) {
    if (bg.mode != BG_MODE_SERVER) return;
    char pid[120], r[120], q[400], url[600];
    bg_url_encode(bg.player_id, pid, sizeof pid);
    bg_url_encode(room, r, sizeof r);
    snprintf(q, sizeof q, "action=cancel&player=%s&room=%s&game=%s", pid, r, bg_game_key(game));
    server_url(url, sizeof url, q);
    http_job(K_FIRE, 0, game, "GET", url, NULL, NULL);
}

static void find_random_room(int game) {
    if (bg.mode != BG_MODE_SERVER) bg_set_mode(BG_MODE_SERVER);
    if (game < 0) game = bg.current;
    if (game != bg.current) { bg.current = game; bg_app_save(); }
    bg_ctrl_t * lone = &bg.ctrl[game];
    if (!bg_is_random_room() && lone->net.id[0] && !strcmp(lone->net.host.id, bg.player_id) && !bg_opponent_joined(lone))
        cancel_hosted_game(bg.room, game);
    bg.matchmaking_busy = 1;
    set_net_status("Tegenstander zoeken...", 2);
    char url[700];
    match_url(url, sizeof url, game, NULL);
    http_job(K_MATCH, 0, game, "GET", url, NULL, NULL);
}

void bg_find_random_room(int game) { find_random_room(game); }

static void on_match_answer(bg_result_t * r) {
    bg.matchmaking_busy = 0;
    int game = r->game;
    char rn[80], t[160], room[40] = "", role[16] = "", opp[40] = "";
    if (r->status != 200 || !r->body) {
        remote_name(rn, sizeof rn);
        snprintf(t, sizeof t, "Geen verbinding met %s", rn);
        set_net_status(t, 3);
        return;
    }
    mj_str(r->body, "room", room, sizeof room);
    if (!room[0]) { set_net_status("Kon geen kamer vinden", 3); return; }
    mj_str(r->body, "role", role, sizeof role);
    mj_str(r->body, "opponent", opp, sizeof opp);
    bg_ctrl_t * c = &bg.ctrl[game];
    if (!strcmp(role, "host")) {
        set_net_status("", 0);
        int same_room = !strcmp(room, bg.room);
        bg_set_room(room);
        if (!same_room || !c->net.id[0] || strcmp(c->net.host.id, bg.player_id) || bg_opponent_joined(c)) create_game(c);
        else bg_poll_now();
    } else {
        if (opp[0]) snprintf(t, sizeof t, "Gekoppeld met %s", opp); else snprintf(t, sizeof t, "Tegenstander gevonden!");
        set_net_status(t, 1);
        bg_set_room(room);
        clear_game(c);
        bg_poll_now();
    }
    if (bg.screen_visible != 2 || bg.current != game) bg_open_game(game);
}

void bg_refresh_strangers(void) {
    if (bg.mode != BG_MODE_SERVER) return;
    char pid[120], q[300], url[600];
    bg_url_encode(bg.player_id, pid, sizeof pid);
    snprintf(q, sizeof q, "action=list&player=%s&t=%lld", pid, (long long)bg_wall_ms());
    server_url(url, sizeof url, q);
    http_job(K_LIST, 0, -1, "GET", url, NULL, NULL);
}

static void on_list_answer(bg_result_t * r) {
    if (r->status != 200 || !r->body || r->body[0] != '{') return;
    int count = 0;
    for (int g = 0; g < BG_NGAMES; g++) {
        bg.n_strangers[g] = 0;
        for (int i = 0; i < BG_MAX_STRANGERS; i++) {
            char path[64], room[40] = "", host[40] = "";
            snprintf(path, sizeof path, "%s[%d].room", bg_game_key(g), i);
            if (!mj_find(r->body, path, NULL)) break;
            mj_str(r->body, path, room, sizeof room);
            snprintf(path, sizeof path, "%s[%d].host", bg_game_key(g), i);
            mj_str(r->body, path, host, sizeof host);
            scopy(bg.strangers[g][i].room, sizeof bg.strangers[g][i].room, room);
            scopy(bg.strangers[g][i].host, sizeof bg.strangers[g][i].host, host);
            bg.n_strangers[g]++;
        }
        /* the count includes players beyond the ones kept */
        for (int i = bg.n_strangers[g]; ; i++) {
            char path[64];
            snprintf(path, sizeof path, "%s[%d]", bg_game_key(g), i);
            if (!mj_find(r->body, path, NULL)) { count += i; break; }
        }
    }
    bg.stranger_count = count;
    bg.strangers_loaded = 1;
    bg.dirty = 1;
}

/* "Meedoen" on a menu card: take exactly that player's seat */
void bg_join_stranger(int game, const char * room) {
    if (bg.joining_stranger || game < 0 || game >= BG_NGAMES || strncmp(room, "rnd_", 4)) return;
    bg_ctrl_t * own = &bg.ctrl[bg.current];
    if (own->net.id[0] && !strcmp(own->net.host.id, bg.player_id) && !bg_opponent_joined(own)
        && !(own->game == game && !strcmp(bg.room, room))) {
        cancel_hosted_game(bg.room, own->game);
        clear_game(own);
    }
    bg.joining_stranger = 1;
    set_net_status("Meedoen...", 2);
    char url[700];
    match_url(url, sizeof url, game, room);
    http_job(K_JOIN, 0, game, "GET", url, NULL, room);
}

static void on_join_answer(bg_result_t * r) {
    bg.joining_stranger = 0;
    char rn[80], t[160], status[16] = "", room[40] = "", opp[40] = "";
    if (r->status != 200 || !r->body || r->body[0] != '{') {
        remote_name(rn, sizeof rn);
        snprintf(t, sizeof t, "Geen verbinding met %s", rn);
        set_net_status(t, 3);
        return;
    }
    mj_str(r->body, "status", status, sizeof status);
    if (strcmp(status, "matched")) {
        set_net_status("Die speler is al weg of speelt al", 2);
        bg_refresh_strangers();
        return;
    }
    mj_str(r->body, "room", room, sizeof room);
    mj_str(r->body, "opponent", opp, sizeof opp);
    int game = r->game;
    if (game != bg.current) bg.current = game;
    bg_set_room(room);
    bg_app_save();
    clear_game(&bg.ctrl[game]);
    if (opp[0]) snprintf(t, sizeof t, "Gekoppeld met %s", opp); else snprintf(t, sizeof t, "Tegenstander gevonden!");
    set_net_status(t, 1);
    bg_open_game(game);
    bg_poll_now();
    bg_refresh_strangers();
}

void bg_join_waiting_game(void) {
    if (bg.waiting_game < 0) return;
    int target = bg.waiting_game;
    bg_ctrl_t * own = &bg.ctrl[bg.current];
    if (own->game != target && own->net.id[0] && !strcmp(own->net.host.id, bg.player_id) && !bg_opponent_joined(own)) {
        cancel_hosted_game(bg.room, own->game);
        clear_game(own);
    }
    if (!strcmp(bg.waiting_type, "server") && bg.waiting_room[0]) {
        char room[40];
        scopy(room, sizeof room, bg.waiting_room);
        bg_set_room(room);
    }
    clear_game(&bg.ctrl[target]);
    bg_open_game(target);
    bg_poll_now();
}

void bg_choice_answer(int yes) {
    char choice[12];
    scopy(choice, sizeof choice, bg.pending_choice);
    bg.pending_choice[0] = 0;
    bg.ev.choice = 0;
    if (!yes) return;
    if (!strcmp(choice, "join")) bg_join_waiting_game();
    else if (!strcmp(choice, "escalate")) find_random_room(bg.current);
}

/* waiting alone in a named room for a minute: offer the server pool, once per game */
static int waiting_alone(void) {
    bg_ctrl_t * c = &bg.ctrl[bg.current];
    return bg_network_mode() && bg.mode == BG_MODE_SERVER && !bg_is_random_room()
        && c->net.id[0] && !strcmp(c->net.host.id, bg.player_id) && !bg_opponent_joined(c) && c->state == BG_RUNNING;
}

static void offer_escalation(void) {
    if (!waiting_alone()) return;
    scopy(bg.escalated_id, sizeof bg.escalated_id, bg.ctrl[bg.current].net.id);
    char msg[200];
    snprintf(msg, sizeof msg, "Er is nog niemand in kamer %s voor %s. Ook een onbekende tegenstander zoeken?",
             bg.room, bg_game_title(bg.current));
    ask_choice("escalate", "Niemand hier", msg, "Zoeken", "Nee, wachten");
}

/* ======================================================================== */
/* the app                                                                  */
/* ======================================================================== */

void bg_open_game(int game) {
    if (game < 0 || game >= BG_NGAMES) return;
    if (game != bg.current) {
        bg.current = game;
        set_net_status("", 0);
        bg_app_save();
        if (bg_network_mode()) bg_poll_now();
    }
    bg.ev.open_game = game;
    bg.dirty = 1;
}

void bg_set_mode(int mode) {
    if (mode == bg.mode || mode < 0 || mode > BG_MODE_LOCAL) return;
    set_net_status("", 0);
    bg.mode = mode;
    for (int g = 0; g < BG_NGAMES; g++) clear_game(&bg.ctrl[g]);
    if (bg_network_mode()) {
        bg_app_save();
        publish();
        bg_poll_now();
    } else {
        for (int g = 0; g < BG_NGAMES; g++) bg_new_game_pressed(&bg.ctrl[g]);
    }
    bg.dirty = 1;
}

void bg_cycle_mode(void) { bg_set_mode(bg.mode >= BG_MODE_LOCAL ? BG_MODE_COMPUTER : bg.mode + 1); }

void bg_mobile_url(int game, char * out, size_t n) {
    char base[200], room[120];
    scopy(base, sizeof base, bg_effective_server());
    size_t l = strlen(base);
    if (l && base[l - 1] == '/') base[--l] = 0;
    if (l >= 4 && !strcmp(base + l - 4, "/api")) base[l - 4] = 0;
    bg_url_encode(bg.room[0] ? bg.room : "toon", room, sizeof room);
    snprintf(out, n, "%s/#%s/%s", base, room, bg_game_key(game >= 0 ? game : bg.current));
}

void bg_play_on_mobile(int game, char * url, size_t n) {
    if (game < 0) game = bg.current;
    int switched = game != bg.current;
    if (switched) { bg.current = game; set_net_status("", 0); }
    if (bg.mode != BG_MODE_SERVER) bg_set_mode(BG_MODE_SERVER);
    bg_ctrl_t * c = &bg.ctrl[game];
    if (!c->net.id[0]) create_game(c);
    else if (switched) { bg_app_save(); bg_poll_now(); }
    bg_mobile_url(game, url, n);
}

void bg_set_player_name(const char * name) {
    char clean[64];
    size_t o = 0;
    for (const char * p = name; *p && o < 20; p++)
        if (*p != '\r' && *p != '\n' && *p != '"' && *p != '\\') clean[o++] = *p;
    clean[o] = 0;
    /* do not end inside a UTF-8 character */
    while (o > 0 && ((unsigned char)clean[o - 1] & 0xC0) == 0xC0) clean[--o] = 0;
    if (!clean[0] || !strcmp(clean, bg.player_name)) return;
    scopy(bg.player_name, sizeof bg.player_name, clean);
    bg_player_t p = me();
    for (int g = 0; g < BG_NGAMES; g++) rename_player(&bg.ctrl[g], &p);
    bg_app_save();
    if (bg_network_mode()) publish();
    bg.dirty = 1;
}

void bg_set_peer(const char * addr) {
    char b[200];
    const char * p = addr;
    while (*p == ' ') p++;
    if (!strncmp(p, "http://", 7)) p += 7; else if (!strncmp(p, "https://", 8)) p += 8;
    size_t o = 0;
    for (; *p && *p != '/' && o + 1 < sizeof b; p++) if (*p != ' ' && *p != '\t') b[o++] = *p;
    b[o] = 0;
    scopy(bg.peer, sizeof bg.peer, b);
    set_net_status("", 0);
    bg_app_save();
    if (bg_network_mode()) bg_poll_now();
}

void bg_set_server(const char * url) {
    char b[200];
    size_t o = 0;
    for (const char * p = url; *p && o + 1 < sizeof b; p++) if (*p != ' ' && *p != '\t' && *p != '\n') b[o++] = *p;
    b[o] = 0;
    if (!b[0]) scopy(bg.server, sizeof bg.server, BG_DEFAULT_SERVER);
    else if (strncmp(b, "http://", 7) && strncmp(b, "https://", 8)) snprintf(bg.server, sizeof bg.server, "http://%.150s", b);
    else scopy(bg.server, sizeof bg.server, b);
    set_net_status("", 0);
    bg_app_save();
    if (bg_network_mode()) bg_poll_now();
}

void bg_set_room(const char * room) {
    char b[40];
    size_t o = 0;
    for (const char * p = room; *p && o < 32; p++) {
        char ch = *p;
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')
            b[o++] = (ch >= 'A' && ch <= 'Z') ? (char)(ch + 32) : ch;
    }
    b[o] = 0;
    if (!b[0] || !strcmp(b, bg.room)) return;
    scopy(bg.room, sizeof bg.room, b);
    for (int g = 0; g < BG_NGAMES; g++) clear_game(&bg.ctrl[g]);
    bg_app_save();
    if (bg_network_mode()) bg_poll_now();
    bg.dirty = 1;
}

void bg_local_address(char * out, size_t n) {
    out[0] = 0;
    FILE * f = fopen("/proc/net/fib_trie", "r");
    if (!f) return;
    char prev[160] = "", line[160];
    while (fgets(line, sizeof line, f)) {
        if (strstr(line, "/32 host")) {
            int a, b, c, d;
            const char * p = prev;
            while (*p && !(*p >= '0' && *p <= '9')) p++;
            if (sscanf(p, "%d.%d.%d.%d", &a, &b, &c, &d) == 4 && a != 127) {
                snprintf(out, n, "%d.%d.%d.%d", a, b, c, d);
                break;
            }
        }
        scopy(prev, sizeof prev, line);
    }
    fclose(f);
}

static void ctrl_start(bg_ctrl_t * c) {
    apply_state(c);
    if (!bg_network_mode()) {
        if (!c->net.id[0]) bg_new_game_pressed(c);
        else if (!bg_is_local2p() && c->state == BG_RUNNING && c->pos.to_move != bg_my_colour(c)) start_computer_move(c);
    }
}

void bg_app_start(void) {
    if (s_started) return;
    s_started = 1;
    memset(&bg, 0, sizeof bg);
    bg.rng = (uint32_t)bg_wall_ms() ^ (uint32_t)getpid() ^ 0x9E3779B9u;
    srand(bg.rng);
    bg.mode = BG_MODE_COMPUTER;
    scopy(bg.player_name, sizeof bg.player_name, "Speler");
    scopy(bg.server, sizeof bg.server, BG_DEFAULT_SERVER);
    scopy(bg.room, sizeof bg.room, "toon");
    bg.current = BG_VIER;
    bg.waiting_game = -1;
    bg.prompt_game = -1;
    bg.ev.open_game = -1;
    for (int g = 0; g < BG_NGAMES; g++) ctrl_init(&bg.ctrl[g], g);
    load_settings();
    if (!bg.player_id[0]) bg_random_id(bg.player_id, 8, &bg.rng);
    if (!bg.server[0]) scopy(bg.server, sizeof bg.server, BG_DEFAULT_SERVER);
    for (int g = 0; g < BG_NGAMES; g++) ctrl_start(&bg.ctrl[g]);
    bg_app_save();
    if (bg_network_mode()) publish();
}

void bg_app_resume(int visible) {
    bg_app_start();
    int was = bg.screen_visible;
    bg.screen_visible = visible;
    if (was == 0) {
        /* the games paused while the screens were closed: Toon goes on thinking */
        for (int g = 0; g < BG_NGAMES; g++) {
            bg_ctrl_t * c = &bg.ctrl[g];
            if (!bg_network_mode() && !bg_is_local2p() && c->state == BG_RUNNING && !c->thinking
                && c->net.id[0] && c->pos.to_move != bg_my_colour(c) && !bg_replaying(c))
                start_computer_move(c);
        }
        if (bg_network_mode()) bg_poll_now();
        bg.lone_since = 0;
    }
    bg.dirty = 1;
}

void bg_app_suspend(void) {
    for (int g = 0; g < BG_NGAMES; g++) {
        bg_ctrl_t * c = &bg.ctrl[g];
        if (c->has_pending_net) {               /* the opponent's move being shown: keep it */
            c->net = c->pending_net;
            c->has_pending_net = 0;
            apply_state(c);
        }
        cancel_search(c);
        if (bg_replaying(c)) bg_stop_replay(c);
    }
    bg.screen_visible = 0;
    bg.ev.rematch = 0;
    if (bg.ev.choice) { bg.ev.choice = 0; bg.pending_choice[0] = 0; }
    bg_app_save();
}

static void on_ai_answer(bg_result_t * r) {
    bg_ctrl_t * c = &bg.ctrl[r->game];
    if (r->kind == K_HINT) {
        if (r->seq != c->hint_seq || r->n != c->net.n || !bg_can_hint(c) || r->move < 0) return;
        if (c->game == BG_SCHAAK || c->game == BG_DAMMEN) {
            c->hint_from = bg_move_from(c->game, r->move);
            c->hint_to = bg_move_to(c->game, r->move);
        } else if (c->game == BG_VIER) {
            int row = bg_vier_drop_row(c->pos.board, r->move);
            c->hint_to = r->move;
            c->hint_cell = row >= 0 ? row * 7 + r->move : -1;
        } else if (r->move < 64) {
            c->hint_to = c->hint_cell = r->move;
        }
        bg.dirty = 1;
        return;
    }
    if (r->seq != c->search_seq) return;        /* answer to a cancelled search */
    c->thinking = 0;
    bg.dirty = 1;
    if (c->state != BG_RUNNING || c->pos.to_move == bg_my_colour(c) || r->n != c->net.n) return;
    if (r->move >= 0) reveal_and_play(c, r->move);
}

void bg_app_tick(void) {
    int64_t now = mono();
    bg_result_t * r;
    while ((r = pop_result())) {
        switch (r->kind) {
            case K_POLL: case K_PUBLISH: on_game_answer(r); break;
            case K_MATCH: on_match_answer(r); break;
            case K_LIST:  on_list_answer(r); break;
            case K_JOIN:  on_join_answer(r); break;
            case K_MOVE: case K_HINT: if (r->game >= 0 && r->game < BG_NGAMES) on_ai_answer(r); break;
        }
        free(r->body);
        free(r);
    }

    for (int g = 0; g < BG_NGAMES; g++) {
        bg_ctrl_t * c = &bg.ctrl[g];
        /* the opponent's move shown long enough: make it */
        if (c->reveal_at && now >= c->reveal_at) {
            c->reveal_at = 0;
            clear_pending(c);
            if (c->has_pending_net) {
                c->net = c->pending_net;
                c->has_pending_net = 0;
                apply_state(c);
                bg_app_save();
                if (bg_network_mode()) publish();
            } else if (c->pending_move >= 0) {
                int mv = c->pending_move;
                c->pending_move = -1;
                play_move(c, mv);
            }
            bg.dirty = 1;
        }
        /* the clock */
        if (c->state == BG_RUNNING && bg_clock_runs(&c->net) && now >= c->next_clock) {
            c->next_clock = now + 1000;
            if (update_clock(c)) {
                apply_state(c);
                bg_app_save();
                if (bg_network_mode()) publish();
            }
        }
        /* reversi: no move possible, the turn passes by itself */
        if (bg_must_pass(c) && !bg_replaying(c)) {
            if (!c->autopass_at) c->autopass_at = now + 1800;
            else if (now >= c->autopass_at) pass_turn(c);
        } else {
            c->autopass_at = 0;
        }
        /* the rematch question */
        if (c->rematch_at && now >= c->rematch_at) {
            c->rematch_at = 0;
            int mine = bg_my_colour(c);
            if (c->state != BG_RUNNING && c->net.id[0] && !bg_replaying(c) && mine != 0) {
                bg.ev.rematch = 1;
                bg.ev.rematch_game = g;
                bg_status_text(c, bg.ev.rematch_text, sizeof bg.ev.rematch_text);
                bg.ev.rematch_win = (c->state == BG_FIRST_WON && mine == BG_FIRST) || (c->state == BG_SECOND_WON && mine == BG_SECOND);
                bg.ev.rematch_draw = c->state == BG_DRAW;
                bg.dirty = 1;
            }
        }
    }

    if (bg_network_mode() && bg.screen_visible) {
        /* a request that never answers is given up after 6 s */
        if (bg.req_busy && now - bg.req_started > 6500) {
            int was_publish = bg.req_is_publish;
            ++bg.req_seq;
            bg.req_busy = 0;
            request_failed(was_publish);
            if (!was_publish) poll_game();
        }
        if (bg.publish_retry_at && now >= bg.publish_retry_at) { bg.publish_retry_at = 0; publish(); }
        if (bg_net_configured() && now >= bg.next_poll) bg_poll_now();
        /* lonely in a named room for a minute */
        if (waiting_alone() && !bg.pending_choice[0] && strcmp(bg.escalated_id, bg.ctrl[bg.current].net.id)) {
            if (!bg.lone_since) bg.lone_since = now;
            else if (now - bg.lone_since >= 60000) { bg.lone_since = 0; offer_escalation(); }
        } else {
            bg.lone_since = 0;
        }
    }
}
