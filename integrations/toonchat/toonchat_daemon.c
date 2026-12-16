/*
 * toonchat_daemon.c — FreeToon ToonChat E2EE Companion Daemon
 *
 * - Generates/loads Ed25519 + X25519 device identity (Monocypher).
 * - Derives TC-XXXX-XXXX ID from BLAKE2b(ed_pk).
 * - Registers with the VM relay (158.178.156.110 by default, opt-in nickname directory).
 * - Encrypts/signs outgoing messages (ephemeral X25519 + XChaCha20-Poly1305 + Ed25519).
 * - Polls inbox, verifies signatures, decrypts, ACKs, supports blocklist & contacts-only mode.
 * - Writes /mnt/data/integrations/toonchat/state.json for toonchat_ui.so and updates home tile.
 *
 * Files: what must outlive an uninstall (the identity key, so the TC id stays the same; the
 * settings, contacts and messages) is in DATA_DIR, /mnt/data/integrations-data/toonchat. The
 * uninstall only empties the program folder BASE_DIR (integrations-install.sh; "remove <id>
 * --purge" also clears DATA_DIR). Up to 1.0.4 everything was in BASE_DIR: moved on start.
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <assert.h>
#include <ctype.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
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

#include "monocypher.h"
#include "monocypher-ed25519.h"

#define BASE_DIR        "/mnt/data/integrations/toonchat"        /* program + runtime files */
#define DATA_PARENT     "/mnt/data/integrations-data"
#define DATA_DIR        DATA_PARENT "/toonchat"                   /* kept on uninstall */
#define CONF_PATH       DATA_DIR "/toonchat.conf"
#define KEY_PATH        DATA_DIR "/identity.key"
#define CONTACTS_PATH   DATA_DIR "/contacts.tsv"
#define MSGS_PATH       DATA_DIR "/messages.tsv"
#define STATE_PATH      BASE_DIR "/state.json"
#define CMD_TRIG_PATH   BASE_DIR "/cmd.trig"
#define RELOAD_TRIG     BASE_DIR "/reload.trig"
#define TOONUI_CFG_PATH "/mnt/data/toonui.cfg"

#define DEFAULT_RELAY   "http://158.178.156.110/toonchat"
#define MAX_CONTACTS    64
#define MAX_MSGS        80
#define MAX_DIR         30
#define MAX_MSG_LEN     512

typedef struct {
    char id[20];
    char nick[36];
    char ed_pk[65];
    char x_pk[65];
    int  blocked;
    int  gone;          /* the relay no longer knows this id (not seen for 30 days, or removed);
                           not saved: checked again on every start and every 6 hours */
} tc_contact_t;

typedef struct {
    char msg_id[64];
    char peer_id[20];
    char peer_nick[36];
    int  outgoing;
    int  read;
    long ts;
    char text[MAX_MSG_LEN];
} tc_msg_t;

typedef struct {
    char id[20];
    char nick[36];
    char ed_pk[65];
    char x_pk[65];
} tc_dir_entry_t;

static volatile int g_running = 1;
static char g_relay_url[192] = DEFAULT_RELAY;
static char g_nick[36] = "";
static int  g_discoverable = 0;
static int  g_contacts_only = 0;
static int  g_notify = 1;
static int  g_poll_sec = 10;
static time_t g_conf_mtime = 0;

static uint8_t g_ed_sk[64], g_ed_pk[32];
static uint8_t g_x_sk[32],  g_x_pk[32];
static char g_ed_pk_hex[65], g_x_pk_hex[65];
static char g_my_id[20] = "";
static int  g_registered = 0;
static int  g_unread = 0;

static tc_contact_t g_contacts[MAX_CONTACTS];
static int g_n_contacts = 0;
static tc_msg_t g_msgs[MAX_MSGS];
static int g_n_msgs = 0;
static tc_dir_entry_t g_dir[MAX_DIR];
static int g_n_dir = 0;

static char g_tile_val[64] = "";
static char g_tile_sub[128] = "";

static void on_signal(int sig) {
    (void)sig;
    g_running = 0;
}

static void to_hex(const uint8_t *in, size_t n, char *out) {
    static const char hx[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[i * 2]     = hx[(in[i] >> 4) & 0xf];
        out[i * 2 + 1] = hx[in[i] & 0xf];
    }
    out[n * 2] = '\0';
}

static int from_hex(const char *in, uint8_t *out, size_t n) {
    if (!in || strlen(in) < n * 2) return -1;
    for (size_t i = 0; i < n; i++) {
        unsigned int v = 0;
        if (sscanf(in + i * 2, "%2x", &v) != 1) return -1;
        out[i] = (uint8_t)v;
    }
    return 0;
}

static int random_bytes(uint8_t *out, size_t n) {
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f) return -1;
    size_t r = fread(out, 1, n, f);
    fclose(f);
    return (r == n) ? 0 : -1;
}

static void derive_id_from_ed_pk(const uint8_t ed_pk[32], char out[20]) {
    uint8_t h[32];
    crypto_blake2b(h, sizeof(h), ed_pk, 32);
    snprintf(out, 20, "TC-%02X%02X-%02X%02X", h[0], h[1], h[2], h[3]);
}

static void json_escape(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (; in && *in && o + 6 < cap; in++) {
        unsigned char c = (unsigned char)*in;
        if (c == '"')       { memcpy(out + o, "\\\"", 2); o += 2; }
        else if (c == '\\') { memcpy(out + o, "\\\\", 2); o += 2; }
        else if (c == '\n') { memcpy(out + o, "\\n", 2);  o += 2; }
        else if (c >= 0x20) { out[o++] = (char)c; }
    }
    out[o] = '\0';
}

static void sanitize_tsv_field(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (; in && *in && o + 1 < cap; in++) {
        unsigned char c = (unsigned char)*in;
        if (c == '\t' || c == '\r' || c == '\n') out[o++] = ' ';
        else if (c >= 0x20) out[o++] = (char)c;
    }
    out[o] = '\0';
}

static void sanitize_url(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (; in && *in && o + 1 < cap; in++) {
        unsigned char c = (unsigned char)*in;
        if (isalnum(c) || c == ':' || c == '/' || c == '.' || c == '-' || c == '_') {
            out[o++] = (char)c;
        }
    }
    while (o > 0 && out[o - 1] == '/') o--;
    out[o] = '\0';
}

