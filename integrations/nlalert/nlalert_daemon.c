/*
 * nlalert_daemon.c — FreeToon NL-Alert Companion Daemon
 *
 * Fetches NL-Alert warnings from:
 *   https://api.public-warning.app/api/v1/providers/nl-alert/alerts
 * Filters by age (days) and optionally by geographic polygon (lat/lon),
 * writes /mnt/data/integrations/nlalert/state.json for nlalert_ui.so,
 * and pushes the home tile state to FreeToon HTTP API (:10081).
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <assert.h>
#include <ctype.h>
#include <math.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define BASE_DIR        "/mnt/data/integrations/nlalert"
#define CONF_PATH       BASE_DIR "/nlalert.conf"
#define STATE_PATH      BASE_DIR "/state.json"
#define LAST_ID_PATH    BASE_DIR "/last_notified.id"
#define TRIG_PATH       BASE_DIR "/reload.trig"
#define TOONUI_CFG_PATH "/mnt/data/toonui.cfg"
#define API_URL         "https://api.public-warning.app/api/v1/providers/nl-alert/alerts"

#define POLL_INTERVAL_S 60
#define MAX_JSON_BUF    (256 * 1024)
#define MAX_ALERTS      24
#define MAX_POLY_PTS    512

typedef struct {
    char   id[64];
    char   message[512];
    char   start_str[32];
    char   stop_str[32];
    time_t start_ts;
    time_t stop_ts;   /* 0 = open-ended */
    int    active;
    int    in_region;
} nlalert_item_t;

static volatile int g_running = 1;
static double g_lat = 52.0135;
static double g_lon = 4.5400;
static int    g_days = 7;
static int    g_filter = 1;
static time_t g_conf_mtime = 0;
static char   g_last_notified_id[64] = "";

static void on_signal(int sig) {
    (void)sig;
    g_running = 0;
}

static void read_config(void) {
    FILE *f = fopen(CONF_PATH, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "lat=", 4) == 0) g_lat = atof(line + 4);
        else if (strncmp(line, "lon=", 4) == 0) g_lon = atof(line + 4);
        else if (strncmp(line, "days=", 5) == 0) {
            int d = atoi(line + 5);
            if (d >= 1 && d <= 365) g_days = d;
        } else if (strncmp(line, "filter=", 7) == 0) {
            g_filter = atoi(line + 7) ? 1 : 0;
        }
    }
    fclose(f);
    struct stat st;
    if (stat(CONF_PATH, &st) == 0) g_conf_mtime = st.st_mtime;
}

static time_t parse_iso8601(const char *s) {
    if (!s || strlen(s) < 19) return 0;
    struct tm tm = {0};
    if (sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d",
               &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
               &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 6) {
        return 0;
    }
    tm.tm_year -= 1900;
    tm.tm_mon  -= 1;
    return timegm(&tm);
}

/* Ray-casting point-in-polygon over space-separated "lat,lon lat,lon ..." */
static int point_in_polygon(double lat, double lon, const char *poly_str) {
    if (!poly_str || !poly_str[0]) return 0;
    double plats[MAX_POLY_PTS];
    double plons[MAX_POLY_PTS];
    int n = 0;

    const char *p = poly_str;
    while (*p && n < MAX_POLY_PTS) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        char *end1 = NULL, *end2 = NULL;
        double la = strtod(p, &end1);
        if (end1 == p || *end1 != ',') break;
        double lo = strtod(end1 + 1, &end2);
        if (end2 == end1 + 1) break;
        plats[n] = la;
        plons[n] = lo;
        n++;
        p = end2;
    }
    if (n < 3) return 0;

    int inside = 0;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        double yi = plats[i], xi = plons[i];
        double yj = plats[j], xj = plons[j];
        int intersect = ((yi > lat) != (yj > lat)) &&
                        (lon < (xj - xi) * (lat - yi) / ((yj - yi) + 1e-15) + xi);
        if (intersect) inside = !inside;
    }
    return inside;
}

