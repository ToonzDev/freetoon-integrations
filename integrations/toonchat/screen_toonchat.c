/*
 * screen_toonchat.c — FreeToon ToonChat E2EE UI Plugin
 */

#define _GNU_SOURCE
#include "lvgl/lvgl.h"
#include "screens.h"
#include "display.h"
#include "i18n.h"
#include "settings.h"
#include "theme.h"
#include "plugin_abi.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

FT_PLUGIN_DECLARE_ABI(
    FT_SETTINGS_FIELD(home_light_mode));

#define BASE_DIR    "/mnt/data/integrations/toonchat"
/* Settings live in the data folder, which an uninstall keeps (see toonchat_daemon.c);
 * up to 1.0.4 they were in BASE_DIR, read as long as the daemon has not moved them yet. */
#define DATA_DIR    "/mnt/data/integrations-data/toonchat"
#define CONF_PATH   DATA_DIR "/toonchat.conf"
#define CONF_OLD    BASE_DIR "/toonchat.conf"
#define STATE_PATH  BASE_DIR "/state.json"
#define CMD_TRIG    BASE_DIR "/cmd.trig"
#define RELOAD_TRIG BASE_DIR "/reload.trig"

static char s_relay[192] = "http://158.178.156.110/toonchat";
static char s_nick[36] = "";
static int  s_discoverable = 0;
static int  s_contacts_only = 0;
static int  s_notify = 1;
static char s_my_id[20] = "";
static int  s_registered = 0;
static char s_active_peer[20] = "";
static char s_active_nick[36] = "";     /* its nickname (contacts list), shown above the chat */
static int  s_active_gone = 0;          /* the relay no longer knows it: only deleting is possible */
static char s_last_marked_peer[20] = "";
static time_t s_last_marked_mtime = 0;

static lv_obj_t * s_modal = NULL;
static lv_obj_t * s_lbl_id = NULL;
static lv_obj_t * s_contacts_cont = NULL;
static lv_obj_t * s_lbl_peer = NULL;
static lv_obj_t * s_btn_block = NULL;
static lv_obj_t * s_lbl_block = NULL;
static lv_obj_t * s_msgs_cont = NULL;
static lv_obj_t * s_ta_msg = NULL;
static lv_obj_t * s_btn_send = NULL;
static lv_obj_t * s_msg_kb = NULL;

static lv_obj_t * s_dir_modal = NULL;
static lv_obj_t * s_ta_search = NULL;
static lv_obj_t * s_dir_list = NULL;
static lv_obj_t * s_dir_kb = NULL;

static lv_obj_t * s_cfg_modal = NULL;
static lv_obj_t * s_ta_relay = NULL;
static lv_obj_t * s_ta_nick = NULL;
static lv_obj_t * s_btn_disc = NULL;
static lv_obj_t * s_lbl_disc = NULL;
static lv_obj_t * s_btn_conly = NULL;
static lv_obj_t * s_lbl_conly = NULL;
static lv_obj_t * s_btn_notify = NULL;
static lv_obj_t * s_lbl_notify = NULL;
static lv_obj_t * s_cfg_kb = NULL;
static int s_cfg_disc = 0, s_cfg_conly = 0, s_cfg_notify = 1;

static lv_timer_t * s_poll_timer = NULL;
static long s_last_mtime = 0;
static int s_active_peer_blocked = 0;

static void load_state_and_refresh(void);

static void send_cmd(const char *cmd) {
    mkdir(BASE_DIR, 0755);
    FILE *f = fopen(CMD_TRIG, "a");
    if (f) {
        fprintf(f, "%s\n", cmd);
        fclose(f);
    }
}

static void read_config(void) {
    FILE *f = fopen(CONF_PATH, "r");
    if (!f) f = fopen(CONF_OLD, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (strncmp(line, "relay_url=", 10) == 0) snprintf(s_relay, sizeof(s_relay), "%s", line + 10);
        else if (strncmp(line, "nickname=", 9) == 0) snprintf(s_nick, sizeof(s_nick), "%s", line + 9);
        else if (strncmp(line, "discoverable=", 13) == 0) s_discoverable = atoi(line + 13) ? 1 : 0;
        else if (strncmp(line, "contacts_only=", 14) == 0) s_contacts_only = atoi(line + 14) ? 1 : 0;
        else if (strncmp(line, "notify=", 7) == 0) s_notify = atoi(line + 7) ? 1 : 0;
    }
    fclose(f);
}

static void save_config_and_trigger(void) {
    mkdir("/mnt/data/integrations-data", 0755);
    mkdir(DATA_DIR, 0700);
    FILE *f = fopen(CONF_PATH, "w");
    if (f) {
        fprintf(f, "relay_url=%s\nnickname=%s\ndiscoverable=%d\ncontacts_only=%d\nnotify=%d\npoll_sec=10\n",
                s_relay, s_nick, s_discoverable, s_contacts_only, s_notify);
        fclose(f);
    }
    FILE *t = fopen(RELOAD_TRIG, "w");
    if (t) { fprintf(t, "1\n"); fclose(t); }
}

static int json_get_int(const char *s, const char *key, int def) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(s, pat);
    return p ? atoi(p + strlen(pat)) : def;
}

static int json_get_str(const char *obj, const char *end, const char *key,
                        char *out, size_t cap) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(obj, pat);
    if (!p || p >= end) { out[0] = '\0'; return 0; }
    p += strlen(pat);
    size_t o = 0;
    while (p < end && *p != '"' && o + 1 < cap) {
        if (*p == '\\' && p + 1 < end) {
            p++;
            out[o++] = (*p == 'n') ? '\n' : *p;
        } else {
            out[o++] = *p;
        }
        p++;
    }
    out[o] = '\0';
    return 1;
}

