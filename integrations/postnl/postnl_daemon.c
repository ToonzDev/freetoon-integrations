/*
 * postnl_daemon.c — FreeToon PostNL Companion Daemon
 *
 * Runs postnl.sh (Akamai Identity Cloud / Janrain Capture + GraphQL + T&T)
 * and dhl.sh for up to two PostNL and two DHL accounts on the configured
 * interval (or on reload.trig), combines the parcels of all accounts,
 * writes /mnt/data/integrations/postnl/state.json for postnl_ui.so, pushes
 * the next expected parcel to :10081/api/v1/marketplace/apps/postnl/state,
 * and optionally sends an on-screen popup via /api/notify when notify=1.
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
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define BASE_DIR        "/mnt/data/integrations/postnl"
#define CONF_PATH       BASE_DIR "/postnl.conf"
#define STATE_PATH      BASE_DIR "/state.json"
#define LAST_ID_PATH    BASE_DIR "/last_notified.id"
#define TRIG_PATH       BASE_DIR "/reload.trig"
#define LEGACY_CFG_PATH "/mnt/data/tsc/postnl.userSettings.json"
#define TOONUI_CFG_PATH "/mnt/data/toonui.cfg"

#define TMP_DIR         "/tmp/postnl"

#define MAX_JSON_BUF    (256 * 1024)
#define MAX_ITEMS       120
#define N_ACCOUNTS      4
#define TMP_DIR_2       TMP_DIR "/2"

typedef struct {
    char carrier[16];
    char barcode[64];
    char stype[32];
    char title[128];
    char status[32];
    char deldate[32];
    char tf_from[32];
    char tf_to[32];
    char sort_date[32];
    char sender_company[128];
    char sender_last[96];
    char sender_town[64];
    char pickup[128];
    char rcpt_street[96];
    char rcpt_house[24];
    char rcpt_town[64];
} postnl_item_t;

static volatile int g_running = 1;

/* Accounts: PostNL and DHL, each once or twice. Account 1 of each keeps the
 * old keys (username=, dhl_username=) and working folder, so an existing
 * login (PostNL refresh token) carries over; account 2 uses username2= /
 * dhl_username2= and its own folder for cookies, tokens and output. */
typedef struct {
    int  dhl;                   /* 0 PostNL, 1 DHL */
    int  no;                    /* 1 or 2 */
    const char *key_user, *key_pass;
    const char *dir;
    char user[128], pass[128];
    char prev_user[128], prev_pass[128];
    int  rc;                    /* exit code of the last fetch */
} account_t;

static account_t g_acc[N_ACCOUNTS] = {
    { 0, 1, "username=",      "password=",      TMP_DIR,   "", "", "", "", 0 },
    { 1, 1, "dhl_username=",  "dhl_password=",  TMP_DIR,   "", "", "", "", 0 },
    { 0, 2, "username2=",     "password2=",     TMP_DIR_2, "", "", "", "", 0 },
    { 1, 2, "dhl_username2=", "dhl_password2=", TMP_DIR_2, "", "", "", "", 0 },
};
#define g_user     g_acc[0].user
#define g_pass     g_acc[0].pass
#define g_dhl_user g_acc[1].user
#define g_dhl_pass g_acc[1].pass
static char g_failed[96] = "";   /* accounts whose last fetch failed, for the web page */

static int acc_on(const account_t *a) { return a->user[0] && a->pass[0]; }

static void acc_name(const account_t *a, char *out, size_t n) {
    /* "PostNL" / "DHL" while there is one of that carrier, else "PostNL 2" ... */
    int two = acc_on(&g_acc[a->dhl ? 3 : 2]) && acc_on(&g_acc[a->dhl ? 1 : 0]);
    if (two) snprintf(out, n, "%s %d", a->dhl ? "DHL" : "PostNL", a->no);
    else snprintf(out, n, "%s", a->dhl ? "DHL" : "PostNL");
}
static int  g_interval_min = 120;
static int  g_history_months = 1;
static int  g_custom_name = 1;
static int  g_notify = 0;
static time_t g_conf_mtime = 0;
static char g_last_id[128] = "";

static void on_signal(int sig) {
    (void)sig;
    g_running = 0;
}

static void json_escape(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (; in && *in && o + 6 < cap; in++) {
        unsigned char c = (unsigned char)*in;
        if (c == '"')       { memcpy(out + o, "\\\"", 2); o += 2; }
        else if (c == '\\') { memcpy(out + o, "\\\\", 2); o += 2; }
        else if (c >= 0x20) { out[o++] = (char)c; }
    }
    out[o] = '\0';
}