static void json_escape(const char *in, char *out, size_t outsz) {
    size_t o = 0;
    for (; *in && o + 6 < outsz; in++) {
        unsigned char c = (unsigned char)*in;
        if (c == '"')       { memcpy(out + o, "\\\"", 2); o += 2; }
        else if (c == '\\') { memcpy(out + o, "\\\\", 2); o += 2; }
        else if (c == '\n') { memcpy(out + o, "\\n",  2); o += 2; }
        else if (c == '\r') { /* skip */ }
        else if (c == '\t') { out[o++] = ' '; }
        else if (c >= 0x20) { out[o++] = (char)c; }
    }
    out[o] = '\0';
}

/* Extract a JSON string value for key inside [obj, obj_end). */
static int json_get_str(const char *obj, const char *obj_end, const char *key,
                        char *out, size_t outsz) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(obj, pat);
    if (!p || p >= obj_end) { if (out && outsz) out[0] = '\0'; return 0; }
    p += strlen(pat);
    while (p < obj_end && (*p == ' ' || *p == ':' || *p == '\t')) p++;
    if (p >= obj_end || *p != '"') { if (out && outsz) out[0] = '\0'; return 0; }
    p++;

    size_t o = 0;
    while (p < obj_end && *p != '"' && o + 1 < outsz) {
        if (*p == '\\' && p + 1 < obj_end) {
            p++;
            if (*p == 'n') out[o++] = '\n';
            else if (*p == 'r') { /* skip */ }
            else if (*p == 't') out[o++] = ' ';
            else out[o++] = *p;
        } else {
            out[o++] = *p;
        }
        p++;
    }
    out[o] = '\0';
    return 1;
}

static int parse_alerts_json(const char *json, time_t now,
                             nlalert_item_t *out, int max_out) {
    const char *data = strstr(json, "\"data\"");
    if (!data) return 0;
    const char *arr = strchr(data, '[');
    if (!arr) return 0;

    int count = 0;
    const char *p = arr + 1;
    while (*p && count < max_out) {
        const char *obj = strchr(p, '{');
        if (!obj) break;
        /* Find matching '}' respecting strings */
        int depth = 0, in_str = 0;
        const char *q = obj;
        for (; *q; q++) {
            if (*q == '"' && (q == obj || *(q - 1) != '\\')) in_str = !in_str;
            else if (!in_str) {
                if (*q == '{') depth++;
                else if (*q == '}') {
                    depth--;
                    if (depth == 0) break;
                }
            }
        }
        if (*q != '}') break;
        const char *obj_end = q;

        nlalert_item_t item;
        memset(&item, 0, sizeof(item));
        json_get_str(obj, obj_end, "id", item.id, sizeof(item.id));
        json_get_str(obj, obj_end, "message", item.message, sizeof(item.message));
        json_get_str(obj, obj_end, "start_at", item.start_str, sizeof(item.start_str));
        json_get_str(obj, obj_end, "stop_at", item.stop_str, sizeof(item.stop_str));

        item.start_ts = parse_iso8601(item.start_str);
        item.stop_ts  = parse_iso8601(item.stop_str);
        item.active   = (item.stop_ts == 0 || item.stop_ts > now) ? 1 : 0;

        /* Check area polygons */
        const char *area_key = strstr(obj, "\"area\"");
        if (area_key && area_key < obj_end) {
            const char *a0 = strchr(area_key, '[');
            const char *a1 = a0 ? strchr(a0, ']') : NULL;
            if (a0 && a1 && a1 < obj_end) {
                const char *ap = a0 + 1;
                while (ap < a1) {
                    const char *s0 = strchr(ap, '"');
                    if (!s0 || s0 >= a1) break;
                    s0++;
                    const char *s1 = strchr(s0, '"');
                    if (!s1 || s1 > a1) break;
                    size_t plen = (size_t)(s1 - s0);
                    char *poly = malloc(plen + 1);
                    if (poly) {
                        memcpy(poly, s0, plen);
                        poly[plen] = '\0';
                        if (point_in_polygon(g_lat, g_lon, poly)) {
                            item.in_region = 1;
                        }
                        free(poly);
                    }
                    if (item.in_region) break;
                    ap = s1 + 1;
                }
            }
        }

        int age_ok = (item.start_ts == 0) || ((now - item.start_ts) <= (time_t)g_days * 86400);
        int region_ok = (!g_filter) || item.in_region;
        if (age_ok && region_ok && item.message[0]) {
            out[count++] = item;
        }
        p = obj_end + 1;
    }
    return count;
}