static void on_close_click(lv_event_t *e) { (void)e; ui_pop(); }
static void on_refresh_click(lv_event_t *e) { (void)e; load_state_and_refresh(); }

static void on_contact_click(lv_event_t *e) {
    const char *id = (const char *)lv_event_get_user_data(e);
    if (id) {
        snprintf(s_active_peer, sizeof(s_active_peer), "%s", id);
        load_state_and_refresh();
    }
}

/* ---- Long press on a chat on the left: delete it with its messages ---- */
static lv_obj_t * s_del_modal = NULL;
static char       s_del_peer[20] = "";

static void on_del_close(lv_event_t *e) {
    (void)e;
    if (s_del_modal) { lv_obj_del_async(s_del_modal); s_del_modal = NULL; }
}
static void on_del_ok(lv_event_t *e) {
    (void)e;
    if (s_del_peer[0]) {
        char cmd[48];
        snprintf(cmd, sizeof(cmd), "delete|%s", s_del_peer);
        send_cmd(cmd);
        if (strcmp(s_active_peer, s_del_peer) == 0) s_active_peer[0] = '\0';   /* the next one is picked */
    }
    on_del_close(NULL);
}
static lv_obj_t * del_btn(lv_obj_t *p, const char *text, uint32_t bg, lv_align_t al, lv_event_cb_t cb) {
    lv_obj_t *b = lv_btn_create(p);
    lv_obj_set_size(b, SX(220), SY(56));
    lv_obj_align(b, al, 0, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, SF(18), 0);
    lv_obj_center(l);
    return b;
}
static void on_contact_long(lv_event_t *e) {
    const char *id = (const char *)lv_event_get_user_data(e);
    if (!id || !id[0] || s_del_modal || !s_modal) return;
    snprintf(s_del_peer, sizeof(s_del_peer), "%s", id);
    s_del_modal = lv_obj_create(s_modal);                  /* backdrop: eats taps behind it */
    lv_obj_remove_style_all(s_del_modal);
    lv_obj_set_size(s_del_modal, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(s_del_modal, 0, 0);
    lv_obj_set_style_bg_color(s_del_modal, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_del_modal, LV_OPA_60, 0);
    lv_obj_add_flag(s_del_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s_del_modal, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *p = lv_obj_create(s_del_modal);
    lv_obj_set_size(p, SX(560), SY(250));
    lv_obj_center(p);
    lv_obj_set_style_bg_color(p, lv_color_hex(THEME_CARD_BG), 0);
    lv_obj_set_style_radius(p, 14, 0);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *t = lv_label_create(p);
    lv_obj_set_width(t, SX(520));
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_label_set_text_fmt(t, "Gesprek met %s verwijderen?", id);
    lv_obj_set_style_text_font(t, SF(22), 0);
    lv_obj_set_style_text_color(t, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 0, 0);

    lv_obj_t *b = lv_label_create(p);
    lv_obj_set_width(b, SX(520));
    lv_label_set_long_mode(b, LV_LABEL_LONG_WRAP);
    lv_label_set_text(b, "Alle berichten van dit gesprek worden gewist. Een geblokkeerd contact "
                         "blijft in de lijst, zodat de blokkade blijft en je die later kunt opheffen.");
    lv_obj_set_style_text_font(b, SF(16), 0);
    lv_obj_set_style_text_color(b, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_align(b, LV_ALIGN_TOP_LEFT, 0, SY(64));

    del_btn(p, "Annuleren", THEME_BTN_BG, LV_ALIGN_BOTTOM_LEFT, on_del_close);
    del_btn(p, "Verwijderen", 0xdc2626, LV_ALIGN_BOTTOM_RIGHT, on_del_ok);
}

static void on_block_click(lv_event_t *e) {
    (void)e;
    if (!s_active_peer[0]) return;
    char cmd[48];
    snprintf(cmd, sizeof(cmd), "%s|%s",
             s_active_peer_blocked ? "unblock" : "block", s_active_peer);
    send_cmd(cmd);
}

static void layout_compose(int kb_open) {
    int kb_h = kb_open ? SY(210) : 0;
    int compose_h = SY(46);
    int cy = LV_VER_RES - kb_h - compose_h - SY(12);
    if (s_ta_msg) lv_obj_set_y(s_ta_msg, cy);
    if (s_btn_send) lv_obj_set_y(s_btn_send, cy);
    if (s_msgs_cont) {
        int msgs_y = lv_obj_get_y(s_msgs_cont);
        int msgs_h = cy - msgs_y - SY(8);
        if (msgs_h < SY(40)) msgs_h = SY(40);
        lv_obj_set_height(s_msgs_cont, msgs_h);
        lv_obj_update_layout(s_msgs_cont);
        lv_obj_scroll_to_y(s_msgs_cont, LV_COORD_MAX, LV_ANIM_OFF);
    }
}

static void on_msg_kb_close(lv_event_t *e) {
    (void)e;
    if (s_msg_kb) { lv_obj_del(s_msg_kb); s_msg_kb = NULL; }
    layout_compose(0);
}

static void on_send_click(lv_event_t *e) {
    (void)e;
    if (!s_active_peer[0] || !s_ta_msg || s_active_gone) return;
    const char *txt = lv_textarea_get_text(s_ta_msg);
    if (!txt || !txt[0]) return;
    char cmd[640];
    snprintf(cmd, sizeof(cmd), "send|%s|%s", s_active_peer, txt);
    send_cmd(cmd);
    lv_textarea_set_text(s_ta_msg, "");
    on_msg_kb_close(NULL);
}

static void on_msg_ta_click(lv_event_t *e) {
    (void)e;
    if (s_msg_kb) return;
    s_msg_kb = lv_keyboard_create(s_modal);
    lv_obj_set_size(s_msg_kb, LV_PCT(100), SY(210));
    lv_obj_align(s_msg_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_msg_kb, s_ta_msg);
    lv_obj_add_event_cb(s_msg_kb, on_msg_kb_close, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(s_msg_kb, on_msg_kb_close, LV_EVENT_CANCEL, NULL);
    layout_compose(1);
}

/* ---- Directory / Add Contact Modal ---- */
static void on_dir_close(lv_event_t *e) {
    (void)e;
    if (s_dir_modal) { lv_obj_del(s_dir_modal); s_dir_modal = NULL; s_dir_list = NULL; s_dir_kb = NULL; }
}

static void on_dir_search(lv_event_t *e) {
    (void)e;
    if (!s_ta_search) return;
    char cmd[96];
    snprintf(cmd, sizeof(cmd), "search|%s", lv_textarea_get_text(s_ta_search));
    send_cmd(cmd);
}

static void on_dir_add_direct(lv_event_t *e) {
    (void)e;
    if (!s_ta_search) return;
    const char *id = lv_textarea_get_text(s_ta_search);
    if (!id || strlen(id) < 8) return;
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "add|%s", id);
    send_cmd(cmd);
    snprintf(s_active_peer, sizeof(s_active_peer), "%s", id);
    on_dir_close(NULL);
}

static void on_dir_pick(lv_event_t *e) {
    const char *id = (const char *)lv_event_get_user_data(e);
    if (!id) return;
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "add|%s", id);
    send_cmd(cmd);
    snprintf(s_active_peer, sizeof(s_active_peer), "%s", id);
    on_dir_close(NULL);
}

static void on_dir_open(lv_event_t *e) {
    (void)e;
    if (s_dir_modal) return;
    s_dir_modal = lv_obj_create(s_modal);
    lv_obj_set_size(s_dir_modal, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(s_dir_modal, 0, 0);
    lv_obj_set_style_bg_color(s_dir_modal, lv_color_hex(THEME_BG), 0);
    lv_obj_set_style_border_width(s_dir_modal, 0, 0);
    lv_obj_clear_flag(s_dir_modal, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *lbl = lv_label_create(s_dir_modal);
    lv_label_set_text(lbl, "Contact toevoegen (TC-ID of bijnaam in lijst):");
    lv_obj_set_style_text_font(lbl, SF(16), 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_pos(lbl, SX(16), SY(10));

    s_ta_search = lv_textarea_create(s_dir_modal);
    lv_textarea_set_one_line(s_ta_search, true);
    lv_textarea_set_placeholder_text(s_ta_search, "Bijnaam of TC-XXXX-XXXX");
    lv_obj_set_size(s_ta_search, SX(380), SY(42));
    lv_obj_set_pos(s_ta_search, SX(16), SY(42));

    lv_obj_t *b_srch = lv_btn_create(s_dir_modal);
    lv_obj_set_size(b_srch, SX(130), SY(42));
    lv_obj_set_pos(b_srch, SX(408), SY(42));
    lv_obj_set_style_bg_color(b_srch, lv_color_hex(0x2563eb), 0);
    lv_obj_add_event_cb(b_srch, on_dir_search, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ls = lv_label_create(b_srch);
    lv_label_set_text(ls, "Zoek lijst");
    lv_obj_center(ls);

    lv_obj_t *b_add = lv_btn_create(s_dir_modal);
    lv_obj_set_size(b_add, SX(150), SY(42));
    lv_obj_set_pos(b_add, SX(548), SY(42));
    lv_obj_set_style_bg_color(b_add, lv_color_hex(0x16a34a), 0);
    lv_obj_add_event_cb(b_add, on_dir_add_direct, LV_EVENT_CLICKED, NULL);
    lv_obj_t *la = lv_label_create(b_add);
    lv_label_set_text(la, "Voeg ID toe");
    lv_obj_center(la);

    lv_obj_t *b_can = lv_btn_create(s_dir_modal);
    lv_obj_set_size(b_can, SX(100), SY(42));
    lv_obj_align(b_can, LV_ALIGN_TOP_RIGHT, SX(-14), SY(42));
    lv_obj_set_style_bg_color(b_can, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_add_event_cb(b_can, on_dir_close, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lc = lv_label_create(b_can);
    lv_label_set_text(lc, "Sluit");
    lv_obj_center(lc);

    s_dir_list = lv_obj_create(s_dir_modal);
    lv_obj_set_size(s_dir_list, LV_HOR_RES - SX(32), SY(260));
    lv_obj_set_pos(s_dir_list, SX(16), SY(96));
    lv_obj_set_style_bg_color(s_dir_list, lv_color_hex(THEME_CARD_BG), 0);
    lv_obj_set_style_border_width(s_dir_list, 0, 0);
    lv_obj_set_flex_flow(s_dir_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_dir_list, SY(6), 0);

    s_dir_kb = lv_keyboard_create(s_dir_modal);
    lv_obj_set_size(s_dir_kb, LV_PCT(100), SY(205));
    lv_obj_align(s_dir_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_dir_kb, s_ta_search);

    send_cmd("search|");
    load_state_and_refresh();
}

/* ---- Settings Modal ---- */
static void on_cfg_ta_focus(lv_event_t *e) {
    if (s_cfg_kb) lv_keyboard_set_textarea(s_cfg_kb, lv_event_get_target(e));
}

static void update_cfg_toggles(void) {
    if (s_lbl_disc && s_btn_disc) {
        lv_label_set_text(s_lbl_disc, s_cfg_disc ? "Lijst (opt-in): AAN" : "Lijst (opt-in): UIT");
        lv_obj_set_style_bg_color(s_btn_disc, lv_color_hex(s_cfg_disc ? 0x16a34a : THEME_BTN_BG), 0);
    }
    if (s_lbl_conly && s_btn_conly) {
        lv_label_set_text(s_lbl_conly, s_cfg_conly ? "Alleen contacten: AAN" : "Alleen contacten: UIT");
        lv_obj_set_style_bg_color(s_btn_conly, lv_color_hex(s_cfg_conly ? 0x16a34a : THEME_BTN_BG), 0);
    }
    if (s_lbl_notify && s_btn_notify) {
        lv_label_set_text(s_lbl_notify, s_cfg_notify ? "Meldingen: AAN" : "Meldingen: UIT");
        lv_obj_set_style_bg_color(s_btn_notify, lv_color_hex(s_cfg_notify ? 0x16a34a : THEME_BTN_BG), 0);
    }
}

static void on_cfg_disc(lv_event_t *e)   { (void)e; s_cfg_disc = !s_cfg_disc; update_cfg_toggles(); }
static void on_cfg_conly(lv_event_t *e)  { (void)e; s_cfg_conly = !s_cfg_conly; update_cfg_toggles(); }
static void on_cfg_notify(lv_event_t *e) { (void)e; s_cfg_notify = !s_cfg_notify; update_cfg_toggles(); }

static void on_cfg_cancel(lv_event_t *e) {
    (void)e;
    if (s_cfg_modal) { lv_obj_del(s_cfg_modal); s_cfg_modal = NULL; s_cfg_kb = NULL; }
}

static void on_cfg_save(lv_event_t *e) {
    (void)e;
    if (s_ta_relay) snprintf(s_relay, sizeof(s_relay), "%s", lv_textarea_get_text(s_ta_relay));
    if (s_ta_nick)  snprintf(s_nick,  sizeof(s_nick),  "%s", lv_textarea_get_text(s_ta_nick));
    s_discoverable = s_cfg_disc;
    s_contacts_only = s_cfg_conly;
    s_notify = s_cfg_notify;
    save_config_and_trigger();
    on_cfg_cancel(NULL);
}

static void on_cfg_open(lv_event_t *e) {
    (void)e;
    if (s_cfg_modal) return;
    s_cfg_modal = lv_obj_create(s_modal);
    lv_obj_set_size(s_cfg_modal, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(s_cfg_modal, 0, 0);
    lv_obj_set_style_bg_color(s_cfg_modal, lv_color_hex(THEME_BG), 0);
    lv_obj_set_style_border_width(s_cfg_modal, 0, 0);
    lv_obj_clear_flag(s_cfg_modal, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *hdr = lv_label_create(s_cfg_modal);
    lv_label_set_text_fmt(hdr, "ToonChat Instellingen (ID: %s)", s_my_id[0] ? s_my_id : "...");
    lv_obj_set_style_text_font(hdr, SF(18), 0);
    lv_obj_set_style_text_color(hdr, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_pos(hdr, SX(16), SY(10));

    lv_obj_t *b_save = lv_btn_create(s_cfg_modal);
    lv_obj_set_size(b_save, SX(120), SY(40));
    lv_obj_align(b_save, LV_ALIGN_TOP_RIGHT, SX(-140), SY(8));
    lv_obj_set_style_bg_color(b_save, lv_color_hex(0x16a34a), 0);
    lv_obj_add_event_cb(b_save, on_cfg_save, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ls = lv_label_create(b_save);
    lv_label_set_text(ls, "Opslaan");
    lv_obj_center(ls);

    lv_obj_t *b_can = lv_btn_create(s_cfg_modal);
    lv_obj_set_size(b_can, SX(116), SY(40));
    lv_obj_align(b_can, LV_ALIGN_TOP_RIGHT, SX(-14), SY(8));
    lv_obj_set_style_bg_color(b_can, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_add_event_cb(b_can, on_cfg_cancel, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lc = lv_label_create(b_can);
    lv_label_set_text(lc, "Annuleer");
    lv_obj_center(lc);

    lv_obj_t *lr = lv_label_create(s_cfg_modal);
    lv_label_set_text(lr, "Relay URL:");
    lv_obj_set_style_text_font(lr, SF(14), 0);
    lv_obj_set_style_text_color(lr, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_set_pos(lr, SX(16), SY(54));

    s_ta_relay = lv_textarea_create(s_cfg_modal);
    lv_textarea_set_one_line(s_ta_relay, true);
    lv_textarea_set_text(s_ta_relay, s_relay);
    lv_obj_set_size(s_ta_relay, SX(480), SY(40));
    lv_obj_set_pos(s_ta_relay, SX(16), SY(76));
    lv_obj_add_event_cb(s_ta_relay, on_cfg_ta_focus, LV_EVENT_FOCUSED, NULL);

    lv_obj_t *ln = lv_label_create(s_cfg_modal);
    lv_label_set_text(ln, "Bijnaam (voor opt-in lijst):");
    lv_obj_set_style_text_font(ln, SF(14), 0);
    lv_obj_set_style_text_color(ln, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_set_pos(ln, SX(516), SY(54));

    s_ta_nick = lv_textarea_create(s_cfg_modal);
    lv_textarea_set_one_line(s_ta_nick, true);
    lv_textarea_set_text(s_ta_nick, s_nick);
    lv_obj_set_size(s_ta_nick, SX(480), SY(40));
    lv_obj_set_pos(s_ta_nick, SX(516), SY(76));
    lv_obj_add_event_cb(s_ta_nick, on_cfg_ta_focus, LV_EVENT_FOCUSED, NULL);

    s_cfg_disc = s_discoverable;
    s_cfg_conly = s_contacts_only;
    s_cfg_notify = s_notify;

    s_btn_disc = lv_btn_create(s_cfg_modal);
    lv_obj_set_size(s_btn_disc, SX(240), SY(40));
    lv_obj_set_pos(s_btn_disc, SX(16), SY(132));
    lv_obj_add_event_cb(s_btn_disc, on_cfg_disc, LV_EVENT_CLICKED, NULL);
    s_lbl_disc = lv_label_create(s_btn_disc);
    lv_obj_center(s_lbl_disc);

    s_btn_conly = lv_btn_create(s_cfg_modal);
    lv_obj_set_size(s_btn_conly, SX(260), SY(40));
    lv_obj_set_pos(s_btn_conly, SX(272), SY(132));
    lv_obj_add_event_cb(s_btn_conly, on_cfg_conly, LV_EVENT_CLICKED, NULL);
    s_lbl_conly = lv_label_create(s_btn_conly);
    lv_obj_center(s_lbl_conly);

    s_btn_notify = lv_btn_create(s_cfg_modal);
    lv_obj_set_size(s_btn_notify, SX(210), SY(40));
    lv_obj_set_pos(s_btn_notify, SX(548), SY(132));
    lv_obj_add_event_cb(s_btn_notify, on_cfg_notify, LV_EVENT_CLICKED, NULL);
    s_lbl_notify = lv_label_create(s_btn_notify);
    lv_obj_center(s_lbl_notify);

    update_cfg_toggles();

    s_cfg_kb = lv_keyboard_create(s_cfg_modal);
    lv_obj_set_size(s_cfg_kb, LV_PCT(100), SY(210));
    lv_obj_align(s_cfg_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_cfg_kb, s_ta_nick);
}

static char s_contact_ids[64][20];
static char s_dir_ids[30][20];

static void load_state_and_refresh(void) {
    if (!s_modal) return;
    struct stat st;
    if (stat(STATE_PATH, &st) == 0) s_last_mtime = st.st_mtime;

    FILE *f = fopen(STATE_PATH, "r");
    if (!f) return;
    char *buf = malloc(131072);
    if (!buf) { fclose(f); return; }
    size_t n = fread(buf, 1, 131071, f);
    buf[n] = '\0';
    fclose(f);

    json_get_str(buf, buf + n, "my_id", s_my_id, sizeof(s_my_id));
    s_registered = json_get_int(buf, "registered", 0);
    if (s_lbl_id) {
        lv_label_set_text_fmt(s_lbl_id, "%s (%s)",
                              s_my_id[0] ? s_my_id : "...",
                              s_registered ? "Online" : "Offline");
    }

    /* Contacts column */
    if (s_contacts_cont) {
        lv_obj_clean(s_contacts_cont);
        s_active_peer_blocked = 0;
        s_active_nick[0] = '\0';
        s_active_gone = 0;
        const char *arr = strstr(buf, "\"contacts\":[");
        const char *p = arr ? strchr(arr, '[') : NULL;
        const char *arr_end = p ? strchr(p, ']') : NULL;
        int idx = 0;
        if (p && arr_end) {
            p++;
            while (p < arr_end && idx < 64) {
                const char *o0 = strchr(p, '{');
                if (!o0 || o0 >= arr_end) break;
                const char *o1 = strchr(o0, '}');
                if (!o1 || o1 >= arr_end) break;
                char cid[20], cnick[36];
                json_get_str(o0, o1, "id", cid, sizeof(cid));
                json_get_str(o0, o1, "nick", cnick, sizeof(cnick));
                int blk = json_get_int(o0, "blocked", 0);
                int gone = json_get_int(o0, "gone", 0);
                if (cid[0]) {
                    if (!s_active_peer[0]) snprintf(s_active_peer, sizeof(s_active_peer), "%s", cid);
                    int active = (strcmp(s_active_peer, cid) == 0);
                    if (active) {
                        s_active_peer_blocked = blk;
                        s_active_gone = gone;
                        snprintf(s_active_nick, sizeof(s_active_nick), "%s", cnick);
                    }
                    snprintf(s_contact_ids[idx], sizeof(s_contact_ids[idx]), "%s", cid);

                    lv_obj_t *b = lv_btn_create(s_contacts_cont);
                    lv_obj_set_width(b, LV_PCT(100));
                    lv_obj_set_height(b, SY(46));
                    lv_obj_set_style_bg_color(b, lv_color_hex(active ? 0x2563eb : THEME_CARD_BG), 0);
                    lv_obj_add_event_cb(b, on_contact_click, LV_EVENT_SHORT_CLICKED, s_contact_ids[idx]);
                    lv_obj_add_event_cb(b, on_contact_long, LV_EVENT_LONG_PRESSED, s_contact_ids[idx]);
                    lv_obj_t *lb = lv_label_create(b);
                    lv_label_set_text_fmt(lb, "%s%s%s", cnick[0] ? cnick : cid, blk ? " [X]" : "",
                                          gone ? " (niet actief)" : "");
                    if (gone) lv_obj_set_style_text_color(lb, lv_color_hex(THEME_TEXT_DIM), 0);
                    lv_label_set_long_mode(lb, LV_LABEL_LONG_DOT);
                    lv_obj_set_width(lb, LV_PCT(95));
                    lv_obj_center(lb);
                    idx++;
                }
                p = o1 + 1;
            }
        }
        if (idx == 0) {
            lv_obj_t *l = lv_label_create(s_contacts_cont);
            lv_label_set_text(l, "Geen contacten.\nTik + rechtsboven.");
            lv_obj_set_style_text_font(l, SF(14), 0);
            lv_obj_set_style_text_color(l, lv_color_hex(THEME_TEXT_DIM), 0);
        }
    }

    if (s_lbl_peer) {
        /* the nickname when the contact has one, with the id after it (names need not be unique) */
        if (!s_active_peer[0])
            lv_label_set_text(s_lbl_peer, "Geen gesprek gekozen");
        else if (s_active_nick[0] && strcmp(s_active_nick, s_active_peer) != 0)
            lv_label_set_text_fmt(s_lbl_peer, "%s  (%s)%s", s_active_nick, s_active_peer,
                                  s_active_gone ? "  - niet meer actief" : "");
        else
            lv_label_set_text_fmt(s_lbl_peer, "%s%s", s_active_peer, s_active_gone ? "  - niet meer actief" : "");
        lv_obj_update_layout(s_lbl_peer);
    }
    /* A chat the relay no longer knows: messages would go nowhere, so no typing or sending
     * (long press on it in the list deletes it). It comes back when the user is seen again. */
    if (s_ta_msg && s_btn_send) {
        if (s_active_gone) {
            lv_obj_add_state(s_ta_msg, LV_STATE_DISABLED);
            lv_obj_add_state(s_btn_send, LV_STATE_DISABLED);
            lv_textarea_set_placeholder_text(s_ta_msg, "Deze gebruiker bestaat niet meer (houd het gesprek ingedrukt om te verwijderen)");
        } else {
            lv_obj_clear_state(s_ta_msg, LV_STATE_DISABLED);
            lv_obj_clear_state(s_btn_send, LV_STATE_DISABLED);
            lv_textarea_set_placeholder_text(s_ta_msg, "Typ een versleuteld bericht...");
        }
    }
    if (s_lbl_block && s_btn_block) {
        if (!s_active_peer[0]) {
            lv_obj_add_flag(s_btn_block, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_clear_flag(s_btn_block, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(s_lbl_block, s_active_peer_blocked ? "Deblokkeer" : "Blokkeer");
            lv_obj_set_style_bg_color(s_btn_block,
                lv_color_hex(s_active_peer_blocked ? 0x16a34a : 0xdc2626), 0);
            if (s_lbl_peer) lv_obj_align_to(s_btn_block, s_lbl_peer, LV_ALIGN_OUT_RIGHT_MID, SX(14), 0);
        }
    }

    /* Messages */
    if (s_msgs_cont) {
        lv_obj_clean(s_msgs_cont);
        const char *arr = strstr(buf, "\"messages\":[");
        const char *p = arr ? strchr(arr, '[') : NULL;
        const char *arr_end = p ? strchr(p, ']') : NULL;
        int shown = 0, shown_in = 0;
        if (p && arr_end && s_active_peer[0]) {
            p++;
            while (p < arr_end) {
                const char *o0 = strchr(p, '{');
                if (!o0 || o0 >= arr_end) break;
                const char *o1 = strchr(o0, '}');
                if (!o1 || o1 >= arr_end) break;
                char peer[20], txt[512];
                json_get_str(o0, o1, "peer", peer, sizeof(peer));
                json_get_str(o0, o1, "text", txt, sizeof(txt));
                int out = json_get_int(o0, "out", 0);
                if (strcmp(peer, s_active_peer) == 0 && txt[0]) {
                    lv_obj_t *row = lv_obj_create(s_msgs_cont);
                    lv_obj_set_width(row, LV_PCT(100));
                    lv_obj_set_height(row, LV_SIZE_CONTENT);
                    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
                    lv_obj_set_style_border_width(row, 0, 0);
                    lv_obj_set_style_pad_all(row, 0, 0);

                    lv_obj_t *bub = lv_obj_create(row);
                    lv_obj_set_width(bub, LV_PCT(78));
                    lv_obj_set_height(bub, LV_SIZE_CONTENT);
                    lv_obj_set_style_bg_color(bub, lv_color_hex(out ? 0x1d4ed8 : THEME_CARD_BG), 0);
                    lv_obj_set_style_border_width(bub, 0, 0);
                    lv_obj_set_style_radius(bub, 10, 0);
                    lv_obj_set_style_pad_all(bub, SX(10), 0);
                    lv_obj_align(bub, out ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID, 0, 0);

                    lv_obj_t *lt = lv_label_create(bub);
                    lv_label_set_text(lt, txt);
                    lv_label_set_long_mode(lt, LV_LABEL_LONG_WRAP);
                    lv_obj_set_width(lt, LV_PCT(100));
                    lv_obj_set_style_text_font(lt, SF(16), 0);
                    lv_obj_set_style_text_color(lt, lv_color_hex(THEME_TEXT_HI), 0);
                    shown++;
                    if (!out) shown_in++;
                }
                p = o1 + 1;
            }
        }
        if (shown == 0) {
            lv_obj_t *l = lv_label_create(s_msgs_cont);
            lv_label_set_text(l, "Nog geen berichten (E2EE versleuteld).");
            lv_obj_set_style_text_font(l, SF(14), 0);
            lv_obj_set_style_text_color(l, lv_color_hex(THEME_TEXT_DIM), 0);
        } else if (shown_in > 0 && s_active_peer[0] &&
                   (strcmp(s_active_peer, s_last_marked_peer) != 0 || s_last_mtime != s_last_marked_mtime)) {
            char cmd[48];
            snprintf(cmd, sizeof(cmd), "markread|%s", s_active_peer);
            send_cmd(cmd);
            snprintf(s_last_marked_peer, sizeof(s_last_marked_peer), "%s", s_active_peer);
            s_last_marked_mtime = s_last_mtime;
        }
    }

    /* Directory modal list */
    if (s_dir_modal && s_dir_list) {
        lv_obj_clean(s_dir_list);
        const char *arr = strstr(buf, "\"directory\":[");
        const char *p = arr ? strchr(arr, '[') : NULL;
        const char *arr_end = p ? strchr(p, ']') : NULL;
        int d_idx = 0;
        if (p && arr_end) {
            p++;
            while (p < arr_end && d_idx < 30) {
                const char *o0 = strchr(p, '{');
                if (!o0 || o0 >= arr_end) break;
                const char *o1 = strchr(o0, '}');
                if (!o1 || o1 >= arr_end) break;
                char did[20], dnick[36];
                json_get_str(o0, o1, "id", did, sizeof(did));
                json_get_str(o0, o1, "nick", dnick, sizeof(dnick));
                if (did[0]) {
                    snprintf(s_dir_ids[d_idx], sizeof(s_dir_ids[d_idx]), "%s", did);
                    lv_obj_t *b = lv_btn_create(s_dir_list);
                    lv_obj_set_width(b, LV_PCT(100));
                    lv_obj_set_height(b, SY(40));
                    lv_obj_set_style_bg_color(b, lv_color_hex(THEME_BTN_BG), 0);
                    lv_obj_add_event_cb(b, on_dir_pick, LV_EVENT_CLICKED, s_dir_ids[d_idx]);
                    lv_obj_t *ld = lv_label_create(b);
                    lv_label_set_text_fmt(ld, "%s (%s)", dnick[0] ? dnick : did, did);
                    lv_obj_center(ld);
                    d_idx++;
                }
                p = o1 + 1;
            }
        }
        if (d_idx == 0) {
            lv_obj_t *l = lv_label_create(s_dir_list);
            lv_label_set_text(l, "Geen zichtbare gebruikers gevonden.");
            lv_obj_set_style_text_font(l, SF(14), 0);
            lv_obj_set_style_text_color(l, lv_color_hex(THEME_TEXT_DIM), 0);
        }
    }

    free(buf);
}

static void on_poll_timer(lv_timer_t *t) {
    (void)t;
    struct stat st;
    if (stat(STATE_PATH, &st) == 0 && st.st_mtime != s_last_mtime) {
        load_state_and_refresh();
    }
}

static void on_modal_deleted(lv_event_t *e) {
    (void)e;
    if (s_poll_timer) { lv_timer_del(s_poll_timer); s_poll_timer = NULL; }
    s_modal = NULL;
    s_contacts_cont = NULL;
    s_msgs_cont = NULL;
    s_ta_msg = NULL;
    s_btn_send = NULL;
    s_msg_kb = NULL;
    s_dir_modal = NULL;
    s_cfg_modal = NULL;
    s_del_modal = NULL;
    s_last_marked_peer[0] = '\0';
    s_last_marked_mtime = 0;
}

lv_obj_t * screen_create(void) {
    if (s_modal) { lv_obj_del(s_modal); s_modal = NULL; }
    read_config();
    send_cmd("markread");

    s_modal = lv_obj_create(NULL);
    lv_obj_add_event_cb(s_modal, on_modal_deleted, LV_EVENT_DELETE, NULL);
    lv_obj_set_size(s_modal, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(s_modal, 0, 0);
    lv_obj_set_style_bg_color(s_modal, lv_color_hex(THEME_BG), 0);
    lv_obj_set_style_border_width(s_modal, 0, 0);
    lv_obj_set_style_radius(s_modal, 0, 0);
    lv_obj_clear_flag(s_modal, LV_OBJ_FLAG_SCROLLABLE);

    int x_w = (LV_VER_RES < 600) ? 64 : 68;
    int x_h = (LV_VER_RES < 600) ? 44 : 48;

    lv_obj_t *b_close = lv_btn_create(s_modal);
    lv_obj_set_size(b_close, x_w, x_h);
    lv_obj_align(b_close, LV_ALIGN_TOP_RIGHT, SX(-10), SY(6));
    lv_obj_set_ext_click_area(b_close, 12);
    lv_obj_set_style_bg_color(b_close, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_add_event_cb(b_close, on_close_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lc = lv_label_create(b_close);
    lv_label_set_text(lc, LV_SYMBOL_CLOSE);
    lv_obj_center(lc);

    lv_obj_t *b_cfg = lv_btn_create(s_modal);
    lv_obj_set_size(b_cfg, x_w, x_h);
    lv_obj_align(b_cfg, LV_ALIGN_TOP_RIGHT, SX(-10) - (x_w + SX(8)), SY(6));
    lv_obj_set_ext_click_area(b_cfg, 12);
    lv_obj_set_style_bg_color(b_cfg, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_add_event_cb(b_cfg, on_cfg_open, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lcfg = lv_label_create(b_cfg);
    lv_label_set_text(lcfg, LV_SYMBOL_SETTINGS);
    lv_obj_center(lcfg);

    lv_obj_t *b_add = lv_btn_create(s_modal);
    lv_obj_set_size(b_add, x_w, x_h);
    lv_obj_align(b_add, LV_ALIGN_TOP_RIGHT, SX(-10) - 2 * (x_w + SX(8)), SY(6));
    lv_obj_set_ext_click_area(b_add, 12);
    lv_obj_set_style_bg_color(b_add, lv_color_hex(0x16a34a), 0);
    lv_obj_add_event_cb(b_add, on_dir_open, LV_EVENT_CLICKED, NULL);
    lv_obj_t *la = lv_label_create(b_add);
    lv_label_set_text(la, LV_SYMBOL_PLUS);
    lv_obj_center(la);

    lv_obj_t *b_ref = lv_btn_create(s_modal);
    lv_obj_set_size(b_ref, x_w, x_h);
    lv_obj_align(b_ref, LV_ALIGN_TOP_RIGHT, SX(-10) - 3 * (x_w + SX(8)), SY(6));
    lv_obj_set_ext_click_area(b_ref, 12);
    lv_obj_set_style_bg_color(b_ref, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_add_event_cb(b_ref, on_refresh_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lr = lv_label_create(b_ref);
    lv_label_set_text(lr, LV_SYMBOL_REFRESH);
    lv_obj_center(lr);

    lv_obj_t *title = lv_label_create(s_modal);
    lv_label_set_text(title, "ToonChat E2EE");
    lv_obj_set_style_text_font(title, SF(22), 0);
    lv_obj_set_style_text_color(title, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_pos(title, SX(16), SY(12));

    s_lbl_id = lv_label_create(s_modal);
    lv_label_set_text(s_lbl_id, "...");
    lv_obj_set_style_text_font(s_lbl_id, SF(15), 0);
    lv_obj_set_style_text_color(s_lbl_id, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_set_pos(s_lbl_id, SX(210), SY(18));

    /* Left column: contacts */
    int body_y = SY(64);
    int left_w = SX(260);
    s_contacts_cont = lv_obj_create(s_modal);
    lv_obj_set_size(s_contacts_cont, left_w, LV_VER_RES - body_y - SY(12));
    lv_obj_set_pos(s_contacts_cont, SX(16), body_y);
    lv_obj_set_style_bg_color(s_contacts_cont, lv_color_hex(THEME_BG), 0);
    lv_obj_set_style_border_width(s_contacts_cont, 1, 0);
    lv_obj_set_style_border_color(s_contacts_cont, lv_color_hex(0x334155), 0);
    lv_obj_set_style_pad_all(s_contacts_cont, SX(6), 0);
    lv_obj_set_flex_flow(s_contacts_cont, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_contacts_cont, SY(6), 0);

    /* Right column: peer bar, messages, compose */
    int rx = SX(16) + left_w + SX(12);
    int rw = LV_HOR_RES - rx - SX(16);

    s_lbl_peer = lv_label_create(s_modal);
    lv_label_set_text(s_lbl_peer, "Geen gesprek gekozen");
    lv_obj_set_style_text_font(s_lbl_peer, SF(16), 0);
    lv_obj_set_style_text_color(s_lbl_peer, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_pos(s_lbl_peer, rx, body_y + SY(6));

    s_btn_block = lv_btn_create(s_modal);
    lv_obj_set_size(s_btn_block, SX(130), SY(34));
    lv_obj_align_to(s_btn_block, s_lbl_peer, LV_ALIGN_OUT_RIGHT_MID, SX(14), 0);
    lv_obj_add_flag(s_btn_block, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_btn_block, on_block_click, LV_EVENT_CLICKED, NULL);
    s_lbl_block = lv_label_create(s_btn_block);
    lv_label_set_text(s_lbl_block, "Blokkeer");
    lv_obj_center(s_lbl_block);

    int msgs_y = body_y + SY(42);
    int compose_h = SY(46);
    s_msgs_cont = lv_obj_create(s_modal);
    lv_obj_set_size(s_msgs_cont, rw, LV_VER_RES - msgs_y - compose_h - SY(20));
    lv_obj_set_pos(s_msgs_cont, rx, msgs_y);
    lv_obj_set_style_bg_color(s_msgs_cont, lv_color_hex(THEME_BG), 0);
    lv_obj_set_style_border_width(s_msgs_cont, 1, 0);
    lv_obj_set_style_border_color(s_msgs_cont, lv_color_hex(0x334155), 0);
    lv_obj_set_style_pad_all(s_msgs_cont, SX(8), 0);
    lv_obj_set_flex_flow(s_msgs_cont, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_msgs_cont, SY(6), 0);

    int cy = LV_VER_RES - compose_h - SY(12);
    s_ta_msg = lv_textarea_create(s_modal);
    lv_textarea_set_one_line(s_ta_msg, true);
    lv_textarea_set_placeholder_text(s_ta_msg, "Typ een versleuteld bericht...");
    lv_obj_set_size(s_ta_msg, rw - SX(130), compose_h);
    lv_obj_set_pos(s_ta_msg, rx, cy);
    lv_obj_add_event_cb(s_ta_msg, on_msg_ta_click, LV_EVENT_CLICKED, NULL);

    s_btn_send = lv_btn_create(s_modal);
    lv_obj_set_size(s_btn_send, SX(120), compose_h);
    lv_obj_set_pos(s_btn_send, rx + rw - SX(120), cy);
    lv_obj_set_style_bg_color(s_btn_send, lv_color_hex(0x2563eb), 0);
    lv_obj_add_event_cb(s_btn_send, on_send_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ls = lv_label_create(s_btn_send);
    lv_label_set_text(ls, "Verzend");
    lv_obj_center(ls);

    load_state_and_refresh();
    s_poll_timer = lv_timer_create(on_poll_timer, 400, NULL);
    return s_modal;
}
