/*
 * screen_postnl.c — FreeToon PostNL Detail & Settings Plugin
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

#define BASE_DIR    "/mnt/data/integrations/postnl"
#define CONF_PATH   BASE_DIR "/postnl.conf"
#define STATE_PATH  BASE_DIR "/state.json"
#define TRIG_PATH   BASE_DIR "/reload.trig"

static char s_user[128] = "";
static char s_pass[128] = "";
static char s_dhl_user[128] = "";
static char s_dhl_pass[128] = "";
static int  s_interval = 120;
static int  s_months = 1;
static int  s_custom_name = 1;
static int  s_notify = 0;
static int  s_show_sent = 0;
static int  s_has_second = 0;        /* a second account is set (on the web page) */

static lv_obj_t * s_modal = NULL;
static lv_obj_t * s_lbl_updated = NULL;
static lv_obj_t * s_btn_tab = NULL;
static lv_obj_t * s_lbl_tab = NULL;
static lv_obj_t * s_btn_notify = NULL;
static lv_obj_t * s_lbl_notify = NULL;
static lv_obj_t * s_list_cont = NULL;

static lv_timer_t * s_poll_timer = NULL;
static long s_last_mtime = 0;

/* Settings modal */
static lv_obj_t * s_cfg_modal = NULL;
static lv_obj_t * s_ta_user = NULL;
static lv_obj_t * s_ta_pass = NULL;
static lv_obj_t * s_ta_dhl_user = NULL;
static lv_obj_t * s_ta_dhl_pass = NULL;
static lv_obj_t * s_ta_interval = NULL;
static lv_obj_t * s_ta_months = NULL;
static lv_obj_t * s_btn_cname = NULL;
static lv_obj_t * s_lbl_cname = NULL;
static lv_obj_t * s_kb = NULL;
static int s_cfg_cname = 1;

static void load_state_and_refresh(void);

static void read_config(void) {
    FILE *f = fopen(CONF_PATH, "r");
    if (!f) return;
    s_has_second = 0;
    char line[320];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (strncmp(line, "username=", 9) == 0) snprintf(s_user, sizeof(s_user), "%s", line + 9);
        else if (strncmp(line, "password=", 9) == 0) snprintf(s_pass, sizeof(s_pass), "%s", line + 9);
        else if (strncmp(line, "dhl_username=", 13) == 0) snprintf(s_dhl_user, sizeof(s_dhl_user), "%s", line + 13);
        else if (strncmp(line, "dhl_password=", 13) == 0) snprintf(s_dhl_pass, sizeof(s_dhl_pass), "%s", line + 13);
        else if (strncmp(line, "username2=", 10) == 0 || strncmp(line, "dhl_username2=", 14) == 0)
            s_has_second |= strchr(line, '=')[1] != '\0';
        else if (strncmp(line, "interval=", 9) == 0) {
            int v = atoi(line + 9);
            if (v < 20) v = 20;
            if (v > 1440) v = 1440;
            s_interval = v;
        } else if (strncmp(line, "history_months=", 15) == 0) {
            int v = atoi(line + 15);
            if (v < 1) v = 1;
            if (v > 24) v = 24;
            s_months = v;
        } else if (strncmp(line, "custom_name=", 12) == 0) {
            s_custom_name = atoi(line + 12) ? 1 : 0;
        } else if (strncmp(line, "notify=", 7) == 0) {
            s_notify = atoi(line + 7) ? 1 : 0;
        }
    }
    fclose(f);
}

/* Rewrites the settings this screen edits and keeps every other line as it
 * is: the second PostNL and DHL accounts (username2=, dhl_username2= ...)
 * are entered on the web page, and saving here must not drop them. */
