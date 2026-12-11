/*
 * screen_sonos.c — Full-screen Sonos Player & Favorites modal.
 * Provides room selector, playback state, transport controls, volume slider,
 * and a browsable list of Sonos favorites / radio stations for instant playback.
 */
#include "lvgl/lvgl.h"
#include "screens.h"
#include "display.h"
#include "i18n.h"
#include "sonos.h"
#include "settings.h"
#include "theme.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <pthread.h>
#include "plugin_abi.h"
#include "plugin_ui.h"

/* Every settings field this plugin (screen_sonos.c + sonos.c) touches;
 * toonui refuses to load us if any of them moved. tr() reads `language`. */
FT_PLUGIN_DECLARE_ABI(
    FT_SETTINGS_FIELD(language),
    FT_SETTINGS_FIELD(home_light_mode),
    FT_SETTINGS_FIELD(sonos_enabled),
    FT_SETTINGS_FIELD(sonos_host),
    FT_SETTINGS_FIELD(sonos_zone));

static lv_obj_t * s_modal = NULL;
static lv_obj_t * s_dd_zone = NULL;
static lv_obj_t * s_dd_source = NULL;
static lv_obj_t * s_lbl_status = NULL;
static lv_obj_t * s_lbl_title = NULL;
static lv_obj_t * s_lbl_artist = NULL;
static lv_obj_t * s_lbl_album = NULL;
static lv_obj_t * s_btn_play = NULL;
static lv_obj_t * s_lbl_play = NULL;
static lv_obj_t * s_art_box = NULL;
static lv_obj_t * s_img_art = NULL;
static lv_obj_t * s_slider_pos = NULL;
static lv_obj_t * s_lbl_time = NULL;
static lv_obj_t * s_pos_container = NULL;
static lv_obj_t * s_lbl_vol = NULL;
static lv_obj_t * s_fav_list = NULL;
static lv_obj_t * s_lbl_fav_msg = NULL;
static lv_obj_t * s_lbl_zone_msg = NULL;
static lv_timer_t * s_refresh_timer = NULL;

/* Forward declarations */
static void open_playlist_tracks_view(const char * name, const char * id_or_uri, sonos_source_t src);
static void close_playlist_tracks_view(void);
static void populate_tracks_list(void);
static void open_search_view(void);
static void close_search_view(void);
static void close_message_view(void);
static void on_msg_open(lv_event_t * e);
static void populate_search_results(void);
static void on_search_click(lv_event_t * e);
static void sonos_save_ui_state(void);
static void sonos_load_ui_state(void);

static bool s_pos_dragging = false;
static int  s_art_last_ver = -1;
static char     s_pending_name[64] = "";
static uint32_t s_pending_until = 0;
static uint32_t s_last_item_click = 0;

/* Multi-source items loading (Favorites / Sonos Playlists / Spotify) */
static sonos_spotify_cfg_t s_spot_cfg = {0};
static sonos_source_t      s_cur_source = SONOS_SRC_FAVORITES;
static int                 s_cur_spot_user = 0;
static sonos_item_t        s_items[SONOS_MAX_ITEMS];
static int                 s_item_count = 0;
static volatile int        s_items_loading = 0;
static volatile int        s_items_ready = 0;
static volatile int        s_tracks_ready = 0;
static volatile int        s_search_ready = 0;
static char                s_probed_rooms[SONOS_MAX_ZONES][48];
static int                 s_probe_count = 0;
static volatile int        s_zone_probing = 0;
static volatile int        s_zone_probe_ready = 0;
static uint32_t            s_zone_msg_until = 0;

static void * items_loader_thread(void * arg) {
    (void)arg;
    int n = sonos_get_source_items(s_cur_source, s_cur_spot_user, s_items, SONOS_MAX_ITEMS);
    s_item_count = n;
    s_items_ready = 1;
    s_items_loading = 0;
    return NULL;
}

static void trigger_load_items(void) {
    if (s_items_loading) return;
    s_items_loading = 1;
    s_items_ready = 0;
    pthread_t tid;
    if (pthread_create(&tid, NULL, items_loader_thread, NULL) == 0) {
        pthread_detach(tid);
    } else {
        s_items_loading = 0;
    }
}

static void on_modal_deleted(lv_event_t * e) {
    (void)e;
    if (s_refresh_timer) {
        lv_timer_del(s_refresh_timer);
        s_refresh_timer = NULL;
    }
    close_playlist_tracks_view();
    close_search_view();
    close_message_view();
    s_modal = NULL;
    s_art_box = NULL;
    s_img_art = NULL;
    s_slider_pos = NULL;
    s_lbl_time = NULL;
    s_pos_container = NULL;
    s_lbl_vol = NULL;
    s_lbl_status = NULL;
    s_lbl_title = NULL;
    s_lbl_artist = NULL;
    s_lbl_album = NULL;
    s_btn_play = NULL;
    s_lbl_play = NULL;
    s_fav_list = NULL;
    s_lbl_fav_msg = NULL;
    s_lbl_zone_msg = NULL;
    s_pos_dragging = false;
    s_art_last_ver = -1;
    s_pending_name[0] = 0;
    s_pending_until = 0;
    s_zone_probing = 0;
    s_zone_probe_ready = 0;
    s_zone_msg_until = 0;
    sonos_stop();
}

static void on_close_click(lv_event_t * e) {
    (void)e;
    sonos_save_ui_state();
    ui_pop();
}

static void * zone_probe_thread(void * arg) {
    (void)arg;
    s_probe_count = sonos_probe(s_probed_rooms, SONOS_MAX_ZONES);
    s_zone_probe_ready = 1;
    s_zone_probing = 0;
    return NULL;
}

static void trigger_zone_probe(void) {
    if (s_zone_probing) return;
    s_zone_probing = 1;
    s_zone_probe_ready = 0;
    if (s_lbl_zone_msg) {
        lv_label_set_text(s_lbl_zone_msg, tr("Zoeken...", "Searching..."));
        lv_obj_set_style_text_color(s_lbl_zone_msg, lv_color_hex(THEME_TEXT_DIM), 0);
        lv_obj_clear_flag(s_lbl_zone_msg, LV_OBJ_FLAG_HIDDEN);
    }
    pthread_t tid;
    if (pthread_create(&tid, NULL, zone_probe_thread, NULL) == 0) {
        pthread_detach(tid);
    } else {
        s_zone_probing = 0;
        if (s_lbl_zone_msg) lv_obj_add_flag(s_lbl_zone_msg, LV_OBJ_FLAG_HIDDEN);
    }
}

static void on_refresh_zone_click(lv_event_t * e) {
    (void)e;
    trigger_zone_probe();
}

static void on_play_pause_click(lv_event_t * e) {
    (void)e;
    fprintf(stderr, "[screen_sonos] on_play_pause_click\n");
    sonos_play_pause();
}

static void on_prev_click(lv_event_t * e) {
    (void)e;
    fprintf(stderr, "[screen_sonos] on_prev_click\n");
    sonos_prev();
}

static void on_next_click(lv_event_t * e) {
    (void)e;
    fprintf(stderr, "[screen_sonos] on_next_click\n");
    sonos_next();
}

static void on_vol_down_click(lv_event_t * e) {
    (void)e;
    fprintf(stderr, "[screen_sonos] on_vol_down_click\n");
    sonos_volume_down();
}

static void on_vol_up_click(lv_event_t * e) {
    (void)e;
    fprintf(stderr, "[screen_sonos] on_vol_up_click\n");
    sonos_volume_up();
}

static void format_time(int sec, char * out, size_t outsz) {
    if (sec < 0) sec = 0;
    int m = sec / 60;
    int s = sec % 60;
    snprintf(out, outsz, "%02d:%02d", m, s);
}

static void on_pos_slider_event(lv_event_t * e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t * slider = lv_event_get_target(e);
    if (code == LV_EVENT_PRESSED) {
        s_pos_dragging = true;
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (s_pos_dragging) {
            s_pos_dragging = false;
            int val = lv_slider_get_value(slider);
            sonos_seek(val);
        }
    } else if (code == LV_EVENT_VALUE_CHANGED) {
        int val = lv_slider_get_value(slider);
        sonos_state_t st;
        sonos_get_snapshot(&st);
        char e_buf[16], d_buf[16];
        format_time(val, e_buf, sizeof e_buf);
        format_time(st.duration, d_buf, sizeof d_buf);
        if (s_lbl_time) lv_label_set_text_fmt(s_lbl_time, "%s / %s", e_buf, d_buf);
    }
}

static void on_zone_change(lv_event_t * e) {
    lv_obj_t * dd = lv_event_get_target(e);
    char buf[48];
    lv_dropdown_get_selected_str(dd, buf, sizeof buf);
    if (buf[0]) {
        sonos_set_zone(buf);
        sonos_save_ui_state();
        trigger_load_items();
    }
}

static void on_source_change(lv_event_t * e) {
    lv_obj_t * dd = lv_event_get_target(e);
    int sel = lv_dropdown_get_selected(dd);
    if (sel == 0) {
        s_cur_source = SONOS_SRC_FAVORITES;
        s_cur_spot_user = 0;
    } else if (sel == 1) {
        s_cur_source = SONOS_SRC_PLAYLISTS;
        s_cur_spot_user = 0;
    } else {
        s_cur_source = SONOS_SRC_SPOTIFY;
        s_cur_spot_user = sel - 2;
    }
    if (s_lbl_fav_msg) {
        lv_label_set_text(s_lbl_fav_msg, tr("Laden...", "Loading..."));
        lv_obj_clear_flag(s_lbl_fav_msg, LV_OBJ_FLAG_HIDDEN);
    }
    sonos_save_ui_state();
    trigger_load_items();
}

static void on_item_click(lv_event_t * e) {
    uint32_t now = lv_tick_get();
    if (now - s_last_item_click < 500) {
        return; /* Debounce accidental rapid double-tap */
    }
    s_last_item_click = now;

    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || idx >= s_item_count) return;
    const sonos_item_t * it = &s_items[idx];

    if (s_cur_source == SONOS_SRC_FAVORITES) {
        snprintf(s_pending_name, sizeof s_pending_name, "%s", it->name);
        s_pending_until = now + 4000;
        sonos_play_favorite(it->name);
        if (s_lbl_status) {
            lv_label_set_text_fmt(s_lbl_status, "▶ %s...", it->name);
            lv_obj_set_style_text_color(s_lbl_status, lv_color_hex(0x22cc66), 0);
        }
    } else {
        const char * target_id = (s_cur_source == SONOS_SRC_SPOTIFY) ? (it->uri[0] ? it->uri : it->id) : (it->id[0] ? it->id : (it->uri[0] ? it->uri : it->name));
        open_playlist_tracks_view(it->name, target_id, s_cur_source);
    }
}