static int read_config_from(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    for (int k = 0; k < N_ACCOUNTS; k++) g_acc[k].user[0] = g_acc[k].pass[0] = '\0';
    char line[320];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        int matched = 0;
        for (int k = 0; k < N_ACCOUNTS && !matched; k++) {
            account_t *a = &g_acc[k];
            size_t lu = strlen(a->key_user), lp = strlen(a->key_pass);
            if (strncmp(line, a->key_user, lu) == 0) {
                snprintf(a->user, sizeof(a->user), "%s", line + lu);
                matched = 1;
            } else if (strncmp(line, a->key_pass, lp) == 0) {
                snprintf(a->pass, sizeof(a->pass), "%s", line + lp);
                matched = 1;
            }
        }
        if (matched) {
            continue;
        } else if (strncmp(line, "interval=", 9) == 0) {
            int v = atoi(line + 9);
            if (v < 20) v = 20;
            if (v > 1440) v = 1440;
            g_interval_min = v;
        } else if (strncmp(line, "history_months=", 15) == 0) {
            int v = atoi(line + 15);
            if (v < 1) v = 1;
            if (v > 24) v = 24;
            g_history_months = v;
        } else if (strncmp(line, "custom_name=", 12) == 0) {
            g_custom_name = atoi(line + 12) ? 1 : 0;
        } else if (strncmp(line, "notify=", 7) == 0) {
            g_notify = atoi(line + 7) ? 1 : 0;
        }
    }
    fclose(f);
    struct stat st;
    if (stat(path, &st) == 0) g_conf_mtime = st.st_mtime;
    return 0;
}

static void read_config(void) { read_config_from(CONF_PATH); }

static void extract_jstr(const char *start, const char *end, const char *key,
                         char *out, size_t cap);

static int extract_jint(const char *start, const char *end, const char *key, int def) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(start, pat);
    if (!p || p >= end) return def;
    p += strlen(pat);
    while (p < end && (*p == ' ' || *p == '"')) p++;
    return isdigit((unsigned char)*p) ? atoi(p) : def;
}

static int import_legacy_settings(const char *src_path, const char *dst_conf) {
    FILE *f = fopen(src_path, "r");
    if (!f) return -1;
    char buf[2048];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);
    if (n == 0) return -1;

    const char *end = buf + n;
    char user[128] = "", pass[128] = "", cname_str[16] = "";
    extract_jstr(buf, end, "Userid", user, sizeof(user));
    extract_jstr(buf, end, "Password", pass, sizeof(pass));
    if (!user[0] || !pass[0]) return -1;

    int iv = extract_jint(buf, end, "UpdateFrequencyInMinutes", g_interval_min);
    if (iv < 20) iv = 20;
    if (iv > 1440) iv = 1440;

    int hm = extract_jint(buf, end, "ShowHistoryInMonths", g_history_months);
    if (hm < 1) hm = 1;
    if (hm > 24) hm = 24;

    int cn = g_custom_name;
    extract_jstr(buf, end, "UseCustomParcelName", cname_str, sizeof(cname_str));
    if (cname_str[0]) cn = (strcmp(cname_str, "Yes") == 0 || strcmp(cname_str, "1") == 0) ? 1 : 0;

    FILE *out = fopen(dst_conf, "w");
    if (!out) return -1;
    fprintf(out, "username=%s\npassword=%s\ninterval=%d\nhistory_months=%d\ncustom_name=%d\nnotify=%d\n",
            user, pass, iv, hm, cn, g_notify);
    fclose(out);
    fprintf(stderr, "[postnl] imported credentials for '%s' from %s\n", user, src_path);
    return 0;
}

static char g_tile_title[64] = "";
static char g_tile_val[64] = "";
static char g_tile_sub[128] = "";

static int post_to_freetoon(const char *title, const char *val,
                            const char *sub, const char *alert_txt) {
    /* The 30 s re-push passes these same buffers back in: copying a string
     * onto itself is undefined (in practice it emptied them, so the first
     * re-push sent nothing and the re-push stopped). Copy only from others. */
    if (title && title[0] && title != g_tile_title) snprintf(g_tile_title, sizeof(g_tile_title), "%s", title);
    if (val && val != g_tile_val) snprintf(g_tile_val, sizeof(g_tile_val), "%s", val);
    if (sub && sub != g_tile_sub) snprintf(g_tile_sub, sizeof(g_tile_sub), "%s", sub);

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

    char et[64], ev[64], es[128], ea[192];
    json_escape(title, et, sizeof(et));
    json_escape(val, ev, sizeof(ev));
    json_escape(sub, es, sizeof(es));
    json_escape(alert_txt ? alert_txt : "", ea, sizeof(ea));

    char body[640];
    int bn = snprintf(body, sizeof(body),
        "{\"title\":\"%s\",\"value\":\"%s\",\"subtitle\":\"%s\",\"alert\":\"%s\"}",
        et, ev, es, ea);

    char req[1152];
    int rn = snprintf(req, sizeof(req),
        "POST /api/v1/marketplace/apps/postnl/state HTTP/1.0\r\n"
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
        else if (strncmp(line, "notify_token=", 13) == 0 && len - 13 < cap) {
            memcpy(out, line + 13, len - 13 + 1);
        }
    }
    fclose(f);
    return (enabled && out[0]) ? 0 : -1;
}