static void save_config_and_trigger(void) {
    static const char * const own[] = { "username=", "password=", "dhl_username=", "dhl_password=",
                                        "interval=", "history_months=", "custom_name=", "notify=" };
    char keep[2048] = "";
    size_t kl = 0;
    FILE *in = fopen(CONF_PATH, "r");
    if (in) {
        char line[320];
        while (fgets(line, sizeof(line), in)) {
            int mine = 0;
            for (size_t i = 0; i < sizeof(own) / sizeof(own[0]); i++)
                if (strncmp(line, own[i], strlen(own[i])) == 0) mine = 1;
            size_t l = strlen(line);
            if (!mine && l && kl + l + 1 < sizeof(keep)) {
                memcpy(keep + kl, line, l);
                kl += l;
                if (line[l - 1] != '\n') keep[kl++] = '\n';
                keep[kl] = '\0';
            }
        }
        fclose(in);
    }
    mkdir(BASE_DIR, 0755);
    char tmp[160];
    snprintf(tmp, sizeof(tmp), "%s.tmp", CONF_PATH);
    FILE *f = fopen(tmp, "w");
    if (f) {
        fprintf(f, "username=%s\npassword=%s\ndhl_username=%s\ndhl_password=%s\ninterval=%d\nhistory_months=%d\ncustom_name=%d\nnotify=%d\n%s",
                s_user, s_pass, s_dhl_user, s_dhl_pass, s_interval, s_months, s_custom_name, s_notify, keep);
        if (fclose(f) == 0) rename(tmp, CONF_PATH); else unlink(tmp);
    }
    FILE *t = fopen(TRIG_PATH, "w");
    if (t) { fprintf(t, "1\n"); fclose(t); }
}

static void update_header_controls(void) {
    if (s_lbl_tab) {
        lv_label_set_text(s_lbl_tab, s_show_sent ? "Verstuurd" : "Ontvangen");
    }
    if (s_btn_tab) {
        lv_obj_set_style_bg_color(s_btn_tab,
            lv_color_hex(s_show_sent ? 0x2563eb : 0xf97316), 0);
    }
    if (s_btn_notify && s_lbl_notify) {
        lv_label_set_text(s_lbl_notify, s_notify ? "Meldingen: AAN" : "Meldingen: UIT");
        lv_obj_set_style_bg_color(s_btn_notify,
            lv_color_hex(s_notify ? 0x16a34a : THEME_BTN_BG), 0);
    }
}

static void on_close_click(lv_event_t *e) { (void)e; ui_pop(); }

static void on_refresh_click(lv_event_t *e) {
    (void)e;
    FILE *t = fopen(TRIG_PATH, "w");
    if (t) { fprintf(t, "1\n"); fclose(t); }
    load_state_and_refresh();
}

static void on_tab_click(lv_event_t *e) {
    (void)e;
    s_show_sent = !s_show_sent;
    update_header_controls();
    load_state_and_refresh();
}

static void on_notify_click(lv_event_t *e) {
    (void)e;
    s_notify = !s_notify;
    update_header_controls();
    save_config_and_trigger();
}

static void on_ta_focus(lv_event_t *e) {
    lv_obj_t *ta = lv_event_get_target(e);
    if (!s_kb || !ta) return;
    lv_keyboard_set_textarea(s_kb, ta);
    if (ta == s_ta_interval || ta == s_ta_months) {
        lv_keyboard_set_mode(s_kb, LV_KEYBOARD_MODE_NUMBER);
    } else {
        lv_keyboard_set_mode(s_kb, LV_KEYBOARD_MODE_TEXT_LOWER);
    }
}

static void on_cfg_cname_click(lv_event_t *e) {
    (void)e;
    s_cfg_cname = !s_cfg_cname;
    if (s_lbl_cname) {
        lv_label_set_text(s_lbl_cname, s_cfg_cname ? "Eigen naam: AAN" : "Eigen naam: UIT");
    }
    if (s_btn_cname) {
        lv_obj_set_style_bg_color(s_btn_cname,
            lv_color_hex(s_cfg_cname ? 0x16a34a : THEME_BTN_BG), 0);
    }
}

