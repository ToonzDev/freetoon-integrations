/*
 * bg_net.c - the exchanged game (boardgames.js) and a small HTTP client.
 */
#include "bg_net.h"
#include "minijson.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

int64_t bg_wall_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static uint32_t xs(uint32_t * s) {
    uint32_t x = *s ? *s : 0x2545F491u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return *s = x;
}

void bg_random_id(char * out, int len, uint32_t * rng) {
    static const char chars[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    for (int i = 0; i < len; i++) out[i] = chars[xs(rng) % 36];
    out[len] = 0;
}

int bg_clean_turn_seconds(double s) {
    if (!isfinite(s) || s <= 0) return 0;
    s = floor(s);
    return s > BG_MAX_TURN_SECONDS ? BG_MAX_TURN_SECONDS : (int)s;
}

void bg_empty_game(int g, bg_game_t * out) {
    memset(out, 0, sizeof *out);
    out->game = g;
    out->host_starts = 1;
}

void bg_new_game(int g, const bg_player_t * host, int host_starts, const bg_player_t * guest,
                 int turn_seconds, int64_t now, uint32_t * rng, bg_game_t * out) {
    bg_empty_game(g, out);
    char rid[5];
    bg_random_id(rid, 4, rng);
    snprintf(out->id, sizeof out->id, "%lld-%s", (long long)now, rid);
    out->ts = now;
    out->host = *host;
    if (guest) out->guest = *guest;
    out->host_starts = host_starts ? 1 : 0;
    out->turn_seconds = bg_clean_turn_seconds(turn_seconds);
    out->last_move_ts = now;
}

/* ---- JSON out ------------------------------------------------------------- */

size_t bg_json_escape(const char * in, char * out, size_t n) {
    size_t o = 0;
    if (!n) return 0;
    for (const unsigned char * p = (const unsigned char *)(in ? in : ""); *p; p++) {
        char tmp[8];
        const char * s = tmp;
        if (*p == '"')       s = "\\\"";
        else if (*p == '\\') s = "\\\\";
        else if (*p == '\n') s = "\\n";
        else if (*p == '\r') s = "\\r";
        else if (*p == '\t') s = "\\t";
        else if (*p < 0x20) snprintf(tmp, sizeof tmp, "\\u%04x", *p);
        else { tmp[0] = (char)*p; tmp[1] = 0; }
        size_t l = strlen(s);
        if (o + l >= n) break;
        memcpy(out + o, s, l);
        o += l;
    }
    out[o] = 0;
    return o;
}

int bg_game_to_json(const bg_game_t * g, char * out, size_t n) {
    char hid[80], hname[80], gid[80], gname[80], id[100];
    bg_json_escape(g->host.id, hid, sizeof hid);
    bg_json_escape(g->host.name, hname, sizeof hname);
    bg_json_escape(g->guest.id, gid, sizeof gid);
    bg_json_escape(g->guest.name, gname, sizeof gname);
    bg_json_escape(g->id, id, sizeof id);
    size_t o = 0;
    int w = snprintf(out, n,
        "{\"v\":%d,\"game\":\"%s\",\"id\":\"%s\",\"ts\":%lld,"
        "\"host\":{\"id\":\"%s\",\"name\":\"%s\"},\"guest\":{\"id\":\"%s\",\"name\":\"%s\"},"
        "\"hostStarts\":%s,\"moves\":",
        BG_PROTOCOL_VERSION, bg_game_key(g->game), id, (long long)g->ts,
        hid, hname, gid, gname, g->host_starts ? "true" : "false");
    if (w < 0 || (size_t)w >= n) return -1;
    o = (size_t)w;
    if (g->game == BG_VIER) {
        if (o + g->n + 3 >= n) return -1;
        out[o++] = '"';
        for (int i = 0; i < g->n; i++) out[o++] = (char)('0' + g->moves[i]);
        out[o++] = '"';
    } else {
        if (o + 2 >= n) return -1;
        out[o++] = '[';
        for (int i = 0; i < g->n; i++) {
            w = snprintf(out + o, n - o, i ? ",%d" : "%d", g->moves[i]);
            if (w < 0 || o + (size_t)w >= n) return -1;
            o += (size_t)w;
        }
        out[o++] = ']';
    }
    w = snprintf(out + o, n - o, ",\"turnSeconds\":%d,\"lastMoveTs\":%lld,\"forfeit\":%d}",
                 g->turn_seconds, (long long)g->last_move_ts, g->forfeit);
    if (w < 0 || o + (size_t)w >= n) return -1;
    return (int)(o + (size_t)w);
}

/* ---- JSON in -------------------------------------------------------------- */

static void scopy(char * dst, size_t n, const char * src) {
    size_t l = strlen(src);
    if (l >= n) l = n - 1;
    memcpy(dst, src, l);
    dst[l] = 0;
}

/* cut a UTF-8 string to at most max bytes without splitting a character */
static void utf8_cut(char * s, size_t max) {
    size_t l = strlen(s);
    if (l <= max) return;
    l = max;
    while (l > 0 && ((unsigned char)s[l] & 0xC0) == 0x80) l--;
    s[l] = 0;
}

static void clean_player(const char * json, const char * key, bg_player_t * p) {
    memset(p, 0, sizeof *p);
    int len = 0;
    const char * v = mj_find(json, key, &len);
    if (!v || *v != '{') return;
    const char * sv = mj_find(v, "id", NULL);
    if (sv && *sv == '"') { char b[256]; mj_str(v, "id", b, sizeof b); utf8_cut(b, 32); scopy(p->id, sizeof p->id, b); }
    sv = mj_find(v, "name", NULL);
    if (sv && *sv == '"') { char b[256]; mj_str(v, "name", b, sizeof b); utf8_cut(b, 32); scopy(p->name, sizeof p->name, b); }
}

static int parse_moves(int game, const char * v, int len, bg_game_t * out) {
    int maxn = bg_max_moves(game), maxm = bg_max_move(game);
    out->n = 0;
    if (game == BG_VIER) {
        if (!v || *v != '"') return 0;
        const char * p = v + 1;
        const char * end = v + len;
        while (p < end && *p != '"') {
            if (*p < '0' || *p > '6' || out->n >= maxn) return 0;
            out->moves[out->n++] = *p - '0';
            p++;
        }
        return p < end && *p == '"';
    }
    if (!v || *v != '[') return 0;
    const char * p = v + 1;
    for (;;) {
        while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t' || *p == ',') p++;
        if (*p == ']') return 1;
        if (!*p) return 0;
        char * e;
        double d = strtod(p, &e);
        if (e == p || !isfinite(d) || d != floor(d) || d < 0 || d > maxm || out->n >= maxn) return 0;
        out->moves[out->n++] = (int)d;
        p = e;
        while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++;
        if (*p != ',' && *p != ']') return 0;
    }
}

static int json_number(const char * json, const char * key, double * out) {
    const char * v = mj_find(json, key, NULL);
    if (!v) return 0;
    if (*v == '"') {                       /* Number("123") */
        char b[64];
        if (!mj_str(json, key, b, sizeof b)) return 0;
        char * e;
        *out = strtod(b, &e);
        while (*e == ' ') e++;
        return e != b && !*e;
    }
    if (*v == 't' || *v == 'f' || *v == 'n' || *v == '{' || *v == '[') {
        if (!strncmp(v, "true", 4))  { *out = 1; return 1; }
        if (!strncmp(v, "false", 5) || !strncmp(v, "null", 4)) { *out = 0; return 1; }
        return 0;
    }
    char * e;
    *out = strtod(v, &e);
    return e != v;
}

int bg_game_parse(const char * json, bg_game_t * out) {
    if (!json) return 0;
    const char * root = json;
    while (*root == ' ' || *root == '\n' || *root == '\r' || *root == '\t') root++;
    if (*root != '{') return 0;
    char key[32];
    const char * v = mj_find(root, "game", NULL);
    if (!v || *v != '"' || !mj_str(root, "game", key, sizeof key)) return 0;
    int game = bg_game_from_key(key);
    if (game < 0) return 0;
    bg_empty_game(game, out);

    v = mj_find(root, "id", NULL);
    char id[128];
    if (!v || *v != '"' || !mj_str(root, "id", id, sizeof id)) return 0;
    if (!id[0] || strlen(id) > 40) return 0;
    scopy(out->id, sizeof out->id, id);

    double ts;
    if (!json_number(root, "ts", &ts) || !isfinite(ts) || ts <= 0) return 0;
    out->ts = (int64_t)ts;

    int len = 0;
    v = mj_find(root, "moves", &len);
    if (!parse_moves(game, v, len, out)) return 0;

    double lm;
    if (!json_number(root, "lastMoveTs", &lm) || !isfinite(lm) || lm < 0) lm = ts;
    out->last_move_ts = (int64_t)lm;

    clean_player(root, "host", &out->host);
    clean_player(root, "guest", &out->guest);

    v = mj_find(root, "hostStarts", NULL);
    out->host_starts = !(v && !strncmp(v, "false", 5));

    double t;
    out->turn_seconds = json_number(root, "turnSeconds", &t) ? bg_clean_turn_seconds(t) : 0;

    v = mj_find(root, "forfeit", NULL);
    out->forfeit = 0;
    if (v && (*v == '1' || *v == '2') && (v[1] == ',' || v[1] == '}' || v[1] == ' ' || v[1] == '\n'))
        out->forfeit = *v - '0';
    return 1;
}

/* ---- comparing and merging ------------------------------------------------ */

static int same_moves(const bg_game_t * a, const bg_game_t * b) {
    if (a->n != b->n) return 0;
    for (int i = 0; i < a->n; i++) if (a->moves[i] != b->moves[i]) return 0;
    return 1;
}

int bg_extends_moves(const bg_game_t * longer, const bg_game_t * shorter) {
    if (longer->n <= shorter->n) return 0;
    for (int i = 0; i < shorter->n; i++) if (longer->moves[i] != shorter->moves[i]) return 0;
    return 1;
}

int bg_same_game(const bg_game_t * a, const bg_game_t * b) {
    return a && b && !strcmp(a->id, b->id) && a->ts == b->ts && !strcmp(a->host.id, b->host.id) && a->game == b->game;
}

int bg_same_state(const bg_game_t * a, const bg_game_t * b) {
    if (!a || !b) return 0;
    return a->game == b->game && !strcmp(a->id, b->id) && a->ts == b->ts && a->host_starts == b->host_starts
        && same_moves(a, b)
        && !strcmp(a->host.id, b->host.id) && !strcmp(a->host.name, b->host.name)
        && !strcmp(a->guest.id, b->guest.id) && !strcmp(a->guest.name, b->guest.name)
        && a->turn_seconds == b->turn_seconds && a->last_move_ts == b->last_move_ts && a->forfeit == b->forfeit;
}

int bg_merge(const bg_game_t * local, const bg_game_t * remote, bg_game_t * out) {
    if (!remote) return 0;
    if (!local || !local->id[0]) { *out = *remote; return 1; }
    if (remote->game != local->game) return 0;

    if (!bg_same_game(local, remote)) {
        if (remote->ts > local->ts) { *out = *remote; return 1; }
        if (remote->ts == local->ts && strcmp(remote->id, local->id) > 0) { *out = *remote; return 1; }
        return 0;
    }

    int changed = 0;
    *out = *local;
    if (!local->guest.id[0] && remote->guest.id[0]) {
        out->guest = remote->guest;
        out->last_move_ts = remote->last_move_ts;
        changed = 1;
    } else if (local->guest.id[0] && !strcmp(remote->guest.id, local->guest.id) && strcmp(remote->guest.name, local->guest.name)) {
        out->guest = remote->guest;
        changed = 1;
    }
    if (!strcmp(remote->host.id, local->host.id) && strcmp(remote->host.name, local->host.name)) {
        out->host = remote->host;
        changed = 1;
    }
    if (bg_extends_moves(remote, local)) {
        memcpy(out->moves, remote->moves, sizeof(int) * remote->n);
        out->n = remote->n;
        out->last_move_ts = remote->last_move_ts;
        out->forfeit = remote->forfeit;
        changed = 1;
    } else if (same_moves(remote, local) && !local->forfeit && remote->forfeit) {
        out->forfeit = remote->forfeit;
        changed = 1;
    }
    return changed;
}

/* ---- seats and clock ------------------------------------------------------ */

int bg_colour_of(const bg_game_t * g, const char * player_id) {
    if (!g || !g->id[0] || !player_id || !player_id[0]) return 0;
    if (!strcmp(g->host.id, player_id)) return g->host_starts ? BG_FIRST : BG_SECOND;
    if (!strcmp(g->guest.id, player_id)) return g->host_starts ? BG_SECOND : BG_FIRST;
    return 0;
}

const bg_player_t * bg_player_of(const bg_game_t * g, int colour) {
    int host_colour = g->host_starts ? BG_FIRST : BG_SECOND;
    return colour == host_colour ? &g->host : &g->guest;
}

int bg_clock_runs(const bg_game_t * g) {
    return g && g->id[0] && g->turn_seconds > 0 && g->host.id[0] && g->guest.id[0] && !g->forfeit;
}

int64_t bg_time_left(const bg_game_t * g, int64_t now) {
    if (!bg_clock_runs(g)) return -1;
    return (int64_t)g->turn_seconds * 1000 - (now - g->last_move_ts);
}

void bg_clock_text(int64_t ms, char * out, size_t n) {
    int64_t s = ms <= 0 ? 0 : (ms + 999) / 1000;
    snprintf(out, n, "%lld:%02lld", (long long)(s / 60), (long long)(s % 60));
}

void bg_turn_time_name(int seconds, char * out, size_t n) {
    if (!seconds) snprintf(out, n, "geen");
    else if (seconds < 60) snprintf(out, n, "%d s", seconds);
    else if (seconds % 60) snprintf(out, n, "%.1f min", seconds / 60.0);
    else snprintf(out, n, "%d min", seconds / 60);
}

void bg_url_encode(const char * in, char * out, size_t n) {
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (const unsigned char * p = (const unsigned char *)(in ? in : ""); *p && o + 4 < n; p++) {
        if (isalnum(*p) || *p == '-' || *p == '_' || *p == '.' || *p == '~') out[o++] = (char)*p;
        else { out[o++] = '%'; out[o++] = hex[*p >> 4]; out[o++] = hex[*p & 15]; }
    }
    out[o] = 0;
}

/* ---- HTTP ------------------------------------------------------------------ */

#define HTTP_MAX_BODY (512 * 1024)

static int64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* removes chunked transfer coding in place; returns the new length */
static size_t dechunk(char * b, size_t len) {
    size_t r = 0, w = 0;
    while (r < len) {
        char * e;
        unsigned long sz = strtoul(b + r, &e, 16);
        char * nl = strstr(b + r, "\r\n");
        if (!nl || e == b + r) break;
        r = (size_t)(nl - b) + 2;
        if (sz == 0 || r + sz > len) break;
        memmove(b + w, b + r, sz);
        w += sz;
        r += sz + 2;
    }
    b[w] = 0;
    return w;
}

static int http_curl(const char * method, const char * url, const char * body, int timeout_ms, char ** resp) {
    for (const char * c = url; *c; c++)
        if (*c == '\'' || (unsigned char)*c < 0x20) return -1;
    char tmp[96] = "";
    if (body) {
        const char * dir = access("/var/volatile/tmp", W_OK) == 0 ? "/var/volatile/tmp" : "/tmp";
        snprintf(tmp, sizeof tmp, "%s/bordspellen.%d.%lld", dir, (int)getpid(), (long long)mono_ms());
        FILE * f = fopen(tmp, "w");
        if (!f) return -1;
        fputs(body, f);
        fclose(f);
    }
    char cmd[1200];
    int secs = timeout_ms / 1000 > 0 ? timeout_ms / 1000 : 1;
    snprintf(cmd, sizeof cmd,
             "curl -s -4 --max-time %d --connect-timeout %d -X %s %s%s%s -w '\\n%%{http_code}' '%s' 2>/dev/null",
             secs, secs, method,
             body ? "-H 'Content-Type: application/json' --data-binary @" : "", body ? tmp : "", body ? "" : "",
             url);
    FILE * p = popen(cmd, "r");
    if (!p) { if (tmp[0]) unlink(tmp); return -1; }
    size_t cap = 4096, len = 0;
    char * b = malloc(cap);
    while (b) {
        if (len + 1024 >= cap) {
            if (cap >= HTTP_MAX_BODY) break;
            char * nb = realloc(b, cap * 2);
            if (!nb) break;
            b = nb;
            cap *= 2;
        }
        size_t r = fread(b + len, 1, cap - len - 1, p);
        if (!r) break;
        len += r;
    }
    pclose(p);
    if (tmp[0]) unlink(tmp);
    if (!b) return -1;
    b[len] = 0;
    char * nl = strrchr(b, '\n');
    int status = nl ? atoi(nl + 1) : 0;
    if (nl) *nl = 0;
    if (status <= 0) { free(b); return -1; }
    *resp = b;
    return status;
}

int bg_http(const char * method, const char * url, const char * body, int timeout_ms, char ** resp) {
    *resp = NULL;
    if (!strncmp(url, "https://", 8)) return http_curl(method, url, body, timeout_ms, resp);
    if (strncmp(url, "http://", 7)) return -1;
    const char * hp = url + 7;
    const char * path = strchr(hp, '/');
    char host[128], hostport[128], port[8] = "80";
    size_t hl = path ? (size_t)(path - hp) : strlen(hp);
    if (hl == 0 || hl >= sizeof host) return -1;
    memcpy(host, hp, hl);
    host[hl] = 0;
    memcpy(hostport, host, hl + 1);
    char * colon = strchr(host, ':');
    if (colon) { *colon = 0; snprintf(port, sizeof port, "%.6s", colon + 1); }
    if (!path) path = "/";

    int64_t deadline = mono_ms() + timeout_ms;
    struct addrinfo hints, * ai = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &ai) != 0 || !ai) return -1;
    int s = socket(ai->ai_family, SOCK_STREAM, 0);
    if (s < 0) { freeaddrinfo(ai); return -1; }
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    int rc = connect(s, ai->ai_addr, ai->ai_addrlen);
    freeaddrinfo(ai);
    if (rc < 0 && errno != EINPROGRESS) { close(s); return -1; }
    struct pollfd pf = { s, POLLOUT, 0 };
    int left = (int)(deadline - mono_ms());
    if (left <= 0 || poll(&pf, 1, left) != 1) { close(s); return -1; }
    int err = 0;
    socklen_t el = sizeof err;
    getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &el);
    if (err) { close(s); return -1; }

    size_t blen = body ? strlen(body) : 0;
    size_t qcap = 1024 + blen + strlen(path);
    char * req = malloc(qcap);
    if (!req) { close(s); return -1; }
    int qn;
    if (body)
        qn = snprintf(req, qcap, "%s %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: FreeToon-Bordspellen\r\n"
                      "Content-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
                      method, path, hostport, blen, body);
    else
        qn = snprintf(req, qcap, "%s %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: FreeToon-Bordspellen\r\n"
                      "Connection: close\r\n\r\n", method, path, hostport);
    size_t sent = 0;
    while (sent < (size_t)qn) {
        pf.events = POLLOUT;
        left = (int)(deadline - mono_ms());
        if (left <= 0 || poll(&pf, 1, left) != 1) break;
        ssize_t w = send(s, req + sent, (size_t)qn - sent, MSG_NOSIGNAL);
        if (w <= 0) { if (errno == EAGAIN) continue; break; }
        sent += (size_t)w;
    }
    free(req);
    if (sent < (size_t)qn) { close(s); return -1; }

    size_t cap = 8192, len = 0;
    char * b = malloc(cap);
    int ok = 0;
    while (b) {
        pf.events = POLLIN;
        left = (int)(deadline - mono_ms());
        if (left <= 0 || poll(&pf, 1, left) != 1) break;
        if (len + 2048 >= cap) {
            if (cap >= HTTP_MAX_BODY) break;
            char * nb = realloc(b, cap * 2);
            if (!nb) break;
            b = nb;
            cap *= 2;
        }
        ssize_t r = recv(s, b + len, cap - len - 1, 0);
        if (r == 0) { ok = 1; break; }
        if (r < 0) { if (errno == EAGAIN || errno == EINTR) continue; break; }
        len += (size_t)r;
    }
    close(s);
    if (!b) return -1;
    b[len] = 0;
    if (!ok || strncmp(b, "HTTP/", 5)) { free(b); return -1; }
    const char * sp = strchr(b, ' ');
    int status = sp ? atoi(sp + 1) : 0;
    char * hdr_end = strstr(b, "\r\n\r\n");
    if (!hdr_end || status <= 0) { free(b); return -1; }
    *hdr_end = 0;
    int chunked = 0;
    for (char * h = b; *h; h++) {
        if ((h == b || h[-1] == '\n') && !strncasecmp(h, "transfer-encoding:", 18)) {
            const char * v = h + 18;
            while (*v == ' ') v++;
            chunked = !strncasecmp(v, "chunked", 7);
        }
    }
    char * bodyp = hdr_end + 4;
    size_t bl = len - (size_t)(bodyp - b);
    memmove(b, bodyp, bl);
    b[bl] = 0;
    if (chunked) dechunk(b, bl);
    *resp = b;
    return status;
}