static int load_or_create_identity(const char *path) {
    FILE *f = fopen(path, "r");
    if (f) {
        char ed_sk_h[132] = "", ed_pk_h[68] = "", x_sk_h[68] = "", x_pk_h[68] = "";
        int ok = (fscanf(f, "%128s %64s %64s %64s", ed_sk_h, ed_pk_h, x_sk_h, x_pk_h) == 4);
        fclose(f);
        if (ok &&
            from_hex(ed_sk_h, g_ed_sk, 64) == 0 &&
            from_hex(ed_pk_h, g_ed_pk, 32) == 0 &&
            from_hex(x_sk_h,  g_x_sk,  32) == 0 &&
            from_hex(x_pk_h,  g_x_pk,  32) == 0) {
            to_hex(g_ed_pk, 32, g_ed_pk_hex);
            to_hex(g_x_pk,  32, g_x_pk_hex);
            derive_id_from_ed_pk(g_ed_pk, g_my_id);
            return 0;
        }
    }

    uint8_t seed[32];
    if (random_bytes(seed, 32) != 0 || random_bytes(g_x_sk, 32) != 0) return -1;
    crypto_ed25519_key_pair(g_ed_sk, g_ed_pk, seed);
    crypto_wipe(seed, sizeof(seed));
    crypto_x25519_public_key(g_x_pk, g_x_sk);

    to_hex(g_ed_pk, 32, g_ed_pk_hex);
    to_hex(g_x_pk,  32, g_x_pk_hex);
    derive_id_from_ed_pk(g_ed_pk, g_my_id);

    char ed_sk_h[129], x_sk_h[65];
    to_hex(g_ed_sk, 64, ed_sk_h);
    to_hex(g_x_sk,  32, x_sk_h);
    f = fopen(path, "w");
    if (f) {
        fprintf(f, "%s %s %s %s\n", ed_sk_h, g_ed_pk_hex, x_sk_h, g_x_pk_hex);
        fclose(f);
        chmod(path, 0600);
    }
    crypto_wipe(ed_sk_h, sizeof(ed_sk_h));
    crypto_wipe(x_sk_h, sizeof(x_sk_h));
    return 0;
}

static void read_config(void) {
    FILE *f = fopen(CONF_PATH, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (strncmp(line, "relay_url=", 10) == 0) {
            sanitize_url(line + 10, g_relay_url, sizeof(g_relay_url));
            if (!g_relay_url[0]) snprintf(g_relay_url, sizeof(g_relay_url), "%s", DEFAULT_RELAY);
        } else if (strncmp(line, "nickname=", 9) == 0) {
            sanitize_tsv_field(line + 9, g_nick, sizeof(g_nick));
        } else if (strncmp(line, "discoverable=", 13) == 0) {
            g_discoverable = atoi(line + 13) ? 1 : 0;
        } else if (strncmp(line, "contacts_only=", 14) == 0) {
            g_contacts_only = atoi(line + 14) ? 1 : 0;
        } else if (strncmp(line, "notify=", 7) == 0) {
            g_notify = atoi(line + 7) ? 1 : 0;
        } else if (strncmp(line, "poll_sec=", 9) == 0) {
            int v = atoi(line + 9);
            if (v < 5) v = 5;
            if (v > 300) v = 300;
            g_poll_sec = v;
        }
    }
    fclose(f);
    struct stat st;
    if (stat(CONF_PATH, &st) == 0) g_conf_mtime = st.st_mtime;
}

static void save_config(void) {
    FILE *f = fopen(CONF_PATH, "w");
    if (!f) return;
    fprintf(f, "relay_url=%s\nnickname=%s\ndiscoverable=%d\ncontacts_only=%d\nnotify=%d\npoll_sec=%d\n",
            g_relay_url, g_nick, g_discoverable, g_contacts_only, g_notify, g_poll_sec);
    fclose(f);
    struct stat st;
    if (stat(CONF_PATH, &st) == 0) g_conf_mtime = st.st_mtime;
}

static void load_contacts(void) {
    g_n_contacts = 0;
    FILE *f = fopen(CONTACTS_PATH, "r");
    if (!f) return;
    char line[320];
    while (fgets(line, sizeof(line), f) && g_n_contacts < MAX_CONTACTS) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        tc_contact_t *c = &g_contacts[g_n_contacts];
        memset(c, 0, sizeof(*c));
        char *p1 = strchr(line, '\t');
        char *p2 = p1 ? strchr(p1 + 1, '\t') : NULL;
        char *p3 = p2 ? strchr(p2 + 1, '\t') : NULL;
        char *p4 = p3 ? strchr(p3 + 1, '\t') : NULL;
        if (!p1 || !p2 || !p3 || !p4) continue;
        *p1 = *p2 = *p3 = *p4 = '\0';
        snprintf(c->id, sizeof(c->id), "%s", line);
        snprintf(c->nick, sizeof(c->nick), "%s", p1 + 1);
        snprintf(c->ed_pk, sizeof(c->ed_pk), "%s", p2 + 1);
        snprintf(c->x_pk, sizeof(c->x_pk), "%s", p3 + 1);
        c->blocked = atoi(p4 + 1) ? 1 : 0;
        if (c->id[0]) g_n_contacts++;
    }
    fclose(f);
}

static void save_contacts(void) {
    FILE *f = fopen(CONTACTS_PATH, "w");
    if (!f) return;
    for (int i = 0; i < g_n_contacts; i++) {
        const tc_contact_t *c = &g_contacts[i];
        fprintf(f, "%s\t%s\t%s\t%s\t%d\n", c->id, c->nick, c->ed_pk, c->x_pk, c->blocked);
    }
    fclose(f);
}

static tc_contact_t *find_contact(const char *id) {
    for (int i = 0; i < g_n_contacts; i++) {
        if (strcmp(g_contacts[i].id, id) == 0) return &g_contacts[i];
    }
    return NULL;
}

static void load_messages(void) {
    g_n_msgs = 0;
    FILE *f = fopen(MSGS_PATH, "r");
    if (!f) return;
    char line[700];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (g_n_msgs >= MAX_MSGS) {
            memmove(&g_msgs[0], &g_msgs[1], sizeof(tc_msg_t) * (MAX_MSGS - 1));
            g_n_msgs = MAX_MSGS - 1;
        }
        tc_msg_t *m = &g_msgs[g_n_msgs];
        memset(m, 0, sizeof(*m));
        char *p1 = strchr(line, '\t');
        char *p2 = p1 ? strchr(p1 + 1, '\t') : NULL;
        char *p3 = p2 ? strchr(p2 + 1, '\t') : NULL;
        char *p4 = p3 ? strchr(p3 + 1, '\t') : NULL;
        char *p5 = p4 ? strchr(p4 + 1, '\t') : NULL;
        if (!p1 || !p2 || !p3 || !p4 || !p5) continue;
        *p1 = *p2 = *p3 = *p4 = *p5 = '\0';
        char *p6 = strchr(p5 + 1, '\t');
        if (p6) *p6 = '\0';
        snprintf(m->msg_id, sizeof(m->msg_id), "%s", line);
        snprintf(m->peer_id, sizeof(m->peer_id), "%s", p1 + 1);
        snprintf(m->peer_nick, sizeof(m->peer_nick), "%s", p2 + 1);
        m->outgoing = atoi(p3 + 1) ? 1 : 0;
        m->ts = atol(p4 + 1);
        snprintf(m->text, sizeof(m->text), "%s", p5 + 1);
        m->read = p6 ? (atoi(p6 + 1) ? 1 : 0) : 1;
        g_n_msgs++;
    }
    fclose(f);
}