static void post_popup(const char *id, const char *text) {
    char tok[100];
    if (!g_notify || read_notify_token(tok, sizeof(tok)) != 0) return;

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

    char emsg[360], body[512];
    json_escape(text, emsg, sizeof(emsg));
    unsigned int h = 0;
    for (const char *p = id; *p; p++) h = h * 31u + (unsigned char)*p;
    snprintf(body, sizeof(body),
        "{\"id\":\"pnl-%08x\",\"title\":\"PostNL\",\"text\":\"%s\","
        "\"sender\":\"PostNL\",\"icon\":\"mail\",\"priority\":\"normal\",\"timeout\":60}",
        h, emsg);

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

/* Find matching closing brace for '{' at obj_start, respecting strings. */
static const char *find_obj_end(const char *obj_start) {
    int depth = 0;
    int in_str = 0;
    for (const char *p = obj_start; *p; p++) {
        if (in_str) {
            if (*p == '\\' && p[1]) { p++; continue; }
            if (*p == '"') in_str = 0;
        } else {
            if (*p == '"') in_str = 1;
            else if (*p == '{') depth++;
            else if (*p == '}') {
                depth--;
                if (depth == 0) return p;
            }
        }
    }
    return NULL;
}

static void extract_jstr(const char *start, const char *end, const char *key,
                         char *out, size_t cap) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(start, pat);
    if (!p || p >= end) { out[0] = '\0'; return; }
    p += strlen(pat);
    size_t o = 0;
    while (p < end && *p != '"' && o + 1 < cap) {
        if (*p == '\\' && p + 1 < end) {
            p++;
            out[o++] = *p;
        } else {
            out[o++] = *p;
        }
        p++;
    }
    out[o] = '\0';
}

/* Extract a field inside a named sub-object, e.g. subkey="delivery", key="status" */
static void extract_sub_jstr(const char *start, const char *end, const char *subkey,
                             const char *key, char *out, size_t cap) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":{", subkey);
    const char *s = strstr(start, pat);
    if (!s || s >= end) { out[0] = '\0'; return; }
    const char *brace = strchr(s, '{');
    if (!brace || brace >= end) { out[0] = '\0'; return; }
    const char *sub_end = find_obj_end(brace);
    if (!sub_end || sub_end > end) sub_end = end;
    extract_jstr(brace, sub_end, key, out, cap);
}

static int parse_array(const char *json, const char *arr_key,
                       postnl_item_t *items, int max_items) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":[", arr_key);
    const char *p = strstr(json, pat);
    if (!p) return 0;
    p = strchr(p, '[');
    if (!p) return 0;
    p++;

    int count = 0;
    while (*p && *p != ']' && count < max_items) {
        while (*p && (*p == ' ' || *p == ',' || *p == '\n' || *p == '\r' || *p == '\t')) p++;
        if (*p != '{') break;
        const char *end = find_obj_end(p);
        if (!end) break;

        postnl_item_t *it = &items[count];
        memset(it, 0, sizeof(*it));
        snprintf(it->carrier, sizeof(it->carrier), "PostNL");
        extract_jstr(p, end, "barcode", it->barcode, sizeof(it->barcode));
        extract_jstr(p, end, "shipmentType", it->stype, sizeof(it->stype));
        extract_sub_jstr(p, end, "trackedShipment", "title", it->title, sizeof(it->title));
        extract_sub_jstr(p, end, "delivery", "status", it->status, sizeof(it->status));
        extract_sub_jstr(p, end, "delivery", "deliveryDate", it->deldate, sizeof(it->deldate));
        extract_sub_jstr(p, end, "timeframe", "from", it->tf_from, sizeof(it->tf_from));
        extract_sub_jstr(p, end, "timeframe", "to", it->tf_to, sizeof(it->tf_to));
        extract_sub_jstr(p, end, "sender", "companyName", it->sender_company, sizeof(it->sender_company));
        extract_sub_jstr(p, end, "sender", "lastName", it->sender_last, sizeof(it->sender_last));
        extract_sub_jstr(p, end, "sender", "town", it->sender_town, sizeof(it->sender_town));
        extract_sub_jstr(p, end, "deliveryLocation", "name", it->pickup, sizeof(it->pickup));
        extract_sub_jstr(p, end, "originalReceiver", "street", it->rcpt_street, sizeof(it->rcpt_street));
        extract_sub_jstr(p, end, "originalReceiver", "houseNumber", it->rcpt_house, sizeof(it->rcpt_house));
        extract_sub_jstr(p, end, "originalReceiver", "town", it->rcpt_town, sizeof(it->rcpt_town));

        if (it->barcode[0]) count++;
        p = end + 1;
    }
    return count;
}

