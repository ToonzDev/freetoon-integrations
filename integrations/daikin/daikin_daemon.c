/*
 * daikin_daemon.c — FreeToon Daikin Airco Companion Daemon
 *
 * Polls up to 4 Daikin WiFi units via their local HTTP API:
 *   GET /aircon/get_control_info
 *   GET /aircon/get_sensor_info
 * Executes control changes from cmd.trig via:
 *   GET /aircon/set_control_info?pow=..&mode=..&stemp=..&shum=0&f_rate=..&f_dir=..
 * Writes /mnt/data/integrations/daikin/state.json and pushes the active
 * unit's summary to FreeToon HTTP API (:10081).
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <assert.h>
#include <ctype.h>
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

#define BASE_DIR        "/mnt/data/integrations/daikin"
#define CONF_PATH       BASE_DIR "/daikin.conf"
#define STATE_PATH      BASE_DIR "/state.json"
#define CMD_TRIG_PATH   BASE_DIR "/cmd.trig"
#define RELOAD_TRIG     BASE_DIR "/reload.trig"
#define LEGACY_CFG_PATH "/mnt/data/tsc/daikin.userSettings.json"

#define MAX_UNITS       4
#define DEFAULT_POLL_S  15

typedef struct {
    char   name[48];
    char   ip[64];
    int    online;
    int    pow;
    int    mode;      /* 0/1/7=Auto, 2=Dry, 3=Cool, 4=Heat, 6=Fan */
    double stemp;
    char   f_rate[8]; /* A, B, 3..7 */
    int    f_dir;     /* 0..3 */
    double htemp;
    double otemp;
    int    has_htemp;
    int    has_otemp;
} daikin_unit_t;

static volatile int g_running = 1;
static daikin_unit_t g_units[MAX_UNITS];
static int g_active_unit = 0;
static int g_poll_s = DEFAULT_POLL_S;
static time_t g_conf_mtime = 0;

static void on_signal(int sig) {
    (void)sig;
    g_running = 0;
}

static void sanitize_host(const char *src, char *dst, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < cap; i++) {
        char c = src[i];
        if (isalnum((unsigned char)c) || c == '.' || c == '-' || c == ':') {
            dst[j++] = c;
        }
    }
    dst[j] = '\0';
}

static void json_escape(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (; *in && o + 6 < cap; in++) {
        unsigned char c = (unsigned char)*in;
        if (c == '"')       { memcpy(out + o, "\\\"", 2); o += 2; }
        else if (c == '\\') { memcpy(out + o, "\\\\", 2); o += 2; }
        else if (c >= 0x20) { out[o++] = (char)c; }
    }
    out[o] = '\0';
}

static void init_defaults(void) {
    memset(g_units, 0, sizeof(g_units));
    for (int i = 0; i < MAX_UNITS; i++) {
        snprintf(g_units[i].name, sizeof(g_units[i].name), "Daikin %d", i + 1);
        g_units[i].stemp = 21.0;
        snprintf(g_units[i].f_rate, sizeof(g_units[i].f_rate), "A");
    }
}

static void read_config(void) {
    FILE *f = fopen(CONF_PATH, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (strncmp(line, "active=", 7) == 0) {
            int a = atoi(line + 7);
            if (a >= 0 && a < MAX_UNITS) g_active_unit = a;
        } else if (strncmp(line, "interval=", 9) == 0) {
            int iv = atoi(line + 9);
            if (iv >= 5 && iv <= 300) g_poll_s = iv;
        } else if (strncmp(line, "unit", 4) == 0 && line[4] >= '0' && line[4] <= '3' && line[5] == '=') {
            int idx = line[4] - '0';
            char *sep = strchr(line + 6, '|');
            if (sep) {
                *sep = '\0';
                snprintf(g_units[idx].name, sizeof(g_units[idx].name), "%s", line + 6);
                sanitize_host(sep + 1, g_units[idx].ip, sizeof(g_units[idx].ip));
            }
        }
    }
    fclose(f);
    struct stat st;
    if (stat(CONF_PATH, &st) == 0) g_conf_mtime = st.st_mtime;
}

