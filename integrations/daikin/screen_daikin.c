/*
 * screen_daikin.c — FreeToon Daikin Airco Control & Settings Plugin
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

#define BASE_DIR      "/mnt/data/integrations/daikin"
#define CONF_PATH     BASE_DIR "/daikin.conf"
#define STATE_PATH    BASE_DIR "/state.json"
#define CMD_TRIG_PATH BASE_DIR "/cmd.trig"
#define RELOAD_TRIG   BASE_DIR "/reload.trig"
#define MAX_UNITS     4

typedef struct {
    char   name[48];
    char   ip[64];
    int    online;
    int    pow;
    int    mode;
    double stemp;
    char   f_rate[8];
    int    f_dir;
    double htemp;
    double otemp;
    int    has_htemp;
    int    has_otemp;
} ui_unit_t;

static ui_unit_t s_units[MAX_UNITS];
static int s_active = 0;

static lv_obj_t * s_modal = NULL;
static lv_obj_t * s_unit_btns[MAX_UNITS];
static lv_obj_t * s_unit_lbls[MAX_UNITS];
static lv_obj_t * s_lbl_indoor = NULL;
static lv_obj_t * s_lbl_outdoor = NULL;
static lv_obj_t * s_lbl_setpoint = NULL;
static lv_obj_t * s_btn_power = NULL;
static lv_obj_t * s_lbl_power = NULL;
static lv_obj_t * s_mode_btns[5];
static const int  s_mode_vals[5] = { 0, 3, 4, 2, 6 };
static const char * const s_mode_lbls[5] = { "Auto", "Koelen", "Verwarmen", "Drogen", "Ventileren" };
static lv_obj_t * s_fan_btns[5];
static const char * const s_fan_vals[5] = { "A", "B", "3", "5", "7" };
static const char * const s_fan_lbls[5] = { "Auto", "Stil", "Laag", "Mid", "Hoog" };
static lv_obj_t * s_btn_swing = NULL;
static lv_obj_t * s_lbl_swing = NULL;
static const char * const s_swing_lbls[4] = { "Swing: Uit", "Swing: Vert", "Swing: Horiz", "Swing: Beide" };

static lv_timer_t * s_poll_timer = NULL;
static long s_last_mtime = 0;

/* Config modal */
static lv_obj_t * s_cfg_modal = NULL;
static lv_obj_t * s_ta_name = NULL;
static lv_obj_t * s_ta_ip = NULL;
static lv_obj_t * s_kb = NULL;

static void refresh_ui(void);

static void save_config(void) {
    mkdir(BASE_DIR, 0755);
    FILE *f = fopen(CONF_PATH, "w");
    if (f) {
        fprintf(f, "active=%d\ninterval=15\n", s_active);
        for (int i = 0; i < MAX_UNITS; i++) {
            fprintf(f, "unit%d=%s|%s\n", i, s_units[i].name, s_units[i].ip);
        }
        fclose(f);
    }
    FILE *t = fopen(RELOAD_TRIG, "w");
    if (t) { fprintf(t, "1\n"); fclose(t); }
}

static void send_cmd(const ui_unit_t *u) {
    mkdir(BASE_DIR, 0755);
    FILE *f = fopen(CMD_TRIG_PATH ".tmp", "w");
    if (f) {
        fprintf(f, "unit=%d\npow=%d\nmode=%d\nstemp=%.1f\nf_rate=%s\nf_dir=%d\n",
                s_active, u->pow, u->mode, u->stemp, u->f_rate, u->f_dir);
        fclose(f);
        rename(CMD_TRIG_PATH ".tmp", CMD_TRIG_PATH);
    }
}

static int json_get_int(const char *obj, const char *end, const char *key, int def) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(obj, pat);
    return (p && p < end) ? atoi(p + strlen(pat)) : def;
}

static double json_get_dbl(const char *obj, const char *end, const char *key, double def) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(obj, pat);
    return (p && p < end) ? atof(p + strlen(pat)) : def;
}

static void json_get_str(const char *obj, const char *end, const char *key, char *out, size_t cap) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(obj, pat);
    if (!p || p >= end) { out[0] = '\0'; return; }
    p += strlen(pat);
    size_t o = 0;
    while (p < end && *p != '"' && o + 1 < cap) out[o++] = *p++;
    out[o] = '\0';
}

