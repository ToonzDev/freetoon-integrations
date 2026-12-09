/*
 * screen_p2000.c — FreeToon P2000 Meldingen Detail & Settings Plugin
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

#define BASE_DIR    "/mnt/data/integrations/p2000"
#define CONF_PATH   BASE_DIR "/p2000.conf"
#define STATE_PATH  BASE_DIR "/state.json"
#define TRIG_PATH   BASE_DIR "/reload.trig"

static char s_city[64] = "";
static int  s_source = 0;
static int  s_notify = 0;

static lv_obj_t * s_modal = NULL;
static lv_obj_t * s_lbl_region = NULL;
static lv_obj_t * s_btn_src = NULL;
static lv_obj_t * s_lbl_src = NULL;
static lv_obj_t * s_btn_notify = NULL;
static lv_obj_t * s_lbl_notify = NULL;
static lv_obj_t * s_list_cont = NULL;

static lv_timer_t * s_poll_timer = NULL;
static long s_last_mtime = 0;

/* City settings modal */
static lv_obj_t * s_cfg_modal = NULL;
static lv_obj_t * s_ta_city = NULL;
static lv_obj_t * s_kb = NULL;

static void load_state_and_refresh(void);

static void read_config(void) {
    FILE *f = fopen(CONF_PATH, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (strncmp(line, "city=", 5) == 0) snprintf(s_city, sizeof(s_city), "%s", line + 5);
        else if (strncmp(line, "source=", 7) == 0) s_source = atoi(line + 7) ? 1 : 0;
        else if (strncmp(line, "notify=", 7) == 0) s_notify = atoi(line + 7) ? 1 : 0;
    }
    fclose(f);
}

static void save_config_and_trigger(void) {
    mkdir(BASE_DIR, 0755);
    FILE *f = fopen(CONF_PATH, "w");
    if (f) {
        fprintf(f, "city=%s\nsource=%d\nnotify=%d\n", s_city, s_source, s_notify);
        fclose(f);
    }
    FILE *t = fopen(TRIG_PATH, "w");
    if (t) { fprintf(t, "1\n"); fclose(t); }
}