static int parse_json_str_array(const char *json, const char *key,
                                char out[][64], int max_items) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return 0;
    p = strchr(p, '[');
    if (!p) return 0;
    p++;

    int count = 0;
    while (*p && *p != ']' && count < max_items) {
        while (*p && *p != '"' && *p != ']') p++;
        if (*p != '"') break;
        p++;
        size_t o = 0;
        while (*p && *p != '"' && o + 1 < 64) {
            if (*p == '\\' && p[1]) p++;
            out[count][o++] = *p++;
        }
        out[count][o] = '\0';
        if (*p == '"') p++;
        count++;
    }
    return count;
}

static int import_legacy_settings(const char *src_path, const char *dst_conf) {
    FILE *f = fopen(src_path, "r");
    if (!f) return -1;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);
    if (n == 0) return -1;

    char names[MAX_UNITS][64] = {{0}};
    char ips[MAX_UNITS][64]   = {{0}};
    char ports[MAX_UNITS][64] = {{0}};

    int n_names = parse_json_str_array(buf, "daikinNames", names, MAX_UNITS);
    int n_ips   = parse_json_str_array(buf, "daikinIPs", ips, MAX_UNITS);
    int n_ports = parse_json_str_array(buf, "daikinPorts", ports, MAX_UNITS);
    (void)n_names; (void)n_ports;

    int any_ip = 0;
    for (int i = 0; i < n_ips; i++) {
        char safe[64];
        sanitize_host(ips[i], safe, sizeof(safe));
        if (safe[0]) { any_ip = 1; break; }
    }
    if (!any_ip) return -1;

    int iv = g_poll_s;
    const char *ip_ptr = strstr(buf, "\"interval\":");
    if (ip_ptr) {
        ip_ptr += 11;
        while (*ip_ptr == ' ' || *ip_ptr == '"') ip_ptr++;
        if (isdigit((unsigned char)*ip_ptr)) {
            int v = atoi(ip_ptr);
            if (v >= 5 && v <= 300) iv = v;
        }
    }

    FILE *out = fopen(dst_conf, "w");
    if (!out) return -1;
    fprintf(out, "active=0\ninterval=%d\n", iv);
    for (int i = 0; i < MAX_UNITS; i++) {
        char safe_ip[64];
        sanitize_host(ips[i], safe_ip, sizeof(safe_ip));
        char host[64] = "";
        if (safe_ip[0]) {
            if (ports[i][0] && strcmp(ports[i], "80") != 0 && isdigit((unsigned char)ports[i][0])) {
                snprintf(host, sizeof(host), "%s:%d", safe_ip, atoi(ports[i]));
            } else {
                snprintf(host, sizeof(host), "%s", safe_ip);
            }
        }
        const char *nm = names[i][0] ? names[i] : g_units[i].name;
        /* Strip '|' from unit name since '|' is the conf field separator */
        char clean_nm[48];
        size_t o = 0;
        for (size_t k = 0; nm[k] && o + 1 < sizeof(clean_nm); k++) {
            if (nm[k] != '|') clean_nm[o++] = nm[k];
        }
        clean_nm[o] = '\0';
        fprintf(out, "unit%d=%s|%s\n", i, clean_nm, host);
    }
    fclose(out);
    fprintf(stderr, "[daikin] imported units from %s\n", src_path);
    return 0;
}

static int kv_get(const char *resp, const char *key, char *out, size_t cap) {
    size_t klen = strlen(key);
    const char *p = resp;
    while (p && *p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            p += klen + 1;
            const char *c = strchr(p, ',');
            size_t n = c ? (size_t)(c - p) : strlen(p);
            while (n > 0 && (p[n - 1] == '\n' || p[n - 1] == '\r')) n--;
            if (n + 1 > cap) n = cap - 1;
            memcpy(out, p, n);
            out[n] = '\0';
            return 1;
        }
        const char *next = strchr(p, ',');
        p = next ? next + 1 : NULL;
    }
    if (cap) out[0] = '\0';
    return 0;
}