static void load_state(void) {
    struct stat st;
    if (stat(STATE_PATH, &st) == 0) s_last_mtime = st.st_mtime;

    FILE *f = fopen(STATE_PATH, "r");
    if (!f) return;
    char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);

    s_active = json_get_int(buf, buf + n, "active", s_active);
    if (s_active < 0 || s_active >= MAX_UNITS) s_active = 0;

    const char *p = strstr(buf, "\"units\":[");
    if (!p) return;
    for (int i = 0; i < MAX_UNITS; i++) {
        const char *o0 = strchr(p, '{');
        if (!o0) break;
        const char *o1 = strchr(o0, '}');
        if (!o1) break;
        json_get_str(o0, o1, "name", s_units[i].name, sizeof(s_units[i].name));
        json_get_str(o0, o1, "ip", s_units[i].ip, sizeof(s_units[i].ip));
        s_units[i].online    = json_get_int(o0, o1, "online", 0);
        s_units[i].pow       = json_get_int(o0, o1, "pow", 0);
        s_units[i].mode      = json_get_int(o0, o1, "mode", 0);
        s_units[i].stemp     = json_get_dbl(o0, o1, "stemp", 21.0);
        json_get_str(o0, o1, "f_rate", s_units[i].f_rate, sizeof(s_units[i].f_rate));
        s_units[i].f_dir     = json_get_int(o0, o1, "f_dir", 0);
        s_units[i].htemp     = json_get_dbl(o0, o1, "htemp", 0.0);
        s_units[i].has_htemp = json_get_int(o0, o1, "has_htemp", 0);
        s_units[i].otemp     = json_get_dbl(o0, o1, "otemp", 0.0);
        s_units[i].has_otemp = json_get_int(o0, o1, "has_otemp", 0);
        p = o1 + 1;
    }
}

static void refresh_ui(void) {
    if (!s_modal) return;
    for (int i = 0; i < MAX_UNITS; i++) {
        lv_obj_set_style_bg_color(s_unit_btns[i],
            lv_color_hex(i == s_active ? 0x0284c7 : THEME_BTN_BG), 0);
        lv_label_set_text(s_unit_lbls[i], s_units[i].name[0] ? s_units[i].name : "Daikin");
    }

    const ui_unit_t *u = &s_units[s_active];
    char buf[64];
    if (!u->ip[0]) {
        lv_label_set_text(s_lbl_indoor, "--.-°");
        lv_label_set_text(s_lbl_outdoor, "Geen IP ingesteld (tik Instellen)");
    } else if (!u->online) {
        lv_label_set_text(s_lbl_indoor, "Offline");
        snprintf(buf, sizeof(buf), "IP: %s", u->ip);
        lv_label_set_text(s_lbl_outdoor, buf);
    } else {
        if (u->has_htemp) snprintf(buf, sizeof(buf), "%.1f°", u->htemp);
        else snprintf(buf, sizeof(buf), "--.-°");
        lv_label_set_text(s_lbl_indoor, buf);

        if (u->has_otemp) snprintf(buf, sizeof(buf), "Buiten: %.1f°", u->otemp);
        else snprintf(buf, sizeof(buf), "IP: %s", u->ip);
        lv_label_set_text(s_lbl_outdoor, buf);
    }

    snprintf(buf, sizeof(buf), "%.1f°", u->stemp);
    lv_label_set_text(s_lbl_setpoint, buf);

    lv_obj_set_style_bg_color(s_btn_power,
        lv_color_hex(u->pow ? 0x16a34a : 0xdc2626), 0);
    lv_label_set_text(s_lbl_power, u->pow ? "AAN" : "UIT");

    for (int i = 0; i < 5; i++) {
        int m = u->mode;
        int match = (i == 0) ? (m == 0 || m == 1 || m == 7) : (m == s_mode_vals[i]);
        lv_obj_set_style_bg_color(s_mode_btns[i],
            lv_color_hex(match ? 0x0284c7 : THEME_BTN_BG), 0);
    }
    for (int i = 0; i < 5; i++) {
        int match = (strcmp(u->f_rate, s_fan_vals[i]) == 0);
        lv_obj_set_style_bg_color(s_fan_btns[i],
            lv_color_hex(match ? 0x0284c7 : THEME_BTN_BG), 0);
    }
    int sw = (u->f_dir >= 0 && u->f_dir <= 3) ? u->f_dir : 0;
    lv_label_set_text(s_lbl_swing, s_swing_lbls[sw]);
}