static void save_messages(void) {
    FILE *f = fopen(MSGS_PATH, "w");
    if (!f) return;
    for (int i = 0; i < g_n_msgs; i++) {
        const tc_msg_t *it = &g_msgs[i];
        char clean[MAX_MSG_LEN], cnick[36];
        sanitize_tsv_field(it->text, clean, sizeof(clean));
        sanitize_tsv_field(it->peer_nick, cnick, sizeof(cnick));
        fprintf(f, "%s\t%s\t%s\t%d\t%ld\t%s\t%d\n",
                it->msg_id, it->peer_id, cnick, it->outgoing, it->ts, clean, it->read);
    }
    fclose(f);
}

static void append_message(const tc_msg_t *m) {
    for (int i = 0; i < g_n_msgs; i++) {
        if (strcmp(g_msgs[i].msg_id, m->msg_id) == 0) return; /* dedup */
    }
    if (g_n_msgs >= MAX_MSGS) {
        memmove(&g_msgs[0], &g_msgs[1], sizeof(tc_msg_t) * (MAX_MSGS - 1));
        g_n_msgs = MAX_MSGS - 1;
    }
    g_msgs[g_n_msgs++] = *m;
    save_messages();
}

/* Safe HTTP GET/POST via curl without shell interpolation */
static int http_call(const char *method, const char *url, const char *json_body,
                     char *out, size_t cap) {
    int pfd[2];
    if (pipe(pfd) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); return -1; }
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        if (json_body) {
            char *argv[] = {
                "/usr/bin/curl", "-s", "-k", "-m", "8", "-X", (char *)method,
                "-H", "Content-Type: application/json",
                "--data-binary", (char *)json_body, (char *)url, NULL
            };
            execv("/usr/bin/curl", argv);
        } else {
            char *argv[] = {
                "/usr/bin/curl", "-s", "-k", "-m", "8", (char *)url, NULL
            };
            execv("/usr/bin/curl", argv);
        }
        _exit(127);
    }
    close(pfd[1]);
    size_t total = 0;
    while (total + 1 < cap) {
        ssize_t r = read(pfd[0], out + total, cap - 1 - total);
        if (r <= 0) break;
        total += (size_t)r;
    }
    out[total] = '\0';
    close(pfd[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
}

static void extract_jstr(const char *s, const char *end, const char *key,
                         char *out, size_t cap) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(s, pat);
    if (!p || p >= end) { out[0] = '\0'; return; }
    p += strlen(pat);
    size_t o = 0;
    while (p < end && *p != '"' && o + 1 < cap) {
        if (*p == '\\' && p + 1 < end) { p++; out[o++] = *p; }
        else out[o++] = *p;
        p++;
    }
    out[o] = '\0';
}

static long extract_jlong(const char *s, const char *end, const char *key) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(s, pat);
    if (!p || p >= end) return 0;
    p += strlen(pat);
    while (p < end && *p == ' ') p++;
    return atol(p);
}

static void sign_str(const char *msg, char sig_hex[129]) {
    uint8_t sig[64];
    crypto_ed25519_sign(sig, g_ed_sk, (const uint8_t *)msg, strlen(msg));
    to_hex(sig, 64, sig_hex);
}

static int e2ee_encrypt(const uint8_t recip_x_pk[32],
                        const char *sender_id, const char *recip_id,
                        const char *msg_id, long ts,
                        const uint8_t *pt, size_t pt_len,
                        uint8_t eph_pk_out[32], uint8_t nonce_out[24],
                        uint8_t *ct_out, uint8_t mac_out[16]) {
    uint8_t eph_sk[32], shared[32], key[32];
    if (random_bytes(eph_sk, 32) != 0 || random_bytes(nonce_out, 24) != 0) return -1;
    crypto_x25519_public_key(eph_pk_out, eph_sk);
    crypto_x25519(shared, eph_sk, recip_x_pk);

    uint8_t kdf_in[96];
    memcpy(kdf_in, shared, 32);
    memcpy(kdf_in + 32, eph_pk_out, 32);
    memcpy(kdf_in + 64, recip_x_pk, 32);
    crypto_blake2b(key, 32, kdf_in, sizeof(kdf_in));

    char ad[160];
    int ad_len = snprintf(ad, sizeof(ad), "%s|%s|%s|%ld", sender_id, recip_id, msg_id, ts);
    crypto_aead_lock(ct_out, mac_out, key, nonce_out,
                     (const uint8_t *)ad, (size_t)ad_len, pt, pt_len);

    crypto_wipe(eph_sk, sizeof(eph_sk));
    crypto_wipe(shared, sizeof(shared));
    crypto_wipe(key, sizeof(key));
    crypto_wipe(kdf_in, sizeof(kdf_in));
    return 0;
}

static int e2ee_decrypt(const uint8_t my_x_sk[32], const uint8_t my_x_pk[32],
                        const uint8_t eph_pk[32], const uint8_t nonce[24],
                        const char *sender_id, const char *recip_id,
                        const char *msg_id, long ts,
                        const uint8_t *ct, size_t ct_len, const uint8_t mac[16],
                        uint8_t *pt_out) {
    uint8_t shared[32], key[32], kdf_in[96];
    crypto_x25519(shared, my_x_sk, eph_pk);
    memcpy(kdf_in, shared, 32);
    memcpy(kdf_in + 32, eph_pk, 32);
    memcpy(kdf_in + 64, my_x_pk, 32);
    crypto_blake2b(key, 32, kdf_in, sizeof(kdf_in));

    char ad[160];
    int ad_len = snprintf(ad, sizeof(ad), "%s|%s|%s|%ld", sender_id, recip_id, msg_id, ts);
    int rc = crypto_aead_unlock(pt_out, mac, key, nonce,
                                (const uint8_t *)ad, (size_t)ad_len, ct, ct_len);

    crypto_wipe(shared, sizeof(shared));
    crypto_wipe(key, sizeof(key));
    crypto_wipe(kdf_in, sizeof(kdf_in));
    return rc;
}