static int parse_control_info(const char *resp, daikin_unit_t *u) {
    char v[32];
    if (!kv_get(resp, "ret", v, sizeof(v)) || strcmp(v, "OK") != 0) return -1;
    if (kv_get(resp, "pow", v, sizeof(v)))  u->pow  = atoi(v);
    if (kv_get(resp, "mode", v, sizeof(v))) u->mode = atoi(v);
    if (kv_get(resp, "stemp", v, sizeof(v)) && isdigit((unsigned char)v[0])) {
        u->stemp = atof(v);
    }
    if (kv_get(resp, "f_rate", v, sizeof(v)) && v[0]) {
        snprintf(u->f_rate, sizeof(u->f_rate), "%s", v);
    }
    if (kv_get(resp, "f_dir", v, sizeof(v))) u->f_dir = atoi(v);
    u->online = 1;
    return 0;
}

static int parse_sensor_info(const char *resp, daikin_unit_t *u) {
    char v[32];
    if (!kv_get(resp, "ret", v, sizeof(v)) || strcmp(v, "OK") != 0) return -1;
    if (kv_get(resp, "htemp", v, sizeof(v)) && (isdigit((unsigned char)v[0]) || v[0] == '-')) {
        if (strcmp(v, "-") != 0) { u->htemp = atof(v); u->has_htemp = 1; }
    }
    if (kv_get(resp, "otemp", v, sizeof(v)) && (isdigit((unsigned char)v[0]) || v[0] == '-')) {
        if (strcmp(v, "-") != 0) { u->otemp = atof(v); u->has_otemp = 1; }
    }
    return 0;
}

static int http_get_unit(const char *ip, const char *path_query, char *out, size_t cap) {
    char safe_ip[64];
    sanitize_host(ip, safe_ip, sizeof(safe_ip));
    if (!safe_ip[0]) return -1;

    char cmd[320];
    snprintf(cmd, sizeof(cmd),
             "/usr/bin/curl -s -m 4 'http://%s%s'", safe_ip, path_query);
    FILE *fp = popen(cmd, "r");
    if (!fp) return -1;
    size_t n = fread(out, 1, cap - 1, fp);
    out[n] = '\0';
    int rc = pclose(fp);
    return (rc == 0 && n > 0) ? 0 : -1;
}

static const char *mode_label_nl(int mode) {
    switch (mode) {
        case 0: case 1: case 7: return "Auto";
        case 2: return "Drogen";
        case 3: return "Koelen";
        case 4: return "Verwarmen";
        case 6: return "Ventileren";
        default: return "Auto";
    }
}