static void on_close_click(lv_event_t *e) { (void)e; ui_pop(); }
static void on_refresh_click(lv_event_t *e) {
    (void)e;
    FILE *t = fopen(RELOAD_TRIG, "w");
    if (t) { fprintf(t, "1\n"); fclose(t); }
    load_state();
    refresh_ui();
}
static void on_unit_click(lv_event_t *e) {
    s_active = (int)(intptr_t)lv_event_get_user_data(e);
    save_config();
    refresh_ui();
}
static void on_power_click(lv_event_t *e) {
    (void)e;
    s_units[s_active].pow = !s_units[s_active].pow;
    send_cmd(&s_units[s_active]);
    refresh_ui();
}
static void on_temp_delta(lv_event_t *e) {
    int delta10 = (int)(intptr_t)lv_event_get_user_data(e);
    double nt = s_units[s_active].stemp + (delta10 / 10.0);
    if (nt < 10.0) nt = 10.0;
    if (nt > 32.0) nt = 32.0;
    s_units[s_active].stemp = nt;
    send_cmd(&s_units[s_active]);
    refresh_ui();
}
static void on_mode_click(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    s_units[s_active].mode = s_mode_vals[idx];
    send_cmd(&s_units[s_active]);
    refresh_ui();
}
static void on_fan_click(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    snprintf(s_units[s_active].f_rate, sizeof(s_units[s_active].f_rate), "%s", s_fan_vals[idx]);
    send_cmd(&s_units[s_active]);
    refresh_ui();
}
static void on_swing_click(lv_event_t *e) {
    (void)e;
    s_units[s_active].f_dir = (s_units[s_active].f_dir + 1) % 4;
    send_cmd(&s_units[s_active]);
    refresh_ui();
}