static int post_to_freetoon(const char *title, const char *val, const char *sub) {
    if (title && val) {
        snprintf(g_tile_val, sizeof(g_tile_val), "%s", val);
        snprintf(g_tile_sub, sizeof(g_tile_sub), "%s", sub ? sub : "");
    }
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

    char et[64], ev[64], es[128];
    json_escape(title ? title : "ToonChat", et, sizeof(et));
    json_escape(val ? val : g_my_id, ev, sizeof(ev));
    json_escape(sub ? sub : "", es, sizeof(es));
    char body[512];
    int bn = snprintf(body, sizeof(body),
        "{\"title\":\"%s\",\"value\":\"%s\",\"subtitle\":\"%s\",\"alert\":\"\"}",
        et, ev, es);
    char req[1024];
    int rn = snprintf(req, sizeof(req),
        "POST /api/v1/marketplace/apps/toonchat/state HTTP/1.0\r\n"
        "Host: 127.0.0.1:10081\r\nContent-Type: application/json\r\n"
        "Content-Length: %d\r\nConnection: close\r\n\r\n%s", bn, body);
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

static unsigned int msg_notify_hash(const char *id) {
    unsigned int h = 0;
    for (const char *p = id; *p; p++) h = h * 31u + (unsigned char)*p;
    return h;
}

static void send_notify_json(const char *body) {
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

    char req[1024];
    int rn = snprintf(req, sizeof(req),
        "POST /api/notify HTTP/1.0\r\nHost: 127.0.0.1:10081\r\n"
        "Authorization: Bearer %s\r\nContent-Type: application/json\r\n"
        "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
        tok, strlen(body), body);
    ssize_t wr = send(s, req, (size_t)rn, 0);
    (void)wr;
    close(s);
}

static void post_popup(const char *id, const char *sender, const char *text) {
    if (!g_notify) return;
    char es[64], emsg[360], body[512];
    json_escape(sender, es, sizeof(es));
    json_escape(text, emsg, sizeof(emsg));
    snprintf(body, sizeof(body),
        "{\"id\":\"tc-%08x\",\"title\":\"ToonChat (%s)\",\"text\":\"%s\","
        "\"sender\":\"ToonChat\",\"icon\":\"mail\",\"priority\":\"normal\",\"timeout\":60}",
        msg_notify_hash(id), es, emsg);
    send_notify_json(body);
}

static void clear_popup(const char *id) {
    char body[64];
    snprintf(body, sizeof(body), "{\"id\":\"tc-%08x\",\"clear\":true}", msg_notify_hash(id));
    send_notify_json(body);
}

static void write_state_file(void) {
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", STATE_PATH);
    FILE *f = fopen(tmp, "w");
    if (!f) return;

    char enick[80], erelay[256];
    json_escape(g_nick, enick, sizeof(enick));
    json_escape(g_relay_url, erelay, sizeof(erelay));
    fprintf(f, "{\"my_id\":\"%s\",\"nickname\":\"%s\",\"discoverable\":%d,"
               "\"contacts_only\":%d,\"notify\":%d,\"relay_url\":\"%s\","
               "\"registered\":%d,\"unread\":%d,\"contacts\":[",
            g_my_id, enick, g_discoverable, g_contacts_only, g_notify,
            erelay, g_registered, g_unread);

    for (int i = 0; i < g_n_contacts; i++) {
        char cn[80];
        json_escape(g_contacts[i].nick, cn, sizeof(cn));
        fprintf(f, "%s{\"id\":\"%s\",\"nick\":\"%s\",\"blocked\":%d,\"gone\":%d}",
                i ? "," : "", g_contacts[i].id, cn, g_contacts[i].blocked, g_contacts[i].gone);
    }
    fprintf(f, "],\"directory\":[");
    for (int i = 0; i < g_n_dir; i++) {
        char dn[80];
        json_escape(g_dir[i].nick, dn, sizeof(dn));
        fprintf(f, "%s{\"id\":\"%s\",\"nick\":\"%s\"}", i ? "," : "", g_dir[i].id, dn);
    }
    fprintf(f, "],\"messages\":[");
    for (int i = 0; i < g_n_msgs; i++) {
        char pn[80], txt[MAX_MSG_LEN * 2];
        json_escape(g_msgs[i].peer_nick, pn, sizeof(pn));
        json_escape(g_msgs[i].text, txt, sizeof(txt));
        fprintf(f, "%s{\"id\":\"%s\",\"peer\":\"%s\",\"nick\":\"%s\","
                   "\"out\":%d,\"ts\":%ld,\"text\":\"%s\"}",
                i ? "," : "", g_msgs[i].msg_id, g_msgs[i].peer_id, pn,
                g_msgs[i].outgoing, g_msgs[i].ts, txt);
    }
    fprintf(f, "]}\n");
    if (fclose(f) == 0) rename(tmp, STATE_PATH);
}

static int register_with_relay(void) {
    long ts = (long)time(NULL);
    const char *nick = g_discoverable ? g_nick : "";
    char canonical[512], sig[129], enick[80];
    snprintf(canonical, sizeof(canonical), "register:%s:%s:%s:%d:%s:%ld",
             g_my_id, g_ed_pk_hex, g_x_pk_hex, g_discoverable, nick, ts);
    sign_str(canonical, sig);
    json_escape(nick, enick, sizeof(enick));

    char body[768], url[256], resp[512];
    snprintf(body, sizeof(body),
        "{\"id\":\"%s\",\"ed_pk\":\"%s\",\"x_pk\":\"%s\","
        "\"discoverable\":%d,\"nickname\":\"%s\",\"ts\":%ld,\"sig\":\"%s\"}",
        g_my_id, g_ed_pk_hex, g_x_pk_hex, g_discoverable, enick, ts, sig);
    snprintf(url, sizeof(url), "%s/v1/register", g_relay_url);
    if (http_call("POST", url, body, resp, sizeof(resp)) == 0 && strstr(resp, "\"ok\":true")) {
        g_registered = 1;
        return 0;
    }
    return -1;
}

static int fetch_contact_key(const char *target_id, const char *nick_hint,
                             char ed_out[65], char x_out[65], char nick_out[36]) {
    tc_contact_t *c = find_contact(target_id);
    if (c && c->ed_pk[0] && c->x_pk[0]) {
        snprintf(ed_out, 65, "%s", c->ed_pk);
        snprintf(x_out,  65, "%s", c->x_pk);
        snprintf(nick_out, 36, "%s", c->nick);
        return 0;
    }
    char url[256], resp[1024];
    snprintf(url, sizeof(url), "%s/v1/key/%s", g_relay_url, target_id);
    if (http_call("GET", url, NULL, resp, sizeof(resp)) != 0) return -1;
    const char *end = resp + strlen(resp);
    extract_jstr(resp, end, "ed_pk", ed_out, 65);
    extract_jstr(resp, end, "x_pk",  x_out,  65);
    extract_jstr(resp, end, "nickname", nick_out, 36);
    if (!nick_out[0] && nick_hint && nick_hint[0]) snprintf(nick_out, 36, "%s", nick_hint);
    if (!ed_out[0] || !x_out[0]) return -1;
    return 0;
}

static void add_or_update_contact(const char *id, const char *nick_hint) {
    char ed[65], x[65], nick[36];
    if (fetch_contact_key(id, nick_hint, ed, x, nick) != 0) return;
    tc_contact_t *c = find_contact(id);
    if (!c && g_n_contacts < MAX_CONTACTS) {
        c = &g_contacts[g_n_contacts++];
        memset(c, 0, sizeof(*c));
        snprintf(c->id, sizeof(c->id), "%s", id);
    }
    if (c) {
        snprintf(c->ed_pk, sizeof(c->ed_pk), "%s", ed);
        snprintf(c->x_pk,  sizeof(c->x_pk),  "%s", x);
        if (nick[0]) snprintf(c->nick, sizeof(c->nick), "%s", nick);
        else if (!c->nick[0]) snprintf(c->nick, sizeof(c->nick), "%s", id);
        save_contacts();
    }
}

/* A contact's nickname as the relay has it now. It was only fetched when the contact was
 * added, so someone who published a nickname later kept showing as TC-XXXX-XXXX. An empty
 * answer (nickname withdrawn, or no answer) keeps the name we have. 1 when it changed.
 * The same answer says whether the relay still knows the contact: it removes users it has
 * not seen for 30 days ("user not found"), and messages to them would go nowhere. */
static int contact_nick_set(tc_contact_t *c, const char *nick) {
    if (!c || !nick || !nick[0] || strcmp(c->nick, nick) == 0) return 0;
    snprintf(c->nick, sizeof(c->nick), "%s", nick);
    return 1;
}
static void refresh_contact_nicks(void) {
    int changed = 0;
    for (int i = 0; i < g_n_contacts; i++) {
        char url[256], resp[1024], nick[36] = "";
        snprintf(url, sizeof(url), "%s/v1/key/%s", g_relay_url, g_contacts[i].id);
        if (http_call("GET", url, NULL, resp, sizeof(resp)) != 0) continue;   /* no answer: as it was */
        int gone = strstr(resp, "user not found") != NULL;
        if (!gone && !strstr(resp, "\"ed_pk\"")) continue;                    /* some other error */
        if (g_contacts[i].gone != gone) { g_contacts[i].gone = gone; changed = 1; }
        extract_jstr(resp, resp + strlen(resp), "nickname", nick, sizeof(nick));
        changed |= contact_nick_set(&g_contacts[i], nick);
    }
    if (changed) { save_contacts(); write_state_file(); }
}

static void send_block_to_relay(const char *target_id, int block) {
    long ts = (long)time(NULL);
    const char *act = block ? "block" : "unblock";
    char canonical[160], sig[129], body[320], url[256], resp[256];
    snprintf(canonical, sizeof(canonical), "block:%s:%s:%s:%ld", g_my_id, target_id, act, ts);
    sign_str(canonical, sig);
    snprintf(body, sizeof(body),
        "{\"id\":\"%s\",\"target_id\":\"%s\",\"action\":\"%s\",\"ts\":%ld,\"sig\":\"%s\"}",
        g_my_id, target_id, act, ts, sig);
    snprintf(url, sizeof(url), "%s/v1/block", g_relay_url);
    http_call("POST", url, body, resp, sizeof(resp));
}

static void send_text_message(const char *recip_id, const char *text) {
    if (!recip_id[0] || !text[0]) return;
    tc_contact_t *c = find_contact(recip_id);
    if (!c) {
        add_or_update_contact(recip_id, "");
        c = find_contact(recip_id);
    }
    if (!c || c->blocked) return;

    uint8_t recip_x_pk[32], eph_pk[32], nonce[24], mac[16];
    if (from_hex(c->x_pk, recip_x_pk, 32) != 0) return;

    size_t pt_len = strlen(text);
    if (pt_len >= MAX_MSG_LEN) pt_len = MAX_MSG_LEN - 1;
    uint8_t ct[MAX_MSG_LEN];
    uint8_t mid_rnd[8];
    random_bytes(mid_rnd, sizeof(mid_rnd));
    char msg_id[32], mid_h[17];
    to_hex(mid_rnd, sizeof(mid_rnd), mid_h);
    long ts = (long)time(NULL);
    snprintf(msg_id, sizeof(msg_id), "tc%s", mid_h);

    if (e2ee_encrypt(recip_x_pk, g_my_id, recip_id, msg_id, ts,
                     (const uint8_t *)text, pt_len, eph_pk, nonce, ct, mac) != 0) return;

    char eph_h[65], nonce_h[49], mac_h[33], ct_h[MAX_MSG_LEN * 2 + 1];
    to_hex(eph_pk, 32, eph_h);
    to_hex(nonce,  24, nonce_h);
    to_hex(mac,    16, mac_h);
    to_hex(ct, pt_len, ct_h);

    char *canonical = malloc(MAX_MSG_LEN * 2 + 320);
    char *body      = malloc(MAX_MSG_LEN * 2 + 640);
    if (!canonical || !body) { free(canonical); free(body); return; }

    snprintf(canonical, MAX_MSG_LEN * 2 + 320,
             "send:%s:%s:%s:%s:%s:%s:%s:%ld",
             g_my_id, recip_id, msg_id, eph_h, nonce_h, ct_h, mac_h, ts);
    char sig[129];
    sign_str(canonical, sig);

    snprintf(body, MAX_MSG_LEN * 2 + 640,
        "{\"sender_id\":\"%s\",\"recipient_id\":\"%s\",\"msg_id\":\"%s\","
        "\"eph_pk\":\"%s\",\"nonce\":\"%s\",\"ct\":\"%s\",\"mac\":\"%s\","
        "\"ts\":%ld,\"sig\":\"%s\"}",
        g_my_id, recip_id, msg_id, eph_h, nonce_h, ct_h, mac_h, ts, sig);

    char url[256], resp[256];
    snprintf(url, sizeof(url), "%s/v1/send", g_relay_url);
    int sent = http_call("POST", url, body, resp, sizeof(resp)) == 0;
    if (sent && strstr(resp, "recipient not registered")) {   /* removed by the relay: not sent */
        c->gone = 1;
        write_state_file();
    }
    if (sent && strstr(resp, "\"ok\":true")) {
        c->gone = 0;
        tc_msg_t m;
        memset(&m, 0, sizeof(m));
        snprintf(m.msg_id, sizeof(m.msg_id), "%s", msg_id);
        snprintf(m.peer_id, sizeof(m.peer_id), "%s", recip_id);
        snprintf(m.peer_nick, sizeof(m.peer_nick), "%s", c->nick[0] ? c->nick : recip_id);
        m.outgoing = 1;
        m.read = 1;
        m.ts = ts;
        snprintf(m.text, sizeof(m.text), "%.*s", (int)pt_len, text);
        append_message(&m);
        write_state_file();
    }
    free(canonical);
    free(body);
}

static void ack_relay_msg(const char *msg_id) {
    long ts = (long)time(NULL);
    char canonical[160], sig[129], body[320], url[256], resp[128];
    snprintf(canonical, sizeof(canonical), "ack:%s:%s:%ld", g_my_id, msg_id, ts);
    sign_str(canonical, sig);
    snprintf(body, sizeof(body), "{\"id\":\"%s\",\"msg_id\":\"%s\",\"ts\":%ld,\"sig\":\"%s\"}",
             g_my_id, msg_id, ts, sig);
    snprintf(url, sizeof(url), "%s/v1/ack", g_relay_url);
    http_call("POST", url, body, resp, sizeof(resp));
}

static void poll_inbox(void) {
    if (!g_registered && register_with_relay() != 0) return;

    long ts = (long)time(NULL);
    char canonical[128], sig[129], body[320], url[256];
    snprintf(canonical, sizeof(canonical), "inbox:%s:%ld", g_my_id, ts);
    sign_str(canonical, sig);
    snprintf(body, sizeof(body), "{\"id\":\"%s\",\"ts\":%ld,\"sig\":\"%s\"}", g_my_id, ts, sig);
    snprintf(url, sizeof(url), "%s/v1/inbox", g_relay_url);

    char *resp = malloc(65536);
    if (!resp) return;
    if (http_call("POST", url, body, resp, 65536) != 0) { free(resp); return; }
    if (strstr(resp, "user not registered")) {      /* the relay removed us (offline > 30 days) */
        g_registered = 0;                           /* the next poll registers again, same id */
        free(resp);
        return;
    }

    const char *arr = strstr(resp, "\"messages\":[");
    if (!arr) { free(resp); return; }
    const char *p = strchr(arr, '[');
    if (!p) { free(resp); return; }
    p++;

    int got_new = 0;
    char last_sender[36] = "", last_text[96] = "";

    while (*p && *p != ']') {
        const char *o0 = strchr(p, '{');
        if (!o0) break;
        const char *o1 = strchr(o0, '}');
        if (!o1) break;

        char msg_id[64], sender_id[20], eph_h[65], nonce_h[49], mac_h[33], sig_h[129];
        char ct_h[MAX_MSG_LEN * 2 + 1];
        extract_jstr(o0, o1, "msg_id", msg_id, sizeof(msg_id));
        extract_jstr(o0, o1, "sender_id", sender_id, sizeof(sender_id));
        extract_jstr(o0, o1, "eph_pk", eph_h, sizeof(eph_h));
        extract_jstr(o0, o1, "nonce", nonce_h, sizeof(nonce_h));
        extract_jstr(o0, o1, "ct", ct_h, sizeof(ct_h));
        extract_jstr(o0, o1, "mac", mac_h, sizeof(mac_h));
        extract_jstr(o0, o1, "sig", sig_h, sizeof(sig_h));
        long mts = extract_jlong(o0, o1, "ts");

        tc_contact_t *c = find_contact(sender_id);
        int skip = (c && c->blocked) || (!c && g_contacts_only);
        if (!skip && msg_id[0] && sender_id[0]) {
            char ed_h[65], x_h[65], snick[36];
            if (fetch_contact_key(sender_id, "", ed_h, x_h, snick) == 0) {
                uint8_t sender_ed[32], sig_b[64], eph_pk[32], nonce[24], mac[16];
                uint8_t ct[MAX_MSG_LEN], pt[MAX_MSG_LEN];
                size_t ct_len = strlen(ct_h) / 2;
                if (ct_len > 0 && ct_len < MAX_MSG_LEN &&
                    from_hex(ed_h, sender_ed, 32) == 0 &&
                    from_hex(sig_h, sig_b, 64) == 0 &&
                    from_hex(eph_h, eph_pk, 32) == 0 &&
                    from_hex(nonce_h, nonce, 24) == 0 &&
                    from_hex(mac_h, mac, 16) == 0 &&
                    from_hex(ct_h, ct, ct_len) == 0) {

                    char *can = malloc(MAX_MSG_LEN * 2 + 320);
                    if (can) {
                        int clen = snprintf(can, MAX_MSG_LEN * 2 + 320,
                                            "send:%s:%s:%s:%s:%s:%s:%s:%ld",
                                            sender_id, g_my_id, msg_id, eph_h, nonce_h, ct_h, mac_h, mts);
                        if (crypto_ed25519_check(sig_b, sender_ed, (const uint8_t *)can, (size_t)clen) == 0 &&
                            e2ee_decrypt(g_x_sk, g_x_pk, eph_pk, nonce, sender_id, g_my_id,
                                         msg_id, mts, ct, ct_len, mac, pt) == 0) {
                            pt[ct_len] = '\0';
                            if (!c) { add_or_update_contact(sender_id, snick); c = find_contact(sender_id); }
                            else if (contact_nick_set(c, snick)) save_contacts();
                            if (c) c->gone = 0;
                            const char *dname = (c && c->nick[0]) ? c->nick : (snick[0] ? snick : sender_id);
                            tc_msg_t m;
                            memset(&m, 0, sizeof(m));
                            snprintf(m.msg_id, sizeof(m.msg_id), "%s", msg_id);
                            snprintf(m.peer_id, sizeof(m.peer_id), "%s", sender_id);
                            snprintf(m.peer_nick, sizeof(m.peer_nick), "%s", dname);
                            m.outgoing = 0;
                            m.read = 0;
                            m.ts = mts;
                            snprintf(m.text, sizeof(m.text), "%s", (const char *)pt);
                            append_message(&m);
                            g_unread++;
                            got_new = 1;
                            snprintf(last_sender, sizeof(last_sender), "%s", dname);
                            snprintf(last_text, sizeof(last_text), "%s", (const char *)pt);
                            post_popup(msg_id, dname, (const char *)pt);
                        }
                        free(can);
                    }
                }
            }
        }
        if (msg_id[0]) ack_relay_msg(msg_id);
        p = o1 + 1;
    }
    free(resp);

    if (got_new) {
        write_state_file();
        char val[32], sub[96];
        snprintf(val, sizeof(val), "%d nieuw", g_unread);
        snprintf(sub, sizeof(sub), "%s: %.36s", last_sender, last_text);
        post_to_freetoon("ToonChat", val, sub);
    }
}

static void search_directory(const char *q) {
    int nick_changed = 0;
    g_n_dir = 0;
    char safe_q[40];
    size_t o = 0;
    for (size_t i = 0; q && q[i] && o + 1 < sizeof(safe_q); i++) {
        if (isalnum((unsigned char)q[i]) || q[i] == '-' || q[i] == '_') safe_q[o++] = q[i];
    }
    safe_q[o] = '\0';

    char url[256], resp[16384];
    snprintf(url, sizeof(url), "%s/v1/directory?q=%s", g_relay_url, safe_q);
    if (http_call("GET", url, NULL, resp, sizeof(resp)) != 0) {
        write_state_file();
        return;
    }
    const char *p = strstr(resp, "\"users\":[");
    if (p) p = strchr(p, '[');
    if (p) {
        p++;
        while (*p && *p != ']' && g_n_dir < MAX_DIR) {
            const char *o0 = strchr(p, '{');
            if (!o0) break;
            const char *o1 = strchr(o0, '}');
            if (!o1) break;
            tc_dir_entry_t *d = &g_dir[g_n_dir];
            memset(d, 0, sizeof(*d));
            extract_jstr(o0, o1, "id", d->id, sizeof(d->id));
            extract_jstr(o0, o1, "nickname", d->nick, sizeof(d->nick));
            extract_jstr(o0, o1, "ed_pk", d->ed_pk, sizeof(d->ed_pk));
            extract_jstr(o0, o1, "x_pk", d->x_pk, sizeof(d->x_pk));
            if (d->id[0] && strcmp(d->id, g_my_id) != 0) {
                if (contact_nick_set(find_contact(d->id), d->nick)) nick_changed = 1;   /* a contact found by name */
                g_n_dir++;
            }
            p = o1 + 1;
        }
    }
    if (nick_changed) save_contacts();
    write_state_file();
}

/* "delete|<id>" (long press on a chat): its messages go, and the contact too unless it is
 * blocked - the block must stay, and without the contact it could not be lifted on the Toon. */
static void delete_chat(const char *peer) {
    if (!peer[0]) return;
    int n = 0, unread = 0;
    for (int i = 0; i < g_n_msgs; i++) {
        tc_msg_t *m = &g_msgs[i];
        if (strcmp(m->peer_id, peer) == 0) {
            if (!m->outgoing && !m->read) clear_popup(m->msg_id);   /* its FreeToon notice too */
            continue;
        }
        if (!m->outgoing && !m->read) unread++;
        if (n != i) g_msgs[n] = *m;
        n++;
    }
    g_n_msgs = n;
    save_messages();
    tc_contact_t *c = find_contact(peer);
    if (c && !c->blocked) {
        int k = (int)(c - g_contacts);
        memmove(&g_contacts[k], &g_contacts[k + 1], sizeof(g_contacts[0]) * (size_t)(g_n_contacts - k - 1));
        g_n_contacts--;
        save_contacts();
    }
    g_unread = unread;
    write_state_file();
    if (g_unread > 0) {
        char val[32];
        snprintf(val, sizeof(val), "%d nieuw", g_unread);
        post_to_freetoon("ToonChat", val, g_my_id);
    } else {
        post_to_freetoon("ToonChat", g_registered ? "Online" : "Offline", g_my_id);
    }
    fprintf(stderr, "[toonchat] deleted the chat with %s\n", peer);
}

static void handle_cmd_trig(void) {
    FILE *f = fopen(CMD_TRIG_PATH, "r");
    if (!f) return;
    char line[700];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (strncmp(line, "send|", 5) == 0) {
            char *sep = strchr(line + 5, '|');
            if (sep) { *sep = '\0'; send_text_message(line + 5, sep + 1); }
        } else if (strncmp(line, "add|", 4) == 0) {
            char *sep = strchr(line + 4, '|');
            if (sep) { *sep = '\0'; add_or_update_contact(line + 4, sep + 1); }
            else add_or_update_contact(line + 4, "");
            write_state_file();
        } else if (strncmp(line, "block|", 6) == 0) {
            tc_contact_t *c = find_contact(line + 6);
            if (!c) { add_or_update_contact(line + 6, ""); c = find_contact(line + 6); }
            if (c) { c->blocked = 1; save_contacts(); }
            send_block_to_relay(line + 6, 1);
            write_state_file();
        } else if (strncmp(line, "unblock|", 8) == 0) {
            tc_contact_t *c = find_contact(line + 8);
            if (c) { c->blocked = 0; save_contacts(); }
            send_block_to_relay(line + 8, 0);
            write_state_file();
        } else if (strncmp(line, "delete|", 7) == 0) {
            delete_chat(line + 7);
        } else if (strncmp(line, "search|", 7) == 0) {
            search_directory(line + 7);
        } else if (strcmp(line, "register") == 0) {
            register_with_relay();
            write_state_file();
        } else if (strncmp(line, "markread|", 9) == 0) {
            const char *peer = line + 9;
            int changed = 0, rem_unread = 0;
            for (int i = 0; i < g_n_msgs; i++) {
                if (!g_msgs[i].outgoing && !g_msgs[i].read) {
                    if (!peer[0] || strcmp(g_msgs[i].peer_id, peer) == 0) {
                        clear_popup(g_msgs[i].msg_id);
                        g_msgs[i].read = 1;
                        changed = 1;
                    } else {
                        rem_unread++;
                    }
                }
            }
            if (changed) save_messages();
            g_unread = rem_unread;
            write_state_file();
            if (g_unread > 0) {
                char val[32];
                snprintf(val, sizeof(val), "%d nieuw", g_unread);
                post_to_freetoon("ToonChat", val, g_my_id);
            } else {
                post_to_freetoon("ToonChat", g_registered ? "Online" : "Offline", g_my_id);
            }
        } else if (strcmp(line, "markread") == 0) {
            g_unread = 0;
            write_state_file();
            post_to_freetoon("ToonChat", g_registered ? "Online" : "Offline", g_my_id);
        }
    }
    fclose(f);
    unlink(CMD_TRIG_PATH);
}

