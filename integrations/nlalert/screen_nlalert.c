/*
 * screen_nlalert.c — FreeToon NL-Alert Detail & Settings Screen
 */

#define _GNU_SOURCE
#include "lvgl/lvgl.h"
#include "screens.h"
#include "display.h"
#include "i18n.h"
#include "settings.h"
#include "theme.h"
#include "plugin_abi.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

FT_PLUGIN_DECLARE_ABI(
    FT_SETTINGS_FIELD(home_light_mode));

#define BASE_DIR    "/mnt/data/integrations/nlalert"
#define CONF_PATH   BASE_DIR "/nlalert.conf"
#define STATE_PATH  BASE_DIR "/state.json"
#define TRIG_PATH   BASE_DIR "/reload.trig"

static double s_lat = 52.0135;
static double s_lon = 4.5400;
static int    s_days = 7;
static int    s_filter = 1;

static lv_obj_t * s_modal = NULL;
static lv_obj_t * s_badge = NULL;
static lv_obj_t * s_lbl_badge = NULL;
static lv_obj_t * s_lbl_coords = NULL;
static lv_obj_t * s_list_cont = NULL;
static lv_obj_t * s_btn_region = NULL;
static lv_obj_t * s_lbl_region = NULL;
static lv_obj_t * s_day_btns[3];
static const int  s_day_vals[3] = { 1, 7, 30 };
static const char * const s_day_lbls[3] = { "1d", "7d", "30d" };

static lv_timer_t * s_poll_timer = NULL;
static long s_last_mtime = 0;

/* Location modal */
static lv_obj_t * s_loc_modal = NULL;
static lv_obj_t * s_ta_lat = NULL;
static lv_obj_t * s_ta_lon = NULL;
static lv_obj_t * s_kb = NULL;

static void load_state_and_refresh(void);

static void read_config(void) {
    FILE *f = fopen(CONF_PATH, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "lat=", 4) == 0) s_lat = atof(line + 4);
        else if (strncmp(line, "lon=", 4) == 0) s_lon = atof(line + 4);
        else if (strncmp(line, "days=", 5) == 0) s_days = atoi(line + 5);
        else if (strncmp(line, "filter=", 7) == 0) s_filter = atoi(line + 7) ? 1 : 0;
    }
    fclose(f);
}

static void save_config_and_trigger(void) {
    mkdir(BASE_DIR, 0755);
    FILE *f = fopen(CONF_PATH, "w");
    if (f) {
        fprintf(f, "lat=%.4f\nlon=%.4f\ndays=%d\nfilter=%d\n",
                s_lat, s_lon, s_days, s_filter);
        fclose(f);
    }
    FILE *t = fopen(TRIG_PATH, "w");
    if (t) { fprintf(t, "1\n"); fclose(t); }
}

static void update_filter_buttons(void) {
    if (s_btn_region && s_lbl_region) {
        lv_label_set_text(s_lbl_region, s_filter ? "Mijn regio" : "Heel NL");
        lv_obj_set_style_bg_color(s_btn_region,
            lv_color_hex(s_filter ? 0x2563eb : THEME_BTN_BG), 0);
    }
    for (int i = 0; i < 3; i++) {
        if (!s_day_btns[i]) continue;
        int sel = (s_days == s_day_vals[i]);
        lv_obj_set_style_bg_color(s_day_btns[i],
            lv_color_hex(sel ? 0x2563eb : THEME_BTN_BG), 0);
    }
    if (s_lbl_coords) {
        char buf[64];
        snprintf(buf, sizeof(buf), "%.4f, %.4f", s_lat, s_lon);
        lv_label_set_text(s_lbl_coords, buf);
    }
}

static void on_close_click(lv_event_t *e) { (void)e; ui_pop(); }

static void on_refresh_click(lv_event_t *e) {
    (void)e;
    FILE *t = fopen(TRIG_PATH, "w");
    if (t) { fprintf(t, "1\n"); fclose(t); }
    load_state_and_refresh();
}