static int parse_dhl_parcels(const char *json, postnl_item_t *items, int max_items) {
    const char *p = strstr(json, "\"parcels\":[");
    if (!p) return 0;
    p = strchr(p, '[');
    if (!p) return 0;
    p++;

    int count = 0;
    while (*p && *p != ']' && count < max_items) {
        while (*p && (*p == ' ' || *p == ',' || *p == '\n' || *p == '\r' || *p == '\t')) p++;
        if (*p != '{') break;
        const char *end = find_obj_end(p);
        if (!end) break;

        postnl_item_t *it = &items[count];
        memset(it, 0, sizeof(*it));
        snprintf(it->carrier, sizeof(it->carrier), "DHL");
        snprintf(it->stype, sizeof(it->stype), "Parcel");
        extract_jstr(p, end, "barcode", it->barcode, sizeof(it->barcode));

        char dhl_status[48] = "", dhl_cat[48] = "";
        extract_jstr(p, end, "status", dhl_status, sizeof(dhl_status));
        extract_jstr(p, end, "category", dhl_cat, sizeof(dhl_cat));

        /* sender.name and sender.address.city */
        const char *sb = strstr(p, "\"sender\":{");
        if (sb && sb < end) {
            const char *sbrace = strchr(sb, '{');
            const char *send = sbrace ? find_obj_end(sbrace) : NULL;
            if (send && send <= end) {
                extract_jstr(sbrace, send, "name", it->sender_company, sizeof(it->sender_company));
                extract_sub_jstr(sbrace, send, "address", "city", it->sender_town, sizeof(it->sender_town));
            }
        }

        /* destination: service point name if SERVICEPOINT */
        char loctype[32] = "";
        extract_sub_jstr(p, end, "destination", "locationType", loctype, sizeof(loctype));
        if (strcmp(loctype, "SERVICEPOINT") == 0) {
            extract_sub_jstr(p, end, "destination", "name", it->pickup, sizeof(it->pickup));
        }

        /* receivingTimeIndication: moment or start/end, fallback createdAt */
        char moment[32] = "", rstart[32] = "", rend[32] = "", created[32] = "";
        extract_sub_jstr(p, end, "receivingTimeIndication", "moment", moment, sizeof(moment));
        extract_sub_jstr(p, end, "receivingTimeIndication", "start", rstart, sizeof(rstart));
        extract_sub_jstr(p, end, "receivingTimeIndication", "end", rend, sizeof(rend));
        extract_jstr(p, end, "createdAt", created, sizeof(created));
        snprintf(it->sort_date, sizeof(it->sort_date), "%s", created);

        const char *ret_ptr = strstr(p, "\"isReturnedToShipper\":true");
        int is_ret = (ret_ptr && ret_ptr < end) ? 1 : 0;

        if (strcmp(dhl_status, "DELIVERED") == 0 || strcmp(dhl_cat, "DELIVERED") == 0) {
            snprintf(it->status, sizeof(it->status), "Delivered");
            snprintf(it->deldate, sizeof(it->deldate), "%s", moment[0] ? moment : created);
        } else if (is_ret) {
            snprintf(it->status, sizeof(it->status), "ReturnToSender");
        } else if (rstart[0]) {
            snprintf(it->status, sizeof(it->status), "Open");
            snprintf(it->tf_from, sizeof(it->tf_from), "%s", rstart);
            snprintf(it->tf_to, sizeof(it->tf_to), "%s", rend);
        } else if (moment[0]) {
            snprintf(it->status, sizeof(it->status), "Open");
            snprintf(it->tf_from, sizeof(it->tf_from), "%s", moment);
        } else if (strcmp(dhl_cat, "DATA_RECEIVED") == 0 || strcmp(dhl_status, "PRE_ALERTED") == 0) {
            snprintf(it->status, sizeof(it->status), "Open");
        } else {
            snprintf(it->status, sizeof(it->status), "InTransit");
        }

        if (it->barcode[0]) count++;
        p = end + 1;
    }
    return count;
}

static void format_iso_short(const char *iso, char *date_out, size_t dcap,
                             char *hhmm_out, size_t tcap) {
    date_out[0] = '\0';
    hhmm_out[0] = '\0';
    if (!iso || strlen(iso) < 10) return;
    snprintf(date_out, dcap, "%.10s", iso);
    if (strlen(iso) >= 16 && (iso[10] == 'T' || iso[10] == ' ')) {
        snprintf(hhmm_out, tcap, "%.5s", iso + 11);
    }
}

static void compute_cutoff_date(int months, char *out, size_t cap) {
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    tm_now.tm_mon -= months;
    mktime(&tm_now);
    snprintf(out, cap, "%04d-%02d-%02d",
             tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday);
}