static void update_header_controls(void) {
    if (s_lbl_region) {
        lv_label_set_text(s_lbl_region, s_city[0] ? s_city : "Heel Nederland");
    }
    if (s_lbl_src) {
        lv_label_set_text(s_lbl_src, s_source ? "Alarmeringen.nl" : "Sirenes.app");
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
static void on_src_click(lv_event_t *e) {
    (void)e;
    s_source = !s_source;
    update_header_controls();
    save_config_and_trigger();
}
static void on_notify_click(lv_event_t *e) {
    (void)e;
    s_notify = !s_notify;
    update_header_controls();
    save_config_and_trigger();
}

static void on_cfg_cancel(lv_event_t *e) {
    (void)e;
    if (s_cfg_modal) { lv_obj_del(s_cfg_modal); s_cfg_modal = NULL; s_kb = NULL; }
}
static void on_cfg_save(lv_event_t *e) {
    (void)e;
    if (s_ta_city) {
        snprintf(s_city, sizeof(s_city), "%s", lv_textarea_get_text(s_ta_city));
        update_header_controls();
        save_config_and_trigger();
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
    lv_label_set_text(lbl, "Gemeente / Woonplaats (leeg = heel NL)");
    lv_obj_set_style_text_font(lbl, SF(18), 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_pos(lbl, SX(16), SY(12));

    s_ta_city = lv_textarea_create(s_cfg_modal);
    lv_textarea_set_one_line(s_ta_city, true);
    lv_textarea_set_text(s_ta_city, s_city);
    lv_obj_set_size(s_ta_city, SX(360), SY(44));
    lv_obj_set_pos(s_ta_city, SX(16), SY(50));

    lv_obj_t *b_save = lv_btn_create(s_cfg_modal);
    lv_obj_set_size(b_save, SX(120), SY(44));
    lv_obj_set_pos(b_save, SX(396), SY(50));
    lv_obj_set_style_bg_color(b_save, lv_color_hex(0x16a34a), 0);
    lv_obj_add_event_cb(b_save, on_cfg_save, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ls = lv_label_create(b_save);
    lv_label_set_text(ls, "Opslaan");
    lv_obj_center(ls);

    lv_obj_t *b_can = lv_btn_create(s_cfg_modal);
    lv_obj_set_size(b_can, SX(110), SY(44));
    lv_obj_set_pos(b_can, SX(528), SY(50));
    lv_obj_set_style_bg_color(b_can, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_add_event_cb(b_can, on_cfg_cancel, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lc = lv_label_create(b_can);
    lv_label_set_text(lc, "Annuleer");
    lv_obj_center(lc);

    s_kb = lv_keyboard_create(s_cfg_modal);
    lv_obj_set_size(s_kb, LV_PCT(100), SY(210));
    lv_obj_align(s_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_kb, s_ta_city);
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

static uint32_t disc_color(char d) {
    switch (d) {
        case 'B': return 0xef4444; /* Brandweer: red */
        case 'A': return 0xeab308; /* Ambulance: yellow */
        case 'P': return 0x3b82f6; /* Politie: blue */
        default:  return 0xf97316; /* Overig: orange */
    }
}

static void add_item_card(char disc, const char *pub, const char *title, const char *desc) {
    lv_obj_t *card = lv_obj_create(s_list_cont);
    lv_obj_set_width(card, LV_PCT(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(card, lv_color_hex(THEME_CARD_BG), 0);
    lv_obj_set_style_border_color(card, lv_color_hex(disc_color(disc)), 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_radius(card, 10, 0);
    lv_obj_set_style_pad_all(card, SX(10), 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *lp = lv_label_create(card);
    lv_label_set_text(lp, pub && pub[0] ? pub : "P2000");
    lv_obj_set_style_text_font(lp, SF(13), 0);
    lv_obj_set_style_text_color(lp, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_set_pos(lp, 0, 0);

    lv_obj_t *lt = lv_label_create(card);
    lv_label_set_text(lt, title);
    lv_label_set_long_mode(lt, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(lt, LV_PCT(100));
    lv_obj_set_style_text_font(lt, SF(16), 0);
    lv_obj_set_style_text_color(lt, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_pos(lt, 0, SY(20));

    if (desc && desc[0] && strcmp(desc, title) != 0) {
        lv_obj_t *ld = lv_label_create(card);
        lv_label_set_text(ld, desc);
        lv_label_set_long_mode(ld, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(ld, LV_PCT(100));
        lv_obj_set_style_text_font(ld, SF(14), 0);
        lv_obj_set_style_text_color(ld, lv_color_hex(THEME_TEXT_DIM), 0);
        lv_obj_set_pos(ld, 0, SY(44));
    }
}

static void load_state_and_refresh(void) {
    if (!s_modal || !s_list_cont) return;
    struct stat st;
    if (stat(STATE_PATH, &st) == 0) s_last_mtime = st.st_mtime;

    FILE *f = fopen(STATE_PATH, "r");
    lv_obj_clean(s_list_cont);
    if (!f) {
        add_item_card('O', "", "Wachten op P2000 meldingen...", "");
        return;
    }

    char *buf = malloc(65536);
    if (!buf) { fclose(f); return; }
    size_t n = fread(buf, 1, 65535, f);
    buf[n] = '\0';
    fclose(f);

    int err = json_get_int(buf, "error", 0);
    int count = json_get_int(buf, "count", 0);
    if (err) {
        add_item_card('O', "", "Kon P2000 feed niet ophalen.", "Controleer internetverbinding of woonplaats.");
        free(buf);
        return;
    }
    if (count == 0) {
        add_item_card('O', "", "Geen P2000 meldingen gevonden.", "");
    } else {
        const char *arr = strstr(buf, "\"items\":[");
        const char *p = arr ? arr + 9 : buf;
        while (p && *p) {
            const char *o0 = strchr(p, '{');
            if (!o0) break;
            const char *o1 = strchr(o0, '}');
            if (!o1) break;
            char disc[8], pub[48], title[192], desc[256];
            json_get_str(o0, o1, "disc", disc, sizeof(disc));
            json_get_str(o0, o1, "pub", pub, sizeof(pub));
            json_get_str(o0, o1, "title", title, sizeof(title));
            json_get_str(o0, o1, "desc", desc, sizeof(desc));
            if (title[0]) add_item_card(disc[0] ? disc[0] : 'O', pub, title, desc);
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
    lv_label_set_text(title, "P2000 Meldingen");
    lv_obj_set_style_text_font(title, SF(22), 0);
    lv_obj_set_style_text_color(title, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_pos(title, SX(16), SY(12));

    s_lbl_region = lv_label_create(s_modal);
    lv_obj_set_style_text_font(s_lbl_region, SF(16), 0);
    lv_obj_set_style_text_color(s_lbl_region, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_set_pos(s_lbl_region, SX(240), SY(16));

    /* Controls row */
    int row2_y = SY(58);
    s_btn_src = lv_btn_create(s_modal);
    lv_obj_set_size(s_btn_src, SX(190), SY(38));
    lv_obj_set_pos(s_btn_src, SX(16), row2_y);
    lv_obj_set_style_bg_color(s_btn_src, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_add_event_cb(s_btn_src, on_src_click, LV_EVENT_CLICKED, NULL);
    s_lbl_src = lv_label_create(s_btn_src);
    lv_obj_center(s_lbl_src);

    s_btn_notify = lv_btn_create(s_modal);
    lv_obj_set_size(s_btn_notify, SX(190), SY(38));
    lv_obj_set_pos(s_btn_notify, SX(220), row2_y);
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