static int post_to_freetoon(const char *title, const char *val,
                            const char *sub, const char *alert_txt) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;

    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(10081);
    a.sin_addr.s_addr = htonl(0x7f000001);

    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        close(s);
        return -1;
    }

    char et[64], ev[64], es[128], ea[128];
    json_escape(title ? title : "NL-Alert", et, sizeof(et));
    json_escape(val   ? val   : "...",      ev, sizeof(ev));
    json_escape(sub   ? sub   : "",         es, sizeof(es));
    json_escape(alert_txt ? alert_txt : "", ea, sizeof(ea));

    char body[512];
    int bn = snprintf(body, sizeof(body),
        "{\"title\":\"%s\",\"value\":\"%s\",\"subtitle\":\"%s\",\"alert\":\"%s\"}",
        et, ev, es, ea);

    char req[1024];
    int rn = snprintf(req, sizeof(req),
        "POST /api/v1/marketplace/apps/nlalert/state HTTP/1.0\r\n"
        "Host: 127.0.0.1:10081\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: %d\r\n"
        "Connection: close\r\n\r\n%s",
        bn, body);

    ssize_t wr = send(s, req, (size_t)rn, 0);
    (void)wr;
    close(s);
    return 0;
}

static int read_notify_token(char *out, size_t cap) {
    out[0] = '\0';
    FILE *f = fopen(TOONUI_CFG_PATH, "r");
    if (!f) return -1;
    int enabled = 0;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (strcmp(line, "notify_enabled=1") == 0) enabled = 1;
        else if (strncmp(line, "notify_token=", 13) == 0) {
            snprintf(out, cap, "%s", line + 13);
        }
    }
    fclose(f);
    return (enabled && out[0]) ? 0 : -1;
}

static void post_urgent_popup(const char *id, const char *msg, int clear) {
    char tok[100];
    if (read_notify_token(tok, sizeof(tok)) != 0) return;

    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return;
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(10081);
    a.sin_addr.s_addr = htonl(0x7f000001);
    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) { close(s); return; }

    char eid[40], emsg[380], body[640];
    snprintf(eid, sizeof(eid), "nl-%s", id && id[0] ? id : "alert");
    if (clear) {
        snprintf(body, sizeof(body), "{\"id\":\"%s\",\"clear\":true}", eid);
    } else {
        json_escape(msg ? msg : "", emsg, sizeof(emsg));
        snprintf(body, sizeof(body),
            "{\"id\":\"%s\",\"title\":\"NL-Alert\",\"text\":\"%s\","
            "\"sender\":\"NL-Alert\",\"icon\":\"bell\",\"priority\":\"urgent\",\"timeout\":0}",
            eid, emsg);
    }

    char req[1024];
    int rn = snprintf(req, sizeof(req),
        "POST /api/notify HTTP/1.0\r\n"
        "Host: 127.0.0.1:10081\r\n"
        "Authorization: Bearer %s\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: %zu\r\n"
        "Connection: close\r\n\r\n%s",
        tok, strlen(body), body);

    ssize_t wr = send(s, req, (size_t)rn, 0);
    (void)wr;
    close(s);
}