static void on_fav_refresh_click(lv_event_t * e) {
    (void)e;
    if (s_lbl_fav_msg) {
        lv_label_set_text(s_lbl_fav_msg, tr("Laden...", "Loading..."));
        lv_obj_clear_flag(s_lbl_fav_msg, LV_OBJ_FLAG_HIDDEN);
    }
    sonos_save_ui_state();
    trigger_load_items();
}

static void populate_items_list(void) {
    if (!s_fav_list) return;
    lv_obj_clean(s_fav_list);

    if (s_item_count <= 0) {
        lv_obj_t * m = lv_label_create(s_fav_list);
        if (s_cur_source == SONOS_SRC_FAVORITES)
            lv_label_set_text(m, tr("Geen favorieten gevonden in Sonos.", "No favorites found in Sonos."));
        else if (s_cur_source == SONOS_SRC_PLAYLISTS)
            lv_label_set_text(m, tr("Geen Sonos-afspeellijsten gevonden.", "No Sonos playlists found."));
        else
            lv_label_set_text(m, tr("Geen Spotify-afspeellijsten gevonden.", "No Spotify playlists found."));
        lv_obj_set_style_text_color(m, lv_color_hex(THEME_TEXT_DIM), 0);
        lv_obj_set_style_text_font(m, SF(18), 0);
        return;
    }

    const char * sym = LV_SYMBOL_AUDIO;
    if (s_cur_source == SONOS_SRC_PLAYLISTS || s_cur_source == SONOS_SRC_SPOTIFY) sym = LV_SYMBOL_LIST;

    for (int i = 0; i < s_item_count; i++) {
        lv_obj_t * btn = lv_btn_create(s_fav_list);
        lv_obj_set_size(btn, SX(450), SY(52));
        lv_obj_set_style_bg_color(btn, lv_color_hex(THEME_ROW_BG), 0);
        lv_obj_set_style_radius(btn, 10, 0);
        lv_obj_set_style_pad_all(btn, SX(10), 0);
        lv_obj_add_event_cb(btn, on_item_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t * ico = lv_label_create(btn);
        lv_label_set_text(ico, sym);
        lv_obj_set_style_text_color(ico, lv_color_hex(THEME_ACCENT_BLUE), 0);
        lv_obj_set_style_text_font(ico, SF(18), 0);
        lv_obj_align(ico, LV_ALIGN_LEFT_MID, SX(4), 0);

        lv_obj_t * lbl = lv_label_create(btn);
        sonos_sanitize_utf8(s_items[i].name);
        lv_label_set_text(lbl, s_items[i].name);
        lv_obj_set_style_text_color(lbl, lv_color_hex(THEME_TEXT_HI), 0);
        lv_obj_set_style_text_font(lbl, SF(18), 0);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_width(lbl, SX(390));
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, SX(34), 0);
    }
}