static void on_ta_focus(lv_event_t *e) {
    lv_obj_t *ta = lv_event_get_target(e);
    if (s_kb) lv_keyboard_set_textarea(s_kb, ta);
}
static void on_cfg_cancel(lv_event_t *e) {
    (void)e;
    if (s_cfg_modal) { lv_obj_del(s_cfg_modal); s_cfg_modal = NULL; s_kb = NULL; }
}
static void on_cfg_save(lv_event_t *e) {
    (void)e;
    if (s_ta_name && s_ta_ip) {
        snprintf(s_units[s_active].name, sizeof(s_units[s_active].name), "%s", lv_textarea_get_text(s_ta_name));
        snprintf(s_units[s_active].ip, sizeof(s_units[s_active].ip), "%s", lv_textarea_get_text(s_ta_ip));
        save_config();
        refresh_ui();
    }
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

    lv_obj_t *lbl = lv_label_create(s_cfg_modal);
    lv_label_set_text_fmt(lbl, "Unit %d: Naam & IP-adres", s_active + 1);
    lv_obj_set_style_text_font(lbl, SF(18), 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_pos(lbl, SX(16), SY(12));

    s_ta_name = lv_textarea_create(s_cfg_modal);
    lv_textarea_set_one_line(s_ta_name, true);
    lv_textarea_set_text(s_ta_name, s_units[s_active].name);
    lv_obj_set_size(s_ta_name, SX(200), SY(44));
    lv_obj_set_pos(s_ta_name, SX(16), SY(50));
    lv_obj_add_event_cb(s_ta_name, on_ta_focus, LV_EVENT_FOCUSED, NULL);

    s_ta_ip = lv_textarea_create(s_cfg_modal);
    lv_textarea_set_one_line(s_ta_ip, true);
    lv_textarea_set_text(s_ta_ip, s_units[s_active].ip);
    lv_obj_set_size(s_ta_ip, SX(200), SY(44));
    lv_obj_set_pos(s_ta_ip, SX(230), SY(50));
    lv_obj_add_event_cb(s_ta_ip, on_ta_focus, LV_EVENT_FOCUSED, NULL);

    lv_obj_t *b_save = lv_btn_create(s_cfg_modal);
    lv_obj_set_size(b_save, SX(110), SY(44));
    lv_obj_set_pos(b_save, SX(446), SY(50));
    lv_obj_set_style_bg_color(b_save, lv_color_hex(0x16a34a), 0);
    lv_obj_add_event_cb(b_save, on_cfg_save, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ls = lv_label_create(b_save);
    lv_label_set_text(ls, "Opslaan");
    lv_obj_center(ls);

    lv_obj_t *b_can = lv_btn_create(s_cfg_modal);
    lv_obj_set_size(b_can, SX(110), SY(44));
    lv_obj_set_pos(b_can, SX(568), SY(50));
    lv_obj_set_style_bg_color(b_can, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_add_event_cb(b_can, on_cfg_cancel, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lc = lv_label_create(b_can);
    lv_label_set_text(lc, "Annuleer");
    lv_obj_center(lc);

    s_kb = lv_keyboard_create(s_cfg_modal);
    lv_obj_set_size(s_kb, LV_PCT(100), SY(210));
    lv_obj_align(s_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_kb, s_ta_ip);
}

static void on_poll_timer(lv_timer_t *t) {
    (void)t;
    struct stat st;
    if (stat(STATE_PATH, &st) == 0 && st.st_mtime != s_last_mtime) {
        load_state();
        refresh_ui();
    }
}

static void on_modal_deleted(lv_event_t *e) {
    (void)e;
    if (s_poll_timer) { lv_timer_del(s_poll_timer); s_poll_timer = NULL; }
    s_modal = NULL;
    s_cfg_modal = NULL;
}

lv_obj_t * screen_create(void) {
    if (s_modal) { lv_obj_del(s_modal); s_modal = NULL; }
    for (int i = 0; i < MAX_UNITS; i++) {
        snprintf(s_units[i].name, sizeof(s_units[i].name), "Daikin %d", i + 1);
        s_units[i].stemp = 21.0;
        snprintf(s_units[i].f_rate, sizeof(s_units[i].f_rate), "A");
    }
    load_state();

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
    lv_label_set_text(title, "Daikin Airco");
    lv_obj_set_style_text_font(title, SF(22), 0);
    lv_obj_set_style_text_color(title, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_pos(title, SX(16), SY(12));

    /* Unit selector row (same size & font as Mode/Fan buttons) */
    for (int i = 0; i < MAX_UNITS; i++) {
        s_unit_btns[i] = lv_btn_create(s_modal);
        lv_obj_set_size(s_unit_btns[i], SX(236), SY(68));
        lv_obj_set_pos(s_unit_btns[i], SX(16) + i * SX(251), SY(60));
        lv_obj_set_style_radius(s_unit_btns[i], 10, 0);
        lv_obj_add_event_cb(s_unit_btns[i], on_unit_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        s_unit_lbls[i] = lv_label_create(s_unit_btns[i]);
        lv_obj_set_style_text_font(s_unit_lbls[i], SF(20), 0);
        lv_obj_center(s_unit_lbls[i]);
    }

    /* Main card: Indoor temp + Outdoor temp + Power + Setpoint +/- */
    lv_obj_t *card = lv_obj_create(s_modal);
    lv_obj_set_size(card, LV_HOR_RES - SX(32), SY(135));
    lv_obj_set_pos(card, SX(16), SY(140));
    lv_obj_set_style_bg_color(card, lv_color_hex(THEME_CARD_BG), 0);
    lv_obj_set_style_border_color(card, lv_color_hex(THEME_BORDER), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_radius(card, 12, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    s_lbl_indoor = lv_label_create(card);
    lv_obj_set_style_text_font(s_lbl_indoor, SF(36), 0);
    lv_obj_set_style_text_color(s_lbl_indoor, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_pos(s_lbl_indoor, SX(8), SY(8));

    s_lbl_outdoor = lv_label_create(card);
    lv_obj_set_style_text_font(s_lbl_outdoor, SF(16), 0);
    lv_obj_set_style_text_color(s_lbl_outdoor, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_set_pos(s_lbl_outdoor, SX(8), SY(64));

    s_btn_power = lv_btn_create(card);
    lv_obj_set_size(s_btn_power, SX(110), SY(56));
    lv_obj_align(s_btn_power, LV_ALIGN_RIGHT_MID, SX(-280), 0);
    lv_obj_add_event_cb(s_btn_power, on_power_click, LV_EVENT_CLICKED, NULL);
    s_lbl_power = lv_label_create(s_btn_power);
    lv_obj_set_style_text_font(s_lbl_power, SF(20), 0);
    lv_obj_center(s_lbl_power);

    lv_obj_t *b_minus = lv_btn_create(card);
    lv_obj_set_size(b_minus, SX(64), SY(56));
    lv_obj_align(b_minus, LV_ALIGN_RIGHT_MID, SX(-196), 0);
    lv_obj_set_style_bg_color(b_minus, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_add_event_cb(b_minus, on_temp_delta, LV_EVENT_CLICKED, (void *)(intptr_t)-5);
    lv_obj_t *lm = lv_label_create(b_minus);
    lv_label_set_text(lm, "-");
    lv_obj_set_style_text_font(lm, SF(28), 0);
    lv_obj_center(lm);

    s_lbl_setpoint = lv_label_create(card);
    lv_obj_set_width(s_lbl_setpoint, SX(96));
    lv_obj_set_style_text_align(s_lbl_setpoint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_lbl_setpoint, SF(30), 0);
    lv_obj_set_style_text_color(s_lbl_setpoint, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_align(s_lbl_setpoint, LV_ALIGN_RIGHT_MID, SX(-88), 0);

    lv_obj_t *b_plus = lv_btn_create(card);
    lv_obj_set_size(b_plus, SX(64), SY(56));
    lv_obj_align(b_plus, LV_ALIGN_RIGHT_MID, SX(-12), 0);
    lv_obj_set_style_bg_color(b_plus, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_add_event_cb(b_plus, on_temp_delta, LV_EVENT_CLICKED, (void *)(intptr_t)5);
    lv_obj_t *lp = lv_label_create(b_plus);
    lv_label_set_text(lp, "+");
    lv_obj_set_style_text_font(lp, SF(28), 0);
    lv_obj_center(lp);

    /* Mode row */
    for (int i = 0; i < 5; i++) {
        s_mode_btns[i] = lv_btn_create(s_modal);
        lv_obj_set_size(s_mode_btns[i], SX(186), SY(68));
        lv_obj_set_pos(s_mode_btns[i], SX(16) + i * SX(201), SY(289));
        lv_obj_set_style_radius(s_mode_btns[i], 10, 0);
        lv_obj_add_event_cb(s_mode_btns[i], on_mode_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *ml = lv_label_create(s_mode_btns[i]);
        lv_label_set_text(ml, s_mode_lbls[i]);
        lv_obj_set_style_text_font(ml, SF(20), 0);
        lv_obj_center(ml);
    }

    /* Fan + Swing row */
    for (int i = 0; i < 5; i++) {
        s_fan_btns[i] = lv_btn_create(s_modal);
        lv_obj_set_size(s_fan_btns[i], SX(138), SY(68));
        lv_obj_set_pos(s_fan_btns[i], SX(16) + i * SX(150), SY(371));
        lv_obj_set_style_radius(s_fan_btns[i], 10, 0);
        lv_obj_add_event_cb(s_fan_btns[i], on_fan_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *fl = lv_label_create(s_fan_btns[i]);
        lv_label_set_text(fl, s_fan_lbls[i]);
        lv_obj_set_style_text_font(fl, SF(20), 0);
        lv_obj_center(fl);
    }

    s_btn_swing = lv_btn_create(s_modal);
    lv_obj_set_size(s_btn_swing, SX(236), SY(68));
    lv_obj_set_pos(s_btn_swing, SX(770), SY(371));
    lv_obj_set_style_radius(s_btn_swing, 10, 0);
    lv_obj_set_style_bg_color(s_btn_swing, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_add_event_cb(s_btn_swing, on_swing_click, LV_EVENT_CLICKED, NULL);
    s_lbl_swing = lv_label_create(s_btn_swing);
    lv_obj_set_style_text_font(s_lbl_swing, SF(20), 0);
    lv_obj_center(s_lbl_swing);

    refresh_ui();
    s_poll_timer = lv_timer_create(on_poll_timer, 400, NULL);
    return s_modal;
}