static int write_state_file(const char *path, const nlalert_item_t *items, int n,
                            int active_cnt, time_t now) {
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;

    fprintf(f, "{\"updated\":%ld,\"active\":%d,\"count\":%d,\"lat\":%.4f,\"lon\":%.4f,\"days\":%d,\"filter\":%d,\"alerts\":[",
            (long)now, active_cnt, n, g_lat, g_lon, g_days, g_filter);
    for (int i = 0; i < n; i++) {
        char eid[96], emsg[1024];
        json_escape(items[i].id, eid, sizeof(eid));
        json_escape(items[i].message, emsg, sizeof(emsg));
        fprintf(f, "%s{\"id\":\"%s\",\"start_at\":\"%s\",\"stop_at\":\"%s\",\"active\":%d,\"in_region\":%d,\"message\":\"%s\"}",
                i ? "," : "", eid, items[i].start_str, items[i].stop_str,
                items[i].active, items[i].in_region, emsg);
    }
    fprintf(f, "]}\n");
    if (fclose(f) != 0) return -1;
    return rename(tmp, path);
}

static void fetch_and_update(void) {
    char *buf = malloc(MAX_JSON_BUF);
    if (!buf) return;

    FILE *fp = popen("/usr/bin/curl -s -k -4 -m 15 -L -A 'Mozilla/5.0' '" API_URL "'", "r");
    if (!fp) { free(buf); return; }

    size_t total = 0;
    while (total + 1 < MAX_JSON_BUF) {
        size_t r = fread(buf + total, 1, MAX_JSON_BUF - 1 - total, fp);
        if (r == 0) break;
        total += r;
    }
    buf[total] = '\0';
    int rc = pclose(fp);

    if (rc != 0 || total < 8) {
        fprintf(stderr, "[nlalert] fetch failed rc=%d bytes=%zu\n", rc, total);
        post_to_freetoon("NL-Alert", "Fout", "Geen verbinding", "");
        FILE *ef = fopen(STATE_PATH ".tmp", "w");
        if (ef) {
            fprintf(ef, "{\"updated\":%ld,\"active\":0,\"count\":0,\"error\":1,\"alerts\":[]}\n", (long)time(NULL));
            fclose(ef);
            rename(STATE_PATH ".tmp", STATE_PATH);
        }
        free(buf);
        return;
    }

    time_t now = time(NULL);
    nlalert_item_t items[MAX_ALERTS];
    int n = parse_alerts_json(buf, now, items, MAX_ALERTS);
    free(buf);

    int active_cnt = 0;
    const nlalert_item_t *first_active = NULL;
    for (int i = 0; i < n; i++) {
        if (items[i].active) {
            active_cnt++;
            if (!first_active) first_active = &items[i];
        }
    }

    write_state_file(STATE_PATH, items, n, active_cnt, now);

    char val[48], sub[64];
    if (active_cnt > 0 && first_active) {
        snprintf(val, sizeof(val), "%d actief", active_cnt);
        snprintf(sub, sizeof(sub), "%.44s", first_active->message);
        post_to_freetoon("NL-Alert", val, sub, first_active->message);
        if (strcmp(g_last_notified_id, first_active->id) != 0) {
            post_urgent_popup(first_active->id, first_active->message, 0);
            snprintf(g_last_notified_id, sizeof(g_last_notified_id), "%s", first_active->id);
            FILE *lf = fopen(LAST_ID_PATH, "w");
            if (lf) { fprintf(lf, "%s\n", g_last_notified_id); fclose(lf); }
        }
    } else {
        if (g_last_notified_id[0]) {
            post_urgent_popup(g_last_notified_id, "", 1);
            g_last_notified_id[0] = '\0';
            unlink(LAST_ID_PATH);
        }
        if (n > 0) {
            snprintf(val, sizeof(val), "Geen actief");
            snprintf(sub, sizeof(sub), "%d in %dd", n, g_days);
            post_to_freetoon("NL-Alert", val, sub, "");
        } else {
            snprintf(val, sizeof(val), "Geen");
            snprintf(sub, sizeof(sub), g_filter ? "Regio OK" : "NL OK");
            post_to_freetoon("NL-Alert", val, sub, "");
        }
    }
}