static int post_to_freetoon(const char *title, const char *val, const char *sub) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;

    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(10081);
    a.sin_addr.s_addr = htonl(0x7f000001);

    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) { close(s); return -1; }

    char et[64], ev[64], es[96];
    json_escape(title, et, sizeof(et));
    json_escape(val, ev, sizeof(ev));
    json_escape(sub, es, sizeof(es));

    char body[512];
    int bn = snprintf(body, sizeof(body),
        "{\"title\":\"%s\",\"value\":\"%s\",\"subtitle\":\"%s\",\"alert\":\"\"}",
        et, ev, es);

    char req[1024];
    int rn = snprintf(req, sizeof(req),
        "POST /api/v1/marketplace/apps/daikin/state HTTP/1.0\r\n"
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

static int write_state_file(const char *path, time_t now) {
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;

    fprintf(f, "{\"updated\":%ld,\"active\":%d,\"units\":[", (long)now, g_active_unit);
    for (int i = 0; i < MAX_UNITS; i++) {
        const daikin_unit_t *u = &g_units[i];
        char en[96], eip[96], efr[16];
        json_escape(u->name, en, sizeof(en));
        json_escape(u->ip, eip, sizeof(eip));
        json_escape(u->f_rate, efr, sizeof(efr));
        fprintf(f,
            "%s{\"idx\":%d,\"name\":\"%s\",\"ip\":\"%s\",\"online\":%d,"
            "\"pow\":%d,\"mode\":%d,\"stemp\":%.1f,\"f_rate\":\"%s\",\"f_dir\":%d,"
            "\"htemp\":%.1f,\"has_htemp\":%d,\"otemp\":%.1f,\"has_otemp\":%d}",
            i ? "," : "", i, en, eip, u->online,
            u->pow, u->mode, u->stemp, efr, u->f_dir,
            u->htemp, u->has_htemp, u->otemp, u->has_otemp);
    }
    fprintf(f, "]}\n");
    if (fclose(f) != 0) return -1;
    return rename(tmp, path);
}

static void poll_all_units(void) {
    char buf[1024];
    for (int i = 0; i < MAX_UNITS; i++) {
        if (!g_units[i].ip[0]) {
            g_units[i].online = 0;
            continue;
        }
        if (http_get_unit(g_units[i].ip, "/aircon/get_control_info", buf, sizeof(buf)) == 0 &&
            parse_control_info(buf, &g_units[i]) == 0) {
            if (http_get_unit(g_units[i].ip, "/aircon/get_sensor_info", buf, sizeof(buf)) == 0) {
                parse_sensor_info(buf, &g_units[i]);
            }
        } else {
            g_units[i].online = 0;
        }
    }

    write_state_file(STATE_PATH, time(NULL));

    const daikin_unit_t *au = &g_units[g_active_unit];
    char val[32], sub[64];
    if (!au->ip[0]) {
        snprintf(val, sizeof(val), "Instellen");
        snprintf(sub, sizeof(sub), "Voeg IP toe");
    } else if (!au->online) {
        snprintf(val, sizeof(val), "Offline");
        snprintf(sub, sizeof(sub), "%s", au->ip);
    } else if (!au->pow) {
        if (au->has_htemp) snprintf(val, sizeof(val), "%.1f\xc2\xb0", au->htemp);
        else snprintf(val, sizeof(val), "Uit");
        snprintf(sub, sizeof(sub), "Uit");
    } else {
        if (au->has_htemp) snprintf(val, sizeof(val), "%.1f\xc2\xb0", au->htemp);
        else snprintf(val, sizeof(val), "%.1f\xc2\xb0", au->stemp);
        snprintf(sub, sizeof(sub), "%s %.1f\xc2\xb0", mode_label_nl(au->mode), au->stemp);
    }
    post_to_freetoon(au->name[0] ? au->name : "Daikin", val, sub);
}

static void handle_cmd_trig(void) {
    FILE *f = fopen(CMD_TRIG_PATH, "r");
    if (!f) return;
    int idx = g_active_unit;
    int pow = -1, mode = -1, f_dir = -1;
    double stemp = -1.0;
    char f_rate[8] = "";

    char line[128];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (strncmp(line, "unit=", 5) == 0) idx = atoi(line + 5);
        else if (strncmp(line, "pow=", 4) == 0) pow = atoi(line + 4);
        else if (strncmp(line, "mode=", 5) == 0) mode = atoi(line + 5);
        else if (strncmp(line, "stemp=", 6) == 0) stemp = atof(line + 6);
        else if (strncmp(line, "f_rate=", 7) == 0) snprintf(f_rate, sizeof(f_rate), "%s", line + 7);
        else if (strncmp(line, "f_dir=", 6) == 0) f_dir = atoi(line + 6);
    }
    fclose(f);
    unlink(CMD_TRIG_PATH);

    if (idx < 0 || idx >= MAX_UNITS || !g_units[idx].ip[0]) return;
    daikin_unit_t *u = &g_units[idx];
    if (pow >= 0) u->pow = pow ? 1 : 0;
    if (mode >= 0) u->mode = mode;
    if (stemp >= 10.0 && stemp <= 32.0) u->stemp = stemp;
    if (f_rate[0]) snprintf(u->f_rate, sizeof(u->f_rate), "%s", f_rate);
    if (f_dir >= 0 && f_dir <= 3) u->f_dir = f_dir;

    char query[192];
    snprintf(query, sizeof(query),
             "/aircon/set_control_info?pow=%d&mode=%d&stemp=%.1f&shum=0&f_rate=%s&f_dir=%d",
             u->pow, u->mode, u->stemp, u->f_rate, u->f_dir);
    char resp[256];
    http_get_unit(u->ip, query, resp, sizeof(resp));
}