static void write_state_file(const char *path, int configured, int err,
                             const char *lastupdate,
                             const postnl_item_t *recv_items, int n_recv,
                             const postnl_item_t *send_items, int n_send) {
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;

    char eu[160], elu[64];
    json_escape(g_user, eu, sizeof(eu));
    json_escape(lastupdate ? lastupdate : "", elu, sizeof(elu));

    char efail[160];
    json_escape(g_failed, efail, sizeof(efail));
    fprintf(f, "{\"updated\":%ld,\"configured\":%d,\"error\":%d,\"lastupdate\":\"%s\","
               "\"username\":\"%s\",\"failed\":\"%s\",\"interval\":%d,\"history_months\":%d,"
               "\"custom_name\":%d,\"notify\":%d,\"receiver\":[",
            (long)time(NULL), configured, err, elu, eu, efail,
            g_interval_min, g_history_months, g_custom_name, g_notify);

    char cutoff[16];
    compute_cutoff_date(g_history_months, cutoff, sizeof(cutoff));

    int first = 1;
    for (int i = 0; i < n_recv; i++) {
        const postnl_item_t *it = &recv_items[i];
        if (strcmp(it->stype, "Pending") == 0) continue;

        char dstr[16], tfrom[8], tto[8], d2[16];
        if (strcmp(it->status, "Delivered") == 0) {
            format_iso_short(it->deldate, dstr, sizeof(dstr), tfrom, sizeof(tfrom));
            tto[0] = '\0';
        } else {
            format_iso_short(it->tf_from, dstr, sizeof(dstr), tfrom, sizeof(tfrom));
            format_iso_short(it->tf_to, d2, sizeof(d2), tto, sizeof(tto));
        }

        if (strcmp(it->status, "InTransit") != 0 && dstr[0] && strcmp(cutoff, dstr) >= 0) {
            continue;
        }

        const char *sname = it->sender_company[0] ? it->sender_company :
                            (it->sender_last[0] ? it->sender_last : "Onbekende afzender");
        char eb[96], et[192], es[192], etown[96], est[48], epk[192];
        json_escape(it->barcode, eb, sizeof(eb));
        json_escape(it->title, et, sizeof(et));
        json_escape(sname, es, sizeof(es));
        json_escape(it->sender_town, etown, sizeof(etown));
        json_escape(it->status, est, sizeof(est));
        json_escape(it->pickup, epk, sizeof(epk));

        fprintf(f, "%s{\"carrier\":\"%s\",\"barcode\":\"%s\",\"title\":\"%s\",\"sender\":\"%s\","
                   "\"town\":\"%s\",\"status\":\"%s\",\"date\":\"%s\","
                   "\"from\":\"%s\",\"to\":\"%s\",\"pickup\":\"%s\"}",
                first ? "" : ",",
                it->carrier[0] ? it->carrier : "PostNL",
                eb, et, es, etown, est, dstr, tfrom, tto, epk);
        first = 0;
    }

    fprintf(f, "],\"sender\":[");
    first = 1;
    for (int i = 0; i < n_send; i++) {
        const postnl_item_t *it = &send_items[i];
        char dstr[16], tfrom[8], tto[8], d2[16];
        if (it->deldate[0]) {
            format_iso_short(it->deldate, dstr, sizeof(dstr), tfrom, sizeof(tfrom));
            tto[0] = '\0';
        } else {
            format_iso_short(it->tf_from, dstr, sizeof(dstr), tfrom, sizeof(tfrom));
            format_iso_short(it->tf_to, d2, sizeof(d2), tto, sizeof(tto));
        }
        if (dstr[0] && strcmp(cutoff, dstr) >= 0) continue;

        char dest[224];
        if (it->rcpt_street[0] || it->rcpt_town[0]) {
            snprintf(dest, sizeof(dest), "%s %s, %s",
                     it->rcpt_street, it->rcpt_house, it->rcpt_town);
        } else {
            snprintf(dest, sizeof(dest), "Onbekende ontvanger");
        }

        char eb[96], et[192], edest[256], est[48], epk[192];
        json_escape(it->barcode, eb, sizeof(eb));
        json_escape(it->title, et, sizeof(et));
        json_escape(dest, edest, sizeof(edest));
        json_escape(it->status, est, sizeof(est));
        json_escape(it->pickup, epk, sizeof(epk));

        fprintf(f, "%s{\"barcode\":\"%s\",\"title\":\"%s\",\"dest\":\"%s\","
                   "\"status\":\"%s\",\"date\":\"%s\",\"from\":\"%s\","
                   "\"to\":\"%s\",\"pickup\":\"%s\"}",
                first ? "" : ",", eb, et, edest, est, dstr, tfrom, tto, epk);
        first = 0;
    }

    fprintf(f, "]}\n");
    if (fclose(f) == 0) rename(tmp, path);
}

static void get_script_path(const char *name, char *out, size_t cap) {
    char exe[512];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        char *slash = strrchr(exe, '/');
        if (slash) {
            *slash = '\0';
            snprintf(out, cap, "%s/%s", exe, name);
            if (access(out, F_OK) == 0) return;
        }
    }
    snprintf(out, cap, "%s/%s", BASE_DIR, name);
}

