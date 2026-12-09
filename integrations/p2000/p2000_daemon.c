/*
 * p2000_daemon.c — FreeToon P2000 Meldingen Companion Daemon
 *
 * Fetches P2000 RSS 2.0 feeds from Sirenes.app (default) or Alarmeringen.nl,
 * writes /mnt/data/integrations/p2000/state.json for p2000_ui.so, pushes
 * the latest alert to :10081/api/v1/marketplace/apps/p2000/state, and
 * optionally sends an on-screen popup via /api/notify when notify=1.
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

#define BASE_DIR        "/mnt/data/integrations/p2000"
#define CONF_PATH       BASE_DIR "/p2000.conf"
#define STATE_PATH      BASE_DIR "/state.json"
#define LAST_ID_PATH    BASE_DIR "/last_notified.id"
#define TRIG_PATH       BASE_DIR "/reload.trig"
#define TOONUI_CFG_PATH "/mnt/data/toonui.cfg"

#define POLL_INTERVAL_S 60
#define MAX_XML_BUF     (256 * 1024)
#define MAX_ITEMS       25

typedef struct {
    char id[128];
    char title[192];
    char desc[256];
    char pub[48];
    char disc; /* 'B'=Brandweer, 'A'=Ambulance, 'P'=Politie, 'O'=Other */
} p2000_item_t;

static volatile int g_running = 1;
static char g_city[64] = "";       /* empty = heel NL */
static int  g_source = 0;          /* 0 = sirenes.app, 1 = alarmeringen.nl */
static int  g_notify = 0;          /* 0 = off, 1 = on */
static time_t g_conf_mtime = 0;
static char g_last_id[128] = "";

static void on_signal(int sig) {
    (void)sig;
    g_running = 0;
}

static void sanitize_city_slug(const char *src, char *dst, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        if (isalnum(c)) dst[j++] = (char)tolower(c);
        else if (c == ' ' || c == '-' || c == '_') dst[j++] = '-';
    }
    dst[j] = '\0';
}

static void read_config(void) {
    FILE *f = fopen(CONF_PATH, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (strncmp(line, "city=", 5) == 0) {
            snprintf(g_city, sizeof(g_city), "%s", line + 5);
        } else if (strncmp(line, "source=", 7) == 0) {
            g_source = atoi(line + 7) ? 1 : 0;
        } else if (strncmp(line, "notify=", 7) == 0) {
            g_notify = atoi(line + 7) ? 1 : 0;
        }
    }
    fclose(f);
    struct stat st;
    if (stat(CONF_PATH, &st) == 0) g_conf_mtime = st.st_mtime;
}

static void build_feed_url(char *url, size_t cap) {
    char slug[64];
    sanitize_city_slug(g_city, slug, sizeof(slug));
    if (g_source == 1 && slug[0]) {
        snprintf(url, cap, "https://alarmeringen.nl/feeds/city/%s.rss", slug);
    } else if (g_source == 1) {
        snprintf(url, cap, "https://alarmeringen.nl/feeds/all.rss");
    } else if (slug[0]) {
        snprintf(url, cap, "https://sirenes.app/rss/%s", slug);
    } else {
        snprintf(url, cap, "https://sirenes.app/rss.xml");
    }
}

static void clean_xml_text(const char *in, size_t in_len, char *out, size_t cap) {
    /* Strip <![CDATA[ ... ]]> wrapper, HTML tags, and decode basic entities */
    if (in_len >= 9 && strncmp(in, "<![CDATA[", 9) == 0) {
        in += 9;
        in_len -= 9;
        if (in_len >= 3 && strncmp(in + in_len - 3, "]]>", 3) == 0) {
            in_len -= 3;
        }
    }
    size_t o = 0;
    int in_tag = 0;
    for (size_t i = 0; i < in_len && o + 1 < cap; i++) {
        char c = in[i];
        if (c == '<') { in_tag = 1; continue; }
        if (c == '>') { in_tag = 0; continue; }
        if (in_tag) continue;
        if (c == '&') {
            if (i + 5 <= in_len && strncmp(in + i, "&amp;", 5) == 0) { out[o++] = '&'; i += 4; continue; }
            if (i + 4 <= in_len && strncmp(in + i, "&lt;", 4) == 0)  { out[o++] = '<'; i += 3; continue; }
            if (i + 4 <= in_len && strncmp(in + i, "&gt;", 4) == 0)  { out[o++] = '>'; i += 3; continue; }
            if (i + 6 <= in_len && strncmp(in + i, "&quot;", 6) == 0){ out[o++] = '"'; i += 5; continue; }
        }
        if (c == '\r' || c == '\n' || c == '\t') {
            if (o > 0 && out[o - 1] != ' ') out[o++] = ' ';
        } else {
            out[o++] = c;
        }
    }
    while (o > 0 && out[o - 1] == ' ') o--;
    out[o] = '\0';
}