static void on_cfg_cancel(lv_event_t *e) {
    (void)e;
    if (s_cfg_modal) { lv_obj_del(s_cfg_modal); s_cfg_modal = NULL; s_kb = NULL; }
}

static void on_cfg_save(lv_event_t *e) {
    (void)e;
    if (s_ta_user) snprintf(s_user, sizeof(s_user), "%s", lv_textarea_get_text(s_ta_user));
    if (s_ta_pass) {
        const char *pw = lv_textarea_get_text(s_ta_pass);
        if (pw && strcmp(pw, "********") != 0) {
            snprintf(s_pass, sizeof(s_pass), "%s", pw);
        }
    }
    if (s_ta_dhl_user) snprintf(s_dhl_user, sizeof(s_dhl_user), "%s", lv_textarea_get_text(s_ta_dhl_user));
    if (s_ta_dhl_pass) {
        const char *pw = lv_textarea_get_text(s_ta_dhl_pass);
        if (pw && strcmp(pw, "********") != 0) {
            snprintf(s_dhl_pass, sizeof(s_dhl_pass), "%s", pw);
        }
    }
    if (s_ta_interval) {
        int v = atoi(lv_textarea_get_text(s_ta_interval));
        if (v < 20) v = 20;
        if (v > 1440) v = 1440;
        s_interval = v;
    }
    if (s_ta_months) {
        int v = atoi(lv_textarea_get_text(s_ta_months));
        if (v < 1) v = 1;
        if (v > 24) v = 24;
        s_months = v;
    }
    s_custom_name = s_cfg_cname;
    save_config_and_trigger();
    on_cfg_cancel(NULL);
    load_state_and_refresh();
}