static int run_bench(void) {
    init_defaults();
    snprintf(g_units[0].name, sizeof(g_units[0].name), "Woonkamer");
    snprintf(g_units[0].ip, sizeof(g_units[0].ip), "192.168.1.50");

    const char *ctrl_resp = "ret=OK,pow=1,mode=4,adv=,stemp=21.5,shum=0,f_rate=B,f_dir=1";
    const char *sens_resp = "ret=OK,htemp=20.5,hhum=-,otemp=7.0,err=0";
    assert(parse_control_info(ctrl_resp, &g_units[0]) == 0);
    assert(parse_sensor_info(sens_resp, &g_units[0]) == 0);
    assert(g_units[0].online == 1);
    assert(g_units[0].pow == 1);
    assert(g_units[0].mode == 4);
    assert(g_units[0].stemp > 21.4 && g_units[0].stemp < 21.6);
    assert(strcmp(g_units[0].f_rate, "B") == 0);
    assert(g_units[0].f_dir == 1);
    assert(g_units[0].htemp > 20.4 && g_units[0].htemp < 20.6);
    assert(g_units[0].otemp > 6.9 && g_units[0].otemp < 7.1);

    const char *tmp_state = "/tmp/daikin_bench_state.json";
    assert(write_state_file(tmp_state, time(NULL)) == 0);
    unlink(tmp_state);

    const char *tmp_leg = "/tmp/daikin_bench_legacy.json";
    const char *tmp_cfg = "/tmp/daikin_bench.conf";
    FILE *lf = fopen(tmp_leg, "w");
    assert(lf != NULL);
    fprintf(lf, "{\"interval\":20,\"daikinCount\":4,"
                "\"daikinNames\":[\"Woonkamer\",\"Slaapkamer\",\"Daikin 3\",\"Daikin 4\"],"
                "\"daikinIPs\":[\"192.168.1.50\",\"192.168.1.51\",\"\",\"\"],"
                "\"daikinPorts\":[\"80\",\"8080\",\"80\",\"80\"]}");
    fclose(lf);
    assert(import_legacy_settings(tmp_leg, tmp_cfg) == 0);
    unlink(tmp_leg);
    unlink(tmp_cfg);

    printf("[bench] Daikin control/sensor parser, state writer, and legacy import OK\n");
    return 0;
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--bench") == 0) return run_bench();
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    mkdir(BASE_DIR, 0755);
    init_defaults();
    read_config();
    if (!g_units[0].ip[0] && !g_units[1].ip[0] && !g_units[2].ip[0] && !g_units[3].ip[0]) {
        if (import_legacy_settings(LEGACY_CFG_PATH, CONF_PATH) == 0) {
            read_config();
        }
    }
    fprintf(stderr, "[daikin] starting (active=%d interval=%ds)\n", g_active_unit, g_poll_s);

    time_t last_poll = 0;
    while (g_running) {
        int need_poll = 0;
        time_t now = time(NULL);
        if (now - last_poll >= g_poll_s) need_poll = 1;

        struct stat st;
        if (stat(CONF_PATH, &st) == 0 && st.st_mtime != g_conf_mtime) {
            read_config();
            need_poll = 1;
        }
        if (access(RELOAD_TRIG, F_OK) == 0) {
            unlink(RELOAD_TRIG);
            read_config();
            need_poll = 1;
        }
        if (access(CMD_TRIG_PATH, F_OK) == 0) {
            handle_cmd_trig();
            need_poll = 1;
        }
        if (need_poll) {
            poll_all_units();
            last_poll = time(NULL);
        }
        usleep(250000);
    }
    return 0;
}