static void on_region_click(lv_event_t *e) {
    (void)e;
    s_filter = !s_filter;
    update_filter_buttons();
    save_config_and_trigger();
}

static void on_day_click(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx >= 0 && idx < 3) {
        s_days = s_day_vals[idx];
        update_filter_buttons();
        save_config_and_trigger();
    }
}

static void on_ta_focus(lv_event_t *e) {
    lv_obj_t *ta = lv_event_get_target(e);
    if (s_kb) lv_keyboard_set_textarea(s_kb, ta);
}

static void on_loc_cancel(lv_event_t *e) {
    (void)e;
    if (s_loc_modal) { lv_obj_del(s_loc_modal); s_loc_modal = NULL; s_kb = NULL; }
}

static void on_loc_save(lv_event_t *e) {
    (void)e;
    if (s_ta_lat && s_ta_lon) {
        s_lat = atof(lv_textarea_get_text(s_ta_lat));
        s_lon = atof(lv_textarea_get_text(s_ta_lon));
        update_filter_buttons();
        save_config_and_trigger();
    }
    on_loc_cancel(NULL);
}

static void on_loc_open(lv_event_t *e) {
    (void)e;
    if (s_loc_modal) return;
    s_loc_modal = lv_obj_create(s_modal);
    lv_obj_set_size(s_loc_modal, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(s_loc_modal, 0, 0);
    lv_obj_set_style_bg_color(s_loc_modal, lv_color_hex(THEME_BG), 0);
    lv_obj_set_style_border_width(s_loc_modal, 0, 0);
    lv_obj_clear_flag(s_loc_modal, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *lbl = lv_label_create(s_loc_modal);
    lv_label_set_text(lbl, "Locatie (Latitude / Longitude)");
    lv_obj_set_style_text_font(lbl, SF(18), 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_pos(lbl, SX(16), SY(12));

    char slat[24], slon[24];
    snprintf(slat, sizeof(slat), "%.4f", s_lat);
    snprintf(slon, sizeof(slon), "%.4f", s_lon);

    s_ta_lat = lv_textarea_create(s_loc_modal);
    lv_textarea_set_one_line(s_ta_lat, true);
    lv_textarea_set_text(s_ta_lat, slat);
    lv_obj_set_size(s_ta_lat, SX(180), SY(44));
    lv_obj_set_pos(s_ta_lat, SX(16), SY(50));
    lv_obj_add_event_cb(s_ta_lat, on_ta_focus, LV_EVENT_FOCUSED, NULL);

    s_ta_lon = lv_textarea_create(s_loc_modal);
    lv_textarea_set_one_line(s_ta_lon, true);
    lv_textarea_set_text(s_ta_lon, slon);
    lv_obj_set_size(s_ta_lon, SX(180), SY(44));
    lv_obj_set_pos(s_ta_lon, SX(210), SY(50));
    lv_obj_add_event_cb(s_ta_lon, on_ta_focus, LV_EVENT_FOCUSED, NULL);

    lv_obj_t *b_save = lv_btn_create(s_loc_modal);
    lv_obj_set_size(b_save, SX(120), SY(44));
    lv_obj_set_pos(b_save, SX(410), SY(50));
    lv_obj_set_style_bg_color(b_save, lv_color_hex(0x16a34a), 0);
    lv_obj_add_event_cb(b_save, on_loc_save, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ls = lv_label_create(b_save);
    lv_label_set_text(ls, "Opslaan");
    lv_obj_center(ls);

    lv_obj_t *b_can = lv_btn_create(s_loc_modal);
    lv_obj_set_size(b_can, SX(110), SY(44));
    lv_obj_set_pos(b_can, SX(542), SY(50));
    lv_obj_set_style_bg_color(b_can, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_add_event_cb(b_can, on_loc_cancel, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lc = lv_label_create(b_can);
    lv_label_set_text(lc, "Annuleer");
    lv_obj_center(lc);

    s_kb = lv_keyboard_create(s_loc_modal);
    lv_keyboard_set_mode(s_kb, LV_KEYBOARD_MODE_NUMBER);
    lv_obj_set_size(s_kb, LV_PCT(100), SY(210));
    lv_obj_align(s_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_kb, s_ta_lat);
}

static int json_get_int(const char *s, const char *key, int def) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(s, pat);
    return p ? atoi(p + strlen(pat)) : def;
}

static int json_get_str(const char *obj, const char *end, const char *key,
                        char *out, size_t outsz) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(obj, pat);
    if (!p || p >= end) { out[0] = '\0'; return 0; }
    p += strlen(pat);
    size_t o = 0;
    while (p < end && *p != '"' && o + 1 < outsz) {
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

static void add_alert_card(const char *start_at, int active, const char *msg) {
    lv_obj_t *card = lv_obj_create(s_list_cont);
    lv_obj_set_width(card, LV_PCT(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(card, lv_color_hex(THEME_CARD_BG), 0);
    lv_obj_set_style_border_color(card, lv_color_hex(active ? 0xef4444 : THEME_BORDER), 0);
    lv_obj_set_style_border_width(card, active ? 2 : 1, 0);
    lv_obj_set_style_radius(card, 10, 0);
    lv_obj_set_style_pad_all(card, SX(10), 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    char hdr[64];
    snprintf(hdr, sizeof(hdr), "%s   %s",
             active ? "[ACTIEF]" : "[Verlopen]",
             (start_at && start_at[0]) ? start_at : "");

    lv_obj_t *lh = lv_label_create(card);
    lv_label_set_text(lh, hdr);
    lv_obj_set_style_text_font(lh, SF(14), 0);
    lv_obj_set_style_text_color(lh, lv_color_hex(active ? 0xf87171 : THEME_TEXT_DIM), 0);
    lv_obj_set_pos(lh, 0, 0);

    lv_obj_t *lm = lv_label_create(card);
    lv_label_set_text(lm, msg);
    lv_label_set_long_mode(lm, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(lm, LV_PCT(100));
    lv_obj_set_style_text_font(lm, SF(16), 0);
    lv_obj_set_style_text_color(lm, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_pos(lm, 0, SY(22));
}

static void load_state_and_refresh(void) {
    if (!s_modal || !s_list_cont) return;
    struct stat st;
    if (stat(STATE_PATH, &st) == 0) s_last_mtime = st.st_mtime;

    FILE *f = fopen(STATE_PATH, "r");
    lv_obj_clean(s_list_cont);
    if (!f) {
        lv_label_set_text(s_lbl_badge, "Wachten op data...");
        lv_obj_set_style_bg_color(s_badge, lv_color_hex(THEME_BTN_BG), 0);
        add_alert_card("", 0, "Nog geen NL-Alert gegevens opgehaald.");
        return;
    }

    char *buf = malloc(65536);
    if (!buf) { fclose(f); return; }
    size_t n = fread(buf, 1, 65535, f);
    buf[n] = '\0';
    fclose(f);

    int active = json_get_int(buf, "active", 0);
    int count  = json_get_int(buf, "count", 0);
    int err    = json_get_int(buf, "error", 0);
    if (err) {
        lv_label_set_text(s_lbl_badge, "Verbindingsfout");
        lv_obj_set_style_bg_color(s_badge, lv_color_hex(0xb45309), 0);
        add_alert_card("", 0, "Kon NL-Alert API niet bereiken. Controleer de internetverbinding.");
        free(buf);
        return;
    }
    if (active > 0) {
        char btxt[32];
        snprintf(btxt, sizeof(btxt), "%d ACTIEF", active);
        lv_label_set_text(s_lbl_badge, btxt);
        lv_obj_set_style_bg_color(s_badge, lv_color_hex(0xdc2626), 0);
    } else {
        lv_label_set_text(s_lbl_badge, "Geen actieve meldingen");
        lv_obj_set_style_bg_color(s_badge, lv_color_hex(0x16a34a), 0);
    }

    if (count == 0) {
        add_alert_card("", 0, "Geen NL-Alert meldingen in de gekozen regio en periode.");
    } else {
        const char *arr = strstr(buf, "\"alerts\":[");
        const char *p = arr ? arr + 10 : buf;
        while (p && *p) {
            const char *o0 = strchr(p, '{');
            if (!o0) break;
            const char *o1 = strchr(o0, '}');
            if (!o1) break;
            char start_at[32], msg[512];
            int act = json_get_int(o0, "active", 0);
            json_get_str(o0, o1, "start_at", start_at, sizeof(start_at));
            json_get_str(o0, o1, "message", msg, sizeof(msg));
            if (msg[0]) add_alert_card(start_at, act, msg);
            p = o1 + 1;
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
    s_loc_modal = NULL;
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

    lv_obj_t *b_ref = lv_btn_create(s_modal);
    lv_obj_set_size(b_ref, x_w, x_h);
    lv_obj_align(b_ref, LV_ALIGN_TOP_RIGHT, SX(-12) - x_w - SX(8), SY(8));
    lv_obj_set_style_bg_color(b_ref, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_add_event_cb(b_ref, on_refresh_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lr = lv_label_create(b_ref);
    lv_label_set_text(lr, LV_SYMBOL_REFRESH);
    lv_obj_center(lr);

    lv_obj_t *title = lv_label_create(s_modal);
    lv_label_set_text(title, "NL-Alert");
    lv_obj_set_style_text_font(title, SF(24), 0);
    lv_obj_set_style_text_color(title, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_pos(title, SX(16), SY(12));

    s_badge = lv_obj_create(s_modal);
    lv_obj_set_size(s_badge, SX(220), SY(32));
    lv_obj_set_pos(s_badge, SX(140), SY(12));
    lv_obj_set_style_radius(s_badge, 16, 0);
    lv_obj_set_style_border_width(s_badge, 0, 0);
    lv_obj_clear_flag(s_badge, LV_OBJ_FLAG_SCROLLABLE);
    s_lbl_badge = lv_label_create(s_badge);
    lv_obj_set_style_text_font(s_lbl_badge, SF(14), 0);
    lv_obj_set_style_text_color(s_lbl_badge, lv_color_hex(0xffffff), 0);
    lv_obj_center(s_lbl_badge);

    /* Filter / Settings row */
    int row2_y = SY(58);
    s_btn_region = lv_btn_create(s_modal);
    lv_obj_set_size(s_btn_region, SX(130), SY(36));
    lv_obj_set_pos(s_btn_region, SX(16), row2_y);
    lv_obj_add_event_cb(s_btn_region, on_region_click, LV_EVENT_CLICKED, NULL);
    s_lbl_region = lv_label_create(s_btn_region);
    lv_obj_center(s_lbl_region);

    for (int i = 0; i < 3; i++) {
        s_day_btns[i] = lv_btn_create(s_modal);
        lv_obj_set_size(s_day_btns[i], SX(56), SY(36));
        lv_obj_set_pos(s_day_btns[i], SX(156) + i * SX(62), row2_y);
        lv_obj_add_event_cb(s_day_btns[i], on_day_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *dl = lv_label_create(s_day_btns[i]);
        lv_label_set_text(dl, s_day_lbls[i]);
        lv_obj_center(dl);
    }

    lv_obj_t *b_loc = lv_btn_create(s_modal);
    lv_obj_set_size(b_loc, SX(120), SY(36));
    lv_obj_set_pos(b_loc, SX(354), row2_y);
    lv_obj_set_style_bg_color(b_loc, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_add_event_cb(b_loc, on_loc_open, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ll = lv_label_create(b_loc);
    lv_label_set_text(ll, "Locatie");
    lv_obj_center(ll);

    s_lbl_coords = lv_label_create(s_modal);
    lv_obj_set_style_text_font(s_lbl_coords, SF(14), 0);
    lv_obj_set_style_text_color(s_lbl_coords, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_set_pos(s_lbl_coords, SX(486), row2_y + SY(9));

    update_filter_buttons();

    /* Scrollable list */
    int list_y = SY(104);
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