static int run_bench(void) {
    uint8_t s1[32], s2[32], ed_sk1[64], ed_pk1[32], x_sk1[32], x_pk1[32];
    uint8_t ed_sk2[64], ed_pk2[32], x_sk2[32], x_pk2[32];
    for (int i = 0; i < 32; i++) { s1[i] = (uint8_t)(i + 1); s2[i] = (uint8_t)(i + 33); }
    crypto_ed25519_key_pair(ed_sk1, ed_pk1, s1);
    crypto_ed25519_key_pair(ed_sk2, ed_pk2, s2);
    memcpy(x_sk1, s1, 32); crypto_x25519_public_key(x_pk1, x_sk1);
    memcpy(x_sk2, s2, 32); crypto_x25519_public_key(x_pk2, x_sk2);

    char id1[20], id2[20];
    derive_id_from_ed_pk(ed_pk1, id1);
    derive_id_from_ed_pk(ed_pk2, id2);
    assert(strncmp(id1, "TC-", 3) == 0 && strcmp(id1, id2) != 0);

    const char *plain = "Hallo vanaf Toon 1!";
    size_t pt_len = strlen(plain);
    uint8_t eph_pk[32], nonce[24], mac[16], ct[64], out[64];
    assert(e2ee_encrypt(x_pk2, id1, id2, "tc001", 1700000000,
                        (const uint8_t *)plain, pt_len, eph_pk, nonce, ct, mac) == 0);

    uint8_t sig[64];
    const char *hdr = "send-test";
    crypto_ed25519_sign(sig, ed_sk1, (const uint8_t *)hdr, strlen(hdr));
    assert(crypto_ed25519_check(sig, ed_pk1, (const uint8_t *)hdr, strlen(hdr)) == 0);

    assert(e2ee_decrypt(x_sk2, x_pk2, eph_pk, nonce, id1, id2, "tc001", 1700000000,
                        ct, pt_len, mac, out) == 0);
    out[pt_len] = '\0';
    assert(strcmp((const char *)out, plain) == 0);

    /* Tamper check */
    ct[0] ^= 0xff;
    assert(e2ee_decrypt(x_sk2, x_pk2, eph_pk, nonce, id1, id2, "tc001", 1700000000,
                        ct, pt_len, mac, out) != 0);

    printf("[bench] ToonChat Ed25519 + X25519 + XChaCha20-Poly1305 E2EE OK (%s -> %s)\n", id1, id2);
    return 0;
}