static int run_bench(void) {
    /* 1. ISO-8601 timestamp parsing */
    time_t t = parse_iso8601("2026-12-09T12:00:00Z");
    assert(t > 1700000000);

    /* 2. Point-in-polygon ray-casting */
    const char *poly = "52.00,4.50 52.00,4.60 52.05,4.60 52.05,4.50";
    assert(point_in_polygon(52.0135, 4.5400, poly) == 1);
    assert(point_in_polygon(52.2000, 4.5400, poly) == 0);

    /* 3. JSON parse + region filtering + state.json output */
    const char *sample =
        "{\"data\":["
        "{\"id\":\"a1\",\"type\":\"alert\",\"message\":\"NL-Alert: Brand met rook in Zoetermeer.\","
        "\"start_at\":\"2026-12-09T11:30:00Z\",\"stop_at\":\"2026-12-09T23:30:00Z\","
        "\"area\":[\"52.00,4.50 52.00,4.60 52.05,4.60 52.05,4.50\"]},"
        "{\"id\":\"a2\",\"type\":\"alert\",\"message\":\"NL-Alert: Elders in het land.\","
        "\"start_at\":\"2026-12-09T11:30:00Z\",\"stop_at\":\"2026-12-09T23:30:00Z\","
        "\"area\":[\"53.10,6.50 53.10,6.60 53.20,6.60 53.20,6.50\"]}"
        "]}";
    g_lat = 52.0135; g_lon = 4.5400; g_days = 7; g_filter = 1;
    nlalert_item_t items[MAX_ALERTS];
    time_t fake_now = parse_iso8601("2026-12-09T12:00:00Z");
    int n = parse_alerts_json(sample, fake_now, items, MAX_ALERTS);
    assert(n == 1);
    assert(strcmp(items[0].id, "a1") == 0);
    assert(items[0].active == 1);
    assert(items[0].in_region == 1);

    g_filter = 0;
    n = parse_alerts_json(sample, fake_now, items, MAX_ALERTS);
    assert(n == 2);

    const char *tmp_state = "/tmp/nlalert_bench_state.json";
    assert(write_state_file(tmp_state, items, n, 2, fake_now) == 0);
    unlink(tmp_state);

    printf("[bench] NL-Alert parser, polygon filter, and state writer OK\n");
    return 0;
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--bench") == 0) return run_bench();
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    mkdir(BASE_DIR, 0755);
    read_config();
    {
        FILE *lf = fopen(LAST_ID_PATH, "r");
        if (lf) {
            if (fgets(g_last_notified_id, sizeof(g_last_notified_id), lf)) {
                size_t l = strlen(g_last_notified_id);
                while (l > 0 && (g_last_notified_id[l - 1] == '\n' || g_last_notified_id[l - 1] == '\r')) {
                    g_last_notified_id[--l] = '\0';
                }
            }
            fclose(lf);
        }
    }
    fprintf(stderr, "[nlalert] starting (lat=%.4f lon=%.4f days=%d filter=%d)\n",
            g_lat, g_lon, g_days, g_filter);

    time_t last_poll = 0;
    while (g_running) {
        int need_poll = 0;
        time_t now = time(NULL);
        if (now - last_poll >= POLL_INTERVAL_S) need_poll = 1;

        struct stat st;
        if (stat(CONF_PATH, &st) == 0 && st.st_mtime != g_conf_mtime) {
            read_config();
            need_poll = 1;
        }
        if (access(TRIG_PATH, F_OK) == 0) {
            unlink(TRIG_PATH);
            read_config();
            need_poll = 1;
        }
        if (need_poll) {
            fetch_and_update();
            last_poll = time(NULL);
        }
        sleep(1);
    }
    return 0;
}