static int run_fetcher_script(const char *script_name,
                              const char *env_u, const char *uval,
                              const char *env_p, const char *pval,
                              const char *dir, int force_login) {
    char script[512];
    get_script_path(script_name, script, sizeof(script));
    if (access(script, F_OK) != 0) {
        fprintf(stderr, "[postnl] script not found: %s\n", script);
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        setenv(env_u, uval, 1);
        setenv(env_p, pval, 1);
        if (force_login) {
            char *argv[] = { "/bin/sh", script, "-d", (char *)dir, "-f", NULL };
            execv("/bin/sh", argv);
        } else {
            char *argv[] = { "/bin/sh", script, "-d", (char *)dir, NULL };
            execv("/bin/sh", argv);
        }
        _exit(127);
    }

    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

static const char *parcel_sort_key(const postnl_item_t *it) {
    if (strcmp(it->status, "Delivered") == 0) {
        if (it->deldate[0]) return it->deldate;
        if (it->tf_from[0]) return it->tf_from;
        return it->sort_date;
    }
    if (it->tf_from[0]) return it->tf_from;
    if (it->deldate[0]) return it->deldate;
    return it->sort_date;
}

static int cmp_parcel_desc(const void *a, const void *b) {
    const postnl_item_t *pa = (const postnl_item_t *)a;
    const postnl_item_t *pb = (const postnl_item_t *)b;
    int act_a = (strcmp(pa->status, "Delivered") != 0) ? 1 : 0;
    int act_b = (strcmp(pb->status, "Delivered") != 0) ? 1 : 0;
    if (act_a != act_b) return act_b - act_a; /* active/new parcels first */
    const char *ka = parcel_sort_key(pa);
    const char *kb = parcel_sort_key(pb);
    return strcmp(kb, ka); /* newest / latest date first */
}

static char *read_whole(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    char *buf = malloc(MAX_JSON_BUF);
    if (buf) {
        size_t n = fread(buf, 1, MAX_JSON_BUF - 1, f);
        buf[n] = '\0';
    }
    fclose(f);
    return buf;
}

static void acc_file(const account_t *a, char *out, size_t n) {
    snprintf(out, n, "%s/%s", a->dir, a->dhl ? "DHL-Parcels.json" : "POSTNL-Inbox.json");
}

/* static: three accounts' worth of parcels is too much for a small stack */
static postnl_item_t recv_items[MAX_ITEMS];
static postnl_item_t send_items[MAX_ITEMS];

static void process_inbox(void) {
    /* the newest "last update" any PostNL account wrote */
    char lastupd[32] = "";
    for (int k = 0; k < N_ACCOUNTS; k++) {
        if (g_acc[k].dhl || !acc_on(&g_acc[k])) continue;
        char path[160], l[32] = "";
        snprintf(path, sizeof(path), "%s/lastupdate.log", g_acc[k].dir);
        FILE *lf = fopen(path, "r");
        if (!lf) continue;
        if (fgets(l, sizeof(l), lf)) {
            size_t len = strlen(l);
            while (len > 0 && (l[len - 1] == '\n' || l[len - 1] == '\r')) l[--len] = '\0';
            if (strlen(l) > 16) l[16] = '\0';
            if (strcmp(l, lastupd) > 0) snprintf(lastupd, sizeof(lastupd), "%s", l);
        }
        fclose(lf);
    }
    if (!lastupd[0]) {
        time_t now = time(NULL);
        struct tm tm_now;
        localtime_r(&now, &tm_now);
        snprintf(lastupd, sizeof(lastupd), "%04d-%02d-%02d %02d:%02d",
                 tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
                 tm_now.tm_hour, tm_now.tm_min);
    }

    int n_recv = 0, n_send = 0;
    int have_postnl = acc_on(&g_acc[0]) || acc_on(&g_acc[2]);
    int have_dhl    = acc_on(&g_acc[1]) || acc_on(&g_acc[3]);
    int ok_any = 0;
    g_failed[0] = '\0';

    for (int k = 0; k < N_ACCOUNTS; k++) {
        account_t *a = &g_acc[k];
        if (!acc_on(a)) continue;
        char path[160];
        acc_file(a, path, sizeof(path));
        char *buf = read_whole(path);
        if (buf) {
            if (a->dhl) {
                n_recv += parse_dhl_parcels(buf, recv_items + n_recv, MAX_ITEMS - n_recv);
            } else {
                n_recv += parse_array(buf, "receiver", recv_items + n_recv, MAX_ITEMS - n_recv);
                n_send += parse_array(buf, "sender", send_items + n_send, MAX_ITEMS - n_send);
            }
            free(buf);
            if (a->rc == 0) ok_any = 1;
        }
        if (a->rc != 0 || !buf) {
            char name[24];
            acc_name(a, name, sizeof(name));
            size_t l = strlen(g_failed);
            snprintf(g_failed + l, sizeof(g_failed) - l, "%s%s", l ? ", " : "", name);
            fprintf(stderr, "[postnl] %s (%s): fetch failed (rc=%d)\n", name, a->user, a->rc);
        }
    }

    if (!ok_any && n_recv == 0 && n_send == 0) {
        write_state_file(STATE_PATH, 1, 1, lastupd, NULL, 0, NULL, 0);
        (void)have_postnl;
        post_to_freetoon("PostNL", "Fout", "Inloggen mislukt", "");
        return;
    }

    if (n_recv > 1) qsort(recv_items, (size_t)n_recv, sizeof(recv_items[0]), cmp_parcel_desc);
    if (n_send > 1) qsort(send_items, (size_t)n_send, sizeof(send_items[0]), cmp_parcel_desc);

    write_state_file(STATE_PATH, 1, 0, lastupd,
                     recv_items, n_recv, send_items, n_send);

    /* Find first active incoming parcel for the home tile */
    const postnl_item_t *next_p = NULL;
    for (int i = 0; i < n_recv; i++) {
        if (strcmp(recv_items[i].stype, "Pending") == 0) continue;
        if (strcmp(recv_items[i].status, "Delivered") == 0) continue;
        next_p = &recv_items[i];
        break;
    }

    if (next_p) {
        char val[48] = "Onderweg";
        char sub[96] = "";
        if (next_p->tf_from[0]) {
            char dstr[16], t1[8], t2[8], d2[16];
            format_iso_short(next_p->tf_from, dstr, sizeof(dstr), t1, sizeof(t1));
            format_iso_short(next_p->tf_to, d2, sizeof(d2), t2, sizeof(t2));
            if (strlen(dstr) >= 10 && t1[0]) {
                snprintf(val, sizeof(val), "%.2s-%.2s %s", dstr + 8, dstr + 5, t1);
            } else if (strlen(dstr) >= 10) {
                snprintf(val, sizeof(val), "%.2s-%.2s-%.4s", dstr + 8, dstr + 5, dstr);
            }
        } else if (next_p->pickup[0]) {
            snprintf(val, sizeof(val), "Afhalen");
        }

        const char *label = (g_custom_name && next_p->title[0]) ? next_p->title :
                            (next_p->sender_company[0] ? next_p->sender_company : next_p->barcode);
        snprintf(sub, sizeof(sub), "%.44s", label);
        const char *ctitle = next_p->carrier[0] ? next_p->carrier : "PostNL";
        post_to_freetoon(ctitle, val, sub, "");

        char nid[128];
        snprintf(nid, sizeof(nid), "%s:%s", next_p->barcode, next_p->status);
        if (g_notify && strcmp(g_last_id, nid) != 0) {
            char msg[256];
            snprintf(msg, sizeof(msg), "%s: %s (%s)", ctitle, sub, val);
            post_popup(nid, msg);
            snprintf(g_last_id, sizeof(g_last_id), "%s", nid);
            FILE *nf = fopen(LAST_ID_PATH, "w");
            if (nf) { fprintf(nf, "%s\n", g_last_id); fclose(nf); }
        }
    } else {
        post_to_freetoon(have_dhl && !have_postnl ? "DHL" : "PostNL",
                         "Geen", "Geen pakketten verwacht", "");
    }
}

static void fetch_and_update(void) {
    int any = 0, any_file = 0;
    for (int k = 0; k < N_ACCOUNTS; k++) {
        if (!acc_on(&g_acc[k])) continue;
        any = 1;
        char path[160];
        acc_file(&g_acc[k], path, sizeof(path));
        if (access(path, F_OK) == 0) any_file = 1;
    }
    if (!any) {
        g_failed[0] = '\0';
        write_state_file(STATE_PATH, 0, 0, "", NULL, 0, NULL, 0);
        post_to_freetoon("PostNL", "Instellen", "Vul account in", "");
        return;
    }
    if (!any_file) {
        write_state_file(STATE_PATH, 1, 0, "Bezig met ophalen...", NULL, 0, NULL, 0);
        post_to_freetoon("PostNL", "Laden...", "Gegevens ophalen", "");
    }
    for (int k = 0; k < N_ACCOUNTS; k++) {
        account_t *a = &g_acc[k];
        if (!acc_on(a)) { a->rc = 0; continue; }
        mkdir(a->dir, 0755);
        /* new e-mail or password for a PostNL account: drop its refresh
         * token and log in afresh */
        int force = 0;
        if (strcmp(a->user, a->prev_user) != 0 || strcmp(a->pass, a->prev_pass) != 0) {
            if (a->prev_user[0] || a->prev_pass[0]) {
                force = !a->dhl;
                char rt[160];
                snprintf(rt, sizeof(rt), "%s/postnl-refreshtoken", a->dir);
                if (!a->dhl) unlink(rt);
            }
            snprintf(a->prev_user, sizeof(a->prev_user), "%s", a->user);
            snprintf(a->prev_pass, sizeof(a->prev_pass), "%s", a->pass);
        }
        a->rc = a->dhl
            ? run_fetcher_script("dhl.sh", "DHL_USER", a->user, "DHL_PASS", a->pass, a->dir, 0)
            : run_fetcher_script("postnl.sh", "POSTNL_USER", a->user, "POSTNL_PASS", a->pass, a->dir, force);
    }
    process_inbox();
}

static int run_bench(void) {
    const char *sample =
        "{\"receiver\":["
        "{\"barcode\":\"3SABCD1234567\",\"shipmentType\":\"Parcel\","
        "\"trackedShipment\":{\"title\":\"Winterjas\"},"
        "\"delivery\":{\"status\":\"Open\",\"deliveryDate\":\"\","
        "\"timeframe\":{\"from\":\"2026-12-10T14:00:00+01:00\",\"to\":\"2026-12-10T16:30:00+01:00\"}},"
        "\"sender\":{\"companyName\":\"Bol.com\",\"lastName\":\"\",\"town\":\"Waalwijk\"},"
        "\"deliveryLocation\":{\"name\":\"\"}}"
        "],\"sender\":["
        "{\"barcode\":\"3SXYZ987654\",\"shipmentType\":\"Parcel\","
        "\"trackedShipment\":{\"title\":\"Retour\"},"
        "\"delivery\":{\"status\":\"Delivered\",\"deliveryDate\":\"2026-12-08T11:15:00+01:00\","
        "\"timeframe\":{\"from\":\"\",\"to\":\"\"}},"
        "\"originalReceiver\":{\"street\":\"Hoofdstraat\",\"houseNumber\":\"12\",\"town\":\"Utrecht\"},"
        "\"deliveryLocation\":{\"name\":\"\"}}"
        "]}";

    postnl_item_t r[4], s[4];
    int nr = parse_array(sample, "receiver", r, 4);
    int ns = parse_array(sample, "sender", s, 4);
    assert(nr == 1 && ns == 1);
    assert(strcmp(r[0].barcode, "3SABCD1234567") == 0);
    assert(strcmp(r[0].title, "Winterjas") == 0);
    assert(strcmp(r[0].sender_company, "Bol.com") == 0);
    assert(strcmp(r[0].status, "Open") == 0);
    assert(strcmp(s[0].rcpt_town, "Utrecht") == 0);

    g_history_months = 24;
    const char *tmp_state = "/tmp/postnl_bench_state.json";
    write_state_file(tmp_state, 1, 0, "2026-12-09 16:30", r, nr, s, ns);
    struct stat st;
    assert(stat(tmp_state, &st) == 0 && st.st_size > 50);
    unlink(tmp_state);

    const char *tmp_leg = "/tmp/postnl_bench_legacy.json";
    const char *tmp_cfg = "/tmp/postnl_bench.conf";
    FILE *lf = fopen(tmp_leg, "w");
    assert(lf != NULL);
    fprintf(lf, "{\"Userid\":\"test@example.com\",\"Password\":\"secret123\",\"UpdateFrequencyInMinutes\":60,\"ShowHistoryInMonths\":2,\"UseCustomParcelName\":\"No\"}");
    fclose(lf);
    assert(import_legacy_settings(tmp_leg, tmp_cfg) == 0);
    unlink(tmp_leg);
    unlink(tmp_cfg);

    const char *dhl_sample =
        "{\"parcels\":[{\"barcode\":\"3SDFC1678459753\",\"status\":\"DELIVERED\","
        "\"category\":\"DELIVERED\",\"destination\":{\"locationType\":\"ADDRESS\",\"name\":null},"
        "\"sender\":{\"name\":\"Daan Honing\",\"address\":{\"city\":\"Rotterdam\"}},"
        "\"receivingTimeIndication\":{\"moment\":\"2026-12-08T13:02:05Z\"},"
        "\"isReturnedToShipper\":false,\"createdAt\":\"2026-12-05T18:03:31Z\"}]}";
    postnl_item_t d[4];
    int nd = parse_dhl_parcels(dhl_sample, d, 4);
    assert(nd == 1);
    assert(strcmp(d[0].carrier, "DHL") == 0);
    assert(strcmp(d[0].barcode, "3SDFC1678459753") == 0);
    assert(strcmp(d[0].sender_company, "Daan Honing") == 0);
    assert(strcmp(d[0].sender_town, "Rotterdam") == 0);
    assert(strcmp(d[0].status, "Delivered") == 0);

    /* account keys: account 2 of each carrier is read, and a key removed
     * from the file switches the account off */
    const char *tmp_c = "/tmp/postnl_bench_accounts.conf";
    FILE *cf = fopen(tmp_c, "w");
    assert(cf != NULL);
    fprintf(cf, "username=a@x\npassword=1\nusername2=b@x\npassword2=2\ndhl_username2=c@x\ndhl_password2=3\n");
    fclose(cf);
    assert(read_config_from(tmp_c) == 0);
    assert(acc_on(&g_acc[0]) && acc_on(&g_acc[2]) && !acc_on(&g_acc[1]) && acc_on(&g_acc[3]));
    assert(strcmp(g_acc[2].user, "b@x") == 0 && strcmp(g_acc[3].pass, "3") == 0);
    char nm[24];
    acc_name(&g_acc[2], nm, sizeof(nm));
    assert(strcmp(nm, "PostNL 2") == 0);
    acc_name(&g_acc[3], nm, sizeof(nm));
    assert(strcmp(nm, "DHL") == 0);
    cf = fopen(tmp_c, "w");
    fprintf(cf, "username=a@x\npassword=1\n");
    fclose(cf);
    assert(read_config_from(tmp_c) == 0);
    assert(acc_on(&g_acc[0]) && !acc_on(&g_acc[2]) && !acc_on(&g_acc[3]));
    unlink(tmp_c);

    postnl_item_t mix[2] = { d[0], r[0] }; /* d[0]=Delivered 12-08, r[0]=Open 12-10 */
    qsort(mix, 2, sizeof(mix[0]), cmp_parcel_desc);
    assert(strcmp(mix[0].barcode, "3SABCD1234567") == 0);

    printf("[bench] PostNL/DHL JSON parser, state writer, legacy import and 4 accounts OK\n");
    return 0;
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--bench") == 0) return run_bench();
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    mkdir(BASE_DIR, 0755);
    mkdir(TMP_DIR, 0755);

    read_config();
    if ((!g_user[0] || !g_pass[0]) && import_legacy_settings(LEGACY_CFG_PATH, CONF_PATH) == 0) {
        read_config();
    }
    for (int k = 0; k < N_ACCOUNTS; k++) {
        snprintf(g_acc[k].prev_user, sizeof(g_acc[k].prev_user), "%s", g_acc[k].user);
        snprintf(g_acc[k].prev_pass, sizeof(g_acc[k].prev_pass), "%s", g_acc[k].pass);
    }

    {
        FILE *lf = fopen(LAST_ID_PATH, "r");
        if (lf) {
            if (fgets(g_last_id, sizeof(g_last_id), lf)) {
                size_t l = strlen(g_last_id);
                while (l > 0 && (g_last_id[l - 1] == '\n' || g_last_id[l - 1] == '\r')) {
                    g_last_id[--l] = '\0';
                }
            }
            fclose(lf);
        }
    }

    fprintf(stderr, "[postnl] starting (postnl='%s' '%s' dhl='%s' '%s' interval=%dm history=%dm notify=%d)\n",
            g_acc[0].user, g_acc[2].user, g_acc[1].user, g_acc[3].user,
            g_interval_min, g_history_months, g_notify);

    {
        int any_file = 0;
        for (int k = 0; k < N_ACCOUNTS; k++) {
            char path[160];
            acc_file(&g_acc[k], path, sizeof(path));
            if (acc_on(&g_acc[k]) && access(path, F_OK) == 0) any_file = 1;
        }
        if (any_file) process_inbox();
    }

    time_t last_poll = 0;
    time_t last_push = time(NULL);
    while (g_running) {
        int need_poll = 0;
        time_t now = time(NULL);
        if (now - last_poll >= (time_t)g_interval_min * 60) need_poll = 1;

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
            last_push = last_poll;
        } else if (g_tile_val[0] && now - last_push >= 30) {
            post_to_freetoon(g_tile_title, g_tile_val, g_tile_sub, "");
            last_push = now;
        }
        sleep(1);
    }
    return 0;
}
