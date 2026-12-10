/*
 * boardgames_daemon.c - the tile of the Bordspellen app (freetoon-app-boardgames).
 *
 * Shows the game the app was last on and its score on the home tile, and in a
 * network game "Jouw beurt!" as soon as the opponent has moved, also while
 * the app's screens are closed: every 15 s it asks the other Toon or the
 * relay server for the game (read only; the app itself merges and saves).
 *
 * Reads the app's settings file (boardgames.userSettings.json); posts the
 * tile to FreeToon on 127.0.0.1:10081 like the other marketplace apps.
 */
#include "bg_engine.h"
#include "bg_net.h"
#include "minijson.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static volatile int g_running = 1;
static void on_signal(int s) { (void)s; g_running = 0; }

static const char * settings_path(void) {
    const char * e = getenv("BG_SETTINGS");
    return e && e[0] ? e : "/mnt/data/tsc/boardgames.userSettings.json";
}

static const char * state_url(void) {
    const char * e = getenv("BG_STATE_URL");
    return e && e[0] ? e : "http://127.0.0.1:10081/api/v1/marketplace/apps/boardgames/state";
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

typedef struct {
    int  mode, game;
    char player_id[40], peer[80], server[200], room[48];
    int  wins, losses, draws, net_wins, net_losses, net_draws;
    int  have_game;
} conf_t;

static bg_game_t s_local, s_remote, s_merged;

static int jint(const char * j, const char * key) {
    double d;
    return (mj_find(j, key, NULL) && mj_num(j, key, &d)) ? (int)d : 0;
}

static int load(conf_t * c) {
    char * j = read_file(settings_path());
    if (!j) return 0;
    memset(c, 0, sizeof *c);
    c->game = BG_VIER;
    const char * p;
    char b[200];
    if ((p = mj_find(j, "opponentMode", NULL)) && *p >= '0' && *p <= '3') c->mode = *p - '0';
    mj_str(j, "playerId", c->player_id, sizeof c->player_id);
    mj_str(j, "peerAddress", c->peer, sizeof c->peer);
    if (!mj_str(j, "serverUrl", c->server, sizeof c->server) || !c->server[0]) snprintf(c->server, sizeof c->server, "%s", BG_DEFAULT_SERVER);
    if (!mj_str(j, "roomName", c->room, sizeof c->room) || !c->room[0]) snprintf(c->room, sizeof c->room, "toon");
    if (mj_str(j, "currentGame", b, sizeof b) && bg_game_from_key(b) >= 0) c->game = bg_game_from_key(b);
    char path[64];
    snprintf(path, sizeof path, "games.%s", bg_game_key(c->game));
    const char * g = mj_find(j, path, NULL);
    if (g && *g == '{') {
        c->wins = jint(g, "wins"); c->losses = jint(g, "losses"); c->draws = jint(g, "draws");
        c->net_wins = jint(g, "netWins"); c->net_losses = jint(g, "netLosses"); c->net_draws = jint(g, "netDraws");
        const char * ng = mj_find(g, "netGame", NULL);
        c->have_game = ng && *ng == '{' && bg_game_parse(ng, &s_local) && s_local.game == c->game;
    }
    free(j);
    return 1;
}

/* the game as the other side has it, merged with ours (in memory only) */
static const bg_game_t * remote_view(const conf_t * c) {
    if (!c->have_game) return NULL;
    char url[600], * resp = NULL;
    if (c->mode == BG_MODE_PEER) {
        if (!c->peer[0]) return &s_local;
        snprintf(url, sizeof url, "http://%s/boardgames-%s.json?t=%lld", c->peer, bg_game_key(c->game), (long long)bg_wall_ms());
    } else {
        char room[120], pid[120];
        bg_url_encode(c->room, room, sizeof room);
        bg_url_encode(c->player_id, pid, sizeof pid);
        snprintf(url, sizeof url, "%s%sroom=%s&game=%s&player=%s&t=%lld", c->server, strchr(c->server, '?') ? "&" : "?",
                 room, bg_game_key(c->game), pid, (long long)bg_wall_ms());
    }
    int st = bg_http("GET", url, NULL, 6000, &resp);
    const bg_game_t * out = &s_local;
    if (st == 200 && resp && bg_game_parse(resp, &s_remote) && s_remote.game == c->game) {
        bg_pos_t chk;
        if (bg_merge(&s_local, &s_remote, &s_merged) && bg_replay(c->game, s_merged.moves, s_merged.n, &chk))
            out = &s_merged;
    }
    free(resp);
    return out;
}

static int my_turn(const conf_t * c, const bg_game_t * g) {
    if (!g || !g->id[0] || g->forfeit || !g->host.id[0] || !g->guest.id[0]) return 0;
    int mine = bg_colour_of(g, c->player_id);
    if (!mine) return 0;
    bg_pos_t p;
    if (!bg_replay(g->game, g->moves, g->n, &p) || p.state != BG_RUNNING) return 0;
    return p.to_move == mine;
}

static void post(const char * value, const char * sub) {
    char v[200], s[200], body[512], * resp = NULL;
    bg_json_escape(value, v, sizeof v);
    bg_json_escape(sub, s, sizeof s);
    snprintf(body, sizeof body, "{\"value\":\"%s\",\"subtitle\":\"%s\",\"alert\":\"\"}", v, s);
    int st = bg_http("POST", state_url(), body, 3000, &resp);
    free(resp);
    if (st != 200) fprintf(stderr, "[boardgames] tile update: %d\n", st);
}

int main(int argc, char ** argv) {
    (void)argc; (void)argv;
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGPIPE, SIG_IGN);
    fprintf(stderr, "[boardgames] started\n");

    time_t last_mtime = 0;
    int64_t next_net = 0, next_post = 0;
    char last_value[96] = "", last_sub[96] = "";
    conf_t conf;
    int have_conf = 0, net_turn = 0;

    while (g_running) {
        struct stat st;
        int changed = 0;
        if (stat(settings_path(), &st) == 0 && st.st_mtime != last_mtime) {
            last_mtime = st.st_mtime;
            have_conf = load(&conf);
            changed = 1;
            net_turn = 0;
        }
        int64_t now = bg_wall_ms();
        int network = have_conf && (conf.mode == BG_MODE_PEER || conf.mode == BG_MODE_SERVER);
        if (network && (changed || now >= next_net)) {
            next_net = now + 15000;
            net_turn = my_turn(&conf, remote_view(&conf));
        }
        char value[96], sub[96];
        if (!have_conf) {
            snprintf(value, sizeof value, "Bordspellen");
            snprintf(sub, sizeof sub, "Tik om te spelen");
        } else {
            snprintf(value, sizeof value, "%s", network && net_turn ? "Jouw beurt!" : bg_game_title(conf.game));
            if (conf.mode == BG_MODE_LOCAL) snprintf(sub, sizeof sub, "%d - %d - %d", conf.wins, conf.losses, conf.draws);
            else if (network) snprintf(sub, sizeof sub, "Jij %d - Anderen %d - Gelijk %d", conf.net_wins, conf.net_losses, conf.net_draws);
            else snprintf(sub, sizeof sub, "Jij %d - Toon %d - Gelijk %d", conf.wins, conf.losses, conf.draws);
        }
        /* post on a change, and every minute so a restarted FreeToon has it again soon */
        if (strcmp(value, last_value) || strcmp(sub, last_sub) || now >= next_post) {
            post(value, sub);
            snprintf(last_value, sizeof last_value, "%s", value);
            snprintf(last_sub, sizeof last_sub, "%s", sub);
            next_post = now + 60000;
        }
        for (int i = 0; i < 20 && g_running; i++) usleep(100000);
    }
    fprintf(stderr, "[boardgames] stopped\n");
    return 0;
}