static void sonos_modal_tick_cb(lv_timer_t * t) {
    (void)t;
    if (!s_modal) return;

    /* Check if background zone probe completed */
    if (s_zone_probe_ready) {
        s_zone_probe_ready = 0;
        if (s_dd_zone && s_probe_count > 0) {
            char opts[1024] = "";
            int sel_idx = 0;
            for (int i = 0; i < s_probe_count; i++) {
                if (opts[0]) strncat(opts, "\n", sizeof opts - strlen(opts) - 1);
                strncat(opts, s_probed_rooms[i], sizeof opts - strlen(opts) - 1);
                if (settings.sonos_zone[0] && strcasecmp(settings.sonos_zone, s_probed_rooms[i]) == 0)
                    sel_idx = i;
            }
            lv_dropdown_set_options(s_dd_zone, opts);
            lv_dropdown_set_selected(s_dd_zone, sel_idx);
        }
        if (s_lbl_zone_msg) {
            if (s_probe_count <= 0) {
                lv_label_set_text(s_lbl_zone_msg, tr("Geen kamers gevonden", "No rooms found"));
                lv_obj_set_style_text_color(s_lbl_zone_msg, lv_color_hex(0xff4444), 0);
            } else if (s_probe_count == 1) {
                lv_label_set_text(s_lbl_zone_msg, tr("1 kamer gevonden", "1 room found"));
                lv_obj_set_style_text_color(s_lbl_zone_msg, lv_color_hex(THEME_ACCENT_BLUE), 0);
            } else {
                lv_label_set_text_fmt(s_lbl_zone_msg, "%d %s", s_probe_count, tr("kamers gevonden", "rooms found"));
                lv_obj_set_style_text_color(s_lbl_zone_msg, lv_color_hex(THEME_ACCENT_BLUE), 0);
            }
            lv_obj_clear_flag(s_lbl_zone_msg, LV_OBJ_FLAG_HIDDEN);
            s_zone_msg_until = lv_tick_get() + 5000;
        }
    }

    if (s_zone_msg_until && lv_tick_get() > s_zone_msg_until) {
        s_zone_msg_until = 0;
        if (s_lbl_zone_msg && !s_zone_probing) {
            lv_obj_add_flag(s_lbl_zone_msg, LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* Check if background items load completed */
    if (s_items_ready) {
        s_items_ready = 0;
        if (s_lbl_fav_msg) lv_obj_add_flag(s_lbl_fav_msg, LV_OBJ_FLAG_HIDDEN);
        populate_items_list();
    }
    if (s_tracks_ready) {
        s_tracks_ready = 0;
        populate_tracks_list();
    }
    if (s_search_ready) {
        s_search_ready = 0;
        populate_search_results();
    }

    sonos_state_t st;
    sonos_get_snapshot(&st);

    if (!st.connected) {
        if (s_lbl_status) {
            lv_label_set_text(s_lbl_status, tr(LV_SYMBOL_WARNING " Zoeken naar Sonos...", LV_SYMBOL_WARNING " Searching for Sonos..."));
            lv_obj_set_style_text_color(s_lbl_status, lv_color_hex(0xff4444), 0);
        }
        if (s_lbl_title) lv_label_set_text(s_lbl_title, tr("Controleer of speakers aanstaan", "Check if speakers are turned on"));
        if (s_lbl_artist) lv_label_set_text(s_lbl_artist, "");
        if (s_lbl_album) lv_label_set_text(s_lbl_album, "");
        if (s_art_box) lv_obj_add_flag(s_art_box, LV_OBJ_FLAG_HIDDEN);
        if (s_pos_container) lv_obj_add_flag(s_pos_container, LV_OBJ_FLAG_HIDDEN);
        if (s_lbl_title) { lv_obj_set_pos(s_lbl_title, 0, SY(36)); lv_obj_set_width(s_lbl_title, SX(436)); }
        if (s_lbl_artist) { lv_obj_set_pos(s_lbl_artist, 0, SY(96)); lv_obj_set_width(s_lbl_artist, SX(436)); }
        if (s_lbl_album) { lv_obj_set_pos(s_lbl_album, 0, SY(124)); lv_obj_set_width(s_lbl_album, SX(436)); }
        return;
    }

    /* Check pending playlist / favorite load status */
    if (s_pending_name[0]) {
        uint32_t now = lv_tick_get();
        if (now > s_pending_until || (st.playing && st.title[0])) {
            s_pending_name[0] = 0;
        }
    }

    /* Playback status */
    if (s_lbl_status) {
        if (s_pending_name[0]) {
            lv_label_set_text_fmt(s_lbl_status, "▶ %s...", s_pending_name);
            lv_obj_set_style_text_color(s_lbl_status, lv_color_hex(0x22cc66), 0);
        } else if (st.playing) {
            lv_label_set_text(s_lbl_status, tr("Speelt", "Playing"));
            lv_obj_set_style_text_color(s_lbl_status, lv_color_hex(0x22cc66), 0);
        } else {
            lv_label_set_text(s_lbl_status, tr("Gepauzeerd", "Paused"));
            lv_obj_set_style_text_color(s_lbl_status, lv_color_hex(0xffaa22), 0);
        }
    }

    /* Artwork update */
    int art_ver = 0;
    const lv_img_dsc_t * art_dsc = sonos_get_art_big(&art_ver);
    if (art_ver != s_art_last_ver) {
        s_art_last_ver = art_ver;
        if (art_dsc && s_img_art && s_art_box) {
            lv_img_set_zoom(s_img_art, LV_IMG_ZOOM_NONE);
            lv_img_set_src(s_img_art, art_dsc);
            lv_obj_invalidate(s_img_art);
            lv_obj_clear_flag(s_art_box, LV_OBJ_FLAG_HIDDEN);

            if (s_lbl_title) {
                lv_obj_set_pos(s_lbl_title, SX(142), SY(36));
                lv_obj_set_width(s_lbl_title, SX(294));
            }
            if (s_lbl_artist) {
                lv_obj_set_pos(s_lbl_artist, SX(142), SY(96));
                lv_obj_set_width(s_lbl_artist, SX(294));
            }
            if (s_lbl_album) {
                lv_obj_set_pos(s_lbl_album, SX(142), SY(124));
                lv_obj_set_width(s_lbl_album, SX(294));
            }
        } else {
            if (s_art_box) lv_obj_add_flag(s_art_box, LV_OBJ_FLAG_HIDDEN);
            if (s_lbl_title) {
                lv_obj_set_pos(s_lbl_title, 0, SY(36));
                lv_obj_set_width(s_lbl_title, SX(436));
            }
            if (s_lbl_artist) {
                lv_obj_set_pos(s_lbl_artist, 0, SY(96));
                lv_obj_set_width(s_lbl_artist, SX(436));
            }
            if (s_lbl_album) {
                lv_obj_set_pos(s_lbl_album, 0, SY(124));
                lv_obj_set_width(s_lbl_album, SX(436));
            }
        }
    }

    /* Track metadata */
    sonos_sanitize_utf8(st.title);
    sonos_sanitize_utf8(st.artist);
    sonos_sanitize_utf8(st.album);
    sonos_sanitize_utf8(s_pending_name);
    if (s_lbl_title) {
        if (st.title[0]) lv_label_set_text(s_lbl_title, st.title);
        else if (s_pending_name[0]) lv_label_set_text(s_lbl_title, s_pending_name);
        else lv_label_set_text(s_lbl_title, st.playing ? tr("Geen titel", "No title") : tr("Geen muziek", "No music"));
    }
    if (s_lbl_artist) {
        lv_label_set_text(s_lbl_artist, st.artist[0] ? st.artist : "");
    }
    if (s_lbl_album) {
        lv_label_set_text(s_lbl_album, st.album[0] ? st.album : "");
    }

    /* Play/Pause button symbol */
    if (s_lbl_play) {
        lv_label_set_text(s_lbl_play, st.playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    }

    /* Track position slider */
    if (!st.is_radio && st.duration > 0) {
        if (s_pos_container) lv_obj_clear_flag(s_pos_container, LV_OBJ_FLAG_HIDDEN);
        if (s_slider_pos && !s_pos_dragging) {
            lv_slider_set_range(s_slider_pos, 0, st.duration);
            lv_slider_set_value(s_slider_pos, st.elapsed, LV_ANIM_OFF);
        }
        if (s_lbl_time && !s_pos_dragging) {
            char e_buf[16], d_buf[16];
            format_time(st.elapsed, e_buf, sizeof e_buf);
            format_time(st.duration, d_buf, sizeof d_buf);
            lv_label_set_text_fmt(s_lbl_time, "%s / %s", e_buf, d_buf);
        }
    } else {
        if (s_pos_container) lv_obj_add_flag(s_pos_container, LV_OBJ_FLAG_HIDDEN);
    }

    /* Volume label */
    if (s_lbl_vol) {
        lv_label_set_text_fmt(s_lbl_vol, "%s: %d%%", tr("Volume", "Volume"), st.volume);
    }
}

/* =========================================================================
 * Playlist Tracks View
 * ========================================================================= */
static lv_obj_t * s_tracks_view = NULL;
static lv_obj_t * s_tracks_list = NULL;
static lv_obj_t * s_lbl_tracks_subtitle = NULL;
static sonos_track_t s_tracks[SONOS_MAX_TRACKS];
static int           s_track_count = 0;
static volatile int  s_tracks_loading = 0;
static char          s_cur_playlist_name[64] = "";
static char          s_cur_playlist_id[128] = "";
static sonos_source_t s_tracks_source = SONOS_SRC_PLAYLISTS;

static void sonos_save_ui_state(void) {
    mkdir("/mnt/data/integrations/sonos", 0755);
    FILE * f = fopen("/mnt/data/integrations/sonos/ui_state.json", "w");
    if (!f) f = fopen("/tmp/sonos_ui_state.json", "w");
    if (!f) return;
    fprintf(f, "{\"source\":%d,\"spot_user\":%d,\"in_pl\":%d,\"pl_name\":\"%s\",\"pl_id\":\"%s\",\"pl_src\":%d,\"zone\":\"%s\"}\n",
            (int)s_cur_source, s_cur_spot_user, s_tracks_view ? 1 : 0,
            s_cur_playlist_name, s_cur_playlist_id, (int)s_tracks_source,
            settings.sonos_zone);
    fclose(f);
}

static int s_restore_pl = 0;
static void sonos_load_ui_state(void) {
    FILE * f = fopen("/mnt/data/integrations/sonos/ui_state.json", "r");
    if (!f) f = fopen("/tmp/sonos_ui_state.json", "r");
    if (!f) return;
    char buf[512] = "";
    if (fgets(buf, sizeof buf, f)) {
        int src = 0, spot = 0, in_pl = 0, pl_src = 0;
        char name[128] = "", id[128] = "";
        char * p;
        if ((p = strstr(buf, "\"source\":"))) src = atoi(p + 9);
        if ((p = strstr(buf, "\"spot_user\":"))) spot = atoi(p + 12);
        if ((p = strstr(buf, "\"in_pl\":"))) in_pl = atoi(p + 8);
        if ((p = strstr(buf, "\"pl_src\":"))) pl_src = atoi(p + 9);
        if ((p = strstr(buf, "\"pl_name\":\""))) {
            char * end = strchr(p + 11, '"');
            if (end) { size_t n = end - (p + 11); if (n < sizeof name) { memcpy(name, p + 11, n); name[n] = 0; } }
        }
        if ((p = strstr(buf, "\"pl_id\":\""))) {
            char * end = strchr(p + 9, '"');
            if (end) { size_t n = end - (p + 9); if (n < sizeof id) { memcpy(id, p + 9, n); id[n] = 0; } }
        }
        if ((p = strstr(buf, "\"zone\":\""))) {
            char * end = strchr(p + 8, '"');
            if (end) {
                size_t n = end - (p + 8);
                if (n < sizeof settings.sonos_zone && !settings.sonos_zone[0]) {
                    memcpy(settings.sonos_zone, p + 8, n);
                    settings.sonos_zone[n] = 0;
                }
            }
        }
        s_cur_source = (sonos_source_t)src;
        s_cur_spot_user = spot;
        if (in_pl && name[0] && id[0]) {
            snprintf(s_cur_playlist_name, sizeof s_cur_playlist_name, "%s", name);
            snprintf(s_cur_playlist_id, sizeof s_cur_playlist_id, "%s", id);
            s_tracks_source = (sonos_source_t)pl_src;
            s_restore_pl = 1;
        } else {
            s_restore_pl = 0;
        }
    }
    fclose(f);
}

static void * tracks_loader_thread(void * arg) {
    (void)arg;
    int n = sonos_get_playlist_tracks(s_tracks_source, s_cur_playlist_id, s_tracks, SONOS_MAX_TRACKS);
    s_track_count = n;
    s_tracks_ready = 1;
    s_tracks_loading = 0;
    return NULL;
}

static void trigger_load_tracks(void) {
    if (s_tracks_loading) return;
    s_tracks_loading = 1;
    s_tracks_ready = 0;
    pthread_t tid;
    if (pthread_create(&tid, NULL, tracks_loader_thread, NULL) == 0) {
        pthread_detach(tid);
    } else {
        s_tracks_loading = 0;
    }
}

static void close_playlist_tracks_view(void) {
    if (s_tracks_view) {
        lv_obj_del(s_tracks_view);
        s_tracks_view = NULL;
        s_tracks_list = NULL;
        s_lbl_tracks_subtitle = NULL;
    }
    s_track_count = 0;
    s_cur_playlist_name[0] = '\0';
    s_cur_playlist_id[0] = '\0';
    sonos_save_ui_state();
}

static void on_tracks_back_click(lv_event_t * e) {
    (void)e;
    close_playlist_tracks_view();
}

static void on_track_click(lv_event_t * e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || idx >= s_track_count) return;
    const sonos_track_t * trk = &s_tracks[idx];

    snprintf(s_pending_name, sizeof s_pending_name, "%s", trk->title);
    s_pending_until = lv_tick_get() + 4000;

    if (s_tracks_source == SONOS_SRC_PLAYLISTS) {
        sonos_play_playlist_track(s_cur_playlist_id, trk->track_nr);
    } else {
        sonos_play_spotify_playlist_track(s_cur_playlist_id, trk->track_nr, trk->uri);
    }

    if (s_lbl_status) {
        lv_label_set_text_fmt(s_lbl_status, "▶ %s...", trk->title);
        lv_obj_set_style_text_color(s_lbl_status, lv_color_hex(0x22cc66), 0);
    }
}

static void on_tracks_play_all_click(lv_event_t * e) {
    (void)e;
    snprintf(s_pending_name, sizeof s_pending_name, "%s", s_cur_playlist_name);
    s_pending_until = lv_tick_get() + 4000;

    if (s_tracks_source == SONOS_SRC_PLAYLISTS) {
        sonos_play_playlist_track(s_cur_playlist_id, 1);
    } else {
        sonos_play_spotify_playlist_track(s_cur_playlist_id, 1, "");
    }

    if (s_lbl_status) {
        lv_label_set_text_fmt(s_lbl_status, "▶ %s...", s_cur_playlist_name);
        lv_obj_set_style_text_color(s_lbl_status, lv_color_hex(0x22cc66), 0);
    }
}

static void populate_tracks_list(void) {
    if (!s_tracks_list || !s_tracks_view) return;
    lv_obj_clean(s_tracks_list);

    if (s_lbl_tracks_subtitle) {
        if (s_track_count <= 0) {
            lv_label_set_text(s_lbl_tracks_subtitle, tr("Geen nummers gevonden in deze afspeellijst", "No tracks found in this playlist"));
        } else {
            lv_label_set_text_fmt(s_lbl_tracks_subtitle, "%d %s", s_track_count, tr("nummers (tik om af te spelen)", "tracks (tap to play)"));
        }
    }

    for (int i = 0; i < s_track_count; i++) {
        lv_obj_t * btn = lv_btn_create(s_tracks_list);
        lv_obj_set_size(btn, SX(450), SY(52));
        lv_obj_set_style_bg_color(btn, lv_color_hex(THEME_ROW_BG), 0);
        lv_obj_set_style_radius(btn, 10, 0);
        lv_obj_set_style_pad_all(btn, SX(8), 0);
        lv_obj_add_event_cb(btn, on_track_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        /* Track number badge */
        lv_obj_t * nr_lbl = lv_label_create(btn);
        lv_label_set_text_fmt(nr_lbl, "%d.", s_tracks[i].track_nr);
        lv_obj_set_style_text_color(nr_lbl, lv_color_hex(THEME_ACCENT_BLUE), 0);
        lv_obj_set_style_text_font(nr_lbl, SF(15), 0);
        lv_obj_align(nr_lbl, LV_ALIGN_LEFT_MID, SX(2), 0);

        /* Title & Artist label */
        lv_obj_t * lbl = lv_label_create(btn);
        sonos_sanitize_utf8(s_tracks[i].title);
        sonos_sanitize_utf8(s_tracks[i].artist);
        if (s_tracks[i].artist[0]) {
            lv_label_set_text_fmt(lbl, "%s - %s", s_tracks[i].title, s_tracks[i].artist);
        } else {
            lv_label_set_text(lbl, s_tracks[i].title);
        }
        lv_obj_set_style_text_color(lbl, lv_color_hex(THEME_TEXT_HI), 0);
        lv_obj_set_style_text_font(lbl, SF(15), 0);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_width(lbl, SX(340));
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, SX(32), 0);

        /* Duration */
        if (s_tracks[i].duration > 0) {
            lv_obj_t * dur_lbl = lv_label_create(btn);
            char d_buf[16];
            format_time(s_tracks[i].duration, d_buf, sizeof d_buf);
            lv_label_set_text(dur_lbl, d_buf);
            lv_obj_set_style_text_color(dur_lbl, lv_color_hex(THEME_TEXT_DIM), 0);
            lv_obj_set_style_text_font(dur_lbl, SF(13), 0);
            lv_obj_align(dur_lbl, LV_ALIGN_RIGHT_MID, SX(-4), 0);
        }
    }
}

static void open_playlist_tracks_view(const char * name, const char * id_or_uri, sonos_source_t src) {
    if (!s_modal) return;
    close_playlist_tracks_view();

    snprintf(s_cur_playlist_name, sizeof s_cur_playlist_name, "%s", name ? name : "");
    sonos_sanitize_utf8(s_cur_playlist_name);
    snprintf(s_cur_playlist_id, sizeof s_cur_playlist_id, "%s", id_or_uri ? id_or_uri : "");
    s_tracks_source = src;
    s_track_count = 0;

    s_tracks_view = lv_obj_create(s_modal);
    lv_obj_set_size(s_tracks_view, SX(490), SY(510));
    lv_obj_set_pos(s_tracks_view, SX(514), SY(74));
    lv_obj_set_style_bg_color(s_tracks_view, lv_color_hex(THEME_CARD_BG), 0);
    lv_obj_set_style_radius(s_tracks_view, 16, 0);
    lv_obj_set_style_border_color(s_tracks_view, lv_color_hex(THEME_BORDER), 0);
    lv_obj_set_style_border_width(s_tracks_view, settings.home_light_mode ? 1 : 0, 0);
    lv_obj_set_style_pad_all(s_tracks_view, SX(14), 0);
    lv_obj_clear_flag(s_tracks_view, LV_OBJ_FLAG_SCROLLABLE);

    /* Back button */
    lv_obj_t * btn_back = lv_btn_create(s_tracks_view);
    lv_obj_set_size(btn_back, SX(80), SY(44));
    lv_obj_align(btn_back, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_bg_color(btn_back, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_set_style_radius(btn_back, 8, 0);
    lv_obj_add_event_cb(btn_back, on_tracks_back_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t * bkl = lv_label_create(btn_back);
    lv_label_set_text_fmt(bkl, "%s %s", LV_SYMBOL_LEFT, tr("Terug", "Back"));
    lv_obj_set_style_text_color(bkl, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_style_text_font(bkl, SF(15), 0);
    lv_obj_center(bkl);

    /* Playlist title label */
    lv_obj_t * lbl_title = lv_label_create(s_tracks_view);
    lv_label_set_text(lbl_title, s_cur_playlist_name);
    lv_obj_set_style_text_font(lbl_title, SF(18), 0);
    lv_obj_set_style_text_color(lbl_title, lv_color_hex(THEME_TEXT_HI), 0);
    lv_label_set_long_mode(lbl_title, LV_LABEL_LONG_DOT);
    lv_obj_set_width(lbl_title, SX(240));
    lv_obj_align(lbl_title, LV_ALIGN_TOP_LEFT, SX(90), SY(10));

    /* Play all button */
    lv_obj_t * btn_all = lv_btn_create(s_tracks_view);
    lv_obj_set_size(btn_all, SX(110), SY(44));
    lv_obj_align(btn_all, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_set_style_bg_color(btn_all, lv_color_hex(settings.home_light_mode ? 0x2563eb : 0x2a5d96), 0);
    lv_obj_set_style_radius(btn_all, 8, 0);
    lv_obj_add_event_cb(btn_all, on_tracks_play_all_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t * all_lbl = lv_label_create(btn_all);
    lv_label_set_text_fmt(all_lbl, "%s %s", LV_SYMBOL_PLAY, tr("Alles", "Play all"));
    lv_obj_set_style_text_color(all_lbl, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_font(all_lbl, SF(15), 0);
    lv_obj_center(all_lbl);

    /* Subtitle */
    s_lbl_tracks_subtitle = lv_label_create(s_tracks_view);
    lv_obj_set_style_text_font(s_lbl_tracks_subtitle, SF(14), 0);
    lv_obj_set_style_text_color(s_lbl_tracks_subtitle, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_label_set_text(s_lbl_tracks_subtitle, tr("Nummers ophalen...", "Fetching tracks..."));
    lv_obj_align(s_lbl_tracks_subtitle, LV_ALIGN_TOP_LEFT, SX(6), SY(52));

    /* Tracks list container */
    s_tracks_list = lv_obj_create(s_tracks_view);
    lv_obj_set_size(s_tracks_list, SX(466), SY(418));
    lv_obj_set_pos(s_tracks_list, 0, SY(74));
    lv_obj_set_style_bg_opa(s_tracks_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_tracks_list, 0, 0);
    lv_obj_set_style_pad_all(s_tracks_list, 0, 0);
    lv_obj_set_style_pad_row(s_tracks_list, 6, 0);
    lv_obj_add_flag(s_tracks_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_tracks_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_tracks_list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_flex_flow(s_tracks_list, LV_FLEX_FLOW_COLUMN);

    trigger_load_tracks();
    sonos_save_ui_state();
}

/* =========================================================================
 * Spotify Music Search View
 * ========================================================================= */
static lv_obj_t * s_search_modal = NULL;
static lv_obj_t * s_ta_search = NULL;
static lv_obj_t * s_kb_search = NULL;
static lv_obj_t * s_search_list = NULL;
static lv_obj_t * s_btn_cat_tracks = NULL;
static lv_obj_t * s_btn_cat_albums = NULL;
static lv_obj_t * s_btn_cat_playlists = NULL;
static lv_obj_t * s_lbl_search_msg = NULL;
static sonos_search_result_t s_search_res = {0};
static sonos_search_type_t   s_search_cat = SONOS_SEARCH_TRACKS;
static volatile int          s_search_loading = 0;
static char                  s_last_query[128] = "";

static void close_search_view(void) {
    if (s_search_modal) {
        lv_obj_del(s_search_modal);
        s_search_modal = NULL;
        s_ta_search = NULL;
        s_kb_search = NULL;
        s_search_list = NULL;
        s_btn_cat_tracks = NULL;
        s_btn_cat_albums = NULL;
        s_btn_cat_playlists = NULL;
        s_lbl_search_msg = NULL;
    }
}

static void on_search_close_click(lv_event_t * e) {
    (void)e;
    close_search_view();
}

static void * search_loader_thread(void * arg) {
    (void)arg;
    sonos_spotify_search(s_last_query, &s_search_res);
    s_search_ready = 1;
    s_search_loading = 0;
    return NULL;
}

static void trigger_spotify_search(const char * q) {
    if (!q || !q[0] || s_search_loading) return;
    snprintf(s_last_query, sizeof s_last_query, "%s", q);
    s_search_loading = 1;
    s_search_ready = 0;
    if (s_lbl_search_msg) {
        lv_label_set_text_fmt(s_lbl_search_msg, "%s '%s'...", tr("Zoeken naar", "Searching for"), q);
    }
    if (s_kb_search) {
        lv_obj_add_flag(s_kb_search, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_search_list) {
        lv_obj_set_height(s_search_list, SY(440));
    }
    pthread_t tid;
    if (pthread_create(&tid, NULL, search_loader_thread, NULL) == 0) {
        pthread_detach(tid);
    } else {
        s_search_loading = 0;
    }
}

static void on_search_go_click(lv_event_t * e) {
    (void)e;
    if (!s_ta_search) return;
    const char * txt = lv_textarea_get_text(s_ta_search);
    if (txt && txt[0]) trigger_spotify_search(txt);
}

static void on_search_kb_event(lv_event_t * e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) {
        on_search_go_click(NULL);
    } else if (code == LV_EVENT_CANCEL) {
        if (s_kb_search) lv_obj_add_flag(s_kb_search, LV_OBJ_FLAG_HIDDEN);
        if (s_search_list) lv_obj_set_height(s_search_list, SY(440));
    }
}

static void on_ta_search_click(lv_event_t * e) {
    (void)e;
    if (s_kb_search) {
        lv_obj_clear_flag(s_kb_search, LV_OBJ_FLAG_HIDDEN);
        if (s_search_list) lv_obj_set_height(s_search_list, SY(220));
    }
}

static void set_cat_btn_style(lv_obj_t * btn, bool selected) {
    if (!btn) return;
    if (selected) {
        lv_obj_set_style_bg_color(btn, lv_color_hex(THEME_ACCENT_BLUE), 0);
        lv_obj_set_style_border_width(btn, 0, 0);
        lv_obj_t * l = lv_obj_get_child(btn, 0);
        if (l) lv_obj_set_style_text_color(l, lv_color_hex(0xffffff), 0);
    } else {
        lv_obj_set_style_bg_color(btn, lv_color_hex(THEME_BTN_BG), 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_border_color(btn, lv_color_hex(THEME_BORDER), 0);
        lv_obj_t * l = lv_obj_get_child(btn, 0);
        if (l) lv_obj_set_style_text_color(l, lv_color_hex(THEME_TEXT_HI), 0);
    }
}

static void update_cat_buttons_style(void) {
    set_cat_btn_style(s_btn_cat_tracks, s_search_cat == SONOS_SEARCH_TRACKS);
    set_cat_btn_style(s_btn_cat_albums, s_search_cat == SONOS_SEARCH_ALBUMS);
    set_cat_btn_style(s_btn_cat_playlists, s_search_cat == SONOS_SEARCH_PLAYLISTS);
}

static void on_cat_click(lv_event_t * e) {
    int cat = (int)(intptr_t)lv_event_get_user_data(e);
    s_search_cat = (sonos_search_type_t)cat;
    update_cat_buttons_style();
    populate_search_results();
}

static void on_search_result_item_click(lv_event_t * e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (s_search_cat == SONOS_SEARCH_TRACKS) {
        if (idx < 0 || idx >= s_search_res.track_count) return;
        const sonos_search_item_t * item = &s_search_res.tracks[idx];
        snprintf(s_pending_name, sizeof s_pending_name, "%s", item->name);
        s_pending_until = lv_tick_get() + 4000;
        sonos_play_spotify(item->uri);
        if (s_lbl_status) {
            lv_label_set_text_fmt(s_lbl_status, "▶ %s...", item->name);
            lv_obj_set_style_text_color(s_lbl_status, lv_color_hex(0x22cc66), 0);
        }
        close_search_view();
    } else if (s_search_cat == SONOS_SEARCH_ALBUMS) {
        if (idx < 0 || idx >= s_search_res.album_count) return;
        const sonos_search_item_t * item = &s_search_res.albums[idx];
        snprintf(s_pending_name, sizeof s_pending_name, "%s", item->name);
        s_pending_until = lv_tick_get() + 4000;
        sonos_play_spotify(item->uri);
        if (s_lbl_status) {
            lv_label_set_text_fmt(s_lbl_status, "▶ %s...", item->name);
            lv_obj_set_style_text_color(s_lbl_status, lv_color_hex(0x22cc66), 0);
        }
        close_search_view();
    } else if (s_search_cat == SONOS_SEARCH_PLAYLISTS) {
        if (idx < 0 || idx >= s_search_res.playlist_count) return;
        const sonos_search_item_t * item = &s_search_res.playlists[idx];
        char pl_name[96], pl_uri[128];
        snprintf(pl_name, sizeof pl_name, "%s", item->name);
        snprintf(pl_uri, sizeof pl_uri, "%s", item->uri);
        close_search_view();
        open_playlist_tracks_view(pl_name, pl_uri, SONOS_SRC_SPOTIFY);
    }
}

static void populate_search_results(void) {
    if (!s_search_list || !s_search_modal) return;
    lv_obj_clean(s_search_list);

    if (s_btn_cat_tracks) {
        lv_obj_t * l = lv_obj_get_child(s_btn_cat_tracks, 0);
        if (l) lv_label_set_text_fmt(l, "%s (%d)", tr("Nummers", "Tracks"), s_search_res.track_count);
    }
    if (s_btn_cat_albums) {
        lv_obj_t * l = lv_obj_get_child(s_btn_cat_albums, 0);
        if (l) lv_label_set_text_fmt(l, "%s (%d)", tr("Albums", "Albums"), s_search_res.album_count);
    }
    if (s_btn_cat_playlists) {
        lv_obj_t * l = lv_obj_get_child(s_btn_cat_playlists, 0);
        if (l) lv_label_set_text_fmt(l, "%s (%d)", tr("Playlists", "Playlists"), s_search_res.playlist_count);
    }
    update_cat_buttons_style();

    int count = 0;
    if (s_search_cat == SONOS_SEARCH_TRACKS) count = s_search_res.track_count;
    else if (s_search_cat == SONOS_SEARCH_ALBUMS) count = s_search_res.album_count;
    else count = s_search_res.playlist_count;

    if (s_lbl_search_msg) {
        if (count == 0) {
            lv_label_set_text(s_lbl_search_msg, tr("Geen resultaten gevonden in deze categorie", "No results found in this category"));
        } else {
            lv_label_set_text_fmt(s_lbl_search_msg, "%d %s", count, tr("resultaten gevonden", "results found"));
        }
    }

    for (int i = 0; i < count; i++) {
        lv_obj_t * btn = lv_btn_create(s_search_list);
        lv_obj_set_size(btn, SX(940), SY(52));
        lv_obj_set_style_bg_color(btn, lv_color_hex(THEME_ROW_BG), 0);
        lv_obj_set_style_radius(btn, 10, 0);
        lv_obj_set_style_pad_all(btn, SX(10), 0);
        lv_obj_add_event_cb(btn, on_search_result_item_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        const char * sym = LV_SYMBOL_PLAY;
        const char * name = "";
        const char * artist = "";
        int dur = 0;

        if (s_search_cat == SONOS_SEARCH_TRACKS) {
            sym = LV_SYMBOL_PLAY;
            name = s_search_res.tracks[i].name;
            artist = s_search_res.tracks[i].artist;
            dur = s_search_res.tracks[i].duration;
        } else if (s_search_cat == SONOS_SEARCH_ALBUMS) {
            sym = LV_SYMBOL_AUDIO;
            name = s_search_res.albums[i].name;
            artist = s_search_res.albums[i].artist;
        } else {
            sym = LV_SYMBOL_LIST;
            name = s_search_res.playlists[i].name;
            artist = s_search_res.playlists[i].artist;
        }

        lv_obj_t * ico = lv_label_create(btn);
        lv_label_set_text(ico, sym);
        lv_obj_set_style_text_color(ico, lv_color_hex(0x22cc66), 0);
        lv_obj_set_style_text_font(ico, SF(18), 0);
        lv_obj_align(ico, LV_ALIGN_LEFT_MID, SX(4), 0);

        char s_name[96], s_art[64];
        snprintf(s_name, sizeof s_name, "%s", name);
        snprintf(s_art, sizeof s_art, "%s", artist);
        sonos_sanitize_utf8(s_name);
        sonos_sanitize_utf8(s_art);

        lv_obj_t * lbl = lv_label_create(btn);
        if (s_art[0]) {
            lv_label_set_text_fmt(lbl, "%s - %s", s_name, s_art);
        } else {
            lv_label_set_text(lbl, s_name);
        }
        lv_obj_set_style_text_color(lbl, lv_color_hex(THEME_TEXT_HI), 0);
        lv_obj_set_style_text_font(lbl, SF(16), 0);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_width(lbl, SX(780));
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, SX(36), 0);

        if (dur > 0) {
            lv_obj_t * dur_lbl = lv_label_create(btn);
            char d_buf[16];
            format_time(dur, d_buf, sizeof d_buf);
            lv_label_set_text(dur_lbl, d_buf);
            lv_obj_set_style_text_color(dur_lbl, lv_color_hex(THEME_TEXT_DIM), 0);
            lv_obj_set_style_text_font(dur_lbl, SF(14), 0);
            lv_obj_align(dur_lbl, LV_ALIGN_RIGHT_MID, SX(-4), 0);
        }
    }
}

static void open_search_view(void) {
    if (s_search_modal) return;

    s_search_modal = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_search_modal, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(s_search_modal, 0, 0);
    lv_obj_set_style_bg_color(s_search_modal, lv_color_hex(THEME_BG), 0);
    lv_obj_set_style_border_width(s_search_modal, 0, 0);
    lv_obj_set_style_radius(s_search_modal, 0, 0);
    lv_obj_set_style_pad_all(s_search_modal, 0, 0);
    lv_obj_clear_flag(s_search_modal, LV_OBJ_FLAG_SCROLLABLE);

    /* header as ui_page (plugin_ui.h) */
    plugin_close_button(s_search_modal, on_search_close_click, NULL);

    lv_obj_t * title = lv_label_create(s_search_modal);
    lv_obj_set_style_text_color(title, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_style_text_font(title, SF(24), 0);
    lv_label_set_text_fmt(title, "%s Spotify", tr("Zoeken in", "Search in"));
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, PLUGIN_TITLE_X, plugin_title_y(SF(24)));

    /* Search input row */
    s_ta_search = lv_textarea_create(s_search_modal);
    lv_obj_set_size(s_ta_search, SX(560), SY(46));
    lv_obj_set_pos(s_ta_search, SX(20), SY(60));
    lv_textarea_set_placeholder_text(s_ta_search, tr("Typ artiest, nummer of album...", "Type artist, song or album..."));
    lv_textarea_set_one_line(s_ta_search, true);
    lv_obj_set_style_text_font(s_ta_search, SF(16), 0);
    lv_obj_set_style_bg_color(s_ta_search, lv_color_hex(THEME_CARD_BG), 0);
    lv_obj_set_style_text_color(s_ta_search, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_style_border_color(s_ta_search, lv_color_hex(THEME_BORDER), 0);
    lv_obj_add_event_cb(s_ta_search, on_ta_search_click, LV_EVENT_CLICKED, NULL);

    lv_obj_t * btn_go = lv_btn_create(s_search_modal);
    lv_obj_set_size(btn_go, SX(110), SY(46));
    lv_obj_set_pos(btn_go, SX(590), SY(60));
    lv_obj_set_style_bg_color(btn_go, lv_color_hex(settings.home_light_mode ? 0x2563eb : 0x38bdf8), 0);
    lv_obj_set_style_radius(btn_go, 10, 0);
    lv_obj_add_event_cb(btn_go, on_search_go_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t * gol = lv_label_create(btn_go);
    lv_label_set_text(gol, tr("Zoek", "Search"));
    lv_obj_set_style_text_color(gol, lv_color_hex(settings.home_light_mode ? 0xffffff : 0x0f1a2a), 0);
    lv_obj_set_style_text_font(gol, SF(16), 0);
    lv_obj_center(gol);

    /* Category Buttons row */
    int cat_w = SX(125);
    int cat_h = SY(38);
    int cat_y = SY(116);
    int cat_x = SX(20);

    s_btn_cat_tracks = lv_btn_create(s_search_modal);
    lv_obj_set_size(s_btn_cat_tracks, cat_w, cat_h);
    lv_obj_set_pos(s_btn_cat_tracks, cat_x, cat_y);
    lv_obj_set_style_radius(s_btn_cat_tracks, 8, 0);
    lv_obj_add_event_cb(s_btn_cat_tracks, on_cat_click, LV_EVENT_CLICKED, (void *)(intptr_t)SONOS_SEARCH_TRACKS);
    lv_obj_t * ctl1 = lv_label_create(s_btn_cat_tracks);
    lv_label_set_text_fmt(ctl1, "%s (%d)", tr("Nummers", "Tracks"), 0);
    lv_obj_set_style_text_font(ctl1, SF(14), 0);
    lv_obj_center(ctl1);
    cat_x += cat_w + SX(10);

    s_btn_cat_albums = lv_btn_create(s_search_modal);
    lv_obj_set_size(s_btn_cat_albums, cat_w, cat_h);
    lv_obj_set_pos(s_btn_cat_albums, cat_x, cat_y);
    lv_obj_set_style_radius(s_btn_cat_albums, 8, 0);
    lv_obj_add_event_cb(s_btn_cat_albums, on_cat_click, LV_EVENT_CLICKED, (void *)(intptr_t)SONOS_SEARCH_ALBUMS);
    lv_obj_t * ctl2 = lv_label_create(s_btn_cat_albums);
    lv_label_set_text_fmt(ctl2, "%s (%d)", tr("Albums", "Albums"), 0);
    lv_obj_set_style_text_font(ctl2, SF(14), 0);
    lv_obj_center(ctl2);
    cat_x += cat_w + SX(10);

    s_btn_cat_playlists = lv_btn_create(s_search_modal);
    lv_obj_set_size(s_btn_cat_playlists, cat_w, cat_h);
    lv_obj_set_pos(s_btn_cat_playlists, cat_x, cat_y);
    lv_obj_set_style_radius(s_btn_cat_playlists, 8, 0);
    lv_obj_add_event_cb(s_btn_cat_playlists, on_cat_click, LV_EVENT_CLICKED, (void *)(intptr_t)SONOS_SEARCH_PLAYLISTS);
    lv_obj_t * ctl3 = lv_label_create(s_btn_cat_playlists);
    lv_label_set_text_fmt(ctl3, "%s (%d)", tr("Playlists", "Playlists"), 0);
    lv_obj_set_style_text_font(ctl3, SF(14), 0);
    lv_obj_center(ctl3);
    cat_x += cat_w + SX(16);

    s_lbl_search_msg = lv_label_create(s_search_modal);
    lv_obj_set_style_text_font(s_lbl_search_msg, SF(14), 0);
    lv_obj_set_style_text_color(s_lbl_search_msg, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_label_set_text(s_lbl_search_msg, tr("Typ een zoekterm en druk op Zoek", "Type a search term and press Search"));
    lv_obj_set_pos(s_lbl_search_msg, cat_x, cat_y + SY(8));

    update_cat_buttons_style();

    /* Results list */
    s_search_list = lv_obj_create(s_search_modal);
    lv_obj_set_size(s_search_list, SX(984), SY(220));
    lv_obj_set_pos(s_search_list, SX(20), SY(164));
    lv_obj_set_style_bg_opa(s_search_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_search_list, 0, 0);
    lv_obj_set_style_pad_all(s_search_list, 0, 0);
    lv_obj_set_style_pad_row(s_search_list, 6, 0);
    lv_obj_add_flag(s_search_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_search_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_search_list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_flex_flow(s_search_list, LV_FLEX_FLOW_COLUMN);

    /* Virtual Keyboard */
    s_kb_search = lv_keyboard_create(s_search_modal);
    lv_obj_set_size(s_kb_search, LV_HOR_RES, SY(210));
    lv_obj_align(s_kb_search, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_kb_search, s_ta_search);
    lv_obj_add_event_cb(s_kb_search, on_search_kb_event, LV_EVENT_ALL, NULL);
}

static void on_search_click(lv_event_t * e) {
    (void)e;
    open_search_view();
}

/* =========================================================================
 * Audiobericht: type a text, a speaker reads it out loud (backlog #127)
 * ========================================================================= */
#define MSG_FILE      "/mnt/data/integrations/sonos/messages.txt"
#define MSG_SAVED_MAX 8

static lv_obj_t * s_msg_view = NULL;
static lv_obj_t * s_msg_ta = NULL;
static lv_obj_t * s_msg_status = NULL;
static lv_obj_t * s_msg_vol_lbl = NULL;
static lv_obj_t * s_msg_room_lbl = NULL;
static lv_obj_t * s_msg_play = NULL;
static lv_obj_t * s_msg_dd = NULL;
static lv_timer_t * s_msg_timer = NULL;
static int  s_msg_volume = 40;              /* 20 .. 100 */
static int  s_msg_all = 0;                  /* 0: the chosen room, 1: every room */
static char s_msg_saved[MSG_SAVED_MAX][208];
static int  s_msg_nsaved = 0;
static volatile int s_say_busy = 0, s_say_done = 0;
static char s_say_text[208];
static char s_say_result[160];

static void msg_load(void) {
    FILE * f = fopen(MSG_FILE, "r");
    s_msg_nsaved = 0;
    if (!f) return;
    char line[260];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "volume=", 7)) {
            int v = atoi(line + 7);
            s_msg_volume = v < 20 ? 20 : v > 100 ? 100 : v;
        } else if (!strncmp(line, "all=", 4)) {
            s_msg_all = atoi(line + 4) ? 1 : 0;
        } else if (!strncmp(line, "text=", 5) && line[5] && s_msg_nsaved < MSG_SAVED_MAX) {
            snprintf(s_msg_saved[s_msg_nsaved++], sizeof s_msg_saved[0], "%.200s", line + 5);
        }
    }
    fclose(f);
}

static void msg_save(void) {
    mkdir("/mnt/data/integrations/sonos", 0755);
    FILE * f = fopen(MSG_FILE ".tmp", "w");
    if (!f) return;
    fprintf(f, "volume=%d\nall=%d\n", s_msg_volume, s_msg_all);
    for (int i = 0; i < s_msg_nsaved; i++) fprintf(f, "text=%s\n", s_msg_saved[i]);
    if (fclose(f) == 0) rename(MSG_FILE ".tmp", MSG_FILE);
}

/* the text just played goes to the top of the list (once) */
static void msg_remember(const char * t) {
    char keep[MSG_SAVED_MAX][208];
    int n = 0;
    snprintf(keep[n++], sizeof keep[0], "%s", t);
    for (int i = 0; i < s_msg_nsaved && n < MSG_SAVED_MAX; i++)
        if (strcmp(s_msg_saved[i], t)) snprintf(keep[n++], sizeof keep[0], "%s", s_msg_saved[i]);
    memcpy(s_msg_saved, keep, sizeof keep);
    s_msg_nsaved = n;
}

static void msg_fill_dropdown(void) {
    if (!s_msg_dd) return;
    char opts[MSG_SAVED_MAX * 210 + 40];
    snprintf(opts, sizeof opts, "%s", tr("Eerdere berichten...", "Earlier messages..."));
    for (int i = 0; i < s_msg_nsaved; i++) {
        size_t l = strlen(opts);
        snprintf(opts + l, sizeof opts - l, "\n%s", s_msg_saved[i]);
    }
    lv_dropdown_set_options(s_msg_dd, opts);
    lv_dropdown_set_selected(s_msg_dd, 0);
}

static void msg_refresh_labels(void) {
    if (s_msg_vol_lbl) lv_label_set_text_fmt(s_msg_vol_lbl, "%s %d", tr("Volume", "Volume"), s_msg_volume);
    if (s_msg_room_lbl) {
        if (s_msg_all) lv_label_set_text(s_msg_room_lbl, tr("Alle ruimtes", "All rooms"));
        else lv_label_set_text_fmt(s_msg_room_lbl, "%s", settings.sonos_zone[0] ? settings.sonos_zone : tr("Deze ruimte", "This room"));
    }
}

static void * say_thread(void * arg) {
    (void)arg;
    char msg[160];
    sonos_say(s_say_text, s_msg_volume, s_msg_all, msg, sizeof msg);
    snprintf(s_say_result, sizeof s_say_result, "%s", msg);
    s_say_done = 1;
    s_say_busy = 0;
    return NULL;
}

static void msg_play(void) {
    if (!s_msg_ta || s_say_busy) return;
    const char * t = lv_textarea_get_text(s_msg_ta);
    while (*t == ' ') t++;
    if (!*t) {
        lv_label_set_text(s_msg_status, tr("Typ eerst een bericht", "Type a message first"));
        return;
    }
    snprintf(s_say_text, sizeof s_say_text, "%.200s", t);
    msg_remember(s_say_text);
    msg_save();
    msg_fill_dropdown();
    s_say_busy = 1;
    s_say_done = 0;
    lv_label_set_text(s_msg_status, tr("Bezig met afspelen...", "Playing..."));
    lv_obj_add_state(s_msg_play, LV_STATE_DISABLED);
    pthread_t tid;
    if (pthread_create(&tid, NULL, say_thread, NULL) == 0) pthread_detach(tid);
    else { s_say_busy = 0; lv_obj_clear_state(s_msg_play, LV_STATE_DISABLED); }
}

static void msg_timer_cb(lv_timer_t * t) {
    (void)t;
    if (!s_say_done || !s_msg_status) return;
    s_say_done = 0;
    lv_label_set_text(s_msg_status, s_say_result);
    if (s_msg_play) lv_obj_clear_state(s_msg_play, LV_STATE_DISABLED);
}

static void close_message_view(void) {
    if (s_msg_timer) { lv_timer_del(s_msg_timer); s_msg_timer = NULL; }
    if (s_msg_view) lv_obj_del(s_msg_view);
    s_msg_view = s_msg_ta = s_msg_status = s_msg_vol_lbl = s_msg_room_lbl = s_msg_play = s_msg_dd = NULL;
}

static void on_msg_close(lv_event_t * e) { (void)e; close_message_view(); }
static void on_msg_play(lv_event_t * e)  { (void)e; msg_play(); }

static void on_msg_kb(lv_event_t * e) {
    if (lv_event_get_code(e) == LV_EVENT_READY) msg_play();
}

static void on_msg_vol(lv_event_t * e) {
    int d = (int)(intptr_t)lv_event_get_user_data(e);
    s_msg_volume += d;
    if (s_msg_volume < 20) s_msg_volume = 20;
    if (s_msg_volume > 100) s_msg_volume = 100;
    msg_save();
    msg_refresh_labels();
}

static void on_msg_room(lv_event_t * e) {
    (void)e;
    s_msg_all = !s_msg_all;
    msg_save();
    msg_refresh_labels();
}

static void on_msg_pick(lv_event_t * e) {
    int i = (int)lv_dropdown_get_selected(lv_event_get_target(e)) - 1;
    if (i >= 0 && i < s_msg_nsaved && s_msg_ta) lv_textarea_set_text(s_msg_ta, s_msg_saved[i]);
}

static lv_obj_t * msg_btn(lv_obj_t * par, const char * txt, lv_coord_t w, lv_coord_t h, uint32_t bg, lv_event_cb_t cb, void * ud) {
    lv_obj_t * b = lv_btn_create(par);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    lv_obj_t * l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, SF(18), 0);
    lv_obj_set_style_text_color(l, lv_color_hex(bg == THEME_BTN_BG ? THEME_TEXT_HI : 0xffffff), 0);
    lv_obj_center(l);
    return b;
}

static void on_msg_open(lv_event_t * e) {
    (void)e;
    if (s_msg_view) return;
    msg_load();
    s_msg_view = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_msg_view, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(s_msg_view, 0, 0);
    lv_obj_set_style_bg_color(s_msg_view, lv_color_hex(THEME_BG), 0);
    lv_obj_set_style_border_width(s_msg_view, 0, 0);
    lv_obj_set_style_radius(s_msg_view, 0, 0);
    lv_obj_set_style_pad_all(s_msg_view, 0, 0);
    lv_obj_clear_flag(s_msg_view, LV_OBJ_FLAG_SCROLLABLE);

    /* header as ui_page (plugin_ui.h) */
    plugin_close_button(s_msg_view, on_msg_close, NULL);
    lv_obj_t * title = lv_label_create(s_msg_view);
    lv_obj_set_style_text_color(title, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_style_text_font(title, SF(24), 0);
    lv_label_set_text(title, tr("Audiobericht", "Spoken message"));
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, PLUGIN_TITLE_X, plugin_title_y(SF(24)));

    lv_coord_t x = PLUGIN_TITLE_X, y = plugin_content_y(), w = LV_HOR_RES - 2 * PLUGIN_TITLE_X;
    lv_coord_t h = plugin_btn_h(), gap = SX(10);
    lv_coord_t play_w = SX(170);

    /* the text and the play button */
    s_msg_ta = lv_textarea_create(s_msg_view);
    lv_textarea_set_one_line(s_msg_ta, true);
    lv_textarea_set_max_length(s_msg_ta, 200);
    lv_textarea_set_placeholder_text(s_msg_ta, tr("Wat moet de speaker zeggen?", "What should the speaker say?"));
    lv_obj_set_style_text_font(s_msg_ta, SF(18), 0);
    lv_obj_set_style_bg_color(s_msg_ta, lv_color_hex(THEME_CARD_BG), 0);
    lv_obj_set_style_text_color(s_msg_ta, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_style_border_color(s_msg_ta, lv_color_hex(THEME_BORDER), 0);
    lv_obj_set_size(s_msg_ta, w - play_w - gap, h);
    lv_obj_set_pos(s_msg_ta, x, y);
    s_msg_play = msg_btn(s_msg_view, tr("Afspelen", "Play"), play_w, h, 0x2563eb, on_msg_play, NULL);
    lv_obj_set_pos(s_msg_play, x + w - play_w, y);

    /* room, volume, earlier messages */
    y += h + SY(10);
    lv_obj_t * room = msg_btn(s_msg_view, "", SX(210), h, THEME_BTN_BG, on_msg_room, NULL);
    lv_obj_set_pos(room, x, y);
    s_msg_room_lbl = lv_obj_get_child(room, 0);
    lv_obj_t * vm = msg_btn(s_msg_view, "-", SX(56), h, THEME_BTN_BG, on_msg_vol, (void *)(intptr_t)-5);
    lv_obj_set_pos(vm, x + SX(210) + gap, y);
    s_msg_vol_lbl = lv_label_create(s_msg_view);
    lv_obj_set_style_text_font(s_msg_vol_lbl, SF(18), 0);
    lv_obj_set_style_text_color(s_msg_vol_lbl, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_width(s_msg_vol_lbl, SX(120));
    lv_obj_set_style_text_align(s_msg_vol_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(s_msg_vol_lbl, x + SX(210) + gap + SX(56), y + (h - lv_font_get_line_height(SF(18))) / 2);
    lv_obj_t * vp = msg_btn(s_msg_view, "+", SX(56), h, THEME_BTN_BG, on_msg_vol, (void *)(intptr_t)5);
    lv_obj_set_pos(vp, x + SX(210) + gap + SX(56) + SX(120), y);
    lv_coord_t dx = x + SX(210) + gap + 2 * SX(56) + SX(120) + gap;
    s_msg_dd = lv_dropdown_create(s_msg_view);
    lv_obj_set_style_text_font(s_msg_dd, SF(16), 0);
    lv_obj_set_size(s_msg_dd, x + w - dx, h);
    lv_obj_set_pos(s_msg_dd, dx, y);
    lv_obj_add_event_cb(s_msg_dd, on_msg_pick, LV_EVENT_VALUE_CHANGED, NULL);
    msg_fill_dropdown();

    /* status line */
    y += h + SY(8);
    s_msg_status = lv_label_create(s_msg_view);
    lv_obj_set_style_text_font(s_msg_status, SF(16), 0);
    lv_obj_set_style_text_color(s_msg_status, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_label_set_long_mode(s_msg_status, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_msg_status, w);
    lv_obj_set_pos(s_msg_status, x, y);
    lv_label_set_text(s_msg_status, tr("Speelt over de muziek heen; daarna gaat de muziek verder. Werkt met S2-speakers.",
                                       "Plays over the music, which then goes on. Works with S2 speakers."));

    lv_obj_t * kb = lv_keyboard_create(s_msg_view);
    lv_obj_set_size(kb, LV_HOR_RES, LV_VER_RES - (y + lv_font_get_line_height(SF(16)) + SY(10)));
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_mode(kb, LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_keyboard_set_textarea(kb, s_msg_ta);
    lv_obj_add_event_cb(kb, on_msg_kb, LV_EVENT_READY, NULL);

    msg_refresh_labels();
    s_msg_timer = lv_timer_create(msg_timer_cb, 200, NULL);
}

lv_obj_t * screen_create(void) {
    if (s_modal) lv_obj_del(s_modal);

    s_art_last_ver = -1;
    sonos_load_ui_state();
    sonos_start();
    sonos_get_spotify_config(&s_spot_cfg);

    s_modal = lv_obj_create(NULL);
    lv_obj_add_event_cb(s_modal, on_modal_deleted, LV_EVENT_DELETE, NULL);
    lv_obj_set_size(s_modal, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(s_modal, 0, 0);
    lv_obj_set_style_bg_color(s_modal, lv_color_hex(THEME_BG), 0);
    lv_obj_set_style_border_width(s_modal, 0, 0);
    lv_obj_set_style_radius(s_modal, 0, 0);
    lv_obj_set_style_pad_all(s_modal, 0, 0);
    lv_obj_clear_flag(s_modal, LV_OBJ_FLAG_SCROLLABLE);

    /* --- Top Header --- */
    lv_obj_t * title = lv_label_create(s_modal);
    lv_obj_set_style_text_color(title, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_style_text_font(title, SF(28), 0);
    lv_label_set_text(title, "Sonos");
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, PLUGIN_TITLE_X, plugin_title_y(SF(28)));

    /* Room selector dropdown */
    char rooms[SONOS_MAX_ZONES][48];
    int n_rooms = sonos_probe(rooms, SONOS_MAX_ZONES);
    char opts[1024] = "";
    int sel_idx = 0;
    if (n_rooms > 0) {
        for (int i = 0; i < n_rooms; i++) {
            if (opts[0]) strncat(opts, "\n", sizeof opts - strlen(opts) - 1);
            strncat(opts, rooms[i], sizeof opts - strlen(opts) - 1);
            if (settings.sonos_zone[0] && strcasecmp(settings.sonos_zone, rooms[i]) == 0)
                sel_idx = i;
        }
    } else if (settings.sonos_zone[0]) {
        snprintf(opts, sizeof opts, "%s", settings.sonos_zone);
    } else {
        snprintf(opts, sizeof opts, "%s", tr("Kamer kiezen...", "Select room..."));
    }

    s_dd_zone = lv_dropdown_create(s_modal);
    lv_obj_set_size(s_dd_zone, SX(240), plugin_btn_h());
    lv_obj_align(s_dd_zone, LV_ALIGN_TOP_LEFT, SX(140), plugin_row_top());
    lv_obj_set_style_text_font(s_dd_zone, SF(18), 0);
    lv_dropdown_set_options(s_dd_zone, opts);
    lv_dropdown_set_selected(s_dd_zone, sel_idx);
    lv_obj_add_event_cb(s_dd_zone, on_zone_change, LV_EVENT_VALUE_CHANGED, NULL);

    /* Refresh button to the right of room dropdown */
    lv_obj_t * b_refresh = lv_btn_create(s_modal);
    lv_obj_set_size(b_refresh, SX(50), plugin_btn_h());
    lv_obj_align(b_refresh, LV_ALIGN_TOP_LEFT, SX(388), plugin_row_top());
    lv_obj_set_style_bg_color(b_refresh, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_set_style_radius(b_refresh, 10, 0);
    lv_obj_set_ext_click_area(b_refresh, 15);
    lv_obj_add_event_cb(b_refresh, on_refresh_zone_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t * z_rl = lv_label_create(b_refresh);
    lv_label_set_text(z_rl, LV_SYMBOL_REFRESH);
    lv_obj_set_style_text_font(z_rl, SF(20), 0);
    lv_obj_set_style_text_color(z_rl, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_center(z_rl);

    /* Status message next to the refresh button */
    s_lbl_zone_msg = lv_label_create(s_modal);
    lv_obj_set_style_text_font(s_lbl_zone_msg, SF(16), 0);
    lv_obj_set_style_text_color(s_lbl_zone_msg, lv_color_hex(THEME_ACCENT_BLUE), 0);
    lv_obj_align(s_lbl_zone_msg, LV_ALIGN_TOP_LEFT, SX(448), plugin_title_y(SF(16)));
    lv_obj_add_flag(s_lbl_zone_msg, LV_OBJ_FLAG_HIDDEN);

    /* header as ui_page (plugin_ui.h): X top right, Zoek (Spotify) left of it */
    plugin_hdr_t hdr;
    plugin_close_button(s_modal, on_close_click, &hdr);
    plugin_header_add(s_modal, &hdr, tr("Bericht", "Message"), on_msg_open, NULL);   /* Audiobericht (#127) */
    if (s_spot_cfg.configured || s_spot_cfg.user_count > 0)
        plugin_header_add(s_modal, &hdr, tr("Zoek", "Search"), on_search_click, NULL);

    /* --- Left Card: Now Playing --- */
    lv_obj_t * card_left = lv_obj_create(s_modal);
    lv_obj_set_size(card_left, SX(476), SY(510));
    lv_obj_set_pos(card_left, SX(20), SY(74));
    lv_obj_set_style_bg_color(card_left, lv_color_hex(THEME_CARD_BG), 0);
    lv_obj_set_style_radius(card_left, 16, 0);
    lv_obj_set_style_border_color(card_left, lv_color_hex(THEME_BORDER), 0);
    lv_obj_set_style_border_width(card_left, settings.home_light_mode ? 1 : 0, 0);
    lv_obj_set_style_pad_all(card_left, SX(20), 0);
    lv_obj_clear_flag(card_left, LV_OBJ_FLAG_SCROLLABLE);

    s_lbl_status = lv_label_create(card_left);
    lv_obj_set_style_text_font(s_lbl_status, SF(18), 0);
    lv_label_set_text(s_lbl_status, tr("Verbinden...", "Connecting..."));
    lv_obj_align(s_lbl_status, LV_ALIGN_TOP_LEFT, 0, SY(4));

    /* Artwork box (130x130, rounded corners) */
    s_art_box = lv_obj_create(card_left);
    lv_obj_set_size(s_art_box, SUNI(130), SUNI(130));
    lv_obj_set_pos(s_art_box, 0, SY(36));
    lv_obj_set_style_radius(s_art_box, 12, 0);
    lv_obj_set_style_clip_corner(s_art_box, true, 0);
    lv_obj_set_style_bg_color(s_art_box, lv_color_hex(settings.home_light_mode ? 0xdae2ec : 0x0a1420), 0);
    lv_obj_set_style_border_width(s_art_box, 0, 0);
    lv_obj_set_style_pad_all(s_art_box, 0, 0);
    lv_obj_clear_flag(s_art_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_art_box, LV_OBJ_FLAG_HIDDEN);

    s_img_art = lv_img_create(s_art_box);
    lv_img_set_pivot(s_img_art, 0, 0);
    lv_obj_set_pos(s_img_art, 0, 0);

    /* Metadata labels */
    s_lbl_title = lv_label_create(card_left);
    lv_obj_set_style_text_font(s_lbl_title, SF(22), 0);
    lv_obj_set_style_text_color(s_lbl_title, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_width(s_lbl_title, SX(436));
    lv_label_set_long_mode(s_lbl_title, LV_LABEL_LONG_WRAP);
    lv_label_set_text(s_lbl_title, "...");
    lv_obj_align(s_lbl_title, LV_ALIGN_TOP_LEFT, 0, SY(36));

    s_lbl_artist = lv_label_create(card_left);
    lv_obj_set_style_text_font(s_lbl_artist, SF(18), 0);
    lv_obj_set_style_text_color(s_lbl_artist, lv_color_hex(THEME_ACCENT_BLUE), 0);
    lv_obj_set_width(s_lbl_artist, SX(436));
    lv_label_set_long_mode(s_lbl_artist, LV_LABEL_LONG_DOT);
    lv_label_set_text(s_lbl_artist, "");
    lv_obj_align(s_lbl_artist, LV_ALIGN_TOP_LEFT, 0, SY(96));

    s_lbl_album = lv_label_create(card_left);
    lv_obj_set_style_text_font(s_lbl_album, SF(16), 0);
    lv_obj_set_style_text_color(s_lbl_album, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_obj_set_width(s_lbl_album, SX(436));
    lv_label_set_long_mode(s_lbl_album, LV_LABEL_LONG_DOT);
    lv_label_set_text(s_lbl_album, "");
    lv_obj_align(s_lbl_album, LV_ALIGN_TOP_LEFT, 0, SY(124));

    /* Transport Buttons Row */
    lv_obj_t * tbar = lv_obj_create(card_left);
    lv_obj_set_size(tbar, SX(436), SY(70));
    lv_obj_align(tbar, LV_ALIGN_TOP_MID, 0, SY(184));
    lv_obj_set_style_bg_opa(tbar, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(tbar, 0, 0);
    lv_obj_set_style_pad_all(tbar, 0, 0);
    lv_obj_clear_flag(tbar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(tbar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tbar, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t * btn_prev = lv_btn_create(tbar);
    lv_obj_set_size(btn_prev, SX(80), SY(56));
    lv_obj_set_style_bg_color(btn_prev, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_set_style_radius(btn_prev, 12, 0);
    lv_obj_add_event_cb(btn_prev, on_prev_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t * pl = lv_label_create(btn_prev);
    lv_label_set_text(pl, LV_SYMBOL_PREV);
    lv_obj_set_style_text_color(pl, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_style_text_font(pl, SF(22), 0);
    lv_obj_center(pl);

    s_btn_play = lv_btn_create(tbar);
    lv_obj_set_size(s_btn_play, SX(110), SY(60));
    lv_obj_set_style_bg_color(s_btn_play, lv_color_hex(settings.home_light_mode ? 0x2563eb : 0x2a5d96), 0);
    lv_obj_set_style_radius(s_btn_play, 14, 0);
    lv_obj_add_event_cb(s_btn_play, on_play_pause_click, LV_EVENT_CLICKED, NULL);
    s_lbl_play = lv_label_create(s_btn_play);
    lv_label_set_text(s_lbl_play, LV_SYMBOL_PLAY);
    lv_obj_set_style_text_color(s_lbl_play, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_font(s_lbl_play, SF(26), 0);
    lv_obj_center(s_lbl_play);

    lv_obj_t * btn_next = lv_btn_create(tbar);
    lv_obj_set_size(btn_next, SX(80), SY(56));
    lv_obj_set_style_bg_color(btn_next, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_set_style_radius(btn_next, 12, 0);
    lv_obj_add_event_cb(btn_next, on_next_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t * nl = lv_label_create(btn_next);
    lv_label_set_text(nl, LV_SYMBOL_NEXT);
    lv_obj_set_style_text_color(nl, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_style_text_font(nl, SF(22), 0);
    lv_obj_center(nl);

    /* Track Position Section (hidden when radio stream) */
    s_pos_container = lv_obj_create(card_left);
    lv_obj_set_size(s_pos_container, SX(436), SY(68));
    lv_obj_align(s_pos_container, LV_ALIGN_TOP_MID, 0, SY(268));
    lv_obj_set_style_bg_opa(s_pos_container, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_pos_container, 0, 0);
    lv_obj_set_style_pad_all(s_pos_container, 0, 0);
    lv_obj_clear_flag(s_pos_container, LV_OBJ_FLAG_SCROLLABLE);

    s_lbl_time = lv_label_create(s_pos_container);
    lv_obj_set_style_text_font(s_lbl_time, SF(15), 0);
    lv_obj_set_style_text_color(s_lbl_time, lv_color_hex(THEME_TEXT_DIM), 0);
    lv_label_set_text(s_lbl_time, "00:00 / 00:00");
    lv_obj_align(s_lbl_time, LV_ALIGN_TOP_LEFT, SX(4), SY(2));

    s_slider_pos = lv_slider_create(s_pos_container);
    lv_obj_set_size(s_slider_pos, SX(416), SY(16));
    lv_obj_align(s_slider_pos, LV_ALIGN_TOP_MID, 0, SY(32));
    lv_slider_set_range(s_slider_pos, 0, 100);
    lv_obj_set_style_bg_color(s_slider_pos, lv_color_hex(THEME_ROW_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_slider_pos, lv_color_hex(THEME_ACCENT_BLUE), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_slider_pos, lv_color_hex(settings.home_light_mode ? 0x2563eb : 0xffffff), LV_PART_KNOB);
    lv_obj_add_event_cb(s_slider_pos, on_pos_slider_event, LV_EVENT_ALL, NULL);

    /* Volume Row ([-] Volume: XX% [+]) */
    lv_obj_t * vol_row = lv_obj_create(card_left);
    lv_obj_set_size(vol_row, SX(436), SY(56));
    lv_obj_align(vol_row, LV_ALIGN_TOP_MID, 0, SY(376));
    lv_obj_set_style_bg_opa(vol_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(vol_row, 0, 0);
    lv_obj_set_style_pad_all(vol_row, 0, 0);
    lv_obj_clear_flag(vol_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(vol_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(vol_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t * btn_vdn = lv_btn_create(vol_row);
    lv_obj_set_size(btn_vdn, SX(72), SY(48));
    lv_obj_set_style_bg_color(btn_vdn, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_set_style_radius(btn_vdn, 10, 0);
    lv_obj_add_event_cb(btn_vdn, on_vol_down_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t * vdl = lv_label_create(btn_vdn);
    lv_label_set_text(vdl, LV_SYMBOL_MINUS);
    lv_obj_set_style_text_color(vdl, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_style_text_font(vdl, SF(20), 0);
    lv_obj_center(vdl);

    s_lbl_vol = lv_label_create(vol_row);
    lv_obj_set_style_text_font(s_lbl_vol, SF(18), 0);
    lv_obj_set_style_text_color(s_lbl_vol, lv_color_hex(THEME_TEXT_HI), 0);
    lv_label_set_text(s_lbl_vol, tr("Volume: 0%", "Volume: 0%"));

    lv_obj_t * btn_vup = lv_btn_create(vol_row);
    lv_obj_set_size(btn_vup, SX(72), SY(48));
    lv_obj_set_style_bg_color(btn_vup, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_set_style_radius(btn_vup, 10, 0);
    lv_obj_add_event_cb(btn_vup, on_vol_up_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t * vul = lv_label_create(btn_vup);
    lv_label_set_text(vul, LV_SYMBOL_PLUS);
    lv_obj_set_style_text_color(vul, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_set_style_text_font(vul, SF(20), 0);
    lv_obj_center(vul);

    /* --- Right Card: Favorites & Radio --- */
    lv_obj_t * card_right = lv_obj_create(s_modal);
    lv_obj_set_size(card_right, SX(490), SY(510));
    lv_obj_set_pos(card_right, SX(514), SY(74));
    lv_obj_set_style_bg_color(card_right, lv_color_hex(THEME_CARD_BG), 0);
    lv_obj_set_style_radius(card_right, 16, 0);
    lv_obj_set_style_border_color(card_right, lv_color_hex(THEME_BORDER), 0);
    lv_obj_set_style_border_width(card_right, settings.home_light_mode ? 1 : 0, 0);
    lv_obj_set_style_pad_all(card_right, SX(16), 0);
    lv_obj_clear_flag(card_right, LV_OBJ_FLAG_SCROLLABLE);

    /* Source dropdown */
    char src_opts[512] = "";
    snprintf(src_opts, sizeof src_opts, "%s\n%s",
             tr("Favorieten & Radio", "Favorites & Radio"),
             tr("Sonos Playlists", "Sonos Playlists"));
    if (s_spot_cfg.configured && s_spot_cfg.user_count > 0) {
        for (int i = 0; i < s_spot_cfg.user_count; i++) {
            char uline[64];
            snprintf(uline, sizeof uline, "\nSpotify: %s", s_spot_cfg.user_names[i]);
            strncat(src_opts, uline, sizeof src_opts - strlen(src_opts) - 1);
        }
    }

    s_dd_source = lv_dropdown_create(card_right);
    lv_obj_set_size(s_dd_source, SX(390), SY(46));
    lv_obj_align(s_dd_source, LV_ALIGN_TOP_LEFT, SX(4), SY(2));
    lv_obj_set_style_text_font(s_dd_source, SF(18), 0);
    lv_dropdown_set_options(s_dd_source, src_opts);
    int init_src_idx = 0;
    if (s_cur_source == SONOS_SRC_FAVORITES) init_src_idx = 0;
    else if (s_cur_source == SONOS_SRC_PLAYLISTS) init_src_idx = 1;
    else init_src_idx = 2 + s_cur_spot_user;
    lv_dropdown_set_selected(s_dd_source, init_src_idx);
    lv_obj_add_event_cb(s_dd_source, on_source_change, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t * b_ref = lv_btn_create(card_right);
    lv_obj_set_size(b_ref, SX(50), SY(46));
    lv_obj_align(b_ref, LV_ALIGN_TOP_RIGHT, SX(-4), SY(2));
    lv_obj_set_style_bg_color(b_ref, lv_color_hex(THEME_BTN_BG), 0);
    lv_obj_set_style_radius(b_ref, 8, 0);
    lv_obj_add_event_cb(b_ref, on_fav_refresh_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t * rl = lv_label_create(b_ref);
    lv_label_set_text(rl, LV_SYMBOL_REFRESH);
    lv_obj_set_style_text_color(rl, lv_color_hex(THEME_TEXT_HI), 0);
    lv_obj_center(rl);

    s_lbl_fav_msg = lv_label_create(card_right);
    lv_obj_set_style_text_font(s_lbl_fav_msg, SF(16), 0);
    lv_obj_set_style_text_color(s_lbl_fav_msg, lv_color_hex(THEME_ACCENT_BLUE), 0);
    lv_label_set_text(s_lbl_fav_msg, tr("Laden...", "Loading..."));
    lv_obj_align(s_lbl_fav_msg, LV_ALIGN_TOP_LEFT, SX(6), SY(52));

    s_fav_list = lv_obj_create(card_right);
    lv_obj_set_size(s_fav_list, SX(466), SY(418));
    lv_obj_set_pos(s_fav_list, 0, SY(74));
    lv_obj_set_style_bg_opa(s_fav_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_fav_list, 0, 0);
    lv_obj_set_style_pad_all(s_fav_list, 0, 0);
    lv_obj_set_style_pad_row(s_fav_list, 8, 0);
    lv_obj_add_flag(s_fav_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_fav_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_fav_list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_flex_flow(s_fav_list, LV_FLEX_FLOW_COLUMN);

    /* Start background items load */
    trigger_load_items();

    if (s_restore_pl && s_cur_playlist_name[0] && s_cur_playlist_id[0]) {
        open_playlist_tracks_view(s_cur_playlist_name, s_cur_playlist_id, s_tracks_source);
    }

    /* Timer for periodic state update */
    s_refresh_timer = lv_timer_create(sonos_modal_tick_cb, 500, NULL);
    sonos_modal_tick_cb(s_refresh_timer);

    return s_modal;
}