static int xml_tag_text(const char *s, const char *end, const char *tag, char *out, size_t cap) {
    char open[48], close[48];
    snprintf(open, sizeof(open), "<%s", tag);
    snprintf(close, sizeof(close), "</%s>", tag);
    const char *p = strstr(s, open);
    if (!p || p >= end) { out[0] = '\0'; return 0; }
    const char *gt = strchr(p, '>');
    if (!gt || gt >= end) { out[0] = '\0'; return 0; }
    gt++;
    const char *q = strstr(gt, close);
    if (!q || q > end) { out[0] = '\0'; return 0; }
    clean_xml_text(gt, (size_t)(q - gt), out, cap);
    return 1;
}

static char detect_discipline(const char *title, const char *desc) {
    char buf[512];
    snprintf(buf, sizeof(buf), "%s %s", title, desc);
    for (size_t i = 0; buf[i]; i++) buf[i] = (char)tolower((unsigned char)buf[i]);
    if (strstr(buf, "brandweer") || strstr(buf, "prio 1 brand") || strstr(buf, "p 1 ")) return 'B';
    if (strstr(buf, "ambulance") || strstr(buf, "a1 ") || strstr(buf, "a2 ") || strstr(buf, "lifeliner")) return 'A';
    if (strstr(buf, "politie")) return 'P';
    return 'O';
}