/* Copy src to dst (for a rename across file systems); 0 when done. */
static int copy_file(const char *src, const char *dst) {
    FILE *in = fopen(src, "rb");
    if (!in) return -1;
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return -1; }
    char buf[4096];
    size_t n;
    int ok = 1;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0)
        if (fwrite(buf, 1, n, out) != n) { ok = 0; break; }
    if (ferror(in)) ok = 0;
    fclose(in);
    if (fclose(out) != 0) ok = 0;
    if (!ok) { unlink(dst); return -1; }
    return 0;
}

/* The data folder, and the files of 1.0.4 and older moved into it from the program folder
 * (which an uninstall deletes). A file already in DATA_DIR wins: it is never overwritten. */
static void data_dir_prepare(void) {
    static const char *const FILES[] = { "identity.key", "toonchat.conf", "contacts.tsv", "messages.tsv" };
    mkdir(DATA_PARENT, 0755);
    mkdir(DATA_DIR, 0700);                       /* the private key is in here */
    for (size_t i = 0; i < sizeof FILES / sizeof FILES[0]; i++) {
        char from[160], to[160];
        snprintf(from, sizeof from, "%s/%s", BASE_DIR, FILES[i]);
        snprintf(to, sizeof to, "%s/%s", DATA_DIR, FILES[i]);
        if (access(from, F_OK) != 0 || access(to, F_OK) == 0) continue;
        if (rename(from, to) == 0 || (copy_file(from, to) == 0 && unlink(from) == 0)) {
            if (i == 0) chmod(to, 0600);
            fprintf(stderr, "[toonchat] moved %s to %s\n", FILES[i], DATA_DIR);
        } else {
            fprintf(stderr, "[toonchat] could not move %s to %s; using a new file there\n", FILES[i], DATA_DIR);
        }
    }
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--bench") == 0) return run_bench();
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    mkdir(BASE_DIR, 0755);
    data_dir_prepare();

    if (load_or_create_identity(KEY_PATH) != 0) {
        fprintf(stderr, "[toonchat] failed to load/create identity\n");
        return 1;
    }
    read_config();
    if (access(CONF_PATH, F_OK) != 0) save_config();
    load_contacts();
    load_messages();

    fprintf(stderr, "[toonchat] starting id=%s relay=%s discoverable=%d\n",
            g_my_id, g_relay_url, g_discoverable);

    register_with_relay();
    refresh_contact_nicks();
    write_state_file();
    post_to_freetoon("ToonChat", g_registered ? "Online" : "Offline", g_my_id);

    time_t last_poll = 0;
    time_t last_tile = time(NULL);
    time_t last_nicks = time(NULL);
    while (g_running) {
        time_t now = time(NULL);
        struct stat st;
        if (stat(CONF_PATH, &st) == 0 && st.st_mtime != g_conf_mtime) {
            read_config();
            register_with_relay();
            write_state_file();
        }
        if (access(RELOAD_TRIG, F_OK) == 0) {
            unlink(RELOAD_TRIG);
            read_config();
            register_with_relay();
            write_state_file();
        }
        if (access(CMD_TRIG_PATH, F_OK) == 0) {
            handle_cmd_trig();
        }
        if (now - last_poll >= g_poll_sec) {
            poll_inbox();
            last_poll = time(NULL);
        }
        if (now - last_nicks >= 6 * 3600) {             /* nicknames published or changed since */
            refresh_contact_nicks();
            last_nicks = now;
        }
        if (now - last_tile >= 30) {
            if (g_unread > 0) {
                char val[32];
                snprintf(val, sizeof(val), "%d nieuw", g_unread);
                post_to_freetoon("ToonChat", val, g_tile_sub);
            } else {
                post_to_freetoon("ToonChat", g_registered ? "Online" : "Offline", g_my_id);
            }
            last_tile = now;
        }
        usleep(250000);
    }
    return 0;
}