static void on_cfg_open(lv_event_t *e) {
    (void)e;
    if (s_cfg_modal) return;
    s_cfg_modal = lv_obj_create(s_modal);
    lv_obj_set_size(s_cfg_modal, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(s_cfg_modal, 0, 0);
    lv_obj_set_style_bg_color(s_cfg_modal, lv_color_hex(THEME_BG), 0);
    lv_obj_set_style_border_width(s_cfg_modal, 0, 0);
    lv_obj_set_style_pad_all(s_cfg_modal, 0, 0);
    lv_obj_clear_flag(s_cfg_modal, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *hdr = lv_label_create(s_cfg_modal);
    lv_label_set_text(hdr, "PostNL Instellingen");
    lv_obj_set_style_text_font(hdr, SF(20), 0);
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

    /* Row 1: PostNL Email & Password */
    int y1 = SY(50);
    lv_obj_t *lu = lv_label_create(s_cfg_modal);
    lv_label_set_text(lu, "PostNL E-mail:");
    lv_obj_set_style_text_font(lu, SF(14), 0);
    lv_obj_set_style_text_color(lu, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_set_pos(lu, SX(16), y1);

    s_ta_user = lv_textarea_create(s_cfg_modal);
    lv_textarea_set_one_line(s_ta_user, true);
    lv_textarea_set_text(s_ta_user, s_user);
    lv_obj_set_size(s_ta_user, SX(480), SY(38));
    lv_obj_set_pos(s_ta_user, SX(16), y1 + SY(20));
    lv_obj_add_event_cb(s_ta_user, on_ta_focus, LV_EVENT_FOCUSED, NULL);

    lv_obj_t *lp = lv_label_create(s_cfg_modal);
    lv_label_set_text(lp, "PostNL Wachtwoord:");
    lv_obj_set_style_text_font(lp, SF(14), 0);
    lv_obj_set_style_text_color(lp, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_set_pos(lp, SX(516), y1);

    s_ta_pass = lv_textarea_create(s_cfg_modal);
    lv_textarea_set_one_line(s_ta_pass, true);
    lv_textarea_set_password_mode(s_ta_pass, true);
    lv_textarea_set_text(s_ta_pass, s_pass[0] ? "********" : "");
    lv_obj_set_size(s_ta_pass, SX(480), SY(38));
    lv_obj_set_pos(s_ta_pass, SX(516), y1 + SY(20));
    lv_obj_add_event_cb(s_ta_pass, on_ta_focus, LV_EVENT_FOCUSED, NULL);

    /* Row 2: DHL Email & Password */
    int yd = SY(114);
    lv_obj_t *ldu = lv_label_create(s_cfg_modal);
    lv_label_set_text(ldu, "DHL E-mail (optioneel):");
    lv_obj_set_style_text_font(ldu, SF(14), 0);
    lv_obj_set_style_text_color(ldu, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_set_pos(ldu, SX(16), yd);

    s_ta_dhl_user = lv_textarea_create(s_cfg_modal);
    lv_textarea_set_one_line(s_ta_dhl_user, true);
    lv_textarea_set_text(s_ta_dhl_user, s_dhl_user);
    lv_obj_set_size(s_ta_dhl_user, SX(480), SY(38));
    lv_obj_set_pos(s_ta_dhl_user, SX(16), yd + SY(20));
    lv_obj_add_event_cb(s_ta_dhl_user, on_ta_focus, LV_EVENT_FOCUSED, NULL);

    lv_obj_t *ldp = lv_label_create(s_cfg_modal);
    lv_label_set_text(ldp, "DHL Wachtwoord:");
    lv_obj_set_style_text_font(ldp, SF(14), 0);
    lv_obj_set_style_text_color(ldp, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_set_pos(ldp, SX(516), yd);

    s_ta_dhl_pass = lv_textarea_create(s_cfg_modal);
    lv_textarea_set_one_line(s_ta_dhl_pass, true);
    lv_textarea_set_password_mode(s_ta_dhl_pass, true);
    lv_textarea_set_text(s_ta_dhl_pass, s_dhl_pass[0] ? "********" : "");
    lv_obj_set_size(s_ta_dhl_pass, SX(480), SY(38));
    lv_obj_set_pos(s_ta_dhl_pass, SX(516), yd + SY(20));
    lv_obj_add_event_cb(s_ta_dhl_pass, on_ta_focus, LV_EVENT_FOCUSED, NULL);

    /* Row 3: Interval, History months, Custom name toggle */
    int y2 = SY(180);
    lv_obj_t *li = lv_label_create(s_cfg_modal);
    lv_label_set_text(li, "Interval (min):");
    lv_obj_set_style_text_font(li, SF(14), 0);
    lv_obj_set_style_text_color(li, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_set_pos(li, SX(16), y2);

    char ibuf[16];
    snprintf(ibuf, sizeof(ibuf), "%d", s_interval);
    s_ta_interval = lv_textarea_create(s_cfg_modal);
    lv_textarea_set_one_line(s_ta_interval, true);
    lv_textarea_set_max_length(s_ta_interval, 4);
    lv_textarea_set_text(s_ta_interval, ibuf);
    lv_obj_set_size(s_ta_interval, SX(150), SY(38));
    lv_obj_set_pos(s_ta_interval, SX(16), y2 + SY(20));
    lv_obj_add_event_cb(s_ta_interval, on_ta_focus, LV_EVENT_FOCUSED, NULL);

    lv_obj_t *lm = lv_label_create(s_cfg_modal);
    lv_label_set_text(lm, "Historie (mnd):");
    lv_obj_set_style_text_font(lm, SF(14), 0);
    lv_obj_set_style_text_color(lm, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_set_pos(lm, SX(190), y2);

    char mbuf[16];
    snprintf(mbuf, sizeof(mbuf), "%d", s_months);
    s_ta_months = lv_textarea_create(s_cfg_modal);
    lv_textarea_set_one_line(s_ta_months, true);
    lv_textarea_set_max_length(s_ta_months, 2);
    lv_textarea_set_text(s_ta_months, mbuf);
    lv_obj_set_size(s_ta_months, SX(150), SY(38));
    lv_obj_set_pos(s_ta_months, SX(190), y2 + SY(20));
    lv_obj_add_event_cb(s_ta_months, on_ta_focus, LV_EVENT_FOCUSED, NULL);

    s_cfg_cname = s_custom_name;
    s_btn_cname = lv_btn_create(s_cfg_modal);
    lv_obj_set_size(s_btn_cname, SX(220), SY(38));
    lv_obj_set_pos(s_btn_cname, SX(370), y2 + SY(20));
    lv_obj_set_style_bg_color(s_btn_cname,
        lv_color_hex(s_cfg_cname ? 0x16a34a : THEME_BTN_BG), 0);
    lv_obj_add_event_cb(s_btn_cname, on_cfg_cname_click, LV_EVENT_CLICKED, NULL);
    s_lbl_cname = lv_label_create(s_btn_cname);
    lv_label_set_text(s_lbl_cname, s_cfg_cname ? "Eigen naam: AAN" : "Eigen naam: UIT");
    lv_obj_center(s_lbl_cname);

    lv_obj_t *hint = lv_label_create(s_cfg_modal);
    lv_label_set_text(hint, "Een tweede PostNL- en DHL-account vul je in op de FreeToon-webpagina: <Toon-adres>:10081/postnl");
    lv_obj_set_style_text_font(hint, SF(14), 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_set_pos(hint, SX(16), y2 + SY(66));

    s_kb = lv_keyboard_create(s_cfg_modal);
    lv_obj_set_size(s_kb, LV_PCT(100), SY(210));
    lv_obj_align(s_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_kb, s_ta_user);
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

static uint32_t status_color(const char *status) {
    if (strcmp(status, "Delivered") == 0) return 0x16a34a;
    if (strcmp(status, "ReturnToSender") == 0) return 0xef4444;
    if (strcmp(status, "InTransit") == 0) return 0x3b82f6;
    return 0xf97316;
}

static void add_message_card(uint32_t border, const char *line1, const char *line2) {
    lv_obj_t *card = lv_obj_create(s_list_cont);
    lv_obj_set_width(card, LV_PCT(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(card, lv_color_hex(THEME_CARD_BG), 0);
    lv_obj_set_style_border_color(card, lv_color_hex(border), 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_radius(card, 10, 0);
    lv_obj_set_style_pad_all(card, SX(12), 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *l1 = lv_label_create(card);
    lv_label_set_text(l1, line1);
    lv_label_set_long_mode(l1, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l1, LV_PCT(100));
    lv_obj_set_style_text_font(l1, SF(17), 0);
    lv_obj_set_style_text_color(l1, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_pos(l1, 0, 0);

    if (line2 && line2[0]) {
        lv_obj_t *l2 = lv_label_create(card);
        lv_label_set_text(l2, line2);
        lv_label_set_long_mode(l2, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(l2, LV_PCT(100));
        lv_obj_set_style_text_font(l2, SF(14), 0);
        lv_obj_set_style_text_color(l2, lv_color_hex(THEME_TEXT_DIM), 0);
        lv_obj_set_pos(l2, 0, SY(26));
    }
}

static void add_parcel_card(const char *headline, const char *barcode_txt,
                            const char *delivery_txt, const char *status) {
    lv_obj_t *card = lv_obj_create(s_list_cont);
    lv_obj_set_width(card, LV_PCT(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(card, lv_color_hex(THEME_CARD_BG), 0);
    lv_obj_set_style_border_color(card, lv_color_hex(status_color(status)), 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_radius(card, 10, 0);
    lv_obj_set_style_pad_all(card, SX(10), 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *lh = lv_label_create(card);
    lv_label_set_text(lh, headline);
    lv_label_set_long_mode(lh, LV_LABEL_LONG_DOT);
    lv_obj_set_width(lh, LV_PCT(100));
    lv_obj_set_style_text_font(lh, SF(16), 0);
    lv_obj_set_style_text_color(lh, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_pos(lh, 0, 0);

    lv_obj_t *lb = lv_label_create(card);
    lv_label_set_text(lb, barcode_txt);
    lv_obj_set_style_text_font(lb, SF(14), 0);
    lv_obj_set_style_text_color(lb, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_set_pos(lb, 0, SY(24));

    lv_obj_t *ld = lv_label_create(card);
    lv_label_set_text(ld, delivery_txt);
    lv_obj_set_style_text_font(ld, SF(14), 0);
    lv_obj_set_style_text_color(ld, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_align(ld, LV_ALIGN_TOP_RIGHT, 0, SY(24));
}

static void format_delivery_line(const char *status, const char *date,
                                 const char *tfrom, const char *tto,
                                 const char *pickup, char *out, size_t cap) {
    if (strcmp(status, "Delivered") == 0) {
        if (date[0] && tfrom[0]) snprintf(out, cap, "Afgeleverd op %s %s", date, tfrom);
        else if (date[0]) snprintf(out, cap, "Afgeleverd op %s", date);
        else snprintf(out, cap, "Afgeleverd");
    } else if (strcmp(status, "ReturnToSender") == 0) {
        snprintf(out, cap, "Retour afzender");
    } else if (pickup[0]) {
        snprintf(out, cap, "Afhalen bij %s", pickup);
    } else if (date[0] && tfrom[0] && tto[0]) {
        snprintf(out, cap, "Verwacht %s %s-%s", date, tfrom, tto);
    } else if (date[0] && tfrom[0]) {
        snprintf(out, cap, "Onderweg %s %s", date, tfrom);
    } else if (date[0]) {
        snprintf(out, cap, "Verwacht %s", date);
    } else {
        snprintf(out, cap, "Onderweg");
    }
}

static void load_state_and_refresh(void) {
    if (!s_modal || !s_list_cont) return;
    struct stat st;
    if (stat(STATE_PATH, &st) == 0) s_last_mtime = st.st_mtime;

    FILE *f = fopen(STATE_PATH, "r");
    lv_obj_clean(s_list_cont);
    if (!f) {
        add_message_card(0xf97316, "Wachten op PostNL gegevens...",
                         "Tik op het tandwiel rechtsboven om uw PostNL account in te stellen.");
        return;
    }

    char *buf = malloc(131072);
    if (!buf) { fclose(f); return; }
    size_t n = fread(buf, 1, 131071, f);
    buf[n] = '\0';
    fclose(f);

    char lastupd[48] = "";
    json_get_str(buf, buf + n, "lastupdate", lastupd, sizeof(lastupd));
    if (s_lbl_updated) {
        if (lastupd[0]) lv_label_set_text_fmt(s_lbl_updated, "Bijgewerkt: %s", lastupd);
        else lv_label_set_text(s_lbl_updated, "");
    }

    int configured = json_get_int(buf, "configured", 0);
    int err = json_get_int(buf, "error", 0);
    if (!configured) {
        if ((!s_user[0] || !s_pass[0]) && (!s_dhl_user[0] || !s_dhl_pass[0])) read_config();
        if ((s_user[0] && s_pass[0]) || (s_dhl_user[0] && s_dhl_pass[0]) || s_has_second) {
            add_message_card(0xf97316, "PostNL gegevens worden opgehaald...",
                             "Een moment geduld a.u.b.");
        } else {
            add_message_card(0xf97316, "Geen PostNL account ingesteld",
                             "Tik op het tandwiel rechtsboven om uw e-mailadres en wachtwoord in te voeren.");
        }
        free(buf);
        return;
    }
    if (err) {
        add_message_card(0xef4444, "Kon PostNL gegevens niet ophalen.",
                         "Controleer uw inloggegevens of internetverbinding.");
        free(buf);
        return;
    }

    const char *key = s_show_sent ? "\"sender\":[" : "\"receiver\":[";
    const char *arr = strstr(buf, key);
    if (!arr) {
        add_message_card(0xf97316, "Geen pakketten gevonden.", "");
        free(buf);
        return;
    }
    arr = strchr(arr, '[');
    const char *arr_end = arr ? strchr(arr, ']') : NULL;
    int shown = 0;

    if (arr && arr_end) {
        const char *p = arr + 1;
        while (p < arr_end) {
            const char *o0 = strchr(p, '{');
            if (!o0 || o0 >= arr_end) break;
            const char *o1 = strchr(o0, '}');
            if (!o1 || o1 >= arr_end) break;

            char carrier[16], barcode[64], title[128], status[32], date[16], tfrom[8], tto[8], pickup[128];
            json_get_str(o0, o1, "carrier", carrier, sizeof(carrier));
            json_get_str(o0, o1, "barcode", barcode, sizeof(barcode));
            json_get_str(o0, o1, "title", title, sizeof(title));
            json_get_str(o0, o1, "status", status, sizeof(status));
            json_get_str(o0, o1, "date", date, sizeof(date));
            json_get_str(o0, o1, "from", tfrom, sizeof(tfrom));
            json_get_str(o0, o1, "to", tto, sizeof(tto));
            json_get_str(o0, o1, "pickup", pickup, sizeof(pickup));

            char headline[256], bc_line[192], del_line[160];
            if (!s_show_sent) {
                char sender[128], town[64];
                json_get_str(o0, o1, "sender", sender, sizeof(sender));
                json_get_str(o0, o1, "town", town, sizeof(town));
                const char *verb = (strcmp(status, "Delivered") == 0) ? "Ontvangen van" :
                                   (strcmp(status, "ReturnToSender") == 0) ? "Retour afzender" :
                                   (strcmp(status, "InTransit") == 0) ? "Onderweg van" : "Te ontvangen van";
                const char *ctag = carrier[0] ? carrier : "PostNL";
                if (town[0]) snprintf(headline, sizeof(headline), "[%s] %s %s (%s)", ctag, verb, sender, town);
                else snprintf(headline, sizeof(headline), "[%s] %s %s", ctag, verb, sender);
            } else {
                char dest[192];
                json_get_str(o0, o1, "dest", dest, sizeof(dest));
                snprintf(headline, sizeof(headline), "Verstuurd naar %s", dest);
            }

            if (s_custom_name && title[0]) {
                snprintf(bc_line, sizeof(bc_line), "%s - %s", title, barcode);
            } else {
                snprintf(bc_line, sizeof(bc_line), "%s", barcode);
            }
            format_delivery_line(status, date, tfrom, tto, pickup, del_line, sizeof(del_line));
            add_parcel_card(headline, bc_line, del_line, status);
            shown++;
            p = o1 + 1;
        }
    }

    if (shown == 0) {
        if (strcmp(lastupd, "Bezig met ophalen...") == 0) {
            add_message_card(0xf97316, "PostNL gegevens worden opgehaald...",
                             "Een moment geduld a.u.b.");
        } else {
            add_message_card(0xf97316,
                             s_show_sent ? "Geen verstuurde pakketten gevonden."
                                         : "Geen ontvangen pakketten gevonden.", "");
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
    s_list_cont = NULL;
    s_cfg_modal = NULL;
}

lv_obj_t * screen_create(void) {
    if (s_modal) { lv_obj_del(s_modal); s_modal = NULL; }
    read_config();

    s_modal = lv_obj_create(NULL);
    lv_obj_add_event_cb(s_modal, on_modal_deleted, LV_EVENT_DELETE, NULL);
    lv_obj_set_size(s_modal, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(s_modal, 0, 0);
    lv_obj_set_style_bg_color(s_modal, lv_color_hex(THEME_BG), 0);
    lv_obj_set_style_border_width(s_modal, 0, 0);
    lv_obj_set_style_radius(s_modal, 0, 0);
    lv_obj_clear_flag(s_modal, LV_OBJ_FLAG_SCROLLABLE);

    int x_w = (LV_VER_RES < 600) ? 52 : 60;
    int x_h = (LV_VER_RES < 600) ? 38 : 44;

    lv_obj_t *b_close = lv_btn_create(s_modal);
    lv_obj_set_size(b_close, x_w, x_h);
    lv_obj_align(b_close, LV_ALIGN_TOP_RIGHT, SX(-12), SY(8));
    lv_obj_set_style_bg_color(b_close, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_add_event_cb(b_close, on_close_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lc = lv_label_create(b_close);
    lv_label_set_text(lc, LV_SYMBOL_CLOSE);
    lv_obj_center(lc);

    lv_obj_t *b_cfg = lv_btn_create(s_modal);
    lv_obj_set_size(b_cfg, x_w, x_h);
    lv_obj_align(b_cfg, LV_ALIGN_TOP_RIGHT, SX(-12) - (x_w + SX(8)), SY(8));
    lv_obj_set_style_bg_color(b_cfg, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_add_event_cb(b_cfg, on_cfg_open, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lcfg = lv_label_create(b_cfg);
    lv_label_set_text(lcfg, LV_SYMBOL_SETTINGS);
    lv_obj_center(lcfg);

    lv_obj_t *b_ref = lv_btn_create(s_modal);
    lv_obj_set_size(b_ref, x_w, x_h);
    lv_obj_align(b_ref, LV_ALIGN_TOP_RIGHT, SX(-12) - 2 * (x_w + SX(8)), SY(8));
    lv_obj_set_style_bg_color(b_ref, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_add_event_cb(b_ref, on_refresh_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lr = lv_label_create(b_ref);
    lv_label_set_text(lr, LV_SYMBOL_REFRESH);
    lv_obj_center(lr);

    lv_obj_t *title = lv_label_create(s_modal);
    lv_label_set_text(title, "PostNL & DHL");
    lv_obj_set_style_text_font(title, SF(22), 0);
    lv_obj_set_style_text_color(title, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_pos(title, SX(16), SY(12));

    s_lbl_updated = lv_label_create(s_modal);
    lv_label_set_text(s_lbl_updated, "");
    lv_obj_set_style_text_font(s_lbl_updated, SF(14), 0);
    lv_obj_set_style_text_color(s_lbl_updated, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_set_pos(s_lbl_updated, SX(240), SY(18));

    /* Controls row */
    int row2_y = SY(58);
    s_btn_tab = lv_btn_create(s_modal);
    lv_obj_set_size(s_btn_tab, SX(180), SY(38));
    lv_obj_set_pos(s_btn_tab, SX(16), row2_y);
    lv_obj_add_event_cb(s_btn_tab, on_tab_click, LV_EVENT_CLICKED, NULL);
    s_lbl_tab = lv_label_create(s_btn_tab);
    lv_obj_center(s_lbl_tab);

    s_btn_notify = lv_btn_create(s_modal);
    lv_obj_set_size(s_btn_notify, SX(190), SY(38));
    lv_obj_set_pos(s_btn_notify, SX(210), row2_y);
    lv_obj_add_event_cb(s_btn_notify, on_notify_click, LV_EVENT_CLICKED, NULL);
    s_lbl_notify = lv_label_create(s_btn_notify);
    lv_obj_center(s_lbl_notify);

    update_header_controls();

    /* Scrollable list */
    int list_y = SY(108);
    s_list_cont = lv_obj_create(s_modal);
    lv_obj_set_size(s_list_cont, LV_HOR_RES - SX(32), LV_VER_RES - list_y - SY(12));
    lv_obj_set_pos(s_list_cont, SX(16), list_y);
    lv_obj_set_style_bg_color(s_list_cont, lv_color_hex(THEME_BG), 0);
    lv_obj_set_style_border_width(s_list_cont, 0, 0);
    lv_obj_set_style_pad_all(s_list_cont, 0, 0);
    lv_obj_set_flex_flow(s_list_cont, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_list_cont, SY(8), 0);

    load_state_and_refresh();
    s_poll_timer = lv_timer_create(on_poll_timer, 400, NULL);
    return s_modal;
}