static int parse_rss(const char *xml, p2000_item_t *items, int max_items) {
    int count = 0;
    const char *p = xml;
    while (p && count < max_items) {
        const char *i0 = strstr(p, "<item");
        if (!i0) break;
        const char *gt = strchr(i0, '>');
        if (!gt) break;
        const char *i1 = strstr(gt, "</item>");
        if (!i1) break;

        p2000_item_t it;
        memset(&it, 0, sizeof(it));
        xml_tag_text(gt, i1, "guid", it.id, sizeof(it.id));
        xml_tag_text(gt, i1, "title", it.title, sizeof(it.title));
        xml_tag_text(gt, i1, "description", it.desc, sizeof(it.desc));
        xml_tag_text(gt, i1, "pubDate", it.pub, sizeof(it.pub));
        if (!it.id[0]) snprintf(it.id, sizeof(it.id), "%s", it.title);
        it.disc = detect_discipline(it.title, it.desc);

        if (it.title[0]) items[count++] = it;
        p = i1 + 7;
    }
    return count;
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

static void extract_hhmm(const char *pub, char *out, size_t cap) {
    /* Try to pull HH:MM from RFC822 pubDate e.g. "Wed, 09 Dec 2026 14:22:10 +0100" */
    for (size_t i = 0; pub[i] && pub[i + 4]; i++) {
        if (isdigit((unsigned char)pub[i]) && isdigit((unsigned char)pub[i + 1]) &&
            pub[i + 2] == ':' &&
            isdigit((unsigned char)pub[i + 3]) && isdigit((unsigned char)pub[i + 4])) {
            snprintf(out, cap, "%.5s", pub + i);
            return;
        }
    }
    snprintf(out, cap, "P2000");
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
        "POST /api/v1/marketplace/apps/p2000/state HTTP/1.0\r\n"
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

static void post_popup(const char *id, const char *title) {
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
    json_escape(title, emsg, sizeof(emsg));
    unsigned int h = 0;
    for (const char *p = id; *p; p++) h = h * 31u + (unsigned char)*p;
    snprintf(body, sizeof(body),
        "{\"id\":\"p2-%08x\",\"title\":\"P2000\",\"text\":\"%s\","
        "\"sender\":\"P2000\",\"icon\":\"bell\",\"priority\":\"normal\",\"timeout\":60}",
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

static int write_state_file(const char *path, const p2000_item_t *items, int n, time_t now) {
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;

    char ec[96];
    json_escape(g_city, ec, sizeof(ec));
    fprintf(f, "{\"updated\":%ld,\"count\":%d,\"city\":\"%s\",\"source\":%d,\"notify\":%d,\"items\":[",
            (long)now, n, ec, g_source, g_notify);
    for (int i = 0; i < n; i++) {
        char et[384], ed[512], ep[64];
        json_escape(items[i].title, et, sizeof(et));
        json_escape(items[i].desc, ed, sizeof(ed));
        json_escape(items[i].pub, ep, sizeof(ep));
        fprintf(f, "%s{\"disc\":\"%c\",\"pub\":\"%s\",\"title\":\"%s\",\"desc\":\"%s\"}",
                i ? "," : "", items[i].disc, ep, et, ed);
    }
    fprintf(f, "]}\n");
    if (fclose(f) != 0) return -1;
    return rename(tmp, path);
}

static void fetch_and_update(void) {
    char url[256];
    build_feed_url(url, sizeof(url));
    char cmd[384];
    snprintf(cmd, sizeof(cmd),
             "/usr/bin/curl -s -k -4 -m 15 -L -A 'FreeToon-P2000/1.0' '%s'", url);

    char *buf = malloc(MAX_XML_BUF);
    if (!buf) return;
    FILE *fp = popen(cmd, "r");
    if (!fp) { free(buf); return; }

    size_t total = 0;
    while (total + 1 < MAX_XML_BUF) {
        size_t r = fread(buf + total, 1, MAX_XML_BUF - 1 - total, fp);
        if (r == 0) break;
        total += r;
    }
    buf[total] = '\0';
    int rc = pclose(fp);

    if (rc != 0 || total < 32) {
        fprintf(stderr, "[p2000] fetch failed rc=%d bytes=%zu url=%s\n", rc, total, url);
        post_to_freetoon("P2000", "Fout", "Geen verbinding", "");
        FILE *ef = fopen(STATE_PATH ".tmp", "w");
        if (ef) {
            fprintf(ef, "{\"updated\":%ld,\"count\":0,\"error\":1,\"items\":[]}\n", (long)time(NULL));
            fclose(ef);
            rename(STATE_PATH ".tmp", STATE_PATH);
        }
        free(buf);
        return;
    }

    p2000_item_t items[MAX_ITEMS];
    int n = parse_rss(buf, items, MAX_ITEMS);
    free(buf);

    write_state_file(STATE_PATH, items, n, time(NULL));

    const char *tile_title = g_city[0] ? g_city : "P2000";
    if (n > 0) {
        char hhmm[16], sub[64];
        extract_hhmm(items[0].pub, hhmm, sizeof(hhmm));
        snprintf(sub, sizeof(sub), "%.44s", items[0].title);
        post_to_freetoon(tile_title, hhmm, sub, g_notify ? items[0].title : "");
        if (g_notify && strcmp(g_last_id, items[0].id) != 0) {
            post_popup(items[0].id, items[0].title);
            snprintf(g_last_id, sizeof(g_last_id), "%s", items[0].id);
            FILE *lf = fopen(LAST_ID_PATH, "w");
            if (lf) { fprintf(lf, "%s\n", g_last_id); fclose(lf); }
        }
    } else {
        post_to_freetoon(tile_title, "Geen", "Geen meldingen", "");
    }
}

static int run_bench(void) {
    snprintf(g_city, sizeof(g_city), "Bleiswijk");
    g_source = 0;
    char url[256];
    build_feed_url(url, sizeof(url));
    assert(strcmp(url, "https://sirenes.app/rss/bleiswijk") == 0);

    const char *sample =
        "<rss><channel>"
        "<item><guid>g1</guid><title><![CDATA[P 1 Brandweer Gebouw Bleiswijk]]></title>"
        "<description>Brandweer met spoed ter plaatse &amp; hulp</description>"
        "<pubDate>Wed, 09 Dec 2026 14:22:10 +0100</pubDate></item>"
        "<item><guid>g2</guid><title>A1 Ambulance Hoofdstraat</title>"
        "<description>Ambulance onderweg</description>"
        "<pubDate>Wed, 09 Dec 2026 14:10:00 +0100</pubDate></item>"
        "</channel></rss>";

    p2000_item_t items[MAX_ITEMS];
    int n = parse_rss(sample, items, MAX_ITEMS);
    assert(n == 2);
    assert(items[0].disc == 'B');
    assert(items[1].disc == 'A');
    assert(strstr(items[0].desc, "& hulp") != NULL);

    char hhmm[16];
    extract_hhmm(items[0].pub, hhmm, sizeof(hhmm));
    assert(strcmp(hhmm, "14:22") == 0);

    const char *tmp_state = "/tmp/p2000_bench_state.json";
    assert(write_state_file(tmp_state, items, n, time(NULL)) == 0);
    unlink(tmp_state);

    printf("[bench] P2000 RSS parser, discipline detection, and state writer OK\n");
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
            if (fgets(g_last_id, sizeof(g_last_id), lf)) {
                size_t l = strlen(g_last_id);
                while (l > 0 && (g_last_id[l - 1] == '\n' || g_last_id[l - 1] == '\r')) {
                    g_last_id[--l] = '\0';
                }
            }
            fclose(lf);
        }
    }
    fprintf(stderr, "[p2000] starting (city='%s' source=%d notify=%d)\n",
            g_city, g_source, g_notify);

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
